//! Keyboard, mouse and gamepad bindings (runtime/input_map.h, input_actions.h): the tables, their lumen.ini lines, the
//! remapping rows' edits, and how held inputs become Switch buttons and sticks. No window system, clock or settings
//! here. The structures are the C ones, which the menu, the launcher and input.c read directly.

mod binds;
mod sticks;

pub use binds::settings;
pub use sticks::*;

use std::ffi::CStr;

// Actions: the bit numbers of libnx HidNpadButton, 16..23 the stick directions, then the shake key.
pub const B_A: i32 = 0;
pub const B_B: i32 = 1;
pub const B_X: i32 = 2;
pub const B_Y: i32 = 3;
pub const B_STICK_L: i32 = 4;
pub const B_STICK_R: i32 = 5;
pub const B_PLUS: i32 = 10;
pub const B_MINUS: i32 = 11;
pub const B_SL_LEFT: i32 = 16; // the first action only keys can have
pub const B_SR_LEFT: i32 = 20;
pub const B_SHAKE: i32 = 24;
pub const ACTION_COUNT: usize = 25;

pub const KEY_COUNT: usize = 96; // ids 1..95, in the order of KEY_NAMES
pub const PAD_COUNT: usize = 21;
pub const PAD_LAYOUT_NINTENDO: i32 = 0;
pub const PAD_LAYOUT_XBOX: i32 = 1;
pub const PAD_LAYOUT_COUNT: usize = 2;
pub const KEYS_MAX: usize = 96; // INPUT_BINDING_MAX
pub const PADS_MAX: usize = 48; // INPUT_PAD_BINDING_MAX

const ACTION_NAMES: [&CStr; ACTION_COUNT] = [
    c"A",
    c"B",
    c"X",
    c"Y",
    c"LCLICK",
    c"RCLICK",
    c"L",
    c"R",
    c"ZL",
    c"ZR",
    c"PLUS",
    c"MINUS",
    c"LEFT",
    c"UP",
    c"RIGHT",
    c"DOWN",
    c"LSTICK_LEFT",
    c"LSTICK_UP",
    c"LSTICK_RIGHT",
    c"LSTICK_DOWN",
    c"RSTICK_LEFT",
    c"RSTICK_UP",
    c"RSTICK_RIGHT",
    c"RSTICK_DOWN",
    c"SHAKE",
];
const PAD_NAMES: [&CStr; PAD_COUNT - 1] = [
    c"south",
    c"east",
    c"west",
    c"north",
    c"lstick",
    c"rstick",
    c"l",
    c"r",
    c"start",
    c"back",
    c"dpad_left",
    c"dpad_up",
    c"dpad_right",
    c"dpad_down",
    c"zl",
    c"zr",
    c"lpaddle1",
    c"rpaddle1",
    c"lpaddle2",
    c"rpaddle2",
];
const KEY_NAMES: [&CStr; KEY_COUNT - 1] = [
    c"a",
    c"b",
    c"c",
    c"d",
    c"e",
    c"f",
    c"g",
    c"h",
    c"i",
    c"j",
    c"k",
    c"l",
    c"m",
    c"n",
    c"o",
    c"p",
    c"q",
    c"r",
    c"s",
    c"t",
    c"u",
    c"v",
    c"w",
    c"x",
    c"y",
    c"z",
    c"0",
    c"1",
    c"2",
    c"3",
    c"4",
    c"5",
    c"6",
    c"7",
    c"8",
    c"9",
    c"space",
    c"tab",
    c"lshift",
    c"lctrl",
    c"up",
    c"down",
    c"left",
    c"right",
    c"mouse_l",
    c"mouse_r",
    c"mouse_m",
    c"mouse_x1",
    c"mouse_x2",
    c"enter",
    c"backspace",
    c"rshift",
    c"rctrl",
    c"lalt",
    c"capslock",
    c"insert",
    c"delete",
    c"home",
    c"end",
    c"pageup",
    c"pagedown",
    c"f2",
    c"f3",
    c"f4",
    c"f5",
    c"f6",
    c"f7",
    c"f9",
    c"f12",
    c"num0",
    c"num1",
    c"num2",
    c"num3",
    c"num4",
    c"num5",
    c"num6",
    c"num7",
    c"num8",
    c"num9",
    c"num_add",
    c"num_sub",
    c"num_mul",
    c"num_div",
    c"num_decimal",
    c"minus",
    c"equals",
    c"lbracket",
    c"rbracket",
    c"semicolon",
    c"apostrophe",
    c"comma",
    c"period",
    c"slash",
    c"backslash",
    c"grave",
];

