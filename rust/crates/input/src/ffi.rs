//! Every pointer is what the headers say it is.

use std::ffi::{CStr, CString, c_char, c_int};
use std::ptr::null;

use lumen_core::input::{self, ActionState, InputMap, KEY_COUNT, MouseFlick, PAD_COUNT, PhysicalState};

use crate::guard;

#[cfg(test)]
use tests::{cfg_double, cfg_get, rt_log};
#[cfg(not(test))]
unsafe extern "C" {
    fn cfg_get(name: *const c_char) -> *const c_char;
    fn cfg_double(name: *const c_char) -> f64;
    fn rt_log(fmt: *const c_char, ...);
}

/// The tables in effect. C reads it by name (input.c under its lock, the launcher on its one thread), so nothing here
/// holds a reference to it: the functions take a copy and put the changed one back whole.
#[unsafe(no_mangle)]
#[allow(non_upper_case_globals)]
static mut input_map: InputMap = input::DEFAULTS;

fn current() -> InputMap {
    unsafe { (&raw const input_map).read() }
}

fn set_current(m: InputMap) {
    unsafe { (&raw mut input_map).write(m) }
}

fn log(line: &[u8]) {
    // The line was put together from C strings, so there is no NUL in it.
    if let Ok(line) = CString::new(line) {
        unsafe { rt_log(c"%s".as_ptr(), line.as_ptr()) };
    }
}

/// # Safety
/// s is NULL or NUL-terminated, and stays unchanged during 'a.
unsafe fn string<'a>(s: *const c_char) -> Option<&'a [u8]> {
    (!s.is_null()).then(|| unsafe { CStr::from_ptr(s) }.to_bytes())
}

fn name(s: Option<&'static CStr>) -> *const c_char {
    s.map_or(null(), CStr::as_ptr)
}

/// The first max of list into out, and how many.
///
/// # Safety
/// out is writable for max bytes.
unsafe fn put_list(list: impl Iterator<Item = u8>, out: *mut u8, max: c_int) -> c_int {
    let mut n = 0;
    for v in list.take(usize::try_from(max).unwrap_or(0)) {
        unsafe { *out.add(n) = v };
        n += 1;
    }
    n as c_int
}

/// p[0..n) to change; nothing for NULL or a count that is none.
///
/// # Safety
/// p is NULL or n bytes that nothing else uses during 'a.
unsafe fn bytes_mut<'a>(p: *mut u8, n: c_int) -> &'a mut [u8] {
    match usize::try_from(n) {
        Ok(n) if !p.is_null() => unsafe { std::slice::from_raw_parts_mut(p, n) },
        _ => &mut [],
    }
}

// ---- names

#[unsafe(no_mangle)]
extern "C" fn input_action_name(action: c_int) -> *const c_char {
    name(input::action_name(action))
}

#[unsafe(no_mangle)]
extern "C" fn input_key_name(key: c_int) -> *const c_char {
    name(input::key_name(key))
}

#[unsafe(no_mangle)]
extern "C" fn input_pad_name(pad: c_int) -> *const c_char {
    name(input::pad_name(pad))
}

// ---- the tables in effect

#[unsafe(no_mangle)]
extern "C" fn input_map_reset() {
    set_current(input::DEFAULTS);
}

#[unsafe(no_mangle)]
unsafe extern "C" fn input_map_bind(button: *const c_char, list: *const c_char) -> c_int {
    guard(0, || {
        let (Some(button), Some(list)) = (unsafe { (string(button), string(list)) }) else { return 0 };
        let mut m = current();
        let applied = m.bind(button, list, &mut log);
        if applied {
            set_current(m);
        }
        applied.into()
    })
}

#[unsafe(no_mangle)]
extern "C" fn input_map_configure() {
    guard((), || {
        let get = |var: &str| {
            let var = CString::new(var).ok()?;
            unsafe { string(cfg_get(var.as_ptr())) }.map(<[u8]>::to_vec)
        };
        set_current(InputMap::configured(get, &mut log));
    });
}

