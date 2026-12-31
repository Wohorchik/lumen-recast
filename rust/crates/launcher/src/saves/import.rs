//! slots/save_importer.hpp: finding the save in whatever the player points at (a folder, an archive, a "main" file;
//! made by this launcher, JKSV, Checkpoint, Ryujinx or yuzu) and checking it. Folder names are hints, the contents
//! decide.

use std::ffi::OsStr;
use std::fs::{self, File};
use std::io::{self, Read};
use std::path::{Path, PathBuf};
use std::time::{SystemTime, UNIX_EPOCH};

use lumen_core::{sha256, zasave::Check};

use super::tree::{Entry, check_main, copy_new, gone, good_main, hash, is_link, list, remove};
use super::{Message, Phrase, find, lower, shown};

const MAX_VISITED: usize = 20000;
/// Folders below the source.
const MAX_DEPTH: usize = 8;
/// Ours lists 2000 files at most.
const MAX_MANIFEST: u64 = 64 << 20;

/// The game this launcher runs (save_importer.hpp).
pub struct Game<'a> {
    pub title_id: &'a str,
    pub version: &'a str,
}

/// What the C++ side does for the search. After a "no" Phrase::Said is its reason.
pub trait Launcher {
    /// Unpacks an archive into a new folder (slots/zip.hpp).
    fn unpack(&mut self, zip: &Path, folder: &Path) -> bool;
    /// Keeps the words for why this main file is no good (slots/za_check.hpp).
    fn main_refused(&mut self, main: &Path);
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[repr(i32)]
pub enum Kind {
    Folder = 0,
    Zip = 1,
    LumenFolder = 2,
    LumenZip = 3,
    Jksv = 4,
    Checkpoint = 5,
    Ryujinx = 6,
    Yuzu = 7,
}

pub struct Found {
    /// The folder that holds "main".
    pub root: PathBuf,
    /// The unpacked archive or the copy of a picked file: the caller deletes it when done.
    pub temp: Option<PathBuf>,
    pub kind: Kind,
    /// Not an error: version unknown or different, several saves found.
    pub warning: Message,
    pub check: Check,
    pub size: u64,
}

/// A folder of our own that goes away with the search, whatever ends it, unless it is kept.
struct Temp(PathBuf);

impl Temp {
    fn new(parent: &Path, what: &str) -> Self {
        let now = SystemTime::now().duration_since(UNIX_EPOCH).map_or(0, |d| d.as_nanos());
        Temp(parent.join(format!("{what}-{now}")))
    }

    fn keep(mut self) -> PathBuf {
        std::mem::take(&mut self.0)
    }
}

impl Drop for Temp {
    fn drop(&mut self) {
        if !self.0.as_os_str().is_empty() {
            let _ = remove(&self.0);
        }
    }
}

// ---- manifest.json: read as plain text, because this launcher wrote it (slots.cpp export_zip_impl)

/// "key": "value" or a number in a flat JSON text; empty when absent.
fn field<'a>(json: &'a [u8], key: &str) -> &'a [u8] {
    let value = || {
        let after = &json[find(json, format!("\"{key}\"").as_bytes())?..];
        let after = &after[after.iter().position(|&c| c == b':')?..];
        let after = &after[after.iter().position(|&c| c == b'"' || c.is_ascii_digit())?..];
        match after.strip_prefix(b"\"") {
            Some(text) => Some(&text[..text.iter().position(|&c| c == b'"')?]),
            None => after.split(|c| !c.is_ascii_digit()).next(),
        }
    };
    value().unwrap_or_default()
}

/// The rest of the text after the first of `stops`, and which one it was.
fn past<'a>(text: &'a [u8], stops: &[u8]) -> Option<(u8, &'a [u8])> {
    let at = text.iter().position(|c| stops.contains(c))?;
    Some((text[at], &text[at + 1..]))
}

