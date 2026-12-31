//! slots/save_tx.hpp: replacing <profile>/save/<uid> so that a crash at any point leaves the old save or the new one,
//! never neither. A journal is on disk before every step that cannot be repeated; `recover` reads it.
//!
//! The steps of an install, with what the journal says meanwhile:
//!   (no journal) backup of the current save, compared; an account uid in a scratch folder when the slot has none
//!   staging      the uid moves in; save/.import-<token> gets the new save
//!   swapping     save/<uid> moves to save/.old-<token>; .import-<token> moves to save/<uid>; .old-<token> is deleted

use std::fs::{self, File};
use std::io::{self, ErrorKind, Read, Write};
use std::path::{Path, PathBuf};
use std::time::Duration;

use super::tree::{copy, gone, good_main, is_link, remove};
use super::{Message, Phrase, shown};
use crate::os;

/// The slot's account uid stays with the launcher (slots/slots.cpp create_account_uid and save_dir_name).
pub trait Account {
    /// Writes a new account.uid into the folder, which it makes. False: Phrase::Said tells why.
    fn create(&mut self, folder: &Path) -> bool;
    /// The save folder's name after the folder's account.uid; empty when that is missing or damaged.
    fn name(&mut self, folder: &Path) -> String;
}

#[derive(Debug, Clone, PartialEq, Eq)]
struct Journal {
    swapping: bool,
    uid: String,
    token: String,
    /// The slot had no account.uid before this install.
    new_uid: bool,
}

/// Names from the journal become parts of paths, so nothing else gets through: not a separator, a drive, a "..".
fn plain_token(s: &str) -> bool {
    !s.is_empty() && s.bytes().all(|c| c.is_ascii_alphanumeric() || c == b'-' || c == b'_')
}

fn plain_uid(s: &str) -> bool {
    s.len() == 32 && s.bytes().all(|c| c.is_ascii_hexdigit())
}

impl Journal {
    const HEAD: &str = "lumen-save-import 1";
    /// Ours has about 150 bytes.
    const MAX: u64 = 1 << 16;

    fn path(profile: &Path) -> PathBuf {
        profile.join("save-import.journal")
    }

    fn text(&self) -> String {
        let (state, new_uid) = (if self.swapping { "swapping" } else { "staging" }, self.new_uid as u8);
        format!("{}\nnew_uid={new_uid}\nstate={state}\ntoken={}\nuid={}\n", Self::HEAD, self.token, self.uid)
    }

    /// None: not a journal this program can have written. Of a key twice, the last counts; unknown keys do not.
    fn parse(text: &[u8]) -> Option<Journal> {
        let mut lines = std::str::from_utf8(text).ok()?.split('\n');
        if lines.next() != Some(Self::HEAD) {
            return None;
        }
        let (mut state, mut uid, mut token, mut new_uid) = ("", "", "", "");
        for (key, value) in lines.filter_map(|l| l.split_once('=')) {
            match key {
                "state" => state = value,
                "uid" => uid = value,
                "token" => token = value,
                "new_uid" => new_uid = value,
                _ => {}
            }
        }
        let known = plain_uid(uid) && plain_token(token) && matches!(state, "staging" | "swapping");
        known.then(|| Journal {
            swapping: state == "swapping",
            uid: uid.into(),
            token: token.into(),
            new_uid: new_uid == "1",
        })
    }

    /// Temp file, flush, then one rename over the old journal.
    fn write(&self, profile: &Path) -> io::Result<()> {
        let tmp = profile.join("save-import.journal.tmp");
        let mut f = File::create(&tmp)?;
        f.write_all(self.text().as_bytes())?;
        f.sync_all()?;
        drop(f);
        patiently(|| os::replace(&tmp, &Self::path(profile)))
    }

    /// None: there is no journal.
    fn read(profile: &Path) -> io::Result<Option<Vec<u8>>> {
        let mut text = Vec::new();
        match File::open(Self::path(profile)) {
            Ok(f) => f.take(Self::MAX).read_to_end(&mut text).map(|_| Some(text)),
            Err(e) if gone(&e) => Ok(None),
            Err(e) => Err(e),
        }
    }

