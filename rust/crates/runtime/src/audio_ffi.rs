//! runtime/audio_effects.h and audio_reverb.h over lumen_core::audio. Every pointer is what the header says it is.
//! audio_mixer.c calls create, update and free from its update and render paths with the renderer lock held, never two
//! at once on one effect; process runs on the render thread, on mix buffers of which any two may be the same one.
//!
//! What stops the game in the C code stops it here with the same words: rt_fatal does not return, so it is called
//! where nothing is left to drop. A panic (a bug here) makes create answer NULL, which the other functions take.

use std::alloc::{Layout, alloc, alloc_zeroed};
use std::cell::Cell;
use std::ffi::{CStr, c_char, c_int, c_uint, c_void};
use std::ptr::null_mut;

use lumen_core::audio::effects::{CompressorParam, DelayParam, Effect, Param, ReverbParam};
use lumen_core::audio::reverb::{Reverb3d, Reverb3dParam};
use lumen_core::audio::{CHANNELS, Channel, Fault};

use crate::guard;

#[cfg(not(test))]
unsafe extern "C" {
    fn rt_fatal(fmt: *const c_char, ...) -> !;
}
#[cfg(test)]
unsafe fn rt_fatal(why: *const c_char) -> ! {
    panic!("rt_fatal: {:?}", unsafe { CStr::from_ptr(why) })
}

/// Stops the game with the fault, which holds no %.
fn fatal(why: &'static CStr) -> ! {
    unsafe { rt_fatal(why.as_ptr()) }
}

fn silence(n: usize) -> Option<Vec<f32>> {
    let layout = Layout::array::<f32>(n).ok().filter(|l| l.size() != 0)?;
    unsafe {
        let p = alloc_zeroed(layout).cast::<f32>();
        // 0.0 is all zero bits, and Vec frees by this same layout.
        (!p.is_null()).then(|| Vec::from_raw_parts(p, n, n))
    }
}

/// v on the heap, for Box::from_raw; NULL without memory, where Box::new would end the process without a log line.
fn boxed<T>(v: T) -> *mut T {
    const { assert!(size_of::<T>() != 0) }
    unsafe {
        let p = alloc(Layout::new::<T>()).cast::<T>();
        if !p.is_null() {
            p.write(v);
        }
        p
    }
}

/// The samples of the channels in p; the ones after them are empty. None when one of them is NULL.
///
/// # Safety
/// p holds `channels` pointers, each NULL or to n floats that only this thread uses during 'a.
unsafe fn lines<'a>(p: *const *mut f32, channels: usize, n: usize) -> Option<[Channel<'a>; CHANNELS]> {
    let mut lines: [Channel; CHANNELS] = [&[]; CHANNELS];
    for (c, line) in lines.iter_mut().enumerate().take(channels) {
        let samples = unsafe { *p.add(c) };
        if samples.is_null() {
            return None;
        }
        *line = unsafe { std::slice::from_raw_parts(samples.cast::<Cell<f32>>(), n) };
    }
    Some(lines)
}

