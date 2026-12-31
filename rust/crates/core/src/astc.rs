//! ASTC LDR decoder ported from LAS Recomp runtime/nvn/astc.c @ da35b83a (MIT, Copyright (c) 2026 Peiikai), by way of
//! runtime/tex_astc.c.
//!
//! 2D only (Khronos Data Format spec, ASTC chapter). Matches ARM astcenc's 8-bit decode bit for bit (the decode_unorm8
//! path its CLI uses for -dl / -ds into 8-bit images): endpoints expand to 16 bits (linear: v * 257, sRGB:
//! v << 8 | 0x80, all four channels), texel = (e0 * (64 - w) + e1 * w + 32) >> 6, output = top 8 bits. Error blocks
//! (illegal encodings, HDR void extents) -> magenta; HDR endpoint modes -> magenta endpoints for that partition only
//! (as astcenc and the spec's LDR profile do).

use std::num::Wrapping;

const MAGENTA: [u8; 4] = [0xFF, 0x00, 0xFF, 0xFF];

// Quantization levels QUANT_2 .. QUANT_256 (index 0..20): bits / trits / quints per level.
const Q_BITS: [u8; 21] = [1, 0, 2, 0, 1, 3, 1, 2, 4, 2, 3, 5, 3, 4, 6, 4, 5, 7, 5, 6, 8];
const Q_TRITS: [u8; 21] = [0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1, 0];
const Q_QUINTS: [u8; 21] = [0, 0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0];
const QUANT_6: usize = 4;

const fn levels(q: usize) -> usize {
    (1 + 2 * Q_TRITS[q] as usize + 4 * Q_QUINTS[q] as usize) << Q_BITS[q]
}

// Unquantization tables indexed by the raw ISE value (trit/quint << bits | bits), generated from the spec's formulas.
// Weights: QUANT_2..QUANT_32 -> 0..64. Colours: QUANT_6..QUANT_192 -> 0..255 (QUANT_256: identity).
#[rustfmt::skip]
const WUNQ_DATA: [u8; 142] = [
    0,64,
    0,32,64,
    0,21,43,64,
    0,16,32,48,64,
    0,64,12,52,25,39,
    0,9,18,27,37,46,55,64,
    0,64,7,57,14,50,21,43,28,36,
    0,64,17,47,5,59,23,41,11,53,28,36,
    0,4,8,12,17,21,25,29,35,39,43,47,52,56,60,64,
    0,64,16,48,3,61,19,45,6,58,23,41,9,55,26,38,13,51,29,35,
    0,64,8,56,16,48,24,40,2,62,11,53,19,45,27,37,5,59,13,51,22,42,30,34,
    0,2,4,6,8,10,12,14,16,18,20,22,24,26,28,30,34,36,38,40,42,44,46,48,50,52,54,56,58,60,62,64,
];
#[rustfmt::skip]
const CUNQ_DATA: [u8; 936] = [
    // 6
    0,255,51,204,102,153,
    // 8
    0,36,73,109,146,182,219,255,
    // 10
    0,255,28,227,56,199,84,171,113,142,
    // 12
    0,255,69,186,23,232,92,163,46,209,116,139,
    // 16
    0,17,34,51,68,85,102,119,136,153,170,187,204,221,238,255,
    // 20
    0,255,67,188,13,242,80,175,27,228,94,161,40,215,107,148,54,201,121,134,
    // 24
    0,255,33,222,66,189,99,156,11,244,44,211,77,178,110,145,22,233,55,200,88,167,121,134,
    // 32
    0,8,16,24,33,41,49,57,66,74,82,90,99,107,115,123,132,140,148,156,165,173,181,189,198,206,214,222,
    231,239,247,255,
    // 40
    0,255,32,223,65,190,97,158,6,249,39,216,71,184,104,151,13,242,45,210,78,177,110,145,19,236,52,203,
    84,171,117,138,26,229,58,197,91,164,123,132,
    // 48
    0,255,16,239,32,223,48,207,65,190,81,174,97,158,113,142,5,250,21,234,38,217,54,201,70,185,86,169,
    103,152,119,136,11,244,27,228,43,212,59,196,76,179,92,163,108,147,124,131,
    // 64
    0,4,8,12,16,20,24,28,32,36,40,44,48,52,56,60,65,69,73,77,81,85,89,93,97,101,105,109,113,117,121,125,
    130,134,138,142,146,150,154,158,162,166,170,174,178,182,186,190,195,199,203,207,211,215,219,223,227,
    231,235,239,243,247,251,255,
    // 80
    0,255,16,239,32,223,48,207,64,191,80,175,96,159,112,143,3,252,19,236,35,220,51,204,67,188,83,172,
    100,155,116,139,6,249,22,233,38,217,54,201,71,184,87,168,103,152,119,136,9,246,25,230,42,213,58,197,
    74,181,90,165,106,149,122,133,13,242,29,226,45,210,61,194,77,178,93,162,109,146,125,130,
    // 96
    0,255,8,247,16,239,24,231,32,223,40,215,48,207,56,199,64,191,72,183,80,175,88,167,96,159,104,151,
    112,143,120,135,2,253,10,245,18,237,26,229,35,220,43,212,51,204,59,196,67,188,75,180,83,172,91,164,
    99,156,107,148,115,140,123,132,5,250,13,242,21,234,29,226,37,218,45,210,53,202,61,194,70,185,78,177,
    86,169,94,161,102,153,110,145,118,137,126,129,
    // 128
    0,2,4,6,8,10,12,14,16,18,20,22,24,26,28,30,32,34,36,38,40,42,44,46,48,50,52,54,56,58,60,62,64,66,68,
    70,72,74,76,78,80,82,84,86,88,90,92,94,96,98,100,102,104,106,108,110,112,114,116,118,120,122,124,
    126,129,131,133,135,137,139,141,143,145,147,149,151,153,155,157,159,161,163,165,167,169,171,173,175,
    177,179,181,183,185,187,189,191,193,195,197,199,201,203,205,207,209,211,213,215,217,219,221,223,225,
    227,229,231,233,235,237,239,241,243,245,247,249,251,253,255,
    // 160
    0,255,8,247,16,239,24,231,32,223,40,215,48,207,56,199,64,191,72,183,80,175,88,167,96,159,104,151,
    112,143,120,135,1,254,9,246,17,238,25,230,33,222,41,214,49,206,57,198,65,190,73,182,81,174,89,166,
    97,158,105,150,113,142,121,134,3,252,11,244,19,236,27,228,35,220,43,212,51,204,59,196,67,188,75,180,
    83,172,91,164,99,156,107,148,115,140,123,132,4,251,12,243,20,235,28,227,36,219,44,211,52,203,60,195,
    68,187,76,179,84,171,92,163,100,155,108,147,116,139,124,131,6,249,14,241,22,233,30,225,38,217,46,
    209,54,201,62,193,70,185,78,177,86,169,94,161,102,153,110,145,118,137,126,129,
    // 192
    0,255,4,251,8,247,12,243,16,239,20,235,24,231,28,227,32,223,36,219,40,215,44,211,48,207,52,203,56,
    199,60,195,64,191,68,187,72,183,76,179,80,175,84,171,88,167,92,163,96,159,100,155,104,151,108,147,
    112,143,116,139,120,135,124,131,1,254,5,250,9,246,13,242,17,238,21,234,25,230,29,226,33,222,37,218,
    41,214,45,210,49,206,53,202,57,198,61,194,65,190,69,186,73,182,77,178,81,174,85,170,89,166,93,162,
    97,158,101,154,105,150,109,146,113,142,117,138,121,134,125,130,2,253,6,249,10,245,14,241,18,237,22,
    233,26,229,30,225,34,221,38,217,42,213,46,209,50,205,54,201,58,197,62,193,66,189,70,185,74,181,78,
    177,82,173,86,169,90,165,94,161,98,157,102,153,106,149,110,145,114,141,118,137,122,133,126,129,
];

