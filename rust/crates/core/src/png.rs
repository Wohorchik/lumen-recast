//! A compressed PNG without a compression library: RGB, Paeth rows, one fixed-Huffman deflate block. For the pictures
//! written while the game plays (flight.c's thumbnails, photo.c).

const SIGNATURE: [u8; 8] = [0x89, b'P', b'N', b'G', 13, 10, 26, 10];
const OVERHEAD: usize = 128; // signature, chunk frames, IHDR, zlib header and checksum, block header and end

const CRC: [u32; 256] = {
    let mut table = [0u32; 256];
    let mut i = 0;
    while i < 256 {
        let mut c = i as u32;
        let mut k = 0;
        while k < 8 {
            c = if c & 1 != 0 { 0xEDB8_8320 ^ c >> 1 } else { c >> 1 };
            k += 1;
        }
        table[i] = c;
        i += 1;
    }
    table
};

fn crc32(p: &[u8]) -> u32 {
    !p.iter().fold(!0, |c, &b| CRC[usize::from(c as u8 ^ b)] ^ c >> 8)
}

fn adler32(p: &[u8]) -> u32 {
    let (mut a, mut b) = (1u32, 0u32);
    for part in p.chunks(5552) {
        // the most bytes b takes without passing 32 bits
        for &v in part {
            a = a.wrapping_add(v.into());
            b = b.wrapping_add(a);
        }
        a %= 65521;
        b %= 65521;
    }
    b << 16 | a
}

// ---- deflate, RFC 1951

const LBASE: [u16; 29] =
    [3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258];
const LEXT: [u8; 29] = [0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0];

/// Bits as they go into the stream, the first in the lowest bit.
#[derive(Clone, Copy)]
struct Code {
    bits: u32,
    n: u32,
}

const fn reversed(v: u32, n: u32) -> u32 {
    v.reverse_bits() >> (32 - n)
}

/// The fixed literal/length code of symbol v (3.2.6).
const fn symbol(v: u32) -> Code {
    let (code, n) = match v {
        0..144 => (0x30 + v, 8),
        144..256 => (0x190 + v - 144, 9),
        256..280 => (v - 256, 7),
        _ => (0xC0 + v - 280, 8),
    };
    Code { bits: reversed(code, n), n }
}

const LITERAL: [Code; 256] = {
    let mut t = [Code { bits: 0, n: 0 }; 256];
    let mut i = 0;
    while i < 256 {
        t[i] = symbol(i as u32);
        i += 1;
    }
    t
};

const MATCH_MAX: usize = 258;

/// By match length: the length's symbol and its extra bits.
const LENGTH: [Code; MATCH_MAX + 1] = {
    let mut t = [Code { bits: 0, n: 0 }; MATCH_MAX + 1];
    let (mut len, mut k) = (3, 0);
    while len <= MATCH_MAX {
        if k + 1 < LBASE.len() && LBASE[k + 1] as usize <= len {
            k += 1;
        }
        let s = symbol(257 + k as u32);
        t[len] = Code { bits: s.bits | ((len - LBASE[k] as usize) as u32) << s.n, n: s.n + LEXT[k] as u32 };
        len += 1;
    }
    t
};

/// The distance's symbol and its extra bits (dist from 1 to 32768).
fn distance(dist: usize) -> Code {
    let d = dist as u32 - 1;
    // Two symbols for each power of two: the bit below the highest one picks, the bits under that are the extra ones.
    let (sym, ext) = if d < 4 { (d, 0) } else { (2 * d.ilog2() + (d >> (d.ilog2() - 1) & 1), d.ilog2() - 1) };
    Code { bits: reversed(sym, 5) | (d & ((1 << ext) - 1)) << 5, n: 5 + ext }
}

struct Bits<'a> {
    out: &'a mut Vec<u8>, // has the room for the whole stream
    bits: u64,
    n: u32,
}

impl Bits<'_> {
    #[inline(always)]
    fn put(&mut self, c: Code) {
        self.bits |= u64::from(c.bits) << self.n;
        self.n += c.n;
        if self.n >= 32 {
            self.out.extend_from_slice(&(self.bits as u32).to_le_bytes());
            self.bits >>= 32;
            self.n -= 32;
        }
    }

    fn finish(self) {
        let used = self.n.div_ceil(8) as usize;
        self.out.extend_from_slice(&self.bits.to_le_bytes()[..used]);
    }
}

const HASH_BITS: u32 = 15;
type Head = [i32; 1 << HASH_BITS];

#[inline(always)]
fn hash(a: u8, b: u8, c: u8) -> usize {
    ((u32::from(a) << 16 | u32::from(b) << 8 | u32::from(c)).wrapping_mul(2_654_435_761) >> (32 - HASH_BITS)) as usize
}