/// The parameters of an effect of this wire type, None for a type without a DSP here.
///
/// # Safety
/// param is readable for the type's structure, aligned or not.
unsafe fn effect_param(kind: c_uint, param: *const c_void) -> Option<Param> {
    unsafe {
        Some(match kind {
            3 => Param::Delay(param.cast::<DelayParam>().read_unaligned()),
            4 => Param::Reverb(param.cast::<ReverbParam>().read_unaligned()),
            9 => Param::Compressor(param.cast::<CompressorParam>().read_unaligned()),
            _ => return None,
        })
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn audio_effect_create(kind: c_uint, param: *const c_void, revision: c_uint) -> *mut Effect {
    let made = guard(Ok(null_mut()), || {
        let param = unsafe { effect_param(kind, param) }.ok_or(c"audio effect DSP type")?;
        let s = boxed(Effect::new(&param, revision, silence)?);
        if s.is_null() { Err(c"audio effect allocation") } else { Ok(s) }
    });
    made.unwrap_or_else(|why| fatal(why))
}

#[unsafe(no_mangle)]
unsafe extern "C" fn audio_effect_free(s: *mut Effect) {
    if !s.is_null() {
        guard((), || drop(unsafe { Box::from_raw(s) }));
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn audio_effect_update(s: *mut Effect, param: *const c_void) {
    let done: Result<(), Fault> = guard(Ok(()), || {
        let Some(s) = (unsafe { s.as_mut() }) else { return Ok(()) };
        unsafe {
            match s {
                Effect::Delay(e) => e.update(&param.cast::<DelayParam>().read_unaligned()),
                Effect::Reverb(e) => e.update(&param.cast::<ReverbParam>().read_unaligned()),
                Effect::Compressor(e) => e.update(&param.cast::<CompressorParam>().read_unaligned()),
            }
        }
    });
    done.unwrap_or_else(|why| fatal(why))
}

#[unsafe(no_mangle)]
unsafe extern "C" fn audio_effect_process(
    s: *mut Effect,
    input: *const *mut f32,
    output: *const *mut f32,
    frames: c_int,
) {
    guard((), || {
        let Some(s) = (unsafe { s.as_mut() }) else { return };
        let n = usize::try_from(frames).unwrap_or(0);
        let (input, output) = unsafe { (lines(input, s.channels(), n), lines(output, s.channels(), n)) };
        if let (Some(input), Some(output)) = (input, output) {
            s.process(&input, &output);
        }
    });
}

#[unsafe(no_mangle)]
unsafe extern "C" fn audio_effect_statistics(s: *mut Effect, output: *mut c_void, bytes: c_uint) {
    guard((), || {
        if let Some(stats) = unsafe { s.as_ref() }.and_then(|s| s.statistics())
            && bytes as usize >= size_of_val(&stats)
        {
            unsafe { output.cast::<[f32; 8]>().write_unaligned(stats) };
        }
    });
}

#[unsafe(no_mangle)]
unsafe extern "C" fn audio_reverb_create(p: *const Reverb3dParam) -> *mut Reverb3d {
    let made = guard(Ok(null_mut()), || {
        let s = boxed(Reverb3d::new(&unsafe { p.read_unaligned() }, silence)?);
        if s.is_null() { Err(c"reverb allocation") } else { Ok(s) }
    });
    made.unwrap_or_else(|why| fatal(why))
}

#[unsafe(no_mangle)]
unsafe extern "C" fn audio_reverb_free(s: *mut Reverb3d) {
    if !s.is_null() {
        guard((), || drop(unsafe { Box::from_raw(s) }));
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn audio_reverb_update(s: *mut Reverb3d, p: *const Reverb3dParam) {
    let done = guard(Ok(()), || match unsafe { s.as_mut() } {
        Some(s) => s.update(&unsafe { p.read_unaligned() }),
        None => Ok(()),
    });
    done.unwrap_or_else(|why| fatal(why))
}

#[unsafe(no_mangle)]
unsafe extern "C" fn audio_reverb_process(
    s: *mut Reverb3d,
    input: *const *mut f32,
    output: *const *mut f32,
    frames: c_int,
) {
    guard((), || {
        let Some(s) = (unsafe { s.as_mut() }) else { return };
        let n = usize::try_from(frames).unwrap_or(0);
        let (input, output) = unsafe { (lines(input, s.channels(), n), lines(output, s.channels(), n)) };
        if let (Some(input), Some(output)) = (input, output) {
            s.process(&input, &output);
        }
    });
}

#[cfg(test)]
mod tests {
    use super::*;

    /// A frame of one effect in place: what comes out for x(channel, sample), over `frames` samples.
    fn frame(channels: usize, frames: usize, process: impl FnOnce(*const *mut f32, *const *mut f32)) -> Vec<Vec<f32>> {
        let mut bufs = vec![vec![0.5f32; frames]; channels];
        let mut lines = [null_mut(); CHANNELS];
        lines.iter_mut().zip(&mut bufs).for_each(|(p, b)| *p = b.as_mut_ptr());
        process(lines.as_ptr(), lines.as_ptr());
        bufs
    }

    #[test]
    fn a_compressor_through_the_c_functions() {
        let mut p = CompressorParam { channel_max: 6, channels: 2, ratio: 1.0, input_gain: 1.0, ..Default::default() };
        p.threshold = -20.0;
        p.output_gain = 20.0;
        let bytes: Vec<u8> = {
            let raw = unsafe { std::slice::from_raw_parts((&raw const p).cast::<u8>(), size_of_val(&p)) };
            [&[0], raw].concat() // at an odd address
        };
        unsafe {
            let s = audio_effect_create(9, bytes[1..].as_ptr().cast(), 11);
            let out = frame(2, 8, |i, o| audio_effect_process(s, i, o, 8));
            assert_eq!(out, [[5.0f32; 8]; 2], "a ratio of 1 leaves the 20 dB of output gain");
            let mut stats = [7f32; 8];
            audio_effect_statistics(s, stats.as_mut_ptr().cast(), 31);
            assert_eq!(stats, [7.0; 8], "no room for them");
            audio_effect_statistics(s, stats.as_mut_ptr().cast(), 32);
            assert_eq!(stats, [0.25, 1.0, 0.5, 0.5, 0.0, 0.0, 0.0, 0.0]);
            audio_effect_update(s, (&raw const p).cast());
            audio_effect_free(s);
        }
    }

    #[test]
    fn a_reverb_through_the_c_functions() {
        let p = Reverb3dParam {
            channels: 6,
            sample_rate: 48000,
            hf_reference: 5000.0,
            decay_time: 1.0,
            hf_decay_ratio: 0.5,
            dry_gain: 1.0,
            ..Default::default()
        };
        unsafe {
            let s = audio_reverb_create(&p);
            let out = frame(6, 16, |i, o| audio_reverb_process(s, i, o, 16));
            assert_eq!(out[0], [0.5; 16], "nothing echoes yet");
            assert_eq!(out[4], [1.0; 16], "the centre adds to its buffer");
            let still = frame(6, 16, |i, o| audio_reverb_process(s, i, o, -1));
            assert_eq!(still[4], [0.5; 16], "a frame of no samples");
            audio_reverb_update(s, &p);
            audio_reverb_free(s);
        }
    }

    #[test]
    fn nothing_for_null() {
        let lines = [null_mut::<f32>(); CHANNELS];
        let p =
            DelayParam { channel_max: 1, channels: 1, sample_rate: 48000 << 14, delay_max: 5, ..Default::default() };
        unsafe {
            audio_effect_free(null_mut());
            audio_effect_process(null_mut(), lines.as_ptr(), lines.as_ptr(), 4);
            audio_effect_statistics(null_mut(), null_mut(), 32);
            audio_reverb_free(null_mut());
            audio_reverb_process(null_mut(), lines.as_ptr(), lines.as_ptr(), 4);
            let s = audio_effect_create(3, (&raw const p).cast(), 1);
            audio_effect_process(s, lines.as_ptr(), lines.as_ptr(), 4);
            audio_effect_free(s);
        }
    }

    #[test]
    fn silence_is_zeros_or_none() {
        assert_eq!(silence(5), Some(vec![0.0; 5]));
        assert!(silence(usize::MAX).is_none() && silence(usize::MAX / 8).is_none());
    }
}