/// One row a quantization level from first on, the rows of data one after another; a row's rest is not used.
const fn rows<const W: usize, const N: usize, const D: usize>(first: usize, data: &[u8; D]) -> [[u8; W]; N] {
    let mut t = [[0; W]; N];
    let (mut q, mut at) = (0, 0);
    while q < N {
        let mut i = 0;
        while i < levels(first + q) {
            t[q][i] = data[at];
            at += 1;
            i += 1;
        }
        q += 1;
    }
    assert!(at == D);
    t
}
static WUNQ: [[u8; 32]; 12] = rows(0, &WUNQ_DATA);
static CUNQ: [[u8; 256]; 16] = rows(QUANT_6, &CUNQ_DATA);

// ---- integer sequence encoding

const fn ise_bitcount(count: usize, q: usize) -> usize {
    let mut n = count * Q_BITS[q] as usize;
    if Q_TRITS[q] != 0 {
        n += (8 * count).div_ceil(5);
    }
    if Q_QUINTS[q] != 0 {
        n += (7 * count).div_ceil(3);
    }
    n
}

const fn trits_of(t: u32) -> [u8; 5] {
    let (c, t3, t4) = if t >> 2 & 7 == 7 {
        ((t >> 5 & 7) << 2 | t & 3, 2, 2)
    } else if t >> 5 & 3 == 3 {
        (t & 0x1F, t >> 7 & 1, 2)
    } else {
        (t & 0x1F, t >> 5 & 3, t >> 7 & 1)
    };
    let (t0, t1, t2) = if c & 3 == 3 {
        ((c >> 3 & 1) << 1 | c >> 2 & !(c >> 3) & 1, c >> 4 & 1, 2)
    } else if c >> 2 & 3 == 3 {
        (c & 3, 2, 2)
    } else {
        ((c >> 1 & 1) << 1 | c & !(c >> 1) & 1, c >> 2 & 3, c >> 4 & 1)
    };
    [t0 as u8, t1 as u8, t2 as u8, t3 as u8, t4 as u8]
}

