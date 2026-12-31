//! Sticks: the mouse and the gamepad's to the Switch's range, the mouse flick, the gates before the game, and the one
//! state a poll's inputs give (input_actions.h).

use super::*;

pub const STICK_MAX: i32 = 32767;
const FULL: f64 = STICK_MAX as f64;
const MOUSE_FULL_CPS: f64 = 3000.0;

/// v as a stick value; no number is the centre.
fn stick(v: f64) -> i32 {
    v.round_ties_even() as i32
}

fn length(x: f64, y: f64) -> f64 {
    (x * x + y * y).sqrt()
}

/// Mouse motion in raw counts over dt_s seconds to right-stick deflection, up +y (see input_map.h).
pub fn mouse_stick(dx: i32, dy: i32, dt_s: f64, sens: f32) -> [i32; 2] {
    // Spelled as "is greater", which no NaN is.
    if !(dt_s > 0.0 && sens > 0.0) {
        return [0, 0];
    }
    let k = FULL * f64::from(sens) / (MOUSE_FULL_CPS * dt_s);
    let (mut x, mut y) = (f64::from(dx) * k, -f64::from(dy) * k);
    let len = length(x, y);
    if !len.is_finite() {
        return [0, 0]; // only a time next to 0 or a sensitivity no setting has
    }
    if len > FULL {
        x *= FULL / len;
        y *= FULL / len;
    }
    [stick(x), stick(y)]
}

/// A gamepad stick through a round dead zone of `dead` (fraction of full deflection).
pub fn pad_stick(x: i32, y: i32, dead: f32) -> [i32; 2] {
    let (fx, fy) = (f64::from(x) / FULL, f64::from(y) / FULL);
    let m = length(fx, fy);
    if m <= f64::from(dead) {
        return [0, 0];
    }
    // past the edge (a square gate's corner) the length is 1
    let k = (if m > 1.0 { 1.0 } else { m } - f64::from(dead)) / f64::from(1.0 - dead) / m;
    [fx, fy].map(|v| stick((v * k).clamp(-1.0, 1.0) * FULL))
}

/// The far end of the right stick (see input_map.h). Following PokeZ-ARecomp 664ccac (MIT), whose 10% centre zone is
/// this runtime's gamepad dead zone.
pub fn pad_stick_end(s: [i32; 2]) -> [i32; 2] {
    const KNEE: f64 = FULL * 0.80;
    const END: f64 = FULL * 0.92;
    let m = length(s[0].into(), s[1].into());
    if m <= KNEE {
        return s;
    }
    let n = (KNEE + (m - KNEE) * (FULL - KNEE) / (END - KNEE)).min(FULL);
    s.map(|v| stick(f64::from(v) * n / m))
}

/// How far a stick is from the centre, in percent of full deflection.
pub fn stick_percent(x: i32, y: i32) -> f64 {
    length(x.into(), y.into()) * 100.0 / FULL
}

/// A dead zone setting in percent as a fraction, 0 to 0.5.
pub fn deadzone(percent: f64) -> f32 {
    percent.clamp(0.0, 50.0) as f32 / 100.0
}

// ---- mouse flick

const WINDOW_NS: u64 = 100_000_000;
const REST_NS: u64 = 80_000_000;
const PULSE_NS: u64 = 120_000_000;
const GAP_NS: u64 = 60_000_000;

/// The C InputMouseFlick; all 0 at the start.
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct MouseFlick {
    fed_ns: u64,
    moved_ns: u64,
    start_ns: u64,
    fired_ns: u64,
    x: i64,
    y: i64,
    in_burst: i32,
    out: [i32; 2],
}

