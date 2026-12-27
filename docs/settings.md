# Settings reference

`lumen.ini.example` describes the settings for players. This page lists the rest: diagnostics, test hooks, paths and experiments. Set one as `name = value` in `lumen.ini`, or as the environment variable `TOTK_NAME` (`LUMEN_NAME` is the same setting under the new prefix), which wins over the file. Remove the line to go back to the default.

## Safety

- **Safe**: changes only what the row says, with no effect on stability or saves.
- **Caution**: can slow the game, grow files, or change the picture, and undoes cleanly when removed.
- **Risky**: can crash or hang the game, or break the picture or game logic, while it is set.
- **Save risk**: can damage or lose saves, or point the game at other game or save files.
- **Unknown**: the code did not settle it.

Many rows below are developer tools that only act together with another setting or a command-line mode (for example a trace mode or the DLSS path). The row says so where the code does. The rows come from reading the code, and most effects have not been checked in a run.

`tests/settings_doc_check.py` fails when a name in `known[]` (`runtime/cfg.c`) is described neither here nor in `lumen.ini.example`, or when a default here differs from the code.

## Diagnostics and logging

| Setting | What it does | Effect of changing it | Safety |
| --- | --- | --- | --- |
| `astc_time` | `1` times the GPU dispatches of each ASTC texture decode and logs the time per block footprint and the largest call. | Adds GPU timestamp queries around every decode; if the queue has no timestamps or no `hostQueryReset`, the log says the decodes are not timed and nothing is measured. | Caution |
| `bind_stats` | `1` counts bindings and descriptors per draw of each stage and how much of the bound state changes between draws. | Adds per-draw bookkeeping to the render thread and extra log output; frames get slower. | Caution |
| `core_diag` | `1` records why ready guest threads wait for a virtual core and for how long, with a histogram every 60 presents. | Turns on host-call and SVC depth tracking and writes many log lines (one per present over 25 ms); frames get slower. | Caution |
| `cv_trace_key` | Guest condition-variable key address, with optional `:phase_address[:snapshot_address]`. | Keeps up to 32 wait, return and signal events for that key in the hang report. The phase is a 32-bit guest word. A snapshot adds up to 368 bytes of guest state to the hang report only. | Caution |
| `secondary_window` (default `0`) | On Windows, `1` places the initial window on a secondary display when one is available. | Applies at launch. Use with `background_window=1` to start without taking focus. | Safe |
| `perf_slow_ms` (default `50`) | Frames at least this many milliseconds long get a `perf: slow frame` log line with the time blocked per cause. | Changes how many frames are logged; a small value fills the log. | Safe |
| `stall_log_ms` (default `20`) | A pause at least this many milliseconds long gets a `stall:` log line, without `TOTK_TRACE=perf`: a compute pipeline build, a wait for the pipeline lock, a wait for the page generation lock (with the function that held it) and a shader translation, each on its own line. `0` turns the lines off; at most 30 lines per 10 s. | The times can overlap, so they do not add up to the length of a stutter. | Safe |
| `perf_submit_slow_ms` (default `8`) | With `TOTK_TRACE=perf`, a submit at least this many milliseconds long gets a `perf: submit slow` line with its phases (present drain, record, recorder drain, split, upload flush). | Changes how many submits are logged. | Safe |
| `ft_log` (default `0`) | `1` writes one `ft: <frame> <interval us>` line per present to the log, without `TOTK_TRACE=perf`; `tools/perf_compare.py` reads it. | A log line per frame. | Safe |
| `frame_gap_log` (default `0`) | `1` writes a `frame-gap:` line for every frame interval of 50 ms or more (frame number, thread, start and end on the monotonic clock, waits), puts the same clock on `stall:` and focus lines, and writes `save-span:` lines for save commits. | A log line per long frame. | Safe |
| `dirty_census` (default `1`) | `0` turns off the dirty-page census that `TOTK_TRACE=perf` runs on every submit, so phase timings do not include it. | Only matters with `TOTK_TRACE=perf`. | Safe |
| `replay_check` | `1` reads every texture read-back a second time after a full drain of the replay queue and compares the two. | Stalls the replay queue at every read-back, so frames get much slower; mismatches are only counted and logged. | Caution |
| `resolve_check` | `1` compares every cached pool lookup with the locked lookup and stops on a difference. | Slows every pool lookup; the game stops if the two ever differ. | Caution |
| `speed_probe` | `1` adds the player's position and ground speed to the frame-rate line that `TOTK_TRACE=perf` prints every 120 presents. It reads the player actor of the base project's first game (`runtime/frame_rate.c`); whether it shows anything for Z-A is not verified. | Only adds log text; has no effect without `TOTK_TRACE=perf`. | Safe |
| `unknown` (default `fatal`) | What the runtime does when the game reaches an SVC, a service, an IPC command or an SDK import it does not implement. `fatal` stops with the name, the caller and a backtrace. `log` writes one `unknown:` line per kind and name at the first call, answers the call with an error result, and writes the whole list (kind, name, call count, first caller) at exit; used when bringing up a new game to collect everything missing in one run. Another value is reported and counts as `fatal`. | The game usually fails further on with `log`, because the calls are answered with an error; the list says what to implement first. | Risky |

## Profiling and measurement

| Setting | What it does | Effect of changing it | Safety |
| --- | --- | --- | --- |
| `ab` | Splits game time into blocks of this many seconds in the order A B B A and lets settings written as `ab` take effect only in the B blocks. | Settings that accept `ab` flip on and off every few seconds, so frame times and the picture change with the block; without such a setting it does nothing. | Caution |
| `crit` | `<first>-<last>` frame range (with `TOTK_TRACE=sched`) that records every state change and wake of the guest threads, then writes a file at the last frame. | Recording adds overhead to every thread switch in the range and writes one file; `tools/crit_path.py` reads it. | Caution |
| `crit_out` (default `crit.bin`) | Path of the file that `crit` writes. | Only moves the file; nothing is written without `crit`. | Safe |
| `profile` | Path of a sampling profile file; the profiler suspends threads to unwind their stacks. | Frames get slower while it samples and the profile file grows; `tools/prof_report.py` reads it. | Caution |
| `profile_chains` | `1` keeps call chains of every thread in the profile. | Larger profile file and more work per sample; has no effect without `profile`. | Caution |
| `profile_frames` | `<lo>-<hi>` samples only while presents lo to hi-1 are pending; `w<lo>-<hi>` uses world-clock seconds. | Limits the profile to a window; has no effect without `profile`. | Safe |
| `profile_main` | `1` samples only the guest main thread. | Narrows the profile; has no effect without `profile`. | Safe |
| `profile_render` | `1` samples only the render thread and keeps its call chains. | Narrows the profile and makes it larger; has no effect without `profile`. | Caution |

