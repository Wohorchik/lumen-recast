//! arc/data.trpfd: list 0 (u64 hashes) and list 2 (offsets of the pack info tables) of the game's file table compacted
//! in place (runtime/trpfd_merge.h says why in place). Same method as ru-patcher/ru_patch.py trpfd_inplace.

use crate::bytes::{u16_at, u32_at, u64_at};

/// FNV-1a 64 (with the game's own starting value) of a RomFS path, the key of the game's file lists.
pub fn hash(path: &[u8]) -> u64 {
    path.iter().fold(0xcbf2_9ce4_8422_2645, |h, &b| (h ^ b as u64).wrapping_mul(0x100_0000_01b3))
}

#[derive(Debug, PartialEq, Eq)]
pub enum Error {
    NotATable,
    NoMemory,
}

#[derive(Debug, PartialEq, Eq)]
pub struct Merged {
    /// The edited table, as long as the input; None when nothing was taken out.
    pub table: Option<Vec<u8>>,
    /// Hashes taken out of the lists.
    pub removed: usize,
    /// Asked for but not listed.
    pub absent: usize,
}

/// Vector field `i` of the root table: where its first element is and how many there are, `size` bytes each.
fn root_vector(b: &[u8], i: usize, size: usize) -> Option<(usize, usize)> {
    let root = u32_at(b, 0)? as usize;
    let back = u32_at(b, root)? as i32;
    let vtable = usize::try_from(root as i64 - back as i64).ok()?;
    let slot = 4 + 2 * i;
    if slot >= u16_at(b, vtable)? as usize {
        return None;
    }
    let field = u16_at(b, vtable.checked_add(slot)?)? as usize;
    if field == 0 {
        return None;
    }
    let at = root + field;
    let vector = at + u32_at(b, at)? as usize;
    let count = u32_at(b, vector)? as usize;
    let first = vector + 4;
    (count <= (b.len() - first) / size).then_some((first, count))
}

/// `table` without the hashes of `remove` (ascending, no repeats).
pub fn merge(table: &[u8], remove: &[u64]) -> Result<Merged, Error> {
    let (hashes, count) = root_vector(table, 0, 8).ok_or(Error::NotATable)?;
    let (infos, info_count) = root_vector(table, 2, 4).ok_or(Error::NotATable)?;
    if count != info_count {
        return Err(Error::NotATable);
    }
    let mut out = Vec::new();
    out.try_reserve_exact(table.len()).map_err(|_| Error::NoMemory)?;
    out.extend_from_slice(table);
    let mut seen = Vec::new();
    seen.try_reserve_exact(remove.len()).map_err(|_| Error::NoMemory)?;
    seen.resize(remove.len(), false);
    let mut keep = 0;
    for i in 0..count {
        let (Some(hash), Some(offset)) = (u64_at(table, hashes + 8 * i), u32_at(table, infos + 4 * i)) else {
            return Err(Error::NotATable);
        };
        if let Ok(k) = remove.binary_search(&hash) {
            seen[k] = true;
            continue;
        }
        // the offset of a table is relative to its own slot: a slot that moves down needs it that much larger
        let offset = offset.wrapping_add(4u32.wrapping_mul((i - keep) as u32));
        out[hashes + 8 * keep..][..8].copy_from_slice(&hash.to_le_bytes());
        out[infos + 4 * keep..][..4].copy_from_slice(&offset.to_le_bytes());
        keep += 1;
    }
    let removed = count - keep;
    let absent = seen.iter().filter(|&&s| !s).count();
    if removed == 0 {
        return Ok(Merged { table: None, removed, absent });
    }
    for list in [hashes, infos] {
        out[list - 4..list].copy_from_slice(&(keep as u32).to_le_bytes());
    }
    Ok(Merged { table: Some(out), removed, absent })
}

#[cfg(test)]
mod tests {
    use super::*;

    /// A table with only lists 0 and 2: root at 16, vtable at 4.
    fn table(hashes: &[u64]) -> Vec<u8> {
        let mut b = vec![0u8; 28];
        b[0..4].copy_from_slice(&16u32.to_le_bytes());
        b[4..6].copy_from_slice(&10u16.to_le_bytes()); // vtable: 3 fields
        b[6..8].copy_from_slice(&12u16.to_le_bytes());
        b[8..10].copy_from_slice(&4u16.to_le_bytes()); // field 0 at root + 4
        b[12..14].copy_from_slice(&8u16.to_le_bytes()); // field 2 at root + 8
        b[16..20].copy_from_slice(&12u32.to_le_bytes()); // root - 12 = vtable
        b[20..24].copy_from_slice(&8u32.to_le_bytes()); // list 0 at 28
        let second = 28 + 4 + 8 * hashes.len();
        b[24..28].copy_from_slice(&(second as u32 - 24).to_le_bytes());
        b.extend((hashes.len() as u32).to_le_bytes());
        hashes.iter().for_each(|h| b.extend(h.to_le_bytes()));
        b.extend((hashes.len() as u32).to_le_bytes());
        (0..hashes.len()).for_each(|i| b.extend((1000 - 4 * i as u32).to_le_bytes())); // all point at one place
        b
    }

    #[test]
    fn takes_hashes_out_and_keeps_offsets_right() {
        let t = table(&[1, 5, 9, 12]);
        let m = merge(&t, &[5, 7]).unwrap();
        assert_eq!((m.removed, m.absent), (1, 1));
        let o = m.table.unwrap();
        assert_eq!(o.len(), t.len());
        let (h, n) = root_vector(&o, 0, 8).unwrap();
        assert_eq!((0..n).map(|i| u64_at(&o, h + 8 * i).unwrap()).collect::<Vec<_>>(), [1, 9, 12]);
        let (f, n) = root_vector(&o, 2, 4).unwrap();
        assert!((0..n).all(|i| f + 4 * i + u32_at(&o, f + 4 * i).unwrap() as usize == f + 1000));
    }

    #[test]
    fn nothing_to_remove_gives_no_table() {
        assert_eq!(merge(&table(&[1, 2]), &[3]), Ok(Merged { table: None, removed: 0, absent: 1 }));
    }

    #[test]
    fn a_cut_or_wild_table_is_refused() {
        let t = table(&[1, 5, 9]);
        for n in 0..t.len() {
            assert_eq!(merge(&t[..n], &[5]), Err(Error::NotATable), "cut to {n}");
        }
        let mut wild = t.clone();
        wild[28..32].copy_from_slice(&u32::MAX.to_le_bytes());
        assert_eq!(merge(&wild, &[5]), Err(Error::NotATable));
    }

    #[test]
    fn path_hash() {
        assert_eq!(hash(b""), 0xcbf2_9ce4_8422_2645);
        assert_eq!(hash(b"a"), 0xaf66_bc4c_8606_cf2c);
    }
}
