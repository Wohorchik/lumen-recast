//! The resource size table (runtime/restbl.h). Layout of a decompressed RESTBL, little-endian:
//!
//! ```text
//! "RESTBL", u32 version (1), u32 name length (160), u32 hashed count, u32 named count
//! hashed entries {u32 crc32 of the key, u32 size}, sorted by the hash
//! named entries {char key[name length], u32 size}: the keys whose hash collides with another key's
//! ```
//!
//! A key is a RomFS path without .zs or .mc, as bytes: nothing says it is UTF-8. The estimates come from the 1.4.3
//! table against its own files: most types need the decompressed size plus at most 8 KiB (headers, alignment); a few
//! need a multiple of it (bfres 1.5, bkres 2.05, bgyml 3.85, asb 1.4, bstar 1.2, bphsc 1.1). A type the table does not
//! list takes 1.5 times its size plus 8 KiB.

use std::ffi::CStr;

use crate::bytes::{u16_at, u32_at};

const HEADER: usize = 22;

#[derive(Clone, Copy)]
struct Hashed {
    hash: u32,
    size: u32,
}

pub struct Restbl {
    version: u32,
    name_len: usize,
    hashed: Vec<Hashed>,
    named: Vec<u8>, // named entries as in the file: key (name_len bytes, NUL padded) then u32 size
}

const CRC: [u32; 256] = {
    let mut table = [0u32; 256];
    let mut i = 0;
    while i < 256 {
        let mut c = i as u32;
        let mut k = 0;
        while k < 8 {
            c = if c & 1 != 0 { c >> 1 ^ 0xEDB8_8320 } else { c >> 1 };
            k += 1;
        }
        table[i] = c;
        i += 1;
    }
    table
};

fn crc32(s: &[u8]) -> u32 {
    !s.iter().fold(!0, |c, &b| c >> 8 ^ CRC[usize::from(c as u8 ^ b)])
}

/// The bytes before the first NUL, or all of them.
fn until_nul(s: &[u8]) -> &[u8] {
    s.split(|&b| b == 0).next().unwrap_or(s)
}

fn zeroed(n: usize) -> Option<Vec<u8>> {
    let mut v = Vec::new();
    v.try_reserve_exact(n).ok()?;
    v.resize(n, 0);
    Some(v)
}

impl Restbl {
    /// The table of a decompressed RESTBL; None when it is not one.
    pub fn parse(data: &[u8]) -> Option<Self> {
        if !data.starts_with(b"RESTBL") {
            return None;
        }
        let version = u32_at(data, 6)?;
        let (name_len, nh, nn) = (u32_at(data, 10)? as u64, u32_at(data, 14)? as u64, u32_at(data, 18)? as u64);
        if name_len == 0 || name_len > 4096 || nh * 8 + nn * (name_len + 4) != (data.len() - HEADER) as u64 {
            return None;
        }
        let (hashed_part, named_part) = data[HEADER..].split_at(nh as usize * 8);
        let mut hashed = Vec::new();
        hashed.try_reserve_exact(nh as usize).ok()?;
        hashed.extend(hashed_part.as_chunks::<8>().0.iter().map(|e| Hashed {
            hash: u32::from_le_bytes([e[0], e[1], e[2], e[3]]),
            size: u32::from_le_bytes([e[4], e[5], e[6], e[7]]),
        }));
        let mut named = Vec::new();
        named.try_reserve_exact(named_part.len()).ok()?;
        named.extend_from_slice(named_part);
        Some(Restbl { version, name_len: name_len as usize, hashed, named })
    }

    fn stride(&self) -> usize {
        self.name_len + 4
    }

    /// The named entry of key: the position of its size.
    fn named_of(&self, key: &[u8]) -> Option<usize> {
        if key.len() >= self.name_len {
            return None;
        }
        let i = self.named.chunks_exact(self.stride()).position(|e| e.starts_with(key) && e[key.len()] == 0)?;
        Some(i * self.stride() + self.name_len)
    }

    fn named_size(&self, at: usize) -> u32 {
        u32_at(&self.named, at).unwrap_or(0)
    }