const fn quints_of(q: u32) -> [u8; 3] {
    if q >> 1 & 3 == 3 && q >> 5 & 3 == 0 {
        let q0 = q & 1;
        return [4, 4, (q0 << 2 | (q >> 4 & !q0 & 1) << 1 | q >> 3 & !q0 & 1) as u8];
    }
    let (c, q2) =
        if q >> 1 & 3 == 3 { ((q >> 3 & 3) << 3 | (!(q >> 5) & 3) << 1 | q & 1, 4) } else { (q & 0x1F, q >> 5 & 3) };
    let (q0, q1) = if c & 7 == 5 { (c >> 3 & 3, 4) } else { (c & 7, c >> 3 & 3) };
    [q0 as u8, q1 as u8, q2 as u8]
}

static TRITS: [[u8; 5]; 256] = {
    let mut t = [[0; 5]; 256];
    let mut i = 0;
    while i < 256 {
        t[i] = trits_of(i as u32);
        i += 1;
    }
    t
};
static QUINTS: [[u8; 3]; 128] = {
    let mut t = [[0; 3]; 128];
    let mut i = 0;
    while i < 128 {
        t[i] = quints_of(i as u32);
        i += 1;
    }
    t
};

/// n (<= 32) bits at pos; bits past 127 read as zero.
fn bits(b: u128, pos: usize, n: usize) -> u32 {
    if pos >= 128 { 0 } else { (b >> pos) as u32 & ((1u64 << n) - 1) as u32 }
}

/// Bits taken off one after another, the lowest first; zeros after the last.
struct Reader {
    lo: u64,
    hi: u64,
}

impl Reader {
    fn new(b: u128) -> Self {
        Reader { lo: b as u64, hi: (b >> 64) as u64 }
    }

    /// n < 64
    #[inline(always)]
    fn take(&mut self, n: u32) -> u64 {
        let v = self.lo & ((1 << n) - 1);
        self.lo = self.lo >> n | self.hi << 1 << (63 - n);
        self.hi >>= n;
        v
    }
}

/// Decodes count raw ISE values (tq << bits | bits). A value's group is read whole; the bits a last, shorter group does
/// not have count as zero.
#[inline(always)]
fn ise_decode(r: &mut Reader, count: usize, q: usize, out: &mut [u8; 65]) {
    let nb = u32::from(Q_BITS[q]) & 15;
    let low = (1u64 << nb) - 1;
    if Q_TRITS[q] != 0 {
        const AT: [u32; 6] = [0, 2, 4, 5, 7, 8]; // where a value's part of the 8 trit bits starts
        for (i, o) in out.as_chunks_mut::<5>().0.iter_mut().enumerate().take(count.div_ceil(5)) {
            let k = (count - 5 * i).min(5);
            let g = r.take(k as u32 * nb + AT[k]);
            let t = g >> nb & 3
                | (g >> (2 * nb) & 0xC)
                | (g >> (3 * nb) & 0x10)
                | (g >> (4 * nb) & 0x60)
                | (g >> (5 * nb) & 0x80);
            let t = &TRITS[t as usize & 0xFF];
            for (j, o) in o.iter_mut().enumerate() {
                *o = t[j] << nb | (g >> (j as u32 * nb + AT[j]) & low) as u8;
            }
        }
    } else if Q_QUINTS[q] != 0 {
        const AT: [u32; 4] = [0, 3, 5, 7];
        for (i, o) in out.as_chunks_mut::<3>().0.iter_mut().enumerate().take(count.div_ceil(3)) {
            let k = (count - 3 * i).min(3);
            let g = r.take(k as u32 * nb + AT[k]);
            let v = g >> nb & 7 | (g >> (2 * nb) & 0x18) | (g >> (3 * nb) & 0x60);
            let v = &QUINTS[v as usize & 0x7F];
            for (j, o) in o.iter_mut().enumerate() {
                *o = v[j] << nb | (g >> (j as u32 * nb + AT[j]) & low) as u8;
            }
        }
    } else {
        for o in out.iter_mut().take(count) {
            *o = r.take(nb) as u8;
        }
    }
}

// ---- block mode

struct BlockMode {
    wx: usize,
    wy: usize,
    dual: bool,
    quant: usize,
    wbits: usize,
}

