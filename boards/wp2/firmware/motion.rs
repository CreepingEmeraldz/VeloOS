// SPDX-License-Identifier: MIT (the technique: cmf-watch-sdk fw/wp2-stub/src/fx.rs, docs/recon.md "Transitions on the
// composer")
//! A screen transition as the display's own work: two still RGB888 pictures of figOS's that the composer moves at each
//! vsync, so it runs at the panel's rate while figOS draws nothing. The state (in the image, shell/src/surface.rs) and
//! the maths, for both halves: the image writes it on figOS's thread, the stub's hooks (stub/src/fx.rs) read it on the
//! stock's display threads, which run above figOS's: a read sees no half-written position (`pos` has two, `at` says
//! which). Compiled into both; its tests: `rustc --test motion.rs`.
#![allow(dead_code)]
use core::sync::atomic::{AtomicI32, AtomicU32, Ordering::*};

pub const W: i32 = 466;
pub const ONE: i32 = 65536;

/// The stock's frames pass.
pub const IDLE: u32 = 0;
/// The pictures have the panel, each vsync a frame.
pub const MOVING: u32 = 1;
/// It is over: the last position stays until figOS's own frame (`next`) comes, so nothing stale shows between them.
pub const HOLD: u32 = 2;

// how (board.h board_move_t)
/// the top one goes off to the right (back; a finger's), smaller on its way
pub const RIGHT: u32 = 0;
/// up over the edge (quick settings)
pub const UP: u32 = 1;
/// down (the launcher)
pub const DOWN: u32 = 2;
/// into the circle it came from (an app and its icon)
pub const GROW: u32 = 3;
/// smaller and gone where it stands (home)
pub const HOME: u32 = 4;
/// Not a transition: figOS's frames as they come (a list that moves), `want` the one to show. The stock's surface takes
/// one only when the panel is done with the last; here the next is ready meanwhile.
pub const LIVE: u32 = 5;
/// a page's way in, from the right
pub const PAGE: u32 = 6;
/// a top bar's blind: a sheet as UP, but only as deep as its own edge (`icon[0]`, a row); the screen shows below it
pub const BLIND: u32 = 7;
/// two pages side by side, the top one on the right (the face, its tiles, the notifications)
pub const SIDE: u32 = 8;
/// up from below, its icons fading in on the way (the app drawer, One UI Watch's)
pub const DRAWER: u32 = 9;

#[repr(C)]
pub struct Motion {
    pub phase: AtomicU32,
    pub how: AtomicU32,
    /// the stock's graphic_buffers of the two pictures: the one on top, the one under it
    pub bufs: [[AtomicU32; 8]; 2],
    /// how far the top one is out (0…ONE), its speed (ONE a second), when (ms)
    pub pos: [[AtomicI32; 3]; 2],
    pub at: AtomicU32,
    /// HOLD: figOS's next frame is `still` by now (1), or only queued (0)
    pub next: AtomicU32,
    /// figOS's view's surface (0: figOS has shown nothing), its two frame descriptors, and which one is shown now:
    /// every layer of that surface gets this one, whoever asked for the post, so the stock's own two buffers are never
    /// seen and never touched
    pub surface: AtomicU32,
    pub still: [[AtomicU32; 8]; 2],
    pub shows: AtomicU32,
    /// LIVE: the picture figOS wants shown, the one the composer got last
    pub want: AtomicU32,
    pub shown: AtomicU32,
    /// console `fps`: frames posted, ms from the first to the last of each run, the longest gap; the last post's ms
    pub posts: AtomicU32,
    pub ms: AtomicU32,
    pub worst: AtomicU32,
    pub last: AtomicU32,
    /// GROW: the circle, x, y, radius
    pub icon: [AtomicI32; 3],
    /// where the top picture is in the last frames posted (the driver's compose comes after the post, a band at a time, and
    /// two frames may wait): its scale, middle x, y, alpha; the newest's place in here
    pub looks: [[AtomicI32; 4]; 4],
    pub newest: AtomicU32,
    /// LIVE: what of frame k goes to the panel (board.h board_band_t): `bands` rectangles of it, each with a picture of its own over it or
    /// none (0: all of the frame, as it is). Written while the composer has nothing of that frame. Words: see `Row`
    pub bands: [AtomicU32; 2],
    pub rows: [[[AtomicU32; 8]; BANDS]; 2],
    /// one of them wasn't taken
    pub lost: AtomicU32,
    /// SIDE: what stays where it is over both pages (the page dots): two descriptors of figOS's, where each goes ([x0 | y0 << 16,
    /// x1 | y1 << 16], ends included; its first row is y0, its columns are the glass's), and which one is shown, from 1 (0: none)
    pub over: [[AtomicU32; 8]; 2],
    pub over_to: [[AtomicU32; 2]; 2],
    pub over_at: AtomicU32,
}
/// (the composer has 21 places, takes a frame's part only while 7 are free, and may have two frames)
pub const BANDS: usize = 7;

