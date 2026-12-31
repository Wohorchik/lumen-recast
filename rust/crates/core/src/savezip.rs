//! ZIP archives of saves, whole in memory: the reader of the save importer and the writer of the export. No Zip64, no
//! passwords. Reading checks names, sizes and CRC-32 before a byte is handed out.

use std::borrow::Cow;

use crate::bytes::{u16_at, u32_at};
use crate::crc32::crc32;
use crate::inflate::{Codes, inflate};

pub const MAX_ARCHIVE: u64 = 1 << 30;
pub const MAX_ENTRIES: usize = 4096;
pub const MAX_UNPACKED: u64 = 256 << 20;

/// Why an archive is refused. The numbers go to the launcher, which has the player's words for each
/// (launcher-lumen/rust/bridge.cpp).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[repr(i32)]
pub enum Error {
    Open = 1,
    TooLarge = 2,
    NotZip = 3,
    Zip64 = 4,
    TooManyFiles = 5,
    BadDirectory = 6,
    BadEntry = 7,
    Link = 8,
    BadNames = 9,
    Password = 10,
    UnsafeName = 11,
    TwiceInArchive = 12,
    BadFileHeader = 13,
    BadData = 14,
    UnpacksTooLarge = 15,
    BadSize = 16,
    Damaged = 17,
    Method = 18,
    Checksum = 19,
    Write = 20,
    Exists = 21,
    TooManyToWrite = 22,
    ReadSource = 23,
    ArchiveTooLarge = 24,
    Finish = 25,
}

/// An error and what it is about: the entry's name for the errors that name one, "" for the others.
#[derive(Debug, PartialEq, Eq)]
pub struct Refusal(pub Error, pub String);

impl From<Error> for Refusal {
    fn from(e: Error) -> Self {
        Refusal(e, String::new())
    }
}

/// CON, NUL, COM1 and the other names Windows keeps for devices, with any extension.
pub fn device_name(part: &str) -> bool {
    let stem = part.split('.').next().unwrap_or("").trim_end_matches(' ').to_ascii_uppercase();
    match stem.as_bytes() {
        b"CON" | b"PRN" | b"AUX" | b"NUL" => true,
        [port @ .., n] => (port == b"COM" || port == b"LPT") && n.is_ascii_digit(),
        [] => false,
    }
}

/// "a/b/c" as the parts of a path below the destination; None when it could leave it or Windows would not keep it.
pub fn safe_parts(name: &str) -> Option<Vec<&str>> {
    if name.is_empty() || name.starts_with(['/', '\\']) {
        return None;
    }
    let parts: Vec<&str> = name.split(['/', '\\']).filter(|p| !p.is_empty()).collect();
    let bad = |p: &&str| {
        *p == "." || *p == ".." || p.contains([':', '\0']) || p.ends_with([' ', '.']) || p.len() > 200 || device_name(p)
    };
    (!parts.is_empty() && parts.len() <= 16 && !parts.iter().any(bad)).then_some(parts)
}

/// An entry's name; old tools write the local code page, and there the name is only a label.
fn text(raw: &[u8]) -> Cow<'_, str> {
    match std::str::from_utf8(raw) {
        Ok(s) => s.into(),
        Err(_) => raw.iter().map(|&b| b as char).collect::<String>().into(),
    }
}

pub enum Item<'a> {
    Folder(Vec<&'a str>),
    File { name: &'a str, parts: Vec<&'a str>, data: Vec<u8> },
}