fn block_mode(m: u32, bw: usize, bh: usize) -> Option<BlockMode> {
    let (a, b) = ((m >> 5 & 3) as usize, (m >> 7 & 3) as usize);
    let (mut dual, mut high) = (m >> 10 & 1 != 0, m >> 9 & 1 != 0);
    let (range, wx, wy);
    if m & 3 != 0 {
        range = (m & 3) << 1;
        (wx, wy) = match m >> 2 & 3 {
            0 => (b + 4, a + 2),
            1 => (b + 8, a + 2),
            2 => (a + 2, b + 8),
            _ if b & 2 != 0 => ((b & 1) + 2, a + 2),
            _ => (a + 2, (b & 1) + 6),
        };
    } else {
        range = (m >> 2 & 3) << 1;
        if range == 0 {
            return None;
        }
        (wx, wy) = match b {
            0 => (12, a + 2),
            1 => (a + 2, 12),
            2 => {
                (dual, high) = (false, false);
                (a + 6, (m >> 9 & 3) as usize + 6)
            }
            _ if a == 0 => (6, 10),
            _ if a == 1 => (10, 6),
            _ => return None,
        };
    }
    let quant = (range | m >> 4 & 1) as usize - 2 + if high { 6 } else { 0 };
    let count = wx * wy * (1 + usize::from(dual));
    if count > 64 || wx > bw || wy > bh {
        return None;
    }
    let wbits = ise_bitcount(count, quant);
    (24..=96).contains(&wbits).then_some(BlockMode { wx, wy, dual, quant, wbits })
}

// ---- partitions

const fn hash52(mut p: u32) -> u32 {
    p ^= p >> 15;
    p = p.wrapping_sub(p << 17);
    p = p.wrapping_add(p << 7);
    p = p.wrapping_add(p << 4);
    p ^= p >> 5;
    p = p.wrapping_add(p << 16);
    p ^= p >> 7;
    p ^= p >> 3;
    p ^= p << 6;
    p ^= p >> 17;
    p
}

/// What picks a texel's partition: per partition the slopes over x and y and the offset.
struct Partitions([[u32; 3]; 4]);

impl Partitions {
    fn new(seed: u32, count: usize) -> Self {
        let seed = seed + (count as u32 - 1) * 1024;
        let rnum = hash52(seed);
        let by_count = if count == 3 { 6 } else { 5 };
        let by_seed = if seed & 2 != 0 { 4 } else { 5 };
        let (sh_x, sh_y) = if seed & 1 != 0 { (by_seed, by_count) } else { (by_count, by_seed) };
        let slope = |i: u32| (rnum >> (4 * i) & 0xF).pow(2);
        Partitions([0, 1, 2, 3].map(|p| {
            if p < count as u32 {
                [slope(2 * p) >> sh_x, slope(2 * p + 1) >> sh_y, rnum >> (14 - 4 * p) & 0x3F]
            } else {
                [0; 3] // never above another one's value
            }
        }))
    }

    /// The first of the partitions with the largest value.
    #[inline(always)]
    fn of(&self, x: u32, y: u32) -> usize {
        // z = 0 for 2D, so the seeds of the third dimension drop out
        let v = |i: usize| {
            let [sx, sy, r] = self.0[i];
            sx.wrapping_mul(x).wrapping_add(sy.wrapping_mul(y)).wrapping_add(r) & 0x3F
        };
        let (a, b, c, d) = (v(0), v(1), v(2), v(3));
        if a >= b && a >= c && a >= d {
            0
        } else if b >= c && b >= d {
            1
        } else if c >= d {
            2
        } else {
            3
        }
    }
}

// ---- colour endpoints

type Endpoints = [[i32; 4]; 2];

/// Blue contraction: the endpoints swapped, red and green halfway to blue.
fn uncontract(e: Endpoints) -> Endpoints {
    let half = |v: [i32; 4]| [(v[0] + v[2]) >> 1, (v[1] + v[2]) >> 1, v[2], v[3]];
    [half(e[1]), half(e[0])]
}

/// The 8-bit endpoints of the values v in colour endpoint mode cem; None for an HDR mode.
fn unpack_endpoints(cem: u32, v: &[u8; 8]) -> Option<Endpoints> {
    let v = v.map(i32::from);
    let opaque = |e: Endpoints| e.map(|[r, g, b, _]| [r, g, b, 255]);
    let grey = |l: i32, a: i32| [l, l, l, a];
    Some(match cem {
        0 => [grey(v[0], 255), grey(v[1], 255)],
        // L delta
        1 => {
            let l0 = v[0] >> 2 | v[1] & 0xC0;
            [grey(l0, 255), grey((l0 + (v[1] & 0x3F)).min(255), 255)]
        }
        // LA direct
        4 => [grey(v[0], v[2]), grey(v[1], v[3])],
        // LA delta
        5 => {
            let pair = |base: i32, delta: i32| {
                let v0 = (base | (delta & 0x80) << 1) >> 1;
                (v0, (v0 + ((((delta & 0x7F) ^ 0x40) - 0x40) >> 1)).clamp(0, 255))
            };
            let ((l0, l1), (a0, a1)) = (pair(v[0], v[1]), pair(v[2], v[3]));
            [grey(l0, a0), grey(l1, a1)]
        }
        // RGB scale, and with two alphas
        6 | 10 => {
            let (a0, a1) = if cem == 6 { (255, 255) } else { (v[4], v[5]) };
            let s = |c: i32| (c * v[3]) >> 8;
            [[s(v[0]), s(v[1]), s(v[2]), a0], [v[0], v[1], v[2], a1]]
        }
        // RGB(A) direct
        8 | 12 => {
            let e = [[v[0], v[2], v[4], v[6]], [v[1], v[3], v[5], v[7]]];
            let e = if v[0] + v[2] + v[4] > v[1] + v[3] + v[5] { uncontract(e) } else { e };
            if cem == 8 { opaque(e) } else { e }
        }
        // RGB(A) base + delta
        9 | 13 => {
            let base = |c: usize| v[2 * c] >> 1 | v[2 * c + 1] & 0x80;
            let delta = |c: usize| ((v[2 * c + 1] >> 1 & 0x3F) ^ 0x20) - 0x20;
            let (a, d) = ([0, 1, 2, 3].map(base), [0, 1, 2, 3].map(delta));
            let e = [a, [a[0] + d[0], a[1] + d[1], a[2] + d[2], a[3] + d[3]]];
            let e = if d[0] + d[1] + d[2] < 0 { uncontract(e) } else { e };
            let e = e.map(|p| p.map(|c| c.clamp(0, 255)));
            if cem == 9 { opaque(e) } else { e }
        }
        _ => return None, // 2, 3, 7, 11, 14, 15: HDR
    })
}