    fn target(&self, profile: &Path) -> PathBuf {
        profile.join("save").join(&self.uid)
    }
    fn staging(&self, profile: &Path) -> PathBuf {
        profile.join("save").join(format!(".import-{}", self.token))
    }
    fn old(&self, profile: &Path) -> PathBuf {
        profile.join("save").join(format!(".old-{}", self.token))
    }
}

/// A new account uid waits here until the journal names it.
fn uid_scratch(profile: &Path, token: &str) -> PathBuf {
    profile.join(format!(".uid-{token}"))
}

/// Antivirus and indexers hold new files open for a moment: a few tries.
fn patiently(mut step: impl FnMut() -> io::Result<()>) -> io::Result<()> {
    for _ in 1..20 {
        match step() {
            Err(e) if !gone(&e) && e.kind() != ErrorKind::CrossesDevices => {
                std::thread::sleep(Duration::from_millis(50))
            }
            done => return done,
        }
    }
    step()
}

fn move_dir(from: &Path, to: &Path) -> io::Result<()> {
    patiently(|| os::replace(from, to))
}

/// Moves a save out of the way. The launcher's folder may be on another drive than a profile it only knows of, and no
/// folder is renamed across drives: then it is copied, compared, and only after that deleted here.
fn move_away(save: &Path, to: &Path) -> io::Result<()> {
    let _ = to.parent().map(fs::create_dir_all); // the move fails without it
    move_dir(save, to).or_else(|e| {
        let other_drive = e.kind() == ErrorKind::CrossesDevices && place(to)? == Place::Absent;
        if other_drive && copy(save, to).is_ok() { remove(save) } else { Err(e) }
    })
}

/// What is at a path of the swap.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum Place {
    Absent,
    /// A folder without anything in it: the game makes one when it starts without a save.
    Empty,
    Full,
}

/// An error is no answer: taken for "absent" it could cost a save.
fn place(p: &Path) -> io::Result<Place> {
    match fs::metadata(p) {
        Ok(m) if m.is_dir() => match fs::read_dir(p)?.next() {
            None => Ok(Place::Empty),
            Some(first) => first.map(|_| Place::Full),
        },
        Ok(_) => Ok(Place::Full),
        Err(e) if gone(&e) => Ok(Place::Absent),
        Err(e) => Err(e),
    }
}

/// What an interrupted install needs.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum Way {
    /// Nothing was swapped, or nothing is known of an old save.
    Nothing,
    /// The new save is in place and there was no old one, or only the journal was left to delete.
    Finished,
    /// The new save never moved in: the old one goes back.
    Restore,
    /// The same, but the game has run since and saved: both are kept, the old one in the rescue folder.
    Rescue,
    /// The new save moved in. A good one stays and the old one, which the verified backup holds too, is deleted; else
    /// the old one goes back.
    Judge,
}

fn way(swapping: bool, old: Place, staging: Place, target: Place) -> Way {
    use Place::*;
    match (swapping, old, staging, target) {
        (true, Absent, Absent, Full) => Way::Finished,
        (_, Absent, _, _) => Way::Nothing,
        // Only a swap makes .old-<token>. A drive that lost the journal's last change (power cut, FAT) says otherwise.
        (false, _, _, Full) => Way::Nothing,
        (false, _, _, _) => Way::Restore,
        (true, _, Absent, Absent) => Way::Restore,
        (true, _, Absent, _) => Way::Judge,
        (true, _, _, Full) => Way::Rescue,
        (true, _, _, _) => Way::Restore,
    }
}

/// A finished commit of the game waits in save-tx/ready-<n>; unknown counts as yes.
fn commit_waiting(profile: &Path) -> bool {
    let tx = profile.join("save-tx");
    if fs::metadata(&tx).map_or_else(|e| gone(&e), |m| !m.is_dir()) {
        return false;
    }
    let ready = |e: fs::DirEntry| shown(e.file_name()).starts_with(b"ready-");
    fs::read_dir(tx).map_or(true, |mut dir| dir.any(|e| e.map_or(true, ready)))
}

