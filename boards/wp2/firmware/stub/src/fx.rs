// SPDX-License-Identifier: MIT (ported from cmf-watch-sdk fw/wp2-stub/src/fx.rs)
//! figOS's transitions on the stock's composer (../../motion.rs). Two hooks, both on the stock's display threads, whose
//! stacks have ~200 bytes to spare: layers are written in place in the stock's array, and nothing here blocks but the
//! stock's own calls. The code is in NOR and outlives the image; the state is the image's, by StubRam `open_timer`
//! (Cinder's, unused in this firmware; 0 while no image runs).
use crate::motion::{band, look, repaint, side, slide, Motion, BANDS, BLIND, HOLD, IDLE, LIVE, ONE, SIDE, TAKES, TAKING, UP, W};
use core::sync::atomic::Ordering::{Acquire, Relaxed, Release};
use wp2_core::layout::stub_ram;
use wp2_core::stock::SYS_CLOCK_TICK_GET;

macro_rules! stock {
    ($addr:expr, fn($($t:ty),*) $(-> $r:ty)?) => {
        unsafe { core::mem::transmute::<usize, extern "C" fn($($t),*) $(-> $r)?>($addr as usize) }
    };
}

// JX402 1.0.0.73 (cmf-watch-sdk docs/recon.md, "Page dots", "Transitions on the composer")
const POST: usize = 0x1010_184D; // display_composer_post(layers, count, flags)
const DE_COMPOSE: usize = 0x2FFB_35BD; // the display engine driver's compose
const BLEND: u8 = 2; // over what is below, by the colour's alpha
/// The colour of a layer with pixels, which nothing else reads: it is the top picture, placed as Motion::looks[low bits].
const SCALED: u32 = 0x5A5A_0000;
/// And one that is a picture of a moving list's: Motion::rows[bit 3][low bits].
const ROWS: u32 = 0x5A5B_0000;
const RGB_888: u32 = 1;
const ALL: [i32; 4] = [0, 0, W - 1, W - 1];

/// ui_layer_t; areas are x1, y1, x2, y2, both ends in.
#[repr(C)]
#[derive(Clone, Copy)]
pub struct Layer {
    buf: u32, // graphic_buffer_t, 0: `color`
    color: u32,
    crop: [i16; 4],
    frame: [i16; 4],
    blending: u8,
    _pad: [u8; 2],
    resident: u8, // 0: the composer holds a reference to `buf` until the frame is out
    cleanup: u32,
    data: u32,
}
const _: () = assert!(core::mem::size_of::<Layer>() == 0x24);
const NONE: Layer = Layer { buf: 0, color: 0, crop: [0; 4], frame: [0; 4], blending: 0, _pad: [0; 2], resident: 0, cleanup: 0, data: 0 };

fn motion() -> Option<&'static Motion> {
    unsafe { (stub_ram().open_timer as *const Motion).as_ref() }
}

pub fn now() -> u32 {
    stock!(SYS_CLOCK_TICK_GET, fn() -> u64)() as u32
}