/// The finest colour quantization by value count / 2 and bits, 0 when even QUANT_6 does not fit.
static COLOUR_QUANT: [[u8; 112]; 10] = {
    let mut t = [[0; 112]; 10];
    let mut half = 1;
    while half < 10 {
        let mut n = 0;
        while n < 112 {
            let mut q = QUANT_6;
            while q < 21 {
                if ise_bitcount(2 * half, q) <= n {
                    t[half][n] = q as u8;
                }
                q += 1;
            }
            n += 1;
        }
        half += 1;
    }
    t
};

// ---- block

const SIDE_MIN: usize = 4;
const SIDE_MAX: usize = 12;
const GRID_MIN: usize = 2;

/// Where the texels of a row or column lie on its weights: the grid position and the fraction in 16ths.
type Axis = [(u8, u8); SIDE_MAX];

/// By the side's texels and the grid's weights along it.
static AXES: [[Axis; SIDE_MAX - GRID_MIN + 1]; SIDE_MAX - SIDE_MIN + 1] = {
    let mut t = [[[(0, 0); SIDE_MAX]; SIDE_MAX - GRID_MIN + 1]; SIDE_MAX - SIDE_MIN + 1];
    let mut n = SIDE_MIN;
    while n <= SIDE_MAX {
        let mut g = GRID_MIN;
        while g <= n {
            let mut x = 0;
            while x < n {
                let v = ((1024 + n / 2) / (n - 1) * x * (g - 1) + 32) >> 6;
                t[n - SIDE_MIN][g - GRID_MIN][x] = ((v >> 4) as u8, (v & 0xF) as u8);
                x += 1;
            }
            g += 1;
        }
        n += 1;
    }
    t
};

pub const fn is_footprint(bw: u32, bh: u32) -> bool {
    bw >= 4 && bw <= 12 && bh >= 4 && bh <= 12
}

/// The rows of a block in an image: out[0] is its first texel, stride the bytes from one row to the next.
struct Target<'a> {
    out: &'a mut [u8],
    stride: usize,
    bw: usize,
    bh: usize,
}

impl Target<'_> {
    #[inline(always)]
    fn rows(&mut self) -> impl Iterator<Item = &mut [[u8; 4]]> {
        let n = self.bw * 4;
        self.out.chunks_mut(self.stride).take(self.bh).map(move |row| row[..n].as_chunks_mut::<4>().0)
    }

    fn fill(&mut self, texel: [u8; 4]) {
        self.rows().for_each(|row| row.fill(texel));
    }
}