/// Finishes or rolls back an interrupted install. The message says what was done, empty when there was nothing to do.
/// A save that cannot be placed is moved to rescue_dir, never deleted. An error leaves the journal for the next try.
pub fn recover(profile: &Path, rescue_dir: &Path, account: &mut dyn Account) -> Result<Message, Message> {
    let journal = Journal::path(profile);
    let damaged = || Message::about(Phrase::JournalDamaged, shown(&journal));
    let Some(text) = Journal::read(profile).map_err(|_| damaged())? else { return Ok(Message::default()) };
    // Names are rebuilt from the profile, never taken as paths from the file.
    let j = Journal::parse(&text).ok_or_else(damaged)?;
    let (target, staging, old) = (j.target(profile), j.staging(profile), j.old(profile));

    let not_restored = |e: io::Error| Message::error(Phrase::PreviousNotRestored, shown(&old), &e);
    let rescue = rescue_dir.join(&j.uid);
    let at = |p: &Path| place(p).map_err(not_restored);
    let (said, installed) = match way(j.swapping, at(&old)?, at(&staging)?, at(&target)?) {
        Way::Nothing => (Phrase::NothingChanged.into(), false),
        Way::Finished => (Phrase::Finished.into(), true),
        Way::Restore => {
            let _ = fs::remove_dir(&target); // only an empty one goes
            move_dir(&old, &target).map_err(not_restored)?;
            (Phrase::PreviousRestored.into(), false)
        }
        Way::Rescue => {
            move_away(&old, &rescue).map_err(|e| Message::error(Phrase::PreviousNotRescued, "", &e))?;
            (Message::about(Phrase::GameSavedSince, shown(rescue_dir)), true)
        }
        Way::Judge if good_main(&target.join("main")) => {
            let _ = remove(&old);
            (Phrase::Finished.into(), true)
        }
        Way::Judge => {
            let back = move_away(&target, &rescue).and_then(|()| move_dir(&old, &target));
            back.map_err(|e| Message::error(Phrase::NotRolledBack, "", &e))?;
            (Phrase::PreviousRestored.into(), true)
        }
    };
    let _ = remove(&staging);
    let _ = remove(&uid_scratch(profile, &j.token));
    let no_save = || place(&target).is_ok_and(|p| p != Place::Full);
    if !installed && j.new_uid && no_save() && account.name(profile) == j.uid && !commit_waiting(profile) {
        let _ = fs::remove_dir(&target);
        let _ = fs::remove_file(profile.join("account.uid"));
    }
    patiently(|| remove(&journal)).map_err(|_| Message::about(Phrase::JournalNotDeleted, shown(&journal)))?;
    Ok(said)
}

pub struct Install<'a> {
    pub profile: &'a Path,
    /// The new save's folder.
    pub source: &'a Path,
    pub backup_dir: &'a Path,
    /// Makes the temporary names unique.
    pub token: &'a str,
    /// Tests only: stop right after a step, leaving the disk as a crash there would. 1 journal, 2 staging copy, 3 old
    /// save moved aside, 4 new save moved in; 0 never.
    pub crash_after: i32,
}

