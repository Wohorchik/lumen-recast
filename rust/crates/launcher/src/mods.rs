//! mods/mod_install.hpp: installing a player's mod from a .zip into the mods folder (docs/mods.md). The archive comes
//! from strangers: nothing may land outside the new mod's folder, nothing installed is replaced without the player's
//! word, and Windows programs are left out.
//!
//! `plan` decides from names alone what becomes a mod, without touching a disk; the functions after it do the file
//! work. The files go to mods-staging beside mods first and move into place when the whole archive is unpacked.
#![allow(unsafe_code)]

use std::collections::{HashMap, HashSet};
use std::ffi::c_void;
use std::fs::{self, File};
use std::io::{self, Write};
use std::path::{Path, PathBuf};

use lumen_core::modzip::{self, Archive, Entry};
use lumen_core::savezip::device_name;

use crate::ffi::{PathChar, Text, bytes, guard, path};
use crate::os;

const MAX_ENTRIES: u64 = 100_000;
/// Bytes, all mods of one archive.
const MAX_UNPACKED: u64 = 16 << 30;
const MAX_MODS: usize = 64;
/// What an install leaves free on the disk.
const SPARE: u64 = 256 << 20;
/// Pokémon Legends: Z-A (runtime/mods.c).
const TITLE: &str = "0100f43008c44000";
const SLASH: u16 = b'/' as u16;

/// mods::Status, by number.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[repr(i32)]
enum Status {
    Ok = 0,
    NotZip = 1,
    Unreadable = 2,
    Corrupt = 3,
    Unsafe = 4,
    TooBig = 5,
    Encrypted = 6,
    OtherGame = 7,
    NoMod = 8,
    NoSpace = 9,
    WriteFailed = 10,
    Cancelled = 11,
}

/// A panic, which the C++ side turns into a refusal.
const INTERNAL: i32 = 99;

/// Why nothing was installed, and the entry or path it is about ("" when it is about none).
#[derive(Debug, PartialEq, Eq)]
struct Refusal(Status, String);

impl From<Status> for Refusal {
    fn from(s: Status) -> Self {
        Refusal(s, String::new())
    }
}

impl From<modzip::Error> for Status {
    fn from(e: modzip::Error) -> Self {
        match e {
            modzip::Error::Read => Status::Unreadable,
            modzip::Error::Write => Status::WriteFailed,
            modzip::Error::Corrupt | modzip::Error::Crc => Status::Corrupt,
            modzip::Error::TooBig => Status::TooBig,
            modzip::Error::Unsupported => Status::Encrypted,
            modzip::Error::Cancelled => Status::Cancelled,
        }
    }
}

/// One mod of the archive.
#[derive(Debug, Default)]
struct Item {
    /// Its folder in mods, made safe for Windows.
    name: String,
    /// Its root inside the archive, "" for the archive's own.
    root: String,
    exists: bool,
    romfs: bool,
    code: bool,
    install: bool,
    files: u64,
    bytes: u64,
}

/// An entry to unpack: its path inside the mod's folder.
#[derive(Debug)]
struct Planned {
    entry: usize,
    item: usize,
    rel: String,
    folder: bool,
}

#[derive(Debug, Default)]
struct Plan {
    refused: Option<Refusal>,
    items: Vec<Item>,
    /// Programs in the archive, never installed.
    blocked: Vec<String>,
    bytes: u64,
    files: Vec<Planned>,
}

// ---- names

/// The parts of an entry's name; None when it could leave the destination or Windows would not keep it as written.
fn split(name: &str) -> Option<Vec<&str>> {
    if name.is_empty() || name.starts_with('/') || name.len() > 1024 {
        return None;
    }
    let parts: Vec<&str> = name.split('/').filter(|p| !p.is_empty() && *p != ".").collect();
    let bad = |p: &&str| {
        *p == ".."
            || p.ends_with([' ', '.'])
            || p.len() > 200
            || device_name(p)
            || p.contains(|c| c < ' ' || matches!(c, ':' | '*' | '?' | '"' | '<' | '>' | '|'))
    };
    (parts.len() <= 32 && !parts.iter().any(bad)).then_some(parts)
}

fn title_id(s: &str) -> bool {
    s.len() == 16 && s.starts_with("01") && s.bytes().all(|b| b.is_ascii_hexdigit())
}

fn any_of(s: &str, names: &[&str]) -> bool {
    names.iter().any(|n| s.eq_ignore_ascii_case(n))
}

fn part_name(s: &str) -> bool {
    any_of(s, &["romfs", "romfslite", "exefs"])
}

/// Where the mod's root ends in a path's folders: how many of them are above it, and whether it is another game's.
fn root_depth(folders: &[&str]) -> Option<(usize, bool)> {
    folders.iter().take(5).enumerate().find_map(|(i, &s)| {
        let next = folders.get(i + 1).copied().unwrap_or("");
        let ours = |id: &str| id.eq_ignore_ascii_case(TITLE);
        if part_name(s) {
            Some((i, false))
        } else if any_of(s, &["atmosphere"]) && any_of(next, &["contents", "exefs_patches"]) {
            Some((i, any_of(next, &["contents"]) && folders.get(i + 2).is_some_and(|id| !ours(id))))
        } else if any_of(s, &["contents"]) && title_id(next) {
            Some((i, !ours(next)))
        } else if title_id(s) && part_name(next) {
            Some((i, !ours(s)))
        } else {
            None
        }
    })
}

