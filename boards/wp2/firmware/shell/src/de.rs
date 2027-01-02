// SPDX-License-Identifier: MIT
//! The console's `detest` (boards/wp2 board.c): a rectangle filled by the stock's Display Engine ("de_acts", the 2D
//! blitter its composer and LVGL use) in a buffer of figOS's. A probe: does it take RGB888 as its target, what does a
//! call cost, does the composer mind. On figOS's thread, where a renderer's fills would come from.
use core::sync::atomic::{AtomicBool, AtomicI32, AtomicU32, Ordering};
use wp2_core::load::sync_psram;

// stock 1.0.0.73: the Zephyr `struct device` of "de_acts" { name, config, api, state, data }. Its api is the vendor
// SDK's display_engine_driver_api (github.com/lvgl/lv_port_actions_technology, de_leopard.c; open, get_capabilities
// fill and blend compared with the stock's code): words 1 open, 2 close, 3 get_capabilities, 5 fill, 7 blend, 11 poll. fill and the
// rest of the drawing calls are in RAM, so they are called through the table.
const DE_DEV: usize = 0x101D_F060;
const RGB_888: u32 = 1; // PIXEL_FORMAT_RGB_888
const A8: u32 = 1 << 16; // PIXEL_FORMAT_A8

// display_buffer_t
#[repr(C)]
struct Desc {
    size: u32,
    format: u32,
    pitch: u32, // bytes a row
    width: u32,
    height: u16,
}
#[repr(C)]
struct Buf {
    desc: Desc,
    px_ofs: u8,
    addr: u32,
}
const _: () = assert!(core::mem::offset_of!(Buf, addr) == 24); // where the stock's fill reads it

/// w × h px at px (pitch bytes a row, PSRAM) filled with argb n times. out: the engine's output formats (bit 0:
/// RGB888), its state (display_sync_en << 8 | op_mode: 0 is "may draw"), open's answer (the instance; < 0 refused),
/// the last fill's (< 0 refused) and the last poll's (< 0: not done in 500 ms), ms for the fills, the slowest one's ms,
/// ms for one cache sync of the rows.
#[unsafe(no_mangle)]
extern "C" fn wp2_de_fill(px: *mut u8, pitch: u32, w: u32, h: u32, argb: u32, n: u32, out: &mut [i32; 8]) {
    *out = [0; 8];
    let dev = DE_DEV as *const usize;
    let (api, data) = unsafe { (*dev.add(2) as *const usize, *dev.add(4) as *const u8) };
    let f = |i: usize| unsafe { *api.add(i) };
    let mut caps = [0u32; 5];
    stock!(f(3), fn(usize, *mut u32))(DE_DEV, caps.as_mut_ptr());
    out[0] = caps[3] as i32;
    out[1] = unsafe { (*data.add(9) as i32) << 8 | *data.add(10) as i32 };
    let inst = stock!(f(1), fn(usize, u32) -> i32)(DE_DEV, 0);
    out[2] = inst;
    if inst < 0 {
        return;
    }
    let buf = Buf { desc: Desc { size: pitch * h, format: RGB_888, pitch, width: w, height: h as u16 }, px_ofs: 0, addr: px as u32 };
    let len = pitch * (h - 1) + w * 3;
    // the engine writes PSRAM past the CPU's cache: what the CPU wrote goes out first and is read again after
    let t = crate::millis();
    sync_psram(px, len);
    out[7] = crate::millis().wrapping_sub(t) as i32;
    let t = crate::millis();
    for _ in 0..n {
        let t1 = crate::millis();
        out[3] = stock!(f(5), fn(usize, i32, *const Buf, u32) -> i32)(DE_DEV, inst, &buf, argb);
        if out[3] < 0 {
            break;
        }
        out[4] = if finished(inst) { 0 } else { -5 };
        if out[4] < 0 {
            // ponytail: the instance is left open (close waits for the command for ever); a probe, a restart frees it
            return;
        }
        out[6] = out[6].max(crate::millis().wrapping_sub(t1) as i32);
    }
    out[5] = crate::millis().wrapping_sub(t) as i32;
    stock!(f(2), fn(usize, i32) -> i32)(DE_DEV, inst);
    sync_psram(px, len);
}

