# Controls

Input comes from the first SDL3 gamepad, the keyboard and the mouse, merged into one Switch controller (`runtime/input.c` gathers them; `runtime/input_actions.c` resolves them through the binding tables, checked without a device by `tests/input_actions_check.c`). Buttons are ORed; each stick takes the source with the larger deflection (gamepad, then keyboard, then mouse; a tie keeps the earlier one). Keys and mouse buttons count only while the game window is in the foreground. The gamepad is the first one SDL lists and stays in use while it is connected; when it goes away the game sees a released pad at once, its rumble stops, and the next connected pad is taken within a quarter second without a restart (`runtime/input_gamepad_sdl.c`, checked on SDL virtual gamepads by `tests/input_sdl_virtual_check.c`). Each pad's six-axis orientation starts over. While another program's window is in front (Windows), the gamepad does nothing: buttons, triggers, sticks and motion read as released, and a button still held when the game is back does nothing until it is released. `pad_background = 1` (the *Gamepad in the background* row on the Controls tab) keeps it playing; a test run's virtual gamepad (`TOTK_TEST_PAD`) and scripted input are not affected. The log names the pad's family (Xbox, PlayStation, Nintendo, Steam, generic: from SDL's type, else from its face labels), face labels, rumble and sensors. `TOTK_INPUT=none` disables both (automated runs). The `TOTK_*` names are the base project's environment variables and still work; `LUMEN_*` is the same name with the new prefix (`LUMEN_INPUT`, `LUMEN_PAD_LAYOUT`, ...). The same settings can be set in `lumen.ini` next to `lumen.exe` (`input = none`, `motion = 0`, `rumble = 0`); the environment overrides the file. `TOTK_RUMBLE_STRENGTH` is the rumble strength in percent (0 to 300, default 130; 0 is the same as `rumble = 0`). `TOTK_RUMBLE_CURVE` is the exponent applied to the amplitude before the strength (0.2 to 1.5, default 0.6; lower makes weak pulses stronger, 1 is linear). `TOTK_RUMBLE_TRIGGERS=1` also drives the impulse triggers of an Xbox pad.

Which of these are checked against Pokémon Legends: Z-A: the mapping tables, the pad layouts, remapping and the window keys are the port's own code (`runtime/input_map.c`, `runtime/input_win.c`) and do not depend on the game. What each Switch button does inside Z-A is not described here (not verified). Features that hook the camera or menus of the base project's first game are not available for Z-A; each section below says so.

`TOTK_PAD_LAYOUT` (`pad_layout`, the *Button layout* row on the Controls tab, live) picks which face button is Switch A:

- `nintendo`: by position, as on a Switch (the table below).
- `xbox`: south A, east B, west X, north Y, as an Xbox pad labels them; on a PlayStation pad cross is A, circle B, square X, triangle Y.
- `auto` (default): `nintendo` for a pad whose east button SDL reports labelled A (Switch Pro Controller, Nintendo-layout pads), `xbox` for the others.

The log names the layout in effect (`input: gamepad layout ...`); the menu shows it under *Automatic*. Which controller's buttons the game's prompts show is `TOTK_PROMPTS` (see Xbox button prompts below). An old `pad_layout = xbox_prompts` line is read as `pad_layout = nintendo` with `prompts = xbox`, and the menu writes it that way.

| Switch | Gamepad (by position, Nintendo layout) | Keyboard and mouse |
|---|---|---|
| Left stick | left stick | W A S D |
| Right stick | right stick | mouse; arrow keys as a second source |
| Y | west | left mouse button, T |
| ZL | left trigger (over 50%) | right mouse button, Z |
| ZR | right trigger (over 50%) | F, X |
| X | north | Space |
| B | south | Left Shift |
| A | east | E |
| L | left shoulder | Q |
| R | right shoulder | R |
| Left stick click | left stick click | Left Ctrl |
| Right stick click | right stick click | C |
| D-pad left, up, right, down | D-pad | 1 2 3 4 |
| Plus | Start | Tab |
| Minus | Back | M |

The table is the default of `input_map` in `runtime/input_map.c`. What each Switch button does in Pokémon Legends: Z-A is the game's own mapping and is not listed here (not verified). The key defaults were chosen for the base project's first game, so they may not suit Z-A; remap them (Remapping, below).

Esc is not bound to a Switch button; it opens the settings menu and releases the mouse cursor (see Mouse camera). Z and X duplicate ZL and ZR so menu pages turn with two neighbouring keys; the menu tabs (L, R) are Q and R. T duplicates Y. The mouse wheel is unbound. The bindings are the tables of `input_map` in `runtime/input_map.c`: the keys (platform-neutral key ids) and one gamepad table per layout (gamepad inputs by position); `runtime/input_win.c` translates Win32 virtual keys and SDL buttons. A further key, G, is bound to `SHAKE` (see Remapping): it swings the right stick left and right, which the base project's first game used for one of its abilities; nothing in Z-A is known to use it.

## Xbox button prompts

`TOTK_PROMPTS` (`prompts`, the *Button prompts* row on the Controls tab, live for Z-A) picks the controller whose buttons the game's prompts show: `nintendo` (default) keeps the game's own, `xbox` shows an Xbox controller's, `pc` the keyboard and mouse (PC button prompts, below), `ps` a PlayStation pad's (PlayStation button prompts, below), `auto` the controller in use (Automatic prompts, below).

Z-A keeps its UI in `arc/data.trpfs`, which a RomFS overlay cannot patch in parts, so its prompts are replaced at run time (see PC button prompts). The Xbox prompts are the tables `ui-icons-xbox.bin` (by position, `pad_layout = nintendo`: A shows B, X shows Y) and `ui-icons-xbox-label.bin` (`xbox` or `auto`), drawn by `tools/make_za_icons.py` like the others; the setup draws all five tables (see PC button prompts).

For the A, B, X and Y letters the rule is the same in every style: a prompt names the button that the pad layout presses. `pad_layout = nintendo` plays an Xbox pad by position: the right button, labelled B, does Switch A, and the bottom one, labelled A, does Switch B, so the prompts swap A with B and X with Y. `xbox` and `auto` put Switch A on the button labelled A, and the letters stay.

| Switch | `nintendo` layout | `xbox` or `auto` layout |
|---|---|---|
| A, B, X, Y | B, A, Y, X | A, B, X, Y |
| L, R | LB, RB | LB, RB |
| ZL, ZR | LT, RT | LT, RT |
| Plus, Minus | Menu, View | Menu, View |
| D-pad | cross | cross |

**Z-A move diamonds.** Z-A shows which button plays a move only by the move's place in a diamond, and it draws the places of the Switch buttons (A right, B bottom, X top, Y left). On a pad played by label `tools/make_za_places.py` writes copies of the player's own battle, menu, box, bag, status and move-learning layouts with the places exchanged (A bottom, B right, X left, Y top) into `romfs-places-xbox/` next to `romfs-index.bin`. The runtime loads that folder at start when `pad_layout = xbox`, or with `auto` when the gamepad connected at start has no Nintendo labels or there is none; `nintendo` (and `auto` with a Switch Pro Controller) keeps the game's own diamonds. The launcher's *Controls* page has the same *Button layout* row. A change while the game runs moves the buttons at once but the diamonds only at the next start. The folder's files leave `arc/data.trpfd` as a mod's do.

The setup runs it (`--ooz-consent` is needed, as for the button prompts), and the launcher runs it again before every start: `python tools/make_za_places.py --game-dir <game folder>` reads `lumen.ini`, and writes anew only when the RomFS, the tool, the language or one of the enabled mods' archives changed (`logs/places.log` says which of the two happened). Starting `lumen.exe` without the launcher, and *Restart now* in the F1 menu, skip that step: after changing mods, the language or the game, start the game from the launcher or run the command yourself. A mod the runtime turns off for its ExeFS patches is still read by the tool: the screens whose archive it has keep the Switch places. Delete the folder to get the game's places back.

By hand: `python tools/make_za_places.py <romfs.bin> <index.json> <folder of romfs-index.bin> [--ooz FOLDER] [--mod ROMFS_ROOT ...] [--lang eng]`. `--mod` names the RomFS root of an enabled mod that has these archives (a translation), the winning mod first: its file is edited and served over it while it stays the same, otherwise the mod's file wins. `--lang` is the suffix of the game's language archives (`eng`, the default, `fre`, `ger`, `ita`, `spa`, `ltm`, `kor`, `sch`, `tch`, `jpn`; a mod that translates into another language takes the suffix it replaces, `eng` for the Russian ones). It decides what goes into the archive without a suffix: that one holds Japanese text images, and the game shows them once the file lies loose.

The prompts are part of the game's textures, so they follow the layout and not the bindings. A button remapped with a `bind_` line or on the Controls tab keeps the prompt the game draws for it, which then names the wrong button. Use replaced prompts with the default bindings. The prompt images are swapped at texture upload, so a change of `prompts`, `pad_layout` or the controller shows without a restart; only the move diamonds wait for the next start.

The game's own prompts stay, with a note under *Button prompts*, when the files of the chosen style are missing or fail their check, when a `romfs_mods` folder replaces one of their files, or at a game resolution of another shape than 16:9 (*off at a game resolution not 16:9*; that last rule belongs to the RomFS-overlay styles and is not verified for Z-A's icon tables).

