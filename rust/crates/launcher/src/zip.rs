//! slots/zip.hpp and slots/za_check.hpp: save archives on disk and the check of a save.
#![allow(unsafe_code)]

use std::fs::{self, File};
use std::io::Write;
use std::path::{Path, PathBuf};

use lumen_core::savezip::{self, Error, Item, MAX_ARCHIVE, Refusal, Writer};
use lumen_core::{sha256, zasave};

use crate::ffi::{PathChar, Text, bytes, guard, path};
use crate::os;

/// A panic, for the callers that answer with an error number.
const INTERNAL: i32 = 99;

fn extract(zip: &Path, dest: &Path) -> Result<(), Refusal> {
    let size = fs::metadata(zip).map_err(|_| Error::Open)?.len();
    if size > MAX_ARCHIVE {
        return Err(Error::TooLarge.into());
    }
    let archive = fs::read(zip).map_err(|_| Error::Open)?;
    let _ = fs::create_dir_all(dest); // an archive without files unpacks to an empty folder
    savezip::read(&archive, os::folded, |item| {
        let under = |parts: &[&str]| parts.iter().fold(dest.to_path_buf(), |p, part| p.join(part));
        match item {
            Item::Folder(parts) => {
                let folder = under(&parts);
                if os::reachable(&folder, true) {
                    let _ = fs::create_dir_all(folder); // an empty folder is no loss
                }
            }
            Item::File { parts, data, .. } => {
                let target = under(&parts);
                let made = os::reachable(&target, false)
                    && target
                        .parent()
                        .map_or(Ok(()), fs::create_dir_all)
                        .and_then(|()| fs::write(&target, &data))
                        .is_ok();
                if !made {
                    return Err(Refusal(Error::Write, target.to_string_lossy().into()));
                }
            }
        }
        Ok(())
    })
}

enum Source {
    Data(Vec<u8>),
    File(PathBuf),
}

fn write(zip: &Path, items: &[(String, Source)], time: u16, date: u16) -> Result<(), Refusal> {
    let about = |e, p: &Path| Refusal(e, p.to_string_lossy().into());
    if zip.exists() {
        return Err(about(Error::Exists, zip));
    }
    if items.len() > savezip::MAX_ENTRIES {
        return Err(Error::TooManyToWrite.into());
    }
    let mut w = Writer::new(time, date);
    for (name, source) in items {
        match source {
            Source::Data(data) => w.add(name, data)?,
            Source::File(p) => w.add(name, &fs::read(p).map_err(|_| about(Error::ReadSource, p))?)?,
        }
    }
    let mut tmp = zip.as_os_str().to_owned();
    tmp.push(".tmp");
    let tmp = PathBuf::from(tmp);
    let written = File::create(&tmp).and_then(|mut f| {
        f.write_all(&w.finish())?;
        f.sync_all() // the export may be the only copy: on disk before it gets its name
    });
    if written.is_err() {
        let _ = fs::remove_file(&tmp);
        return Err(about(Error::Write, &tmp));
    }
    fs::rename(&tmp, zip).map_err(|_| {
        let _ = fs::remove_file(&tmp);
        about(Error::Finish, zip)
    })
}

fn answer(r: Result<(), Refusal>, detail: Text) -> i32 {
    match r {
        Ok(()) => 0,
        Err(Refusal(e, about)) => {
            detail.put(&about);
            e as i32
        }
    }
}

/// One file to pack: `src` when it is not NULL, else data[0..n).
#[repr(C)]
pub struct PackItem {
    name: *const u8,
    name_len: usize,
    data: *const u8,
    data_len: usize,
    src: *const PathChar,
}

#[unsafe(no_mangle)]
unsafe extern "C" fn lumen_save_unzip(zip: *const PathChar, dest: *const PathChar, detail: Text) -> i32 {
    guard(INTERNAL, || {
        let (zip, dest) = unsafe { (path(zip), path(dest)) };
        answer(extract(&zip, &dest), detail)
    })
}

#[unsafe(no_mangle)]
unsafe extern "C" fn lumen_save_zip(
    zip: *const PathChar,
    items: *const PackItem,
    n: usize,
    time: u16,
    date: u16,
    detail: Text,
) -> i32 {
    guard(INTERNAL, || {
        let items = if n == 0 { &[] } else { unsafe { std::slice::from_raw_parts(items, n) } };
        let items: Vec<_> = items
            .iter()
            .map(|i| unsafe {
                let name = String::from_utf8_lossy(bytes(i.name, i.name_len)).into_owned();
                let source = if i.src.is_null() {
                    Source::Data(bytes(i.data, i.data_len).to_vec())
                } else {
                    Source::File(path(i.src))
                };
                (name, source)
            })
            .collect();
        answer(write(&unsafe { path(zip) }, &items, time, date), detail)
    })
}

#[unsafe(no_mangle)]
unsafe extern "C" fn lumen_crc32(p: *const u8, n: usize, crc: u32) -> u32 {
    lumen_core::crc32::crc32(unsafe { bytes(p, n) }, crc)
}

#[unsafe(no_mangle)]
unsafe extern "C" fn lumen_sha256(p: *const u8, n: usize, out: *mut [u8; 32]) {
    unsafe { out.write(sha256::sha256(bytes(p, n))) }
}

/// What za_check found, as include/lumen_launcher.h has it.
#[repr(C)]
pub struct SaveCheck {
    /// 0 a good save, 1 size, 2 hash, 3 blocks, 4 the file cannot be read, 99 internal
    refusal: i32,
    known_size: i32,
    size: u64,
    /// -1 when the save has none
    revision: i64,
    blocks: u64,
}

impl SaveCheck {
    fn refused(refusal: i32) -> Self {
        SaveCheck { refusal, known_size: 0, size: 0, revision: -1, blocks: 0 }
    }

    fn of(data: &[u8]) -> Self {
        let c = zasave::check(data);
        SaveCheck {
            refusal: c.refusal.map_or(0, |r| r as i32 + 1),
            known_size: c.known_size as i32,
            size: data.len() as u64,
            revision: c.revision.map_or(-1, |r| r as i64),
            blocks: c.blocks as u64,
        }
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn lumen_za_check_bytes(p: *const u8, n: usize) -> SaveCheck {
    guard(SaveCheck::refused(INTERNAL), || SaveCheck::of(unsafe { bytes(p, n) }))
}

#[unsafe(no_mangle)]
unsafe extern "C" fn lumen_za_check_file(file: *const PathChar) -> SaveCheck {
    guard(SaveCheck::refused(INTERNAL), || {
        let file = unsafe { path(file) };
        match fs::metadata(&file) {
            Ok(m) if m.is_file() && m.len() <= zasave::MAX_SIZE => {
                fs::read(&file).map_or(SaveCheck::refused(4), |data| SaveCheck::of(&data))
            }
            _ => SaveCheck::refused(4),
        }
    })
}