pub fn action_name(action: i32) -> Option<&'static CStr> {
    ACTION_NAMES.get(usize::try_from(action).ok()?).copied()
}

pub fn key_name(key: i32) -> Option<&'static CStr> {
    KEY_NAMES.get(usize::try_from(key).ok()?.checked_sub(1)?).copied()
}

pub fn pad_name(pad: i32) -> Option<&'static CStr> {
    PAD_NAMES.get(usize::try_from(pad).ok()?.checked_sub(1)?).copied()
}

/// The place of name (any case) in names.
fn index_of(names: &[&CStr], name: &[u8]) -> Option<usize> {
    names.iter().position(|n| n.to_bytes().eq_ignore_ascii_case(name))
}

/// A key (KEY_*) or gamepad input (PAD_*) and the action it presses: the C Binding and PadBinding.
#[repr(C)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Binding {
    pub input: u8,
    pub action: u8,
}

/// The C InputMap. The counts are read as if they were at most the tables' lengths, whatever C wrote there.
#[repr(C)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct InputMap {
    keys: [Binding; KEYS_MAX],
    nkeys: i32,
    pads: [[Binding; PADS_MAX]; PAD_LAYOUT_COUNT],
    npads: [i32; PAD_LAYOUT_COUNT],
}

const fn table<const N: usize>(entries: &[(u8, u8)]) -> [Binding; N] {
    let mut out = [Binding { input: 0, action: 0 }; N];
    let mut i = 0;
    while i < entries.len() {
        out[i] = Binding { input: entries[i].0, action: entries[i].1 };
        i += 1;
    }
    out
}

/// The id of a key by its name, for the table below.
const fn key(name: &str) -> u8 {
    let mut k = 0;
    while k < KEY_NAMES.len() {
        let (n, mut i) = (KEY_NAMES[k].to_bytes(), 0);
        while i < n.len() && i < name.len() && n[i] == name.as_bytes()[i] {
            i += 1;
        }
        if i == n.len() && i == name.len() {
            return k as u8 + 1;
        }
        k += 1;
    }
    panic!("no such key")
}

const DEFAULT_KEYS: [(u8, u8); 28] = [
    (key("w"), 17), // move
    (key("a"), 16),
    (key("s"), 19),
    (key("d"), 18),
    (key("up"), 21), // camera, second source
    (key("left"), 20),
    (key("down"), 23),
    (key("right"), 22),
    (key("mouse_l"), 3), // Y
    (key("t"), 3),
    (key("mouse_r"), 8), // ZL
    (key("z"), 8),
    (key("f"), 9), // ZR
    (key("x"), 9),
    (key("space"), 2),  // X
    (key("lshift"), 1), // B
    (key("e"), 0),      // A
    (key("q"), 6),      // L
    (key("r"), 7),      // R
    (key("lctrl"), 4),  // stick clicks
    (key("c"), 5),
    (key("1"), 12), // d-pad left, up, right, down
    (key("2"), 13),
    (key("3"), 14),
    (key("4"), 15),
    (key("tab"), 10), // Plus, Minus
    (key("m"), 11),
    (key("g"), 24), // shake
];

/// The gamepad by position: the face buttons as given (south, east, west, north), the others alike in every layout.
const fn default_pads(south: u8, east: u8, west: u8, north: u8) -> [(u8, u8); 16] {
    [
        (1, south),
        (2, east),
        (3, west),
        (4, north),
        (5, 4), // stick clicks
        (6, 5),
        (7, 6), // L, R
        (8, 7),
        (9, 10), // start: Plus, back: Minus
        (10, 11),
        (11, 12), // d-pad
        (12, 13),
        (13, 14),
        (14, 15),
        (15, 8), // triggers: ZL, ZR
        (16, 9),
    ]
}