## PC button prompts

`prompts = pc` (*PC* on the *Button prompts* row) shows the key or mouse button the default keyboard bindings press each Switch button with, whatever the pad layout. For Z-A the prompts are small button textures (`icon_key_*` images of the game's UI layout archives, plus two menu tags with a button baked into the picture, `main_menu_guide_icon_00` and `_01`, where only the button is redrawn). `runtime/ui_icons.c` matches each texture the game uploads by an FNV-1a 64 hash of its storage and substitutes a replacement of the same layout and size from a table file, `ui-icons-pc.bin`, next to `romfs-index.bin` (`TOTK_UI_ICONS` names another file; `TOTK_ICON_LOG=1` logs every small BC4/BC5 texture the loader sees). The table is made by `tools/make_za_icons.py`: `survey` reads the game's UI archives from your own RomFS (it needs the Oodle decompressor, ooz) and `make <survey.json> pc <out.bin>` draws the images; nothing of the game is in the script. The setup (`installer/prepare_za.py`) runs `make_za_icons.py all` after the build when ooz is there (`--ooz-consent`): it writes `ui-icons-pc.bin`, `-ps`, `-ps-label`, `-xbox` and `-xbox-label` next to `romfs-index.bin`, deletes its survey (the only file with the game's bytes) and keeps `ui-icons.stamp`, so a rebuild with the same script and RomFS skips it. A failure there leaves the game's own prompts and does not fail the setup; `--no-prompts` skips the step.

| Switch | Prompt |
|---|---|
| A, B, X, Y | E, Shift, Space, left click |
| L, R, ZL, ZR | Q, R, right click, F |
| Plus, Minus | Tab, M |
| D-pad | 1 (left), 2 (up), 3 (right), 4 (down) |
| Left stick, its press | W A S D, Ctrl |
| Right stick, its press | the mouse, C |

These are the `KEYS` of `tools/make_za_icons.py`, the same keys as the default bindings above. Like every replaced prompt they follow the defaults and not your `bind_` lines.

## Automatic prompts

`prompts = auto` follows the controller in use (`input_prompts_style` in `runtime/input_map.c`): a PlayStation pad gets the PlayStation prompts, an Xbox pad the Xbox ones, a Steam pad the Xbox ones when it is labelled like an Xbox pad; a Nintendo or unknown pad keeps the game's own. When another pad connects, the prompts change without a restart (`runtime/ui_icons.c`); while none is connected the last style stays, and before the first one the game's own. The face letters follow `pad_layout` as for a set style. The log says which style `auto` took (`ui icons: prompts ... (auto, ...)`).

## PlayStation button prompts

`prompts = ps` uses `ui-icons-ps.bin` (a PlayStation pad by position: the Switch A, the east button, is Circle) with `pad_layout = nintendo`, and `ui-icons-ps-label.bin` (by label: A is Cross) with `xbox` or `auto` (`ui_icons_style_for`). L, R, ZL, ZR, Plus and Minus become L1, R1, L2, R2, Options and Create; the sticks' presses L3 and R3. They are made by `make_za_icons.py make <survey.json> ps <out.bin>` or `ps-label`, with the same notes as the PC table.

## Window keys

| Key | Gamepad | Action |
|---|---|---|
| F1 or Esc | Minus and Plus together | open or close the settings menu; the game gets no input while it is open |
| F10 | L3 + R3 (both stick clicks) | performance overlay: off, frame rate, full panel |
| F11 | | borderless fullscreen on or off, saved to `lumen.ini` |

The Minus+Plus combo never reaches the game. In the menu the arrow keys, the D-pad or the left stick move, Enter or A selects, Q and E or L and R switch tabs, Esc or B goes back (Switch button names, as in the table above).

## Remapping

The *Controls* tab of the settings menu lists, under the button layout, every Switch button, the eight stick directions the keys drive (movement and camera) and the shake key, each with two key cells and a controller cell. Select a cell, press A or Enter, then press the new key, mouse button or controller button; Esc or five seconds without a press cancel, and a controller button cancels a key cell. Delete, Backspace or X clears the selected cell. A key another action has moves to the new one (the description names the action it left); a controller button swaps with the one it replaces. A remapped controller button is physical: from then on the face buttons (A B X Y) stay where they are in both layouts, until the buttons are put back as the layout in use has them or *Reset all buttons* is chosen. F1, F8, F10, F11 and Esc cannot be bound (the menu, the flight recorder and the window keep them). Punctuation keys are named by their place on a US keyboard; the menu shows the character the keyboard layout in use puts there.

The tab writes `lumen.ini` lines, one per Switch button or stick direction: `bind_<button> = <entry>, <entry>, ...`. The button is `A B X Y L R ZL ZR PLUS MINUS LEFT UP RIGHT DOWN LCLICK RCLICK`, or a stick direction `LSTICK_LEFT LSTICK_UP LSTICK_RIGHT LSTICK_DOWN` (movement, W A S D by default) and `RSTICK_...` (camera, the arrow keys), or `SHAKE` (keys only, G by default). An entry is `pad:<name>` or `key:<name>`:

- pad names: `south east west north l r zl zr start back lstick rstick dpad_left dpad_up dpad_right dpad_down lpaddle1 rpaddle1 lpaddle2 rpaddle2` (`zl`, `zr` are the triggers; the paddles are the back buttons of an Xbox Elite, DualSense Edge or Steam Controller, upper pair 1, lower pair 2, and no Switch button has them by default)
- key names: `a` to `z`, `0` to `9`, `f2` to `f7`, `f9`, `f12`, `num0` to `num9`, `space tab enter backspace lshift rshift lctrl rctrl lalt capslock insert delete home end pageup pagedown up down left right`, `num_add num_sub num_mul num_div num_decimal`, `minus equals lbracket rbracket semicolon apostrophe comma period slash backslash grave`, `mouse_l mouse_r mouse_m mouse_x1 mouse_x2`
- `key:default` and `pad:default` keep that part's defaults (`pad:default` is each layout's own button).
- `none` leaves the button unbound.

A line replaces every default of that button, pad and keyboard, so list the keys you still want or use `key:default`. Pad names are physical positions, so a line means the same in both layouts and replaces the layout's own button for that Switch button. Stick directions take keys only: the controller's sticks and the mouse camera always work. Buttons without a line keep the table above, less any key a line binds: with `bind_X = key:t`, T presses X only, not also Y. Names are case-insensitive. An invalid entry logs one `input: bind ...` line and is skipped; a line without a valid entry changes nothing. The `TOTK_BIND_<button>` environment variables work like any other setting. A changed line applies at once (`runtime/input_win.c` builds the tables again at its next poll).

A pad that reports its face buttons swapped (A/B and X/Y, as some GuliKit models do) is fixed with:

```
bind_A = pad:south, key:E
bind_B = pad:east, key:lshift
bind_X = pad:west, key:space
bind_Y = pad:north, key:mouse_l
```

The launcher (`LumenRecast.exe`, *Настройки → Управление*) has the same rows outside the game: two key cells and a gamepad cell per action, a click on a cell then a key, mouse button or gamepad button (what is held when the wait starts counts only once released; Esc or 5 s ends the wait; a right click clears a cell). It links the game's own `runtime/input_map.c`, so the moves, swaps and lines are exactly those of the in-game tab, and writes only the `bind_` lines it changed: lines the in-game tab wrote while the launcher was open stay (`launcher-lumen/input_bindings.cpp`, checked by `launcher-lumen/tests/test_input_bindings.cpp`). The gamepad cells read the pad through `SDL3.dll` loaded at run time (`launcher-lumen/pad_capture.cpp`); without the DLL or a pad, keys and mouse buttons still remap. The page also sets `pad_layout`. The changes apply at the next start of the game.

## Mouse camera

In Z-A's gameplay camera the mouse turns the camera directly (mouse look, `runtime/input.c` `rt_za_mouse_look`): each camera update adds the raw mouse motion since the last one to the camera's angles, `TOTK_MOUSE_DEG` times `TOTK_MOUSE_SENS` degrees a count (`mouse_deg`, 0.025 to 0.275, default 0.10; `mouse_sens`, the sensitivity slider of the Controls tab, default 1), the same on both axes, with no stick curve or dead zone. The call is put into the lifted code by `recomp/gen.py`. `TOTK_MOUSE_LOOK=0` turns it off.

With ZL held (right mouse button or Z) and ZR not held, a quick mouse movement also flicks the right stick in the same direction for 0.12 s, which switches the target: the game takes the next one only when the right stick goes from centred to full within 0.15 s, and the mouse look keeps the mouse off the stick. A flick is at least `TOTK_MOUSE_FLICK` counts of travel (`mouse_flick`, default 200, 0 to 2000; 0 turns it off) within 0.1 s, starting from a mouse at rest for 80 ms, so small movements and a pan already under way do not count. The mouse still turns the camera by the same movement. The count threshold is in raw mouse counts, so a mouse set to a higher DPI needs a higher value.

While the camera update does not run (and always with `TOTK_MOUSE_LOOK=0`), the mouse acts as the right stick instead. Each presented frame takes the counts moved since the last frame, divides by the frame time and sets the deflection to `counts per second * TOTK_MOUSE_SENS / 3000` of full, held for that frame, so the turn rate does not depend on the frame rate. There the game's stick curve and dead zone apply, so very slow movements do nothing and a fast flick saturates. The mouse deflection competes with the gamepad and arrow keys by the larger-deflection rule.

`TOTK_MOUSE_SENS` (0 to 10, default 1; higher turns faster, 0 turns the mouse camera and the cursor capture off). While the window is the foreground window the cursor is hidden and confined to the client area. It is released on focus loss, minimise, while F11 changes the window, during a size or move loop and while a text entry is open. Esc releases it by hand: the cursor shows, the mouse camera and mouse buttons stop, and the window can be moved, minimised or closed. A mouse click inside the client area captures it again; that click does not reach the game. Activating the window by a click on its title bar or border does not capture, so it can be dragged or closed right away; Alt+Tab or a click in the client area captures as before. `TOTK_INPUT=none` disables the capture too.

`TOTK_STICK_DEADZONE` (0 to 50, default 8) is the gamepad stick dead zone in percent of full deflection, the same for both sticks. It is round: a stick inside the circle reads centred, and the rest of its travel is scaled to start at 0 at the edge, so full deflection still reaches full. Raise it for a stick that drifts. The game's own dead zone applies after it. The right stick also reads full from 92% of its travel (after the dead zone), rising evenly to it from 80%: with ZL held Z-A takes the next target only when the stick goes from centred to over 99% within 0.15 s, which a controller that stops short of its edge never did. The same flick needs a centred stick at rest, so keep the right dead zone above what the stick rests at. `TOTK_LSTICK_DEADZONE` and `TOTK_RSTICK_DEADZONE` (the *Left/Right stick dead zone* rows under *Analog sticks* on the Controls tab) set one stick each and fall back to `TOTK_STICK_DEADZONE` while unset, so a worn stick can get a larger zone than the other. With a gamepad connected each row shows its stick's deflection now, before the dead zone (*stick now*): let go of the stick and set the row a few percent above the value it rests at.

The stick direction bits (`StickLLeft` to `StickRDown`) are derived from the sticks at 50% deflection. A gamepad plugged in later is picked up within one second; with none connected the log says `input: no gamepad`.

`walk_key` and `walk_scale` (`lumen.ini.example`) shrink the keyboard-driven stick values while a key is held, so the keyboard can walk instead of run; the Controls tab sets both.

## Nintendo Switch 2 controllers

Windows does not present the Switch 2 Pro Controller as a gamepad SDL can open (the log says `input: no gamepad`), so it needs a bridge program that wakes it and creates a virtual gamepad. The DS4Windows fork by hbashton ([github.com/hbashton/DS4Windows](https://github.com/hbashton/DS4Windows), tested with release VIIPERRC4.5.1, a pre-release) with the output set to an emulated DualSense gives buttons, rumble, gyro and accelerometer, and reads the sticks through the controller's calibration (they rest at 0 to 2%). The game reads its virtual DualSense directly; the log then shows `input: gamepad "DualSense Wireless Controller" (rumble, gyro and accelerometer, ...)` and `input: motion sensors on`. Its release notes also list Joy-Con 2 support, which is untested here.

Bridges that output a ViGEm DualShock 4 (ProCon2Windows, connectyourpro as tested) give buttons and rumble but no motion: their virtual DualShock 4 reports a gyro and an accelerometer that never change, so gyro and accelerometer input does nothing. Run one bridge at a time; Steam Input can also claim the controller, so close Steam if the bridge does not find it.

## Scripted input

`TOTK_INPUT_SCRIPT=<file>` replays presses. It is ORed with real input and still applies under `TOTK_INPUT=none`. One event per line, `#` starts a comment:

```
<frame> <button> [hold_frames]            # A B X Y L R ZL ZR PLUS MINUS LEFT UP RIGHT DOWN LCLICK RCLICK; hold defaults to 4
<frame> LSTICK|RSTICK <x> <y> [hold_frames]   # -32767..32767, up is +y
<frame> MOUSE <dx> <dy>                  # raw mouse counts for the mouse look, once; down is +dy
@<ms> <button> [hold_ms]                  # timed on the world clock
@<ms> LSTICK|RSTICK <x> <y> [hold_ms]
@<ms> MOUSE <dx> <dy>
```

`<frame>` counts 60 Hz ticks of game time since the first frame (presented frames at 60 fps), so the title menus get the presses at the same game time at any frame limit. `@<ms>` counts milliseconds of the world clock: game time stepped since the end of the first save load, so a timed event lands at the same game time at any frame rate and load length. A later load, such as fast travel, still shifts what follows. The base project's game decides that the load has ended from its player actor (`frame_rate.c`, `frame_step_world_us`); whether the clock ever starts in Z-A is not verified, so scripts for Z-A should use `<frame>` lines. In a script with timed lines the untimed ones stop when the world clock starts, as the load ends at another tick in each run. Each event logs once (`input: script frame N tick T: A`). `tools/input/load_save.txt` loads the first save from the title screen of the base project's first game; it has not been checked against Z-A's title screen.

`TOTK_INPUT_RECORD=<file>` (`input_record` in `lumen.ini`, or Input recording in the menu) writes the merged input in the same format, one line per button press and per stick segment: events before the world clock starts by tick, the rest timed; a button or stick held when the world clock starts is cut there and goes on as a timed event. The file replays as a script, which makes it the repro to attach to a bug report.

With the mouse look the recording also writes one `MOUSE` event per consumed raw displacement. These are one-shot
displacements rather than held stick segments. They replay without cursor capture, including with `input = none`;
the game must be accepting camera input when the event reaches its camera update.

`TOTK_TEST_PAD=<lx>,<ly>,<rx>,<ry>` attaches an SDL virtual gamepad at start whose sticks rest at these raw SDL axis values (-32768 to 32767, down is +y), so a drifting or held stick can be tested without a controller: the values go through the gamepad mapping and `TOTK_STICK_DEADZONE` like a real pad's, and `TOTK_INPUT_RECORD` shows what reached the game.

## RenderDoc capture (blocked)

`TOTK_RDOC=<frame>[,...]` (`runtime/rdoc.c`; `TOTK_RDOC_DIR`, `TOTK_RDOC_DLL`) loads RenderDoc before `vkCreateInstance`. RenderDoc hides `VK_EXT_external_memory_host` unless its AllowUnsupportedVendorExtensions option is set (`rdoc.c` sets it); guest pool imports need the extension (`runtime/vk_memory.c`). Without it the back end gives CPU-visible pools shadow storage, as on any GPU without the extension (`vk_no_host_import`). Captures on that path are untested.