    /// The position of hash in the hashed entries, or where it would go. Spelled out, as a table that is not sorted
    /// must be probed as the C code probes it.
    fn hashed_at(&self, hash: u32) -> usize {
        let (mut lo, mut hi) = (0, self.hashed.len());
        while lo < hi {
            let m = lo + (hi - lo) / 2;
            if self.hashed[m].hash < hash {
                lo = m + 1;
            } else {
                hi = m;
            }
        }
        lo
    }

    fn hashed_size(&self, hash: u32) -> Option<u32> {
        self.hashed.get(self.hashed_at(hash)).filter(|e| e.hash == hash).map(|e| e.size)
    }

    pub fn get(&self, key: &[u8]) -> Option<u32> {
        match self.named_of(key) {
            Some(at) => Some(self.named_size(at)),
            None => self.hashed_size(crc32(key)),
        }
    }

    fn raise_named(&mut self, at: usize, size: u32) -> bool {
        let raised = self.named_size(at) < size;
        if raised {
            self.named[at..at + 4].copy_from_slice(&size.to_le_bytes());
        }
        raised
    }

    /// The hashed entry of hash raised to size (added when missing); true when the table changed.
    fn raise_hash(&mut self, hash: u32, size: u32) -> bool {
        let i = self.hashed_at(hash);
        if let Some(e) = self.hashed.get_mut(i).filter(|e| e.hash == hash) {
            let raised = e.size < size;
            e.size = e.size.max(size);
            return raised;
        }
        if self.hashed.try_reserve(1).is_err() {
            return false;
        }
        self.hashed.insert(i, Hashed { hash, size });
        true
    }

    /// The entry of key raised to size (added when missing); true when the table changed.
    pub fn raise(&mut self, key: &[u8], size: u32) -> bool {
        match self.named_of(key) {
            Some(at) => self.raise_named(at, size),
            None => self.raise_hash(crc32(key), size),
        }
    }

    /// Every entry of shipped larger than base's (or missing from base) raised in self; the number of entries raised.
    pub fn merge(&mut self, base: &Restbl, shipped: &Restbl) -> usize {
        let mut raised = 0;
        for s in &shipped.hashed {
            if base.hashed_size(s.hash).is_none_or(|have| have < s.size) {
                raised += usize::from(self.raise_hash(s.hash, s.size));
            }
        }
        if shipped.name_len != self.name_len {
            return raised;
        }
        for e in shipped.named.chunks_exact(shipped.stride()) {
            let (name, size) = e.split_at(shipped.name_len);
            let (key, size) = (until_nul(name), u32_at(size, 0).unwrap_or(0));
            if base.get(key).is_some_and(|have| have >= size) {
                continue;
            }
            if let Some(at) = self.named_of(key) {
                raised += usize::from(self.raise_named(at, size));
                continue;
            }
            if self.named.try_reserve(e.len()).is_err() {
                return raised;
            }
            self.named.extend_from_slice(e);
            raised += 1;
        }
        raised
    }