/// One band of a moving list's frame: its rectangle and the picture's [x0, y0, x1, y1], ends included, both on the panel; the picture's pixels,
/// bytes a row, size and format (the engine's; at 0: no picture), stretched over its rectangle. bare: nothing else is in the band, black.
#[derive(Clone, Copy, PartialEq, Debug)]
pub struct Row {
    pub band: [i32; 4],
    pub to: [i32; 4],
    pub at: u32,
    pub pitch: u32,
    pub size: [u32; 2],
    pub format: u32,
    pub bare: bool,
}
impl Row {
    /// What the composer can be given: even rectangles for the panel, the picture inside the band, no smaller than 1/15 of its pixels.
    pub fn good(&self, after: i32) -> bool {
        let ([x0, y0, x1, y1], [a, b, c, d]) = (self.band, self.to);
        let even = x0 & 1 == 0 && y0 & 1 == 0 && x1 & 1 == 1 && y1 & 1 == 1;
        let on = x0 >= 0 && y0 >= after && x0 < x1 && y0 < y1 && x1 < W && y1 < W;
        let [w, h] = self.size.map(|v| v as i32);
        even && on
            && (self.at == 0
                || (self.at & 1 == 0 && self.pitch & 1 == 0 && self.pitch >= self.size[0] * 2 && w >= 2 && h >= 2 && w <= 512 && h <= 512
                    && a >= x0 && b >= y0 && c <= x1 && d <= y1 && c > a && d > b && (c - a + 1) * 15 >= w && (d - b + 1) * 15 >= h))
    }
}
/// `newest` in LIVE, which has no looks: the composer is being given a frame, not known which yet; the one of this number (bit 0)
pub const TAKING: u32 = 8;
pub const TAKES: u32 = 4;

impl Motion {
    pub const fn new() -> Self {
        Motion {
            phase: AtomicU32::new(IDLE),
            how: AtomicU32::new(0),
            bufs: [const { [const { AtomicU32::new(0) }; 8] }; 2],
            pos: [const { [const { AtomicI32::new(0) }; 3] }; 2],
            at: AtomicU32::new(0),
            next: AtomicU32::new(0),
            surface: AtomicU32::new(0),
            still: [const { [const { AtomicU32::new(0) }; 8] }; 2],
            shows: AtomicU32::new(0),
            want: AtomicU32::new(0),
            shown: AtomicU32::new(0),
            posts: AtomicU32::new(0),
            ms: AtomicU32::new(0),
            worst: AtomicU32::new(0),
            last: AtomicU32::new(0),
            icon: [const { AtomicI32::new(0) }; 3],
            looks: [const { [const { AtomicI32::new(0) }; 4] }; 4],
            newest: AtomicU32::new(0),
            bands: [const { AtomicU32::new(0) }; 2],
            rows: [const { [const { [const { AtomicU32::new(0) }; 8] }; BANDS] }; 2],
            lost: AtomicU32::new(0),
            over: [const { [const { AtomicU32::new(0) }; 8] }; 2],
            over_to: [const { [const { AtomicU32::new(0) }; 2] }; 2],
            over_at: AtomicU32::new(0),
        }
    }

    pub fn set_row(&self, k: usize, i: usize, r: &Row) {
        let two = |a: i32, b: i32| a as u32 & 0xFFFF | (b as u32) << 16;
        let v = [two(r.band[0], r.band[1]), two(r.band[2], r.band[3]), two(r.to[0], r.to[1]), two(r.to[2], r.to[3]), r.at, r.pitch,
                 r.size[0] | r.size[1] << 16, r.format | u32::from(r.bare) << 31];
        for (cell, v) in self.rows[k & 1][i].iter().zip(v) {
            cell.store(v, Relaxed);
        }
    }