#[unsafe(no_mangle)]
unsafe extern "C" fn input_map_pad_buttons(down: *const [u8; PAD_COUNT], layout: c_int) -> u64 {
    guard(0, || current().pad_buttons(unsafe { &*down }, layout))
}

#[unsafe(no_mangle)]
unsafe extern "C" fn input_map_buttons(down: *const [u8; KEY_COUNT]) -> u64 {
    guard(0, || current().buttons(unsafe { &*down }))
}

#[unsafe(no_mangle)]
unsafe extern "C" fn input_map_held(down: *const [u8; KEY_COUNT], action: c_int) -> c_int {
    guard(0, || current().held(unsafe { &*down }, action).into())
}

#[unsafe(no_mangle)]
unsafe extern "C" fn input_map_stick(down: *const [u8; KEY_COUNT], stick: c_int, out: *mut [i32; 2]) {
    guard((), || unsafe { *out = current().stick(&*down, stick != 0) });
}

// ---- a table of the caller's

#[unsafe(no_mangle)]
unsafe extern "C" fn input_map_pad_buttons_in(m: *const InputMap, down: *const [u8; PAD_COUNT], layout: c_int) -> u64 {
    guard(0, || unsafe { (*m).pad_buttons(&*down, layout) })
}

#[unsafe(no_mangle)]
unsafe extern "C" fn input_map_buttons_in(m: *const InputMap, down: *const [u8; KEY_COUNT]) -> u64 {
    guard(0, || unsafe { (*m).buttons(&*down) })
}

#[unsafe(no_mangle)]
unsafe extern "C" fn input_map_held_in(m: *const InputMap, down: *const [u8; KEY_COUNT], action: c_int) -> c_int {
    guard(0, || unsafe { (*m).held(&*down, action) }.into())
}

#[unsafe(no_mangle)]
unsafe extern "C" fn input_map_stick_in(
    m: *const InputMap,
    down: *const [u8; KEY_COUNT],
    stick: c_int,
    out: *mut [i32; 2],
) {
    guard((), || unsafe { *out = (*m).stick(&*down, stick != 0) });
}

#[unsafe(no_mangle)]
unsafe extern "C" fn input_map_keys_of(m: *const InputMap, action: c_int, out: *mut u8, max: c_int) -> c_int {
    guard(0, || unsafe { put_list((*m).keys_of(action), out, max) })
}

#[unsafe(no_mangle)]
unsafe extern "C" fn input_map_pads_of(
    m: *const InputMap,
    action: c_int,
    layout: c_int,
    out: *mut u8,
    max: c_int,
) -> c_int {
    guard(0, || unsafe { put_list((*m).pads_of(action, layout), out, max) })
}

#[unsafe(no_mangle)]
unsafe extern "C" fn input_map_set_key(m: *mut InputMap, action: c_int, slot: c_int, key: c_int) -> c_int {
    guard(-1, || unsafe { &mut *m }.set_key(action, slot, key))
}

#[unsafe(no_mangle)]
unsafe extern "C" fn input_map_set_pad(m: *mut InputMap, action: c_int, layout: c_int, pad: c_int) -> c_int {
    guard(-1, || unsafe { &mut *m }.set_pad(action, layout, pad))
}

/// The line and a NUL into out[0..n), cut to fit.
#[unsafe(no_mangle)]
unsafe extern "C" fn input_map_line(m: *const InputMap, action: c_int, out: *mut c_char, n: usize) {
    guard((), || {
        let Some(room) = n.checked_sub(1) else { return };
        let line = unsafe { &*m }.line(action);
        let len = line.len().min(room);
        unsafe {
            std::ptr::copy_nonoverlapping(line.as_ptr().cast(), out, len);
            *out.add(len) = 0;
        }
    });
}

// ---- settings

#[unsafe(no_mangle)]
unsafe extern "C" fn input_pad_layout_pick(setting: *const c_char, east_labelled_a: c_int) -> c_int {
    guard(input::PAD_LAYOUT_XBOX, || input::pad_layout_pick(unsafe { string(setting) }, east_labelled_a != 0))
}

#[unsafe(no_mangle)]
unsafe extern "C" fn input_places_wanted(pad_layout: *const c_char, auto_prompts: c_int) -> c_int {
    guard(0, || input::places_wanted(unsafe { string(pad_layout) }, auto_prompts).into())
}

