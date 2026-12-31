//! The "main" file of a Pokémon Legends Z-A save: outer SHA-256, XOR pad, the walk over its blocks and the blocks every
//! save has. Reads only. Format and sources: docs/saves.md.

use std::collections::HashSet;

use crate::sha256::Sha256;

const INTRO: [u8; 64] = [
    0x9E, 0xC9, 0x9C, 0xD7, 0x0E, 0xD3, 0x3C, 0x44, 0xFB, 0x93, 0x03, 0xDC, 0xEB, 0x39, 0xB4, 0x2A, 0x19, 0x47, 0xE9,
    0x63, 0x4B, 0xA2, 0x33, 0x44, 0x16, 0xBF, 0x82, 0xA2, 0xBA, 0x63, 0x55, 0xB6, 0x3D, 0x9D, 0xF2, 0x4B, 0x5F, 0x7B,
    0x6A, 0xB2, 0x62, 0x1D, 0xC2, 0x1B, 0x68, 0xE5, 0xC8, 0xB5, 0x3A, 0x05, 0x90, 0x00, 0xE8, 0xA8, 0x10, 0x3D, 0xE2,
    0xEC, 0xF0, 0x0C, 0xB2, 0xED, 0x4F, 0x6D,
];
const OUTRO: [u8; 64] = [
    0xD6, 0xC0, 0x1C, 0x59, 0x8B, 0xC8, 0xB8, 0xCB, 0x46, 0xE1, 0x53, 0xFC, 0x82, 0x8C, 0x75, 0x75, 0x13, 0xE0, 0x45,
    0xDF, 0x32, 0x69, 0x3C, 0x75, 0xF0, 0x59, 0xF8, 0xD9, 0xA2, 0x5F, 0xB2, 0x17, 0xE0, 0x80, 0x52, 0xDB, 0xEA, 0x89,
    0x73, 0x99, 0x75, 0x79, 0xAF, 0xCB, 0x2E, 0x80, 0x07, 0xE6, 0xF1, 0x26, 0xE0, 0x03, 0x0A, 0xE6, 0x6F, 0xF6, 0x41,
    0xBF, 0x7E, 0x59, 0xC2, 0xAE, 0x55, 0xFD,
];
/// 128 bytes; the pad repeats every 127.
const PAD: [u8; 128] = [
    0xA0, 0x92, 0xD1, 0x06, 0x07, 0xDB, 0x32, 0xA1, 0xAE, 0x01, 0xF5, 0xC5, 0x1E, 0x84, 0x4F, 0xE3, 0x53, 0xCA, 0x37,
    0xF4, 0xA7, 0xB0, 0x4D, 0xA0, 0x18, 0xB7, 0xC2, 0x97, 0xDA, 0x5F, 0x53, 0x2B, 0x75, 0xFA, 0x48, 0x16, 0xF8, 0xD4,
    0x8A, 0x6F, 0x61, 0x05, 0xF4, 0xE2, 0xFD, 0x04, 0xB5, 0xA3, 0x0F, 0xFC, 0x44, 0x92, 0xCB, 0x32, 0xE6, 0x1B, 0xB9,
    0xB1, 0x2E, 0x01, 0xB0, 0x56, 0x53, 0x36, 0xD2, 0xD1, 0x50, 0x3D, 0xDE, 0x5B, 0x2E, 0x0E, 0x52, 0xFD, 0xDF, 0x2F,
    0x7B, 0xCA, 0x63, 0x50, 0xA4, 0x67, 0x5D, 0x23, 0x17, 0xC0, 0x52, 0xE1, 0xA6, 0x30, 0x7C, 0x2B, 0xB6, 0x70, 0x36,
    0x5B, 0x2A, 0x27, 0x69, 0x33, 0xF5, 0x63, 0x7B, 0x36, 0x3F, 0x26, 0x9B, 0xA3, 0xED, 0x7A, 0x53, 0x00, 0xA4, 0x48,
    0xB3, 0x50, 0x9E, 0x14, 0xA0, 0x52, 0xDE, 0x7E, 0x10, 0x2B, 0x1B, 0x77, 0x6E, 0x00,
];
const DIGEST: usize = 32;
pub const MAX_SIZE: u64 = 64 << 20;
/// 0 base, 1 Mega Dimension, 2 end of life.
const REVISION: u32 = 0x0926_555A;
/// Box, party, items, trainer, box names, Pokédex.
const REQUIRED: [u32; 6] = [0x0D66_012C, 0x3AA1_A9AD, 0x21C9_BD44, 0xE3E8_9BD1, 0x1972_2C89, 0x2D87_BE5C];
/// Sizes of 1.0.0, 1.0.2, 2.0.0 and 2.0.1 (2.0.2 writes the 2.0.1 size).
const KNOWN_SIZES: [usize; 4] = [0x2F_3284, 0x2F_3289, 0x30_9FA6, 0x30_9FB3];

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Refusal {
    Size,
    Hash,
    Blocks,
}

