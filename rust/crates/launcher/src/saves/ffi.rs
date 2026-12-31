//! The C functions of rust/include/lumen_saves.h.
#![allow(unsafe_code)]

use std::ffi::{CStr, c_char, c_void};
use std::path::Path;

use super::import::{Game, Launcher, resolve};
use super::transaction::{Account, Install, recover};
use super::{Message, Phrase, tree};
use crate::ffi::{PathChar, guard, path};

/// Receives a message, one phrase at a time.
#[repr(C)]
#[derive(Clone, Copy)]
pub struct Say {
    say: unsafe extern "C" fn(ctx: *mut c_void, phrase: i32, about: *const u8, n: usize, error: i32),
    ctx: *mut c_void,
}

impl Say {
    fn tell(&self, m: &Message) {
        for p in &m.0 {
            // SAFETY: the C side keeps callback and context alive for the call it passed them to.
            unsafe { (self.say)(self.ctx, p.phrase as i32, p.about.as_ptr(), p.about.len(), p.error) }
        }
    }

    /// 1 when it went well; else the reason has been told. A panic is a bug here: it stops like a crash would, and a
    /// journal it leaves behind is settled by the next recover.
    fn answer(&self, f: impl FnOnce() -> Result<(), Message>) -> i32 {
        match guard(Err(Phrase::Internal.into()), f) {
            Ok(()) => 1,
            Err(m) => {
                self.tell(&m);
                0
            }
        }
    }
}

/// A path as the C++ side takes it.
fn wire(p: &Path) -> Vec<PathChar> {
    #[cfg(windows)]
    let units = std::os::windows::ffi::OsStrExt::encode_wide(p.as_os_str());
    #[cfg(not(windows))]
    let units = std::os::unix::ffi::OsStrExt::as_bytes(p.as_os_str()).iter().copied();
    units.chain([0]).collect()
}

#[unsafe(no_mangle)]
unsafe extern "C" fn lumen_is_link(p: *const PathChar) -> i32 {
    guard(1, || tree::is_link(&unsafe { path(p) }) as i32)
}

#[unsafe(no_mangle)]
unsafe extern "C" fn lumen_list_save_files(
    root: *const PathChar,
    each: unsafe extern "C" fn(ctx: *mut c_void, rel: *const u8, n: usize, size: u64),
    ctx: *mut c_void,
    err: Say,
) -> i32 {
    err.answer(|| {
        let files = tree::list(&unsafe { path(root) })?;
        files.iter().for_each(|f| unsafe { each(ctx, f.rel.as_ptr(), f.rel.len(), f.size) });
        Ok(())
    })
}

#[unsafe(no_mangle)]
unsafe extern "C" fn lumen_copy_save_tree(src: *const PathChar, dst: *const PathChar, err: Say) -> i32 {
    err.answer(|| tree::copy(&unsafe { path(src) }, &unsafe { path(dst) }))
}

#[unsafe(no_mangle)]
unsafe extern "C" fn lumen_file_sha256(file: *const PathChar, out: *mut [u8; 32]) -> i32 {
    guard(0, || match tree::hash(&unsafe { path(file) }) {
        Ok(h) => {
            unsafe { out.write(h) };
            1
        }
        Err(_) => 0,
    })
}

const NAME_ROOM: usize = 40;

#[repr(C)]
#[derive(Clone, Copy)]
pub struct AccountCalls {
    create: unsafe extern "C" fn(ctx: *mut c_void, folder: *const PathChar) -> i32,
    name: unsafe extern "C" fn(ctx: *mut c_void, folder: *const PathChar, out: *mut [c_char; NAME_ROOM]),
    ctx: *mut c_void,
}

impl Account for AccountCalls {
    fn create(&mut self, folder: &Path) -> bool {
        unsafe { (self.create)(self.ctx, wire(folder).as_ptr()) != 0 }
    }

    fn name(&mut self, folder: &Path) -> String {
        let mut out = [0; NAME_ROOM];
        unsafe { (self.name)(self.ctx, wire(folder).as_ptr(), &mut out) };
        out.iter().take_while(|c| **c != 0).map(|&c| c as u8 as char).collect()
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn lumen_save_tx_install(
    profile: *const PathChar,
    source: *const PathChar,
    backup_dir: *const PathChar,
    token: *const c_char,
    crash_after: i32,
    mut account: AccountCalls,
    err: Say,
) -> i32 {
    err.answer(|| {
        let (profile, source, backup_dir) = unsafe { (&path(profile), &path(source), &path(backup_dir)) };
        let token = &unsafe { CStr::from_ptr(token) }.to_string_lossy();
        Install { profile, source, backup_dir, token, crash_after }.run(&mut account)
    })
}

#[unsafe(no_mangle)]
unsafe extern "C" fn lumen_save_tx_recover(
    profile: *const PathChar,
    rescue_dir: *const PathChar,
    mut account: AccountCalls,
    note: Say,
    err: Say,
) -> i32 {
    err.answer(|| {
        let (profile, rescue_dir) = unsafe { (path(profile), path(rescue_dir)) };
        recover(&profile, &rescue_dir, &mut account).map(|said| note.tell(&said))
    })
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct SourceAsk {
    title_id: *const c_char,
    game_version: *const c_char,
    unpack: unsafe extern "C" fn(ctx: *mut c_void, zip: *const PathChar, folder: *const PathChar) -> i32,
    main_refused: unsafe extern "C" fn(ctx: *mut c_void, main: *const PathChar),
    found: unsafe extern "C" fn(ctx: *mut c_void, root: *const PathChar, temp: *const PathChar),
    ctx: *mut c_void,
    warning: Say,
    err: Say,
}

impl Launcher for SourceAsk {
    fn unpack(&mut self, zip: &Path, folder: &Path) -> bool {
        unsafe { (self.unpack)(self.ctx, wire(zip).as_ptr(), wire(folder).as_ptr()) != 0 }
    }

    fn main_refused(&mut self, main: &Path) {
        unsafe { (self.main_refused)(self.ctx, wire(main).as_ptr()) }
    }
}

/// What a source was and what the check found in its main; as include/lumen_saves.h has it.
#[repr(C)]
#[derive(Default)]
pub struct SaveSource {
    ok: i32,
    kind: i32,
    known_size: i32,
    size: u64,
    revision: i64,
    blocks: u64,
}

#[unsafe(no_mangle)]
unsafe extern "C" fn lumen_resolve_save_source(
    source: *const PathChar,
    temps: *const PathChar,
    mut ask: SourceAsk,
) -> SaveSource {
    let mut out = SaveSource { revision: -1, ..Default::default() };
    let err = ask.err;
    out.ok = err.answer(|| {
        let (source, temps) = unsafe { (path(source), path(temps)) };
        let text = |s| unsafe { CStr::from_ptr(s) }.to_string_lossy();
        let game = Game { title_id: &text(ask.title_id), version: &text(ask.game_version) };
        let found = resolve(&source, &temps, &game, &mut ask)?;
        let (root, temp) = (wire(&found.root), found.temp.as_deref().map(wire));
        let temp = temp.as_ref().map_or(std::ptr::null(), |t| t.as_ptr());
        // SAFETY: root and temp outlive the call.
        unsafe { (ask.found)(ask.ctx, root.as_ptr(), temp) };
        ask.warning.tell(&found.warning);
        out.kind = found.kind as i32;
        out.known_size = found.check.known_size as i32;
        out.size = found.size;
        out.revision = found.check.revision.map_or(-1, |r| r as i64);
        out.blocks = found.check.blocks as u64;
        Ok(())
    });
    out
}