#[unsafe(no_mangle)]
unsafe extern "C" fn input_prompts_pick(prompts: *const c_char, pad_layout: *const c_char) -> c_int {
    guard(input::PROMPTS_NINTENDO, || unsafe { input::prompts_pick(string(prompts), string(pad_layout)) })
}

#[unsafe(no_mangle)]
unsafe extern "C" fn input_prompts_folder(prompts: c_int, pad_layout: *const c_char) -> *const c_char {
    guard(null(), || name(input::prompts_folder(prompts, unsafe { string(pad_layout) })))
}

#[unsafe(no_mangle)]
extern "C" fn input_prompts_style(prompts: c_int, layout: c_int, family: c_int, south_a: c_int) -> *const c_char {
    name(input::prompts_style(prompts, layout, family, south_a != 0))
}

#[unsafe(no_mangle)]
extern "C" fn input_pad_deadzone(stick: c_int) -> f32 {
    guard(0.0, || unsafe {
        let own = if stick != 0 { c"TOTK_RSTICK_DEADZONE" } else { c"TOTK_LSTICK_DEADZONE" };
        let set = string(cfg_get(own.as_ptr())).is_some_and(|v| !v.is_empty());
        input::deadzone(cfg_double(if set { own } else { c"TOTK_STICK_DEADZONE" }.as_ptr()))
    })
}

// ---- sticks

#[unsafe(no_mangle)]
unsafe extern "C" fn input_mouse_stick(dx: i32, dy: i32, dt_s: f64, sens: f32, out: *mut [i32; 2]) {
    guard((), || unsafe { *out = input::mouse_stick(dx, dy, dt_s, sens) });
}

#[unsafe(no_mangle)]
unsafe extern "C" fn input_pad_stick(x: i32, y: i32, dead: f32, out: *mut [i32; 2]) {
    guard((), || unsafe { *out = input::pad_stick(x, y, dead) });
}

#[unsafe(no_mangle)]
unsafe extern "C" fn input_pad_stick_end(s: *mut [i32; 2]) {
    guard((), || unsafe { *s = input::pad_stick_end(*s) });
}

#[unsafe(no_mangle)]
extern "C" fn input_stick_percent(x: i32, y: i32) -> f64 {
    input::stick_percent(x, y)
}

#[unsafe(no_mangle)]
unsafe extern "C" fn input_mouse_flick_feed(
    f: *mut MouseFlick,
    dx: i32,
    dy: i32,
    now_ns: u64,
    threshold: c_int,
    on: c_int,
) {
    guard((), || unsafe { &mut *f }.feed(dx, dy, now_ns, threshold, on != 0));
}

#[unsafe(no_mangle)]
unsafe extern "C" fn input_mouse_flick_stick(f: *const MouseFlick, now_ns: u64, out: *mut [i32; 2]) -> c_int {
    guard(0, || match unsafe { &*f }.stick(now_ns) {
        Some(stick) => {
            unsafe { *out = stick };
            1
        }
        None => 0,
    })
}

// ---- a poll

#[unsafe(no_mangle)]
unsafe extern "C" fn input_pad_pause_gate(paused: c_int, down: *mut u8, held: *mut u8, n: c_int) {
    guard((), || unsafe { input::pad_pause_gate(paused != 0, bytes_mut(down, n), bytes_mut(held, n)) });
}

/// Declared in input.h, as is the overlay's.
#[unsafe(no_mangle)]
unsafe extern "C" fn input_menu_gate(
    held: *mut c_int,
    menu_open: c_int,
    buttons: *mut u64,
    sticks: *mut [i32; 4],
) -> c_int {
    guard(0, || unsafe { input::menu_gate(&mut *held, menu_open != 0, &mut *buttons, &mut *sticks) }.into())
}

#[unsafe(no_mangle)]
unsafe extern "C" fn input_overlay_gate(held: *mut c_int, buttons: *mut u64) -> c_int {
    guard(0, || unsafe { input::overlay_gate(&mut *held, &mut *buttons) }.into())
}