/// Every file under save/ must be in the manifest's "entries": [{"path": "save/main", "size": N, "sha256": "..."}],
/// once, and match; nothing in it may be missing. A manifest from before version 2 has no such list.
fn verify(json: &[u8], files: &[Entry], hash_of: impl Fn(&Entry) -> io::Result<[u8; 32]>) -> Result<(), Message> {
    let Some(at) = find(json, b"\"entries\"") else { return Ok(()) };
    let part = |text, stops| past(text, stops).ok_or(Phrase::ManifestDamaged);
    let (_, mut rest) = part(&json[at..], b"[")?;
    let mut times = vec![0; files.len()];
    while let (b'{', object) = part(rest, b"{]")? {
        (_, rest) = part(object, b"}")?;
        let object = &object[..object.len() - rest.len()]; // a key it lacks is not looked for in the next one
        let path = field(object, "path");
        let i = path.strip_prefix(b"save/").and_then(|rel| files.binary_search_by(|f| f.rel[..].cmp(rel)).ok());
        let Some(i) = i else { return Err(Message::about(Phrase::FileMissing, path)) };
        let same = files[i].size.to_string().as_bytes() == field(object, "size")
            && hash_of(&files[i]).is_ok_and(|h| sha256::hex(&h).as_bytes() == field(object, "sha256"));
        if !same {
            return Err(Message::about(Phrase::FileDiffers, path));
        }
        times[i] += 1;
    }
    // A file listed twice must not stand in for one that is not listed.
    if times.iter().all(|&n| n == 1) { Ok(()) } else { Err(Phrase::FileUnlisted.into()) }
}

/// Only the one at the top of the source counts; empty when there is none. One that cannot be read beside a save/ is an
/// error: it is most likely ours, and without it the hashes would go unchecked. Elsewhere it is some other program's.
fn manifest(source: &Path) -> Result<Vec<u8>, Message> {
    let path = source.join("manifest.json");
    let mut text = Vec::new();
    let read = match fs::metadata(&path) {
        Ok(m) if m.is_file() => File::open(&path).and_then(|f| f.take(MAX_MANIFEST + 1).read_to_end(&mut text)),
        Ok(_) => Ok(0),
        Err(e) if gone(&e) => Ok(0),
        Err(e) => Err(e),
    };
    match read {
        Ok(n) if n as u64 <= MAX_MANIFEST => Ok(text),
        _ if source.join("save").is_dir() => Err(Phrase::ManifestDamaged.into()),
        _ => Ok(Vec::new()),
    }
}

// ---- which save to take

/// A folder with a good "main".
struct Candidate {
    folder: PathBuf,
    /// Folders between it and the source.
    depth: usize,
    /// The game's title id is in its path.
    title: bool,
    time: Option<SystemTime>,
    check: Check,
    size: u64,
}

fn name(p: &Path) -> &OsStr {
    p.file_name().unwrap_or_default()
}

/// Ryujinx keeps the committed save in <id>/0 and a working copy in <id>/1: the working copy goes when the committed
/// one is there. Only Ryujinx keeps 0 and 1 this way; a JKSV or hand-made backup with such folders is not guessed at.
fn drop_working_copies(found: &mut Vec<Candidate>) {
    for i in (0..found.len()).rev() {
        let folder = &found[i].folder;
        if name(folder) != "1" || find(&lower(folder), b"/bis/user/save").is_none() {
            continue;
        }
        let committed = folder.with_file_name("0");
        if found.iter().any(|c| c.folder == committed) {
            found.remove(i);
        }
    }
}

/// A Lumen profile keeps earlier and half-made saves beside save/: the game's save-backup, the launcher's backups and
/// the save-tx work, new (also work-<n>, new-<n>) and old folders. When that profile's save/ holds a save, none of them
/// is taken, whatever its date (a restored save keeps the old date of its source). save-tx/ready-<n> stays: it is a
/// finished commit.
fn drop_earlier_saves(found: &mut Vec<Candidate>, source: &Path) {
    fn profile_of(folder: &Path) -> Option<&Path> {
        let (own, above) = (shown(name(folder)), folder.parent()?);
        let half_made = |n: &[u8]| n == b"work" || n.starts_with(b"work-") || n == b"new" || n.starts_with(b"new-");
        if name(above) == "save-tx" && (half_made(&own) || own == b"old") {
            return above.parent();
        }
        (own == b"save-backup" || own == b"backups").then_some(above)
    }
    for i in (0..found.len()).rev() {
        let below = found[i].folder.ancestors().take_while(|a| *a != source);
        let mut profiles = below.filter_map(profile_of).map(|p| p.join("save"));
        if profiles.any(|save| found.iter().any(|c| c.folder.parent() == Some(&save))) {
            found.remove(i);
        }
    }
}

