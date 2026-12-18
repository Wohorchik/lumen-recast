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
5. Any failure, or a run that died half way (found at the next start), restores the backup. `rollback` does the
   same for the last finished update.

## Files in use

Windows refuses to overwrite or delete a running exe or a loaded DLL or `.pyd`, and the updater itself runs from
`python\python.exe` with `python314.dll` and the `.pyd` of `cryptography` loaded; the launcher, if still open, holds
`LumenRecast.exe`. Windows does let such a file be renamed. So when replacing or deleting a file fails with "access
denied", the updater renames it to `<name>.lumen-old` (`.lumen-old.1` and so on when that name is taken), puts the new
file under the real name and lists the old one under `pending_delete` in `update-state.json`. The program that holds
it keeps running from the renamed file; the next run of the updater (any command but `status`) deletes what is no
longer held. A rollback works the same way, so it can also put back the files of the python it runs from. A file that
cannot even be renamed (opened without delete sharing) still fails the update, which is then rolled back. Manifests
may not name `.lumen-new` or `.lumen-old` files.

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

1. Once: `python tools/make_update_manifest.py keygen --private lumen-update.pem --public updater/update-pubkey.txt`,
   commit only the public key file, store the private key as the Actions secret `LUMEN_UPDATE_SIGNING_KEY`
   (the PEM text) and keep an offline copy. Losing the key means shipping a new public key by hand.
2. Per release, after `tools/make_release.py --zip`:
   `python tools/make_update_manifest.py --help`'s `sign` command with `--zip`, `--url` (the asset URL the release
   will have, `https://github.com/Wohorchik/lumen-recast/releases/download/<tag>/<zip>`) and `--out-dir`; upload
   `update-manifest.json` and `update-manifest.json.sig` next to the zip.
3. The first release with the updater must contain the public key; older releases cannot update themselves.

## Not done

Launcher button (the updater side, `--wait-pid` and `--relaunch`, is ready); a signing step in a release workflow
(there is no release workflow yet); delta updates; the automatic rebuild after an update (`requires_rebuild` is
reported only).