/// A program or script Windows would run on a double click. A game mod has no use for one.
fn program_name(leaf: &str) -> bool {
    const PROGRAMS: [&str; 33] = [
        "exe", "dll", "com", "scr", "bat", "cmd", "ps1", "psm1", "vbs", "vbe", "js", "jse", "wsf", "wsh", "hta", "msi",
        "msp", "msix", "cpl", "sys", "lnk", "url", "pif", "reg", "jar", "sh", "py", "pyw", "scf", "inf", "chm", "appx",
        "gadget",
    ];
    leaf.rsplit_once('.').is_some_and(|(_, ext)| any_of(ext, &PROGRAMS))
}

/// Files a packer leaves behind; a macOS archive's __MACOSX mirrors the tree and would pass for a second mod.
fn junk(parts: &[&str]) -> bool {
    let leaf = parts.last().copied().unwrap_or("");
    parts.contains(&"__MACOSX") || any_of(leaf, &[".ds_store", "thumbs.db", "desktop.ini"]) || leaf.starts_with("._")
}

/// A folder name for mods/: the characters Windows and lumen.ini's lists refuse become spaces.
fn folder_name(raw: &str) -> String {
    let mut o = String::new();
    for c in raw.chars() {
        if !(c < ' ' || "<>:\"/\\|?*;#".contains(c)) {
            o.push(c);
        } else if !o.is_empty() && !o.ends_with(' ') {
            o.push(' ');
        }
    }
    if let Some(cut) = (0..=80.min(o.len())).rev().find(|&n| o.is_char_boundary(n)) {
        o.truncate(cut);
    }
    let o = o.trim_matches([' ', '.']);
    if o.is_empty() || device_name(o) { "Mod".into() } else { o.into() }
}

/// A wrapper folder that says nothing about the mod.
fn generic_name(s: &str) -> bool {
    title_id(s) || any_of(s, &["mod", "mods", "release", "sd", "sdcard", "switch", "files", "data", "output"])
}

/// Whether `path` lies below `root`, both as the file system compares names.
fn below(path: &[u16], root: &[u16]) -> bool {
    root.is_empty() || path.strip_prefix(root).is_some_and(|rest| rest.first() == Some(&SLASH))
}

/// What a mod holds so far, as the file system compares names. One node a name, so that an archive of deep paths takes
/// no more memory than its names.
#[derive(Default)]
struct Tree {
    /// (the folder's number, a name in it) -> the entry's number, and whether it is a folder
    nodes: HashMap<(usize, Vec<u16>), (usize, bool)>,
}

impl Tree {
    /// false when the path names a file that is there, or needs a file to be a folder or the other way round.
    fn add(&mut self, path: &[u16], folder: bool) -> bool {
        let mut parts = path.split(|&c| c == SLASH).peekable();
        let mut at = 0;
        while let Some(part) = parts.next() {
            let folder = folder || parts.peek().is_some();
            let new = (self.nodes.len() + 1, folder);
            let node = self.nodes.entry((at, part.into()));
            let known = matches!(node, std::collections::hash_map::Entry::Occupied(_));
            let &mut (number, is_folder) = node.or_insert(new);
            if known && !(folder && is_folder) {
                return false;
            }
            at = number;
        }
        true
    }
}

/// What the archive of these entries installs. `stem` is its file name, `fold` maps a path to what the file system
/// compares. Whether a mod is there already is not known here: `exists` and `install` stay off.
fn plan(entries: &[Entry], stem: &str, fold: impl Fn(&str) -> Vec<u16>) -> Plan {
    let mut plan = Plan::default();
    if let Err(r) = plan.fill(entries, stem, fold) {
        plan.refused = Some(r);
        plan.items.clear();
        plan.files.clear();
    }
    plan
}

