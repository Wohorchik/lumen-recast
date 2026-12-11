# Working on Lumen Recast

How changes are made and checked. Build steps are in [docs/building.md](docs/building.md), the test route for other GPUs
in [docs/tester-guide.md](docs/tester-guide.md). What never goes into the repository (game files, keys, generated code,
caches, saves) is listed in the README.

## Branches

- `master` holds only what has been built and checked. Nothing is pushed to it directly.
- Every task gets its own branch from the current `master`, named for the task (`fix/dialogue-flicker`,
  `feat/render-scale`, `docs/building-notes`). One task per branch; keep the commits small and the messages plain.
- Merge to `master` only after the checks below pass and the maintainer agrees. Delete the branch afterwards.
- Experiments that may not be kept stay on their branch. A new feature is off by default and sits behind a setting
  (`lumen.ini`, documented in [docs/settings.md](docs/settings.md)) until it has been tested.

## Before a commit

```powershell
python tools/check_content.py --staged
```

`git config core.hooksPath .githooks` runs it for every local commit. A change to settings also passes
`python tests/settings_doc_check.py`; a change to the lifter or the CPU headers passes the differential tests in
[docs/building.md](docs/building.md#checks).

## Build

Build every task in its own folder, `build/<name>`, with its own copy of the runtime sources when the work is on a
branch you want to keep apart from other builds. Do not rebuild a folder somebody is testing.

```powershell
python tools/build_game.py --game za --version v202 --gen <generated dir> --out build/<name> `
    --exefs <your ExeFS> --romfs <your RomFS> --expected <expected-local.json> --jobs 4
```

`--game za --version v202` is required (the default version belongs to another game). A small change needs only the
same command again in the same folder; Ninja recompiles what changed. Use `--jobs 4` and a low process priority when
the PC is shared with other builds. The result is `build/<name>/lumen.exe`.

With a toolchain kept outside the repository, also pass `--toolchain`, `--ninja` and `--deps` (its `include/` holds
the SDL3 and Vulkan headers); without `--deps` the compile stops at `SDL3/SDL.h`. Give `--gen`, `--out`, `--exefs` and
`--romfs` as full paths.

Then run `build/<name>/lumen.exe --selftest` (no game files needed).

## Test run

1. Start from a copy of a saved profile, never from your own save folder (`TOTK_PROFILE_DIR`).
2. Use the standard shader translator `build/xlate/totk_xlate.exe` (`TOTK_XLATE`) and `TOTK_DEPTH_ONLY=1`. Without
   them the walls and the flicker come back and the results cannot be compared with earlier runs.
3. Run the scripted route (a recorded input file, `TOTK_INPUT_SCRIPT`) for a fixed number of game seconds with
   `--seconds N --shot final.png`, and read `logs/totk.log` for errors and the frame count. For a comparison, run the
   base build and the changed build on the same route, one at a time, so the numbers are not disturbed.
4. Look at the screenshots (`TOTK_SHOTS`) of the changed area, not only at the exit code.
5. At most two test copies of the game run at the same time on one PC.

Both `LUMEN_*` and the older `TOTK_*` environment variables are read; the older names still work.

## Pull requests

Describe what changed, how it was built, which route was run and what the result was (frames, errors, screenshots). Do
not attach game files, keys, dumps, shader or driver caches, or generated code; logs are fine after you remove personal
paths.
