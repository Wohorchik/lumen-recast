//! Bringing a player's save into a slot: slots/save_fs.hpp (tree.rs), save_importer.hpp (import.rs) and save_tx.hpp
//! (transaction.rs). rust/include/lumen_saves.h is the contract; the player's words are in
//! launcher-lumen/rust/save_fs_rs.cpp. What the modules decide from text alone (manifest, journal, choice of a save,
//! recovery) is in functions that touch no disk.

mod ffi;
mod import;
mod transaction;
mod tree;

use std::ffi::OsStr;
use std::io;
use std::path::Path;

/// One piece of a message to the player. The numbers go to the launcher, which has the words for each. `about` and the
/// system's error number belong to the phrases whose comment says so.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[repr(i32)]
pub enum Phrase {
    /// What the C++ function called back last had to say (creating an account uid, unpacking, checking a save).
    Said = 1,
    /// ". " between two messages.
    And = 2,

    TooManyEntries = 10,
    /// about: the link
    HasLink = 11,
    /// about: the folder
    TooDeep = 12,
    /// about: the file
    UnreadableFile = 13,
    TooLarge = 14,
    /// about: the folder; error
    UnreadableFolder = 15,
    /// about: the folder
    FolderNotMade = 16,
    /// about: the file
    CopyDiffers = 17,

    /// about: the journal
    JournalDamaged = 30,
    /// error
    PreviousNotRescued = 31,
    /// about: where the previous save is now
    GameSavedSince = 32,
    /// about: where the previous save still is; error
    PreviousNotRestored = 33,
    PreviousRestored = 34,
    Finished = 35,
    /// error
    NotRolledBack = 36,
    NothingChanged = 37,
    /// about: the journal
    JournalNotDeleted = 38,
    UnfinishedImport = 39,
    UidDamaged = 40,
    SlotIsLink = 41,
    /// followed by why
    BackupFailed = 42,
    UidNotMade = 43,
    JournalNotWritten = 44,
    /// followed by why
    NotStaged = 45,
    StagedRefused = 46,
    /// error
    CurrentNotMoved = 47,
    /// error
    NewNotPlaced = 48,
    /// about: the step the tests asked to stop after
    Crash = 49,

    /// followed by why
    NotUnpacked = 60,
    MainNotRead = 61,
    WrongKind = 62,
    NotFound = 63,
    SourceTooLarge = 64,
    /// followed by why
    MainRefused = 65,
    NoMain = 66,
    /// after the reason a folder was refused
    PickSaveFolder = 67,
    UnknownSize = 68,
    NoRevision = 69,
    /// about: how many
    SeveralFound = 70,
    /// about: the folder below the source
    TakenOne = 71,
    ManifestDamaged = 72,
    /// about: the file
    FileDiffers = 73,
    /// about: the file
    FileMissing = 74,
    FileUnlisted = 75,
    /// about: the title id
    OtherGame = 76,
    /// about: the version, empty when the manifest names none
    OtherVersion = 77,
    /// about: the format's version
    NewerFormat = 78,
    VersionUnknown = 79,

    Internal = 99,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Part {
    pub phrase: Phrase,
    /// UTF-8, or the system's own bytes where file names are bytes.
    pub about: Vec<u8>,
    pub error: i32,
}

/// Phrases in the order the player reads them; none means there is nothing to say.
#[derive(Debug, Clone, Default, PartialEq, Eq)]
pub struct Message(pub Vec<Part>);

impl Message {
    fn about(phrase: Phrase, about: impl Into<Vec<u8>>) -> Self {
        Message(vec![Part { phrase, about: about.into(), error: 0 }])
    }

    fn error(phrase: Phrase, about: impl Into<Vec<u8>>, e: &io::Error) -> Self {
        // EIO and ERROR_IO_DEVICE stand in for the errors std makes up itself.
        let error = e.raw_os_error().unwrap_or(if cfg!(windows) { 1117 } else { 5 });
        Message(vec![Part { phrase, about: about.into(), error }])
    }

    fn then(mut self, more: impl Into<Message>) -> Self {
        self.0.extend(more.into().0);
        self
    }
}

impl From<Phrase> for Message {
    fn from(phrase: Phrase) -> Self {
        Message::about(phrase, "")
    }
}

/// A path as it is shown to the player.
fn shown(p: impl AsRef<OsStr>) -> Vec<u8> {
    #[cfg(not(windows))]
    return std::os::unix::ffi::OsStrExt::as_bytes(p.as_ref()).to_vec();
    #[cfg(windows)]
    p.as_ref().to_string_lossy().into_owned().into_bytes()
}

/// A path for comparing with fixed names: ASCII letters in lower case, '/' between the parts.
fn lower(p: &Path) -> Vec<u8> {
    let mut s = shown(p).to_ascii_lowercase();
    if cfg!(windows) {
        s.iter_mut().filter(|c| **c == b'\\').for_each(|c| *c = b'/');
    }
    s
}

fn find(text: &[u8], what: &[u8]) -> Option<usize> {
    text.windows(what.len()).position(|w| w == what)
}

#[cfg(test)]
mod testing {
    use std::fs;
    use std::path::{Path, PathBuf};
    use std::sync::atomic::{AtomicU32, Ordering};

    /// A folder of its own for one test, gone afterwards.
    pub struct Scratch(PathBuf);

    impl Scratch {
        pub fn new() -> Self {
            static NEXT: AtomicU32 = AtomicU32::new(0);
            let n = NEXT.fetch_add(1, Ordering::Relaxed);
            let p = std::env::temp_dir().join(format!("lumen-saves-проба-{}-{n}", std::process::id()));
            fs::create_dir_all(&p).unwrap();
            Scratch(p)
        }

        pub fn put(&self, rel: &str, data: impl AsRef<[u8]>) -> PathBuf {
            let p = self.join(rel);
            fs::create_dir_all(p.parent().unwrap()).unwrap();
            fs::write(&p, data).unwrap();
            p
        }
    }

    impl std::ops::Deref for Scratch {
        type Target = Path;
        fn deref(&self) -> &Path {
            &self.0
        }
    }

    impl Drop for Scratch {
        fn drop(&mut self) {
            let _ = fs::remove_dir_all(&self.0);
        }
    }
}
