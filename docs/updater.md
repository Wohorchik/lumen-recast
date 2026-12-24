# Updater (LumenUpdater)

`updater/lumen_updater.py` replaces the release files of an installed Lumen Recast with a newer GitHub release.
It is a separate program (it runs from the bundled Python, so it can replace `LumenRecast.exe`), it does nothing
by itself and it is off by default: it runs only when the player or the launcher starts it with a command.

```
python\python.exe updater\lumen_updater.py --root <release folder> check      exit 10: an update exists
python\python.exe updater\lumen_updater.py --root <release folder> apply
python\python.exe updater\lumen_updater.py --root <release folder> rollback
python\python.exe updater\lumen_updater.py --root <release folder> status
python\python.exe updater\lumen_updater.py --root <release folder> cleanup    deletes the .lumen-old files
python\python.exe updater\lumen_updater.py --root <release folder> --wait-pid <pid> --relaunch apply
```

Each command prints one JSON line; `apply` and `rollback` also write it to `updates/last-run.json`. The launcher
button "Проверить обновления" (check, then ask, then apply with the launcher closed) is not built yet; today the
commands are run by hand. The button is meant to start the updater with `--wait-pid <its own pid> --relaunch apply`
and quit: the updater waits up to 60 s for the launcher to exit, updates, starts `LumenRecast.exe` again (also after a
failure) and the launcher reads the outcome from `updates/last-run.json` and `update-state.json`.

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
5. Any failure, or a run that died half way (found at the next start), restores the backup. `rollback` does the
   same for the last finished update; its state is `rolling-back` until it ends, so a rollback that died half way is
   finished by the next run too. Copies are flushed to the disk before they are renamed into place.

The updater trusts its own files in `updates/` no more than a manifest: every path of the journal and of
`installed-manifest.json` passes the manifest's checks before anything is touched, and the backup must be a
`backup-...` folder of `updates/`. When an interrupted update cannot be undone (the backup is gone or damaged) or
`update-state.json` is unreadable, the state is `damaged` and `check` offers the latest release even at the same
version: `apply` then puts every wrong file right. A damaged `installed-manifest.json` only means that nothing is
deleted by the next update.

One run at a time: the updater and the setup (`installer/prepare_za.py`) hold a lock on the release folder
(`updater/folder_lock.py`, `updates/install.lock`; the system drops it when the process ends). A second one stops at
once, changes nothing and does not write `last-run.json`.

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

1. Raise `VERSION` (the updater compares only it; the commit after `+` does not count) and tag `v<VERSION>`.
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
     Upload all four files to the release.
4. Either way the signing step refuses a zip whose `updater/update-pubkey.txt` holds another key, and warns when it
   is empty. `make_update_manifest.py verify --manifest update-manifest.json --pubkey updater/update-pubkey.txt` checks
   a signed manifest as a player's updater would.

The first release that ships the public key cannot update itself from an older one: players install it by hand once.

## Not done

Launcher button (the updater side, `--wait-pid` and `--relaunch`, is ready); the automatic rebuild after an update
(`requires_rebuild` is reported only); delta updates.