// a fill the engine didn't finish in time: it isn't asked again (its instance stays open, close would wait for ever)
static GAVE_UP: AtomicBool = AtomicBool::new(false);
static LEFT: AtomicI32 = AtomicI32::new(-1); // that instance
static TIMEOUTS: AtomicU32 = AtomicU32::new(0);
#[unsafe(no_mangle)]
extern "C" fn wp2_de_timeouts() -> u32 { TIMEOUTS.load(Ordering::Relaxed) }

/// Commands of the instance's not done yet.
fn left(inst: i32) -> i32 {
    unsafe { core::ptr::read_volatile((INSTANCES + 0x34 * inst as usize + 8) as *const i32) }
}

/// The instance's commands are all done; false: not in 500 ms. The stock's own poll waits for ever: its time is for one look, and it looks
/// again while a command is out (0x2FFB27CE), so one the engine lost stopped figOS, and with it the watch.
fn finished(inst: i32) -> bool {
    let t = crate::millis();
    while left(inst) > 0 {
        let ms = crate::millis().wrapping_sub(t);
        if ms > 500 {
            LEFT.store(inst, Ordering::Relaxed);
            GAVE_UP.store(true, Ordering::Relaxed);
            TIMEOUTS.fetch_add(1, Ordering::Relaxed);
            return false;
        }
        if ms >= 3 {
            crate::sleep(1);
        }
        core::hint::spin_loop();
    }
    true
}

/// The engine isn't to be asked now: -1 it gave up, and hasn't come back; -2 a moving list's frame is on its way through it.
fn not_now() -> i32 {
    if GAVE_UP.load(Ordering::Relaxed) {
        let inst = LEFT.load(Ordering::Relaxed);
        if inst < 0 || left(inst) > 0 {
            return -1;
        }
        let api = unsafe { *(DE_DEV as *const usize).add(2) as *const usize };
        stock!(unsafe { *api.add(2) }, fn(usize, i32) -> i32)(DE_DEV, inst);
        LEFT.store(-1, Ordering::Relaxed);
        GAVE_UP.store(false, Ordering::Relaxed);
    }
    if crate::surface::live_out() { -2 } else { 0 }
}

/// figOS's thread: one fill as a renderer would ask for it (board.c detest times it): w × h px at px (pitch bytes a
/// row) stored with argb, done when it returns 0. < 0 not done: -1 the engine gave up once, -2 `idle` and a frame of
/// figOS's is still with the composer, -3 no instance, -4 the fill refused, -5 not finished in 500 ms.
#[unsafe(no_mangle)]
extern "C" fn wp2_de_rect(px: *mut u8, pitch: u32, w: u32, h: u32, argb: u32, idle: bool) -> i32 {
    match not_now() {
        0 => {}
        e => return e,
    }
    if idle && crate::surface::posting() {
        return -2;
    }
    let api = unsafe { *(DE_DEV as *const usize).add(2) as *const usize };
    let f = |i: usize| unsafe { *api.add(i) };
    let inst = stock!(f(1), fn(usize, u32) -> i32)(DE_DEV, 0);
    if inst < 0 {
        return -3;
    }
    let buf = Buf { desc: Desc { size: pitch * h, format: RGB_888, pitch, width: w, height: h as u16 }, px_ofs: 0, addr: px as u32 };
    // what the CPU wrote to these rows goes out to PSRAM and leaves its cache; nothing reads them until the engine is
    // done, so they are read from PSRAM again after it
    sync_psram(px, pitch * (h - 1) + w * 3);
    let r = stock!(f(5), fn(usize, i32, *const Buf, u32) -> i32)(DE_DEV, inst, &buf, argb);
    if r >= 0 && !finished(inst) {
        return -5;
    }
    stock!(f(2), fn(usize, i32) -> i32)(DE_DEV, inst);
    if r < 0 { -4 } else { 0 }
}