    /// Rectangle 0 (the band) or 1 (the picture's) of band i of frame k.
    #[inline(always)]
    pub fn rect(&self, k: usize, i: usize, which: usize) -> [i32; 4] {
        let r = &self.rows[k & 1][i];
        let (a, b) = (r[which * 2].load(Relaxed), r[which * 2 + 1].load(Relaxed));
        [a & 0xFFFF, a >> 16, b & 0xFFFF, b >> 16].map(|v| v as i32)
    }

    pub fn place(&self, out: i32, speed: i32, now: u32) {
        let k = self.at.load(Relaxed) ^ 1;
        for (cell, v) in self.pos[k as usize & 1].iter().zip([out, speed, now as i32]) {
            cell.store(v, Relaxed);
        }
        self.at.store(k, Release);
    }

    /// Where the top one is now: on from the last word of figOS's, whose thread may get no time for a few frames.
    pub fn out(&self, now: u32) -> i32 {
        let [out, speed, at] = [0, 1, 2].map(|i| self.pos[self.at.load(Acquire) as usize & 1][i].load(Relaxed));
        let ms = (now as i32).wrapping_sub(at).clamp(0, 60);
        (out + speed / 1000 * ms).clamp(0, ONE)
    }
}

/// A sheet's frame (UP, BLIND): the top picture's y (even, as the display engine takes), the rows [y0, y1] (ends included) each of
/// the two is seen in, None: not at all, and the alpha of the black over the under one.
pub struct Slide {
    pub top: Option<[i32; 4]>,
    pub under: Option<[i32; 4]>,
    pub y: i32,
    pub dark: u32,
}

pub fn slide(how: u32, out: i32, edge: i32) -> Slide {
    // (nav.c nav_draw's 0.5; menu.c fig__menu_parent_alpha's 0.65)
    let (h, shade) = if how == BLIND { (((edge + 1) & !1).clamp(2, W), 166) } else { (W, 128) };
    let d = part(h, out) & !1;
    let e = W - 1;
    Slide {
        top: (d < h).then_some([0, 0, e, h - 1 - d]),
        under: (h - d < W).then_some([0, h - d, e, e]),
        y: -d,
        dark: (shade - part(shade, out)) as u32,
    }
}

/// SIDE's frame: the x (even) where the right page begins, `W` before it the left one, and the columns [x0, x1] (ends
/// included) the right and the left one are seen in. No pixel is both's: the composer reads one picture's worth.
pub fn side(out: i32) -> (i32, Option<[i32; 4]>, Option<[i32; 4]>) {
    let (x, e) = (part(W, out.clamp(0, ONE)) & !1, W - 1);
    (x, (x < W).then_some([x, 0, e, e]), (x > 0).then_some([0, 0, x - 1, e]))
}

fn part(of: i32, k: i32) -> i32 {
    ((of as i64 * k as i64) >> 16) as i32
}

/// Any other transition's frame: only one picture is visible at a time (fade through black), so black corners around a
/// moving disc never show against the other picture and the composer reads half the memory. While `alpha > 0` only
/// `top` is shown scaled (4096 = 1) about its middle at (cx, cy) over pure black (`dark == 0`); once `alpha == 0` only
/// `under` is shown under black at `dark` (255 → 0).
#[derive(Clone, Copy, PartialEq, Debug)]
pub struct Look {
    pub scale: i32,
    pub cx: i32,
    pub cy: i32,
    pub alpha: i32,
    pub dark: i32,
}