impl Plan {
    fn fill(&mut self, entries: &[Entry], stem: &str, fold: impl Fn(&str) -> Vec<u16>) -> Result<(), Refusal> {
        // every name is checked before anything else: one bad entry refuses the archive
        let mut paths = Vec::with_capacity(entries.len());
        for e in entries {
            let parts = if e.link || e.bad_name { None } else { split(&e.name) };
            paths.push(parts.ok_or_else(|| Refusal(Status::Unsafe, e.name.clone()))?);
        }
        let of_a_mod = || entries.iter().zip(&paths).enumerate().filter(|(_, (_, p))| !p.is_empty() && !junk(p));
        let folders = |e: &Entry, p: &[&str]| p.len() - !e.folder() as usize;

        let mut roots = Vec::new();
        let mut known = HashSet::new();
        let mut other_game = false;
        for (_, (e, p)) in of_a_mod() {
            match root_depth(&p[..folders(e, p)]) {
                Some((_, true)) => other_game = true,
                Some((depth, false)) => {
                    let root = p[..depth].join("/");
                    if known.insert(fold(&root)) {
                        roots.push(root);
                    }
                }
                None => {}
            }
        }
        // a root inside another root belongs to the outer one
        roots.sort_by(|a, b| (a.len(), a).cmp(&(b.len(), b)));
        let mut keys: Vec<Vec<u16>> = Vec::new();
        for root in roots {
            let key = fold(&root);
            if !keys.iter().any(|outer| below(&key, outer)) {
                keys.push(key);
                self.items.push(Item { root, ..Item::default() });
            }
        }
        let nothing = if other_game { Status::OtherGame } else { Status::NoMod };
        if self.items.is_empty() {
            return Err(nothing.into());
        }
        if self.items.len() > MAX_MODS {
            return Err(Status::TooBig.into());
        }

        let mut used = HashSet::new();
        for item in &mut self.items {
            let leaf = item.root.rsplit('/').next().unwrap_or("");
            let name = folder_name(if leaf.is_empty() || generic_name(leaf) { stem } else { leaf });
            item.name = name.clone();
            for n in 2.. {
                if used.insert(fold(&item.name)) {
                    break;
                }
                item.name = format!("{name} ({n})");
            }
        }

        let mut trees: Vec<Tree> = self.items.iter().map(|_| Tree::default()).collect();
        for (i, (e, p)) in of_a_mod() {
            if root_depth(&p[..folders(e, p)]).is_some_and(|(_, other)| other) {
                continue;
            }
            let whole = p.join("/");
            let key = fold(&whole);
            let item = keys.iter().rposition(|root| below(&key, root));
            if !e.folder() && program_name(p[p.len() - 1]) {
                self.blocked.push(whole);
                continue;
            }
            let Some(item) = item else { continue };
            let it = &mut self.items[item];
            let inside = &p[if it.root.is_empty() { 0 } else { it.root.split('/').count() }..];
            let rel = inside.join("/");
            if !trees[item].add(&fold(&rel), e.folder()) {
                return Err(Refusal(Status::Unsafe, e.name.clone()));
            }
            if !e.folder() {
                if !e.supported() {
                    return Err(Refusal(Status::Encrypted, e.name.clone()));
                }
                if e.unpacked > MAX_UNPACKED - self.bytes {
                    return Err(Status::TooBig.into());
                }
                self.bytes += e.unpacked;
                it.bytes += e.unpacked;
                it.files += 1;
                let game = |s: &&&str| any_of(s, &["romfs", "romfslite"]);
                let code = |s: &&&str| any_of(s, &["exefs", "exefs_patches"]);
                match inside[..inside.len() - 1].iter().find(|s| game(s) || code(s)) {
                    Some(s) if game(&s) => it.romfs = true,
                    Some(_) => it.code = true,
                    None => {}
                }
            }
            self.files.push(Planned { entry: i, item, rel, folder: e.folder() });
        }
        if self.items.iter().all(|it| it.files == 0) { Err(nothing.into()) } else { Ok(()) }
    }
}

// ---- files

fn about(p: &Path) -> String {
    p.to_string_lossy().into_owned()
}

fn write_failed(p: &Path) -> Refusal {
    Refusal(Status::WriteFailed, about(p))
}

/// Beside mods, not in it: a folder left by a crash must not show up as a mod.
fn staging_of(mods: &Path) -> PathBuf {
    let whole = std::path::absolute(mods).unwrap_or_else(|_| mods.to_path_buf());
    whole.parent().unwrap_or(&whole).join("mods-staging")
}

/// The error says that nothing is there; any other one says nothing about that.
fn missing(e: &io::Error) -> bool {
    // BAD_NETPATH, INVALID_NAME, BAD_PATHNAME: a computer that is not there, names Windows cannot have. The game must
    // start without its mods folder, so these are no failed recovery.
    let no_place = cfg!(windows) && matches!(e.raw_os_error(), Some(53 | 123 | 161));
    matches!(e.kind(), io::ErrorKind::NotFound | io::ErrorKind::NotADirectory) || no_place
}

/// Something is at p: a file, a folder, a link wherever it points, or what cannot be looked at.
fn present(p: &Path) -> bool {
    fs::symlink_metadata(p).map_or_else(|e| !missing(&e), |_| true)
}

/// A symbolic link or a junction: on Windows is_symlink is true for every reparse point that stands for another name.
/// A cloud drive's placeholder is a reparse point too, but is the folder itself.
fn is_link(p: &Path) -> bool {
    fs::symlink_metadata(p).is_ok_and(|m| m.is_symlink())
}

/// Removes a tree without following links or junctions: a link goes, what it points to stays.
fn remove_tree(p: &Path) -> io::Result<()> {
    let removed = fs::symlink_metadata(p).and_then(|m| {
        if m.is_symlink() {
            return fs::remove_dir(p).or_else(|_| fs::remove_file(p)); // Windows has links of both kinds
        }
        if m.is_dir() {
            for inside in fs::read_dir(p)?.collect::<io::Result<Vec<_>>>()? {
                remove_tree(&inside.path())?;
            }
        }
        #[cfg(windows)]
        if m.permissions().readonly() {
            // Windows deletes nothing that is read-only
            let mut writable = m.permissions();
            #[expect(
                clippy::permissions_set_readonly_false,
                reason = "it is an attribute there, not everyone's access"
            )]
            writable.set_readonly(false);
            let _ = fs::set_permissions(p, writable);
        }
        if m.is_dir() { fs::remove_dir(p) } else { fs::remove_file(p) }
    });
    match removed {
        Err(e) if missing(&e) => Ok(()),
        r => r,
    }
}