/// The best first: under a folder with the game's title id, then the least deep, then the newest, then by name.
fn rank(found: &mut [Candidate]) {
    fn parts(p: &Path) -> Vec<Vec<u16>> {
        #[cfg(windows)]
        let units = |s: &OsStr| std::os::windows::ffi::OsStrExt::encode_wide(s).collect();
        #[cfg(not(windows))]
        let units = |s: &OsStr| shown(s).into_iter().map(u16::from).collect();
        p.components().map(|c| units(c.as_os_str())).collect()
    }
    found.sort_by(|a, b| {
        (b.title.cmp(&a.title))
            .then(a.depth.cmp(&b.depth))
            .then(b.time.cmp(&a.time))
            .then_with(|| parts(&a.folder).cmp(&parts(&b.folder)))
    });
}

fn kind_of(source: &Path, root: &Path, zip: bool, lumen: bool) -> Kind {
    let paths = [lower(source), lower(root)].join(&b'|');
    let has = |hint: &str| find(&paths, hint.as_bytes()).is_some();
    match () {
        () if lumen => {
            if zip {
                Kind::LumenZip
            } else {
                Kind::LumenFolder
            }
        }
        () if has("/bis/user/save") => Kind::Ryujinx,
        () if has("/nand/user/save") => Kind::Yuzu,
        () if has("checkpoint") => Kind::Checkpoint,
        () if has("jksv") => Kind::Jksv,
        () => {
            if zip {
                Kind::Zip
            } else {
                Kind::Folder
            }
        }
    }
}

// ---- the search on disk

struct Search<'a> {
    launcher: &'a mut dyn Launcher,
    title: Vec<u8>,
    found: Vec<Candidate>,
    /// The last main that was no good; its reason is told when nothing better turns up.
    refused: bool,
}

impl Search<'_> {
    fn consider(&mut self, folder: &Path, depth: usize) {
        let main = folder.join("main");
        if !main.is_file() || is_link(&main) {
            return;
        }
        match check_main(&main) {
            Some((check, size)) if check.refusal.is_none() => self.found.push(Candidate {
                folder: folder.into(),
                depth,
                title: find(&lower(folder), &self.title).is_some(),
                time: fs::metadata(&main).and_then(|m| m.modified()).ok(),
                check,
                size,
            }),
            _ => {
                self.launcher.main_refused(&main);
                self.refused = true;
            }
        }
    }

    /// The source and every folder in it; links are never followed. A folder that cannot be read has no save to take.
    fn walk(&mut self, source: &Path) -> Result<(), Message> {
        self.consider(source, 0);
        let mut visited = 0;
        let mut folders = vec![(source.to_path_buf(), 0)];
        while let Some((folder, depth)) = folders.pop() {
            for entry in fs::read_dir(&folder).into_iter().flatten().map_while(Result::ok) {
                visited += 1;
                if visited > MAX_VISITED {
                    return Err(Phrase::SourceTooLarge.into());
                }
                if entry.file_type().is_ok_and(|t| t.is_dir()) {
                    self.consider(&entry.path(), depth + 1);
                    if depth + 1 < MAX_DEPTH {
                        folders.push((entry.path(), depth + 1));
                    }
                }
            }
        }
        Ok(())
    }
}

/// One picked file: that file, and the game's "backup" next to it. Nothing else from its folder.
fn take_file(main: &Path, folder: &Path) -> io::Result<()> {
    fs::create_dir_all(folder)?;
    if is_link(main) {
        return Err(io::ErrorKind::InvalidInput.into());
    }
    copy_new(main, &folder.join("main"))?;
    let (second, copy) = (main.with_file_name("backup"), folder.join("backup"));
    if !is_link(&second) && good_main(&second) && !(copy_new(&second, &copy).is_ok() && good_main(&copy)) {
        remove(&copy)?; // half a backup is worse than none
    }
    Ok(())
}

