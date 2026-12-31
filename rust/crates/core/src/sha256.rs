//! SHA-256 (FIPS 180-4), streaming: on the x86 SHA extensions where the CPU has them (the runtime hashes the whole RomFS
//! image, at about the speed of a disk read), portable code elsewhere. One implementation for the launcher and the game.

const K: [u32; 64] = [
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98,
    0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786,
    0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8,
    0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
    0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819,
    0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a,
    0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7,
    0xc67178f2,
];

type State = [u32; 8];
type Block = [u8; 64];

fn blocks_portable(h: &mut State, blocks: &[Block]) {
    for p in blocks {
        let mut w = [0u32; 64];
        for (w, b) in w.iter_mut().zip(p.as_chunks::<4>().0) {
            *w = u32::from_be_bytes(*b);
        }
        for i in 16..64 {
            let s0 = w[i - 15].rotate_right(7) ^ w[i - 15].rotate_right(18) ^ w[i - 15] >> 3;
            let s1 = w[i - 2].rotate_right(17) ^ w[i - 2].rotate_right(19) ^ w[i - 2] >> 10;
            w[i] = w[i - 16].wrapping_add(s0).wrapping_add(w[i - 7]).wrapping_add(s1);
        }
        let [mut a, mut b, mut c, mut d, mut e, mut f, mut g, mut k] = *h;
        for (w, round) in w.iter().zip(&K) {
            let s1 = e.rotate_right(6) ^ e.rotate_right(11) ^ e.rotate_right(25);
            let t1 = k.wrapping_add(s1).wrapping_add((e & f) ^ (!e & g)).wrapping_add(*round).wrapping_add(*w);
            let s0 = a.rotate_right(2) ^ a.rotate_right(13) ^ a.rotate_right(22);
            let t2 = s0.wrapping_add((a & b) ^ (a & c) ^ (b & c));
            (k, g, f, e, d, c, b, a) = (g, f, e, d.wrapping_add(t1), c, b, a, t1.wrapping_add(t2));
        }
        for (h, v) in h.iter_mut().zip([a, b, c, d, e, f, g, k]) {
            *h = h.wrapping_add(v);
        }
    }
}

/// The state lives in two registers as the SHA instructions want it: ABEF and CDGH. Each group of four rounds adds the
/// round constants to four message words and runs sha256rnds2 twice.
#[cfg(target_arch = "x86_64")]
#[target_feature(enable = "sha,sse4.1,ssse3")]
fn blocks_sha(h: &mut State, blocks: &[Block]) {
    use std::arch::x86_64::*;
    let words = |w: &[u32]| _mm_setr_epi32(w[0] as i32, w[1] as i32, w[2] as i32, w[3] as i32);
    let bswap = _mm_set_epi64x(0x0c0d_0e0f_0809_0a0b, 0x0405_0607_0001_0203);
    let t = _mm_shuffle_epi32::<0xb1>(words(&h[..4])); // CDAB
    let efgh = _mm_shuffle_epi32::<0x1b>(words(&h[4..])); // EFGH
    let mut s0 = _mm_alignr_epi8::<8>(t, efgh); // ABEF
    let mut s1 = _mm_blend_epi16::<0xf0>(efgh, t); // CDGH
    for p in blocks {
        let (a0, c0) = (s0, s1);
        let mut m = [_mm_setzero_si128(); 4];
        for g in 0..16 {
            let w = if g < 4 {
                let q = |at: usize| i64::from_le_bytes(std::array::from_fn(|i| p[16 * g + at + i]));
                _mm_shuffle_epi8(_mm_set_epi64x(q(8), q(0)), bswap)
            } else {
                let (m0, m1, m2, m3) = (m[g & 3], m[(g + 1) & 3], m[(g + 2) & 3], m[(g + 3) & 3]);
                _mm_sha256msg2_epu32(_mm_add_epi32(_mm_sha256msg1_epu32(m0, m1), _mm_alignr_epi8::<4>(m3, m2)), m3)
            };
            m[g & 3] = w;
            let k = _mm_add_epi32(w, words(&K[4 * g..4 * g + 4]));
            s1 = _mm_sha256rnds2_epu32(s1, s0, k);
            s0 = _mm_sha256rnds2_epu32(s0, s1, _mm_shuffle_epi32::<0x0e>(k));
        }
        s0 = _mm_add_epi32(s0, a0);
        s1 = _mm_add_epi32(s1, c0);
    }
    let abcd = |v: __m128i| {
        let (lo, hi) = (_mm_cvtsi128_si64(v) as u64, _mm_extract_epi64::<1>(v) as u64);
        [lo as u32, (lo >> 32) as u32, hi as u32, (hi >> 32) as u32]
    };
    let t = _mm_shuffle_epi32::<0x1b>(s0); // FEBA
    let s1 = _mm_shuffle_epi32::<0xb1>(s1); // DCHG
    h[..4].copy_from_slice(&abcd(_mm_blend_epi16::<0xf0>(t, s1))); // DCBA
    h[4..].copy_from_slice(&abcd(_mm_alignr_epi8::<8>(s1, t))); // HGFE
}

