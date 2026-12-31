//! The 3D reverb network (runtime/audio_reverb.h), based on Ryujinx.Audio's Reverb3dState/Command, DelayLine3d and
//! DecayDelay (see mod.rs).

use std::hint::black_box;

use super::{CHANNELS, Channel, Fault, HALF_POWER, Silence, channels_ok, frame, gain10, sample_count};

/// The wire layout, as in audio_reverb.h.
#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct Reverb3dParam {
    pub input: [u8; 6],
    pub output: [u8; 6],
    pub channel_max: u16,
    pub channels: u16,
    pub reserved: u32,
    pub sample_rate: u32,
    pub room_hf: f32,
    pub hf_reference: f32,
    pub decay_time: f32,
    pub hf_decay_ratio: f32,
    pub room_gain: f32,
    pub reflections_gain: f32,
    pub reverb_gain: f32,
    pub diffusion: f32,
    pub reflection_delay: f32,
    pub reverb_delay: f32,
    pub density: f32,
    pub dry_gain: f32,
    pub status: u8,
}

const _: () = assert!(std::mem::offset_of!(Reverb3dParam, status) == 72);

const FDN_MIN: [f32; 4] = [5.0, 6.0, 13.0, 14.0];
const FDN_MAX: [f32; 4] = [45.704, 82.782, 149.94, 271.58];
const ALLPASS1_MAX: [f32; 4] = [17.0, 13.0, 9.0, 7.0];
const ALLPASS2_MAX: [f32; 4] = [19.0, 11.0, 10.0, 6.0];
const EARLY_TIME: [f32; 20] = [
    0.017136, 0.059154, 0.16173, 0.39019, 0.42526, 0.45541, 0.68974, 0.74591, 0.83384, 0.8595, 0.0, 0.075024, 0.16879,
    0.2999, 0.33744, 0.3719, 0.59901, 0.71674, 0.81786, 0.85166,
];
const EARLY_GAIN: [f32; 20] = [
    0.67096, 0.61027, 1.0, 0.35680, 0.68361, 0.65978, 0.51939, 0.24712, 0.45945, 0.45021, 0.64196, 0.54879, 0.92925,
    0.38270, 0.72867, 0.69794, 0.5464, 0.24563, 0.45214, 0.44042,
];

/// A ring of one slot more than the longest delay. read and write < data.len() always.
struct Delay {
    data: Vec<f32>,
    delay: usize,
    read: usize,
    write: usize,
}

impl Delay {
    fn new(khz: u32, ms: f32, silence: Silence) -> Result<Self, Fault> {
        let cap = sample_count(khz, ms);
        let data = silence(cap + 1).filter(|d| d.len() == cap + 1).ok_or(c"reverb delay allocation")?;
        Ok(Delay { data, delay: cap, read: 0, write: cap })
    }

    fn cap(&self) -> usize {
        self.data.len() - 1
    }

    fn set(&mut self, n: usize) -> Result<(), Fault> {
        if n > self.cap() {
            return Err(c"reverb delay exceeds capacity");
        }
        self.delay = n;
        self.write = (self.read + n) % self.data.len();
        Ok(())
    }

    fn oldest(&self) -> f32 {
        self.data[self.read]
    }

    fn update(&mut self, v: f32) -> f32 {
        let next = |i: usize| if i + 1 < self.data.len() { i + 1 } else { 0 };
        let (read, write) = (next(self.read), next(self.write));
        self.data[self.write] = v;
        let out = self.data[self.read];
        (self.read, self.write) = (read, write);
        out
    }

    /// The sample written `back` (at most cap) before the last one.
    fn tap(&self, back: usize) -> f32 {
        let i = self.write + self.data.len() - back - 1;
        self.data[if i >= self.data.len() { i - self.data.len() } else { i }]
    }

    fn allpass(&mut self, x: f32, gain: f32) -> f32 {
        let v = x - gain * self.oldest();
        self.update(v) + gain * v
    }
}