/// How many bytes at the start of a and b are the same.
#[inline(always)]
fn common(a: &[u8], b: &[u8]) -> usize {
    let mut n = 0;
    for (x, y) in a.as_chunks::<8>().0.iter().zip(b.as_chunks::<8>().0) {
        let differ = u64::from_le_bytes(*x) ^ u64::from_le_bytes(*y);
        if differ != 0 {
            return n + (differ.trailing_zeros() / 8) as usize;
        }
        n += 8;
    }
    n + a[n..].iter().zip(&b[n..]).take_while(|(x, y)| x == y).count()
}

/// zlib stream of src: one fixed-Huffman block, greedy matches through a hash of the last position of each 3-byte key.
fn deflate_fixed(src: &[u8], out: &mut Vec<u8>, head: &mut Head) {
    out.extend_from_slice(&[0x78, 0x01]);
    let mut b = Bits { out, bits: 0, n: 0 };
    b.put(Code { bits: 0b011, n: 3 }); // the last block, fixed codes
    let mut i = 0;
    while let Some(&[v, v1, v2]) = src[i..].first_chunk() {
        let slot = &mut head[hash(v, v1, v2)];
        let c = std::mem::replace(slot, i as i32); // negative past 2 GiB: such a position is never matched
        if c >= 0 && i - c as usize <= 32768 {
            let c = c as usize;
            let lim = (src.len() - i).min(MATCH_MAX);
            let len = common(&src[c..c + lim], &src[i..i + lim]);
            if len >= 3 {
                b.put(LENGTH[len]);
                b.put(distance(i - c));
                let end = (i + len + 2).min(src.len());
                for (s, key) in (i + 1..).zip(src[i + 1..end].windows(3)) {
                    head[hash(key[0], key[1], key[2])] = s as i32;
                }
                i += len;
                continue;
            }
        }
        b.put(LITERAL[usize::from(v)]);
        i += 1;
    }
    for &v in &src[i..] {
        b.put(LITERAL[usize::from(v)]);
    }
    b.put(symbol(256));
    b.finish();
    out.extend_from_slice(&adler32(src).to_be_bytes());
}

// ---- PNG

#[inline(always)]
fn paeth(a: u8, b: u8, c: u8) -> u8 {
    let (ia, ib, ic) = (i16::from(a), i16::from(b), i16::from(c));
    let (pa, pb, pc) = ((ib - ic).abs(), (ia - ic).abs(), (ia + ib - 2 * ic).abs());
    if pa <= pb && pa <= pc {
        a
    } else if pb <= pc {
        b
    } else {
        c
    }
}

/// The Paeth row of the RGBA row cur under the row up.
fn filter_row(cur: &[[u8; 4]], up: &[[u8; 4]], out: &mut [u8]) {
    out[0] = 4;
    let (mut a, mut c) = ([0u8; 4], [0u8; 4]);
    for ((o, v), b) in out[1..].as_chunks_mut::<3>().0.iter_mut().zip(cur).zip(up) {
        for k in 0..3 {
            o[k] = v[k].wrapping_sub(paeth(a[k], b[k], c[k]));
        }
        (a, c) = (*v, *b);
    }
}

fn zeroed<T: Copy + Default>(n: usize) -> Option<Vec<T>> {
    let mut v = Vec::new();
    v.try_reserve_exact(n).ok()?;
    v.resize(n, T::default());
    Some(v)
}

/// Appends a chunk whose data `fill` appends.
fn chunk(out: &mut Vec<u8>, kind: &[u8; 4], fill: impl FnOnce(&mut Vec<u8>)) -> Option<()> {
    let at = out.len();
    out.extend_from_slice(&[0; 4]);
    out.extend_from_slice(kind);
    fill(out);
    let n = u32::try_from(out.len() - at - 8).ok()?; // PNG has no larger chunk
    out[at..at + 4].copy_from_slice(&n.to_be_bytes());
    let crc = crc32(&out[at + 4..]);
    out.extend_from_slice(&crc.to_be_bytes());
    Some(())
}

