//! Deflate (RFC 1951) from a stream to a sink, with a cap on what comes out. Both ZIP readers of the launcher use it:
//! the save importer (whole file in memory) and the mod installer (gigabytes, 32 KiB at a time).

use std::io::Read;

/// The farthest a match may reach back, and the size of the pieces handed to the sink.
pub const WINDOW: usize = 32768;
const MAX_BITS: usize = 15;
const FAST_BITS: usize = 10;

#[derive(Debug)]
pub enum Error<E> {
    /// Not a Deflate stream, cut short, or it holds more than `limit` bytes.
    Corrupt,
    Read(std::io::Error),
    Sink(E),
}

/// Which code sets that zlib refuses are let through.
#[derive(Clone, Copy, PartialEq, Eq)]
pub enum Codes {
    /// As zlib: a set of code lengths leaves no code unused, except a single one-bit code.
    Complete,
    /// Unused codes are an error only when the stream uses one.
    Sparse,
}

/// The canonical code of one alphabet: a table for codes up to FAST_BITS, counts and sorted symbols for longer ones.
struct Huffman {
    fast: [u16; 1 << FAST_BITS], // symbol << 4 | length; 0: a longer code or none
    counts: [u16; MAX_BITS + 1],
    symbols: [u16; 288],
}

enum Set {
    Complete,
    Incomplete,
}

impl Huffman {
    /// None when more codes are given than the lengths allow.
    fn new(lengths: &[u8]) -> Option<(Self, Set)> {
        let mut h = Huffman { fast: [0; 1 << FAST_BITS], counts: [0; MAX_BITS + 1], symbols: [0; 288] };
        for &l in lengths {
            h.counts[l as usize] += 1;
        }
        let unused = h.counts[0] as usize;
        h.counts[0] = 0;
        let mut left = 1i32;
        for &n in &h.counts[1..] {
            left = (left << 1) - n as i32;
            if left < 0 {
                return None;
            }
        }
        let mut at = [0u16; MAX_BITS + 2];
        let mut code = [0u16; MAX_BITS + 2];
        for l in 1..=MAX_BITS {
            at[l + 1] = at[l] + h.counts[l];
            code[l + 1] = (code[l] + h.counts[l]) << 1;
        }
        for (symbol, &l) in lengths.iter().enumerate().filter(|(_, l)| **l > 0) {
            let l = l as usize;
            h.symbols[at[l] as usize] = symbol as u16;
            at[l] += 1;
            if l <= FAST_BITS {
                let first = (code[l].reverse_bits() >> (16 - l)) as usize; // codes come lowest bit first
                h.fast[first..].iter_mut().step_by(1 << l).for_each(|e| *e = (symbol as u16) << 4 | l as u16);
            }
            code[l] += 1;
        }
        // an alphabet without codes counts as complete: reading a symbol of it fails
        Some((h, if left == 0 || unused == lengths.len() { Set::Complete } else { Set::Incomplete }))
    }
}

struct Bits<R> {
    from: R,
    buf: Box<[u8]>,
    at: usize,
    len: usize,
    bits: u64,
    count: u32,
}

impl<R: Read> Bits<R> {
    /// Up to 32 bits and more in `bits` while the input lasts.
    #[inline]
    fn fill<E>(&mut self) -> Result<(), Error<E>> {
        if self.count >= 32 {
            return Ok(());
        }
        if let Some(four) = self.buf[..self.len].get(self.at..self.at + 4) {
            let v = u32::from_le_bytes([four[0], four[1], four[2], four[3]]);
            self.bits |= (v as u64) << self.count;
            self.at += 4;
            self.count += 32;
            return Ok(());
        }
        self.fill_slow()
    }

    #[cold]
    fn fill_slow<E>(&mut self) -> Result<(), Error<E>> {
        while self.count < 32 {
            if self.at == self.len {
                self.len = loop {
                    match self.from.read(&mut self.buf) {
                        Err(e) if e.kind() == std::io::ErrorKind::Interrupted => continue,
                        r => break r.map_err(Error::Read)?,
                    }
                };
                self.at = 0;
                if self.len == 0 {
                    return Ok(()); // the end: whoever needs more bits than are left finds the stream corrupt
                }
            }
            self.bits |= (self.buf[self.at] as u64) << self.count;
            self.at += 1;
            self.count += 8;
        }
        Ok(())
    }

    #[inline]
    fn take<E>(&mut self, n: u32) -> Result<u32, Error<E>> {
        self.fill()?;
        if self.count < n {
            return Err(Error::Corrupt);
        }
        let v = (self.bits & ((1 << n) - 1)) as u32;
        self.bits >>= n;
        self.count -= n;
        Ok(v)
    }