    /// Each entry of from whose key one of keys names, raised in self; the number raised.
    pub fn take<'a>(&mut self, from: &Restbl, keys: impl IntoIterator<Item = &'a [u8]>) -> usize {
        keys.into_iter().filter(|key| from.get(key).is_some_and(|size| self.raise(key, size))).count()
    }

    /// The table as a decompressed RESTBL; None when out of memory.
    pub fn to_bytes(&self) -> Option<Vec<u8>> {
        let mut out = zeroed(HEADER + self.hashed.len() * 8 + self.named.len())?;
        let counts = [self.version, self.name_len as u32, self.hashed.len() as u32, self.named_count() as u32];
        let (head, rest) = out.split_at_mut(HEADER);
        head[..6].copy_from_slice(b"RESTBL");
        for (o, v) in head[6..].as_chunks_mut::<4>().0.iter_mut().zip(counts) {
            *o = v.to_le_bytes();
        }
        let (hashed, named) = rest.split_at_mut(self.hashed.len() * 8);
        for (o, e) in hashed.as_chunks_mut::<8>().0.iter_mut().zip(&self.hashed) {
            *o = (u64::from(e.size) << 32 | u64::from(e.hash)).to_le_bytes();
        }
        named.copy_from_slice(&self.named);
        Some(out)
    }

    fn named_count(&self) -> usize {
        self.named.len() / self.stride()
    }

    /// The entries of a mod's pack raised in self against the game's table `base` and the game's copy of the pack
    /// `orig` (None for a pack the game lacks): a member that grew by `grow`, a member the game's copy lacks by
    /// `estimate`, the others left as they are. note(key, entry before, entry after) for each raised entry. The number
    /// raised; None when either pack is not a SARC archive.
    pub fn pack_raise(
        &mut self,
        base: &Restbl,
        shipped: &[u8],
        orig: Option<&[u8]>,
        mut note: impl FnMut(&[u8], u32, u32),
    ) -> Option<usize> {
        let members = members_of(shipped)?;
        let mut game = orig.map_or(Some(Vec::new()), members_of)?;
        // By size too: of a name the archive holds twice the smaller copy counts, so that an entry is never too small.
        game.sort_unstable();
        let mut raised = 0;
        for &(name, size) in &members {
            let name = name.to_bytes();
            let key = key_of(name);
            let key = &key[..key.len().min(MEMBER_KEY_MAX)];
            let mc = name.ends_with(b".mc");
            let was = game.get(game.partition_point(|g| g.0.to_bytes() < name)).filter(|g| g.0.to_bytes() == name);
            let want = match was {
                Some(&(_, was)) => match base.get(key) {
                    Some(entry) => grow(key, entry, was, size, mc),
                    None => continue, // the game sizes it without the table (streamed)
                },
                // new to this pack: no copy of the game's to grow from
                None => estimate_wide(key, u128::from(size) * if mc { 8 } else { 1 }),
            };
            let before = self.get(key).unwrap_or(0);
            if want != 0 && self.raise(key, want) {
                raised += 1;
                note(key, before, want);
            }
        }
        Some(raised)
    }
}

/// The table's key of a RomFS path: the path without a trailing .zs or .mc.
pub fn key_of(path: &[u8]) -> &[u8] {
    path.strip_suffix(b".zs").or_else(|| path.strip_suffix(b".mc")).unwrap_or(path)
}

// ---- estimates

/// The factor a type's entry needs over its decompressed size (1000 = 1.0); 0 for a type the table never lists.
fn type_factor(key: &[u8]) -> u32 {
    let leaf = key.rsplit(|&b| b == b'/').next().unwrap_or(key);
    let Some(dot) = leaf.iter().rposition(|&b| b == b'.') else { return 1500 };
    match &leaf[dot + 1..] {
        b"bfres" => 1500,
        b"bkres" => 2050,
        b"bgyml" => 3850,
        b"asb" => 1400,
        b"bstar" => 1200,
        b"bphsc" => 1100,
        b"byml" | b"txtg" | b"pack" | b"bntx" | b"bphsh" | b"vsts" | b"ainb" | b"bphnm" | b"bars" | b"chunk"
        | b"bfevfl" | b"quad" | b"baev" | b"bcul" | b"crbin" | b"wbr" | b"bhtmp" | b"dpi" | b"cai" | b"png"
        | b"cutinfo" | b"blwp" | b"sarc" | b"tscb" | b"bfsha" | b"jpg" | b"beco" | b"bfarc" | b"blarc" | b"belnk"
        | b"genvb" | b"bnsh" | b"bslnk" | b"baatarc" | b"bagst" => 1000,
        b"bwav" | b"webm" => 0,
        _ => 1500,
    }
}

// The sizes are 64-bit numbers a mod's file claims (a zstd frame's content size), so the products are taken in 128
// bits: a claim of 2^60 bytes gets the largest entry, where 64 bits would wrap to a small one.
fn entry_of(v: u128) -> u32 {
    v.min(0xFFFF_FFF0) as u32
}