impl MouseFlick {
    /// Takes a displacement of the mouse at a time (see input_map.h). A clock that steps back counts as a gap.
    pub fn feed(&mut self, dx: i32, dy: i32, now: u64, threshold: i32, on: bool) {
        let since = |then: u64| now.wrapping_sub(then);
        let stale = self.fed_ns == 0 || since(self.fed_ns) > WINDOW_NS;
        let on = on && threshold > 0;
        self.fed_ns = now;
        if !on {
            self.fired_ns = 0;
        }
        if stale {
            self.in_burst = 0;
            self.moved_ns = now; // not known to be at rest
            return;
        }
        // below a fortieth of the threshold a sample is a resting hand, not movement
        let still = i64::from(threshold / 40).max(2);
        let travel = i64::from(dx).abs() + i64::from(dy).abs();
        let rested = since(self.moved_ns) >= REST_NS;
        if travel < still {
            if rested {
                self.in_burst = 0;
            }
            return;
        }
        if rested {
            (self.in_burst, self.start_ns, self.x, self.y) = (1, now, 0, 0);
        }
        self.moved_ns = now;
        if self.in_burst == 0 {
            return;
        }
        if since(self.start_ns) > WINDOW_NS {
            self.in_burst = 0;
            return;
        }
        self.x = self.x.wrapping_add(dx.into());
        self.y = self.y.wrapping_add(dy.into());
        let (x, y) = (self.x as f64, self.y as f64);
        let len = length(x, y);
        if len < f64::from(threshold) {
            return;
        }
        self.in_burst = 0; // one flick per movement
        if !on || (self.fired_ns != 0 && since(self.fired_ns) < PULSE_NS + GAP_NS) {
            return;
        }
        self.fired_ns = now;
        self.out = [stick(x / len * FULL), stick(-y / len * FULL)];
    }

    /// The full deflection while the pulse lasts.
    pub fn stick(&self, now: u64) -> Option<[i32; 2]> {
        (self.fired_ns != 0 && now.wrapping_sub(self.fired_ns) < PULSE_NS).then_some(self.out)
    }
}

// ---- gates

/// The gamepad's pause behind other programs: an input still down when the pause ends stays cleared until it has been
/// released once.
pub fn pad_pause_gate(paused: bool, down: &mut [u8], held: &mut [u8]) {
    for (down, held) in down.iter_mut().zip(held) {
        if paused {
            *held = (*down != 0).into();
            *down = 0;
        } else if *down == 0 {
            *held = 0;
        } else if *held != 0 {
            *down = 0;
        }
    }
}

/// Two buttons held together. *held: latched from the poll where both go down until neither is down (the caller keeps
/// it). Every poll of the latch reports neither to the game, so releasing one button first does not leak the other;
/// one alone before the other reaches the game unchanged. True in the poll where both go down.
fn chord(held: &mut i32, buttons: &mut u64, combo: u64) -> bool {
    let raw = *buttons & combo;
    let edge = *held == 0 && raw == combo;
    *held = (edge || (*held != 0 && raw != 0)).into();
    if *held != 0 {
        *buttons &= !combo;
    }
    edge
}

/// Minus and Plus open or close the menu: true once, in the poll where both go down. With the menu open the game sees a
/// neutral pad.
pub fn menu_gate(held: &mut i32, menu_open: bool, buttons: &mut u64, sticks: &mut [i32; 4]) -> bool {
    let edge = chord(held, buttons, 1 << B_MINUS | 1 << B_PLUS);
    if menu_open {
        *buttons = 0;
        *sticks = [0; 4];
    }
    edge
}

/// Both stick clicks held together step the performance overlay as F10 does (a gamepad has no F10: the Steam Deck in
/// Game Mode).
pub fn overlay_gate(held: &mut i32, buttons: &mut u64) -> bool {
    chord(held, buttons, 1 << B_STICK_L | 1 << B_STICK_R)
}

// ---- one poll

/// The C InputPhysicalState.
#[repr(C)]
#[derive(Clone, Copy)]
pub struct PhysicalState {
    pub keys_on: u8,
    pub keys: [u8; KEY_COUNT],
    pub mouse_stick: [i32; 2],
    pub walk_key: i32,
    pub walk_scale: f32,
    pub pad_connected: u8,
    pub pad: [u8; PAD_COUNT],
    pub pad_axes: [i16; 4],
    pub pad_dead: [f32; 2],
}