/// The game and C++'s file functions stop at 259 characters of a path and 247 of a folder's: a file beyond that would
/// install and never be read.
#[cfg(windows)]
fn reachable(mods: &Path, name: &str, rel: &str, folder: bool) -> bool {
    use std::os::windows::ffi::OsStrExt;
    let units = |s: &str| s.encode_utf16().count();
    let whole = std::path::absolute(mods).unwrap_or_else(|_| mods.to_path_buf());
    let above = whole.as_os_str().encode_wide().count() + 1 + units(name) + 1;
    let folders = if folder { rel } else { rel.rsplit_once('/').map_or("", |(folders, _)| folders) };
    above + units(rel) <= 259 && above + units(folders) <= 247
}

#[cfg(not(windows))]
fn reachable(_: &Path, _: &str, _: &str, _: bool) -> bool {
    true
}

type Zip = Archive<File>;

/// The archive and what it installs. Writes nothing.
fn scan(zip: &Path, mods: &Path) -> (Option<Zip>, Plan) {
    let refused = |s: Status| (None, Plan { refused: Some(s.into()), ..Plan::default() });
    if !zip.extension().is_some_and(|e| e.eq_ignore_ascii_case("zip")) {
        return refused(Status::NotZip);
    }
    // a folder opens as a file on some systems, a pipe would wait for a writer
    if !fs::metadata(zip).is_ok_and(|m| m.is_file()) {
        return refused(Status::Unreadable);
    }
    let Ok(file) = File::open(zip) else { return refused(Status::Unreadable) };
    let archive = match Archive::open(file, MAX_ENTRIES, os::console_text) {
        Ok(a) => a,
        Err(e) => return refused(e.into()),
    };
    let stem = zip.file_stem().unwrap_or_default().to_string_lossy();
    let mut plan = plan(archive.entries(), &stem, os::folded);
    let aside = staging_of(mods).join("old");
    for it in &mut plan.items {
        it.exists = present(&mods.join(&it.name)) || present(&aside.join(&it.name));
        it.install = it.files > 0 && !it.exists;
    }
    (Some(archive), plan)
}

/// Puts back a mod whose replacement was cut off between its two renames. Only what is missing in mods is restored: a
/// published replacement wins. Nothing is deleted here.
fn recover(mods: &Path) -> Result<(), Refusal> {
    let staging = staging_of(mods);
    let old = staging.join("old");
    if is_link(&staging) || is_link(&old) {
        return Err(write_failed(&staging));
    }
    match fs::symlink_metadata(&old) {
        Err(e) if missing(&e) => return Ok(()),
        Ok(m) if m.is_dir() => {}
        _ => return Err(write_failed(&old)),
    }
    let left = fs::read_dir(&old).and_then(|d| d.collect::<io::Result<Vec<_>>>()).map_err(|_| write_failed(&old))?;
    for mod_ in left {
        let (from, to) = (mod_.path(), mods.join(mod_.file_name()));
        match fs::symlink_metadata(&to) {
            Ok(_) => continue,
            Err(e) if missing(&e) => {}
            Err(_) => return Err(write_failed(&to)),
        }
        fs::create_dir_all(mods).map_err(|_| write_failed(mods))?;
        fs::rename(&from, &to).map_err(|_| write_failed(&from))?;
    }
    Ok(())
}

/// What the player chose for one item of the plan they were shown.
struct Choice {
    name: String,
    root: String,
    exists: bool,
    install: bool,
}

/// Installs the items chosen; an item that exists is replaced (that is what choosing it means). `step` hears of every
/// piece written, and with 0 before every file; false from it cancels. A failure or a cancel leaves mods as it was,
/// except for the mods in `installed`.
fn apply(
    zip: &Path,
    mods: &Path,
    choice: &[Choice],
    step: &mut dyn FnMut(u64) -> bool,
    installed: &mut dyn FnMut(&str),
) -> Result<(), Refusal> {
    recover(mods)?;
    let (archive, mut plan) = scan(zip, mods);
    if let Some(r) = plan.refused {
        return Err(r);
    }
    let mut archive = archive.ok_or(Status::Unreadable)?;
    // the archive may have changed since the player looked at it
    let same = |(it, c): (&Item, &Choice)| it.root == c.root && it.name == c.name;
    if plan.items.len() != choice.len() || !plan.items.iter().zip(choice).all(same) {
        return Err(Status::Corrupt.into());
    }
    for (it, c) in plan.items.iter_mut().zip(choice) {
        // something that appeared under this name since then is not the player's to lose unasked
        it.install = c.install && it.files > 0 && (c.exists || !it.exists);
    }
    plan.files.retain(|f| plan.items[f.item].install);
    if let Some(f) = plan.files.iter().find(|f| !reachable(mods, &plan.items[f.item].name, &f.rel, f.folder)) {
        return Err(Refusal(Status::WriteFailed, f.rel.clone()));
    }

    fs::create_dir_all(mods).map_err(|_| write_failed(mods))?;
    let need: u64 = plan.items.iter().filter(|it| it.install).map(|it| it.bytes).sum();
    if os::free_space(mods).is_some_and(|free| free < need + SPARE) {
        return Err(Status::NoSpace.into());
    }
    let staging = staging_of(mods);
    let ready = remove_tree(&staging).and_then(|()| fs::create_dir_all(staging.join("old")));
    ready.map_err(|_| write_failed(&staging))?;

    let mut keep_staging = false;
    let done = unpack(&mut archive, &plan, &staging, step)
        .and_then(|()| publish(&plan.items, &staging, mods, installed, &mut keep_staging));
    if !keep_staging {
        let _ = remove_tree(&staging);
    }
    done
}

