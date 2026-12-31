//! The tables' lumen.ini lines (bind_, TOTK_BIND_<action>) and the remapping rows' edits.

use super::*;

/// action's inputs in a table become list: its old ones go, the new ones are appended (the table keeps its order
/// otherwise).
fn put(table: &mut [Binding], n: &mut i32, action: i32, list: &[u8]) {
    let mut w = 0;
    for i in 0..entries(table, *n).len() {
        if i32::from(table[i].action) != action {
            table[w] = table[i];
            w += 1;
        }
    }
    for (slot, &input) in table[w..].iter_mut().zip(list) {
        *slot = Binding { input, action: action as u8 };
        w += 1;
    }
    *n = w as i32;
}

/// The same inputs in any order (the menu appends; a line lists them its own way).
fn same_set(mut a: Vec<u8>, mut b: Vec<u8>) -> bool {
    a.sort_unstable();
    b.sort_unstable();
    a == b
}

fn trim(mut s: &[u8]) -> &[u8] {
    while let [b' ' | b'\t', rest @ ..] = s {
        s = rest;
    }
    while let [rest @ .., b' ' | b'\t' | b'\r'] = s {
        s = rest;
    }
    s
}

/// What follows prefix (any case) in s, trimmed.
fn after<'a>(s: &'a [u8], prefix: &[u8]) -> Option<&'a [u8]> {
    s.split_at_checked(prefix.len()).filter(|(p, _)| p.eq_ignore_ascii_case(prefix)).map(|(_, rest)| trim(rest))
}

/// Each action's setting, in action order.
pub fn settings() -> impl Iterator<Item = (i32, String)> {
    ACTION_NAMES.iter().zip(0..).map(|(name, a)| (a, format!("TOTK_BIND_{}", name.to_string_lossy())))
}

const ACTIONS: std::ops::Range<i32> = 0..ACTION_COUNT as i32;
const LAYOUTS: std::ops::Range<i32> = 0..PAD_LAYOUT_COUNT as i32;

impl InputMap {
    fn put_keys(&mut self, action: i32, list: &[u8]) {
        put(&mut self.keys, &mut self.nkeys, action, list);
    }

    fn put_pads(&mut self, layout: i32, action: i32, list: &[u8]) {
        let l = layout as usize;
        put(&mut self.pads[l], &mut self.npads[l], action, list);
    }

    /// Replaces every binding of the action `button` with `list` (see input_map.h). Entries that say nothing are
    /// logged and skipped; when none says anything the action keeps its bindings and the answer is false.
    pub fn bind(&mut self, button: &[u8], list: &[u8], log: &mut dyn FnMut(&[u8])) -> bool {
        let Some(action) = index_of(&ACTION_NAMES, button) else {
            log(&[b"input: bind: unknown button '", button, b"'"].concat());
            return false;
        };
        let action = action as i32;
        let (mut keys, mut pads) = (Vec::new(), Vec::new());
        let (mut none, mut default_keys, mut default_pads, mut bad) = (false, false, false, false);
        // A line is read to its 255th byte, as it always was.
        for entry in list[..list.len().min(255)].split(|&c| c == b',').filter(|e| !e.is_empty()) {
            let entry = trim(entry);
            if entry.eq_ignore_ascii_case(b"none") {
                none = true;
                continue;
            }
            let pad = after(entry, b"pad:").filter(|_| action < B_SL_LEFT);
            if [pad, after(entry, b"key:")].iter().flatten().any(|name| name.eq_ignore_ascii_case(b"default")) {
                *(if pad.is_some() { &mut default_pads } else { &mut default_keys }) = true;
            } else if let Some(p) = pad.and_then(|name| index_of(&PAD_NAMES, name)) {
                pads.push(p as u8 + 1);
            } else if let Some(k) = after(entry, b"key:").and_then(|name| index_of(&KEY_NAMES, name)) {
                keys.push(k as u8 + 1);
            } else {
                bad = true;
                let why = b"' (expected pad:<name> or key:<name>; stick directions and SHAKE take keys only)";
                log(&[b"input: bind ", button, b": ignoring '", entry, why].concat());
            }
        }
        if keys.is_empty() && pads.is_empty() && !none && !default_keys && !default_pads {
            if bad {
                log(&[b"input: bind ", button, b": no valid entry, keeping the defaults"].concat());
            }
            return false;
        }
        let mut list: Vec<u8> = DEFAULTS.keys_of(action).filter(|_| default_keys).collect();
        list.extend(&keys);
        self.put_keys(action, &list);
        // A bind line names physical buttons: the same in every layout.
        for l in LAYOUTS {
            let mut list: Vec<u8> = DEFAULTS.pads_of(action, l).filter(|_| default_pads).collect();
            list.extend(&pads);
            self.put_pads(l, action, &list);
        }
        true
    }