/// False for an error block, which is then for the caller to fill.
fn decode(block: &[u8; 16], srgb: bool, mut to: Target) -> bool {
    let (bw, bh) = (to.bw, to.bh);
    let b = u128::from_le_bytes(*block);
    let mode = b as u32 & 0x7FF;

    if mode & 0x1FF == 0x1FC {
        // void extent
        if mode & 0x200 != 0 || mode >> 10 & 1 == 0 || block[1] >> 3 & 1 == 0 {
            return false; // HDR (fp16) constant: error in LDR; reserved bits
        }
        let [s0, s1, t0, t1] = [12, 25, 38, 51].map(|pos| bits(b, pos, 13));
        if (s0 >= s1 || t0 >= t1) && s0 & s1 & t0 & t1 != 0x1FFF {
            return false;
        }
        to.fill([block[9], block[11], block[13], block[15]]); // top 8 bits of the UNORM16s
        return true;
    }

    let Some(bm) = block_mode(mode, bw, bh) else { return false };
    let pcount = (b >> 11) as usize % 4 + 1;
    if bm.dual && pcount == 4 {
        return false;
    }

    // Colour endpoint modes.
    let mut cem = [0u32; 4];
    let (mut below, mut high) = (128 - bm.wbits, 0);
    if pcount == 1 {
        cem[0] = bits(b, 13, 4);
    } else {
        high = 3 * pcount - 4;
        below -= high;
        let enc = bits(b, 23, 6) | bits(b, below, high) << 6;
        if enc & 3 == 0 {
            cem = [enc >> 2 & 0xF; 4];
            below += high;
            high = 0;
        } else {
            for (i, cem) in cem.iter_mut().enumerate().take(pcount) {
                *cem = ((enc >> (2 + i) & 1) + (enc & 3) - 1) << 2 | enc >> (2 + pcount + 2 * i) & 3;
            }
        }
    }
    let pairs: usize = cem[..pcount].iter().map(|c| (c >> 2) as usize + 1).sum();
    if pairs > 9 {
        return false;
    }
    let cbits = (if pcount == 1 { 111 } else { 99 } - bm.wbits).saturating_sub(high + 2 * usize::from(bm.dual));
    let cq = usize::from(COLOUR_QUANT[pairs][cbits]);
    if cq < QUANT_6 {
        return false;
    }

    // Weights, read backwards from the top of the block. The infill reads up to a row and a weight past the grid's last
    // one, with a factor of 0: hence 80.
    let mut raw = [0u8; 65];
    let wcount = bm.wx * bm.wy;
    ise_decode(&mut Reader::new(b.reverse_bits()), wcount << u32::from(bm.dual), bm.quant, &mut raw);
    let unq = &WUNQ[bm.quant];
    let mut grid = [[0u8; 80]; 2];
    if bm.dual {
        for (i, w) in raw.as_chunks::<2>().0.iter().enumerate().take(wcount) {
            grid[0][i] = unq[usize::from(w[0] & 31)];
            grid[1][i] = unq[usize::from(w[1] & 31)];
        }
    } else {
        for (g, w) in grid[0].iter_mut().zip(&raw).take(wcount) {
            *g = unq[usize::from(w & 31)];
        }
    }

    let mut cv = [0u8; 65];
    ise_decode(&mut Reader::new(b >> if pcount == 1 { 17 } else { 29 }), 2 * pairs, cq, &mut cv);
    if let Some(unq) = CUNQ.get(cq - QUANT_6) {
        for v in &mut cv[..18] {
            *v = unq[usize::from(*v)];
        }
    }
    let ccs = if bm.dual { bits(b, below - 2, 2) as usize } else { 0 };

    // Endpoints, expanded to 16 bits: per channel the first one in 64ths, rounded, and the step to the second.
    let mut ep = [([0i32; 4], [0i32; 4]); 4];
    let mut k = 0;
    for (ep, cem) in ep.iter_mut().zip(cem).take(pcount) {
        let mut v = [0u8; 8];
        for (v, c) in v.iter_mut().zip(&cv[k..]) {
            *v = *c;
        }
        k += ((cem >> 2) as usize + 1) * 2;
        let e = unpack_endpoints(cem, &v).unwrap_or([MAGENTA.map(i32::from); 2]);
        let [e0, e1] = e.map(|p| p.map(|c| if srgb { c << 8 | 0x80 } else { c * 257 }));
        *ep = (e0.map(|c| c * 64 + 32), [e1[0] - e0[0], e1[1] - e0[1], e1[2] - e0[2], e1[3] - e0[3]]);
    }

    let [xs, ys] = [(bw, bm.wx), (bh, bm.wy)].map(|(n, g)| &AXES[n - SIDE_MIN][g - GRID_MIN]);
    let parts = (pcount > 1).then(|| Partitions::new(bits(b, 13, 10), pcount));
    let small = u32::from(bw * bh < 32);
    let (first_base, first_step) = ep[0];
    for ((y, row), &(gy, fy)) in to.rows().enumerate().zip(ys) {
        let at = usize::from(gy) * bm.wx;
        let Some(rows) = GridRows::new(&grid[0], at, bm.wx, fy) else { return false };
        if !bm.dual && pcount == 1 {
            for (o, on) in row.iter_mut().zip(xs) {
                *o = blend(&first_base, &first_step, [rows.weight(on); 4]);
            }
            continue;
        }
        let Some(rows2) = GridRows::new(&grid[1], at, bm.wx, fy) else { return false };
        for ((x, o), on) in row.iter_mut().enumerate().zip(xs) {
            let mut wc = [rows.weight(on); 4];
            if bm.dual {
                wc[ccs] = rows2.weight(on);
            }
            let p = parts.as_ref().map_or(0, |p| p.of((x as u32) << small, (y as u32) << small));
            let (base, step) = &ep[p];
            *o = blend(base, step, wc);
        }
    }
    true
}

// What every texel goes through. No sum here leaves 32 bits (weights to 64, factors to 16, endpoints to 65535); they
// are written as wrapping ones because a check for overflow keeps the compiler from using SIMD.