/// Writes the plan's files to <staging>/<item's number>/, a short name: the path is no longer than the one in mods.
fn unpack(archive: &mut Zip, plan: &Plan, staging: &Path, step: &mut dyn FnMut(u64) -> bool) -> Result<(), Refusal> {
    let mut made = HashSet::new();
    for f in &plan.files {
        if !step(0) {
            return Err(Status::Cancelled.into());
        }
        let under = |rel: &str| {
            let mut p = staging.join(f.item.to_string());
            p.extend(rel.split('/').filter(|part| !part.is_empty()));
            p
        };
        let folder = if f.folder { &f.rel } else { f.rel.rsplit_once('/').map_or("", |(folder, _)| folder) };
        if made.insert((f.item, folder)) {
            fs::create_dir_all(under(folder)).map_err(|_| Refusal(Status::WriteFailed, f.rel.clone()))?;
        }
        if f.folder {
            continue;
        }
        let written = File::create_new(under(&f.rel)).map_err(|_| modzip::Error::Write).and_then(|mut out| {
            archive.extract(f.entry, |piece| {
                out.write_all(piece).map_err(|_| modzip::Error::Write)?;
                if step(piece.len() as u64) { Ok(()) } else { Err(modzip::Error::Cancelled) }
            })
        });
        written.map_err(|e| Refusal(e.into(), archive.entries()[f.entry].name.clone()))?;
    }
    Ok(())
}

/// Moves the unpacked mods into place, an old one aside first. `old_inside` is set when staging holds the only copy of
/// an old mod and has to stay.
fn publish(
    items: &[Item],
    staging: &Path,
    mods: &Path,
    installed: &mut dyn FnMut(&str),
    old_inside: &mut bool,
) -> Result<(), Refusal> {
    for (i, it) in items.iter().enumerate().filter(|(_, it)| it.install) {
        let (fresh, to, old) = (staging.join(i.to_string()), mods.join(&it.name), staging.join("old").join(&it.name));
        let failed = |_| Refusal(Status::WriteFailed, it.name.clone());
        let had = present(&to);
        if had {
            fs::rename(&to, &old).map_err(failed)?;
        }
        if let Err(e) = fs::rename(&fresh, &to) {
            if had && fs::rename(&old, &to).is_err() {
                *old_inside = true;
                return Err(write_failed(&old));
            }
            return Err(failed(e));
        }
        installed(&it.name);
    }
    Ok(())
}

// ---- the C functions of rust/include/lumen_mods.h

/// mods::Item. The launcher hands a plan's items back with the player's choice in `install`.
#[repr(C)]
pub struct ModItem {
    name: *const u8,
    name_len: usize,
    root: *const u8,
    root_len: usize,
    files: u64,
    bytes: u64,
    exists: i32,
    romfs: i32,
    code: i32,
    install: i32,
}

#[repr(C)]
pub struct ModItems {
    put: unsafe extern "C" fn(ctx: *mut c_void, item: *const ModItem),
    ctx: *mut c_void,
}

#[repr(C)]
pub struct ModStep {
    step: unsafe extern "C" fn(ctx: *mut c_void, written: u64) -> i32,
    ctx: *mut c_void,
}

fn answer(r: Option<Refusal>, detail: Text) -> i32 {
    let Refusal(status, about) = r.unwrap_or(Status::Ok.into());
    detail.put(&about);
    status as i32
}

#[unsafe(no_mangle)]
unsafe extern "C" fn lumen_mod_probe(
    zip: *const PathChar,
    mods: *const PathChar,
    items: ModItems,
    blocked: Text,
    bytes: *mut u64,
    detail: Text,
) -> i32 {
    guard(INTERNAL, || {
        let (_, plan) = scan(&unsafe { path(zip) }, &unsafe { path(mods) });
        for it in &plan.items {
            let item = ModItem {
                name: it.name.as_ptr(),
                name_len: it.name.len(),
                root: it.root.as_ptr(),
                root_len: it.root.len(),
                files: it.files,
                bytes: it.bytes,
                exists: it.exists as i32,
                romfs: it.romfs as i32,
                code: it.code as i32,
                install: it.install as i32,
            };
            // SAFETY: the C side keeps callback and context alive for this call, and copies the item.
            unsafe { (items.put)(items.ctx, &item) }
        }
        plan.blocked.iter().for_each(|b| blocked.put(b));
        // SAFETY: the caller's number.
        unsafe { bytes.write(plan.bytes) };
        answer(plan.refused, detail)
    })
}

#[unsafe(no_mangle)]
unsafe extern "C" fn lumen_mod_apply(
    zip: *const PathChar,
    mods: *const PathChar,
    choice: *const ModItem,
    n: usize,
    step: ModStep,
    installed: Text,
    detail: Text,
) -> i32 {
    guard(INTERNAL, || {
        let choice = if n == 0 { &[] } else { unsafe { std::slice::from_raw_parts(choice, n) } };
        let text = |p, n| String::from_utf8_lossy(unsafe { bytes(p, n) }).into_owned();
        let choice: Vec<Choice> = choice
            .iter()
            .map(|c| Choice {
                name: text(c.name, c.name_len),
                root: text(c.root, c.root_len),
                exists: c.exists != 0,
                install: c.install != 0,
            })
            .collect();
        // SAFETY: the C side keeps callback and context alive for this call.
        let mut step = |written| unsafe { (step.step)(step.ctx, written) } != 0;
        let (zip, mods) = unsafe { (path(zip), path(mods)) };
        answer(apply(&zip, &mods, &choice, &mut step, &mut |name| installed.put(name)).err(), detail)
    })
}