    /// The defaults with the settings' lines applied: get(name) is a setting's value.
    pub fn configured(mut get: impl FnMut(&str) -> Option<Vec<u8>>, log: &mut dyn FnMut(&[u8])) -> Self {
        let mut m = DEFAULTS;
        let mut lined = [false; ACTION_COUNT];
        for ((name, (_, var)), lined) in ACTION_NAMES.iter().zip(settings()).zip(&mut lined) {
            let Some(line) = get(&var).filter(|line| !line.is_empty()) else { continue };
            if m.bind(name.to_bytes(), &line, log) {
                *lined = true;
                log(&[b"input: BIND_", name.to_bytes(), b" = ", &line].concat());
            }
        }
        // A key a line binds leaves the defaults of the actions without a line, as the remapping rows move a key: with
        // bind_X = key:t, T presses X only, not also Y, whose defaults hold it.
        let (with, without): (Vec<i32>, Vec<i32>) = ACTIONS.partition(|&a| lined[a as usize]);
        let bound: Vec<u8> = with.iter().flat_map(|&a| m.keys_of(a)).collect();
        for a in without {
            let (gone, kept): (Vec<u8>, Vec<u8>) = m.keys_of(a).partition(|key| bound.contains(key));
            if !gone.is_empty() {
                m.put_keys(a, &kept);
            }
        }
        m
    }

    /// Key slot of action becomes key, 0 clears it. A key another action has moves here: that action is the answer, -1
    /// when none lost it. An action, slot or key that is none changes nothing.
    pub fn set_key(&mut self, action: i32, slot: i32, key: i32) -> i32 {
        let (Ok(slot), Ok(key)) = (usize::try_from(slot), u8::try_from(key)) else { return -1 };
        if !ACTIONS.contains(&action) || usize::from(key) >= KEY_COUNT {
            return -1;
        }
        let mut list: Vec<u8> = self.keys_of(action).collect();
        let mut lost = -1;
        if key != 0 {
            let other = |b: &&Binding| b.input == key && i32::from(b.action) != action;
            if let Some(b) = self.keys().iter().rfind(other) {
                lost = b.action.into();
                let rest: Vec<u8> = self.keys_of(lost).filter(|&k| k != key).collect();
                self.put_keys(lost, &rest);
            }
            list.retain(|&k| k != key); // the key once in this action's list too
            match list.get_mut(slot) {
                Some(old) => *old = key,
                None => list.push(key),
            }
        } else if slot < list.len() {
            list.remove(slot);
        }
        self.put_keys(action, &list);
        lost
    }

    /// Every action has its default gamepad buttons in layout.
    fn pads_at_defaults(&self, layout: i32) -> bool {
        (0..B_SL_LEFT).all(|a| same_set(self.pads_of(a, layout).collect(), DEFAULTS.pads_of(a, layout).collect()))
    }

    /// action's gamepad button in layout becomes pad, 0 clears it (see input_map.h); the action that had pad and takes
    /// the old button is the answer, -1 when none. An action, layout or pad that is none changes nothing.
    pub fn set_pad(&mut self, action: i32, layout: i32, pad: i32) -> i32 {
        let Ok(pad) = u8::try_from(pad) else { return -1 };
        if !ACTIONS.contains(&action) || !LAYOUTS.contains(&layout) || usize::from(pad) >= PAD_COUNT {
            return -1;
        }
        let mine = self.pads_of(action, layout).next();
        let taken = |b: &&Binding| pad != 0 && b.input == pad && i32::from(b.action) != action;
        let other = self.pads(layout).iter().rfind(taken).map(|b| i32::from(b.action));
        if let Some(other) = other {
            // the other action gives up pad and takes this action's old button
            let mut list: Vec<u8> = self.pads_of(other, layout).filter(|&p| p != pad).collect();
            list.extend(mine.filter(|&p| p != pad));
            self.put_pads(layout, other, &list);
        }
        self.put_pads(layout, action, if pad != 0 { std::slice::from_ref(&pad) } else { &[] });
        if self.pads_at_defaults(layout) {
            // put back as it was: the layout setting moves the face buttons again
            (self.pads, self.npads) = (DEFAULTS.pads, DEFAULTS.npads);
        } else {
            for pin in [B_A, B_B, B_X, B_Y, action].into_iter().chain(other) {
                let list: Vec<u8> = self.pads_of(pin, layout).collect();
                LAYOUTS.filter(|&l| l != layout).for_each(|l| self.put_pads(l, pin, &list));
            }
        }
        other.unwrap_or(-1)
    }

