# Z-A 2.0.2: frame timing, world clock, 120/144 fps

Code: `runtime/frame_rate.c` (the `za_*` functions), `runtime/za_timing.h` (the arithmetic, tested by
`tests/za_timing_check.py`). Everything above 60 is behind `TOTK_ZA_HIGHFPS=1` and off by default. Measurements were taken
on 2026-12-15 on one PC (RTX 5060 Ti, two test copies at most, the `prof-lumen-diag` profile and the recorded route
`input-follow.txt`). The route is not deterministic between runs: compare means over several runs, not single seconds.

## How the game's clock works (checked in the generated code, not yet in Ghidra)

- The game steps its world by a period read from a table at `main+0x3393e20` (`[0]` 16666667 ns for its 60 mode, `[1]`
  33333334 for 30). Our fps60 patch (`recomp/patches-v202.txt`, site `1b296d8`) sets the frame mode to 0 (every vsync).
- At `0x7001B29778` (`mov w2, w20` before the call to the timer fill function `0x70029f4214`) `w20` is the table index
  and `w22` the channel; `recomp/gen.py` calls `rt_za_trace_step` there. A run of 135 s at 60/120/144 fps gave 11
  channels (0..10), all with index 0, each called once per present (`calls_per_present` 1.0), and `bad` = 0: the
  reading is right. Because every channel is called once per present, the calls alone do not single out the "world"
  channel; what matters is that `calls_per_present x step written` is the game's step per real second.
- The loading flag is the byte at `main+0x610b980`. In the first runs it was never seen up at a present (the game does not
  present while it loads): a load shows as a gap of 250 ms or more between presents.
- Above 60 the step written under the flag is the nominal period, so frames longer than it slow the game down for as
  long as the flag is up. `TOTK_ZA_FLAG_REALSTEP=1` (default off) writes the running average of the real frame
  time instead, with the flag up or down (a battle runs with it down, and a step that jumps from frame to frame left the
  player stuck after rolls). The `frame rate: Z-A flag up ...` log line gives the game's speed for each flagged span.
- `0x7001B29778`, `0x7001b296d8`, `0x70029f4214` and the other hook sites exist as lifted functions
  (`tools/verify_za_fps_sites.py --gen <generated dir>`; run on the integration tree: 8 sites, 0 problems). What the code
  at the sites does was taken from LZA-Recomp and from the call at `0x7001B29778` running; a Ghidra read of the table at
  stage 0 of the task is still to do for `0x700102d380`, `0x7001517e30`, `0x7000ae3cb0` and the NPC gates.

## World clock (`frame_step_world_us`, `@ms` in input scripts, `--seconds`, `TOTK_SHOTS=w`)

The Z-A clock sums the step the host wrote at each present while the flag is clear (game time, as in TotK). It starts
`TOTK_ZA_WORLD_START_FRAMES` (30) presents after the last load sign, or `TOTK_ZA_WORLD_FALLBACK_S` (60) seconds after the
guest started when no load sign was seen; `TOTK_WORLD_CLOCK_NOPLAYER=1` still starts it at the first present. Events
(`start`, `gap`, `pause`, `resume`) go to the log and to the JSONL. Known limit: the title screen is not told apart from
the world, so a run with no load gap at all starts the clock by the fallback timer, not at the end of a load.

## Measured (solo = no second copy running)

| Configuration | present rate mean / p5 / p50 / max | channel step per real second | world clock / wall |
|---|---|---|---|
| 60 (`npc=game`, control) | 58.4 / 52.0 / 60.0 / 60.7 | 0.992 | 0.992 |
| `TOTK_ZA_HIGHFPS=1`, limit 120 | 64.0 / 56.6 / 65.0 / 71.6 | 0.993 | 0.997 |
| `TOTK_ZA_HIGHFPS=1`, limit 144 | 83.2 / 60.0 / 87.2 / 89.6 | 0.993 | 0.997 |
| 60, `TOTK_ZA_NPC_ANIM=full` | 43.5 / 10.1 / 46.7 / 60.0 | 0.954 | 0.950 |

- The pacer holds 120 and 144 on the light scenes (the title: 120.0 and 144.0 fps in the log) and the game does present
  above 60; on the route it is limited by the CPU/GPU, not by the pacer (the two limits' means differ because the route
  runs differently each time). The step follows the real time: the game's step per real second stays at 0.99 while the
  rate varies between 55 and 90 fps. The experiment of stage 4 (pacer only, step untouched, expecting 2.0e9) was not
  run separately: stage 5 was built straight after and the result above is what it gives.
- `TOTK_ZA_NPC_ANIM=full` costs about 15 fps on the route (58.4 to 43.5 mean, p5 10 fps). It stays off by default; it is
  too expensive on a crowd for a default. The poses are right, the cost is the game's pose evaluation of every NPC every frame.
- The timeline hook fired on the route (`[za] timeline 0 -> 1.94 (was 1, step 32.4 ms)`: a player updated every 32 ms is advanced by the real time since its last update); the NPC gates and the scene60 hooks ran without faults (scene60 was not triggered on the route).
- Not measured: the cutscene durations (needs a save at the opening), Hotel Z room 202, the start of a battle ("You are
  challenged..." taking A at once), physics at 240. The unit test covers the arithmetic only
  (`tests/za_timing_check.py`: the steps add up to the real time at 60/120/144, a 40/80 ms hitch is made up, a 3 s stall
  is a load and only 250 ms of it is made up (default `TOTK_ZA_CATCHUP_MS`), no step above 33.3 ms, timeline scaling 0.5 at 120 and 0.4167 at 144,
  players the game steps by time are left alone).

## Menu

The menu (F1, Game tab) has a switch for it in the Experimental group, "Above 60 FPS"; with it on, the frame limit
row offers 90, 120, 144 and the monitor's rate. The switch is read at start, and the row says so until the restart.

## Behaviour change at 60 (intended)

On Z-A the world clock now runs by default (before, `world_us` stayed -1 without `TOTK_WORLD_CLOCK_NOPLAYER=1`), so `@ms` input scripts, `--seconds` and `TOTK_SHOTS=w` work. Old replays that relied on the clock never starting can play differently.