    #[inline]
    fn symbol<E>(&mut self, h: &Huffman) -> Result<usize, Error<E>> {
        self.fill()?;
        let e = h.fast[(self.bits & ((1 << FAST_BITS) - 1)) as usize];
        let len = (e & 15) as u32;
        if e != 0 && len <= self.count {
            self.bits >>= len;
            self.count -= len;
            return Ok((e >> 4) as usize);
        }
        let (mut code, mut first, mut index) = (0i32, 0i32, 0i32);
        for len in 1..=MAX_BITS.min(self.count as usize) {
            code |= (self.bits >> (len - 1) & 1) as i32;
            let n = h.counts[len] as i32;
            if code - n < first {
                self.bits >>= len;
                self.count -= len as u32;
                return Ok(h.symbols[(index + code - first) as usize] as usize);
            }
            index += n;
            first = (first + n) << 1;
            code <<= 1;
        }
        Err(Error::Corrupt)
    }
}

struct Out<F> {
    window: Box<[u8; WINDOW]>,
    at: usize,
    written: u64,
    limit: u64,
    sink: F,
}

impl<E, F: FnMut(&[u8]) -> Result<(), E>> Out<F> {
    fn flush(&mut self) -> Result<(), Error<E>> {
        if self.at > 0 {
            (self.sink)(&self.window[..self.at]).map_err(Error::Sink)?;
            self.at = 0;
        }
        Ok(())
    }

    #[inline]
    fn room(&self, n: usize) -> Result<(), Error<E>> {
        if n as u64 > self.limit - self.written { Err(Error::Corrupt) } else { Ok(()) }
    }

    #[inline]
    fn byte(&mut self, b: u8) -> Result<(), Error<E>> {
        self.room(1)?;
        self.window[self.at] = b;
        self.at += 1;
        self.written += 1;
        if self.at == WINDOW { self.flush() } else { Ok(()) }
    }

    fn copy(&mut self, distance: usize, mut len: usize) -> Result<(), Error<E>> {
        if distance as u64 > self.written {
            return Err(Error::Corrupt);
        }
        self.room(len)?;
        while len > 0 {
            let from = (self.at + WINDOW - distance) % WINDOW;
            // a run that neither wraps nor reads what it writes goes in one piece
            let n = len.min(WINDOW - self.at).min(WINDOW - from).min(distance);
            self.window.copy_within(from..from + n, self.at);
            self.at += n;
            self.written += n as u64;
            len -= n;
            if self.at == WINDOW {
                self.flush()?;
            }
        }
        Ok(())
    }
}

const LENGTH: [(u16, u8); 29] = [
    (3, 0),
    (4, 0),
    (5, 0),
    (6, 0),
    (7, 0),
    (8, 0),
    (9, 0),
    (10, 0),
    (11, 1),
    (13, 1),
    (15, 1),
    (17, 1),
    (19, 2),
    (23, 2),
    (27, 2),
    (31, 2),
    (35, 3),
    (43, 3),
    (51, 3),
    (59, 3),
    (67, 4),
    (83, 4),
    (99, 4),
    (115, 4),
    (131, 5),
    (163, 5),
    (195, 5),
    (227, 5),
    (258, 0),
];
const DISTANCE: [(u16, u8); 30] = [
    (1, 0),
    (2, 0),
    (3, 0),
    (4, 0),
    (5, 1),
    (7, 1),
    (9, 2),
    (13, 2),
    (17, 3),
    (25, 3),
    (33, 4),
    (49, 4),
    (65, 5),
    (97, 5),
    (129, 6),
    (193, 6),
    (257, 7),
    (385, 7),
    (513, 8),
    (769, 8),
    (1025, 9),
    (1537, 9),
    (2049, 10),
    (3073, 10),
    (4097, 11),
    (6145, 11),
    (8193, 12),
    (12289, 12),
    (16385, 13),
    (24577, 13),
];
const LENGTH_ORDER: [usize; 19] = [16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15];

/// Decompresses `from` into `sink`, pieces of WINDOW bytes and a last shorter one. Returns the bytes written; more than
/// `limit` is an error. What follows the last block is not looked at.
pub fn inflate<R: Read, E>(
    from: R,
    limit: u64,
    codes: Codes,
    sink: impl FnMut(&[u8]) -> Result<(), E>,
) -> Result<u64, Error<E>> {
    let mut s = Bits { from, buf: vec![0; 65536].into(), at: 0, len: 0, bits: 0, count: 0 };
    let window = vec![0u8; WINDOW].into_boxed_slice().try_into().map_err(|_| Error::Corrupt)?;
    let mut out = Out { window, at: 0, written: 0, limit, sink };
    loop {
        let last = s.take(1)? == 1;
        match s.take(2)? {
            0 => stored(&mut s, &mut out)?,
            1 => {
                let mut lengths = [8u8; 288];
                lengths[144..256].fill(9);
                lengths[256..280].fill(7);
                let (Some((literals, _)), Some((distances, _))) = (Huffman::new(&lengths), Huffman::new(&[5; 32]))
                else {
                    return Err(Error::Corrupt);
                };
                block(&mut s, &mut out, &literals, &distances)?;
            }
            2 => {
                let (literals, distances) = dynamic(&mut s, codes)?;
                block(&mut s, &mut out, &literals, &distances)?;
            }
            _ => return Err(Error::Corrupt),
        }
        if last {
            out.flush()?;
            return Ok(out.written);
        }
    }
}