#[unsafe(no_mangle)]
unsafe extern "C" fn lumen_mod_recover(mods: *const PathChar, detail: Text) -> i32 {
    guard(INTERNAL, || answer(recover(&unsafe { path(mods) }).err(), detail))
}

#[cfg(test)]
mod tests {
    use super::*;

    fn entry(name: &str) -> Entry {
        let size = name.len() as u64;
        Entry {
            name: name.into(),
            packed: size,
            unpacked: size,
            at: 0,
            crc: 0,
            method: 0,
            link: false,
            encrypted: false,
            bad_name: false,
        }
    }

    fn plan_of(names: &[&str]) -> Plan {
        let entries: Vec<Entry> = names.iter().map(|n| entry(n)).collect();
        plan(&entries, "Pack", os::folded)
    }

    /// name|root|what it has, for every item
    fn items(names: &[&str]) -> Vec<String> {
        let p = plan_of(names);
        assert_eq!(p.refused, None, "{names:?}");
        let has = |it: &Item| format!("{}{}", if it.romfs { "r" } else { "" }, if it.code { "c" } else { "" });
        p.items.iter().map(|it| format!("{}|{}|{}", it.name, it.root, has(it))).collect()
    }

    fn refusal(names: &[&str]) -> Refusal {
        let p = plan_of(names);
        assert!(p.items.is_empty() && p.files.is_empty());
        p.refused.unwrap_or_else(|| panic!("{names:?} is taken"))
    }

    #[test]
    fn layouts() {
        let ours = "0100F43008C44000";
        assert_eq!(items(&["romfs/a", "readme.txt"]), ["Pack||r"]);
        assert_eq!(items(&["Cool Mod/romfs/x", "Cool Mod/exefs/a.pchtxt", "outside.txt"]), ["Cool Mod|Cool Mod|rc"]);
        assert_eq!(items(&[&format!("SD/atmosphere/contents/{ours}/romfs/y")]), ["Pack|SD|r"]);
        assert_eq!(items(&[&format!("contents/{ours}/exefs/y")]), ["Pack||c"]);
        assert_eq!(items(&[&format!("My/{}/romfslite/y", ours.to_lowercase())]), ["My|My|r"]);
        assert_eq!(items(&["Atmosphere/exefs_patches/fix/AB.ips"]), ["Pack||c"]);
        assert_eq!(items(&["Red/romfs/a", "Blue/ROMFS/a"]), ["Red|Red|r", "Blue|Blue|r"]);
        assert_eq!(items(&["a/M/romfs/a", "b/m/romfs/a"]), ["M|a/M|r", "m (2)|b/m|r"]);
        assert_eq!(items(&["a/romfs/b/exefs/c", "a/x"]), ["a|a|r"], "a root inside a root");
    }

    #[test]
    fn nothing_for_this_game() {
        assert_eq!(refusal(&["textures/a.png"]), Status::NoMod.into());
        assert_eq!(refusal(&["romfs/"]), Status::NoMod.into(), "folders alone");
        assert_eq!(refusal(&["a/b/c/d/e/romfs/x"]), Status::NoMod.into(), "too deep");
        assert_eq!(refusal(&["atmosphere/contents/0100F2C0115B6000/romfs/y"]), Status::OtherGame.into());
        assert_eq!(refusal(&["0100F2C0115B6000/exefs/y", "readme"]), Status::OtherGame.into());
        assert_eq!(refusal(&["__MACOSX/romfs/a", "romfs/._a", "romfs/Thumbs.db"]), Status::NoMod.into());
    }

    #[test]
    fn one_bad_name_refuses_the_archive() {
        let deep = vec!["d"; 33].join("/");
        let long = format!("romfs/{}", "x".repeat(201));
        let bad =
            ["romfs/../../a", "../a", "/a", "C:/a", "romfs/a:b", "NUL", "romfs/com1.txt", "a. /b", "a.", "a\tb", ""];
        for name in bad.into_iter().chain([deep.as_str(), long.as_str(), "aux .txt", "a?", "a|b", "\"", "..", "a\0"]) {
            assert_eq!(refusal(&["romfs/ok", name]), Refusal(Status::Unsafe, name.into()));
        }
        let dressed = [Entry { link: true, ..entry("romfs/l") }, Entry { bad_name: true, ..entry("romfs/l") }];
        for e in dressed {
            let p = plan(&[entry("romfs/ok"), e], "Pack", os::folded);
            assert_eq!(p.refused, Some(Refusal(Status::Unsafe, "romfs/l".into())));
        }
        assert_eq!(items(&["./romfs//a", "romfs/./b/", "com10/x", "console.txt"]), ["Pack||r"]);
    }