#[derive(Debug, PartialEq, Eq)]
pub struct Check {
    pub refusal: Option<Refusal>,
    pub known_size: bool,
    /// None when the save has no such block; also filled in when the walk stops later.
    pub revision: Option<u64>,
    pub blocks: usize,
}

/// The stream that hides a block: a xorshift32 seeded with the block's key, read one byte at a time.
struct Stream {
    state: u32,
    byte: u32,
}

impl Stream {
    fn new(key: u32) -> Self {
        let mut s = Stream { state: key, byte: 0 };
        (0..key.count_ones()).for_each(|_| s.advance());
        s
    }

    fn advance(&mut self) {
        self.state ^= self.state << 2;
        self.state ^= self.state >> 15;
        self.state ^= self.state << 13;
    }

    fn next(&mut self) -> u8 {
        let b = (self.state >> (8 * self.byte)) as u8;
        self.byte += 1;
        if self.byte == 4 {
            self.byte = 0;
            self.advance();
        }
        b
    }
}

/// The body without its pad, read from the front.
struct Body<'a> {
    data: &'a [u8],
    at: usize,
}

impl Body<'_> {
    fn left(&self) -> usize {
        self.data.len() - self.at
    }

    fn next(&mut self) -> Option<u8> {
        let b = *self.data.get(self.at)? ^ PAD[self.at % 127];
        self.at += 1;
        Some(b)
    }

    fn le(&mut self, bytes: usize, mut unmask: impl FnMut() -> u8) -> Option<u64> {
        let mut v = 0;
        for i in 0..bytes {
            v |= ((self.next()? ^ unmask()) as u64) << (8 * i);
        }
        Some(v)
    }
}

/// Bytes of one value of a type code. 1..=3 are booleans: no data as a block, one byte as an array element.
fn type_size(code: u8) -> Option<u64> {
    match code {
        1..=3 | 8 | 12 => Some(1),
        9 | 13 => Some(2),
        10 | 14 | 16 => Some(4),
        11 | 15 | 17 => Some(8),
        _ => None,
    }
}

/// Every block's header (and the revision's value): each stream depends on its own key, so data can be skipped.
fn walk(data: &[u8], check: &mut Check) -> Option<()> {
    let mut p = Body { data, at: 0 };
    let mut keys = HashSet::new();
    while p.left() > 0 {
        if p.left() < 5 {
            return None;
        }
        let key = p.le(4, || 0)? as u32;
        let mut stream = Stream::new(key);
        let code = p.next()? ^ stream.next();
        let len = match code {
            1..=3 => 0,
            4 => p.le(4, || stream.next())?,
            5 => {
                let count = p.le(4, || stream.next())?;
                count * type_size(p.next()? ^ stream.next())?
            }
            _ => type_size(code)?,
        };
        if len > p.left() as u64 {
            return None;
        }
        let next = p.at + len as usize;
        if key == REVISION && code >= 8 {
            check.revision = p.le(len as usize, || stream.next());
        }
        p.at = next;
        if !keys.insert(key) {
            return None;
        }
    }
    check.blocks = keys.len();
    REQUIRED.iter().all(|k| keys.contains(k)).then_some(())
}