    /// The bind_ value that gives action its bindings: "" when they are the defaults, "none" for no input.
    pub fn line(&self, action: i32) -> Vec<u8> {
        let default_keys = same_set(self.keys_of(action).collect(), DEFAULTS.keys_of(action).collect());
        let default_pads = LAYOUTS
            .into_iter()
            .all(|l| same_set(self.pads_of(action, l).collect(), DEFAULTS.pads_of(action, l).collect()));
        if default_keys && default_pads {
            return Vec::new();
        }
        let entry = |kind: &str, name: Option<&CStr>| Some([kind.as_bytes(), name?.to_bytes()].concat());
        let mut parts = Vec::new();
        if default_keys {
            parts.push(b"key:default".to_vec());
        } else {
            parts.extend(self.keys_of(action).filter_map(|k| entry("key:", key_name(k.into()))));
        }
        if !default_pads {
            let pads = self.pads_of(action, PAD_LAYOUT_NINTENDO);
            parts.extend(pads.filter_map(|p| entry("pad:", pad_name(p.into()))));
        } else if action < B_SL_LEFT {
            parts.push(b"pad:default".to_vec());
        }
        if parts.is_empty() { b"none".to_vec() } else { parts.join(&b", "[..]) }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const LB: i32 = 7; // PAD_L
    const PADDLE: i32 = 17; // PAD_LPADDLE1
    const SOUTH: i32 = 1;
    const EAST: i32 = 2;

    fn id(name: &str) -> i32 {
        i32::from(key(name))
    }

    fn line(m: &InputMap, action: i32) -> String {
        String::from_utf8(m.line(action)).unwrap()
    }

    fn bind(m: &mut InputMap, button: &str, list: &str) -> (bool, Vec<String>) {
        let mut log = Vec::new();
        let ok = m.bind(button.as_bytes(), list.as_bytes(), &mut |l| log.push(String::from_utf8_lossy(l).into_owned()));
        (ok, log)
    }

    fn configured(lines: &[(&str, &str)]) -> InputMap {
        let get = |var: &str| {
            let action = var.strip_prefix("TOTK_BIND_").unwrap();
            lines.iter().find(|(a, _)| *a == action).map(|(_, v)| v.as_bytes().to_vec())
        };
        InputMap::configured(get, &mut |_| ())
    }

    #[test]
    fn a_line_replaces_an_action() {
        let mut m = DEFAULTS;
        assert_eq!(bind(&mut m, "zl", " Key:Mouse_X1 ,pad: LPaddle1,,key:default"), (true, vec![]));
        assert_eq!(line(&m, 8), "key:mouse_r, key:z, key:mouse_x1, pad:lpaddle1");
        assert!(m.pads_of(8, 0).eq(m.pads_of(8, 1)) && m.pads_of(8, 0).eq([PADDLE as u8]));
        assert_eq!(bind(&mut m, "SHAKE", "none"), (true, vec![]));
        assert_eq!(line(&m, B_SHAKE), "none");
        assert_eq!(bind(&mut m, "SHAKE", "key:default"), (true, vec![]));
        assert_eq!(line(&m, B_SHAKE), "");
    }

    #[test]
    fn entries_that_say_nothing() {
        let mut m = DEFAULTS;
        let hint = "(expected pad:<name> or key:<name>; stick directions and SHAKE take keys only)";
        let log = |entries: &[&str], action: &str| -> Vec<String> {
            entries.iter().map(|e| format!("input: bind {action}: ignoring '{e}' {hint}")).collect()
        };
        let (ok, seen) = bind(&mut m, "A", "key:f1,pad:q, ,key:k");
        assert_eq!((ok, seen), (true, log(&["key:f1", "pad:q", ""], "A")));
        assert_eq!(line(&m, B_A), "key:k");
        let before = m;
        let (ok, seen) = bind(&mut m, "LSTICK_UP", "pad:default");
        let mut want = log(&["pad:default"], "LSTICK_UP");
        want.push("input: bind LSTICK_UP: no valid entry, keeping the defaults".into());
        assert_eq!((ok, seen, m), (false, want, before));
        assert_eq!(bind(&mut m, "START", "key:a"), (false, vec!["input: bind: unknown button 'START'".into()]));
        assert_eq!(bind(&mut m, "A", ",,"), (false, vec![]));
        // cut at 255 bytes: the last name with it
        let (ok, seen) = bind(&mut m, "A", &format!("{}key:mouse_l", "key:a,".repeat(41)));
        assert_eq!((ok, seen), (true, log(&["key:mouse"], "A")));
        assert_eq!(m.keys_of(B_A).count(), 41);
    }

    #[test]
    fn a_bound_key_leaves_the_defaults() {
        let m = configured(&[("X", "key:t"), ("Y", ""), ("A", "key:none")]);
        assert_eq!(line(&m, B_X), "key:t");
        assert_eq!(line(&m, B_Y), "key:mouse_l, pad:default");
        assert_eq!(line(&m, B_A), "", "a line without a valid entry");
        // two lines may both name a key
        let m = configured(&[("X", "key:t"), ("Y", "key:t")]);
        assert_eq!((line(&m, B_X), line(&m, B_Y)), ("key:t".into(), "key:t".into()));
        assert_eq!(configured(&[]), DEFAULTS);
    }

    #[test]
    fn a_table_has_an_end() {
        let all = "key:k,".repeat(42);
        let m = configured(&[("A", &all), ("B", &all), ("X", &all)]);
        assert_eq!(m.nkeys, KEYS_MAX as i32);
        let mut m = InputMap { nkeys: i32::MAX, npads: [i32::MIN, 1000], ..m };
        assert_eq!((m.keys().len(), m.pads(0).len(), m.pads(1).len()), (KEYS_MAX, 0, PADS_MAX));
        m.set_key(B_A, 0, id("j"));
        m.set_pad(B_A, 1, LB);
        assert!(m.nkeys as usize <= KEYS_MAX && m.npads.iter().all(|&n| n as usize <= PADS_MAX));
    }

    #[test]
    fn keys_move() {
        let mut m = DEFAULTS;
        assert_eq!(m.set_key(B_X, 0, id("e")), B_A, "E was A's");
        assert_eq!((line(&m, B_X), line(&m, B_A)), ("key:e, pad:default".into(), "pad:default".into()));
        assert_eq!(m.set_key(B_X, 1, id("j")), -1);
        assert_eq!(m.set_key(B_X, 0, 0), -1);
        assert_eq!(line(&m, B_X), "key:j, pad:default");
        assert_eq!(m.set_key(B_X, 5, 0), -1, "an empty slot");
        assert_eq!(m.set_key(B_X, 0, id("space")), -1);
        assert_eq!(m.set_key(B_A, 0, id("e")), -1);
        assert_eq!((line(&m, B_X), line(&m, B_A)), (String::new(), String::new()));
    }

    #[test]
    fn pads_swap_and_are_physical() {
        let mut m = DEFAULTS;
        assert_eq!(m.set_pad(B_A, PAD_LAYOUT_XBOX, PADDLE), -1);
        assert_eq!(line(&m, B_A), "key:default, pad:lpaddle1");
        assert!(m.pads_of(B_B, 0).eq([EAST as u8]), "the face buttons as in the layout of the change");
        assert_eq!(m.set_pad(B_A, PAD_LAYOUT_XBOX, LB), 6, "L takes the paddle");
        assert_eq!(line(&m, 6), "key:default, pad:lpaddle1");
        assert_eq!(m.set_pad(B_A, PAD_LAYOUT_XBOX, 0), -1);
        assert_eq!(line(&m, B_A), "key:default");
        assert_eq!(m.set_pad(6, PAD_LAYOUT_XBOX, LB), -1);
        assert_eq!(m.set_pad(B_A, PAD_LAYOUT_XBOX, SOUTH), -1);
        assert_eq!((m.pads, m.npads), (DEFAULTS.pads, DEFAULTS.npads), "all back: the layouts differ again");
    }

    #[test]
    fn lines_read_back() {
        let mut m = DEFAULTS;
        m.set_key(B_SHAKE, 0, id("num_add"));
        m.set_key(10, 1, id("grave"));
        m.set_pad(B_SHAKE - 13, 0, PADDLE);
        let lines: Vec<(String, String)> =
            settings().map(|(a, var)| (var["TOTK_BIND_".len()..].into(), line(&m, a))).collect();
        let lines: Vec<(&str, &str)> = lines.iter().map(|(a, v)| (&**a, &**v)).collect();
        let back = configured(&lines);
        for (a, _) in settings() {
            assert_eq!(line(&back, a), line(&m, a));
            assert!(LAYOUTS.into_iter().all(|l| same_set(back.pads_of(a, l).collect(), m.pads_of(a, l).collect())));
        }
    }

    #[test]
    fn ids_that_are_none() {
        let mut m = DEFAULTS;
        for bad in [-1, 256, i32::MAX, i32::MIN] {
            assert_eq!([m.set_key(bad, 0, 1), m.set_key(0, 0, bad), m.set_pad(bad, 0, 1)], [-1; 3]);
            assert_eq!([m.set_pad(0, bad, 1), m.set_pad(0, 0, bad)], [-1; 2]);
            assert_eq!(m.pads_of(0, bad).count(), 0);
        }
        assert_eq!(
            [m.set_key(0, 0, KEY_COUNT as i32), m.set_key(0, -1, 1), m.set_pad(0, 0, PAD_COUNT as i32)],
            [-1; 3]
        );
        assert_eq!(m, DEFAULTS);
    }
}