/// Replaces `bl display_composer_post` at 0x1018D0BE, the view manager's only one.
pub extern "C" fn post(layers: *mut Layer, count: u32, flags: u32) -> i32 {
    let send = |l, n, f| stock!(POST, fn(*mut Layer, u32, u32) -> i32)(l, n, f);
    let Some(m) = motion() else { return send(layers, count, flags) };
    if !(1..=3).contains(&count) {
        return send(layers, count, flags);
    }
    // figOS's surface shows figOS's frame: posted by figOS or by anything of the stock's that found the view due again
    let (surface, mut ours) = (m.surface.load(Acquire), false);
    for k in 0..count as usize {
        let l = unsafe { &mut *layers.add(k) };
        if surface != 0 && l.data == surface && l.buf != 0 {
            l.buf = m.still[m.shows.load(Acquire) as usize & 1].as_ptr() as u32;
            l.resident = 0;
            ours = true;
        }
    }
    let phase = m.phase.load(Acquire);
    if phase == IDLE {
        return send(layers, count, flags);
    }
    let own = |k: usize| unsafe { layers.add(k).read() };
    // figOS's own frame is here: the stock's again
    if phase == HOLD && ours && m.next.load(Acquire) == 1 {
        m.phase.store(IDLE, Relaxed);
        return send(layers, count, flags);
    }
    // the stock's frames that don't show are done with, as its view manager drops its own
    for k in 0..count as usize {
        let l = own(k);
        if l.cleanup != 0 {
            stock!(l.cleanup, fn(u32))(l.data);
        }
    }
    let t = now();
    // (the stock's array has 3, its layers are the last `count`)
    let end = unsafe { layers.add(count as usize) };
    let live = m.how.load(Relaxed) == LIVE;
    // which of a moving list's two frames is on its way, for wp2_live_read: between the look at `want` and the composer's own reference
    // (it may wait for a place in between) nothing else says that this one is about to be read, and figOS drew into it
    if live {
        m.newest.store(TAKING, Release);
    }
    let k = m.want.load(Acquire);
    if live {
        m.newest.store(TAKES | k & 1, Release);
    }
    let mut r = 0;
    let bands = if live { (m.bands[k as usize & 1].load(Acquire) as usize).min(BANDS) } else { 0 };
    // a moving list's frame a band at a time, each of two layers at most: a post without POST_FULL_SCREEN_OPT (4) is one band, its layers'
    // own rectangle, and the panel gets a frame's one after another
    for i in 0..bands {
        let n = row(m, end, k as usize & 1, i);
        let edge = u32::from(i == 0) | u32::from(i + 1 == bands) << 1;
        if send(unsafe { end.sub(n) }, n as u32, flags & !7 | edge) < 0 {
            m.lost.store(1, Relaxed);
        }
    }
    let n = if bands != 0 {
        0
    } else if live {
        unsafe { put(end.sub(1), m.bufs[k as usize & 1].as_ptr() as u32, 0, ALL, 0) };
        1
    } else if m.how.load(Relaxed) == SIDE {
        sides(m, end, m.out(t))
    } else {
        compose(m, end, m.out(t))
    };
    // FIRST_ and LAST_POST_IN_FRAME: all of the panel
    if n != 0 {
        r = send(unsafe { end.sub(n) }, n as u32, flags | 3);
        if r < 0 && m.over_at.swap(0, Relaxed) != 0 && n > 1 {
            r = send(unsafe { end.sub(n) }, n as u32 - 1, flags | 3); // (not three pictures: the pages without what is over them)
        }
    }
    if live {
        m.shown.store(k, Release); // (the composer holds it by now)
        m.newest.store(0, Release);
    }
    if phase != HOLD {
        let gap = t.wrapping_sub(m.last.swap(t, Relaxed));
        m.posts.fetch_add(1, Relaxed);
        if gap < 500 {
            m.ms.fetch_add(gap, Relaxed);
            m.worst.fetch_max(gap, Relaxed);
        }
        if !live || m.want.load(Acquire) != k {
            repaint();
        }
    }
    r
}

/// Band i of a moving list's frame k: the frame there, the picture over it. How many layers.
#[inline(never)]
fn row(m: &Motion, end: *mut Layer, k: usize, i: usize) -> usize {
    let buf = m.bufs[k].as_ptr() as u32;
    let mut n = 0;
    if m.rows[k][i][4].load(Relaxed) != 0 {
        n = 1;
        unsafe { put(end.sub(1), buf, ROWS | (k << 3 | i) as u32, m.rect(k, i, 1), 0) };
    }
    unsafe { put(end.sub(n + 1), buf, 0, m.rect(k, i, 0), 0) };
    n + 1
}