pub fn look(how: u32, out: i32, icon: [i32; 3]) -> Look {
    const C: i32 = W / 2;
    let out = out.clamp(0, ONE);
    let o = ONE - out;
    let mut l = Look { scale: 4096 - part(819, out), cx: C, cy: C, alpha: 255, dark: 0 };
    let fade_top = |from: i32, to: i32| -> i32 {
        if out <= from { 255 } else { ((to - out) * 255 / (to - from)).clamp(1, 255) }
    };
    let rise_under = |from: i32| -> i32 {
        ((ONE - out) * 255 / (ONE - from)).clamp(0, 255)
    };
    match how {
        PAGE => {
            const SW: i32 = 3 * ONE / 4;
            l.cx += part(W * 23 / 20, out);
            if out < SW {
                l.alpha = fade_top(ONE / 2, SW);
            } else {
                l.alpha = 0;
                l.dark = rise_under(SW);
            }
        }
        GROW => {
            const SW: i32 = 4 * ONE / 5;
            let small = (icon[2] * 4096 / C).clamp(410, 4096); // (the engine: not under 1/15)
            // the app grows out of (or shrinks into) the icon's circle on black without fading
            let k = ((o - ONE / 5) * 5 / 4).max(0);
            l.scale = small + part(4096 - small, k);
            l.cx = icon[0] + part(C - icon[0], k);
            l.cy = icon[1] + part(C - icon[1], k);
            if out <= SW {
                l.alpha = 255;
            } else {
                l.alpha = 0;
                l.dark = rise_under(SW);
            }
        }
        HOME => {
            const SW: i32 = 3 * ONE / 4;
            l.scale = 4096 - part(1229, out);
            if out < SW {
                l.alpha = fade_top(ONE / 4, SW);
            } else {
                l.alpha = 0;
                l.dark = rise_under(SW);
            }
        }
        DRAWER => {
            // (the face is dark early: the icons are seen for most of the way up, and never stand where an app would grow)
            const SW: i32 = 4 * ONE / 5;
            l.cy += part(W * 11 / 20, out);
            l.scale = 4096 - part(410, out);
            if out < SW {
                l.alpha = fade_top(ONE / 4, SW);
            } else {
                l.alpha = 0;
                l.dark = rise_under(SW);
            }
        }
        DOWN => {
            const SW: i32 = 3 * ONE / 4;
            l.cy += part(W, out);
            l.scale = 4096 - part(492, out);
            if out < SW {
                l.alpha = fade_top(ONE / 2, SW);
            } else {
                l.alpha = 0;
                l.dark = rise_under(SW);
            }
        }
        _ => {
            const SW: i32 = 3 * ONE / 4;
            l.cx += part(W, out);
            if out < SW {
                l.alpha = fade_top(ONE / 2, SW);
            } else {
                l.alpha = 0;
                l.dark = rise_under(SW);
            }
        }
    }
    l
}

fn root(v: i32) -> i32 {
    let (mut r, mut bit) = (0, 1 << 9);
    while bit != 0 {
        if (r + bit) * (r + bit) <= v {
            r += bit;
        }
        bit >>= 1;
    }
    r
}

/// How far a circle's rows [y0, y1) reach each side of its middle.
fn reach(r: i32, cy: i32, y0: i32, y1: i32) -> i32 {
    let d = if y0 <= cy && cy <= y1 { 0 } else { (y0 - cy).abs().min((y1 - cy).abs()) };
    (root((r * r - d * d).max(0)) + 1).min(r)
}

/// The scaled picture's part in the frame's rectangle [x, y, w, h]: the pixels it shows, where, and whether it hides all
/// of the glass there; None: nothing of it is there. The composer cuts a frame into 7 of these, and the picture's disc is cut
/// in each to the widest it gets there.
/// ponytail: what's left between that and the disc is the picture's black corners, over a screen dark by then; pixels with
/// an alpha of their own (the engine's BGRA_6666) would make it a true disc, once a watch has shown it takes them.
pub fn band(scale: i32, cx: i32, cy: i32, f: [i32; 4]) -> Option<([i32; 4], [i32; 4], bool)> {
    const C: i32 = W / 2;
    let r = (C * scale) >> 12;
    let (y0, y1) = (f[1].max((cy - r + 1) & !1), (f[1] + f[3]).min((cy + r) & !1));
    if y1 - y0 < 2 {
        return None;
    }
    let half = reach(r, cy, y0, y1);
    let (x0, x1) = (f[0].max((cx - half + 1) & !1), (f[0] + f[2]).min((cx + half) & !1));
    if x1 - x0 < 2 {
        return None;
    }
    let at = |v: i32, c: i32| (C + ((v - c) * 4096).div_euclid(scale)).clamp(0, W);
    let (sx, sy) = (at(x0, cx).min(W - 2) & !1, at(y0, cy).min(W - 1));
    let (ex, ey) = (((at(x1, cx) + 1) & !1).max(sx + 2), at(y1, cy).max(sy + 1));
    let glass = reach(C, C, f[1], f[1] + f[3]);
    let hides = y0 == f[1] && y1 == f[1] + f[3] && x0 <= f[0].max(C - glass) && x1 >= (f[0] + f[2]).min(C + glass);
    Some(([sx, sy, ex - sx, ey - sy], [x0, y0, x1 - x0, y1 - y0], hides))
}