fn stored<R: Read, E, F: FnMut(&[u8]) -> Result<(), E>>(s: &mut Bits<R>, out: &mut Out<F>) -> Result<(), Error<E>> {
    s.take(s.count % 8)?;
    let len = s.take(16)?;
    if s.take(16)? != !len & 0xFFFF {
        return Err(Error::Corrupt);
    }
    for _ in 0..len {
        let b = s.take(8)?;
        out.byte(b as u8)?;
    }
    Ok(())
}

/// The two code sets a dynamic block starts with.
fn dynamic<R: Read, E>(s: &mut Bits<R>, codes: Codes) -> Result<(Huffman, Huffman), Error<E>> {
    let literals = s.take(5)? as usize + 257;
    let distances = s.take(5)? as usize + 1;
    let given = s.take(4)? as usize + 4;
    if literals > 286 || distances > 30 {
        return Err(Error::Corrupt);
    }
    let mut lengths = [0u8; 19];
    for &i in &LENGTH_ORDER[..given] {
        lengths[i] = s.take(3)? as u8;
    }
    let set = |lengths: &[u8], single: bool| -> Result<Huffman, Error<E>> {
        match Huffman::new(lengths) {
            Some((h, Set::Complete)) => Ok(h),
            Some((h, Set::Incomplete))
                if codes == Codes::Sparse || single && lengths.iter().filter(|l| **l > 0).count() == 1 =>
            {
                Ok(h)
            }
            _ => Err(Error::Corrupt),
        }
    };
    let code_lengths = set(&lengths, false)?;
    let mut lengths = [0u8; 286 + 30];
    let total = literals + distances;
    let mut at = 0;
    while at < total {
        let (value, times) = match s.symbol(&code_lengths)? {
            n @ 0..16 => (n as u8, 1),
            16 => (*lengths[..at].last().ok_or(Error::Corrupt)?, 3 + s.take(2)? as usize),
            17 => (0, 3 + s.take(3)? as usize),
            _ => (0, 11 + s.take(7)? as usize),
        };
        lengths[..total].get_mut(at..at + times).ok_or(Error::Corrupt)?.fill(value);
        at += times;
    }
    if lengths[256] == 0 {
        return Err(Error::Corrupt); // no end-of-block code
    }
    Ok((set(&lengths[..literals], true)?, set(&lengths[literals..total], true)?))
}

fn block<R: Read, E, F: FnMut(&[u8]) -> Result<(), E>>(
    s: &mut Bits<R>,
    out: &mut Out<F>,
    literals: &Huffman,
    distances: &Huffman,
) -> Result<(), Error<E>> {
    loop {
        match s.symbol(literals)? {
            b @ 0..256 => out.byte(b as u8)?,
            256 => return Ok(()),
            n => {
                let &(base, extra) = LENGTH.get(n - 257).ok_or(Error::Corrupt)?;
                let len = base as usize + s.take(extra as u32)? as usize;
                let &(base, extra) = DISTANCE.get(s.symbol(distances)?).ok_or(Error::Corrupt)?;
                out.copy(base as usize + s.take(extra as u32)? as usize, len)?;
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn run(data: &[u8], limit: u64, codes: Codes) -> Option<Vec<u8>> {
        let mut out = Vec::new();
        inflate(data, limit, codes, |p| {
            out.extend_from_slice(p);
            Ok::<_, ()>(())
        })
        .ok()
        .map(|_| out)
    }

    #[test]
    fn stored_fixed_and_dynamic_blocks() {
        assert_eq!(run(&[1, 3, 0, 0xFC, 0xFF, b'a', b'b', b'c'], 3, Codes::Complete).unwrap(), b"abc");
        // zlib.compressobj(9, DEFLATED, -15) of b"hello hello hello hello"
        let fixed = [0xcb, 0x48, 0xcd, 0xc9, 0xc9, 0x57, 0xc8, 0x40, 0x27, 0x01];
        assert_eq!(run(&fixed, 100, Codes::Complete).unwrap(), b"hello hello hello hello");
        assert_eq!(run(&fixed, 22, Codes::Complete), None, "one byte over the limit");
    }

    #[test]
    fn every_cut_is_refused() {
        let fixed = [0xcb, 0x48, 0xcd, 0xc9, 0xc9, 0x57, 0xc8, 0x40, 0x27, 0x01];
        for n in 0..fixed.len() {
            assert_eq!(run(&fixed[..n], 100, Codes::Sparse), None, "cut to {n}");
        }
    }

    #[test]
    fn a_match_before_the_start_is_refused() {
        // fixed block: length 3 (257: 0000001), distance 1 (00000), end
        assert_eq!(run(&[0b0000_0011, 0b0000_0010, 0, 0], 100, Codes::Sparse), None);
    }

    #[test]
    fn too_many_codes_are_refused() {
        assert!(Huffman::new(&[1, 1, 1]).is_none());
        assert!(matches!(Huffman::new(&[1, 1]), Some((_, Set::Complete))));
        assert!(matches!(Huffman::new(&[1, 2]), Some((_, Set::Incomplete))));
    }
}