/// The layout in docs/controls.md. Nintendo: south is Switch B, east A, west Y, north X. Xbox: A with B and X with Y
/// swapped (south A, as the Xbox labels; cross A on a PlayStation pad).
pub const DEFAULTS: InputMap = InputMap {
    keys: table(&DEFAULT_KEYS),
    nkeys: DEFAULT_KEYS.len() as i32,
    pads: [table(&default_pads(1, 0, 3, 2)), table(&default_pads(0, 1, 2, 3))],
    npads: [16; PAD_LAYOUT_COUNT],
};

/// The entries of a table with n of them, as many as it has room for.
fn entries(table: &[Binding], n: i32) -> &[Binding] {
    &table[..usize::try_from(n).unwrap_or(0).min(table.len())]
}

fn held(down: &[u8], input: u8) -> bool {
    down.get(usize::from(input)).is_some_and(|&d| d != 0)
}

/// The inputs a table binds to action, in its order.
fn inputs_of(table: &[Binding], action: i32) -> impl Iterator<Item = u8> {
    table.iter().filter(move |b| i32::from(b.action) == action).map(|b| b.input)
}

impl InputMap {
    fn keys(&self) -> &[Binding] {
        entries(&self.keys, self.nkeys)
    }

    /// The gamepad table of a layout, empty for a number that is none.
    fn pads(&self, layout: i32) -> &[Binding] {
        let Ok(l) = usize::try_from(layout) else { return &[] };
        self.pads.get(l).map_or(&[], |t| entries(t, self.npads[l]))
    }

    /// action's keys in table order.
    pub fn keys_of(&self, action: i32) -> impl Iterator<Item = u8> {
        inputs_of(self.keys(), action)
    }

    /// action's gamepad buttons in layout, in table order.
    pub fn pads_of(&self, action: i32, layout: i32) -> impl Iterator<Item = u8> {
        inputs_of(self.pads(layout), action)
    }

    /// The button bits the held gamepad inputs press.
    pub fn pad_buttons(&self, down: &[u8; PAD_COUNT], layout: i32) -> u64 {
        let bit = |b: &Binding| 1u64.checked_shl(b.action.into()).unwrap_or(0);
        self.pads(layout).iter().filter(|b| held(down, b.input)).fold(0, |bits, b| bits | bit(b))
    }

    /// The button bits (0..15) the held keys press.
    pub fn buttons(&self, down: &[u8; KEY_COUNT]) -> u64 {
        let pressed = |b: &&Binding| i32::from(b.action) < B_SL_LEFT && held(down, b.input);
        self.keys().iter().filter(pressed).fold(0, |bits, b| bits | 1 << b.action)
    }

    /// Whether a key of action is held.
    pub fn held(&self, down: &[u8; KEY_COUNT], action: i32) -> bool {
        self.keys_of(action).any(|key| held(down, key))
    }

    /// The left or right stick from its four direction actions; up is +y; a diagonal is scaled to the unit circle.
    pub fn stick(&self, down: &[u8; KEY_COUNT], right: bool) -> [i32; 2] {
        const DIAGONAL: i32 = 23170; // STICK_MAX / sqrt(2)
        let first = if right { B_SR_LEFT } else { B_SL_LEFT };
        let [left, up, right, down] = [0, 1, 2, 3].map(|d| i32::from(self.held(down, first + d)));
        let (dx, dy) = (right - left, up - down);
        let len = if dx != 0 && dy != 0 { DIAGONAL } else { STICK_MAX };
        [dx * len, dy * len]
    }
}

// ---- layouts and prompts by their settings

pub const PROMPTS_NINTENDO: i32 = 0;
pub const PROMPTS_XBOX: i32 = 1;
pub const PROMPTS_PC: i32 = 2;
pub const PROMPTS_PS: i32 = 3;
pub const PROMPTS_AUTO: i32 = 4;

