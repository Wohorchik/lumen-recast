//! ZIP archives of mods: the directory with Zip64, and stored and Deflate entries handed out in pieces with their
//! CRC-32 checked. savezip.rs stays apart: it keeps the archive in memory and stops at 256 MiB, too little for texture
//! mods. Names come out as the archive wrote them ('\' turned into '/'): the installer decides which are safe.

use std::io::{Read, Seek, SeekFrom};

use crate::bytes::{u16_at, u32_at, u64_at};
use crate::crc32::crc32;
use crate::inflate::{self, Codes, inflate};

const MAX_DIRECTORY: u64 = 64 << 20;
const PIECE: usize = 65536;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Error {
    /// The archive cannot be read.
    Read,
    /// The sink could not write.
    Write,
    Corrupt,
    TooBig,
    /// A password, or a compression method other than Deflate.
    Unsupported,
    Crc,
    /// The sink wants no more.
    Cancelled,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Entry {
    /// '/' separators; a folder keeps its trailing '/'.
    pub name: String,
    pub packed: u64,
    pub unpacked: u64,
    /// Where its local header is.
    pub at: u64,
    pub crc: u32,
    /// 0 stored, 8 Deflate.
    pub method: u16,
    pub link: bool,
    pub encrypted: bool,
    /// The name is neither Unicode nor another code page's text: it looks like UTF-8 and encodes no character.
    /// `name` has U+FFFD in its place.
    pub bad_name: bool,
}

impl Entry {
    pub fn folder(&self) -> bool {
        self.name.ends_with('/')
    }

    /// Whether `Archive::extract` can unpack it.
    pub fn supported(&self) -> bool {
        !self.encrypted && matches!(self.method, 0 | 8)
    }
}

pub struct Archive<R> {
    from: R,
    size: u64,
    entries: Vec<Entry>,
}

/// Bytes shaped like UTF-8 (a lead byte, then as many of 10xxxxxx as it asks for), overlong forms and all: what decides
/// between UTF-8 and the packer's code page when the bytes are not strict UTF-8.
fn shaped_as_utf8(mut b: &[u8]) -> bool {
    while let Some((&lead, rest)) = b.split_first() {
        let more = match lead {
            0..0x80 => 0,
            0xC0..0xE0 => 1,
            0xE0..0xF0 => 2,
            0xF0..0xF8 => 3,
            _ => return false,
        };
        let Some((more, rest)) = rest.split_at_checked(more) else { return false };
        if more.iter().any(|c| c >> 6 != 2) {
            return false;
        }
        b = rest;
    }
    true
}

/// Sizes and offset of an entry that are too large for its 32-bit fields: the extra field of id 1, in this order.
fn zip64_extra(mut extra: &[u8], fields: [&mut u64; 3]) {
    while let (Some(id), Some(size)) = (u16_at(extra, 0), u16_at(extra, 2)) {
        let Some(value) = extra.get(4..4 + size as usize) else { return };
        if id == 1 {
            let mut at = 0;
            for f in fields.into_iter().filter(|f| **f == 0xFFFF_FFFF) {
                if let Some(v) = u64_at(value, at) {
                    *f = v;
                    at += 8;
                }
            }
            return;
        }
        extra = &extra[4 + size as usize..];
    }
}

/// One entry of the directory `cd`, and what follows it.
fn entry<'a>(cd: &'a [u8], code_page: &impl Fn(&[u8]) -> String) -> Option<(Entry, &'a [u8])> {
    let (h, rest) = cd.split_first_chunk::<46>()?;
    let u16_of = |i: usize| u16::from_le_bytes([h[i], h[i + 1]]);
    let u32_of = |i: usize| u32::from_le_bytes([h[i], h[i + 1], h[i + 2], h[i + 3]]);
    if u32_of(0) != 0x0201_4B50 {
        return None;
    }
    let (raw, rest) = rest.split_at_checked(u16_of(28) as usize)?;
    let (extra, rest) = rest.split_at_checked(u16_of(30) as usize)?;
    let (_comment, rest) = rest.split_at_checked(u16_of(32) as usize)?;
    let (mut packed, mut unpacked, mut at) = (u32_of(20) as u64, u32_of(24) as u64, u32_of(42) as u64);
    zip64_extra(extra, [&mut unpacked, &mut packed, &mut at]);
    let (name, bad_name) = match std::str::from_utf8(raw) {
        Ok(s) => (s.to_owned(), false),
        Err(_) if shaped_as_utf8(raw) => (String::from_utf8_lossy(raw).into_owned(), true),
        Err(_) => (code_page(raw), false),
    };
    let entry = Entry {
        name: if name.contains('\\') { name.replace('\\', "/") } else { name },
        packed,
        unpacked,
        at,
        crc: u32_of(16),
        method: u16_of(10),
        link: matches!(h[5], 3 | 19) && u32_of(38) >> 16 & 0xF000 == 0xA000, // made on Unix or macOS
        encrypted: u16_of(8) & 1 != 0,
        bad_name,
    };
    Some((entry, rest))
}