/// SIDE's layers, as compose's. (Its own, and plain: this thread's stack has no room for more in compose.)
#[inline(never)]
fn sides(m: &Motion, end: *mut Layer, out: i32) -> usize {
    let mut n = 0;
    let o = m.over_at.load(Acquire) as usize;
    if o != 0 {
        let k = (o - 1) & 1;
        let [a, b] = [0, 1].map(|i| m.over_to[k][i].load(Relaxed) as i32);
        n = 1;
        unsafe { put(end.sub(1), m.over[k].as_ptr() as u32, 0, [a & 0xFFFF, a >> 16, b & 0xFFFF, b >> 16], a >> 16) };
    }
    for k in 0..2 {
        let (x, right, left) = side(out);
        let (r, x) = if k == 0 { (right, x) } else { (left, x - W) };
        let Some(r) = r else { continue };
        n += 1;
        unsafe {
            let at = end.sub(n);
            put(at, m.bufs[k].as_ptr() as u32, 0, r, 0);
            (*at).crop[0] -= x as i16; // (its first column is at x)
            (*at).crop[2] -= x as i16;
        }
    }
    n
}

/// The frame's layers, the last just before `end`: how many.
#[inline(never)]
fn compose(m: &Motion, end: *mut Layer, out: i32) -> usize {
    let (how, out) = (m.how.load(Relaxed), out.clamp(0, ONE));
    let buf = |k: usize| m.bufs[k].as_ptr() as u32;
    let mut n = 0;
    let mut add = |buf, color, r, y| {
        n += 1;
        unsafe { put(end.sub(n), buf, color, r, y) };
    };
    if how == UP || how == BLIND {
        let s = slide(how, out, m.icon[0].load(Relaxed));
        if let Some(r) = s.top {
            add(buf(0), 0, r, s.y);
        }
        if let Some(r) = s.under {
            if s.dark != 0 {
                add(0, s.dark << 24, r, 0);
            }
            add(buf(1), 0, r, 0);
        }
        return n;
    }
    let l = look(how, out, [0, 1, 2].map(|i| m.icon[i].load(Relaxed)));
    if l.alpha != 0 {
        let k = (m.newest.load(Relaxed) + 1) & 3;
        for (cell, v) in m.looks[k as usize].iter().zip([l.scale, l.cx, l.cy, l.alpha]) {
            cell.store(v, Relaxed);
        }
        m.newest.store(k, Release);
        add(buf(0), SCALED | k, ALL, 0);
        if l.alpha != 255 {
            unsafe { (*end.sub(1)).blending = BLEND };
        }
        // under is kept as a placeholder layer so scale_top can replace it with null + 0xFF000000 black per band
        add(buf(1), 0, ALL, 0);
    } else {
        if l.dark != 0 {
            add(0, (l.dark as u32) << 24, ALL, 0);
        }
        add(buf(1), 0, ALL, 0);
    }
    n
}

/// `buf` with its first row at y, seen in r; without one, `color` over what is below.
#[inline(never)]
unsafe fn put(at: *mut Layer, buf: u32, color: u32, r: [i32; 4], y: i32) {
    unsafe {
        at.write(NONE);
        (*at).buf = buf;
        (*at).color = color;
        for i in 0..4 {
            (*at).frame[i] = r[i] as i16;
            (*at).crop[i] = (r[i] - if i & 1 == 0 { 0 } else { y }) as i16;
        }
        if buf == 0 {
            (*at).blending = BLEND;
        }
    }
}

/// The driver's layer, and what it has of the pixels.
#[repr(C)]
pub struct Overlay {
    pixels: *mut Pixels,
    color: u32,
    frame: [i16; 4], // x, y, w, h
    blending: u32,
    _14: u32,
}
#[repr(C)]
struct Pixels {
    size: u32,
    format: u32,
    pitch: u32,
    w: u32,
    h: u16,
    _pad: u16,
    _14: u32,
    at: u32,
}