/// Whether blocks_sha runs: it is the check that keeps it off CPUs without the instructions (tools/check_isa.py).
#[cfg(target_arch = "x86_64")]
fn has_sha() -> bool {
    is_x86_feature_detected!("sha") && is_x86_feature_detected!("sse4.1") && is_x86_feature_detected!("ssse3")
}

fn blocks(h: &mut State, data: &[Block]) {
    #[cfg(target_arch = "x86_64")]
    if has_sha() {
        // SAFETY: has_sha() saw every feature blocks_sha is compiled for.
        #[allow(unsafe_code)]
        return unsafe { blocks_sha(h, data) };
    }
    blocks_portable(h, data);
}

/// Hashes whole blocks into a state kept elsewhere (the C struct Sha256 of runtime/sha256.h).
pub fn compress(state: &mut State, data: &[Block]) {
    blocks(state, data);
}

pub const INITIAL: State =
    [0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19];

/// The layout is runtime/sha256.h's Sha256.
#[repr(C)]
#[derive(Clone)]
pub struct Sha256 {
    state: State,
    bytes: u64,
    partial: Block,
    used: u32,
}

impl Default for Sha256 {
    fn default() -> Self {
        Self::new()
    }
}

impl Sha256 {
    pub fn new() -> Self {
        Sha256 { state: INITIAL, bytes: 0, partial: [0; 64], used: 0 }
    }

    pub fn update(&mut self, mut data: &[u8]) {
        self.bytes = self.bytes.wrapping_add(data.len() as u64);
        let used = (self.used as usize).min(63);
        if used > 0 {
            let (head, rest) = data.split_at(data.len().min(64 - used));
            self.partial[used..used + head.len()].copy_from_slice(head);
            self.used = (used + head.len()) as u32;
            data = rest;
            if self.used < 64 {
                return;
            }
            blocks(&mut self.state, std::slice::from_ref(&self.partial));
        }
        let (whole, rest) = data.as_chunks::<64>();
        if !whole.is_empty() {
            blocks(&mut self.state, whole);
        }
        self.partial[..rest.len()].copy_from_slice(rest);
        self.used = rest.len() as u32;
    }

    pub fn finish(mut self) -> [u8; 32] {
        let bits = self.bytes.wrapping_mul(8);
        let used = self.used as usize;
        let zeros = (if used < 56 { 56 } else { 120 }) - used;
        let mut pad = [0u8; 72];
        pad[0] = 0x80;
        pad[zeros..zeros + 8].copy_from_slice(&bits.to_be_bytes());
        self.update(&pad[..zeros + 8]);
        let mut out = [0; 32];
        for (o, h) in out.as_chunks_mut::<4>().0.iter_mut().zip(self.state) {
            *o = h.to_be_bytes();
        }
        out
    }
}

pub fn sha256(data: &[u8]) -> [u8; 32] {
    let mut s = Sha256::new();
    s.update(data);
    s.finish()
}

pub fn hex(digest: &[u8; 32]) -> String {
    digest.iter().map(|b| format!("{b:02x}")).collect()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn fips_vectors() {
        let cases: [(&[u8], &str); 3] = [
            (b"abc", "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"),
            (b"", "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"),
            (
                b"abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq",
                "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1",
            ),
        ];
        for (data, want) in cases {
            assert_eq!(hex(&sha256(data)), want);
        }
        assert_eq!(
            hex(&sha256(&vec![b'a'; 1_000_000])),
            "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"
        );
    }

    #[test]
    fn both_block_functions_agree() {
        let data: Vec<u8> = (0..64 * 37u32).map(|i| (i.wrapping_mul(2654435761) >> 24) as u8).collect();
        let (mut a, mut b) = (INITIAL, INITIAL);
        blocks_portable(&mut a, data.as_chunks().0);
        blocks(&mut b, data.as_chunks().0);
        assert_eq!(a, b);
    }

    #[test]
    fn pieces_equal_the_whole() {
        let data: Vec<u8> = (0..500u32).map(|i| (i * 7) as u8).collect();
        let whole = sha256(&data);
        for step in [1, 3, 55, 56, 63, 64, 65, 128] {
            let mut s = Sha256::new();
            data.chunks(step).for_each(|c| s.update(c));
            assert_eq!(s.finish(), whole, "pieces of {step}");
        }
    }
}
