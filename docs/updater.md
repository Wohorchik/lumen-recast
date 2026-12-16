# Updater (LumenUpdater)

`updater/lumen_updater.py` replaces the release files of an installed Lumen Recast with a newer GitHub release.
It is a separate program (it runs from the bundled Python, so it can replace `LumenRecast.exe`), it does nothing
by itself and it is off by default: it runs only when the player or the launcher starts it with a command.

```
python\python.exe updater\lumen_updater.py --root <release folder> check      exit 10: an update exists
python\python.exe updater\lumen_updater.py --root <release folder> apply
python\python.exe updater\lumen_updater.py --root <release folder> rollback
python\python.exe updater\lumen_updater.py --root <release folder> status
```

Each command prints one JSON line. The launcher button "Проверить обновления" (check, then ask, then apply with the
launcher closed) is not built yet; today the commands are run by hand.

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

Launcher button; a signing step in a release workflow (there is no release workflow yet); delta updates; a manifest
for a not-yet-built-game rebuild (`requires_rebuild` is reported only).