fn estimate_wide(key: &[u8], size: u128) -> u32 {
    match type_factor(key) {
        0 => 0,
        f => entry_of(((size * u128::from(f)).div_ceil(1000) + 8192).next_multiple_of(4096)),
    }
}

/// The entry a file of the key's type and decompressed size needs when the game has none for it; 0 for a type the table
/// never lists (streamed sound and video).
pub fn estimate(key: &[u8], size: u64) -> u32 {
    estimate_wide(key, size.into())
}

/// The entry of a file the game lists with `entry` for its own copy of old bytes, now new bytes: raised by the growth
/// times the type's factor, never lowered. scaled: the sizes are compressed ones (a mesh codec .mc file), whose entry
/// grows in proportion.
pub fn grow(key: &[u8], entry: u32, old: u64, new: u64, scaled: bool) -> u32 {
    if new <= old {
        return entry;
    }
    if scaled {
        return match old {
            0 => estimate_wide(key, u128::from(new) * 8),
            _ => entry_of((u128::from(entry) * u128::from(new)).div_ceil(old.into())),
        };
    }
    match type_factor(key) {
        0 => entry,
        f => {
            let growth = (u128::from(new - old) * u128::from(f)).div_ceil(1000);
            entry_of((u128::from(entry) + growth).next_multiple_of(32))
        }
    }
}

// ---- packs
// SARC: "SARC", u16 header size, u16 byte order mark 0xfeff, u32 archive size, u32 data offset, u16 version, u16 pad;
// SFAT: "SFAT", u16 header size, u16 node count, u32 hash key, then per node {u32 name hash, u32 attributes (bit 24: it
// has a name, bits 0-23: the name's offset in SFNT / 4), u32 data start, u32 data end} with the data offsets relative
// to the archive's data offset; SFNT: "SFNT", u16 header size, u16 pad, then the NUL-terminated names.

const MEMBER_KEY_MAX: usize = 1023; // a longer member name is cut, as it always was

/// The members of the SARC archive p: each(name, data) for every named member, in the archive's order. None when p is
/// not a SARC archive or a member lies outside it (the members before that one have been visited).
pub fn sarc_each<'a>(p: &'a [u8], mut each: impl FnMut(&'a CStr, &'a [u8])) -> Option<()> {
    let tag = |at: usize, t: &[u8; 4]| p.get(at..)?.starts_with(t).then_some(());
    let half = |at| u16_at(p, at).map(usize::from);
    tag(0, b"SARC")?;
    let members = p.get(u32_at(p, 12)? as usize..)?;
    let head = half(4)?;
    if p.len() < 0x14 || half(6)? != 0xfeff {
        return None;
    }
    tag(head, b"SFAT")?;
    p.get(head..head + 12)?;
    let nodes = head + half(head + 4)?;
    let sfnt = nodes + half(head + 6)? * 16;
    tag(sfnt, b"SFNT")?;
    p.get(sfnt..sfnt + 8)?;
    let names = sfnt + Some(half(sfnt + 4)?).filter(|&n| n >= 8)?;
    for e in p[nodes..sfnt].as_chunks::<16>().0 {
        let [_, attr, lo, hi] = [0, 4, 8, 12].map(|i| u32::from_le_bytes([e[i], e[i + 1], e[i + 2], e[i + 3]]));
        if attr >> 24 == 0 {
            continue; // without a name: nothing the game looks up by path
        }
        let name = CStr::from_bytes_until_nul(p.get(names + (attr & 0xff_ffff) as usize * 4..)?).ok()?;
        each(name, members.get(lo as usize..hi as usize)?);
    }
    Some(())
}