pub struct Reverb3d {
    p: Reverb3dParam,
    fdn: [Delay; 4],
    allpass1: [Delay; 4],
    allpass2: [Delay; 4],
    pre: Delay,
    center: Delay,
    early_time: [usize; 20],
    reflection_time: usize,
    pre_previous: f32,
    pre_gain: f32,
    pre_target: f32,
    early_gain: f32,
    late_gain: f32,
    diffusion: f32,
    direct: [f32; 4],
    current: [f32; 4],
    output: [f32; 4],
    history: [f32; 4],
}

fn radians(x: f32) -> f32 {
    x * std::f32::consts::PI / 180.0
}

fn check(p: &Reverb3dParam) -> Result<(), Fault> {
    let ok = channels_ok(p.channels)
        && (1000..=192_000).contains(&p.sample_rate)
        && p.decay_time > 0.0
        && p.hf_decay_ratio > 0.0
        && (0.0..=100.0).contains(&p.density)
        && p.reflection_delay >= 0.0
        && p.reverb_delay >= 0.0
        && p.reflection_delay + p.reverb_delay <= 0.4;
    if ok { Ok(()) } else { Err(c"invalid reverb3d parameters") }
}

impl Reverb3d {
    /// The reverb in its first state; a fault for parameters no reverb can have, or without memory.
    pub fn new(p: &Reverb3dParam, silence: Silence) -> Result<Self, Fault> {
        check(p)?;
        let line = |ms| Delay::new(p.sample_rate / 1000, ms, silence);
        let four = |[a, b, c, d]: [f32; 4]| Ok([line(a)?, line(b)?, line(c)?, line(d)?]);
        let mut s = Reverb3d {
            p: *p,
            fdn: four(FDN_MAX)?,
            allpass1: four(ALLPASS1_MAX)?,
            allpass2: four(ALLPASS2_MAX)?,
            pre: line(400.0)?,
            center: line(5.0)?,
            early_time: [0; 20],
            reflection_time: 0,
            pre_previous: 0.0,
            pre_gain: 0.0,
            pre_target: 0.0,
            early_gain: 0.0,
            late_gain: 0.0,
            diffusion: 0.0,
            direct: [0.0; 4],
            current: [0.0; 4],
            output: [0.0; 4],
            history: [0.0; 4],
        };
        s.update(p)?;
        Ok(s)
    }

    pub fn update(&mut self, p: &Reverb3dParam) -> Result<(), Fault> {
        check(p)?;
        self.p = *p;
        let (khz, rate) = (p.sample_rate / 1000, p.sample_rate as f32);
        self.history = [0.0; 4];
        self.pre_previous = 0.0;
        self.early_gain = gain10((p.room_gain + p.reflections_gain).min(5000.0) / 2000.0);
        self.late_gain = gain10((p.room_gain + p.reverb_gain).min(5000.0) / 2000.0);
        let hf = gain10(p.room_hf / 2000.0);
        (self.pre_gain, self.pre_target) = (0.0, 1.0);
        if hf < 1.0 {
            let a = 1.0 - hf;
            let b = 2.0 - 2.0 * hf * radians(256.0 * p.hf_reference / rate).cos();
            self.pre_gain = (b - (b * b - 4.0 * a * a).sqrt()) / (2.0 * a);
            self.pre_target = 1.0 - self.pre_gain;
        }
        self.reflection_time = sample_count(khz, 1000.0 * (p.reflection_delay + p.reverb_delay)).min(self.pre.cap());
        self.diffusion = 0.6 * p.diffusion * 0.01;
        for i in 0..4 {
            self.fdn[i].set(sample_count(khz, FDN_MIN[i] + p.density / 100.0 * (FDN_MAX[i] - FDN_MIN[i])))?;
            let n = (self.fdn[i].delay + self.allpass1[i].delay + self.allpass2[i].delay) as f32;
            let a = -60.0 * n / (p.decay_time * rate);
            let b = a / p.hf_decay_ratio;
            let angle = radians(128.0 * 0.5 * p.hf_reference / rate);
            // Two calls: LLVM would make one sincosf of them, which on Windows is not the C library's but MinGW's own,
            // with other last bits.
            let c = angle.cos() / black_box(angle).sin();
            let d = gain10((b - a) / 40.0);
            let e = gain10((b + a) / 40.0) * HALF_POWER;
            // A reference frequency of 0 puts c at infinity, where the C code got NaN, and NaN from the reverb on: the
            // three have limits there.
            [self.direct[i], self.current[i], self.output[i]] = if c.is_infinite() {
                [e * d, -(e * d), 1.0]
            } else {
                [e * (d * c + 1.0) / (c + d), e * (1.0 - d * c) / (c + d), (c - d) / (c + d)]
            };
        }
        for (time, early) in self.early_time.iter_mut().zip(EARLY_TIME) {
            let ms = p.reflection_delay * 1000.0 + early * 1000.0 * (p.reverb_delay * 0.9998 + 0.02);
            *time = sample_count(khz, ms).min(self.pre.cap());
        }
        Ok(())
    }