/// All of the focused view (figOS's) is due at the next vsync, as the stock's drags ask for it (cmf-watch-sdk
/// docs/recon.md, "Page dots", "A frame on request"). JX402 1.0.0.73.
#[cfg(target_os = "none")]
pub fn repaint() {
    use core::mem::transmute;
    // the view manager: +0x10 its dirty area, +0x44 the focused view, +0x5E bit 0 a post is due, +0x64 its mutex
    const VIEWS: u32 = 0x3804_39B4;
    unsafe {
        let join: extern "C" fn(u32, u32, *const i16) = transmute(0x101B_EC29usize); // ui_region_merge(to, a, b)
        let lock: extern "C" fn(u32, i32) -> i32 = transmute(0x101B_E219usize); // os_mutex_lock(mutex, ms)
        let unlock: extern "C" fn(u32) -> i32 = transmute(0x1019_9DF5usize);
        let view = ((VIEWS + 0x44) as *const u32).read_volatile();
        // laid out, not hidden or paused
        if view == 0 || ((view + 0x10) as *const u8).read_volatile() & 0xD != 8 {
            return;
        }
        let area = [0i16, 0, W as i16 - 1, W as i16 - 1];
        let set = |a: u32| (a as *mut u8).write_volatile((a as *const u8).read_volatile() | 1);
        lock(VIEWS + 0x64, -1);
        join(VIEWS + 0x10, VIEWS + 0x10, area.as_ptr());
        set(view + 0x11);
        set(VIEWS + 0x5E);
        unlock(VIEWS + 0x64);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn sheet_fills_the_panel_once() {
        for (how, edge) in [(UP, 0), (BLIND, 466), (BLIND, 301), (BLIND, 372), (BLIND, 0), (BLIND, 9000)] {
        for out in (0..=ONE).step_by(97).chain([ONE]) {
            let s = slide(how, out, edge);
            let area = |r: Option<[i32; 4]>| r.map_or(0, |[a, b, c, d]| {
                assert!(a == 0 && c == W - 1 && b >= 0 && b <= d && d < W && b % 2 == 0 && d % 2 == 1);
                (c - a + 1) * (d - b + 1)
            });
            assert_eq!(area(s.top) + area(s.under), W * W);
            if let Some([_, _, _, d]) = s.top { assert!(d < s.y + W); } // it has pixels for all of it
        }
        assert_eq!((slide(how, ONE, edge).top, slide(how, ONE, edge).dark), (None, 0));
        }
        assert_eq!((slide(UP, 0, 0).under, slide(BLIND, 0, 466).under), (None, None));
        assert_eq!(slide(BLIND, 0, 301).under, Some([0, 302, W - 1, W - 1]));
    }

    #[test]
    fn pages_meet_side_by_side() {
        for out in (0..=ONE).step_by(97).chain([ONE]) {
            let (x, right, left) = side(out);
            let wide = |r: Option<[i32; 4]>| r.map_or(0, |[a, b, c, d]| {
                assert!(a % 2 == 0 && c % 2 == 1 && a < c && (b, d) == (0, W - 1));
                c - a + 1
            });
            assert_eq!(wide(right) + wide(left), W);
            if let Some([a, _, c, _]) = right { assert!(a == x && c - x < W); } // it has pixels for all of it
            if let Some([a, _, c, _]) = left { assert!(a - (x - W) >= 0 && c - (x - W) == W - 1); }
        }
        assert_eq!((side(0).2, side(ONE).1), (None, None));
    }

    const ICON: [i32; 3] = [103, 160, 59];
    const ALL: [u32; 6] = [RIGHT, DOWN, GROW, HOME, PAGE, DRAWER];

    #[test]
    fn looks_begin_and_end_at_rest() {
        for how in ALL {
            let at_rest = look(how, 0, ICON);
            assert_eq!((at_rest.scale, at_rest.cx, at_rest.cy, at_rest.alpha, at_rest.dark), (4096, 233, 233, 255, 0), "{how}");
            let gone = look(how, ONE, ICON);
            assert_eq!((gone.alpha, gone.dark), (0, 0), "{how}");
            let mut was = at_rest;
            let mut switched = false;
            for out in (0..=ONE).step_by(ONE as usize / 200) {
                let l = look(how, out, ICON);
                assert!((0..=255).contains(&l.alpha) && (0..=255).contains(&l.dark) && (410..=4096).contains(&l.scale));
                assert!(l.scale <= was.scale);
                if was.alpha > 0 && l.alpha > 0 {
                    assert!((l.alpha - was.alpha).abs() < 8, "{how} {out}");
                    assert_eq!(l.dark, 0);
                } else if was.alpha == 0 && l.alpha == 0 {
                    assert!((l.dark - was.dark).abs() < 8 && l.dark <= was.dark, "{how} {out}");
                } else {
                    assert!(!switched, "{how} switched twice at {out}");
                    switched = true;
                    assert!(l.alpha == 0 && l.dark >= 245, "{how} {out}: bad switch dark={}", l.dark);
                    if how != GROW {
                        assert!(was.alpha < 8, "{how} {out}: faded top alpha={}", was.alpha);
                    }
                }
                was = l;
            }
            assert!(switched, "{how} never switched");
        }
    }

    #[test]
    fn never_both_pictures_in_one_look() {
        for how in ALL {
            for out in (0..=ONE).step_by(331).chain([ONE]) {
                let l = look(how, out, ICON);
                assert!(l.alpha == 0 || l.dark == 0, "{how} {out}: alpha={} dark={}", l.alpha, l.dark);
            }
        }
    }

    #[test]
    fn bands_meet() {
        assert_eq!(band(4096, 233, 233, [0, 200, W, 66]), Some(([0, 200, W, 66], [0, 200, W, 66], true)));
        assert_eq!(band(4096, 233 + W, 233, [0, 0, W, W]), None);
        for how in ALL {
            for out in (0..ONE).step_by(331) {
                let l = look(how, out, ICON);
                if l.alpha == 0 { continue; }
                let mut end = None;
                for k in 0..7 {
                    let f = [0, k * 66, W, if k == 6 { W - 6 * 66 } else { 66 }];
                    let Some((s, d, hides)) = band(l.scale, l.cx, l.cy, f) else { continue };
                    for i in 0..2 {
                        assert!(s[i] >= 0 && s[i] + s[i + 2] <= W && s[i + 2] > 0 && d[i] >= f[i] && d[i] + d[i + 2] <= f[i] + f[i + 2] && d[i] % 2 == 0);
                        assert!((s[i + 2] * l.scale / 4096 - d[i + 2]).abs() <= 6, "{how} {out} {k} {s:?} {d:?}");
                        assert!(d[i + 2] * 15 >= s[i + 2]);
                    }
                    if let Some(e) = end { assert_eq!((s[1], d[1]), e); } // the next band goes on where this one ended
                    end = Some((s[1] + s[3], d[1] + d[3]));
                    // none of the disc is cut, none of the glass bare
                    for y in d[1]..d[1] + d[3] {
                        let wide = |r: i32, c: i32| root((r * r - (y - c) * (y - c)).max(0));
                        let h = wide((233 * l.scale) >> 12, l.cy);
                        assert!(d[0] <= (l.cx - h).max(0) + 1 && d[0] + d[2] >= (l.cx + h).min(W) - 1);
                        let g = wide(233, 233);
                        if hides { assert!(d[0] <= 233 - g && d[0] + d[2] >= 233 + g); }
                    }
                }
            }
        }
    }

    #[test]
    fn rows_come_back_as_they_went() {
        let m = Motion::new();
        let r = Row { band: [0, 100, 465, 201], to: [26, 103, 439, 199], at: 0x3812_3456, pitch: 828, size: [414, 104], format: 4, bare: true };
        assert!(r.good(100) && !r.good(102));
        m.set_row(1, 6, &r);
        assert_eq!((m.rect(1, 6, 0), m.rect(1, 6, 1)), (r.band, r.to));
        let w = [4, 5, 6, 7].map(|i| m.rows[1][6][i].load(Relaxed));
        assert_eq!(w, [0x3812_3456, 828, 414 | 104 << 16, 4 | 1 << 31]);
        assert!(Row { at: 0, to: [0; 4], ..r }.good(0));
        for bad in [Row { band: [1, 100, 465, 201], ..r }, Row { band: [0, 100, 465, 200], ..r }, Row { band: [0, 100, 467, 201], ..r }, Row { at: 1, ..r },
                    Row { to: [26, 99, 439, 199], ..r }, Row { to: [26, 103, 439, 202], ..r }, Row { to: [26, 103, 30, 199], ..r }, Row { pitch: 826, ..r }] {
            assert!(!bad.good(0), "{bad:?}");
        }
    }

    #[test]
    fn goes_on_by_itself() {
        let m = Motion::new();
        m.place(1000, 6_000_000, 500);
        assert_eq!((m.out(500), m.out(510), m.out(499)), (1000, 61_000, 1000));
        assert_eq!(m.out(9000), ONE); // clamped, and at most 60 ms ahead
        m.place(5000, 0, 520);
        assert_eq!(m.out(560), 5000);
    }
}