pub fn check(data: &[u8]) -> Check {
    let mut c = Check { refusal: None, known_size: KNOWN_SIZES.contains(&data.len()), revision: None, blocks: 0 };
    let Some((body, digest)) =
        data.split_last_chunk::<DIGEST>().filter(|_| data.len() > DIGEST && data.len() as u64 <= MAX_SIZE)
    else {
        c.refusal = Some(Refusal::Size);
        return c;
    };
    let mut sha = Sha256::new();
    sha.update(&INTRO);
    sha.update(body);
    sha.update(&OUTRO);
    if sha.finish() != *digest {
        c.refusal = Some(Refusal::Hash);
    } else if walk(body, &mut c).is_none() {
        c.refusal = Some(Refusal::Blocks);
    }
    c
}

/// A save made up from (key, type, data as stored) blocks, for tests here and of the callers.
#[doc(hidden)]
pub fn made_up(blocks: &[(u32, u8, &[u8])]) -> Vec<u8> {
    let mut b = Vec::new();
    for &(key, code, data) in blocks {
        b.extend(key.to_le_bytes());
        let mut s = Stream::new(key);
        b.push(code ^ s.next());
        b.extend(data.iter().map(|d| d ^ s.next()));
    }
    b.iter_mut().enumerate().for_each(|(i, x)| *x ^= PAD[i % 127]);
    let mut sha = Sha256::new();
    sha.update(&INTRO);
    sha.update(&b);
    sha.update(&OUTRO);
    b.extend(sha.finish());
    b
}

/// The blocks every save has, each a u32, plus a revision.
#[doc(hidden)]
pub fn made_up_save(revision: u32) -> Vec<u8> {
    let mut blocks: Vec<(u32, u8, &[u8])> = REQUIRED.iter().map(|k| (*k, 10, &[1u8, 2, 3, 4][..])).collect();
    let revision = revision.to_le_bytes();
    blocks.push((REVISION, 10, &revision));
    made_up(&blocks)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_save_with_every_block() {
        let c = check(&made_up_save(2));
        assert_eq!(c, Check { refusal: None, known_size: false, revision: Some(2), blocks: 7 });
    }

    #[test]
    fn any_changed_byte_is_refused() {
        let good = made_up_save(1);
        for i in 0..good.len() {
            let mut bad = good.clone();
            bad[i] ^= 0x10;
            assert_eq!(check(&bad).refusal, Some(Refusal::Hash), "byte {i}");
        }
    }

    #[test]
    fn sizes() {
        for n in [0, 1, 31, 32] {
            assert_eq!(check(&vec![0; n]).refusal, Some(Refusal::Size));
        }
        assert_eq!(check(&[0; 33]).refusal, Some(Refusal::Hash));
    }

    #[test]
    fn wrong_blocks() {
        let refused = |blocks: &[(u32, u8, &[u8])]| check(&made_up(blocks)).refusal;
        assert_eq!(refused(&[(1, 10, &[0; 4])]), Some(Refusal::Blocks), "the required ones are missing");
        assert_eq!(refused(&[(1, 7, &[])]), Some(Refusal::Blocks), "unknown type");
        assert_eq!(refused(&[(1, 4, &[0xFF; 4])]), Some(Refusal::Blocks), "longer than the file");
        assert_eq!(refused(&[(1, 5, &[1, 0, 0, 0, 6])]), Some(Refusal::Blocks), "unknown element type");
        assert_eq!(refused(&[(1, 1, &[]), (1, 1, &[])]), Some(Refusal::Blocks), "a key twice");
    }
}
