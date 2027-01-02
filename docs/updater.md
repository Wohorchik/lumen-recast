# Updater (LumenUpdater)

`updater/lumen_updater.py` replaces the release files of an installed Lumen Recast with a newer GitHub release.
It is a separate program (it runs from the bundled Python, so it can replace `LumenRecast.exe`), it does nothing
by itself: it runs only when the player presses the launcher's button or starts it with a command.

```
python\python.exe updater\lumen_updater.py --root <release folder> check      exit 10: an update exists
python\python.exe updater\lumen_updater.py --root <release folder> download   fetches the zip for a later apply
python\python.exe updater\lumen_updater.py --root <release folder> apply
python\python.exe updater\lumen_updater.py --root <release folder> rollback
python\python.exe updater\lumen_updater.py --root <release folder> status
python\python.exe updater\lumen_updater.py --root <release folder> cleanup    deletes the .lumen-old files
python\python.exe updater\lumen_updater.py --root <release folder> --wait-pid <pid> --relaunch apply
```

Each command prints one JSON line; `apply` and `rollback` also write it to `updates/last-run.json`. With `--wait-pid`
the updater waits up to 60 s for that process (the launcher) to exit; if it does not, nothing changes. `--relaunch`
starts `LumenRecast.exe` again afterwards, also after a failure.

## The launcher's button

The start screen's top left corner has "Проверить обновления" (`launcher.cpp`, "update"; the answers and the texts are
read in `launcher-lumen/update_result.hpp`). Nothing is asked on the network before the player presses it.

1. `check` runs without a window, its output in `updates/check.log`. Without a key in `update-pubkey.txt` nothing is
   started: the panel says that the button is not enabled in this version yet and offers the project's releases page.
2. A newer version is shown with its size and `notes`; the player chooses "Обновить" or "Позже".
3. `download` fetches and checks the zip into `updates/download/` while the launcher stays open and shows the progress;
   "Отмена" or closing the launcher ends it. A failure up to here is told at once and changes no release file.
4. On the start screen (never over open settings, a running game or a setup) the launcher starts
   `--wait-pid <its pid> --relaunch apply` and quits. `apply` takes the downloaded zip only if its size and SHA-256 match
   the manifest, else it fetches it again.
5. The launcher that opens afterwards tells the outcome from `last-run.json` and renames that file to
   `last-run-shown.json`, so it is told once. After `requires_rebuild` it offers "Установить заново".

"Вернуть прошлую версию" (`rollback`) is offered while `update-state.json` names a finished update and its backup is
there, and after an interrupted update, which it undoes. After `damaged` the panel asks for a check, which puts the files
right. A launcher opened by hand while files are being replaced says so and closes.

## What it does

1. Downloads `update-manifest.json` and `update-manifest.json.sig` from the latest GitHub release (HTTPS only).
2. Checks the Ed25519 signature over the raw manifest bytes against `updater/update-pubkey.txt`. Without a key
   file the updater refuses to install anything.
3. Compares versions; downloads the release zip (URL must be a release of this repository), checks its size and
   SHA-256, unpacks it into `updates/staging` (no entry may leave the folder) and checks the SHA-256 of every file.
4. Backs up each file it will replace or delete into `updates/backup-<version>-<time>/`, writes `update-state.json`
   (`applying`), replaces the files one by one (temp file + rename), deletes files the previous manifest listed and
   the new one does not, writes `installed-manifest.json` and sets the state to `done`.
   Names are compared without case, as Windows does: `bin/SDL3.dll` that became `Bin/SDL3.dll` is one file, not a
   deleted and a new one. Before the first change it checks that the disk can hold the backup and the new files.
   Then the backups of earlier updates are deleted: only the one the state names can be rolled back to. They all stay
   when that one is not whole, and after a repair of the same version.
5. Any failure, or a run that died half way (found at the next start), restores the backup and, once every file is
   back, deletes it. `rollback` restores that of the last finished update; its state is `rolling-back` until it ends, so a rollback that died half way is
   finished by the next run too (`rollback` also undoes an interrupted `apply`). Copies are flushed to the disk before they are renamed into place.

The updater trusts its own files in `updates/` no more than a manifest: every path of the journal and of
`installed-manifest.json` passes the manifest's checks before anything is touched, and the backup must be a `backup-...`
folder of `updates/`. When an interrupted update cannot be undone (the backup is gone or damaged) or `update-state.json`
is unreadable, the state is `damaged` and `check` offers the latest release even at the same version: `apply` then puts
every wrong file right. When that repair fails or is cut, the damaged files are put back and the state is `damaged`
again; a finished repair cannot be rolled back, its backup holds the damaged files. A damaged `installed-manifest.json`
only means that nothing is deleted by the next update. The same holds after a release was unpacked by hand over an
updated folder (`VERSION` is then not the file that manifest lists): the version comes from `VERSION`, and `rollback`
refuses, because the backup of the earlier update would mix the files of two releases.

One run at a time: the updater and the setup (`installer/prepare_za.py`) hold a lock on the release folder
(`updater/folder_lock.py`, `updates/install.lock`; the system drops it when the process ends). A second one stops at
once and changes nothing; it writes `last-run.json` only when it has a launcher to open again (`--relaunch`).