/// rgba (w x h, 4 bytes a pixel, alpha dropped) as the bytes of an RGB PNG. None when out of memory, when rgba is
/// shorter than the picture or when the picture is too large for one chunk.
pub fn encode_rgb(rgba: &[u8], w: u32, h: u32) -> Option<Vec<u8>> {
    let (wn, hn) = (w as usize, h as usize);
    let row = 1 + 3 * wn;
    let raw_n = row.checked_mul(hn)?;
    let pixels = rgba.get(..wn.checked_mul(hn)?.checked_mul(4)?)?.as_chunks::<4>().0;
    let mut raw = zeroed::<u8>(raw_n)?;
    let mut out = Vec::new();
    out.try_reserve_exact(raw_n.checked_add(raw_n / 8)?.checked_add(OVERHEAD)?).ok()?; // 9 bits a byte at worst
    let mut head = zeroed::<i32>(1 << HASH_BITS)?;
    head.fill(-1);
    let head: &mut Head = head.as_mut_slice().try_into().ok()?;

    for (y, line) in raw.chunks_exact_mut(row).enumerate() {
        let cur = &pixels[y * wn..(y + 1) * wn];
        match y {
            0 => filter_first(cur, line),
            _ => filter_row(cur, &pixels[(y - 1) * wn..y * wn], line),
        }
    }

    out.extend_from_slice(&SIGNATURE);
    chunk(&mut out, b"IHDR", |o| {
        o.extend_from_slice(&w.to_be_bytes());
        o.extend_from_slice(&h.to_be_bytes());
        o.extend_from_slice(&[8, 2, 0, 0, 0]);
    })?;
    chunk(&mut out, b"IDAT", |o| deflate_fixed(&raw, o, head))?;
    chunk(&mut out, b"IEND", |_| ())?;
    Some(out)
}

/// filter_row with nothing above: Paeth picks the pixel to the left.
fn filter_first(cur: &[[u8; 4]], out: &mut [u8]) {
    out[0] = 4;
    let mut a = [0u8; 4];
    for (o, v) in out[1..].as_chunks_mut::<3>().0.iter_mut().zip(cur) {
        for k in 0..3 {
            o[k] = v[k].wrapping_sub(a[k]);
        }
        a = *v;
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// A 7 x 5 picture as runtime/png_write.c writes it (its rows checked with zlib).
    #[test]
    fn small_picture() {
        let mut px = Vec::new();
        for y in 0..5u8 {
            for x in 0..7u8 {
                px.extend_from_slice(&[x * 30, y * 50, if x > 3 { 200 } else { 10 }, 9]);
            }
        }
        let want = [
            0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00, 0x00, 0x0D, 0x49, 0x48, 0x44, 0x52, 0x00, 0x00,
            0x00, 0x07, 0x00, 0x00, 0x00, 0x05, 0x08, 0x02, 0x00, 0x00, 0x00, 0x06, 0xF8, 0x61, 0x8F, 0x00, 0x00, 0x00,
            0x1C, 0x49, 0x44, 0x41, 0x54, 0x78, 0x01, 0x63, 0x61, 0x60, 0xE0, 0x92, 0x63, 0x60, 0x80, 0xA1, 0x7D, 0x60,
            0x92, 0x81, 0x85, 0xC1, 0x88, 0x01, 0x13, 0x50, 0x2E, 0x0A, 0x00, 0xBE, 0xF0, 0x02, 0x59, 0x61, 0x30, 0x52,
            0xC3, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4E, 0x44, 0xAE, 0x42, 0x60, 0x82,
        ];
        assert_eq!(encode_rgb(&px, 7, 5).unwrap(), want);
    }

    #[test]
    fn codes_of_every_length_and_distance() {
        for (len, code) in LENGTH.iter().enumerate().skip(3) {
            let k = LBASE.iter().rposition(|&b| usize::from(b) <= len).unwrap();
            let s = symbol(257 + k as u32);
            assert_eq!(code.n, s.n + u32::from(LEXT[k]));
            assert_eq!(code.bits >> s.n, (len - usize::from(LBASE[k])) as u32, "length {len}");
        }
        let mut base = 1;
        for sym in 0..30u32 {
            let ext = (sym / 2).saturating_sub(1);
            for dist in [base, base + (1 << ext) - 1] {
                let c = distance(dist);
                assert_eq!((c.bits & 31, c.n), (reversed(sym, 5), 5 + ext), "distance {dist}");
                assert_eq!((c.bits >> 5) as usize, dist - base);
            }
            base += 1 << ext;
        }
        assert_eq!(base, 32769);
    }

    #[test]
    fn worst_case_fits_the_reserve() {
        let mut v = 1u32;
        let noise = std::iter::repeat_with(|| {
            v = v.wrapping_mul(0x0801_0005).wrapping_add(0x3141_5927);
            (v >> 24) as u8 | 0x90 // the 9-bit codes
        });
        let px: Vec<u8> = noise.take(100 * 100 * 4).collect();
        let raw = 100 * 301;
        assert!(encode_rgb(&px, 100, 100).unwrap().len() <= raw + raw / 8 + OVERHEAD);
    }

    #[test]
    fn sizes_that_do_not_fit() {
        assert!(encode_rgb(&[0; 15], 2, 2).is_none());
        assert!(encode_rgb(&[], u32::MAX, u32::MAX).is_none());
        assert!(encode_rgb(&[], 0, 0).is_some());
    }
}
