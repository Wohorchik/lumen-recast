//! slots/save_fs.hpp: a walk of a save folder that never follows links, and a copy that is on disk and compared before
//! it counts.

use std::fs::{self, File, OpenOptions};
use std::io::{self, ErrorKind, Read};
use std::path::{Path, PathBuf};

use lumen_core::{sha256::Sha256, zasave};

use super::{Message, Phrase, shown};
use crate::os;

const MAX_SEEN: usize = 4000;
const MAX_FILES: usize = 2000;
const MAX_TOTAL: u64 = 256 << 20;
/// Folders below the save folder.
const MAX_DEPTH: usize = 8;

/// A symbolic link or a junction. Other reparse points (OneDrive placeholders) are ordinary files. What cannot be
/// looked at counts as a link: links are refused.
pub fn is_link(p: &Path) -> bool {
    match fs::symlink_metadata(p) {
        Ok(m) => m.file_type().is_symlink(),
        Err(e) => !gone(&e),
    }
}

pub fn gone(e: &io::Error) -> bool {
    matches!(e.kind(), ErrorKind::NotFound | ErrorKind::NotADirectory)
}

pub struct Entry {
    /// '/' between parts
    pub rel: Vec<u8>,
    pub path: PathBuf,
    pub size: u64,
}

/// What other tools and the system leave next to a save.
fn service_file(name: &[u8]) -> bool {
    [&b".nx_save_meta.bin"[..], b".ds_store", b"desktop.ini", b"thumbs.db"].iter().any(|s| name.eq_ignore_ascii_case(s))
}

/// Regular files of a save folder without the service files, sorted by rel. Refused: a link inside, a folder too large
/// to be a save, and anything that cannot be read, because a list with a hole in it would pass for a whole save.
pub fn list(root: &Path) -> Result<Vec<Entry>, Message> {
    let mut out: Vec<Entry> = Vec::new();
    let (mut total, mut seen) = (0u64, 0);
    let mut folders = vec![(root.to_path_buf(), Vec::new(), 0)];
    while let Some((folder, prefix, depth)) = folders.pop() {
        let unreadable = |e: io::Error| Message::error(Phrase::UnreadableFolder, shown(&folder), &e);
        for entry in fs::read_dir(&folder).map_err(unreadable)? {
            let entry = entry.map_err(unreadable)?;
            let (name, path) = (entry.file_name(), entry.path());
            let rel = [&prefix[..], &shown(&name)].concat();
            seen += 1;
            if seen > MAX_SEEN {
                return Err(Phrase::TooManyEntries.into());
            }
            let about = |phrase| Message::about(phrase, rel.clone());
            let kind = entry.file_type().map_err(|_| about(Phrase::UnreadableFile))?;
            if cfg!(windows) && name.to_str().is_none() {
                return Err(about(Phrase::UnreadableFile)); // half a surrogate pair: rel could not name it
            }
            if kind.is_symlink() {
                return Err(about(Phrase::HasLink));
            }
            if kind.is_dir() {
                if depth == MAX_DEPTH {
                    return Err(about(Phrase::TooDeep));
                }
                folders.push((path, [&rel[..], b"/"].concat(), depth + 1));
            } else if kind.is_file() && !service_file(&shown(&name)) {
                // Asked of the file, not of the folder: Windows leaves an old size in the folder when a file was
                // changed through another hard link, and the game makes such links (runtime/fs_host.c).
                let size = fs::metadata(&path).map_err(|_| about(Phrase::UnreadableFile))?.len();
                total = total.saturating_add(size);
                if total > MAX_TOTAL || out.len() == MAX_FILES {
                    return Err(Phrase::TooLarge.into());
                }
                out.push(Entry { rel, path, size });
            }
        }
    }
    out.sort_by(|a, b| a.rel.cmp(&b.rel));
    Ok(out)
}

/// SHA-256 of a file; a file that stops reading halfway has none.
pub fn hash(p: &Path) -> io::Result<[u8; 32]> {
    let mut f = File::open(p)?;
    let mut sha = Sha256::new();
    let mut buf = vec![0; 1 << 16];
    loop {
        match f.read(&mut buf) {
            Ok(0) => return Ok(sha.finish()),
            Ok(n) => sha.update(&buf[..n]),
            Err(e) if e.kind() == ErrorKind::Interrupted => {}
            Err(e) => return Err(e),
        }
    }
}

/// Copies the bytes of one file into a new one and flushes it to disk. Only the bytes: a read-only or hidden source
/// must not leave a save the game cannot write.
pub fn copy_new(from: &Path, to: &Path) -> io::Result<u64> {
    let mut source = File::open(from)?;
    let mut target = OpenOptions::new().write(true).create_new(true).open(to)?;
    let n = io::copy(&mut source, &mut target)?;
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        target.set_permissions(fs::Permissions::from_mode(source.metadata()?.permissions().mode() | 0o200))?;
    }
    target.sync_all()?;
    Ok(n)
}

/// Copies the listed files of src into dst (created) and compares every copy by size and SHA-256.
pub fn copy(src: &Path, dst: &Path) -> Result<(), Message> {
    let files = list(src)?;
    fs::create_dir_all(dst).map_err(|_| Message::about(Phrase::FolderNotMade, shown(dst)))?;
    for f in &files {
        let to = f.path.strip_prefix(src).map(|below| dst.join(below));
        let same = to.is_ok_and(|to| {
            let _ = to.parent().map(fs::create_dir_all); // the copy fails without it
            os::reachable(&to, false)
                && copy_new(&f.path, &to).is_ok_and(|n| n == f.size)
                && hash(&f.path).is_ok_and(|a| hash(&to).is_ok_and(|b| a == b))
        });
        if !same {
            return Err(Message::about(Phrase::CopyDiffers, f.rel.clone()));
        }
    }
    Ok(())
}