pub fn resolve(source: &Path, temps: &Path, game: &Game, launcher: &mut dyn Launcher) -> Result<Found, Message> {
    let mut temp = None;
    let mut zip = false;
    if source.is_file() {
        // The leading dot keeps a file named just ".zip" out, which has no extension.
        let extension = source.extension().map(|e| shown(e).to_ascii_lowercase()).unwrap_or_default();
        if extension == b"zip" || extension == b"lumensave" {
            zip = true;
            let t = temp.insert(Temp::new(temps, "unzip"));
            if !launcher.unpack(source, &t.0) {
                return Err(Message::from(Phrase::NotUnpacked).then(Phrase::Said));
            }
        } else if name(source) == "main" {
            let t = temp.insert(Temp::new(temps, "file"));
            take_file(source, &t.0).map_err(|_| Phrase::MainNotRead)?;
        } else {
            return Err(Phrase::WrongKind.into());
        }
    } else if !source.is_dir() {
        return Err(Phrase::NotFound.into());
    }
    let scan = temp.as_ref().map_or(source, |t| &t.0).to_path_buf();
    let manifest = manifest(&scan)?;
    let lumen = field(&manifest, "format") == b"LumenSave";

    let title = game.title_id.to_ascii_lowercase().into_bytes();
    let mut search = Search { launcher, title, found: Vec::new(), refused: false };
    if !lumen {
        search.walk(&scan)?;
    } else if !is_link(&scan.join("save")) {
        search.consider(&scan.join("save"), 1); // only what the manifest lists (save/) may be imported
    }
    let Search { mut found, refused, .. } = search;
    drop_working_copies(&mut found);
    drop_earlier_saves(&mut found, &scan);
    rank(&mut found);
    let several = found.len();
    let Some(best) = found.into_iter().next() else {
        return Err(if refused {
            Message::from(Phrase::MainRefused).then(Phrase::Said)
        } else {
            Phrase::NoMain.into()
        });
    };
    // The whole folder is copied: one that has links or is clearly not a save folder is refused.
    let files = list(&best.folder).map_err(|why| why.then(Phrase::PickSaveFolder))?;

    let mut warning = Message::default();
    let mut warn = |m: Message| warning.0.extend(m.0);
    if !best.check.known_size {
        warn(Phrase::UnknownSize.into());
    }
    // A number that would be negative in the C++ header's long long is none either.
    if best.check.revision.is_none_or(|r| i64::try_from(r).is_err()) {
        warn(Phrase::NoRevision.into());
    }
    if several > 1 {
        let below = best.folder.strip_prefix(&scan).unwrap_or(&best.folder);
        let below: Vec<_> = below.components().map(|c| shown(c.as_os_str())).collect();
        warn(Message::about(Phrase::SeveralFound, several.to_string()));
        warn(Message::about(Phrase::TakenOne, if below.is_empty() { b".".to_vec() } else { below.join(&b'/') }));
    }
    if lumen {
        verify(&manifest, &files, |f| hash(&f.path))?;
        let (title, version, format) =
            (field(&manifest, "title_id"), field(&manifest, "game_version"), field(&manifest, "version"));
        if !title.is_empty() && title != game.title_id.as_bytes() {
            return Err(Message::about(Phrase::OtherGame, title));
        }
        if version != game.version.as_bytes() {
            warn(Message::about(Phrase::OtherVersion, version));
        }
        if !matches!(format, b"" | b"1" | b"2") {
            warn(Message::about(Phrase::NewerFormat, format));
        }
    } else {
        warn(Phrase::VersionUnknown.into());
    }
    Ok(Found {
        kind: kind_of(source, &best.folder, zip, lumen),
        root: best.folder,
        temp: temp.map(Temp::keep),
        warning,
        check: best.check,
        size: best.size,
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::saves::testing::Scratch;
    use lumen_core::zasave::made_up_save;

    const GAME: Game = Game { title_id: "0100F43008C44000", version: "2.0.2" };

    fn entry(rel: &str, size: u64) -> Entry {
        Entry { rel: rel.into(), path: rel.into(), size }
    }

    fn candidate(folder: &str, depth: usize, title: bool, time: u64) -> Candidate {
        Candidate {
            folder: folder.into(),
            depth,
            title,
            time: Some(UNIX_EPOCH + std::time::Duration::from_secs(time)),
            check: lumen_core::zasave::check(&[]),
            size: 0,
        }
    }

    fn folders(found: &[Candidate]) -> Vec<&str> {
        found.iter().map(|c| c.folder.to_str().unwrap()).collect()
    }

    #[test]
    fn fields() {
        let json = br#"{"format" : "LumenSave", "n": 12, "last": 7"#;
        assert_eq!(field(json, "format"), b"LumenSave");
        assert_eq!(field(json, "n"), b"12");
        assert_eq!(field(json, "last"), b"7");
        assert_eq!(field(json, "none"), b"");
        assert_eq!(field(br#"{"cut": "off"#, "cut"), b"");
    }

    #[test]
    fn a_manifest_must_list_every_file_once() {
        let files = [entry("a", 1), entry("main", 2)];
        let hash = |e: &Entry| Ok([e.size as u8; 32]);
        let line = |path: &str, size: u64, h: u8| {
            format!(r#"{{"path": "{path}", "size": {size}, "sha256": "{}"}}"#, sha256::hex(&[h; 32]))
        };
        let of = |lines: &[String]| verify(format!("\"entries\": [{}]", lines.join(",")).as_bytes(), &files, hash);
        let (a, main) = (line("save/a", 1, 1), line("save/main", 2, 2));
        assert_eq!(of(&[a.clone(), main.clone()]), Ok(()));
        assert_eq!(of(std::slice::from_ref(&a)), Err(Phrase::FileUnlisted.into()));
        assert_eq!(of(&[main.clone(), main.clone()]), Err(Phrase::FileUnlisted.into()), "twice is not two files");
        let differs = Err(Message::about(Phrase::FileDiffers, "save/main"));
        assert_eq!(of(&[a.clone(), line("save/main", 3, 2)]), differs);
        assert_eq!(of(&[a.clone(), line("save/main", 2, 3)]), differs);
        assert_eq!(of(&[a, line("main", 2, 2)]), Err(Message::about(Phrase::FileMissing, "main")));
        assert_eq!(verify(b"no list", &files, hash), Ok(()));
        let one_short = format!("\"entries\": [{{}}, {}]", line("save/main", 2, 2));
        assert_eq!(verify(one_short.as_bytes(), &files, hash), Err(Message::about(Phrase::FileMissing, "")));
        for damaged in ["\"entries\"", "\"entries\": [", "\"entries\": [{\"path\": \"save/main\""] {
            assert_eq!(verify(damaged.as_bytes(), &files, hash), Err(Phrase::ManifestDamaged.into()), "{damaged}");
        }
        assert!(verify(b"\"entries\": []", &[], hash).is_ok());
        assert!(
            verify(format!("\"entries\": [{main}]").as_bytes(), &files[1..], |_| Err(io::ErrorKind::Other.into()))
                .is_err()
        );
    }

    #[test]
    fn the_best_candidate_comes_first() {
        let mut all = [
            candidate("s/b", 1, false, 9),
            candidate("s/a", 1, false, 9),
            candidate("s/c", 1, false, 10),
            candidate("s/x/y", 2, true, 1),
            candidate("s", 0, false, 1),
        ];
        rank(&mut all);
        assert_eq!(folders(&all), ["s/x/y", "s", "s/c", "s/a", "s/b"]);
    }

    #[test]
    fn working_copies_go_only_in_ryujinx() {
        let left = |root: &str| {
            let mut found: Vec<_> =
                ["7/0", "7/1", "8/1"].iter().map(|f| candidate(&format!("{root}/{f}"), 2, false, 0)).collect();
            drop_working_copies(&mut found);
            found.len()
        };
        assert_eq!((left("r/bis/user/save"), left("R/BIS/User/Save"), left("jksv")), (2, 2, 3));
    }

    #[test]
    fn earlier_saves_go_when_the_profile_has_a_current_one() {
        let earlier = [
            "p/save-backup/x",
            "p/backups/s/save/u",
            "p/save-tx/work",
            "p/save-tx/work-2",
            "p/save-tx/new",
            "p/save-tx/new-2",
            "p/save-tx/old",
        ];
        let of = |folders: &[&str]| folders.iter().map(|f| candidate(f, 2, false, 0)).collect::<Vec<_>>();
        let stay = ["p/save-tx/ready-1", "p/save-tx/older", "p/save/u", "q/save-backup/x"];
        let mut found = of(&[&earlier[..], &stay].concat());
        drop_earlier_saves(&mut found, Path::new(""));
        assert_eq!(folders(&found), stay);
        let mut found = of(&earlier);
        drop_earlier_saves(&mut found, Path::new(""));
        assert_eq!(folders(&found), earlier, "nothing better is there");
        let mut found = of(&["p/save-backup/save/u", "p/save-backup/x"]);
        drop_earlier_saves(&mut found, Path::new("p/save-backup"));
        assert_eq!(found.len(), 2, "names above the source say nothing");
    }

    #[test]
    fn kinds() {
        let of = |s: &str, zip| kind_of(Path::new(s), Path::new("x"), zip, false);
        assert_eq!(of("a/bis/user/save/7", false), Kind::Ryujinx);
        assert_eq!(of("a/nand/user/save/7", true), Kind::Yuzu);
        assert_eq!(of("a/Checkpoint/jksv", false), Kind::Checkpoint);
        assert_eq!(of("a/JKSV", false), Kind::Jksv);
        assert_eq!((of("a", false), of("a", true)), (Kind::Folder, Kind::Zip));
        assert_eq!(kind_of(Path::new("jksv"), Path::new("x"), true, true), Kind::LumenZip);
    }

    /// Unpacks nothing but a file called main.
    #[derive(Default)]
    struct Fake {
        unpacks: bool,
        refused: Vec<PathBuf>,
    }
    impl Launcher for Fake {
        fn unpack(&mut self, _: &Path, folder: &Path) -> bool {
            fs::create_dir_all(folder).unwrap();
            fs::write(folder.join("main"), made_up_save(2)).unwrap();
            self.unpacks
        }
        fn main_refused(&mut self, main: &Path) {
            assert!(main.exists());
            self.refused.push(main.into());
        }
    }

    #[test]
    fn a_picked_file_and_an_archive_leave_nothing_unless_they_are_taken() {
        let t = Scratch::new();
        let temps = t.join("temps");
        let nothing_left = || fs::read_dir(&temps).is_ok_and(|mut d| d.next().is_none());
        t.put("s/main", made_up_save(2));
        t.put("s/backup", "no save");
        t.put("s/holiday.jpg", "j");
        let zip = t.put("a.ZIP", "");
        fs::create_dir_all(&temps).unwrap();

        let found = resolve(&t.join("s/main"), &temps, &GAME, &mut Fake::default()).unwrap();
        let temp = found.temp.unwrap();
        assert_eq!(found.root, temp);
        assert_eq!(list(&temp).unwrap().len(), 1, "a damaged backup and other files stay behind");
        fs::remove_dir_all(temp).unwrap();

        let refused = |source: &Path, fake: &mut Fake| {
            let m = resolve(source, &temps, &GAME, fake).err().unwrap();
            m.0.iter().map(|p| p.phrase).collect::<Vec<_>>()
        };
        assert_eq!(refused(&zip, &mut Fake::default()), [Phrase::NotUnpacked, Phrase::Said]);
        assert!(nothing_left());
        let mut fake = Fake::default();
        assert_eq!(refused(&t.put("bad/main", "bad"), &mut fake), [Phrase::MainRefused, Phrase::Said]);
        assert!(fake.refused[0].starts_with(&temps) && nothing_left());
        assert_eq!(refused(&t.put("x.txt", ""), &mut fake), [Phrase::WrongKind]);
        assert_eq!(refused(&t.join("none"), &mut fake), [Phrase::NotFound]);
        assert_eq!(refused(&temps, &mut fake), [Phrase::NoMain]);
        let found = resolve(&zip, &temps, &GAME, &mut Fake { unpacks: true, ..Fake::default() }).unwrap();
        assert_eq!((found.kind, found.check.revision), (Kind::Zip, Some(2)));
    }

    #[test]
    fn a_manifest_that_cannot_be_read_is_not_overlooked() {
        let t = Scratch::new();
        let big = t.put("s/manifest.json", "{\"format\": \"LumenSave\"}");
        t.put("s/main", made_up_save(2));
        assert_eq!(manifest(&t.join("s")).unwrap().len(), 23);
        File::options().write(true).open(big).unwrap().set_len(MAX_MANIFEST + 1).unwrap();
        assert_eq!(manifest(&t.join("s")), Ok(Vec::new())); // no save/ beside it: another program's
        t.put("s/save/main", made_up_save(2));
        assert_eq!(manifest(&t.join("s")), Err(Phrase::ManifestDamaged.into()));
        assert_eq!(manifest(&t.join("none")), Ok(Vec::new()));
        fs::create_dir_all(t.join("d/manifest.json")).unwrap();
        assert_eq!(manifest(&t.join("d")), Ok(Vec::new()));
    }
}