/// The two grid rows a row of texels lies between.
struct GridRows<'a> {
    above: &'a [u8; SIDE_MAX + 1],
    below: &'a [u8; SIDE_MAX + 1],
    fy: Wrapping<i32>, // the fraction in 16ths of the way from above to below
}

impl<'a> GridRows<'a> {
    /// None cannot be: a grid has at most 64 weights.
    #[inline(always)]
    fn new(grid: &'a [u8; 80], at: usize, wx: usize, fy: u8) -> Option<Self> {
        Some(GridRows {
            above: grid[at..].first_chunk()?,
            below: grid[at + wx..].first_chunk()?,
            fy: Wrapping(fy.into()),
        })
    }

    /// The weight of a texel (bilinear).
    #[inline(always)]
    fn weight(&self, &(gx, fx): &(u8, u8)) -> i32 {
        let (gx, fx, fy) = (usize::from(gx).min(SIDE_MAX - 1), Wrapping(i32::from(fx)), self.fy);
        let g = |row: &[u8; SIDE_MAX + 1], at: usize| Wrapping(i32::from(row[at]));
        let w11 = (fx * fy + Wrapping(8)) >> 4;
        let (w10, w01) = (fx - w11, fy - w11);
        let w00 = Wrapping(16) - fx - w01;
        let sum = g(self.above, gx) * w00
            + g(self.above, gx + 1) * w10
            + g(self.below, gx) * w01
            + g(self.below, gx + 1) * w11;
        ((sum + Wrapping(8)) >> 4).0
    }
}

/// A texel w 64ths of the way from one endpoint to the other: >> 6, then the top 8 bits.
#[inline(always)]
fn blend(base: &[i32; 4], step: &[i32; 4], w: [i32; 4]) -> [u8; 4] {
    let mut o = [0; 4];
    for c in 0..4 {
        o[c] = (base[c].wrapping_add(step[c].wrapping_mul(w[c])) >> 14) as u8;
    }
    o
}

/// One 16-byte block into out, bw x bh texels of 4 bytes; false for an error block (magenta), and with out untouched
/// for a size ASTC does not have or an out too short.
pub fn decode_block(block: &[u8; 16], bw: u32, bh: u32, srgb: bool, out: &mut [u8]) -> bool {
    let (w, h) = (bw as usize, bh as usize);
    if !is_footprint(bw, bh) || out.len() < w * h * 4 {
        return false;
    }
    let ok = decode(block, srgb, Target { out: &mut *out, stride: w * 4, bw: w, bh: h });
    if !ok {
        Target { out, stride: w * 4, bw: w, bh: h }.fill(MAGENTA);
    }
    ok
}

/// The blocks an image of width x height has in each direction; None for a size ASTC does not have or an image that
/// is not one.
pub fn block_counts(width: u32, height: u32, bw: u32, bh: u32) -> Option<(usize, usize)> {
    let blocks = |n: u32, b: u32| Some((n.checked_add(b - 1)? / b) as usize);
    if is_footprint(bw, bh) { Some((blocks(width, bw)?, blocks(height, bh)?)) } else { None }
}