impl<R: Read + Seek> Archive<R> {
    /// Reads the directory. `code_page` turns a name that is not UTF-8 into text: the packer's console code page.
    pub fn open(mut from: R, max_entries: u64, code_page: impl Fn(&[u8]) -> String) -> Result<Self, Error> {
        let size = from.seek(SeekFrom::End(0)).map_err(|_| Error::Read)?;
        if size < 22 {
            return Err(Error::Corrupt);
        }
        let mut read = |at: u64, n: usize| {
            let mut b = vec![0; n];
            from.seek(SeekFrom::Start(at)).and_then(|_| from.read_exact(&mut b)).map(|()| b).map_err(|_| Error::Read)
        };
        // the end record: the last one whose comment ends where the file ends
        let tail_at = size - size.min(22 + 65535);
        let tail = read(tail_at, (size - tail_at) as usize)?;
        let end = (0..=tail.len() - 22)
            .rev()
            .find(|&i| {
                u32_at(&tail, i) == Some(0x0605_4B50)
                    && u16_at(&tail, i + 20).is_some_and(|comment| i + 22 + comment as usize == tail.len())
            })
            .ok_or(Error::Corrupt)?;
        let field = |at: usize| u32_at(&tail, end + at).map(u64::from).ok_or(Error::Corrupt);
        let mut count = u16_at(&tail, end + 10).map(u64::from).ok_or(Error::Corrupt)?;
        let (mut cd_size, mut cd_at) = (field(12)?, field(16)?);
        let end = tail_at + end as u64;
        if end >= 20 && (count == 0xFFFF || cd_size == 0xFFFF_FFFF || cd_at == 0xFFFF_FFFF) {
            let locator = read(end - 20, 20)?;
            if u32_at(&locator, 0) == Some(0x0706_4B50) {
                let at = u64_at(&locator, 8).filter(|&at| at <= size && size - at >= 56).ok_or(Error::Corrupt)?;
                let z = read(at, 56).map_err(|_| Error::Corrupt)?;
                if u32_at(&z, 0) != Some(0x0606_4B50) {
                    return Err(Error::Corrupt);
                }
                let field = |at: usize| u64_at(&z, at).ok_or(Error::Corrupt);
                (count, cd_size, cd_at) = (field(32)?, field(40)?, field(48)?);
            }
        }
        if count > max_entries || cd_size > MAX_DIRECTORY {
            return Err(Error::TooBig);
        }
        if cd_at > size || cd_size > size - cd_at {
            return Err(Error::Corrupt);
        }
        let directory = read(cd_at, cd_size as usize)?;
        let mut rest = &directory[..];
        let mut entries = Vec::new();
        for _ in 0..count {
            let (e, next) = entry(rest, &code_page).ok_or(Error::Corrupt)?;
            entries.push(e);
            rest = next;
        }
        Ok(Archive { from, size, entries })
    }

    pub fn entries(&self) -> &[Entry] {
        &self.entries
    }

