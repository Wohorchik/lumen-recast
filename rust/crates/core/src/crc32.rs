//! CRC-32 (IEEE, reflected 0xEDB88320), as ZIP and PNG use it. Eight table steps a round.

const fn tables() -> [[u32; 256]; 8] {
    let mut t = [[0u32; 256]; 8];
    let mut i = 0;
    while i < 256 {
        let mut c = i as u32;
        let mut k = 0;
        while k < 8 {
            c = if c & 1 != 0 { 0xEDB8_8320 ^ (c >> 1) } else { c >> 1 };
            k += 1;
        }
        t[0][i] = c;
        i += 1;
    }
    let mut n = 1;
    while n < 8 {
        let mut i = 0;
        while i < 256 {
            let c = t[n - 1][i];
            t[n][i] = t[0][(c & 0xFF) as usize] ^ (c >> 8);
            i += 1;
        }
        n += 1;
    }
    t
}

static TABLES: [[u32; 256]; 8] = tables();

/// The CRC of `data` after `crc` (0 to begin with), so a file can be summed in pieces.
pub fn crc32(data: &[u8], crc: u32) -> u32 {
    let t = &TABLES;
    let mut c = !crc;
    let (rounds, rest) = data.as_chunks::<8>();
    for p in rounds {
        let lo = c ^ u32::from_le_bytes([p[0], p[1], p[2], p[3]]);
        c = t[7][(lo & 0xFF) as usize]
            ^ t[6][(lo >> 8 & 0xFF) as usize]
            ^ t[5][(lo >> 16 & 0xFF) as usize]
            ^ t[4][(lo >> 24) as usize]
            ^ t[3][p[4] as usize]
            ^ t[2][p[5] as usize]
            ^ t[1][p[6] as usize]
            ^ t[0][p[7] as usize];
    }
    for &b in rest {
        c = t[0][((c ^ b as u32) & 0xFF) as usize] ^ (c >> 8);
    }
    !c
}

#[cfg(test)]
mod tests {
    use super::crc32;

    #[test]
    fn known_values() {
        assert_eq!(crc32(b"", 0), 0);
        assert_eq!(crc32(b"123456789", 0), 0xCBF4_3926);
        assert_eq!(crc32(b"The quick brown fox jumps over the lazy dog", 0), 0x414F_A339);
    }

    #[test]
    fn pieces_equal_the_whole() {
        let data: Vec<u8> = (0..1000u32).map(|i| ((i * 31) >> 3) as u8).collect();
        let whole = crc32(&data, 0);
        for cut in [0, 1, 7, 8, 9, 500, 999, 1000] {
            assert_eq!(crc32(&data[cut..], crc32(&data[..cut], 0)), whole, "cut at {cut}");
        }
    }
}