/// Replaces the driver's compose (its API's word 0x101F6DC0), which the composer calls for each of a frame's bands: a
/// top picture of ours gets the pixels that belong into the band, and the driver scales what has another size than its
/// frame. (dev, inst, target, layers, count on the stack, which is the callee's to change): on to it with nothing of ours
/// left on the stack.
#[unsafe(naked)]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn wp2_de(dev: u32, inst: u32, target: u32, layers: *mut Overlay, count: u32) -> i32 {
    core::arch::naked_asm!(
        "push {{r0-r4, lr}}",
        "mov r0, r3",
        "add r1, sp, #24",
        "bl {scale}",
        "pop {{r0-r4, lr}}",
        "movw r12, #{lo}",
        "movt r12, #{hi}",
        "bx r12",
        scale = sym scale_top,
        lo = const DE_COMPOSE & 0xFFFF,
        hi = const DE_COMPOSE >> 16,
    )
}

/// The picture's own pixels in place of the frame's, which the driver stretches over the layer's rectangle.
#[inline(never)]
fn row_pixels(under: &mut Overlay, o: &mut Overlay) {
    let px = unsafe { &mut *o.pixels };
    let w = motion().map(|m| &m.rows[o.color as usize >> 3 & 1][(o.color as usize & 7).min(BANDS - 1)]);
    o.color = 0;
    let Some(w) = w else { return };
    let v = |i: usize| w[i].load(Relaxed);
    let (pitch, size, format) = (v(5), v(6), v(7));
    (px.size, px.format, px.pitch) = (pitch * (size >> 16), format & 0xFFFF, pitch);
    (px.w, px.h, px.at) = (size & 0xFFFF, (size >> 16) as u16, v(4));
    if format >> 31 != 0 {
        // nothing of the frame's in this band: black, and its pixels aren't read
        (under.pixels, under.color) = (core::ptr::null_mut(), 0xFF00_0000);
    }
}

extern "C" fn scale_top(layers: *mut Overlay, count: &mut u32) {
    // (ours is layer 1 of 2; under is layer 0, replaced by opaque black so the composer never reads both pictures)
    if *count != 2 {
        return;
    }
    let o = unsafe { &mut *layers.add(1) };
    if !o.pixels.is_null() && o.color & 0xFFFF_0000 == ROWS {
        row_pixels(unsafe { &mut *layers }, o);
        return;
    }
    if o.pixels.is_null() || o.color & 0xFFFF_0000 != SCALED {
        return;
    }
    let under = unsafe { &mut *layers };
    (under.pixels, under.color) = (core::ptr::null_mut(), 0xFF00_0000);
    let px = unsafe { &mut *o.pixels };
    let at = motion().map(|m| [0, 1, 2, 3].map(|i| m.looks[o.color as usize & 3][i].load(Relaxed)));
    let part = at.filter(|l| l[0] > 0 && px.format == RGB_888).and_then(|l| band(l[0], l[1], l[2], o.frame.map(i32::from)));
    if let (Some((s, d, _hides)), Some(l)) = (part, at) {
        // from the composer's own start of the band, unscaled, to ours
        let to = (s[1] - i32::from(o.frame[1])) * px.pitch as i32 + (s[0] - i32::from(o.frame[0])) * 3;
        px.at = px.at.wrapping_add(to as u32);
        (px.w, px.h) = (s[2] as u32, s[3] as u16);
        o.frame = d.map(|v| v as i16);
        o.color = if l[3] == 255 { 0 } else { (l[3] as u32) << 24 };
    } else {
        // no part of top falls in this band: read a 2x2 black corner at (0,0) over the 0xFF000000 under layer
        let origin = i32::from(o.frame[1]) * px.pitch as i32 + i32::from(o.frame[0]) * 3;
        px.at = px.at.wrapping_sub(origin as u32);
        (px.w, px.h) = (2, 2);
        o.frame[2] = o.frame[2].min(2);
        o.frame[3] = o.frame[3].min(2);
        o.color = 0;
        o.blending = 0;
    }
}