## Capture and frame dumps

| Setting | What it does | Effect of changing it | Safety |
| --- | --- | --- | --- |
| `dump` | Frame number to dump, `trigger` to capture once after `capture.request` appears in the dump directory, or `trigger-pair` to capture two consecutive frames. The pair uses the limited texture selection and also reads back the first compute-sampled depth pyramid and up to 32 records per indirect command. Offsets, formats and dimensions are in `passes.txt`. | Writes shader hashes, PNGs and binary readbacks to disk and can slow the captured frames. Use a fresh directory for each triggered run. | Caution |
| `dump_buf` | `<addr>:<size>[:<off>:<stride>:<w>:<h>]` snapshots one GPU buffer range after every logged pass of a dump. | Writes `buf_<pass>.bin` files and `bufs.txt`; has no effect without `dump`. | Caution |
| `dump_dir` (default `dump`) | Folder that receives the frame dump files. | Only moves the output. | Safe |
| `dump_frames` (default `2`) | With `dump=trigger-pair`, the number of consecutive frames captured, 2 to 16. Each frame also reads back level 0 of up to two mipped depth targets after the passes that drew into it, and the pipe lines of `passes.txt` list the depth test, write, compare function, clamp and range of the draws. | More frames write more files and take longer to capture. | Caution |
| `dump_ssbo` (default `0`) | `1` with `dump=trigger-pair`: each dispatch of the captured frames reads back every storage buffer bound to the compute stage, before and after the dispatch, plus the guest bytes of the same ranges, up to 4 MiB each. | Writes `ssbo_*.bin` files and makes the captured frames slower. | Caution |
| `dump_log` | Frame number; logs the frames from there up to the dumped frame into `passes.txt`, with PNGs only of targets up to 64K texels. | Writes a longer `passes.txt` and more PNGs; has no effect without `dump`. | Caution |
| `dump_lut_only` (default `0`) | With `dump`, keep pass, binding and shader records and limit readback to 32×32×32 volumes and up to four selected 2D color textures. | Use with `dump_tex` to inspect inputs to specific passes. | Caution |
| `dump_tex` | Comma-separated sampled texture IDs or dimensions such as `480x270` to include in a frame dump. | Selects additional sampled 2D color images. Has no effect without `dump`. | Caution |
| `flight_at` | Comma-separated frame numbers that trigger a flight-recorder dump. | Writes a dump folder when each frame is reached; has no effect unless the flight recorder (`TOTK_FLIGHT=1`) is on. | Caution |
| `flight_dir` | Folder for flight-recorder dumps; the default is `flight` beside the folder of `lumen.exe`. | Only moves the output. | Safe |
| `flight_frames` (default `600`) | Number of presents the flight recorder keeps. | A larger ring keeps more history and more thumbnails in memory; has no effect unless `TOTK_FLIGHT=1`. | Caution |
| `flight_thumbs` (default `1`) | `0` turns off the 320x180 thumbnail the flight recorder saves for each present. | Dumps hold only `frames.tsv`; thumbnails cost a GPU blit per present when on. | Safe |
| `rdoc` | Comma-separated frame numbers to capture with RenderDoc, which is loaded before Vulkan starts. | The game runs under RenderDoc, with its capture options set to keep `VK_EXT_external_memory_host` available and to reference all resources, and captures are written to disk. | Caution |
| `rdoc_dir` | Output folder for RenderDoc captures (the default is `build/captures`). | Only moves the output. | Safe |
| `rdoc_dll` | Path of the RenderDoc library, for when it is not found by default. | A wrong path logs that the library cannot be loaded and no capture is taken. | Safe |
| `shots` | `<lo>-<hi>:<step>` saves every step-th present in the range as `f<n>.png`, scaled to 480x270; `w<lo>-<hi>:<step>` takes them by world-clock seconds. | Writes one PNG per step and adds a readback of the window texture; the pictures clip highlights in HDR. | Caution |
| `shots_dir` (default `.`) | Folder for the `shots` pictures; it is created when needed. | Only moves the output. | Safe |
| `shots_full` | Set to any value to save `shots` at full size instead of 480x270. | Files get far larger and writing them takes longer; has no effect without `shots`. | Caution |

## Automated tests and test hooks

| Setting | What it does | Effect of changing it | Safety |
| --- | --- | --- | --- |
| `vram_limit_mib` | Pretends the device-local memory budget is at most this many MiB, for the paths that react to the budget (`tex_vram_pressure`, mirror refusal); the driver knows nothing of it. | Lets a large card drive those paths; a low value drops released textures and refuses mirrors that would have fit. | Caution |
| `background_window` | `1` keeps the window behind the user's windows, never fullscreen at start, and F11 keeps its place; SDL windows ignore it. | The window does not come to the front or flash, so it is easy to miss; meant for unattended runs. | Caution |
| `gpu` | `vulkan` or `null`: the graphics back end; `null` has no GPU, completes every submit at once and returns zeros for texture reads. | `null` shows no picture; any other value stops the start with an error. | Caution |
| `input` | `none` reports no input from the keyboard, mouse or controllers. | The game gets no controller input and the menu cursor stops following the mouse; `input_script` still applies. | Caution |
| `input_script` | Path of a file with lines `<frame> <button> [hold]` or `<frame> LSTICK or RSTICK <x> <y> [hold]` that are ORed into the real input. | The game presses those buttons by itself; a file that cannot be opened is logged and ignored. | Caution |
| `menu_test` | `<frame>[:<frames per page>]` opens the menu at that frame, shows each tab for 30 frames (or the given count), saves one screenshot per tab and closes the menu. | The menu opens by itself and screenshots are written. | Caution |
| `menu_test_dir` | Folder for the `menu_test` screenshots; the default is the working directory. | Only moves the output. | Safe |
| `menu_test_set` | `<frame>:<key>=<value>[,...][;...]` changes settings live at that frame, with or without the menu open; `SAVE=1` also writes `lumen.ini`. | Settings change during play without input, and `SAVE=1` rewrites the file. | Caution |
| `swkbd_answer` | `<text>`, `<cancel>` or `<initial>`: answers the on-screen keyboard (for example a character name) without opening a window. | The game gets that answer every time it asks for text. | Caution |
| `swkbd_test` | `ok` or `cancel` opens the keyboard window and presses OK or Cancel on the first timer tick. | The keyboard window closes by itself. | Caution |
| `test_driver_crash` | `<kind>:<n>` with kind `pipe`, `link`, `vlib` or `flib`: the n-th pipeline build of that kind faults in a system library, as a crashing driver compiler would (Windows). | Tests `pipe_crash_guard`: the build is listed in `pipeline-crash-skip.txt` and skipped from then on; on a thread that is not a pipeline worker the crash is reported and the game stops. | Risky |
| `test_pad` | `<lx>,<ly>,<rx>,<ry>` attaches a virtual gamepad whose sticks rest at these raw SDL axis values (-32768 to 32767). | The game sees a controller with that drift or deflection; a malformed value is logged and ignored. | Caution |
| `test_prepare_shaders` | `1` translates every recorded shader on all usable CPUs during start. | Start takes longer and fills the shader cache folder; the CPU is fully used while it runs. | Caution |