/// figOS's thread: one blend as a renderer would ask for it (board.c deblend times it), in place: w × h px at px
/// (pitch bytes a row) are the background and the target. mask null: argb over them, its alpha the colour's. Else an
/// A8 mask (w × h, mpitch bytes a row, PSRAM) in argb's colour, its alpha times the mask. 0 done; < 0 as wp2_de_rect.
#[unsafe(no_mangle)]
extern "C" fn wp2_de_blend(px: *mut u8, pitch: u32, w: u32, h: u32, argb: u32, mask: *mut u8, mpitch: u32) -> i32 {
    match not_now() {
        0 => {}
        e => return e,
    }
    let api = unsafe { *(DE_DEV as *const usize).add(2) as *const usize };
    let f = |i: usize| unsafe { *api.add(i) };
    let inst = stock!(f(1), fn(usize, u32) -> i32)(DE_DEV, 0);
    if inst < 0 {
        return -3;
    }
    let buf = Buf { desc: Desc { size: pitch * h, format: RGB_888, pitch, width: w, height: h as u16 }, px_ofs: 0, addr: px as u32 };
    let fg = Buf { desc: Desc { size: mpitch * h, format: A8, pitch: mpitch, width: w, height: h as u16 }, px_ofs: 0, addr: mask as u32 };
    sync_psram(px, pitch * (h - 1) + w * 3);
    if !mask.is_null() {
        sync_psram(mask, mpitch * (h - 1) + w);
    }
    // blend(dest, fg, fg_color, bg, bg_color): a buffer's colour is its pixels' (A8) and its alpha the plane's
    let fgp = if mask.is_null() { core::ptr::null() } else { &fg as *const Buf };
    let r = stock!(f(7), fn(usize, i32, *const Buf, *const Buf, u32, *const Buf, u32) -> i32)(DE_DEV, inst, &buf, fgp, argb, &buf, 0xFF00_0000);
    if r >= 0 && !finished(inst) {
        return -5;
    }
    stock!(f(2), fn(usize, i32) -> i32)(DE_DEV, inst);
    if r < 0 { -4 } else { 0 }
}

/// Pixels for wp2_de_copy: at, bytes a row, size, the engine's format (1: RGB888, 3 bytes; the others here 2). C's
/// struct wp2_de_px.
#[repr(C)]
pub struct Px {
    at: *mut u8,
    pitch: u32,
    w: u32,
    h: u32,
    format: u32,
}
impl Px {
    fn len(&self) -> u32 {
        self.pitch * (self.h - 1) + self.w * if self.format == RGB_888 { 3 } else { 2 }
    }
    fn buf(&self) -> Buf {
        Buf { desc: Desc { size: self.pitch * self.h, format: self.format, pitch: self.pitch, width: self.w, height: self.h as u16 }, px_ofs: 0, addr: self.at as u32 }
    }
}

/// figOS's thread: src stretched over to (the driver scales the front layer to the target's size by itself, 1/15 or more),
/// at alpha 0…255 on the colour `back` (0xRRGGBB), or over what is there. fresh: src may still be in the CPU's cache. 0 done; < 0 as wp2_de_rect.
#[unsafe(no_mangle)]
extern "C" fn wp2_de_copy(to: &Px, src: &Px, alpha: u32, over: bool, fresh: bool, back: u32) -> i32 {
    match not_now() {
        0 => {}
        e => return e,
    }
    let api = unsafe { *(DE_DEV as *const usize).add(2) as *const usize };
    let f = |i: usize| unsafe { *api.add(i) };
    // (the driver has three: while pictures are queued theirs does, and this one waits for them all)
    let queued = QUEUE.load(Ordering::Relaxed);
    let inst = if queued < 0 { stock!(f(1), fn(usize, u32) -> i32)(DE_DEV, 0) } else { queued };
    if inst < 0 {
        return -3;
    }
    let (t, s) = (to.buf(), src.buf());
    sync_psram(to.at, to.len());
    if fresh {
        sync_psram(src.at, src.len());
    }
    // (no back buffer: the driver fills with its colour)
    let under = if over { &t as *const Buf } else { core::ptr::null() };
    let r = stock!(f(7), fn(usize, i32, *const Buf, *const Buf, u32, *const Buf, u32) -> i32)(DE_DEV, inst, &t, &s, alpha.min(255) << 24, under, 0xFF00_0000 | back);
    if r >= 0 && !finished(inst) {
        return -5;
    }
    if queued < 0 {
        stock!(f(2), fn(usize, i32) -> i32)(DE_DEV, inst);
    }
    if r < 0 { -4 } else { 0 }
}