    #[test]
    fn two_entries_for_one_name() {
        for pair in
            [["romfs/A", "romfs/a"], ["romfs/a", "romfs/a/b"], ["romfs/a/b", "romfs/A"], ["romfs/a", "romfs/a/"]]
        {
            assert_eq!(refusal(&pair), Refusal(Status::Unsafe, pair[1].into()));
        }
        assert_eq!(items(&["romfs/", "romfs/d/", "Romfs/D/", "romfs/d/a", "romfs/e"]), ["Pack||r"]);
        assert_eq!(items(&["M/romfs/a", "m/romfs/b"]), ["M|M|r"]);
    }

    #[test]
    fn programs_are_named_and_left_out() {
        let p = plan_of(&["M/romfs/a", "M/install.bat", "M/romfs/evil.DLL", "run.exe", "M/exe"]);
        assert_eq!(p.blocked, ["M/install.bat", "M/romfs/evil.DLL", "run.exe"]);
        assert_eq!(p.files.iter().map(|f| f.rel.as_str()).collect::<Vec<_>>(), ["romfs/a", "exe"]);
        let p = plan_of(&["romfs/a.exe"]);
        assert_eq!((p.refused, p.blocked.len()), (Some(Status::NoMod.into()), 1), "programs are named all the same");
    }

    #[test]
    fn caps() {
        let huge = |name, unpacked| Entry { unpacked, ..entry(name) };
        let two = |a, b| plan(&[huge("romfs/a", a), huge("romfs/b", b)], "Pack", os::folded).refused;
        assert_eq!(two(MAX_UNPACKED - 1, 1), None);
        assert_eq!(two(MAX_UNPACKED, 1), Some(Status::TooBig.into()));
        assert_eq!(two(1, u64::MAX), Some(Status::TooBig.into()));
        let many: Vec<String> = (0..65).map(|i| format!("m{i}/romfs/a")).collect();
        let many: Vec<&str> = many.iter().map(String::as_str).collect();
        assert_eq!(plan_of(&many[..64]).items.len(), 64);
        assert_eq!(refusal(&many), Status::TooBig.into());
        let locked = Entry { encrypted: true, ..entry("romfs/a") };
        assert_eq!(plan(&[locked], "Pack", os::folded).refused, Some(Refusal(Status::Encrypted, "romfs/a".into())));
    }

    #[test]
    fn folder_names() {
        assert_eq!(folder_name("..a<>:b;c#. "), "a b c");
        assert_eq!(folder_name("con.x"), "Mod");
        assert_eq!(folder_name(" ... "), "Mod");
        assert_eq!(folder_name(&"я".repeat(50)), "я".repeat(40));
        assert_eq!(folder_name(&format!("x{}", "я".repeat(50))), format!("x{}", "я".repeat(39)));
    }

    // ---- with a disk

    /// A folder of its own, gone when the test ends.
    struct Temp(PathBuf);

    impl Temp {
        fn new(name: &str) -> Self {
            let p = std::env::temp_dir().join(format!("lumen-mods-{name}-{}", std::process::id()));
            let _ = remove_tree(&p);
            fs::create_dir_all(&p).unwrap();
            Temp(p)
        }

        fn write(&self, path: &str, data: &[u8]) {
            let p = self.0.join(path);
            fs::create_dir_all(p.parent().unwrap()).unwrap();
            fs::write(p, data).unwrap();
        }

        fn read(&self, path: &str) -> Option<Vec<u8>> {
            fs::read(self.0.join(path)).ok()
        }

        /// Packs the files as Pack.zip, and what the player sees of it, everything chosen.
        fn archive(&self, files: &[(&str, &[u8])]) -> (PathBuf, Vec<Choice>) {
            let mut w = lumen_core::savezip::Writer::new(0, 0x21);
            files.iter().for_each(|(n, d)| w.add(n, d).unwrap());
            self.write("Pack.zip", &w.finish());
            let zip = self.0.join("Pack.zip");
            let (_, plan) = scan(&zip, &self.0.join("mods"));
            let chosen = |it: Item| Choice { name: it.name, root: it.root, exists: it.exists, install: true };
            (zip, plan.items.into_iter().map(chosen).collect())
        }

        fn apply(&self, a: &(PathBuf, Vec<Choice>), mut step: impl FnMut(u64) -> bool) -> (Status, Vec<String>) {
            let mut names = Vec::new();
            let r = apply(&a.0, &self.0.join("mods"), &a.1, &mut step, &mut |n| names.push(n.into()));
            (r.map_or_else(|r| r.0, |()| Status::Ok), names)
        }
    }

    impl Drop for Temp {
        fn drop(&mut self) {
            let _ = remove_tree(&self.0);
        }
    }

    #[test]
    fn installs_replaces_and_cancels() {
        let t = Temp::new("install");
        let a = t.archive(&[("romfs/a", b"old"), ("romfs/gone", b"1")]);
        assert_eq!(t.apply(&a, |_| true), (Status::Ok, vec!["Pack".into()]));
        let a = t.archive(&[("romfs/a", &[7; 200_000])]);
        assert!(a.1[0].exists);
        let mut written = 0;
        let stop_half_way = |n| {
            written += n;
            written < 100_000
        };
        assert_eq!(t.apply(&a, stop_half_way), (Status::Cancelled, vec![]));
        assert_eq!((t.read("mods/Pack/romfs/a").unwrap(), written), (b"old".into(), 131072));
        assert!(!t.0.join("mods-staging").exists());
        assert_eq!(t.apply(&a, |_| true).0, Status::Ok);
        assert_eq!(t.read("mods/Pack/romfs/a").unwrap().len(), 200_000);
        assert!(t.read("mods/Pack/romfs/gone").is_none() && !t.0.join("mods-staging").exists());
    }