#[unsafe(no_mangle)]
unsafe extern "C" fn input_actions_resolve(
    map: *const InputMap,
    src: *const PhysicalState,
    layout: c_int,
    out: *mut ActionState,
) {
    guard((), || unsafe { *out = input::resolve(&*map, &*src, layout) });
}

#[cfg(test)]
mod tests {
    use std::cell::RefCell;
    use std::ptr::null_mut;

    use super::*;

    thread_local! {
        static LOG: RefCell<Vec<String>> = const { RefCell::new(Vec::new()) };
    }

    // The host's side: one line and one dead zone set.
    pub unsafe fn cfg_get(name: *const c_char) -> *const c_char {
        match unsafe { CStr::from_ptr(name) }.to_bytes() {
            b"TOTK_BIND_X" => c"key:t, pad:lpaddle1".as_ptr(),
            b"TOTK_BIND_Y" => c"".as_ptr(),
            b"TOTK_RSTICK_DEADZONE" => c"20".as_ptr(),
            _ => null(),
        }
    }
    pub unsafe fn cfg_double(name: *const c_char) -> f64 {
        if unsafe { CStr::from_ptr(name) } == c"TOTK_RSTICK_DEADZONE" { 20.0 } else { 80.0 }
    }
    pub unsafe fn rt_log(fmt: *const c_char, line: *const c_char) {
        let (fmt, line) = unsafe { (CStr::from_ptr(fmt), CStr::from_ptr(line)) };
        assert_eq!(fmt, c"%s");
        LOG.with_borrow_mut(|log| log.push(line.to_string_lossy().into_owned()));
    }

    fn line(m: &InputMap, action: c_int, room: usize) -> String {
        let mut out = [0x55u8; 64];
        unsafe { input_map_line(m, action, out.as_mut_ptr().cast(), room) };
        assert!(out[room..].iter().all(|&b| b == 0x55), "wrote past the room");
        CStr::from_bytes_until_nul(&out).map_or(String::new(), |s| s.to_string_lossy().into_owned())
    }

    /// The one test that touches the variable.
    #[test]
    fn the_tables_in_effect() {
        input_map_configure();
        assert_eq!(LOG.take(), ["input: BIND_X = key:t, pad:lpaddle1"]);
        let m = current();
        assert_eq!(line(&m, input::B_X, 64), "key:t, pad:lpaddle1");
        assert_eq!(line(&m, input::B_X, 8), "key:t, ");
        assert_eq!(line(&m, input::B_X, 0), "");
        assert_eq!(line(&m, input::B_Y, 64), "key:mouse_l, pad:default", "T left Y's defaults");
        let mut keys = [0; KEY_COUNT];
        keys[20] = 1; // t
        assert_eq!(unsafe { input_map_buttons(&keys) }, 1 << input::B_X);
        assert_eq!(unsafe { input_map_bind(c"x".as_ptr(), c"key:nothing".as_ptr()) }, 0);
        assert_eq!(LOG.take().len(), 2);
        assert_eq!(unsafe { input_map_bind(c"x".as_ptr(), null()) }, 0);
        assert_eq!(current(), m);
        assert_eq!(unsafe { input_map_bind(c"x".as_ptr(), c"none".as_ptr()) }, 1);
        assert_eq!(unsafe { input_map_held(&keys, input::B_X) }, 0);
        input_map_reset();
        assert_eq!(current(), input::DEFAULTS);
    }

    #[test]
    fn dead_zones() {
        assert_eq!((input_pad_deadzone(1), input_pad_deadzone(0)), (0.2, 0.5));
    }

    #[test]
    fn lists_stop_at_their_room() {
        let mut out = [0xEE; 4];
        assert_eq!(unsafe { input_map_keys_of(&input::DEFAULTS, input::B_Y, out.as_mut_ptr(), 1) }, 1);
        assert_eq!(out[1..], [0xEE; 3]);
        assert_eq!(unsafe { input_map_keys_of(&input::DEFAULTS, input::B_Y, out.as_mut_ptr(), -1) }, 0);
        unsafe { input_pad_pause_gate(1, null_mut(), null_mut(), 4) };
    }
}