## Files in use

Windows refuses to overwrite or delete a running exe or a loaded DLL or `.pyd`, and the updater itself runs from
`python\python.exe` with `python314.dll` and the `.pyd` of `cryptography` loaded; the launcher, if still open, holds
`LumenRecast.exe`. Windows does let such a file be renamed. So when replacing or deleting a file fails with "access
denied", the updater renames it to `<name>.lumen-old` (`.lumen-old.1` and so on when that name is taken), puts the new
file under the real name and lists the old one under `pending_delete` in `update-state.json`. The program that holds
it keeps running from the renamed file; the next run of the updater (any command but `status`) deletes what is no
longer held. A rollback works the same way, so it can also put back the files of the python it runs from. A file that
cannot even be renamed (opened without delete sharing) still fails the update, which is then rolled back. Manifests
may not name `.lumen-new` or `.lumen-old` files, nor names Windows does not keep as written (`CON`, `nul.txt`, a dot
or a space at the end).

## Never touched

Top-level `build/` (the locally built game), `profile/`, `mods/`, `logs/`, `romfs/`, `exefs/`, `slots/`,
`backups/`, `updates/`; anywhere: `lumen.ini`, `totk.ini`, `config.local.toml`, `nvngx_dlss.dll`, `*.sav`.
A manifest naming any of these is rejected, and the manifest tool refuses to sign a zip that holds one. Files the
updater never installed (not in any manifest) are never deleted.

## Manifest fields

`schema` (1), `version`, `zip_prefix` (the zip's top folder), `archive` (`url`, `size`, `sha256`), `files`
(`path`, `size`, `sha256`), and optional `requires_rebuild`, `runtime_abi`, `shader_cache_schema`, `notes`.
After an update the state file carries `requires_rebuild` (the game in `build\lumen-prepare` was built from the
older release: the player must press "Установить заново") and `shader_cache_changed` (the shader-cache schema
differs from the installed one: delete the caches). The updater itself changes neither the game build nor the caches.

## Release side (needs the project owner)

**Once: the key.** On the owner's own PC, never in the cloud or in CI, with the folder outside the repository:

```
.venv-py314\Scripts\python tools\make_update_manifest.py keygen --private %USERPROFILE%\lumen-keys\lumen-update.pem --public updater\update-pubkey.txt
```

Commit only `updater/update-pubkey.txt` (one base64 line). The private `lumen-update.pem` never goes into the
repository (`.gitignore` lists `*.pem`): put its whole text into the secret `LUMEN_UPDATE_SIGNING_KEY` of the GitHub
environment `update-signing` (Settings > Environments > New environment, add yourself as required reviewer, then
Environment secrets), keep one offline copy (a password manager or an encrypted drive) and delete the file. Losing the
key means every installed release stops getting updates until players install a new one by hand; a leaked key lets
anyone who can also put files into this repository's releases ship code to players, so then make a new key, ship it in
a release by hand and delete the old secret.

**Every release.**

1. Raise `VERSION` (the updater compares only it; the commit after `+` does not count) and tag `v<VERSION>`. Use a fresh output folder. Confirm that the ZIP contains a nonempty `updater/update-pubkey.txt` matching the tag before publishing.
2. Build on the PC: `tools/make_release.py --out ... --zip build\release\LumenRecast.zip`.
3. Sign, one of two ways:
   - **Actions (key stays in GitHub):** publish the GitHub release for the tag with `LumenRecast.zip` and
     `LumenRecast.zip.sha256` attached, not marked pre-release (`releases/latest`, where the updater looks, skips
     pre-releases). `.github/workflows/sign-update.yml` runs on the published release, waits for the environment
     reviewer, checks the tag against `VERSION` and the zip against its `.sha256`, signs with
     `--requires-rebuild`, checks the manifest the way the updater does and uploads `update-manifest.json` and
     `update-manifest.json.sig` to the release. "Run workflow" by hand signs an existing release again, with notes,
     without `--requires-rebuild` or replacing an earlier manifest.
   - **On the PC:** add `--sign` to step 2 with the key in `LUMEN_UPDATE_SIGNING_KEY` or `--sign-key FILE`
     (`--release-tag`, `--requires-rebuild`, `--notes` as needed); the manifest and its `.sig` land beside the zip.
     Upload all four files to the release. The published event still runs. With a manifest already attached, the workflow refuses to sign again unless replacement is explicitly requested. For runtime changes pass `--requires-rebuild` when signing locally.
4. Either way the signing step refuses a zip whose `updater/update-pubkey.txt` holds another key, and warns when it
   is empty. `make_update_manifest.py verify --manifest update-manifest.json --pubkey updater/update-pubkey.txt` checks
   a signed manifest as a player's updater would.

Install the first release with the public key manually. Version 0.3.13 has no updater and 0.4.0 points to Releases. Reinstall the game from the new launcher. Later checks need both manifest files on the latest release. A missing file can produce HTTP 404 until signing finishes.

## Not done

The automatic rebuild after an update
(`requires_rebuild` is reported only); delta updates.