    #[test]
    fn what_appeared_since_is_not_replaced() {
        let t = Temp::new("appeared");
        let a = t.archive(&[("romfs/a", b"new")]);
        t.write("mods/Pack/mine", b"1");
        assert_eq!(t.apply(&a, |_| true), (Status::Ok, vec![]));
        assert!(t.read("mods/Pack/mine").is_some() && t.read("mods/Pack/romfs/a").is_none());
        t.archive(&[("Other/romfs/a", b"new")]);
        assert_eq!(t.apply(&a, |_| true).0, Status::Corrupt, "another archive under the same name");
    }

    #[test]
    fn an_interrupted_replacement_is_undone() {
        let t = Temp::new("interrupted");
        t.write("mods-staging/old/Lost/a", b"original");
        t.write("mods-staging/old/Done/a", b"older");
        t.write("mods/Done/a", b"published");
        assert_eq!(recover(&t.0.join("mods")), Ok(()));
        assert_eq!(t.read("mods/Lost/a").unwrap(), b"original");
        assert_eq!(t.read("mods/Done/a").unwrap(), b"published");
        assert_eq!(t.read("mods-staging/old/Done/a").unwrap(), b"older", "nothing is deleted");
        assert_eq!(recover(&t.0.join("nothing/mods")), Ok(()));
    }

    #[test]
    fn a_failed_move_puts_the_old_mod_back() {
        let t = Temp::new("move");
        t.write("mods/M/a", b"old");
        t.write("mods-staging/old/x", b""); // and no mods-staging/0: the new one cannot be moved
        let item = Item { name: "M".into(), install: true, ..Item::default() };
        let (staging, mut old_inside) = (t.0.join("mods-staging"), false);
        let r = publish(&[item], &staging, &t.0.join("mods"), &mut |_| panic!("not installed"), &mut old_inside);
        assert_eq!((r, old_inside), (Err(Refusal(Status::WriteFailed, "M".into())), false));
        assert_eq!(t.read("mods/M/a").unwrap(), b"old");
    }

    #[test]
    fn read_only_files_are_replaced() {
        let t = Temp::new("readonly");
        t.write("mods/Pack/a", b"1");
        let file = t.0.join("mods/Pack/a");
        let mut p = fs::metadata(&file).unwrap().permissions();
        p.set_readonly(true);
        fs::set_permissions(&file, p).unwrap();
        let a = t.archive(&[("romfs/a", b"new")]);
        assert_eq!(t.apply(&a, |_| true).0, Status::Ok);
        assert!(!t.0.join("mods-staging").exists() && t.read("mods/Pack/a").is_none());
    }

    #[cfg(windows)]
    #[test]
    fn paths_the_game_cannot_open_are_refused() {
        let mods = Path::new("C:\\m");
        assert!(reachable(mods, "n", &"x".repeat(252), false));
        assert!(!reachable(mods, "n", &"x".repeat(253), false));
        assert!(reachable(mods, "n", &"x".repeat(240), true) && !reachable(mods, "n", &"x".repeat(241), true));
    }

    /// Only on a real Windows: Wine makes no junctions, and there the test ends before it has tested anything.
    #[cfg(windows)]
    #[test]
    fn junctions_are_not_followed() {
        let t = Temp::new("junction");
        t.write("precious/keep", b"k");
        fs::create_dir_all(t.0.join("mods")).unwrap();
        let junction = |at: &str| {
            let mut c = std::process::Command::new("cmd");
            c.args(["/c", "mklink", "/J"]).arg(t.0.join(at)).arg(t.0.join("precious"));
            c.output().is_ok_and(|o| o.status.success()) && t.read(&format!("{at}\\keep")).is_some()
        };
        if !junction("mods\\Pack") {
            return;
        }
        assert!(is_link(&t.0.join("mods\\Pack")));
        let a = t.archive(&[("romfs/a", b"new")]);
        assert!(a.1[0].exists);
        assert_eq!(t.apply(&a, |_| true).0, Status::Ok);
        assert_eq!((t.read("precious/keep"), t.read("precious/romfs/a")), (Some(b"k".into()), None));
        assert!(junction("mods-staging"));
        assert_eq!(recover(&t.0.join("mods")), Err(write_failed(&t.0.join("mods-staging"))));
    }

    #[cfg(unix)]
    #[test]
    fn links_are_not_followed() {
        let t = Temp::new("links");
        t.write("precious/keep", b"k");
        fs::create_dir_all(t.0.join("mods")).unwrap();
        std::os::unix::fs::symlink(t.0.join("precious"), t.0.join("mods/Pack")).unwrap();
        let a = t.archive(&[("romfs/a", b"new")]);
        assert!(a.1[0].exists);
        assert_eq!(t.apply(&a, |_| true).0, Status::Ok);
        assert_eq!((t.read("precious/keep"), t.read("precious/romfs/a")), (Some(b"k".into()), None));
        std::os::unix::fs::symlink(t.0.join("precious"), t.0.join("mods-staging")).unwrap();
        assert_eq!(recover(&t.0.join("mods")), Err(write_failed(&t.0.join("mods-staging"))));
    }
}
