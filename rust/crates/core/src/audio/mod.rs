//! The renderer's DSP effects (runtime/audio_effects.h, audio_reverb.h): delay, standard reverb, compressor and 3D
//! reverb. The algorithms and the wire layouts follow Ryujinx.Audio (MIT, Copyright (c) Ryujinx Team and Contributors,
//! third_party/licenses/Ryujinx-Audio.txt), by way of MacNativeGames (MIT, Copyright (c) 2026 MacNativeGames
//! contributors). Samples are normalized floats.
//!
//! The parameters come from the game's memory, so every size is checked before it is used. Each expression keeps the C
//! code's order of operations: the output is bit for bit that of the C code built with -ffp-contract=off. Nothing here
//! allocates or locks after a state is made.

pub mod effects;
pub mod reverb;

use std::cell::Cell;
use std::ffi::CStr;

/// The most channels an effect has.
pub const CHANNELS: usize = 6;

/// One channel's samples of a frame. The game names the mix buffers an effect reads and writes, so any input may be any
/// output and two outputs may be one buffer: cells, which may alias, not slices of floats.
pub type Channel<'a> = &'a [Cell<f32>];

/// Memory for n samples of silence, or None. calloc-like: a delay line may be megabytes that the effect touches bit by
/// bit, which are not to be written at once on the render thread.
pub type Silence = fn(usize) -> Option<Vec<f32>>;

/// Why an effect cannot run, in the words the C code stops the game with.
pub type Fault = &'static CStr;

/// 1 / sqrt(2) to the digits the reference has.
#[allow(clippy::approx_constant)]
const HALF_POWER: f32 = 0.7071;

fn channels_ok(n: u16) -> bool {
    matches!(n, 1 | 2 | 4 | 6)
}

fn sample_count(khz: u32, ms: f32) -> usize {
    (khz as f32 * ms).round_ties_even() as usize
}

/// 10^x, no more than 1.
fn gain10(x: f32) -> f32 {
    if x >= 0.0 {
        1.0
    } else if x <= -5.3 {
        0.0
    } else {
        10f32.powf(x)
    }
}

/// The first N channels, cut to the samples that all of them have.
fn frame<'a, const N: usize>(
    input: &[Channel<'a>; CHANNELS],
    output: &[Channel<'a>; CHANNELS],
) -> ([Channel<'a>; N], [Channel<'a>; N], usize) {
    let len = input[..N].iter().chain(&output[..N]).map(|c| c.len()).min().unwrap_or(0);
    (std::array::from_fn(|c| &input[c][..len]), std::array::from_fn(|c| &output[c][..len]), len)
}

#[cfg(test)]
mod testing {
    use super::*;

    pub fn silence(n: usize) -> Option<Vec<f32>> {
        Some(vec![0.0; n])
    }

    pub fn no_memory(_: usize) -> Option<Vec<f32>> {
        None
    }

    /// Runs process over n samples of `channels` channels in place, x(channel, sample) going in; what comes out.
    pub fn run(
        channels: usize,
        n: usize,
        x: impl Fn(usize, usize) -> f32,
        process: impl FnOnce(&[Channel; CHANNELS], &[Channel; CHANNELS]),
    ) -> Vec<Vec<f32>> {
        let bufs: Vec<Vec<Cell<f32>>> = (0..channels).map(|c| (0..n).map(|k| Cell::new(x(c, k))).collect()).collect();
        let lines: [Channel; CHANNELS] = std::array::from_fn(|c| bufs.get(c).map_or(&[][..], |b| b));
        process(&lines, &lines);
        bufs.iter().map(|b| b.iter().map(Cell::get).collect()).collect()
    }
}