/// Deletes a file, or a folder with everything in it. A link goes, what it points at stays.
pub fn remove(p: &Path) -> io::Result<()> {
    match fs::symlink_metadata(p) {
        Ok(m) if m.is_dir() => fs::remove_dir_all(p),
        Ok(_) => fs::remove_file(p).or_else(|e| fs::remove_dir(p).map_err(|_| e)), // a junction goes as a folder
        Err(e) if gone(&e) => Ok(()),
        Err(e) => Err(e),
    }
}

/// The check of a "main" file and its size; None when it cannot be read or is no file.
pub fn check_main(main: &Path) -> Option<(zasave::Check, u64)> {
    let m = fs::metadata(main).ok()?;
    if !m.is_file() || m.len() > zasave::MAX_SIZE {
        return None;
    }
    let data = fs::read(main).ok()?;
    Some((zasave::check(&data), data.len() as u64))
}

pub fn good_main(main: &Path) -> bool {
    check_main(main).is_some_and(|(c, _)| c.refusal.is_none())
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::saves::testing::Scratch;

    fn refused(root: &Path) -> Message {
        list(root).err().expect("refused")
    }

    #[test]
    fn the_list_leaves_service_files_out_and_is_sorted() {
        let t = Scratch::new();
        for name in ["b", "a/z", "a.b", "Desktop.INI", "sub/.DS_Store", ".nx_save_meta.bin", "Имя 1"] {
            t.put(&format!("s/{name}"), name);
        }
        let got: Vec<_> = list(&t.join("s")).unwrap().into_iter().map(|e| (e.rel, e.size)).collect();
        let want = [("a.b", 3), ("a/z", 3), ("b", 1), ("Имя 1", 8)];
        assert_eq!(got, want.map(|(n, size)| (n.as_bytes().to_vec(), size)));
    }

    #[test]
    fn limits() {
        let t = Scratch::new();
        t.put("deep/1/2/3/4/5/6/7/8/file", "x");
        assert_eq!(list(&t.join("deep")).unwrap().len(), 1);
        t.put("deep/1/2/3/4/5/6/7/8/9/file", "x");
        assert_eq!(refused(&t.join("deep")), Message::about(Phrase::TooDeep, "1/2/3/4/5/6/7/8/9"));

        let big = t.put("big/a", "");
        File::options().write(true).open(&big).unwrap().set_len(MAX_TOTAL).unwrap();
        assert!(list(&t.join("big")).is_ok());
        t.put("big/b", "x");
        assert_eq!(refused(&t.join("big")), Phrase::TooLarge.into());

        (0..MAX_FILES).for_each(|i| drop(t.put(&format!("many/{i}"), "")));
        assert_eq!(list(&t.join("many")).unwrap().len(), MAX_FILES);
        t.put("many/one more", "");
        assert_eq!(refused(&t.join("many")), Phrase::TooLarge.into());
        assert_eq!(refused(&t.join("none")).0[0].phrase, Phrase::UnreadableFolder);
    }

    #[cfg(unix)]
    #[test]
    fn links_are_refused_and_never_followed() {
        let t = Scratch::new();
        t.put("outside/keep", "k");
        t.put("s/sub/main", "m");
        std::os::unix::fs::symlink(t.join("outside"), t.join("s/sub/link")).unwrap();
        assert!(is_link(&t.join("s/sub/link")) && !is_link(&t.join("s/sub")) && !is_link(&t.join("none")));
        assert_eq!(refused(&t.join("s")), Message::about(Phrase::HasLink, "sub/link"));
        remove(&t.join("s")).unwrap();
        assert!(!t.join("s").exists() && t.join("outside/keep").exists());
        std::os::unix::fs::symlink(t.join("outside"), t.join("l")).unwrap();
        remove(&t.join("l")).unwrap();
        assert!(!t.join("l").is_symlink() && t.join("outside/keep").exists());
    }

    fn read_only(p: &Path, yes: bool) {
        let mut all = fs::metadata(p).unwrap().permissions();
        all.set_readonly(yes);
        fs::set_permissions(p, all).unwrap();
    }

    #[test]
    fn a_copy_is_complete_writable_and_never_over_another_file() {
        let t = Scratch::new();
        let main = t.put("s/main", vec![7; 200_000]);
        t.put("s/sub/x", "x");
        read_only(&main, true);
        copy(&t.join("s"), &t.join("d")).unwrap();
        assert_eq!(fs::read(t.join("d/main")).unwrap(), vec![7; 200_000]);
        assert!(!fs::metadata(t.join("d/main")).unwrap().permissions().readonly());
        assert_eq!(copy(&t.join("s"), &t.join("d")), Err(Message::about(Phrase::CopyDiffers, "main")));
        if cfg!(windows) {
            return read_only(&main, false); // NTFS on Windows 10 deletes a read-only file as asked, Wine and FAT do not
        }
        remove(&t.join("s")).unwrap();
        assert!(!t.join("s").exists());
    }
}