/// The decompressed size a zstd frame records (Frame_Content_Size), or 4 times its length when it records none, as
/// romfs.c content_size takes a loose file's.
fn frame_content_size(p: &[u8]) -> u64 {
    let n = p.len() as u64;
    if p.len() < 6 || u32_at(p, 0) != Some(0xFD2F_B528) {
        return n;
    }
    let single = p[4] >> 5 & 1;
    let len = match p[4] >> 6 {
        0 => usize::from(single),
        fcs => 1 << fcs,
    };
    let at = 5 + usize::from(1 - single) + [0, 1, 2, 4][usize::from(p[4] & 3)];
    let Some(field) = p.get(at..at + len).filter(|f| !f.is_empty()) else { return n * 4 };
    let v = field.iter().rev().fold(0, |v, &b| v << 8 | u64::from(b));
    if len == 2 { v + 256 } else { v }
}

/// The named members of an archive, each with its size as the game unpacks it: a .zs member's content size, else its
/// bytes (a .mc member's compressed ones). None when out of memory too.
fn members_of(p: &[u8]) -> Option<Vec<(&CStr, u64)>> {
    let mut v = Vec::new();
    let mut full = false;
    sarc_each(p, |name, data| {
        if v.try_reserve(1).is_err() {
            full = true;
            return;
        }
        let zs = name.to_bytes().ends_with(b".zs");
        v.push((name, if zs { frame_content_size(data) } else { data.len() as u64 }));
    })?;
    (!full).then_some(v)
}

#[cfg(test)]
mod tests {
    use super::*;