impl Install<'_> {
    pub fn run(&self, account: &mut dyn Account) -> Result<(), Message> {
        let (journal, backed_up) = self.prepare(account)?;
        self.replace(journal, backed_up).map_err(|m| {
            if m.0[0].phrase == Phrase::Crash {
                return m;
            }
            let more = recover(self.profile, &self.backup_dir.join("rescue"), account).unwrap_or_else(|e| e);
            if more.0.is_empty() { m } else { m.then(Phrase::And).then(more) }
        })
    }

    /// Everything up to the first journal: nothing in the slot changes. Also tells whether there was a save to back up.
    fn prepare(&self, account: &mut dyn Account) -> Result<(Journal, bool), Message> {
        let profile = self.profile;
        if !matches!(Journal::path(profile).try_exists(), Ok(false)) {
            return Err(Phrase::UnfinishedImport.into());
        }
        if !plain_token(self.token) {
            return Err(Phrase::JournalNotWritten.into()); // recover would refuse it
        }
        let mut uid = account.name(profile);
        let new_uid = uid.is_empty();
        if new_uid && !matches!(profile.join("account.uid").try_exists(), Ok(false)) {
            return Err(Phrase::UidDamaged.into());
        }
        let root = profile.join("save");
        fs::create_dir_all(&root).map_err(|_| Message::about(Phrase::FolderNotMade, shown(&root)))?;
        if is_link(&root) || (!new_uid && is_link(&root.join(&uid))) {
            return Err(Phrase::SlotIsLink.into());
        }

        // Backup of the current save, compared with it, before anything in the slot changes.
        let mut backed_up = false;
        if !new_uid {
            let current = root.join(&uid);
            let failed = |why| Message::from(Phrase::BackupFailed).then(why);
            let here =
                place(&current).map_err(|e| failed(Message::error(Phrase::UnreadableFolder, shown(&current), &e)))?;
            if here == Place::Full {
                copy(&current, &self.backup_dir.join("save").join(&uid)).map_err(failed)?;
                backed_up = true;
            }
        } else {
            // create writes the file itself; the journal must name the uid first, so it is made in a scratch folder.
            let scratch = uid_scratch(profile, self.token);
            if !account.create(&scratch) {
                return Err(Phrase::Said.into());
            }
            uid = account.name(&scratch);
        }
        if !plain_uid(&uid) {
            return Err(Phrase::UidNotMade.into());
        }
        let journal = Journal { swapping: false, uid, token: self.token.into(), new_uid };
        journal.write(profile).map_err(|_| Phrase::JournalNotWritten)?;
        Ok((journal, backed_up))
    }

    /// The steps the journal announces. The caller rolls back what fails, except a crash asked for.
    fn replace(&self, mut journal: Journal, backed_up: bool) -> Result<(), Message> {
        let profile = self.profile;
        let crash = |step: i32| {
            if self.crash_after == step { Err(Message::about(Phrase::Crash, step.to_string())) } else { Ok(()) }
        };
        if journal.new_uid {
            let scratch = uid_scratch(profile, self.token);
            let moved = move_dir(&scratch.join("account.uid"), &profile.join("account.uid"));
            let _ = fs::remove_dir(&scratch);
            moved.map_err(|_| Phrase::UidNotMade)?;
        }
        crash(1)?;

        let (target, staging, old) = (journal.target(profile), journal.staging(profile), journal.old(profile));
        copy(self.source, &staging).map_err(|why| Message::from(Phrase::NotStaged).then(why))?;
        if !good_main(&staging.join("main")) {
            return Err(Phrase::StagedRefused.into());
        }
        crash(2)?;

        journal.swapping = true;
        journal.write(profile).map_err(|_| Phrase::JournalNotWritten)?;
        let not_moved = |e: io::Error| Message::error(Phrase::CurrentNotMoved, "", &e);
        if place(&target).map_err(not_moved)? != Place::Absent {
            move_dir(&target, &old).map_err(not_moved)?;
        }
        crash(3)?;
        move_dir(&staging, &target).map_err(|e| Message::error(Phrase::NewNotPlaced, "", &e))?;
        crash(4)?;

        // The verified backup keeps the old save. Without one the folder was empty, and only an empty one may go.
        let _ = if backed_up { remove(&old) } else { fs::remove_dir(&old) };
        let _ = patiently(|| remove(&Journal::path(profile))); // recover finishes it when this fails
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::saves::testing::Scratch;
    use lumen_core::zasave::made_up_save;

    const UID: &str = "00112233445566778899aabbccddeeff";

    /// account.uid holds the name itself.
    struct Names;
    impl Account for Names {
        fn create(&mut self, folder: &Path) -> bool {
            fs::create_dir_all(folder).and_then(|()| fs::write(folder.join("account.uid"), UID)).is_ok()
        }
        fn name(&mut self, folder: &Path) -> String {
            fs::read_to_string(folder.join("account.uid")).unwrap_or_default()
        }
    }

    fn journal(swapping: bool, new_uid: bool) -> Journal {
        Journal { swapping, uid: UID.into(), token: "20260101-000000-0a1b2c3d".into(), new_uid }
    }

    #[test]
    fn a_journal_reads_back_and_nothing_else_does() {
        for (swapping, new_uid) in [(false, false), (false, true), (true, false), (true, true)] {
            let j = journal(swapping, new_uid);
            assert_eq!(Journal::parse(j.text().as_bytes()), Some(j));
        }
        let good = journal(true, false).text();
        assert_eq!(good.lines().next(), Some("lumen-save-import 1"));
        // Cut anywhere before its last line break it is refused, never half believed.
        for n in 0..good.len() - 1 {
            assert_eq!(Journal::parse(&good.as_bytes()[..n]), None, "cut to {n}");
        }
        for (from, to) in [
            ("import 1", "import 2"),
            ("swapping", "swap"),
            ("2026", "../2026"),
            ("2026", "c:2026"),
            ("2026", "а2026"),
            ("0011", "..\\0011"),
            ("0011", "001"),
            ("token=", "tokens="),
        ] {
            assert_eq!(Journal::parse(good.replacen(from, to, 1).as_bytes()), None, "{from} -> {to}");
        }
    }

    #[test]
    fn every_place_has_a_way_that_loses_nothing() {
        use Place::*;
        for swapping in [false, true] {
            for old in [Absent, Empty, Full] {
                for staging in [Absent, Empty, Full] {
                    for target in [Absent, Empty, Full] {
                        let w = way(swapping, old, staging, target);
                        let case = (swapping, old, staging, target);
                        assert!(w != Way::Restore || target != Full, "{case:?} would put one save over another");
                        assert!(w != Way::Judge || (swapping && target != Absent), "{case:?} has nothing to judge");
                        if old == Full && target != Full {
                            assert!(matches!(w, Way::Restore | Way::Judge), "{case:?} forgets the old save");
                        }
                        if old == Absent {
                            assert!(matches!(w, Way::Nothing | Way::Finished), "{case:?} looks for an old save");
                        }
                    }
                }
            }
        }
    }

    fn install(t: &Scratch, crash_after: i32) -> Result<(), Message> {
        let (profile, source, backup_dir) = (&t.join("p"), &t.join("new"), &t.join("backup"));
        Install { profile, source, backup_dir, token: "t1", crash_after }.run(&mut Names)
    }

    fn main_of(t: &Scratch) -> Option<Vec<u8>> {
        fs::read(t.join(format!("p/save/{UID}/main"))).ok()
    }

    #[test]
    fn a_crash_at_every_step_leaves_one_whole_save() {
        let (was, new) = (made_up_save(1), made_up_save(2));
        for had_save in [false, true] {
            for step in 0..=4 {
                let t = Scratch::new();
                t.put("new/main", &new);
                fs::create_dir_all(t.join("p")).unwrap();
                if had_save {
                    t.put("p/account.uid", UID);
                    t.put(&format!("p/save/{UID}/main"), &was);
                    t.put(&format!("p/save/{UID}/sub/more"), "more");
                }
                let case = format!("save {had_save}, step {step}");
                assert_eq!(install(&t, step).is_ok(), step == 0, "{case}");
                let said = recover(&t.join("p"), &t.join("rescue"), &mut Names).unwrap();
                assert_eq!(said.0.is_empty(), step == 0, "{case}");
                if step == 0 || step == 4 {
                    assert_eq!(main_of(&t), Some(new.clone()), "{case}");
                } else {
                    assert_eq!(main_of(&t), had_save.then(|| was.clone()), "{case}");
                    assert_eq!(t.join("p/account.uid").exists(), had_save, "{case}");
                    assert_eq!(t.join(format!("p/save/{UID}/sub/more")).exists(), had_save, "{case}");
                }
                if had_save {
                    assert_eq!(fs::read(t.join(format!("backup/save/{UID}/main"))).unwrap(), was, "{case}");
                }
                assert!(!Journal::path(&t.join("p")).exists(), "{case}");
                let hidden = |e: io::Result<fs::DirEntry>| shown(e.unwrap().file_name()).starts_with(b".");
                assert!(!fs::read_dir(t.join("p/save")).unwrap().any(hidden), "{case}");
                assert_eq!(recover(&t.join("p"), &t.join("rescue"), &mut Names), Ok(Message::default()), "{case}");
            }
        }
    }

    #[test]
    fn a_save_the_game_wrote_meanwhile_is_kept_beside_the_old_one() {
        let t = Scratch::new();
        t.put("new/main", made_up_save(2));
        t.put("p/account.uid", UID);
        t.put(&format!("p/save/{UID}/main"), "old");
        assert!(install(&t, 3).is_err());
        t.put(&format!("p/save/{UID}/main"), "the game's");
        let said = recover(&t.join("p"), &t.join("rescue"), &mut Names).unwrap();
        assert_eq!(said.0[0].phrase, Phrase::GameSavedSince);
        assert_eq!(main_of(&t).unwrap(), b"the game's");
        assert_eq!(fs::read(t.join(format!("rescue/{UID}/main"))).unwrap(), b"old");
    }

    /// Where /dev/shm is a drive of its own, as on most Linux systems.
    #[cfg(target_os = "linux")]
    #[test]
    fn a_save_goes_to_a_rescue_folder_on_another_drive() {
        let t = Scratch::new();
        let rescue = Path::new("/dev/shm").join(t.file_name().unwrap());
        t.put("new/main", made_up_save(2));
        t.put("p/account.uid", UID);
        t.put(&format!("p/save/{UID}/main"), "old");
        t.put(&format!("p/save/{UID}/a/b"), "b");
        assert!(install(&t, 3).is_err());
        t.put(&format!("p/save/{UID}/main"), "the game's");
        let said = recover(&t.join("p"), &rescue, &mut Names);
        let kept = (fs::read(rescue.join(UID).join("main")).ok(), fs::read(rescue.join(UID).join("a/b")).ok());
        let _ = fs::remove_dir_all(&rescue);
        assert_eq!(said.unwrap().0[0].phrase, Phrase::GameSavedSince);
        assert_eq!(kept, (Some(b"old".to_vec()), Some(b"b".to_vec())));
        assert_eq!(main_of(&t).unwrap(), b"the game's");
        assert!(!journal(true, false).old(&t.join("p")).exists());
    }

    #[test]
    fn an_old_save_is_put_back_even_when_the_journal_missed_the_swap() {
        let t = Scratch::new();
        t.put("p/account.uid", UID);
        let j = journal(false, true);
        t.put("p/save-import.journal", j.text());
        fs::create_dir_all(j.old(&t.join("p"))).unwrap();
        fs::write(j.old(&t.join("p")).join("main"), "old").unwrap();
        recover(&t.join("p"), &t.join("rescue"), &mut Names).unwrap();
        assert_eq!(main_of(&t).unwrap(), b"old");
        assert!(t.join("p/account.uid").exists());
    }

    #[test]
    fn refusals_change_nothing() {
        let t = Scratch::new();
        t.put("new/main", "no save");
        t.put("p/account.uid", UID);
        t.put(&format!("p/save/{UID}/main"), "old");
        let phrases = |m: Result<(), Message>| m.unwrap_err().0.iter().map(|p| p.phrase).collect::<Vec<_>>();
        assert_eq!(phrases(install(&t, 0)), [Phrase::StagedRefused, Phrase::And, Phrase::NothingChanged]);
        assert_eq!(main_of(&t).unwrap(), b"old");
        t.put("p/save-import.journal", "junk");
        assert_eq!(phrases(install(&t, 0)), [Phrase::UnfinishedImport]);
        let e = recover(&t.join("p"), &t.join("rescue"), &mut Names).unwrap_err();
        assert_eq!(e.0[0].phrase, Phrase::JournalDamaged);
        fs::remove_file(t.join("p/save-import.journal")).unwrap();
        t.put("p/account.uid", "");
        assert_eq!(phrases(install(&t, 0)), [Phrase::UidDamaged]);
        assert_eq!(main_of(&t).unwrap(), b"old");
    }
}
