//! Delay, standard reverb and compressor (runtime/audio_effects.h), ported from Ryujinx.Audio (see mod.rs).

use super::{CHANNELS, Channel, Fault, HALF_POWER, Silence, channels_ok, frame, gain10, sample_count};

const Q14: f32 = 16384.0; // the wire's fixed point: 14 fraction bits

// The wire layouts, as in audio_effects.h.

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct DelayParam {
    pub input: [u8; 6],
    pub output: [u8; 6],
    pub channel_max: u16,
    pub channels: u16,
    pub delay_max: u32,
    pub delay: u32,
    pub sample_rate: u32,
    pub in_gain: u32,
    pub feedback: u32,
    pub out_gain: u32,
    pub dry_gain: u32,
    pub spread: u32,
    pub lowpass: u32,
    pub status: u8,
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct ReverbParam {
    pub input: [u8; 6],
    pub output: [u8; 6],
    pub channel_max: u16,
    pub channels: u16,
    pub sample_rate: i32,
    pub early_mode: i32,
    pub early_gain: i32,
    pub pre_delay: i32,
    pub late_mode: i32,
    pub late_gain: i32,
    pub decay: i32,
    pub hf_decay: i32,
    pub coloration: i32,
    pub reverb_gain: i32,
    pub out_gain: i32,
    pub dry_gain: i32,
    pub status: u8,
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct CompressorParam {
    pub input: [u8; 6],
    pub output: [u8; 6],
    pub channel_max: u16,
    pub channels: u16,
    pub sample_rate: i32,
    pub threshold: f32,
    pub ratio: f32,
    pub attack_time: i32,
    pub release_time: i32,
    pub input_gain: f32,
    pub attack: f32,
    pub release: f32,
    pub output_gain: f32,
    pub status: u8,
    pub makeup: u8,
    pub statistics: u8,
    pub reset_statistics: u8,
}

const _: () = assert!(
    std::mem::offset_of!(DelayParam, status) == 52
        && std::mem::offset_of!(ReverbParam, status) == 64
        && std::mem::offset_of!(CompressorParam, status) == 52
        && std::mem::size_of::<CompressorParam>() == 56
);

/// An effect's parameters by its wire type (3, 4 and 9).
#[derive(Clone, Copy)]
pub enum Param {
    Delay(DelayParam),
    Reverb(ReverbParam),
    Compressor(CompressorParam),
}

#[allow(clippy::large_enum_variant)] // each is made once, on the heap
pub enum Effect {
    Delay(Delay),
    Reverb(Reverb),
    Compressor(Compressor),
}

impl Effect {
    /// The effect in its first state; a fault for parameters no effect can have, or without memory.
    pub fn new(param: &Param, revision: u32, silence: Silence) -> Result<Self, Fault> {
        Ok(match param {
            Param::Delay(p) => Effect::Delay(Delay::new(p, silence)?),
            Param::Reverb(p) => Effect::Reverb(Reverb::new(p, revision, silence)?),
            Param::Compressor(p) => Effect::Compressor(Compressor::new(p)?),
        })
    }

    pub fn channels(&self) -> usize {
        match self {
            Effect::Delay(e) => e.p.channels.into(),
            Effect::Reverb(e) => e.p.channels.into(),
            Effect::Compressor(e) => e.p.channels.into(),
        }
    }

    pub fn process(&mut self, input: &[Channel; CHANNELS], output: &[Channel; CHANNELS]) {
        match self {
            Effect::Delay(e) => e.process(input, output),
            Effect::Reverb(e) => e.process(input, output),
            Effect::Compressor(e) => e.process(input, output),
        }
    }

    /// What the game reads back of a compressor: the loudest mean square, the lowest gain, each channel's last level.
    pub fn statistics(&self) -> Option<[f32; 8]> {
        let Effect::Compressor(c) = self else { return None };
        let [a, b, c0, d, e, f] = c.stats_last;
        Some([c.stats_mean, c.stats_min, a, b, c0, d, e, f])
    }
}

/// A ring of `count` slots. The reference DelayLine wraps its cursor at CurrentSampleCount-1 while its taps index
/// modulo CurrentSampleCount, so once per turn every tap reads a slot that is never written (a one-sample dropout per
/// tap, audible as grain). The cursor and the taps share one ring length here; each delay is one sample longer than the
/// reference. at < max(count, 1) and count < data.len() always.
#[derive(Default)]
struct Line {
    data: Vec<f32>,
    count: usize,
    at: usize,
}

impl Line {
    fn new(khz: u32, ms: f32, silence: Silence) -> Result<Self, Fault> {
        let max = sample_count(khz, ms);
        let data = silence(max + 1).filter(|d| d.len() == max + 1).ok_or(c"audio effect delay allocation")?;
        Ok(Line { data, count: max, at: 0 })
    }

    fn max(&self) -> usize {
        self.data.len() - 1
    }

    fn set(&mut self, n: usize) {
        self.count = n.min(self.max());
        self.at = 0;
    }

    fn read(&self) -> f32 {
        self.data[self.at]
    }

    /// Puts v in for the oldest sample, which it returns.
    fn update(&mut self, v: f32) -> f32 {
        let old = std::mem::replace(&mut self.data[self.at], v);
        self.at += 1;
        if self.at >= self.count {
            self.at = 0;
        }
        old
    }

    /// The slot `back` (less than count) before the cursor.
    fn tap(&self, back: usize) -> f32 {
        let i = self.at + self.count - back;
        self.data[if i >= self.count { i - self.count } else { i }]
    }
}

// ---- delay

pub struct Delay {
    p: DelayParam,
    line: [Line; CHANNELS],
    history: [f32; CHANNELS],
}

fn delay_khz(p: &DelayParam) -> u32 {
    (p.sample_rate >> 14) / 1000
}

fn delay_check(p: &DelayParam) -> Result<(), Fault> {
    let ok = channels_ok(p.channels)
        && p.channel_max >= p.channels
        && (1..=192).contains(&delay_khz(p))
        && p.delay_max <= 20000
        && p.delay <= p.delay_max;
    if ok { Ok(()) } else { Err(c"audio delay parameters") }
}

impl Delay {
    fn new(p: &DelayParam, silence: Silence) -> Result<Self, Fault> {
        delay_check(p)?;
        let mut line: [Line; CHANNELS] = Default::default();
        for l in &mut line[..p.channels.into()] {
            *l = Line::new(delay_khz(p), p.delay_max as f32, silence)?;
            l.set(sample_count(delay_khz(p), p.delay as f32));
        }
        Ok(Delay { p: *p, line, history: [0.0; CHANNELS] })
    }

    pub fn update(&mut self, p: &DelayParam) -> Result<(), Fault> {
        delay_check(p)?;
        if (p.channels, p.sample_rate, p.delay_max) != (self.p.channels, self.p.sample_rate, self.p.delay_max) {
            return Err(c"audio delay requires reset");
        }
        self.p = *p;
        Ok(())
    }

    fn process(&mut self, input: &[Channel; CHANNELS], output: &[Channel; CHANNELS]) {
        match self.p.channels {
            1 => self.run::<1>(input, output),
            2 => self.run::<2>(input, output),
            4 => self.run::<4>(input, output),
            _ => self.run::<6>(input, output),
        }
    }

    fn run<const N: usize>(&mut self, input: &[Channel; CHANNELS], output: &[Channel; CHANNELS]) {
        // The two channels whose delayed samples each channel hears besides its own.
        const QUAD: [[usize; 2]; 4] = [[1, 2], [0, 3], [0, 3], [1, 2]];
        const SURROUND: [[usize; 2]; 6] = [[2, 4], [2, 5], [0, 1], [3, 3], [0, 5], [1, 4]];
        let q14 = |v: u32| v as f32 / Q14;
        let (fb, spread) = (q14(self.p.feedback), q14(self.p.spread));
        let base = (1.0 - spread) * fb * 0.98;
        let cross = spread * fb * 0.98 / if N >= 4 { 2.0 } else { 1.0 };
        let lp = 0.95 * q14(self.p.lowpass);
        let (in_gain, dry, wet) = (q14(self.p.in_gain), q14(self.p.dry_gain), q14(self.p.out_gain));
        let (input, output, len) = frame::<N>(input, output);
        for k in 0..len {
            let x: [f32; N] = std::array::from_fn(|c| input[c][k].get() * 64.0);
            let d: [f32; N] = std::array::from_fn(|c| self.line[c].read());
            for c in 0..N {
                let mut feedback = if N == 1 || (N == 6 && c == 3) { d[c] * fb } else { d[c] * base };
                if N == 2 {
                    feedback += d[1 - c] * cross;
                } else if N >= 4 && !(N == 6 && c == 3) {
                    let [a, b] = if N == 4 { QUAD[c] } else { SURROUND[c] };
                    feedback += (d[a] + d[b]) * cross;
                }
                let v = x[c] * in_gain + feedback;
                let z = lp * self.history[c] + v * (1.0 - lp);
                self.history[c] = z;
                self.line[c].update(z);
                output[c][k].set((x[c] * dry + d[c] * wet) / 64.0);
            }
        }
    }
}

// ---- standard reverb

#[allow(clippy::excessive_precision)] // the reference's digits
const FDN_TIME: [[f32; 4]; 4] = [
    [53.953247, 79.192566, 116.238770, 130.615295],
    [53.953247, 79.192566, 116.238770, 170.615295],
    [5.0, 10.0, 5.0, 10.0],
    [47.03, 71.0, 103.0, 170.0],
];
const DECAY_TIME: [[f32; 4]; 4] =
    [[7.0, 9.0, 13.0, 17.0], [7.0, 9.0, 13.0, 17.0], [1.0, 1.0, 1.0, 1.0], [7.0, 7.0, 13.0, 9.0]];
// Early reflections are indexed by EarlyMode. These are Ryujinx.Audio's five tables; its own version reads the first
// row for every mode.
const EARLY_TIME: [[f32; 10]; 5] = [
    [0.0, 3.5, 2.8, 3.9, 2.7, 13.4, 7.9, 8.4, 9.9, 12.0],
    [0.0, 11.8, 5.5, 11.2, 10.4, 38.1, 22.2, 29.6, 21.2, 24.8],
    [0.0, 41.5, 20.5, 41.3, 0.0, 29.5, 33.8, 45.2, 46.8, 0.0],
    [33.1, 43.3, 22.8, 37.9, 14.9, 35.3, 17.9, 34.2, 0.0, 43.3],
    [0.0; 10],
];
const EARLY_GAIN: [[f32; 10]; 5] = [
    [0.70, 0.68, 0.70, 0.68, 0.70, 0.68, 0.70, 0.68, 0.68, 0.68],
    [0.70, 0.68, 0.70, 0.68, 0.70, 0.68, 0.68, 0.68, 0.68, 0.68],
    [0.50, 0.70, 0.70, 0.68, 0.50, 0.68, 0.68, 0.70, 0.68, 0.0],
    [0.93, 0.92, 0.87, 0.86, 0.94, 0.81, 0.80, 0.77, 0.76, 0.65],
    [0.0; 10],
];
const PRE_TIME: [f32; 5] = [12.5, 40.0, 50.0, 50.0, 0.0];

pub struct Reverb {
    p: ReverbParam,
    fdn: [Line; 4],
    decay: [Line; 4],
    pre: Line,
    center: Line,
    history: [f32; 4],
    direct: [f32; 4],
    previous: [f32; 4],
    decay_rate: f32,
    early_back: [usize; 10], // slots behind pre's cursor, less than its count
    late_back: usize,
    early_gain: [f32; 10],
}

fn reverb_check(p: &ReverbParam) -> Result<(), Fault> {
    let ok = channels_ok(p.channels)
        && p.channel_max >= p.channels
        && (16384..=192 * 16384).contains(&p.sample_rate)
        && (0..=4).contains(&p.early_mode)
        && (0..=3).contains(&p.late_mode)
        && p.decay > 0
        && p.hf_decay > 0
        && p.pre_delay >= 0;
    if ok { Ok(()) } else { Err(c"audio standard reverb parameters") }
}

impl Reverb {
    fn new(p: &ReverbParam, revision: u32, silence: Silence) -> Result<Self, Fault> {
        reverb_check(p)?;
        let khz = p.sample_rate as u32 >> 14;
        let line = |ms| Line::new(khz, ms, silence);
        let four = |[a, b, c, d]: [f32; 4]| Ok([line(a)?, line(b)?, line(c)?, line(d)?]);
        let mut s = Reverb {
            p: *p,
            fdn: four(FDN_TIME[1])?, // the longest times of any mode
            decay: four(DECAY_TIME[1])?,
            pre: line(if revision >= 3 { 350.0 } else { 150.0 })?,
            center: line(5.0)?,
            history: [0.0; 4],
            direct: [0.0; 4],
            previous: [0.0; 4],
            decay_rate: 0.0,
            early_back: [0; 10],
            late_back: 0,
            early_gain: [0.0; 10],
        };
        s.update(&ReverbParam { status: 0, ..*p })?;
        Ok(s)
    }

    pub fn update(&mut self, p: &ReverbParam) -> Result<(), Fault> {
        reverb_check(p)?;
        if p.channels != self.p.channels {
            return Err(c"audio reverb requires reset");
        }
        self.p = *p;
        if p.status >= 2 {
            return Ok(());
        }
        let khz = p.sample_rate as u32 >> 14;
        let (early, late) = (p.early_mode as usize, p.late_mode as usize);
        let pre_ms = p.pre_delay as f32 / Q14;
        let ring = self.pre.count; // always all of it, at least 150 slots
        for i in 0..10 {
            let n = sample_count(khz, EARLY_TIME[early][i] + pre_ms).min(ring) + 1;
            self.early_back[i] = n % ring;
            self.early_gain[i] = EARLY_GAIN[early][i] * (p.early_gain as f32 / Q14);
        }
        if p.channels == 2 {
            self.early_gain[4] *= 0.5;
            self.early_gain[5] *= 0.5;
        }
        // One slot nearer than the pre-delay: process has moved the cursor on by then.
        let n = sample_count(khz, PRE_TIME[early] + pre_ms).min(ring - 1);
        self.late_back = (n + ring - 1) % ring;
        let (decay, hf) = (p.decay as f32 / Q14, p.hf_decay as f32 / Q14);
        let co = ((1280.0 / khz as f32) * (std::f32::consts::PI / 180.0)).cos();
        self.decay_rate = 0.6 * (1.0 - p.coloration as f32 / Q14);
        for i in 0..4 {
            self.fdn[i].set(sample_count(khz, FDN_TIME[late][i]));
            self.decay[i].set(sample_count(khz, DECAY_TIME[late][i]));
            let a = -3.0 * (self.fdn[i].count + self.decay[i].count) as f32;
            let b = a / (decay * khz as f32);
            let mut c = 0.0;
            if hf < 0.995 {
                let e = gain10(((1.0 / hf - 1.0) * 2.0) / 100.0 * (b / 10.0));
                let (f, g) = (1.0 - e, 2.0 - e * 2.0 * co);
                // A decay of hours damps nothing over one line: f is 0, and the C code got NaN from 0 / 0.
                if f != 0.0 {
                    c = (g - (g * g - f * f * 4.0).sqrt()) / (f * 2.0);
                }
            }
            self.direct[i] = gain10(b / 1000.0) * (1.0 - c) * HALF_POWER;
            self.previous[i] = c;
            self.history[i] = 0.0;
        }
        Ok(())
    }

    fn process(&mut self, input: &[Channel; CHANNELS], output: &[Channel; CHANNELS]) {
        match self.p.channels {
            1 => self.run::<1>(input, output, [0; 10]),
            2 => self.run::<2>(input, output, [0, 0, 1, 1, 0, 1, 0, 0, 1, 1]),
            4 => self.run::<4>(input, output, [0, 0, 1, 1, 0, 1, 2, 2, 3, 3]),
            _ => self.run::<6>(input, output, [0, 0, 1, 1, 4, 4, 2, 2, 3, 3]),
        }
    }

    /// early: the channel each early reflection goes to.
    fn run<const N: usize>(&mut self, input: &[Channel; CHANNELS], output: &[Channel; CHANNELS], early: [usize; 10]) {
        const FEEDBACK_STEREO: [usize; 4] = [2, 0, 3, 1];
        const OUTPUT_STEREO: [usize; 4] = [0, 0, 1, 1];
        let q14 = |v: i32| v as f32 / Q14;
        let (send, late_gain) = (q14(self.p.reverb_gain), q14(self.p.late_gain));
        let (wet, dry) = (q14(self.p.out_gain), q14(self.p.dry_gain));
        let (input, output, len) = frame::<N>(input, output);
        for k in 0..len {
            let mut y = [0f32; CHANNELS];
            for ((&back, &gain), &out) in self.early_back.iter().zip(&self.early_gain).zip(&early) {
                let tap = self.pre.tap(back) * gain;
                y[out] += tap;
                if N == 6 {
                    y[5] += tap;
                }
            }
            if N == 6 {
                y[5] *= 0.2;
            }
            let x: [f32; N] = std::array::from_fn(|c| input[c][k].get() * 64.0);
            self.pre.update(x.iter().fold(0.0, |sum, x| sum + x * send));
            let late = self.pre.tap(self.late_back) * late_gain;
            let mut v = [0f32; 4];
            for i in 0..4 {
                v[i] = self.fdn[i].read() * self.direct[i] + self.history[i] * self.previous[i];
                self.history[i] = v[i];
            }
            let fb = [v[2] + v[1], -v[0] - v[3], v[0] - v[3], v[1] - v[2]];
            for i in 0..4 {
                let z = fb[i] + late - self.decay_rate * self.decay[i].read();
                v[i] = self.decay[i].update(z) + z * self.decay_rate;
                self.fdn[i].update(v[i]);
            }
            match N {
                1 => y[0] = v.iter().fold(y[0], |y, v| y + v),
                2 => (0..4).for_each(|i| y[OUTPUT_STEREO[i]] += v[FEEDBACK_STEREO[i]]),
                _ => (0..4).for_each(|i| y[i] += v[i]),
            }
            if N == 6 {
                y[5] += v[3];
                y[4] += self.center.update((v[2] - v[3]) * 0.5);
            }
            for c in 0..N {
                output[c][k].set((y[c] * wet + x[c] * dry) / 64.0);
            }
        }
    }
}

// ---- compressor

pub struct Compressor {
    p: CompressorParam,
    input_mean: f32,
    gain_mean: f32,
    last_target: f32,
    last_alpha: f32,
    output_gain: f32,
    stats_min: f32,
    stats_mean: f32,
    stats_last: [f32; CHANNELS],
}

fn compressor_check(p: &CompressorParam) -> Result<(), Fault> {
    let unit = |v: f32| (0.0..=1.0).contains(&v);
    let ok = channels_ok(p.channels)
        && p.channel_max >= p.channels
        && p.threshold.is_finite()
        && p.ratio > 0.0
        && p.ratio.is_finite()
        && unit(p.input_gain)
        && unit(p.attack)
        && unit(p.release)
        && p.output_gain.is_finite();
    if ok { Ok(()) } else { Err(c"audio compressor parameters") }
}

/// The smaller one, a when they are equal, the number when one is NaN: fminf with the order of its answers fixed.
fn least(a: f32, b: f32) -> f32 {
    if b < a || a.is_nan() { b } else { a }
}

impl Compressor {
    fn new(p: &CompressorParam) -> Result<Self, Fault> {
        let mut s = Compressor {
            p: *p,
            input_mean: 0.0,
            gain_mean: 1.0,
            last_target: 1.0,
            last_alpha: 0.0,
            output_gain: 0.0,
            stats_min: 1.0,
            stats_mean: 0.0,
            stats_last: [0.0; CHANNELS],
        };
        s.update(&CompressorParam { status: 0, ..*p })?;
        Ok(s)
    }

    pub fn update(&mut self, p: &CompressorParam) -> Result<(), Fault> {
        compressor_check(p)?;
        if p.channels != self.p.channels {
            return Err(c"audio compressor requires reset");
        }
        self.p = *p;
        if p.status < 2 {
            self.last_alpha = p.attack;
            let makeup = if p.makeup != 0 { p.threshold * 0.5 * (1.0 / p.ratio - 1.0) - 3.0 } else { 0.0 };
            self.output_gain = 10f32.powf((p.output_gain + makeup) / 20.0);
        }
        Ok(())
    }

    fn process(&mut self, input: &[Channel; CHANNELS], output: &[Channel; CHANNELS]) {
        match self.p.channels {
            1 => self.run::<1>(input, output),
            2 => self.run::<2>(input, output),
            4 => self.run::<4>(input, output),
            _ => self.run::<6>(input, output),
        }
    }

    fn run<const N: usize>(&mut self, input: &[Channel; CHANNELS], output: &[Channel; CHANNELS]) {
        let p = &self.p;
        if p.reset_statistics != 0 {
            (self.stats_min, self.stats_mean, self.stats_last) = (1.0, 0.0, [0.0; CHANNELS]);
        }
        let slope = 1.0 / p.ratio;
        let (input, output, len) = frame::<N>(input, output);
        for k in 0..len {
            let x: [f32; N] = std::array::from_fn(|c| input[c][k].get());
            let mean = x.iter().fold(0.0, |sum, x| sum + x * x) / N as f32;
            self.input_mean += p.input_gain * (mean - self.input_mean);
            let db = 10.0 * self.input_mean.max(1e-10).log10();
            let mut z = 1.0;
            if db >= p.threshold - 1.5 {
                let g = if db >= p.threshold + 1.5 {
                    (slope - 1.0) * (db - p.threshold)
                } else {
                    (db - p.threshold + 1.5) * (db - p.threshold + 1.5) * (-(1.0 - slope) / 6.0)
                };
                z = 10f32.powf(g / 20.0);
            }
            let diff = self.last_target - z;
            let (alpha, target) = if diff > 0.08 {
                (p.attack, z)
            } else if diff < -0.08 {
                (p.release, z)
            } else {
                (self.last_alpha, if (self.gain_mean - z).abs() >= 0.001 { self.last_target } else { z })
            };
            self.gain_mean += alpha * (z - self.gain_mean);
            self.last_target = target;
            self.last_alpha = alpha;
            for c in 0..N {
                output[c][k].set(x[c] * self.gain_mean * self.output_gain);
                self.stats_last[c] = x[c].abs();
            }
            self.stats_min = least(self.stats_min, self.gain_mean * self.output_gain);
            self.stats_mean = self.stats_mean.max(mean);
        }
    }
}

#[cfg(test)]
mod tests {
    use super::super::testing::{no_memory, run, silence};
    use super::*;

    fn delay_param(channels: u16) -> DelayParam {
        DelayParam {
            channel_max: 6,
            channels,
            delay_max: 10,
            delay: 2,
            sample_rate: 8000 << 14,
            in_gain: 16384,
            out_gain: 16384,
            dry_gain: 8192,
            ..Default::default()
        }
    }

    fn reverb_param(channels: u16) -> ReverbParam {
        ReverbParam {
            channel_max: 6,
            channels,
            sample_rate: 48 << 14,
            early_mode: 1,
            early_gain: 16384,
            pre_delay: 0,
            late_mode: 1,
            late_gain: 16384,
            decay: 16384,
            hf_decay: 8192,
            coloration: 8192,
            reverb_gain: 16384,
            out_gain: 16384,
            dry_gain: 0,
            ..Default::default()
        }
    }

    fn compressor_param() -> CompressorParam {
        CompressorParam {
            channel_max: 2,
            channels: 1,
            threshold: -20.0,
            ratio: 4.0,
            input_gain: 1.0,
            attack: 1.0,
            release: 1.0,
            ..Default::default()
        }
    }

    fn fault(param: &Param) -> Option<Fault> {
        Effect::new(param, 9, silence).err()
    }

    fn impulse(c: usize, k: usize) -> f32 {
        if c == 0 && k == 0 { 1.0 } else { 0.0 }
    }

    #[test]
    fn a_delay_of_its_length() {
        let mut e = Effect::new(&Param::Delay(delay_param(1)), 9, silence).unwrap();
        let out = run(1, 40, impulse, |i, o| e.process(i, o));
        assert_eq!((out[0][0], out[0][16]), (0.5, 1.0), "dry, then 2 ms at 8 kHz later the echo");
        assert_eq!(out[0].iter().filter(|&&v| v != 0.0).count(), 2, "without feedback one echo");
    }

    #[test]
    fn a_delay_crosses_over() {
        let p = DelayParam { feedback: 16384, spread: 16384, dry_gain: 0, ..delay_param(2) };
        let mut e = Effect::new(&Param::Delay(p), 9, silence).unwrap();
        let out = run(2, 64, impulse, |i, o| e.process(i, o));
        assert_eq!((out[0][16], out[1][16]), (1.0, 0.0));
        assert_eq!((out[0][32], out[1][32]), (0.0, 0.98), "the second echo is on the other side");
    }

    #[test]
    fn delays_of_nothing() {
        for (delay_max, delay) in [(0, 0), (1, 0)] {
            let p = DelayParam { delay_max, delay, ..delay_param(6) };
            let mut e = Effect::new(&Param::Delay(p), 9, silence).unwrap();
            let out = run(6, 8, impulse, |i, o| e.process(i, o));
            assert_eq!(out[0][1], 1.0, "one sample is the least");
        }
    }

    #[test]
    fn parameters_no_delay_has() {
        let odd = [
            DelayParam { channels: 3, ..delay_param(1) },
            DelayParam { channel_max: 1, ..delay_param(2) },
            DelayParam { sample_rate: 999 << 14, ..delay_param(1) },
            DelayParam { sample_rate: 193_000 << 14, ..delay_param(1) },
            DelayParam { delay_max: 20001, ..delay_param(1) },
            DelayParam { delay: 11, ..delay_param(1) },
        ];
        for p in odd {
            assert_eq!(fault(&Param::Delay(p)), Some(c"audio delay parameters"));
        }
        let Ok(Effect::Delay(mut e)) = Effect::new(&Param::Delay(delay_param(2)), 9, silence) else { panic!() };
        assert_eq!(e.update(&delay_param(4)), Err(c"audio delay requires reset"));
        assert_eq!(e.update(&DelayParam { delay_max: 11, ..delay_param(2) }), Err(c"audio delay requires reset"));
        assert_eq!(e.update(&DelayParam { delay: 5, ..delay_param(2) }), Ok(()), "kept until a reset");
    }

    #[test]
    fn a_reverb_echoes_and_ends() {
        for channels in [1, 2, 4, 6] {
            let mut e = Effect::new(&Param::Reverb(reverb_param(channels)), 9, silence).unwrap();
            let n = channels.into();
            let first = run(n, 9600, impulse, |i, o| e.process(i, o));
            let level = |b: &Vec<Vec<f32>>| b.iter().flatten().fold(0f32, |m, v| m.max(v.abs()));
            assert!(level(&first) > 0.01, "{channels} channels");
            (0..20).for_each(|_| drop(run(n, 9600, |_, _| 0.0, |i, o| e.process(i, o))));
            let last = run(n, 9600, |_, _| 0.0, |i, o| e.process(i, o));
            assert!(level(&last) < level(&first) / 1000.0, "{channels} channels, 4 s later");
        }
    }

    /// Every mode at the lowest and highest rate, with the longest delay the wire can name.
    #[test]
    fn a_reverb_stays_in_its_lines() {
        for early_mode in 0..5 {
            for late_mode in 0..4 {
                for (sample_rate, pre_delay) in
                    [(16384, 0), (16384, i32::MAX), (192 * 16384, i32::MAX), (192 * 16384, 0)]
                {
                    let p = ReverbParam { early_mode, late_mode, sample_rate, pre_delay, ..reverb_param(6) };
                    let mut e = Effect::new(&Param::Reverb(p), 1, silence).unwrap();
                    run(6, 300, |c, k| (c + k) as f32, |i, o| e.process(i, o));
                }
            }
        }
        // a rate the lines were not made for
        let Ok(Effect::Reverb(mut e)) = Effect::new(&Param::Reverb(reverb_param(2)), 1, silence) else { panic!() };
        e.update(&ReverbParam { sample_rate: 192 * 16384, pre_delay: 1 << 24, ..reverb_param(2) }).unwrap();
        run(2, 9000, impulse, |i, o| e.process(i, o));
    }

    #[test]
    fn a_reverb_that_never_fades_is_a_number() {
        let p = ReverbParam { decay: i32::MAX, ..reverb_param(2) };
        let mut e = Effect::new(&Param::Reverb(p), 9, silence).unwrap();
        let out = run(2, 9600, impulse, |i, o| e.process(i, o));
        assert!(out.iter().flatten().all(|v| v.is_finite()));
    }

    #[test]
    fn parameters_no_reverb_has() {
        let odd = [
            ReverbParam { sample_rate: 16383, ..reverb_param(1) },
            ReverbParam { sample_rate: -1, ..reverb_param(1) },
            ReverbParam { early_mode: 5, ..reverb_param(1) },
            ReverbParam { early_mode: -1, ..reverb_param(1) },
            ReverbParam { late_mode: 4, ..reverb_param(1) },
            ReverbParam { decay: 0, ..reverb_param(1) },
            ReverbParam { hf_decay: -5, ..reverb_param(1) },
            ReverbParam { pre_delay: -1, ..reverb_param(1) },
            reverb_param(5),
        ];
        for p in odd {
            assert_eq!(fault(&Param::Reverb(p)), Some(c"audio standard reverb parameters"));
        }
    }

    #[test]
    fn a_compressor_turns_loud_down() {
        let mut e = Effect::new(&Param::Compressor(compressor_param()), 9, silence).unwrap();
        let out = run(1, 4, |_, _| 1.0, |i, o| e.process(i, o));
        // 0 dB is 20 over the threshold: a ratio of 4 leaves 5 of them.
        assert!((out[0][3] - 10f32.powf(-15.0 / 20.0)).abs() < 1e-6, "{}", out[0][3]);
        let quiet = run(1, 4, |_, _| 0.01, |i, o| e.process(i, o));
        assert_eq!(quiet[0][3], 0.01);
        let stats = e.statistics().unwrap();
        assert_eq!((stats[0], stats[2], stats[3]), (1.0, 0.01, 0.0));
        assert_eq!(stats[1], out[0][3], "the lowest gain");
    }

    #[test]
    fn parameters_no_compressor_has() {
        let odd = [
            CompressorParam { threshold: f32::NAN, ..compressor_param() },
            CompressorParam { ratio: 0.0, ..compressor_param() },
            CompressorParam { ratio: f32::INFINITY, ..compressor_param() },
            CompressorParam { attack: 1.5, ..compressor_param() },
            CompressorParam { release: f32::NAN, ..compressor_param() },
            CompressorParam { output_gain: f32::NEG_INFINITY, ..compressor_param() },
        ];
        for p in odd {
            assert_eq!(fault(&Param::Compressor(p)), Some(c"audio compressor parameters"));
        }
    }

    #[test]
    fn no_memory_is_a_fault() {
        for p in [Param::Delay(delay_param(1)), Param::Reverb(reverb_param(1))] {
            assert_eq!(Effect::new(&p, 9, no_memory).err(), Some(c"audio effect delay allocation"));
        }
    }

    #[test]
    fn the_smaller_one() {
        assert_eq!((least(1.0, 2.0), least(2.0, 1.0)), (1.0, 1.0));
        assert_eq!((least(f32::NAN, 2.0), least(2.0, f32::NAN)), (2.0, 2.0));
        assert!(least(0.0, -0.0).is_sign_positive() && least(-0.0, 0.0).is_sign_negative());
    }
}