/// The C InputActionState.
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct ActionState {
    pub buttons: u64,
    pub sl: [i32; 2],
    pub sr: [i32; 2],
    pub shake_held: u8,
}

/// s becomes other when that is the longer deflection.
fn pick(s: &mut [i32; 2], other: [i32; 2]) {
    let square = |v: [i32; 2]| v.iter().map(|v| u64::from(v.unsigned_abs()).pow(2)).sum::<u64>();
    if square(other) > square(*s) {
        *s = other;
    }
}

/// The physical inputs of one poll through a binding table (see input_actions.h).
pub fn resolve(map: &InputMap, src: &PhysicalState, layout: i32) -> ActionState {
    let mut out = ActionState::default();
    let layout = if layout == PAD_LAYOUT_NINTENDO { layout } else { PAD_LAYOUT_XBOX };
    if src.pad_connected != 0 {
        out.buttons |= map.pad_buttons(&src.pad, layout);
        // SDL's y grows downwards, the Switch's upwards
        let [lx, ly, rx, ry] = src.pad_axes.map(i32::from);
        out.sl = pad_stick(lx, -ly, src.pad_dead[0]);
        out.sr = pad_stick_end(pad_stick(rx, -ry, src.pad_dead[1]));
    }
    if src.keys_on == 0 {
        return out;
    }
    out.buttons |= map.buttons(&src.keys);
    let walk = u8::try_from(src.walk_key).is_ok_and(|key| key != 0 && held(&src.keys, key));
    let scale = if walk { src.walk_scale } else { 1.0 };
    let keys = |right| map.stick(&src.keys, right).map(|v| (v as f32 * scale) as i32);
    pick(&mut out.sl, keys(false));
    pick(&mut out.sr, keys(true));
    pick(&mut out.sr, src.mouse_stick);
    out.shake_held = map.held(&src.keys, B_SHAKE).into();
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    const MS: u64 = 1_000_000;

    #[test]
    fn the_mouse_as_a_stick() {
        assert_eq!(mouse_stick(30, 0, 0.01, 1.0), [32767, 0], "3000 counts a second");
        assert_eq!(mouse_stick(15, -15, 0.01, 1.0), [16384, 16384], "up is +y");
        assert_eq!(mouse_stick(3000, 4000, 0.01, 1.0), [19660, -26214], "kept on the circle");
        for (dt, sens) in [(0.0, 1.0), (-1.0, 1.0), (f64::NAN, 1.0), (0.01, 0.0), (0.01, f32::NAN), (1e-320, 1.0)] {
            assert_eq!(mouse_stick(5, 5, dt, sens), [0, 0]);
        }
        assert_eq!(mouse_stick(0, i32::MIN, 0.01, 1.0), [0, 32767]);
    }

    #[test]
    fn a_dead_zone_and_a_far_end() {
        assert_eq!(pad_stick(2000, 1000, 0.1), [0, 0]);
        assert_eq!(pad_stick(32767, 0, 0.1), [32767, 0]);
        assert_eq!(pad_stick(-32768, -32768, 0.1), [-23170, -23170], "a corner is as long as an end");
        assert_eq!(pad_stick(0, -18022, 0.1), [0, -16384]);
        assert_eq!((pad_stick(-32768, 0, 1.0), pad_stick(9, 9, f32::NAN)), ([0, 0], [0, 0]), "zones no setting has");
        assert_eq!(pad_stick_end([26213, 0]), [26213, 0]);
        assert_eq!(pad_stick_end([0, -30146]), [0, -32767]);
        assert_eq!(pad_stick_end([i32::MIN, 0]), [-32767, 0]);
        assert_eq!((stick_percent(0, -32767), stick_percent(0, 0)), (100.0, 0.0));
        assert_eq!((deadzone(-3.0), deadzone(8.0), deadzone(51.0)), (0.0, 0.08, 0.5));
    }

    /// Feeds dx every 10 ms from `from` on.
    fn feed(f: &mut MouseFlick, from: u64, dx: &[i32], on: bool) -> u64 {
        dx.iter().fold(from, |t, &dx| {
            f.feed(dx, 0, t, 100, on);
            t + 10 * MS
        })
    }

    #[test]
    fn a_flick_starts_from_rest() {
        let mut f = MouseFlick::default();
        let t = feed(&mut f, MS, &[0; 12], true);
        let t = feed(&mut f, t, &[40, 40, 40], true);
        assert_eq!(f.stick(t), Some([32767, 0]));
        assert_eq!(f.stick(t - 10 * MS + PULSE_NS), None, "the pulse is over");
        feed(&mut f, t, &[40, 40, 40], true);
        assert_eq!(f.fired_ns, t - 10 * MS, "still the same movement");

        let mut pan = MouseFlick::default();
        feed(&mut pan, MS, &[40; 40], true);
        assert_eq!(pan.fired_ns, 0, "a pan that was moving when the game looked");
        let mut off = MouseFlick::default();
        let t = feed(&mut off, MS, &[0; 12], false);
        feed(&mut off, t, &[80, 80], false);
        assert_eq!(off.fired_ns, 0);
        off.feed(80, 0, 0, 100, true); // a clock that steps back is a gap
        assert_eq!(off.in_burst, 0);
    }

    #[test]
    fn gates() {
        let (mut down, mut held) = ([1, 0, 1], [0; 3]);
        pad_pause_gate(true, &mut down, &mut held);
        assert_eq!((down, held), ([0; 3], [1, 0, 1]));
        down = [1, 1, 0];
        pad_pause_gate(false, &mut down, &mut held);
        assert_eq!((down, held), ([0, 1, 0], [1, 0, 0]));

        let (plus, minus) = (1u64 << B_PLUS, 1u64 << B_MINUS);
        let mut latch = 0;
        let mut poll = |buttons: u64, open| {
            let (mut b, mut s) = (buttons | 1, [5; 4]);
            (menu_gate(&mut latch, open, &mut b, &mut s), b, s[0])
        };
        assert_eq!(poll(minus, false), (false, minus | 1, 5));
        assert_eq!(poll(plus | minus, false), (true, 1, 5));
        assert_eq!(poll(plus, true), (false, 0, 0));
        assert_eq!(poll(0, false), (false, 1, 5));
        assert_eq!(poll(plus, false), (false, plus | 1, 5));
        let (mut latch, mut b) = (0, 1 << B_STICK_L | 1 << B_STICK_R);
        assert!(overlay_gate(&mut latch, &mut b) && b == 0 && latch == 1);
    }

    #[test]
    fn the_longest_deflection_wins() {
        let mut s = PhysicalState {
            keys_on: 1,
            keys: [0; KEY_COUNT],
            mouse_stick: [0, -20000],
            walk_key: 39, // lshift
            walk_scale: 0.5,
            pad_connected: 1,
            pad: [0; PAD_COUNT],
            pad_axes: [20000, 0, 0, 10000],
            pad_dead: [0.0; 2],
        };
        s.keys[23] = 1; // w
        s.keys[7] = 1; // g
        let a = resolve(&DEFAULTS, &s, 0);
        assert_eq!((a.sl, a.sr, a.shake_held), ([0, 32767], [0, -20000], 1));
        s.keys[39] = 1;
        assert_eq!(resolve(&DEFAULTS, &s, 0).sl, [20000, 0], "a walk is shorter than the pad's stick");
        s.walk_key = 1000;
        assert_eq!(resolve(&DEFAULTS, &s, 0).sl, [0, 32767]);
        s.mouse_stick = [i32::MIN; 2];
        assert_eq!(resolve(&DEFAULTS, &s, 9).sr, [i32::MIN; 2]);
        s.keys_on = 0;
        assert_eq!(resolve(&DEFAULTS, &s, 0), ActionState { sl: [20000, 0], sr: [0, -10000], ..Default::default() });
    }
}