    /// A member of a test archive: its name, its bytes, and whether the node says that it has a name.
    type Member = (&'static str, Vec<u8>, bool);

    fn plain(name: &'static str, size: usize) -> Member {
        (name, vec![0x5A; size], true)
    }

    /// A zstd frame header that records `content` bytes: in a 4-byte field after a window descriptor, or in a
    /// single-segment frame's 2-byte field, which holds content - 256.
    fn framed(name: &'static str, content: u32, field: usize) -> Member {
        let mut d = vec![0x5A; 64];
        d[..4].copy_from_slice(&0xFD2F_B528u32.to_le_bytes());
        if field == 4 {
            d[4] = 0x80;
            d[6..10].copy_from_slice(&content.to_le_bytes());
        } else {
            d[4] = 0x60;
            d[5..7].copy_from_slice(&(content as u16 - 256).to_le_bytes());
        }
        (name, d, true)
    }

    fn sarc(members: &[Member]) -> Vec<u8> {
        let (mut nodes, mut names, mut data) = (Vec::new(), Vec::new(), Vec::new());
        for (name, bytes, named) in members {
            let attr = if *named { 0x0100_0000 | (names.len() / 4) as u32 } else { 0 };
            for v in [0, attr, data.len() as u32, (data.len() + bytes.len()) as u32] {
                nodes.extend_from_slice(&v.to_le_bytes());
            }
            names.extend_from_slice(name.as_bytes());
            names.resize((names.len() + 4) & !3, 0);
            data.extend_from_slice(bytes);
            data.resize(data.len().next_multiple_of(8), 0);
        }
        let start = 0x14 + 12 + nodes.len() + 8 + names.len();
        let mut p = b"SARC\x14\0\xff\xfe".to_vec();
        p.extend_from_slice(&((start + data.len()) as u32).to_le_bytes());
        p.extend_from_slice(&(start as u32).to_le_bytes());
        p.extend_from_slice(&[0; 4]);
        p.extend_from_slice(b"SFAT\x0c\0");
        p.extend_from_slice(&(members.len() as u16).to_le_bytes());
        p.extend_from_slice(&0x65u32.to_le_bytes());
        p.extend_from_slice(&nodes);
        p.extend_from_slice(b"SFNT\x08\0\0\0");
        p.extend_from_slice(&names);
        p.extend_from_slice(&data);
        p
    }

    fn file(name_len: u32, hashed: &[(u32, u32)], named: &[(&[u8], u32)]) -> Vec<u8> {
        let mut p = b"RESTBL".to_vec();
        for v in [1, name_len, hashed.len() as u32, named.len() as u32] {
            p.extend_from_slice(&v.to_le_bytes());
        }
        for (hash, size) in hashed {
            p.extend_from_slice(&hash.to_le_bytes());
            p.extend_from_slice(&size.to_le_bytes());
        }
        for (key, size) in named {
            let end = p.len() + name_len as usize;
            p.extend_from_slice(key);
            p.resize(end, 0);
            p.extend_from_slice(&size.to_le_bytes());
        }
        p
    }

    const KEYS: [&str; 7] = [
        "AI/Grow.root.ainb",
        "AI/Same.root.ainb",
        "AI/Shrink.root.ainb",
        "Component/Shared.bgyml",
        "Model/Mesh.bfres",
        "AI/Zs.ainb",
        "AI/Zs2.ainb",
    ];
    const SIZES: [u32; 7] = [13512, 5000, 6000, 9000, 30000, 4400, 3500];

    /// An empty table with the entries KEYS[i] = sizes[i].
    fn table(sizes: [u32; 7]) -> Restbl {
        let mut t = Restbl::parse(&file(160, &[], &[])).unwrap();
        for (key, size) in KEYS.iter().zip(sizes) {
            assert!(t.raise(key.as_bytes(), size));
        }
        t
    }

    fn get(t: &Restbl, key: &str) -> u32 {
        t.get(key.as_bytes()).unwrap_or(0)
    }

    /// The game's copy: an .ainb member a mod grows (by 288 bytes, past its entry's slack), one it keeps, one it
    /// shrinks, one the table does not size, a mesh codec member and two compressed ones.
    fn game_pack() -> Vec<u8> {
        sarc(&[
            plain("AI/Grow.root.ainb", 13088),
            plain("AI/Same.root.ainb", 4600),
            plain("AI/Shrink.root.ainb", 5600),
            plain("AI/NotSized.ainb", 100),
            plain("Model/Mesh.bfres.mc", 1000),
            framed("AI/Zs.ainb.zs", 4000, 4),
            framed("AI/Zs2.ainb.zs", 3900, 2),
        ])
    }

    /// The mod's copy: those, plus members new to the pack (one without a name, one the game sizes elsewhere, a
    /// streamed one).
    fn mod_pack() -> Vec<u8> {
        let mut unnamed = plain("Component/New/X.bgyml", 1000);
        unnamed.2 = false;
        sarc(&[
            plain("AI/Grow.root.ainb", 13376),
            plain("AI/Same.root.ainb", 4600),
            plain("AI/Shrink.root.ainb", 5000),
            plain("AI/NotSized.ainb", 300),
            unnamed,
            plain("Component/Shared.bgyml", 2000),
            plain("Sound/Stream.bwav", 500),
            plain("Model/Mesh.bfres.mc", 1500),
            framed("AI/Zs.ainb.zs", 4500, 4),
            framed("AI/Zs2.ainb.zs", 4200, 2),
        ])
    }

    #[test]
    fn sarc_members() {
        let p = mod_pack();
        let mut names = Vec::new();
        sarc_each(&p, |name, data| names.push((name.to_str().unwrap(), data.len()))).unwrap();
        assert_eq!(names.len(), 9, "every named one");
        assert_eq!((names[0], names[4]), (("AI/Grow.root.ainb", 13376), ("Component/Shared.bgyml", 2000)));
        for cut in [0, 4, 0x13, 0x20, 0x40, p.len() - 300] {
            assert!(sarc_each(&p[..cut], |_, _| ()).is_none(), "cut to {cut}");
        }
    }

    // The cases of tests/probes/restbl_probe.c.
    #[test]
    fn pack_members_that_grew() {
        let (game, shipped) = (game_pack(), mod_pack());
        let (base, mut t) = (table(SIZES), table(SIZES));
        let mut notes = Vec::new();
        let r = t.pack_raise(&base, &shipped, Some(&game), |key, was, now| notes.push((key.to_vec(), was, now)));
        assert_eq!((r, notes.len()), (Some(5), 5));
        assert_eq!(notes[0], (b"AI/Grow.root.ainb".to_vec(), 13512, 13824));
        assert_eq!(get(&t, "AI/Grow.root.ainb"), 13824, "its entry plus the growth, 32-byte steps");
        assert_eq!((get(&t, "AI/Same.root.ainb"), get(&t, "AI/Shrink.root.ainb")), (5000, 6000), "entries kept");
        assert_eq!(get(&t, "AI/NotSized.ainb"), 0, "a member the game sizes without the table gets no entry");
        assert_eq!(get(&t, "Component/New/X.bgyml"), 0, "a member without a name is not looked up");
        assert_eq!(get(&t, "Component/Shared.bgyml"), 16384, "new to the pack: the estimate of its type");
        assert_eq!(get(&t, "Sound/Stream.bwav"), 0, "streamed: no entry");
        assert_eq!(get(&t, "Model/Mesh.bfres"), 45000, "a mesh codec member grows in proportion");
        assert_eq!((get(&t, "AI/Zs.ainb"), get(&t, "AI/Zs2.ainb")), (4928, 3808), "the size the frame records");
        assert_eq!(t.pack_raise(&base, &shipped, Some(&game), |_, _, _| panic!("noted")), Some(0), "a second pass");

        let mut raised = SIZES;
        raised[0] = 20000;
        let mut t = table(raised);
        assert_eq!(t.pack_raise(&base, &shipped, Some(&game), |_, _, _| ()), Some(4));
        assert_eq!(get(&t, "AI/Grow.root.ainb"), 20000, "an entry a mod's own table raised further stays");
    }

    #[test]
    fn pack_the_game_lacks() {
        let (base, mut t) = (table(SIZES), table(SIZES));
        assert_eq!(t.pack_raise(&base, &mod_pack(), None, |_, _, _| ()), Some(7));
        assert_eq!((get(&t, "AI/Grow.root.ainb"), get(&t, "AI/NotSized.ainb")), (24576, 12288));
        assert_eq!((get(&t, "AI/Zs2.ainb"), get(&t, "Model/Mesh.bfres")), (16384, 30000));
    }

    #[test]
    fn packs_that_are_none() {
        let (base, mut t, p) = (table(SIZES), table(SIZES), mod_pack());
        assert_eq!(t.pack_raise(&base, b"SARC", None, |_, _, _| ()), None);
        assert_eq!(t.pack_raise(&base, &p, Some(&p[..0x20]), |_, _, _| ()), None);
    }

    /// Where the C code's 64-bit products wrapped, or qsort's order of equal names decided.
    #[test]
    fn sizes_and_names_the_c_code_left_open() {
        for size in [u64::MAX, u64::MAX / 3850 + 1, 1 << 60] {
            assert_eq!(estimate(b"a.bgyml", size), 0xFFFF_FFF0);
            assert_eq!(grow(b"a.bgyml", 5000, 1, size, false), 0xFFFF_FFF0);
            assert_eq!(grow(b"a.bfres", 5000, 0, size, true), 0xFFFF_FFF0);
        }
        assert_eq!(grow(b"a.bfres", u32::MAX, u64::MAX - 1, u64::MAX, true), 0xFFFF_FFF0);
        assert_eq!(grow(b"a.bfres", 5000, u64::MAX - 1, u64::MAX, true), 5001);
        let game = sarc(&[plain("AI/Grow.root.ainb", 13376), plain("AI/Grow.root.ainb", 13088)]);
        let (base, mut t) = (table(SIZES), table(SIZES));
        t.pack_raise(&base, &sarc(&[plain("AI/Grow.root.ainb", 13376)]), Some(&game), |_, _, _| ()).unwrap();
        assert_eq!(get(&t, "AI/Grow.root.ainb"), 13824, "grown from the smaller copy");
    }

    #[test]
    fn keys() {
        assert_eq!(key_of(b"Pack/A.pack.zs"), b"Pack/A.pack");
        assert_eq!(key_of(b"Model/M.bfres.mc"), b"Model/M.bfres");
        assert_eq!(key_of(b"a.mc.zs"), b"a.mc", "one of them only");
        assert_eq!((key_of(b".zs"), key_of(b"zs"), key_of(b"")), (&b""[..], &b"zs"[..], &b""[..]));
        assert_eq!(crc32(b"123456789"), 0xCBF4_3926);
    }

    #[test]
    fn estimates_by_type() {
        assert_eq!(estimate(b"a/b.byml", 0), 8192);
        assert_eq!(estimate(b"a/b.byml", 4096), 12288);
        assert_eq!(estimate(b"a/b.byml", 4097), 16384);
        assert_eq!(estimate(b"a/b.bgyml", 100_000), 393_216);
        assert_eq!(estimate(b"a/b.nothing", 100_000), estimate(b"a.b/none", 100_000), "not in the table, no type");
        assert_eq!(estimate(b"a/b.bwav", 100_000), 0);
        assert_eq!(estimate(b"a/b.byml", 1 << 40), 0xFFFF_FFF0);
        assert_eq!(grow(b"a.byml", 1000, 50, 50, false), 1000);
        assert_eq!(grow(b"a.byml", 1000, 50, 51, false), 1024);
        assert_eq!(grow(b"a.webm", 1000, 50, 5000, false), 1000);
        assert_eq!(grow(b"a.bfres", 1000, 300, 301, true), 1004);
        assert_eq!(grow(b"a.bfres", 1000, 0, 512, true), estimate(b"a.bfres", 4096));
    }

    #[test]
    fn tables_that_are_none() {
        let good = file(8, &[(1, 2)], &[(b"abc", 3)]);
        assert!(Restbl::parse(&good).is_some());
        assert!(Restbl::parse(&good[..good.len() - 1]).is_none());
        assert!(Restbl::parse(b"RESTBL").is_none());
        assert!(Restbl::parse(&file(0, &[], &[])).is_none());
        assert!(Restbl::parse(&file(4097, &[], &[])).is_none());
        for at in [10, 14, 18] {
            let mut bad = good.clone();
            bad[at..at + 4].fill(0xFF);
            assert!(Restbl::parse(&bad).is_none());
        }
    }

    #[test]
    fn written_as_read() {
        let p = file(8, &[(5, 1), (9, 2)], &[(b"abc\0z", 3), (b"12345678", 4)]);
        assert_eq!(Restbl::parse(&p).unwrap().to_bytes().unwrap(), p);
    }

    #[test]
    fn named_entries_come_first() {
        let p = file(8, &[(crc32(b"abc"), 100)], &[(b"abc", 3), (b"12345678", 4)]);
        let mut t = Restbl::parse(&p).unwrap();
        assert_eq!(t.get(b"abc"), Some(3));
        assert!(t.raise(b"abc", 5) && !t.raise(b"abc", 5));
        assert_eq!((t.get(b"abc"), t.hashed_size(crc32(b"abc"))), (Some(5), Some(100)));
        assert_eq!(t.get(b"12345678"), None, "a key that fills the field has no end");
        assert!(t.raise(b"12345678", 9), "so it gets a hashed entry");
        assert_eq!(t.get(b"12345678"), Some(9));
    }

    #[test]
    fn merge_and_take() {
        let base = Restbl::parse(&file(8, &[(1, 10), (2, 20)], &[(b"a", 30)])).unwrap();
        let mut t = Restbl::parse(&base.to_bytes().unwrap()).unwrap();
        let shipped =
            Restbl::parse(&file(8, &[(0, 1), (1, 11), (2, 19), (7, 0)], &[(b"a", 31), (b"b", 5), (b"b", 4)])).unwrap();
        assert_eq!(t.merge(&base, &shipped), 5, "two new and one raised by hash, one new and one raised by name");
        let want = file(8, &[(0, 1), (1, 11), (2, 20), (7, 0)], &[(b"a", 31), (b"b", 5)]);
        assert_eq!(t.to_bytes().unwrap(), want);
        assert_eq!(t.merge(&base, &shipped), 0, "a second pass");

        let other = Restbl::parse(&file(9, &[], &[(b"c", 5)])).unwrap();
        assert_eq!(t.merge(&base, &other), 0, "names of another length are not merged");
        assert_eq!(t.take(&other, [&b"c"[..], b"d", b"c"]), 1);
        assert_eq!(t.get(b"c"), Some(5));
    }
}