/// Hands every entry of the archive `b` to `each`, in the directory's order, already unpacked and checked. The archive
/// is refused at the first entry that is wrong; what came before it has been handed out.
/// `fold` maps a path to what the file system compares, so that two entries cannot name one file.
pub fn read<K: Eq + std::hash::Hash>(
    b: &[u8],
    fold: impl Fn(&str) -> K,
    mut each: impl FnMut(Item) -> Result<(), Refusal>,
) -> Result<(), Refusal> {
    if b.len() as u64 > MAX_ARCHIVE {
        return Err(Error::TooLarge.into());
    }
    let last = b.len().checked_sub(22).ok_or(Error::NotZip)?;
    let first = last.saturating_sub(65535);
    let end = (first..=last).rev().find(|&i| u32_at(b, i) == Some(0x0605_4b50)).ok_or(Error::NotZip)?;
    let field = |at: usize| u16_at(b, end + at).ok_or(Error::NotZip);
    let count = field(10)? as usize;
    let (size, start) =
        (u32_at(b, end + 12).ok_or(Error::NotZip)? as usize, u32_at(b, end + 16).ok_or(Error::NotZip)? as usize);
    if count == 0xffff || start == 0xffff_ffff {
        return Err(Error::Zip64.into());
    }
    if count > MAX_ENTRIES {
        return Err(Error::TooManyFiles.into());
    }
    if start + size > b.len() {
        return Err(Error::BadDirectory.into());
    }
    let mut seen = std::collections::HashSet::new();
    let mut total = 0u64;
    let mut at = start;
    for _ in 0..count {
        let h: &[u8; 46] = b.get(at..).and_then(|h| h.first_chunk()).ok_or(Error::BadEntry)?;
        let u16_of = |i: usize| u16::from_le_bytes([h[i], h[i + 1]]);
        let u32_of = |i: usize| u32::from_le_bytes([h[i], h[i + 1], h[i + 2], h[i + 3]]);
        if u32_of(0) != 0x0201_4b50 {
            return Err(Error::BadEntry.into());
        }
        if h[5] == 3 && u32_of(38) >> 16 & 0xF000 == 0xA000 {
            return Err(Error::Link.into());
        }
        let name_len = u16_of(28) as usize;
        let next = at + 46 + name_len + u16_of(30) as usize + u16_of(32) as usize;
        if next > b.len() {
            return Err(Error::BadNames.into());
        }
        let name = text(&b[at + 46..][..name_len]);
        at = next;
        if u16_of(8) & 1 != 0 {
            return Err(Error::Password.into());
        }
        let about = |e| Refusal(e, name.to_string());
        let folder = name.ends_with(['/', '\\']);
        let Some(parts) = safe_parts(&name) else {
            if name.is_empty() || folder {
                continue;
            }
            return Err(about(Error::UnsafeName));
        };
        if folder {
            each(Item::Folder(parts))?;
            continue;
        }
        if !seen.insert(fold(&parts.join("/"))) {
            return Err(about(Error::TwiceInArchive));
        }
        let (packed, unpacked) = (u32_of(20), u32_of(24));
        if packed == 0xffff_ffff || unpacked == 0xffff_ffff {
            return Err(Error::Zip64.into());
        }
        let local = u32_of(42) as usize;
        if u32_at(b, local) != Some(0x0403_4b50) || local + 30 > b.len() {
            return Err(Error::BadFileHeader.into());
        }
        let lens = u16_at(b, local + 26).zip(u16_at(b, local + 28)).ok_or(Error::BadFileHeader)?;
        let from = local + 30 + lens.0 as usize + lens.1 as usize;
        let packed = b.get(from..from + packed as usize).ok_or(Error::BadData)?;
        total += unpacked as u64;
        if total > MAX_UNPACKED {
            return Err(Error::UnpacksTooLarge.into());
        }
        let data = match u16_of(10) {
            0 if packed.len() == unpacked as usize => packed.to_vec(),
            0 => return Err(Error::BadSize.into()),
            8 => {
                let mut data = Vec::new();
                let sink = |p: &[u8]| data.try_reserve(p.len()).map(|()| data.extend_from_slice(p));
                match inflate(packed, unpacked as u64, Codes::Complete, sink) {
                    Ok(n) if n == unpacked as u64 => data,
                    _ => return Err(about(Error::Damaged)),
                }
            }
            _ => return Err(about(Error::Method)),
        };
        if crc32(&data, 0) != u32_of(16) {
            return Err(about(Error::Checksum));
        }
        each(Item::File { name: &name, parts, data })?;
    }
    Ok(())
}

/// Writes stored entries with UTF-8 names. `time` and `date` are the DOS ones every entry gets.
pub struct Writer {
    out: Vec<u8>,
    directory: Vec<u8>,
    count: u16,
    time: u16,
    date: u16,
}

impl Writer {
    pub fn new(time: u16, date: u16) -> Self {
        Writer { out: Vec::new(), directory: Vec::new(), count: 0, time, date }
    }