// input_gamepad_sdl.h GP_FAMILY_*
const FAMILY_XBOX: i32 = 1;
const FAMILY_PLAYSTATION: i32 = 2;
const FAMILY_STEAM: i32 = 4;

fn is(setting: Option<&[u8]>, name: &str) -> bool {
    setting.is_some_and(|s| s.eq_ignore_ascii_case(name.as_bytes()))
}

/// The layout for a TOTK_PAD_LAYOUT value; one that names none goes by the pad's label.
pub fn pad_layout_pick(setting: Option<&[u8]>, east_labelled_a: bool) -> i32 {
    if is(setting, "nintendo") || is(setting, "xbox_prompts") {
        PAD_LAYOUT_NINTENDO
    } else if is(setting, "xbox") || !east_labelled_a {
        PAD_LAYOUT_XBOX
    } else {
        PAD_LAYOUT_NINTENDO
    }
}

/// Whether Z-A's move diamonds with A at the bottom fit. auto_prompts: the pad there at start, PROMPTS_NINTENDO for one
/// with Nintendo labels, which auto plays by position, so its diamond is the game's own. Without a pad auto counts as
/// Xbox.
pub fn places_wanted(pad_layout: Option<&[u8]>, auto_prompts: i32) -> bool {
    pad_layout_pick(pad_layout, auto_prompts == PROMPTS_NINTENDO) != PAD_LAYOUT_NINTENDO
}

/// The prompts for a TOTK_PROMPTS value; unset, the pad layout setting's.
pub fn prompts_pick(prompts: Option<&[u8]>, pad_layout: Option<&[u8]>) -> i32 {
    let prompts = prompts.filter(|p| !p.is_empty());
    let named = [("xbox", PROMPTS_XBOX), ("pc", PROMPTS_PC), ("ps", PROMPTS_PS), ("auto", PROMPTS_AUTO)];
    match prompts {
        Some(_) => named.iter().find(|(name, _)| is(prompts, name)).map_or(PROMPTS_NINTENDO, |&(_, p)| p),
        None if is(pad_layout, "xbox_prompts") => PROMPTS_XBOX,
        None => PROMPTS_NINTENDO,
    }
}

/// The folder next to romfs-index.bin with those prompts, None for the game's own.
pub fn prompts_folder(prompts: i32, pad_layout: Option<&[u8]>) -> Option<&'static CStr> {
    match prompts {
        PROMPTS_PC => Some(c"romfs-patches-pc"),
        // The folders are read at start, before a pad is open: auto counts as Xbox, as for a pad without Nintendo
        // labels. A Nintendo-labelled pad under auto plays by label too (its A is on the button labelled A), so it
        // matches as well.
        PROMPTS_XBOX if pad_layout_pick(pad_layout, false) == PAD_LAYOUT_NINTENDO => Some(c"romfs-patches-xbox"),
        PROMPTS_XBOX => Some(c"romfs-patches-xbox-label"),
        _ => None,
    }
}