/// blocks: row-major 16-byte blocks covering the image; out: width * height * 4 bytes. Nothing when either is short.
pub fn decode_ldr(blocks: &[u8], width: u32, height: u32, bw: u32, bh: u32, srgb: bool, out: &mut [u8]) {
    let Some((bx, by)) = block_counts(width, height, bw, bh) else { return };
    let (width, height, bw, bh) = (width as usize, height as usize, bw as usize, bh as usize);
    let blocks = blocks.as_chunks::<16>().0;
    if bx * by == 0 || blocks.len() / bx < by || out.len() / width / 4 < height {
        return;
    }
    let stride = width * 4;
    for ((j, line), rows) in blocks.chunks_exact(bx).enumerate().zip(out.chunks_mut(stride * bh)).take(by) {
        let ch = (height - j * bh).min(bh);
        for (i, block) in line.iter().enumerate() {
            let cw = (width - i * bw).min(bw);
            if cw == bw && ch == bh {
                if !decode(block, srgb, Target { out: &mut rows[i * bw * 4..], stride, bw, bh }) {
                    Target { out: &mut rows[i * bw * 4..], stride, bw, bh }.fill(MAGENTA);
                }
                continue;
            }
            let mut tmp = [0; 12 * 12 * 4];
            decode_block(block, bw as u32, bh as u32, srgb, &mut tmp);
            for (from, to) in tmp.chunks_exact(bw * 4).zip(rows.chunks_exact_mut(stride)).take(ch) {
                to[i * bw * 4..][..cw * 4].copy_from_slice(&from[..cw * 4]);
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const FOOTPRINTS: [(u32, u32); 14] = [
        (4, 4),
        (5, 4),
        (5, 5),
        (6, 5),
        (6, 6),
        (8, 5),
        (8, 6),
        (8, 8),
        (10, 5),
        (10, 6),
        (10, 8),
        (10, 10),
        (12, 10),
        (12, 12),
    ];

    struct Rng(u64);

    impl Rng {
        fn next(&mut self) -> u64 {
            self.0 = self.0.wrapping_add(0x9E37_79B9_7F4A_7C15);
            let z = (self.0 ^ self.0 >> 30).wrapping_mul(0xBF58_476D_1CE4_E5B9);
            let z = (z ^ z >> 27).wrapping_mul(0x94D0_49BB_1331_11EB);
            z ^ z >> 31
        }

        fn block(&mut self) -> [u8; 16] {
            let lo = u128::from(self.next());
            (lo | u128::from(self.next()) << 64).to_le_bytes()
        }
    }

    fn fnv(h: u64, p: &[u8]) -> u64 {
        p.iter().fold(h, |h, &b| (h ^ u64::from(b)).wrapping_mul(0x100_0000_01B3))
    }
    const FNV: u64 = 0xCBF2_9CE4_8422_2325;

    /// 4000 random blocks a size, linear and sRGB in turn: how many are valid and the hash of all texels, as
    /// runtime/tex_astc.c gives them.
    #[test]
    fn random_blocks_as_the_c_decoder() {
        #[rustfmt::skip]
        let want = [
        (4, 4, 181, 0x91C85549B14FD024),
        (5, 4, 253, 0x585D25B3138E0C43),
        (5, 5, 328, 0x7C64CE825BC529AD),
        (6, 5, 386, 0x9B1CF543AAE8AD4E),
        (6, 6, 445, 0x7785629B299A0E08),
        (8, 5, 475, 0x6383B3821962903C),
        (8, 6, 542, 0x8BAA3E5D26414A4E),
        (8, 8, 638, 0x11C439B611378FDA),
        (10, 5, 538, 0xE176B5044816B393),
        (10, 6, 611, 0x54FF7A2DA94CA6FD),
        (10, 8, 708, 0x79ADA36AF1D7CDFB),
        (10, 10, 767, 0x7D4697A594310E32),
        (12, 10, 813, 0x7A21C700801AE561),
        (12, 12, 849, 0xA01787202D77F56C),
        ];
        for (bw, bh, valid, hash) in want {
            let (mut rng, mut h, mut ok) = (Rng(0), FNV, 0);
            let mut out = vec![0; (bw * bh * 4) as usize];
            for i in 0..4000 {
                ok += i32::from(decode_block(&rng.block(), bw, bh, i % 2 == 1, &mut out));
                h = fnv(h, &out);
            }
            assert_eq!((ok, h), (valid, hash), "{bw}x{bh}");
        }
    }

    #[test]
    fn image_cut_by_its_edges() {
        let mut rng = Rng(0);
        let blocks: Vec<u8> = (0..64).flat_map(|_| rng.block()).collect();
        let mut out = vec![0; 45 * 37 * 4];
        decode_ldr(&blocks, 45, 37, 6, 6, true, &mut out);
        assert_eq!(fnv(FNV, &out), 0x66A590D09EA2AADC);
    }

    fn void_extent(low: u64, rgba: [u16; 4]) -> [u8; 16] {
        let hi = rgba.iter().rev().fold(0u64, |v, &c| v << 16 | u64::from(c));
        (u128::from(low) | u128::from(hi) << 64).to_le_bytes()
    }

    #[test]
    fn void_extents() {
        let colour = [0x12FF, 0x3400, 0x5680, 0x78FF];
        for (bw, bh) in FOOTPRINTS {
            let mut out = vec![0; (bw * bh * 4) as usize];
            assert!(decode_block(&void_extent(!0 << 12 | 0xDFC, colour), bw, bh, false, &mut out));
            assert!(out.chunks(4).all(|t| t == [0x12, 0x34, 0x56, 0x78]));
            // HDR, a reserved bit that is 0, an extent that ends where it starts
            for low in [!0 << 12 | 0xFFC, !0 << 12 | 0x9FC, 0xDFC] {
                assert!(!decode_block(&void_extent(low, colour), bw, bh, false, &mut out));
                assert!(out.chunks(4).all(|t| t == MAGENTA));
            }
        }
    }

    #[test]
    fn sizes_that_are_none_write_nothing() {
        let mut out = [7; 13 * 13 * 4];
        for (bw, bh) in [(0, 0), (3, 4), (4, 3), (13, 12), (12, 13), (u32::MAX, 4)] {
            assert!(!decode_block(&[0; 16], bw, bh, false, &mut out));
            decode_ldr(&[0; 64], 8, 8, bw, bh, false, &mut out);
        }
        assert!(!decode_block(&[0; 16], 4, 4, false, &mut out[..63]));
        decode_ldr(&[0; 64], 8, 9, 4, 4, false, &mut out); // six blocks, four given
        decode_ldr(&[0; 64], 0, 8, 4, 4, false, &mut out);
        assert!(out.iter().all(|&b| b == 7));
    }
}