    pub fn add(&mut self, name: &str, data: &[u8]) -> Result<(), Error> {
        if self.count as usize == MAX_ENTRIES {
            return Err(Error::TooManyToWrite);
        }
        if data.len() >= 0xffff_ffff || self.out.len() >= 0xf000_0000 || self.out.len() + data.len() > 0xffff_0000 {
            return Err(Error::ArchiveTooLarge);
        }
        let name_len = u16::try_from(name.len()).map_err(|_| Error::ArchiveTooLarge)?;
        self.out.try_reserve(data.len() + 30 + name.len()).map_err(|_| Error::ArchiveTooLarge)?;
        let offset = self.out.len() as u32;
        // version needed, flags (UTF-8 names), method, time, date, crc, sizes, name length, extra length
        let mut common = Vec::with_capacity(26);
        [20, 0x0800, 0, self.time, self.date].iter().for_each(|v: &u16| common.extend(v.to_le_bytes()));
        [crc32(data, 0), data.len() as u32, data.len() as u32].iter().for_each(|v| common.extend(v.to_le_bytes()));
        [name_len, 0].iter().for_each(|v| common.extend(v.to_le_bytes()));
        self.out.extend(0x0403_4b50u32.to_le_bytes());
        self.out.extend_from_slice(&common);
        self.out.extend_from_slice(name.as_bytes());
        self.out.extend_from_slice(data);
        let d = &mut self.directory;
        d.extend(0x0201_4b50u32.to_le_bytes());
        d.extend(20u16.to_le_bytes()); // made by
        d.extend_from_slice(&common);
        d.extend([0; 6]); // comment length, disk, internal attributes
        d.extend(0u32.to_le_bytes()); // external attributes
        d.extend(offset.to_le_bytes());
        d.extend_from_slice(name.as_bytes());
        self.count += 1;
        Ok(())
    }

    pub fn finish(mut self) -> Vec<u8> {
        let (start, size) = (self.out.len() as u32, self.directory.len() as u32);
        self.out.append(&mut self.directory);
        self.out.extend(0x0605_4b50u32.to_le_bytes());
        self.out.extend([0; 4]); // disks
        [self.count, self.count].iter().for_each(|v| self.out.extend(v.to_le_bytes()));
        [size, start].iter().for_each(|v| self.out.extend(v.to_le_bytes()));
        self.out.extend([0; 2]); // comment length
        self.out
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn archive(files: &[(&str, &[u8])]) -> Vec<u8> {
        let mut w = Writer::new(0, 0x21);
        files.iter().for_each(|(n, d)| w.add(n, d).unwrap());
        w.finish()
    }

    fn unpack(b: &[u8]) -> Result<Vec<(String, Vec<u8>)>, Refusal> {
        let mut out = Vec::new();
        read(b, str::to_lowercase, |item| {
            if let Item::File { parts, data, .. } = item {
                out.push((parts.join("/"), data));
            }
            Ok(())
        })
        .map(|()| out)
    }

    #[test]
    fn what_is_written_reads_back() {
        let files = [("save/main", &b"data"[..]), ("имя.txt", b""), ("a/b/c", &[7; 70000])];
        let back = unpack(&archive(&files)).unwrap();
        assert_eq!(back.len(), 3);
        assert!(files.iter().zip(&back).all(|(f, b)| f.0 == b.0 && f.1 == b.1));
    }

    #[test]
    fn names_that_are_refused() {
        let long = "x".repeat(201);
        let deep = vec!["d"; 17].join("/");
        let bad = ["../a", "a/../b", "/abs", "\\abs", "c:/x", "a/con", "NUL.txt", "com1", "lpt9.x", "a ", "a.", "./a"];
        for name in bad.into_iter().chain([long.as_str(), deep.as_str(), "aux .txt", "a:b", "..\\a"]) {
            assert_eq!(unpack(&archive(&[(name, b"x")])), Err(Refusal(Error::UnsafeName, name.into())), "{name}");
        }
        for name in ["com10", "console", "a//b", "lpt", "a/b.c/d"] {
            assert!(unpack(&archive(&[(name, b"x")])).is_ok(), "{name}");
        }
    }

    #[test]
    fn one_file_twice_is_refused() {
        let r = unpack(&archive(&[("Main", b"1"), ("main", b"2")]));
        assert_eq!(r, Err(Refusal(Error::TwiceInArchive, "main".into())));
    }

    #[test]
    fn damage_is_found() {
        let good = archive(&[("main", b"0123456789")]);
        for n in 0..good.len() {
            assert!(unpack(&good[..n]).is_err(), "cut to {n}");
        }
        let mut bad = good.clone();
        bad[30 + 4 + 3] ^= 1;
        assert_eq!(unpack(&bad), Err(Refusal(Error::Checksum, "main".into())));
    }
}