// A moving list's pictures, many in the engine's queue at once. Read in the stock's code (1.0.0.73) and the same in the vendor's
// de_common.c: a command keeps its own copy of the buffers' descriptions, they run in order, one that finds the pool empty waits
// for an entry, poll (0x2FFB279C) returns once the instance has none left, and the composer's frames have a pool of their own.
// But there is one queue (0x2FFB32C8 appends, 0x2FFB31DC takes the first): a frame for the panel stands behind what is in it, and sent
// late it would tear. So while one may come, one picture at a time, as before; more only once the panel has the last frame.
static QUEUE: AtomicI32 = AtomicI32::new(-1); // the instance they go through, while some are out
const INSTANCES: usize = 0x3801_F29C; // the driver's, 0x34 bytes each; +8: commands not done yet

#[unsafe(no_mangle)]
extern "C" fn wp2_de_room() -> bool {
    let inst = QUEUE.load(Ordering::Relaxed);
    inst < 0 || left(inst) <= 0 || crate::surface::live_settled()
}

/// figOS's thread: what the CPU wrote to these n bytes goes out to PSRAM and leaves its cache (as wp2_de_rect's).
#[unsafe(no_mangle)]
extern "C" fn wp2_de_begin(at: *mut u8, n: u32) {
    sync_psram(at, n);
}

/// figOS's thread: src stretched over to on `back`, as wp2_de_copy's, only queued. 0, or < 0 as wp2_de_rect.
#[unsafe(no_mangle)]
extern "C" fn wp2_de_put(to: &Px, src: &Px, alpha: u32, fresh: bool, back: u32) -> i32 {
    match not_now() {
        0 => {}
        e => return e,
    }
    let api = unsafe { *(DE_DEV as *const usize).add(2) as *const usize };
    let f = |i: usize| unsafe { *api.add(i) };
    let mut inst = QUEUE.load(Ordering::Relaxed);
    if inst < 0 {
        inst = stock!(f(1), fn(usize, u32) -> i32)(DE_DEV, 0);
        if inst < 0 {
            return -3;
        }
        QUEUE.store(inst, Ordering::Relaxed);
    }
    if fresh {
        sync_psram(src.at, src.len());
    }
    let (t, s) = (to.buf(), src.buf());
    let r = stock!(f(7), fn(usize, i32, *const Buf, *const Buf, u32, *const Buf, u32) -> i32)(DE_DEV, inst, &t, &s, alpha.min(255) << 24, core::ptr::null(), 0xFF00_0000 | back);
    if r < 0 { -4 } else { 0 }
}

/// figOS's thread: every one queued is in the frame. 0, or -5: not in 500 ms (the engine isn't asked again).
#[unsafe(no_mangle)]
extern "C" fn wp2_de_done() -> i32 {
    let inst = QUEUE.swap(-1, Ordering::Relaxed);
    if inst < 0 {
        return 0;
    }
    let api = unsafe { *(DE_DEV as *const usize).add(2) as *const usize };
    let f = |i: usize| unsafe { *api.add(i) };
    if !finished(inst) {
        return -5;
    }
    stock!(f(2), fn(usize, i32) -> i32)(DE_DEV, inst);
    0
}