/// Z-A's prompt image table for the prompts and the pad layout in effect, None for the game's own.
pub fn prompts_style(prompts: i32, layout: i32, family: i32, south_a: bool) -> Option<&'static CStr> {
    let prompts = match (prompts, family) {
        (PROMPTS_AUTO, FAMILY_PLAYSTATION) => PROMPTS_PS,
        (PROMPTS_AUTO, FAMILY_XBOX) => PROMPTS_XBOX,
        (PROMPTS_AUTO, FAMILY_STEAM) if south_a => PROMPTS_XBOX,
        (PROMPTS_AUTO, _) => PROMPTS_NINTENDO,
        _ => prompts,
    };
    match (prompts, layout == PAD_LAYOUT_NINTENDO) {
        (PROMPTS_PC, _) => Some(c"pc"),
        (PROMPTS_PS, true) => Some(c"ps"),
        (PROMPTS_PS, false) => Some(c"ps-label"),
        (PROMPTS_XBOX, true) => Some(c"xbox"),
        (PROMPTS_XBOX, false) => Some(c"xbox-label"),
        _ => None,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn names() {
        assert_eq!((action_name(0), action_name(24), action_name(25)), (Some(c"A"), Some(c"SHAKE"), None));
        assert_eq!((key_name(0), key_name(1), key_name(95), key_name(96)), (None, Some(c"a"), Some(c"grave"), None));
        assert_eq!(
            (pad_name(0), pad_name(1), pad_name(20), pad_name(21)),
            (None, Some(c"south"), Some(c"rpaddle2"), None)
        );
        assert_eq!((action_name(-1), key_name(i32::MIN), pad_name(-1)), (None, None, None));
    }

    /// The C structure's size and places.
    #[test]
    fn layout() {
        assert_eq!(std::mem::offset_of!(InputMap, nkeys), 192);
        assert_eq!(std::mem::offset_of!(InputMap, npads), 192 + 4 + 192);
        assert_eq!(std::mem::size_of::<InputMap>(), 396);
    }

    #[test]
    fn default_layouts() {
        let mut keys = [0; KEY_COUNT];
        for k in ["e", "lshift", "mouse_l", "w", "d", "left"] {
            keys[usize::from(key(k))] = 1;
        }
        assert_eq!(DEFAULTS.buttons(&keys), 1 << B_A | 1 << B_B | 1 << B_Y);
        assert_eq!((DEFAULTS.stick(&keys, false), DEFAULTS.stick(&keys, true)), ([23170, 23170], [-32767, 0]));
        let mut pads = [0; PAD_COUNT];
        (pads[1], pads[16]) = (9, 1); // south, the right trigger
        assert_eq!(DEFAULTS.pad_buttons(&pads, PAD_LAYOUT_NINTENDO), 1 << B_B | 1 << 9);
        assert_eq!(DEFAULTS.pad_buttons(&pads, PAD_LAYOUT_XBOX), 1 << B_A | 1 << 9);
        assert_eq!(DEFAULTS.pad_buttons(&pads, 2), 0);
    }

    #[test]
    fn picks() {
        let pick = |s: Option<&str>, east| pad_layout_pick(s.map(str::as_bytes), east);
        assert_eq!((pick(None, true), pick(None, false)), (PAD_LAYOUT_NINTENDO, PAD_LAYOUT_XBOX));
        assert_eq!(
            (pick(Some("Xbox"), true), pick(Some("XBOX_PROMPTS"), false)),
            (PAD_LAYOUT_XBOX, PAD_LAYOUT_NINTENDO)
        );
        assert!(places_wanted(Some(b"auto"), PROMPTS_PC) && !places_wanted(None, PROMPTS_NINTENDO));
        assert_eq!(prompts_pick(Some(b"PS"), None), PROMPTS_PS);
        assert_eq!(prompts_pick(Some(b"?"), Some(b"xbox_prompts")), PROMPTS_NINTENDO);
        assert_eq!(prompts_pick(Some(b""), Some(b"xbox_prompts")), PROMPTS_XBOX);
        assert_eq!(prompts_folder(PROMPTS_XBOX, Some(b"nintendo")), Some(c"romfs-patches-xbox"));
        assert_eq!(prompts_folder(PROMPTS_XBOX, None), Some(c"romfs-patches-xbox-label"));
        assert_eq!(
            (prompts_folder(PROMPTS_AUTO, None), prompts_folder(PROMPTS_PC, None)),
            (None, Some(c"romfs-patches-pc"))
        );
        assert_eq!(prompts_style(PROMPTS_AUTO, PAD_LAYOUT_XBOX, FAMILY_STEAM, true), Some(c"xbox-label"));
        assert_eq!(prompts_style(PROMPTS_AUTO, PAD_LAYOUT_XBOX, FAMILY_STEAM, false), None);
        assert_eq!(prompts_style(PROMPTS_AUTO, PAD_LAYOUT_NINTENDO, FAMILY_PLAYSTATION, false), Some(c"ps"));
    }
}