    pub fn channels(&self) -> usize {
        self.p.channels.into()
    }

    pub fn process(&mut self, input: &[Channel; CHANNELS], output: &[Channel; CHANNELS]) {
        const STEREO: [usize; 20] = [0, 0, 0, 1, 1, 1, 1, 0, 0, 0, 1, 1, 1, 0, 0, 0, 0, 1, 1, 1];
        const QUAD: [usize; 20] = [0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 1, 1, 1, 0, 0, 0, 0, 3, 3, 3];
        // Preserves the reference's legacy surround channel ordering (L,R,BL,BR,C,LFE).
        const SURROUND: [usize; 20] = [4, 5, 0, 5, 0, 5, 1, 5, 1, 5, 1, 5, 1, 5, 2, 5, 2, 5, 2, 5];
        match self.p.channels {
            1 => self.run::<1>(input, output, &[0; 20]),
            2 => self.run::<2>(input, output, &STEREO),
            4 => self.run::<4>(input, output, &QUAD),
            _ => self.run::<6>(input, output, &SURROUND),
        }
    }

    /// map: the channel each early reflection goes to.
    fn run<const N: usize>(&mut self, input: &[Channel; CHANNELS], output: &[Channel; CHANNELS], map: &[usize; 20]) {
        let (input, output, len) = frame::<N>(input, output);
        let dry_gain = self.p.dry_gain;
        for k in 0..len {
            let tap = self.pre.tap(self.reflection_time);
            let mut early = [0f32; CHANNELS];
            for ((&back, &gain), &out) in self.early_time.iter().zip(&EARLY_GAIN).zip(map) {
                let x = self.pre.tap(back) * gain;
                early[out] += x;
                if N == 6 {
                    early[out] += x;
                }
            }
            let dry: [f32; N] = std::array::from_fn(|c| input[c][k].get());
            let sum = dry.iter().fold(0.0, |sum, x| sum + x);
            self.pre_previous = sum * self.pre_target + self.pre_previous * self.pre_gain;
            self.pre.update(self.pre_previous);
            let mut fb = [0f32; 4];
            for i in 0..4 {
                let x = self.fdn[i].oldest();
                fb[i] = x * self.direct[i] + self.history[i];
                self.history[i] = x * self.current[i] + fb[i] * self.output[i];
            }
            let feedback = [fb[2] + fb[1], -fb[0] - fb[3], fb[0] - fb[3], fb[1] - fb[2]];
            let mut v = [0f32; 4];
            for i in 0..4 {
                let first = self.allpass1[i].allpass(tap * self.late_gain + feedback[i], self.diffusion);
                v[i] = self.allpass2[i].allpass(first, -0.9 * self.diffusion);
                self.fdn[i].update(v[i]);
            }
            for c in 0..N {
                let early = early[c] * self.early_gain;
                // The centre adds to what the buffer holds, which for a buffer of its own is the frame's mix.
                output[c][k].set(if N == 6 && c == 4 {
                    let center = self.center.update((v[2] - v[3]) * 0.5);
                    output[c][k].get() + (early + center + dry[c] * dry_gain)
                } else {
                    early + v[if c == 5 { 3 } else { c }] + dry[c] * dry_gain
                });
            }
            if N == 1 {
                output[0][k].set(output[0][k].get() + v[1]);
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::super::testing::{no_memory, run, silence};
    use super::*;

    fn param(channels: u16) -> Reverb3dParam {
        Reverb3dParam {
            channel_max: 6,
            channels,
            sample_rate: 48000,
            room_hf: -100.0,
            hf_reference: 5000.0,
            decay_time: 1.0,
            hf_decay_ratio: 0.5,
            diffusion: 100.0,
            reflection_delay: 0.01,
            reverb_delay: 0.01,
            density: 100.0,
            ..Default::default()
        }
    }

    fn level(b: &[Vec<f32>]) -> f32 {
        b.iter().flatten().fold(0f32, |m, v| m.max(v.abs()))
    }

    #[test]
    fn echoes_and_ends() {
        for channels in [1, 2, 4, 6] {
            let mut s = Reverb3d::new(&param(channels), silence).unwrap();
            let n = channels.into();
            let first = run(n, 9600, |_, k| f32::from(u8::from(k == 0)), |i, o| s.process(i, o));
            assert!(level(&first) > 0.01, "{channels} channels");
            (0..20).for_each(|_| drop(run(n, 9600, |_, _| 0.0, |i, o| s.process(i, o))));
            let last = run(n, 9600, |_, _| 0.0, |i, o| s.process(i, o));
            assert!(level(&last) < level(&first) / 1000.0, "{channels} channels, 4 s later");
        }
    }

    /// The longest delays at every rate: none is past the line it is in.
    #[test]
    fn stays_in_its_lines() {
        for khz in 1..=192 {
            for reflection_delay in [0.0, 0.4] {
                let p = Reverb3dParam { sample_rate: khz * 1000, reflection_delay, reverb_delay: 0.0, ..param(6) };
                let mut s = Reverb3d::new(&p, silence).unwrap();
                run(6, 60, |c, k| (c + k) as f32, |i, o| s.process(i, o));
            }
        }
        // a rate the lines were not made for: the delays that fit are taken, one that does not is a fault
        let mut s = Reverb3d::new(&param(2), silence).unwrap();
        let faster = Reverb3dParam { sample_rate: 192_000, reflection_delay: 0.39, density: 0.0, ..param(2) };
        assert_eq!(s.update(&faster), Ok(()));
        run(2, 30000, |c, k| (c + k) as f32, |i, o| s.process(i, o));
        assert_eq!(s.update(&Reverb3dParam { density: 100.0, ..faster }), Err(c"reverb delay exceeds capacity"));
    }

    #[test]
    fn no_reference_frequency_is_a_number() {
        for hf_reference in [0.0, -0.0] {
            let mut s = Reverb3d::new(&Reverb3dParam { hf_reference, ..param(2) }, silence).unwrap();
            let out = run(2, 9600, |_, k| f32::from(u8::from(k == 0)), |i, o| s.process(i, o));
            assert!(out.iter().flatten().all(|v| v.is_finite()));
        }
    }

    #[test]
    fn parameters_no_reverb_has() {
        let odd = [
            param(3),
            Reverb3dParam { sample_rate: 999, ..param(1) },
            Reverb3dParam { sample_rate: 192_001, ..param(1) },
            Reverb3dParam { decay_time: 0.0, ..param(1) },
            Reverb3dParam { hf_decay_ratio: f32::NAN, ..param(1) },
            Reverb3dParam { density: 100.1, ..param(1) },
            Reverb3dParam { reflection_delay: -0.1, ..param(1) },
            Reverb3dParam { reverb_delay: 0.41, ..param(1) },
        ];
        for p in odd {
            assert_eq!(Reverb3d::new(&p, silence).err(), Some(c"invalid reverb3d parameters"));
        }
        assert_eq!(Reverb3d::new(&param(1), no_memory).err(), Some(c"reverb delay allocation"));
    }
}