## Input

| Setting | What it does | Effect of changing it | Safety |
| --- | --- | --- | --- |
| `bind_<button>` | Remaps one Switch button or stick direction to `pad:<name>` or `key:<name>` entries; covers `bind_a`, `bind_b`, `bind_x`, `bind_y`, `bind_l`, `bind_r`, `bind_zl`, `bind_zr`, `bind_plus`, `bind_minus`, `bind_left`, `bind_up`, `bind_right`, `bind_down`, `bind_lclick`, `bind_rclick`, `bind_lstick_left`, `bind_lstick_up`, `bind_lstick_right`, `bind_lstick_down`, `bind_rstick_left`, `bind_rstick_up`, `bind_rstick_right`, `bind_rstick_down` and `bind_shake`. | A line replaces every default of that button; button prompts in the game still show the default layout. The Controls tab of the menu writes these lines; `docs/controls.md` lists the entry names. | Safe |

## Paths and files

| Setting | What it does | Effect of changing it | Safety |
| --- | --- | --- | --- |
| `aoc` (default `1`) | Pokémon Legends: Z-A 2.0.2: `1` tells the game it owns the Mega Dimension DLC when the installer unpacked the player's own DLC into `aoc/0100f43008c45002/` beside the RomFS folder (`runtime/aoc.c`); `0` answers as a console with no add-on content. | With `0`, or without that folder, the DLC is not offered; the save keeps its DLC progress for the next start with it on. Not checked in a run. | Caution |
| `aoc_guard` (default `1`) | Z-A 2.0.2: the getter at `0x70009e198c` returns zeros instead of crashing when the DLC battle hands it a freed object (`runtime/aoc.c`). | `0` leaves the game's own code, which can crash in the first Mega Dimension battle; the guard's register was taken from Hexveil's description and is not checked against the lifted code. | Risky |
| `exefs` | Folder of the game's ExeFS (with `main.npdm`); a relative path is relative to `lumen.exe`'s folder. | Without it, an `exefs` folder next to `lumen.exe` is used, else the path set at build time. The game code is compiled into `lumen.exe`, and the loader checks the files here by SHA-256, so files from another build or game version stop the start with a message. | Caution |
| `mods_dir` (default `mods`) | Folder that holds one subfolder per player mod, beside `lumen.exe`. | Mods found there replace game files; see `docs/mods.md`. | Caution |
| `mods_disabled` | Names of mods that are switched off, separated by `\|`. | Listed mods are not applied; the Mods tab writes this line. | Safe |
| `mods_order` | Mod names, top first, separated by `\|`; the top mod wins a file that two mods replace. | Changes which mod's file the game gets; unlisted mods go below the listed ones, by name. | Safe |
| `pipeline_cache` | Path of the Vulkan pipeline cache file (default `pipeline-cache.bin` beside `lumen.exe`). | Moves the cache; a new path starts empty and pipelines are built again. | Caution |
| `profile_dir` | Folder of the game profile, which holds the user account id that save data is named after; the default is a `profile` folder beside `lumen.exe`, else the build-time path. | Another folder means a different set of saves. | Save risk |
| `romfs` | Folder of the game's RomFS (with `romfs.bin`); a relative path is relative to `lumen.exe`'s folder. | Without it, a `romfs` folder next to `lumen.exe` is used, else the build-time path; a missing image stops the start with a message. | Save risk |
| `romfs_index` | Path of `romfs-index.bin`, which `tools/romfs_index.py` wrote; the default is beside `lumen.exe`. | The index is checked against the image by SHA-256 and size; a mismatch stops the start. | Caution |
| `romfs_mmap` | `1` maps the RomFS image into memory instead of reading it with positional reads. | Changes how the image is read; the log reports when the mapped path is on. | Caution |
| `romfs_mods` | Folder of an overlay with a `manifest.tsv` of sizes and SHA-256 hashes; its files are served in place of the originals. | A missing file, size or hash mismatch, or a changed original stops the start; player mods win over this overlay. | Save risk |
| `romfs_patches` | Folder of an overlay with a `manifest.tsv`, served in place of the original files; the default is `romfs-patches` beside the index. | Same checks as `romfs_mods`; while it is set the Xbox and PC button prompts are off, and the menu says so. | Save risk |
| `romfs_proof_dir` | Folder for the `.romfs-verified-v1` proof file of a full verification; the default is beside the index. | Only moves one small file. | Safe |
| `romfs_verify` | `full` hashes the whole RomFS image at start; `force` hashes it again even when a proof file exists. | Start takes many minutes for an image of this size (many GB); a proof file is written so later starts skip the hash. | Caution |
| `shader_cache` | Folder of the translated shader cache (default `shader-cache` beside `lumen.exe`). | A new folder starts empty, so shaders are translated again during play. | Caution |
| `shader_write_bg` (default `0`) | `1` uses a newly translated shader from memory at once and writes it to the shader cache on a background thread. | A shader not yet written when the game stops is translated again next time. | Caution |
| `shared_fonts` | Folder of the extracted system fonts; the default is `shared-fonts` beside `lumen.exe`, else beside the RomFS. | Simplified Chinese, Traditional Chinese and Korean need these fonts: without them the game exits before its first frame in those languages (written for the base project's first game; not verified for Z-A). Other languages do not use them. | Caution |

## Shader translation

| Setting | What it does | Effect of changing it | Safety |
| --- | --- | --- | --- |
| `xlate` | Path of the shader translator program; the default is `totk_xlate` beside `lumen.exe`, else under `build/xlate`. | Shaders are translated by that program; if it is missing the log says so and graphics shaders cannot be translated. | Risky |
| `xlate_id` | Text or 64 hex digits that identify the translator build in shader cache keys; the default comes from an `.id` file beside the translator, else a hash of the program. | A value that two different builds share lets the cache serve shaders translated by the other build. | Caution |
| `xlate_keep` (default `0`) | `1` keeps the translation job of a last-frame variant as `<key>.job` with its code. | Writes extra files to the shader cache folder; meant for running the translator by hand. | Caution |
| `xlate_procs` (default `2`) | Number of translator processes allowed during play. | More processes translate new shaders sooner and use more CPU and memory; values below 1 count as 1. | Caution |

## Memory

| Setting | What it does | Effect of changing it | Safety |
| --- | --- | --- | --- |
| `vk_staging_min_blocks` (default `1`) | Number of 64 MiB upload staging blocks kept from boot (1 to 8). | `2` was the earlier default and costs 64 MiB more; the pool grows when a burst needs more. | Safe |
| `vk_scratch_min_blocks` (default `1`) | Number of 64 MiB texture upload scratch blocks kept (1 to 8). | `2` was the earlier default on 8 GiB cards and costs 64 MiB more; large loads add blocks during play. | Safe |
| `memory_snapshot_ms` | Logs the memory of the game and its translators every this many milliseconds (Windows). | Diagnostic; a snapshot costs some milliseconds on a thread of its own. | Safe |
| `vk_block_mib` (default `64`) | Size of the video memory blocks (32 to 256 MiB). | 64 saves about 1 GiB of memory per copy against 256 (the earlier default); more block allocations during play may add short stalls. | Caution |
| `vk_commit_probe` (default `0`) | `1` allocates 128 MiB in each video memory type at start and logs the private memory each costs. | Diagnostic only; slows the start. | Caution |

## Graphics experiments

With `TOTK_TRACE=gfx`, the runtime logs up to 32 draws into a 32³ color texture with the selected attachment layers and
SPIR-V IDs. Match the IDs to the local cache with `python tools/spirv_layers.py build/v202/shader-cache ID`.
Indirect instance arguments stay on the GPU.
The same trace logs up to eight stencil sampled-view bindings to identify draws that need unsigned sampler support.

| Setting | What it does | Effect of changing it | Safety |
| --- | --- | --- | --- |
| `za_highfps` (default `0`) | In the menu: Game tab, Experimental: "Above 60 FPS". `1` (Z-A 2.0.2, experimental) lets `fps_limit` go above 60: the pacer holds the limit, the world step follows the real time, scripted scenes run at 60. Default `0`: the game stays at 60. | Checked up to 144; the route is limited by the PC, not the pacer. See `docs/za-frame-timing.md`. | Experimental; Hotel Z room 202 and battle starts are not tested above 60. |
| `za_ladder60` (default `0`) | In the menu: Game tab, Experimental. `1`, with `za_highfps`: a ladder climb runs at 60, until 3 s after its last step. Above 60 the step off the top of a ladder fails and the player falls back down. | Frame rate drops to 60 while climbing (also on anything else that carries the player straight up or down, such as a lift). | Experimental; ported from LZA-Recomp, not yet tested on a ladder here. |
| `za_flag_realstep` (default `0`) | `1`, with `za_highfps` and a limit above 60 (experimental, read at start): while the game's loading/pause flag (`main+0x610b980`) is up, the world step keeps following the real frame time instead of the nominal period, so that the game does not slow down when frames are longer than the limit's. The log prints `frame rate: Z-A flag up ...` with the speed, with the setting on or off. |
| `dlss_lod_bias` (default `0`) | `-1` to `0`, added to the texture LOD bias of a `dlss` mode below native; `-1` is what NVIDIA's DLSS guide asks for. Nothing with `dlaa`. From totk-pc-recomp 7064a56. | Sharper textures; far or fine patterns may flicker. | Caution |
| `dlss_hdr_input` (default `0`) | In the menu: Game tab, Experimental. `1` (Z-A, with `dlss` Quality, Balanced or Performance) runs DLSS on the bloom composite's HDR picture instead of the tonemapped one: the game's tonemap then reads DLSS's full-size output. Experimental. | Bright areas above 1.0 reach DLSS before the tonemap. The game's AA and upscale draws are skipped in that mode. See `docs/za_dlss_hdr_pipeline.md`. | Experimental |
| `oq_batch` (default `0`) | `1` hands the occlusion query results of a whole submission to the completion thread as one callback, read with fewer `vkGetQueryPoolResults` calls. From totk-pc-recomp af36a3f and 8af7146. | Less work on the completion thread; not yet run on Z-A. | Caution |
| `block_views_3d` (default `0`) | `1` gives 3D block-compressed images block views too. | On some AMD cards a GPU write past the end of the image's memory loses the Vulkan device, and the game stops. | Risky |
| `depth_only` (default `0`) | `1` allows combined graphics programs with a vertex shader and no fragment shader, as used by Z-A's depth and shadow passes. `0` skips these draws. | With `TOTK_TRACE=gfx`, `d11` counts these skips when a depth/stencil attachment is present and rasterizer discard is off. `d13` counts the rest. `d0` means no graphics program, `d3` means no vertex stage, and `d12` means no compute shader. | Caution |
| `deswizzle` (default `auto`) | `auto` or `gpu` deswizzles block-linear texture uploads on the GPU when the pool can be imported and uses the CPU otherwise. `cpu` always uses the CPU. | `check` compares GPU results with the CPU implementation and waits for the GPU on each checked upload. | Caution |
| `dyn_delta` (default `1`) | Records only the pipeline dynamic states (cull mode, depth and stencil tests, vertex input, blend enables, equations and write masks, ...) whose values changed since the last draw in the command buffer, also across pipeline changes; `0` records the full set at every change of pipeline state, as before; `ab` alternates with the `ab` blocks. | Fewer commands per pipeline change on the render and recorder threads; a driver that loses dynamic state across pipeline binds would draw with stale state. `TOTK_TRACE=perf` prints the calls and commands per submission. | Caution |
| `feedback` | `0` samples a target that an earlier draw of the same pass wrote with no barrier; `restart` ends and restarts the pass behind a full barrier; otherwise the feedback-loop layout is used when the GPU supports it. | `0` brings back the old behaviour that the barrier fixed, so the picture can break in passes that read a target they draw into; `restart` costs extra passes. | Risky |
| `flush_span` (default `0`) | `1` copies one span from the lowest to the highest flushed address of a pool, as an older version did. | Copies far more data to the GPU in crowded towns: an estimated 30-50 ms of GPU time per large copy over PCIe 3.0 x8. | Caution |
| `freeze_idle` (default `60`) | Number of submissions a 2 MiB region stays unwritten before it is made read-only; `0` turns the freeze off. | A larger value keeps more regions writable and costs more write tracking; a write to a frozen region costs about 60 microseconds. | Caution |
| `acquire_wait` (default `0`) | `n` (1 or 2) makes the window acquire wait until the GPU has finished the frame presented n presents back, so the game never runs further ahead of the GPU. From PokeZ-ARecomp 69e79dd, where it stopped a device loss on slow GPUs (the culling counts ran ahead of the indirect draws). | Adds waiting time per frame; not yet tried on Z-A. | Caution |
| `demote` (default `0`) | `1` turns a shader's discard into a demote to a helper invocation where the GPU supports it, so the derivatives of the neighbouring pixels stay defined. From totk-pc-recomp fc87618, where it removed a light fringe on AMD. | Changes the compiled shaders; not yet tried on Z-A. | Risky |
| `lock_bad_owner` (default `0`) | `1` makes the guest's lock wait (svc ArbitrateLock) return InvalidHandle at once when the lock word names an owner handle that is no thread, as Horizon does, instead of waiting for ever. From nxnative 99f66ede. | A game that retries or spins on the error may behave differently; no known case in Z-A. | Risky |
| `null_getter` (default `1`) | `0` turns off the guard that gives zeros back when the game's getter f_70009e198c reads a missing object (a crash in the first DLC battle). From PokeZ-ARecomp 5a0926b. | Without it that crash returns. Windows only. | Safe |
| `present_wait` | `cpu` makes the present thread wait on the CPU for the acquired swapchain image before it submits, instead of leaving the wait to the GPU. From xcx-recomp 5a73dd0, where it removed paired frames with FIFO at the refresh rate. | Changes frame pacing; not yet tried on Z-A. | Caution |
| `shader_ahead` (default `0`) | `1` queues a program's vertex and fragment shaders for translation when the game creates the program (nvnProgramSetShaders), behind every draw's own translation, so its first draw finds them done. From Tera-recomp e919eb3, where it fixed an effect that was invisible the first time it played. | Uses translation workers while the game loads; not yet tried on Z-A. | Caution |
| `swapchain_images` | Number of swapchain images; unset keeps the driver minimum plus one. xcx-recomp found minimum plus two best with `present_wait = cpu`. | More images use more video memory and add latency. | Caution |
| `gpl_draw_build` (default `1`) | `0` leaves the missing shader libraries of a waiting draw to its background job instead of building them in parallel at once. | Draws whose pipeline is not ready are skipped meanwhile, until the job finishes. | Caution |
| `lib_prebuild_keep` (default `0`) | Number of recorded graphics shader library variants that stay in memory after the boot prebuild. | Each kept library costs 140-460 KB of memory; the driver cache already makes a rebuild cheap. | Caution |
| `minimal_layout` (default `1`) | `0` skips the compare against one-block tiles when a texture's memory layout is chosen. | The code calls it a negative control for fresh sessions; the comment does not say what the picture does. | Unknown |
| `mirror_gap` (default `2`) | Hot pools at most this many 2 MiB regions apart share one write-watch query. | Changes the number of queries per submission; negative values count as 0. | Caution |
| `movie_host` (default `1`) | `0` leaves every movie decoder to the game's own library. | The code comment says that library aborts at the first movie (written for the base project's first game), so the game stops at the first cutscene. | Risky |
| `movie_pace` (default `1`) | `0` hands every decoded movie frame over at the next present instead of when it is due. | Movies play at the game's frame rate rather than their own, so their speed no longer matches the sound. | Caution |
| `pcss_k` (default `0.5`) | Depth-to-penumbra factor of soft shadows at 100 percent, for tuning. | Changes how wide soft shadows blur; has no effect while `pcss` is `0`. | Caution |
| `astc_band` (default `1`) | A large ASTC texture is decoded on the GPU in bands of whole block rows, so its decode scratch (at most 20 MiB a band) comes from the upload scratch pool instead of a fresh device allocation. `0` keeps one piece per region, as before. | Fewer long frames when big textures stream in, most on integrated graphics; the decoded texels are the same. | Caution |
| `done_first` (default `1`) | The completion thread tells the game a frame is done before it frees that frame's resources, and destroys finished deferred objects (at most 16 a pass) outside the upload lock. `0` frees first, as before. Read at start. | Fewer and shorter hitches while new areas stream in, most on integrated graphics, where freeing memory takes long. Nothing is freed earlier than before. | Caution |
| `compute_unlocked` (default `0`) | `1` builds a compute pipeline a dispatch needs without holding the pipeline lock, so other threads go on finding and publishing pipelines meanwhile; a second request for the same shader waits for the one build. The dispatch itself still waits, so the first use of a new compute shader can still pause the picture. | Not yet tried in the game. | Caution |
| `pipe_cache_check` (default `1`) | Before the boot prewarm, builds 64 of the recorded pipelines and asks the driver whether it found them in `pipeline-cache.bin`. When it found fewer than two in five, the file is replaced by one built in this start and marked with `pipeline-cache.bin.rebuilt`; a marked file is not replaced again until a later check finds three in four. `0` turns the check off. | NVIDIA's driver can stop reading a cache file while the file stays the same size, and then every start compiles the same pipelines again (mkw-recomp measured 187 s against 33 s). The check costs 64 pipeline builds, short when the file is read. | Safe |
| `pipe_save_quiet` (default `1`) | `1` saves the pipeline cache at exit and, as a safety copy, after 3 s without a new pipeline and 30 min since the last save, or after 32 min; `0` saves every 20 s after new pipelines, as before. Either way a save is skipped when the cache has not grown since the last write or the load. Read at start. | Each save writes the whole cache (about 60 MB), so `1` keeps the writes to a few a session, away from bursts of builds; a crash loses up to 32 min of new pipelines from the cache file (their keys are still written every 2 s and rebuilt at the next start, before play). | Caution |
| `pipe_crash_guard` (default `1`) | When the driver's shader compiler crashes inside a pipeline build during play (Windows), the build is written to `pipeline-crash-skip.txt` with the GPU and driver version and is not handed to the driver again; on a pipeline worker the game goes on. `0` turns this off and the list is not read. | With `1` the draws of a listed pipeline are skipped (a failed optimised build keeps the fast-linked one); a new driver version builds the list again, and deleting the file does too. With `0` such a crash stops the game, as before. | Caution |
| `tex_raw` (default `1`) | A linear (not block-linear) texture is copied into its image on the GPU straight from the game's memory pool. `0` copies its rows on the CPU of the render thread, as before. A linear texture outside a live, aligned pool is still copied on the CPU. | Less render-thread work per linear texture upload; the GPU reads the rows over the bus instead. | Caution |
| `pipe_sync` | Any value other than `0` or empty stops graphics pipelines from being built in the background. | Pipelines are built on the render path, which causes stutter when new effects appear. | Caution |
| `push_stage` | `fs` pushes the descriptor set from the fragment stage instead of the vertex stage. | The log names the stage in use; the code does not say what changes in the picture. | Unknown |
| `rec_end` (default `1`) | `0` lets the submitting thread begin, end and submit a recorded part again, as older versions did. | On some AMD cards the GPU hangs or the scene turns green and then white when a submission is split. | Risky |
| `tex_vram_pressure` (default `90`) | Percent of the device-local memory budget above which released textures are dropped, 0 to 100; `0` is off. First those the game has overwritten with a later texture and left alone for 30 s, then those that can be uploaded again. | A low value drops textures sooner and re-uploads them; `0` keeps them and lets the card spill into system memory. Also a slider in the menu. | Caution |
| `txd_transpose` (default `1`) | `0` turns off the swap of gradient components for gradient texture samples. | Terrain textures turned across the screen show crawling patches again (found in the base project's first game; not verified for Z-A). | Caution |
| `ub_overlay` (default `1`) | `0` copies each uniform update inside a pass into its buffer at once, ending the pass with a full barrier; `ab` alternates with the `ab` blocks. | With `0` scenes with many updated blocks (heavy outdoor scenes) take longer on the GPU; `TOTK_TRACE=perf` prints how many updates stayed in their pass. | Caution |
| `ub_overlay_out` (default `1`) | `0` copies each uniform update between passes into its buffer at once, behind a full barrier of its own; `ab` alternates with the `ab` blocks. Needs `ub_overlay`. | With `0` a run of updates before a pass costs a full GPU barrier each; `TOTK_TRACE=perf` prints how many updates between passes were overlaid. | Caution |
| `ubo_snapshot` (default `1`) | `0` binds live memory for uniform blocks; `ab` alternates with the `ab` blocks. | Without snapshots late draws read another object's matrix, so objects can be drawn in the wrong place. | Risky |
| `usnap_early` (default `1`) | With `TOTK_REPLAY_ASYNC=1`: `1` copies the uniform blocks where the game submits, `0` at the replay as before, `ab` alternates with the `ab` blocks. | Copied late, a submission binds blocks the game already rewrote. | Caution |
| `usnap_verify` (default `0`) | `1`: every early copy is compared with guest memory when the replay installs it, and a line reports how many regions the game rewrote after the submit. | Costs one pass over the copied bytes per submission; diagnostics only. | Safe |
| `vk_no_float64` (default `0`) | `1` clears the 64-bit float feature, so the translator lowers FP64 to FP32. | Shaders change, so the shader cache entries for it are made again; precision of FP64 shaders drops. | Caution |
| `vk_no_host_import` (default `0`) | `1` leaves `VK_EXT_external_memory_host` off even when the GPU has it, so the game takes the path of a GPU without it: every CPU-visible pool gets shadow storage, as under Wine. For testing that path. | Shadow storage costs CPU copies before each submission and more memory than imports. | Caution |
| `vk_ssbo_align` (default unset) | Power of two that storage buffer offsets are treated as needing, to test the unaligned path. | The translator and the draw code round storage offsets down to it; shaders are translated again. | Caution |
| `vk_subgroup` (default `32`) | Subgroup size to pin where the driver allows it. | A value other than 32 changes what the translator is told about the GPU, and shaders are translated again. | Caution |
| `vram_headroom` (default `1`) | `0` turns off the spare half-block of video memory that a background thread keeps per memory type. | Texture allocations on the render thread can wait for a new block again. | Caution |
| `vs_outs` | `all` declares all 32 vertex shader output locations; otherwise only the union of the paired fragment inputs. | Larger vertex shaders and new pipelines; unwritten outputs read the same as before. | Caution |
| `wb_exact` (default `1`) | `0` decides write-back of GPU-written textures by page only. | A target that shares a page with data the CPU writes can go unwritten, so a label drawn by the GPU can blink (seen in the base project's first game). | Caution |
| `wb_merge` (default `1`) | `0` copies GPU-written ranges back as plain copies instead of writing word by word the words that changed. | In mirror memory mode the GPU's copy can overwrite words the CPU wrote, which broke effects such as falling rain and splashes in the base project's first game. | Caution |
| `prop_distance` (default `1`) | Legends Z-A 2.0.2: `2`, `3` or `4` make rocks, pots and other small objects appear that many times farther from the player than the game does (about 70 m). Ported from LZA-Recomp (MIT, MrWifi1143), `za_props.c`. Restart the game after changing it. | About 1 ms of frame time at `2` and 2 ms at `4`, up to 0.2 GB of memory (one spot in Lumiose). | Off by default; little play testing. |
| `building_distance` (default `1`) | Not in the F1 menu: it costs frame rate and the difference far away is hard to see. Legends Z-A 2.0.2: `1.5`, `2` or `3` keep the real buildings of Lumiose loaded farther from the player, in place of the simple models: about 4 of the 25 city blocks at `1`, up to 9, 16 and all 25. Ported from PokeZ-ARecomp (MIT), `za_blocks.c`. `TOTK_ZA_BLOCK_LOG=1` logs each block. Restart the game after changing it. | Costs memory and draw calls; not measured yet. | Experimental |

## Motion vectors and DLSS

| Setting | What it does | Effect of changing it | Safety |
| --- | --- | --- | --- |
| `dlaa_decal_fix` (default `0`) | `1` with DLSS upscaling: draws with the scene depth that come after the first small pass keep the camera jitter until DLSS has run. | Stops the flicker of flat transparent marks on floors. | Caution |
| `dlaa_jitter` (default `1`) | `0` turns off the camera jitter fed to DLSS. | DLSS gets no jitter between frames; a test setting. | Caution |
| `dlaa_maskdebug` (default `0`) | `1` shows the reactive mask in place of the picture. | The frame shows a debug image while it is set. | Caution |
| `dlaa_mv` (default `1`) | `0` sends zero motion vectors to DLSS. | DLSS sees no motion, so moving content can smear; a test setting. | Caution |
| `dlaa_mvdebug` (default `0`) | `1` shows the motion vectors in place of the picture, x in red and y in green. | The frame shows a debug image while it is set. | Caution |
| `dlaa_survey` (default `0`) | `1` logs what is drawn into the light target that DLSS reads. | Adds log output and per-draw work. | Caution |
| `dlaa_times` (default `0`) | `1` times the DLSS passes on the GPU. | Adds GPU timestamps and log lines. | Caution |
| `scene_upscaler` (default `off`) | In the menu: Game tab, Experimental. `fsr3` runs AMD FSR 3.1 on the 3D scene in place of NVIDIA DLSS, on any GPU; `off` keeps the NVIDIA DLSS / DLAA path. Restart the game after changing it. | Uses the FidelityFX SDK 1.1.4 path (MIT, `runtime/third_party/FidelityFX/`); tested on NVIDIA only. | Experimental |
| `fg_inputs` (default `0`) | `1` copies, each frame with the scene, what a frame generator needs: the scene depth (as R32F), DLSS's motion vectors, the camera (with the projection, near, far and field of view taken out of Z-A's view-projection), and the picture before the HUD is drawn, also through the present's own crop and scale. Needs `dlaa` on. No frame generator reads it yet. | A few full-screen copies on the GPU each frame; the picture on screen does not change. | Safe |
| `fg_inputs_dir` | Folder for the `fg_inputs_dump` files; the default is the working folder. | Only moves the output. | Safe |
| `fg_inputs_dump` | Frame number; with `fg_inputs = 1`, the first frame with the scene from that present on is written as `fg_<frame>_depth.f32`, `_mv.f16`, `_hudless.png`, `_window.png` and `_meta.txt` (`tools/fg_inputs_view.py` turns the raw files into pictures). | The present waits for that one frame's copy; one hitch. | Safe |
| `fg_inputs_show` (default `0`) | With `fg_inputs = 1`: `1` shows the picture without the HUD in place of the frame, to check that the HUD is gone and nothing else is. | The HUD disappears from the screen while it is set; a test setting. | Caution |
| `framegen` (default `0`) | NVIDIA DLSS Frame Generation through Streamline (roadmap 4.2): `1` only loads Streamline and logs whether DLSS-G is supported here; `2`, `3`, `4` show that many frames per frame the game renders (`fg_inputs` is turned on by it). Needs an RTX 40/50 card, hardware-accelerated GPU scheduling on in Windows, V-Sync off (`vk_present = immediate`), DLAA or a DLSS mode on, and the player's own Streamline files next to the exe: `sl.interposer.dll`, `sl.common.dll`, `sl.dlss_g.dll`, `sl.reflex.dll`, `sl.pcl.dll` (Streamline 2.14 or later) and `nvngx_dlssg.dll`; none is shipped. Without the files it logs one line and runs as before. OBS's Vulkan capture layers are switched off for the process while it is on (`TOTK_FRAMEGEN_OBS=1` keeps them; they fault under DLSS-G). `TOTK_FRAMEGEN_VERBOSE=1` adds Streamline's own log. DLSS-G generates nothing while the game window is not the foreground one; `TOTK_FRAMEGEN_ASSUME_FOCUS=1` (a test setting for runs on a second monitor) answers Streamline's focus check with the game window. Restart the game after changing `framegen`. The log line `framegen: ... frames shown per second for ... rendered` counts what the display got against what the game drew; Lumen's own fps counter sees rendered frames only. | The frame generator adds latency (Reflex is on) and can smear fast motion and the HUD's edges. | Experimental |
| `framegen_assume_focus` (default `0`) | `1` answers Streamline's focus check with the game window, so DLSS-G keeps generating on a window that is not in the foreground. | A test setting for runs on a second monitor. | Caution |
| `framegen_keep` (default `1`) | DLSS-G keeps its resources while it is paused (menus and other frames without the 3D scene), so turning it back on does not load it again and does not pause the game for about 0.2 s. `0` releases them. | About 370 MB of video memory stays in use while DLSS-G is paused (measured at 2560x1440). | Safe |
| `framegen_obs` (default `0`) | `1` keeps OBS's Vulkan capture layers while `framegen` is on. | The layers fault under DLSS-G, so the game can crash. | Caution |
| `framegen_verbose` (default `0`) | `1` adds Streamline's own log. | Adds log output. | Safe |
| `dlss_reactive` (default `0`) | `1` builds a reactive mask for DLSS where it ran. | Changes how DLSS blends moving areas; a test setting. | Caution |
| `mv_check` | Frame interval; every that many DLSS frames copies the light target and motion images to host memory and logs how well the vectors explain the picture. | Costs a GPU-to-host copy and a comparison on the completion thread at each interval. | Caution |
| `mv_survey` (default `0`) | `1` notes the uniform blocks of each scene draw and compares them with those of earlier frames. | Adds per-draw work and log output. | Caution |
| `mvobj_all` (default `0`) | `1` also lists draws for object motion that read no object blocks (terrain and grass). | More draws are checked and listed, which costs time. | Caution |
| `mvobj_banks` (default `0`) | `1` logs which words of the other uniform banks changed for each scene draw. | Adds log output and per-draw work. | Caution |
| `mvobj_equal` (default `0`) | `1` uses an EQUAL depth compare for the object motion pass, for comparison. | Changes which pixels get object vectors; the code comment names the default as the one that hides objects behind nearer geometry. | Caution |
| `mvobj_exact` | Hex bank mask; only draws whose position uses exactly these banks get object motion. | Fewer draws get object vectors, so their motion falls back to the camera's. | Caution |
| `mvobj_exec` (default `1`) | `0` lists object motion draws but never records them. | Objects get camera motion only. | Caution |
| `mvobj_noc4` (default `0`) | `1` draws again positions that have no scene camera bank. | Those draws get this frame's view, so they can show wrong motion. | Caution |
| `mvobj_only` | Hex bank mask; only draws whose position reads no bank outside the mask get object motion. | Fewer draws get object vectors. | Caution |
| `mvobj_times` (default `0`) | `1` adds timings to the object-motion summary. | The clock reads themselves cost frame time. | Caution |
| `mvprev_check` (default `0`) | `1` verifies the stored first bytes of each previous-frame table entry. | The code comment measures 3.6 ms per frame. | Caution |
| `mvprev_grow` (default `1`) | `0` keeps only three banks in the previous-frame tables. | Object motion that depends on the other banks is no longer tracked. | Caution |
| `mvprev_skip` | Hex bank mask of banks left out of the previous-frame copy, replacing the default. | Different banks are tracked, which changes object motion. | Caution |
| `mvprev_trust` | Hex bank mask of banks whose found previous-frame copy is taken without the check. | A copy that does not match is used anyway, which can give wrong motion. | Caution |

## Scheduling and host

| Setting | What it does | Effect of changing it | Safety |
| --- | --- | --- | --- |
| `app_pool` | Size in bytes of the guest application memory pool; accepts decimal or `0x` hex. | The default depends on the resolution settings; `0` stops the start with a message, and too small a pool leaves the game without memory. | Risky |
| `proc_tune` (default `0`) | Windows: `1` runs the game at above-normal priority with a soft working-set floor (a quarter of the RAM, at most 4 GiB), so background programs cannot page it out. From totk-pc-recomp b990fb7. | Other programs get less time while the game runs. | Caution |
| `audio_off` | Any value mixes audio without opening an output device. | The game runs in silence and reports two channels; same as `audio = none`. | Caution |
| `ngx_bg` (default `0`) | In the menu: Screen tab, "Faster DLSS start". `1` brings NVIDIA's NGX (DLSS) up on its own thread instead of inside the graphics start, and the first use of DLSS waits for it. Only acts with `dlaa` on. | The game starts about 2.5 s sooner on an RTX 5060 Ti (first picture about 1.6 s sooner). | Caution |
| `host_libc` (default `0`) | `1` runs the sdk's memset, memmove, memcmp, strlen, strcmp and strncmp as host code instead of the lifted ARM code, and memcpy's short copies take a faster path; `check` runs both and logs any difference (`libc check:` lines); `ab` switches them with the `ab` blocks. | Less CPU time on the game's threads where it helps; `check` is slower than `0` and is for testing only. The log line `libc:` at start says whether the sdk exports each function. | Caution |
| `one_per_core` (default `0`) | `1` keeps the process on the first logical processor of each physical core; `ab` switches it with the `ab` blocks. | Busy threads stop sharing a core with a sibling thread, which can help or hurt on the CPU; it only applies when the CPU has hyperthreads. | Caution |
| `reexec` | Counter of address-space retries that the runtime sets itself when it starts the process again. | The counter is cleared when the window is recreated; a value of 20 or more stops the start with a fatal error. | Risky |
| `restart_wait` | Set by the runtime when it restarts itself; names the old process by id and creation time so the new process waits for it to exit. | Meant for the runtime's own use; the code does not describe a manual value. | Unknown |
| `spin` (default `1`) | `0` makes a guest thread that polls memory keep its virtual core. | Polling threads can starve the thread whose item they wait for, so frames can stall. | Caution |
| `spin_handoff_us` (default `50`) | Microseconds a polling wait lasts before it gives its virtual core to a waiting thread. | A shorter value hands cores over sooner; a longer one keeps them longer. | Caution |

## Environment variables only

These are read straight from the environment. `lumen.ini` has no key for them.

- `LUMEN_CONSOLE` (or `TOTK_CONSOLE`), set to anything but 0: keeps the console window that the game otherwise closes or does not open.
- `LUMEN_PYTHON=<python.exe>`: the Python that runs the first-start shader preparation; without it, `python` from PATH. The launcher sets it.
- `TOTK_LOAD_TRACE=1`: every log line starts with the milliseconds since process start, and a `load:` line every 100 ms gives cumulative CPU, RomFS read, texture, pipeline and shader translation times and the frame count.
- `TOTK_HANG_HOST=0`: turns off the host part of the hang report. By default, when the game stops presenting for 3 s, a `hang: host sample` line says what the replay, present and window-system threads were last doing and the last accepted `vkQueuePresentKHR`, and after the guest threads the host call stack of every thread is logged (again after 30 s).
- `TOTK_MOUSE_LOOK=0`: turns off the Z-A mouse look, so the mouse only drives the virtual right stick.
- `TOTK_CRASH_SELF_DUMP=<file>`: on a crash, writes a minidump (with the data segments) to that file.
- `TOTK_FIRST_FAULT_FILE=<file>`: appends the first exceptions of the process to that file, with registers and stack words.
- `TOTK_WATCH_FN=0x<address>,...`: logs the first entry of each listed game function with its caller (up to 16).
- `TOTK_PREP_SPLASH_MONITOR=secondary`: shows the first-start progress window on the second monitor (for test runs).
- `TOTK_ZA_HIGHFPS=1` (Z-A 2.0.2, experimental, off): lets the frame limit (`fps_limit`) go above 60. The pacer holds frames to the limit, the world step follows the real time (a port of LZA-Recomp's `real_step` with catch-up), scripted scenes run at 60 and cutscene timelines are scaled to the real time. Checked up to 144; do not use it above that. See `docs/za-frame-timing.md`.
- `TOTK_ZA_NPC_ANIM=full|game` (Z-A 2.0.2, default `game`): `full` gives every NPC a new pose each frame instead of once in 60 frames (a CPU cost, measured in `docs/za-frame-timing.md`); `game` keeps the game's own behaviour.
- `TOTK_ZA_CATCHUP_MS=<ms>` (default 250): how much of a long frame's time the real-time step makes up over the next frames; a longer debt is dropped (made up faster it would show as the world running fast).
- `TOTK_ZA_SCENE60=0`, `TOTK_ZA_SCENE60_SECONDS=<s>` (default 4): with `TOTK_ZA_HIGHFPS`, scripted scenes (Hotel Z room 202 locks up above 60) run at 60 from the first scripted call to this long after the last; `0` turns it off.
- `TOTK_ZA_CUTSCENE_SPEED=0`: with `TOTK_ZA_HIGHFPS`, leaves the cutscene timelines at the game's own advance per update.
- `TOTK_ZA_TRACE_JSONL=<file>` (Z-A 2.0.2): writes one JSON line a second: presents, the loading flag, the step table, the world clock, the sum of the steps written and the calls per time channel and index (`tools/za_timing_summary.py` reads it). A relative path is next to the executable. The calls come from the hook at `0x7001B29778`.
- `TOTK_ZA_WORLD_START_FRAMES=<n>` (default 30): the Z-A world clock starts this many presents after the last load sign (the loading flag up, or 250 ms between presents). `TOTK_ZA_WORLD_FALLBACK_S=<s>` (default 60): with no load sign at all, it starts this long after the guest started. `TOTK_WORLD_CLOCK_NOPLAYER=1` still starts it at the first present.