    /// Hands entry i to `sink` in pieces of at most 64 KiB, never more than the directory said it holds. Its size and
    /// CRC are known to be right only when this returns Ok: until then what the sink got is not to be used.
    pub fn extract(&mut self, i: usize, mut sink: impl FnMut(&[u8]) -> Result<(), Error>) -> Result<(), Error> {
        let e = self.entries.get(i).ok_or(Error::Read)?;
        if !e.supported() {
            return Err(Error::Unsupported);
        }
        if e.at > self.size || self.size - e.at < 30 {
            return Err(Error::Corrupt);
        }
        let mut h = [0u8; 30];
        let read = self.from.seek(SeekFrom::Start(e.at)).and_then(|_| self.from.read_exact(&mut h));
        if read.is_err() || !h.starts_with(b"PK\x03\x04") {
            return Err(Error::Corrupt);
        }
        // the lengths of the local name and extra field, which need not be the directory's
        let skip = |i: usize| u16::from_le_bytes([h[i], h[i + 1]]) as u64;
        let data = e.at + 30 + skip(26) + skip(28);
        if data > self.size || e.packed > self.size - data {
            return Err(Error::Corrupt);
        }
        self.from.seek(SeekFrom::Start(data)).map_err(|_| Error::Read)?;
        let mut crc = 0;
        let mut sink = |piece: &[u8]| {
            crc = crc32(piece, crc);
            sink(piece)
        };
        if e.method == 0 {
            if e.packed != e.unpacked {
                return Err(Error::Corrupt);
            }
            let mut buf = vec![0; PIECE.min(e.packed as usize)];
            let mut left = e.packed;
            while left > 0 {
                let piece = &mut buf[..left.min(PIECE as u64) as usize];
                self.from.read_exact(piece).map_err(|_| Error::Read)?;
                sink(piece)?;
                left -= piece.len() as u64;
            }
        } else {
            // zlib is stricter about unused codes; what this reader has always taken stays good
            match inflate((&mut self.from).take(e.packed), e.unpacked, Codes::Sparse, &mut sink) {
                Ok(n) if n == e.unpacked => {}
                Ok(_) | Err(inflate::Error::Corrupt) => return Err(Error::Corrupt),
                Err(inflate::Error::Read(_)) => return Err(Error::Read),
                Err(inflate::Error::Sink(e)) => return Err(e),
            }
        }
        if crc == e.crc { Ok(()) } else { Err(Error::Crc) }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::io::Cursor;

    /// One entry as an archive holds it; `big` puts sizes and offset into Zip64 fields.
    #[derive(Clone, Default)]
    struct Raw {
        name: Vec<u8>,
        packed: Vec<u8>,
        unpacked: u64,
        crc: u32,
        method: u16,
        flags: u16,
        made_by: u8,
        attributes: u32,
        big: bool,
    }

    fn stored(name: &str, data: &[u8]) -> Raw {
        Raw {
            name: name.into(),
            packed: data.into(),
            unpacked: data.len() as u64,
            crc: crc32(data, 0),
            ..Raw::default()
        }
    }

    fn archive(entries: &[Raw], zip64_end: bool, comment: &[u8]) -> Vec<u8> {
        let (mut out, mut cd) = (Vec::new(), Vec::new());
        for e in entries {
            let at = out.len() as u64;
            let mut common = Vec::new();
            [20, e.flags, e.method, 0, 0].iter().for_each(|v: &u16| common.extend(v.to_le_bytes()));
            common.extend(e.crc.to_le_bytes());
            let field = |v: u64| if e.big { u32::MAX } else { v as u32 }.to_le_bytes();
            common.extend(field(e.packed.len() as u64));
            common.extend(field(e.unpacked));
            common.extend((e.name.len() as u16).to_le_bytes());
            out.extend(b"PK\x03\x04");
            out.extend(&common);
            out.extend(3u16.to_le_bytes()); // an extra field the directory does not have
            out.extend(&e.name);
            out.extend(b"xyz");
            out.extend(&e.packed);
            let mut extra = vec![0xFE, 0xCA, 1, 0, 0]; // an unknown field first
            if e.big {
                extra.extend([1, 0, 24, 0]);
                [e.unpacked, e.packed.len() as u64, at].iter().for_each(|v| extra.extend(v.to_le_bytes()));
            }
            cd.extend(b"PK\x01\x02");
            cd.extend([20, e.made_by]);
            cd.extend(&common);
            cd.extend((extra.len() as u16).to_le_bytes());
            cd.extend([0; 6]);
            cd.extend(e.attributes.to_le_bytes());
            cd.extend(field(at));
            cd.extend(&e.name);
            cd.extend(extra);
        }
        let (at, size, count) = (out.len() as u64, cd.len() as u64, entries.len() as u64);
        out.extend(cd);
        if zip64_end {
            let end = out.len() as u64;
            out.extend(b"PK\x06\x06");
            out.extend([0; 28]);
            [count, size, at].iter().for_each(|v| out.extend(v.to_le_bytes()));
            out.extend(b"PK\x06\x07");
            out.extend([0; 4]);
            out.extend(end.to_le_bytes());
            out.extend([0; 4]);
        }
        out.extend(b"PK\x05\x06");
        out.extend([0; 6]);
        out.extend(if zip64_end { [0xFF; 2] } else { (count as u16).to_le_bytes() });
        out.extend(if zip64_end { [0xFF; 4] } else { (size as u32).to_le_bytes() });
        out.extend(if zip64_end { [0xFF; 4] } else { (at as u32).to_le_bytes() });
        out.extend((comment.len() as u16).to_le_bytes());
        out.extend(comment);
        out
    }

    fn latin1(raw: &[u8]) -> String {
        raw.iter().map(|&b| b as char).collect()
    }

    fn open(b: &[u8]) -> Result<Archive<Cursor<&[u8]>>, Error> {
        Archive::open(Cursor::new(b), 1000, latin1)
    }

    fn unpack(b: &[u8]) -> Result<Vec<(String, Vec<u8>)>, Error> {
        let mut a = open(b)?;
        let names: Vec<String> = a.entries().iter().map(|e| e.name.clone()).collect();
        let mut one = |i| {
            let mut data = Vec::new();
            a.extract(i, |p| {
                data.extend_from_slice(p);
                Ok(())
            })?;
            Ok(data)
        };
        names.into_iter().enumerate().map(|(i, n)| Ok((n, one(i)?))).collect()
    }

    #[test]
    fn stored_and_deflated_with_and_without_zip64() {
        let long = vec![7u8; 200_000];
        // zlib.compressobj(9, DEFLATED, -15) of b"hello hello hello hello"
        let packed = vec![0xcb, 0x48, 0xcd, 0xc9, 0xc9, 0x57, 0xc8, 0x40, 0x27, 0x01];
        let text = b"hello hello hello hello";
        for (big, zip64_end) in [(false, false), (true, false), (false, true), (true, true)] {
            let deflated =
                Raw { method: 8, packed: packed.clone(), unpacked: 23, crc: crc32(text, 0), ..stored("d", b"") };
            let entries = [stored("a/b", &long), deflated, stored("empty", b""), stored("dir/", b"")];
            let entries = entries.map(|e| Raw { big, ..e });
            let got = unpack(&archive(&entries, zip64_end, b"a comment")).unwrap();
            let want = [("a/b", &long[..]), ("d", text), ("empty", b""), ("dir/", b"")];
            assert!(got.iter().map(|(n, d)| (n.as_str(), &d[..])).eq(want), "{big} {zip64_end}");
        }
    }

    #[test]
    fn every_cut_is_refused() {
        let good = archive(&[stored("romfs/a", b"0123456789"), stored("b", b"x")], true, b"");
        assert!(unpack(&good).is_ok());
        for n in 0..good.len() {
            assert!(unpack(&good[..n]).is_err(), "cut to {n}");
        }
    }

    #[test]
    fn what_the_directory_says_is_checked() {
        let good = stored("a", b"0123456789");
        let error = |e: Raw| unpack(&archive(&[e], false, b"")).unwrap_err();
        assert_eq!(error(Raw { crc: 1, ..good.clone() }), Error::Crc);
        assert_eq!(error(Raw { unpacked: 9, ..good.clone() }), Error::Corrupt);
        assert_eq!(error(Raw { flags: 1, ..good.clone() }), Error::Unsupported);
        assert_eq!(error(Raw { method: 9, ..good.clone() }), Error::Unsupported);
        let hello = [0xcb, 0x48, 0xcd, 0xc9, 0xc9, 0x57, 0xc8, 0x40, 0x27, 0x01];
        for unpacked in [0, 22, 24] {
            let e = Raw { method: 8, packed: hello.into(), unpacked, ..good.clone() };
            assert_eq!(error(e), Error::Corrupt, "{unpacked} bytes said");
        }
        let many = vec![good; 1001];
        assert_eq!(open(&archive(&many, false, b"")).err(), Some(Error::TooBig));
    }

    #[test]
    fn the_end_record_is_the_one_that_ends_the_file() {
        let mut b = archive(&[stored("a", b"1")], false, b"PK\x05\x06 and more than twenty-two bytes");
        assert_eq!(unpack(&b).unwrap().len(), 1);
        b.push(0);
        assert_eq!(unpack(&b), Err(Error::Corrupt));
    }

    #[test]
    fn links_and_names() {
        let entry = |e: Raw| open(&archive(&[e], false, b"")).unwrap().entries()[0].clone();
        let link = Raw { attributes: 0o120777 << 16, ..stored("a", b"") };
        assert!(entry(Raw { made_by: 3, ..link.clone() }).link && entry(Raw { made_by: 19, ..link.clone() }).link);
        assert!(!entry(link).link, "the attributes of a DOS packer say nothing about links");
        let named = |raw: &[u8]| entry(Raw { name: raw.into(), ..Raw::default() });
        assert_eq!(named(b"a\\b\\").name, "a/b/");
        assert!(named(b"a\\b\\").folder());
        assert_eq!(named("файл".as_bytes()).name, "файл");
        assert_eq!((named(b"\x8f\xe0").name.as_str(), named(b"\x8f\xe0").bad_name), ("\u{8f}\u{e0}", false));
        for raw in [&b"a\xC0\xAFb"[..], b"\xED\xA0\x80", b"\xF4\x90\x80\x80", b"\xF7\xBF\xBF\xBF"] {
            assert!(named(raw).bad_name, "{raw:?}");
        }
    }

    #[test]
    fn the_sink_can_stop() {
        let b = archive(&[stored("a", &[1; 200_000])], false, b"");
        let mut got = 0;
        let r = open(&b).unwrap().extract(0, |p| {
            got += p.len();
            if got > 100_000 { Err(Error::Cancelled) } else { Ok(()) }
        });
        assert_eq!((r, got), (Err(Error::Cancelled), 131072));
    }
}
