// SPDX-License-Identifier: MIT (ported from cmf-watch-sdk fw/wp2-loader/src/display.rs; see ../../README.md)
//! figOS's RGB888 frame goes to the panel through view 16's own surface, as is: the LCDC converts it to the panel's
//! RGB565 (cmf-watch-sdk docs/recon.md, "figOS firmware, RGB888 frames"). LVGL stops refreshing the view meanwhile.
//! figOS (app thread) queues a frame; the UI thread (the view's message, or its timer) posts it.
use crate::motion::{repaint, Motion, Row, BANDS, HOLD, IDLE, LIVE, MOVING, TAKES, TAKING};
use core::sync::atomic::{AtomicBool, AtomicI32, AtomicU32, Ordering};
use wp2_core::load::sync_psram;
use wp2_core::stock::{SURFACE_BEGIN_DRAW, SURFACE_BEGIN_FRAME, SURFACE_END_DRAW, SURFACE_END_FRAME, VIEW_PAUSE_DRAW,
                      VIEW_POST_MESSAGE, VIEW_RESUME_DRAW};

// the stock view dispatcher forwards messages with bit 7 set to the view's proc
pub const FRAME_READY_MSG: u32 = 0xFA;

pub static SURFACE: AtomicU32 = AtomicU32::new(0);
pub static VIEW_CTX: AtomicU32 = AtomicU32::new(0);
pub static VIEW_ID: AtomicU32 = AtomicU32::new(0);
pub static DISP: AtomicU32 = AtomicU32::new(0);
// the view got the focus back or the panel came on: the stock resumed LVGL's refresh, the next tick pauses it again and
// figOS repaints
pub static REPAUSE: AtomicBool = AtomicBool::new(false);
// a frame queued by figOS: its pixels (0: none) and its area packed x0, y0 | x1, y1 (i16 each)
static RGB_PX: AtomicU32 = AtomicU32::new(0);
static RGB_AREA: [AtomicU32; 2] = [AtomicU32::new(0), AtomicU32::new(0)];
static MESSAGE_PENDING: AtomicBool = AtomicBool::new(false);
// timing of the send (console `fps`): frames, ms queued before the post, in sync_psram, in the rest of the post, and
// from the post until the composer let go of the frame (as figOS's polling saw it)
static ST: [AtomicU32; 5] = [const { AtomicU32::new(0) }; 5];
static T_QUEUED: AtomicU32 = AtomicU32::new(0);
static T_POSTED: AtomicU32 = AtomicU32::new(0);
static BUSY_SINCE: AtomicU32 = AtomicU32::new(0);
fn st_add(i: usize, v: u32) { ST[i].fetch_add(v, Ordering::Relaxed); }
#[unsafe(no_mangle)]
extern "C" fn wp2_surface_stats(out: *mut u32) {
    for i in 0..5 { unsafe { out.add(i).write(ST[i].swap(0, Ordering::Relaxed)) } }
}

fn at<T: Copy>(off: u32) -> T {
    unsafe { ((SURFACE.load(Ordering::Relaxed) + off) as *const T).read_volatile() }
}

pub fn usable() -> bool {
    SURFACE.load(Ordering::Relaxed) != 0 && at::<u8>(0x18) == 2 && at::<u16>(0) == 466 && at::<u16>(2) == 466
}

pub fn lvgl(on: bool) {
    let view = VIEW_CTX.load(Ordering::Relaxed);
    if view == 0 {
        return;
    }
    if on {
        stock!(VIEW_RESUME_DRAW, fn(u32, bool))(view, true);
    } else {
        stock!(VIEW_PAUSE_DRAW, fn(u32))(view);
    }
}

/// The surface's posts in flight, which the composer counts down as it lets go of a frame.
fn in_flight() -> &'static AtomicI32 {
    unsafe { &*((SURFACE.load(Ordering::Relaxed) + 0x38) as *const AtomicI32) }
}

/// The composer still reads a frame posted here.
pub fn posting() -> bool {
    usable() && in_flight().load(Ordering::Acquire) > 0
}

// a posted frame the composer never let go of (seen in the emulator: figOS waited for it, then restarted the watch):
// given up after LOST_MS with the screen on; how many, for Diagnostics
const LOST_MS: u32 = 1000;
static WAITING_SINCE: AtomicU32 = AtomicU32::new(0);
static LOST: AtomicU32 = AtomicU32::new(0);
#[unsafe(no_mangle)]
extern "C" fn wp2_frames_lost() -> u32 { LOST.load(Ordering::Relaxed) }

// frames the stock's surface didn't take: figOS thought them shown, and sent only what changed after them, so the panel
// kept another picture (a black one too) till the next whole frame. Now all of it comes again, a few times in a row at most
static REFUSED: AtomicU32 = AtomicU32::new(0);
static REFUSED_ROW: AtomicU32 = AtomicU32::new(0);
#[unsafe(no_mangle)]
extern "C" fn wp2_frames_refused() -> u32 { REFUSED.load(Ordering::Relaxed) }

/// UI thread, each tick: the only one that posts, so between its look and its write only the composer's own
/// count-down can come, and the exchange then fails.
fn give_up_lost() {
    if !usable() {
        return;
    }
    let n = in_flight().load(Ordering::Acquire);
    if n < 0 { // one given up came back after all
        let _ = in_flight().compare_exchange(n, 0, Ordering::AcqRel, Ordering::Relaxed);
    }
    let now = crate::millis() | 1;
    let since = WAITING_SINCE.load(Ordering::Relaxed);
    if n <= 0 {
        WAITING_SINCE.store(0, Ordering::Relaxed);
    } else if since == 0 || crate::event_paused() {
        WAITING_SINCE.store(now, Ordering::Relaxed);
    } else if now.wrapping_sub(since) > LOST_MS && in_flight().compare_exchange(n, 0, Ordering::AcqRel, Ordering::Relaxed).is_ok() {
        LOST.fetch_add(1, Ordering::Relaxed);
        WAITING_SINCE.store(0, Ordering::Relaxed);
        crate::log(c"[figos] a frame the display kept for %u ms: given up\n", now.wrapping_sub(since));
    }
}

/// App thread: figOS's frame (466 × 466 R, G, B bytes) and the rectangle to post, inclusive. 0 queued, 1 the last one
/// is still queued, -1 not shown now (paused: dropped, RESUME repaints), -2 a bad area.
pub fn queue(px: u32, area: [i16; 4]) -> i32 {
    let [x0, y0, x1, y1] = area;
    if !(0 <= x0 && x0 <= x1 && x1 < 466 && 0 <= y0 && y0 <= y1 && y1 < 466) {
        return -2;
    }
    if crate::event_paused() || !usable() {
        return -1;
    }
    if RGB_PX.load(Ordering::Acquire) != 0 {
        return 1;
    }
    // a transition's end: its last picture stays until the composer gets this frame
    MOTION.next.store(0, Ordering::Relaxed);
    HELD_AT.store(crate::millis(), Ordering::Relaxed);
    let _ = MOTION.phase.compare_exchange(MOVING, HOLD, Ordering::AcqRel, Ordering::Relaxed);
    RGB_AREA[0].store((x0 as u16 as u32) | (y0 as u16 as u32) << 16, Ordering::Relaxed);
    RGB_AREA[1].store((x1 as u16 as u32) | (y1 as u16 as u32) << 16, Ordering::Relaxed);
    T_QUEUED.store(crate::millis(), Ordering::Relaxed);
    BUSY_SINCE.store(0, Ordering::Relaxed);
    RGB_PX.store(px, Ordering::Release);
    wake_ui();
    0
}

/// App thread: the UI thread's tick now. Over a still screen its own timer sleeps.
/// At most one wakeup queued; the UI timer posts the frame anyway if the message is lost. The stock send raises the
/// caller's priority for the whole post and takes a queue slot without waiting (cmf-watch-sdk display.rs).
fn wake_ui() {
    if !MESSAGE_PENDING.swap(true, Ordering::AcqRel) {
        let view = VIEW_ID.load(Ordering::Relaxed);
        if stock!(VIEW_POST_MESSAGE, fn(u32, u32, u32, u32) -> i32)(view, FRAME_READY_MSG, 0, 0) != 0 {
            MESSAGE_PENDING.store(false, Ordering::Release);
        }
    }
}

// ----- a transition: two frames of figOS's that the composer moves (../../motion.rs; the stub's hooks show it) -----
static MOTION: Motion = Motion::new();
// HOLD's longest: when it began, how often it ran out (Diagnostics)
const HOLD_MS: u32 = 600;
static HELD_AT: AtomicU32 = AtomicU32::new(0);
static HOLDS_LOST: AtomicU32 = AtomicU32::new(0);
#[unsafe(no_mangle)]
extern "C" fn wp2_holds_lost() -> u32 { HOLDS_LOST.load(Ordering::Relaxed) }
const BUF_INIT: usize = 0x101D_78FD; // graphic_buffer_init(buf, w, h, format, usage, stride px, pixels)
const USAGE: u32 = 0x1F; // as the stock's own graphic_buffer_create calls

/// The composer holds a frame with one of the two pictures (graphic_buffer +0x1C: its references, 1 is ours).
pub fn held() -> bool {
    MOTION.bufs.iter().any(|b| b[7].load(Ordering::Acquire) > 1)
        || MOTION.still.iter().any(|b| b[7].load(Ordering::Acquire) > 1)
}

// What the composer showed of a motion, banked from MOTION's counters: all since the last look (console `fps`, Diagnostics),
// and transitions (0) and lists (1) apart since the last clear (console `perf`): frames, ms, the longest gap, motions
static SINCE: [AtomicU32; 3] = [const { AtomicU32::new(0) }; 3];
static KINDS: [[AtomicU32; 4]; 2] = [const { [const { AtomicU32::new(0) }; 4] }; 2];
static BEGAN: AtomicBool = AtomicBool::new(false);

/// MOTION's counters into the kind its `how` is now: before `how` changes, and before a look.
fn bank() {
    let kind = &KINDS[usize::from(MOTION.how.load(Ordering::Relaxed) == LIVE)];
    let [posts, ms, worst] = [&MOTION.posts, &MOTION.ms, &MOTION.worst].map(|v| v.swap(0, Ordering::Relaxed));
    for to in [&SINCE[..], &kind[..3]] {
        to[0].fetch_add(posts, Ordering::Relaxed);
        to[1].fetch_add(ms, Ordering::Relaxed);
        to[2].fetch_max(worst, Ordering::Relaxed);
    }
    if posts != 0 && BEGAN.swap(false, Ordering::Relaxed) {
        kind[3].fetch_add(1, Ordering::Relaxed);
    }
}

/// Transitions, then moving lists, since the last clear: frames the composer was given, the ms between them (a motion's
/// first frame has none), the longest gap, how many motions.
#[unsafe(no_mangle)]
extern "C" fn wp2_move_kinds(clear: bool, out: &mut [[u32; 4]; 2]) {
    bank();
    for (o, kind) in out.iter_mut().zip(&KINDS) {
        for (v, n) in o.iter_mut().zip(kind) {
            *v = if clear { n.swap(0, Ordering::Relaxed) } else { n.load(Ordering::Relaxed) };
        }
    }
}

/// UI thread: no transition any more, the stock's frames pass.
pub fn end_move() {
    if live() {
        MOTION.lost.store(1, Ordering::Relaxed);
    }
    MOTION.phase.store(IDLE, Ordering::Release);
}

/// The composer's picture k is figOS's frame at px.
fn picture(k: usize, px: *mut u8) {
    sync_psram(px, 466 * 466 * 3);
    describe(&MOTION.bufs[k], px, 466);
}

/// A graphic_buffer of the stock's kind over figOS's frame.
fn describe(buf: &[AtomicU32; 8], px: *mut u8, rows: u32) {
    stock!(BUF_INIT, fn(u32, u32, u32, u32, u32, u32, *mut u8) -> i32)(buf.as_ptr() as u32, 466, rows, 1, USAGE, 466, px);
    // 24 bits a pixel, 466 px a row (PIXEL_FORMAT_RGB_888)
    buf[1].store((buf[1].load(Ordering::Relaxed) & 0xFF00_0000) | 24 << 16 | 466, Ordering::Relaxed);
}

fn live() -> bool {
    MOTION.phase.load(Ordering::Acquire) == MOVING && MOTION.how.load(Ordering::Relaxed) == LIVE
}

/// board.h board_band_t.
#[repr(C)]
pub struct Band {
    x0: i16,
    y0: i16,
    x1: i16,
    y1: i16,
    x: i16,
    y: i16,
    w: i16,
    h: i16,
    sw: i16,
    sh: i16,
    bare: bool,
    pitch: i32,
    px: *const u16,
}
const _: () = assert!(core::mem::offset_of!(Band, px) == 28 && core::mem::size_of::<Band>() == 32);

/// Frame k's bands for the composer. False: one it can't be given.
fn set_bands(k: usize, bands: &[Band], format: u32) -> bool {
    let mut end = 0;
    for (i, b) in bands.iter().enumerate() {
        let [x0, y0, x1, y1, x, y, w, h] = [b.x0, b.y0, b.x1, b.y1, b.x, b.y, b.w, b.h].map(i32::from);
        let row = Row { band: [x0, y0, x1 - 1, y1 - 1], to: [x, y, x + w - 1, y + h - 1], at: b.px as u32, pitch: b.pitch as u32 * 2,
                        size: [b.sw as u32, b.sh as u32], format, bare: b.bare };
        if !row.good(end) {
            return false;
        }
        end = y1;
        MOTION.set_row(k, i, &row);
    }
    true
}

/// Something of a moving list's frame may not have come to the panel since the last look.
#[unsafe(no_mangle)]
extern "C" fn wp2_live_lost() -> bool {
    MOTION.lost.swap(0, Ordering::Relaxed) != 0
}

/// A moving list's frame is with the composer, or about to be: nothing of figOS's own for the engine, whose one queue it goes through.
pub fn live_out() -> bool {
    live() && (wp2_live_due() || MOTION.newest.load(Ordering::Acquire) != 0 || MOTION.bufs.iter().any(|b| b[7].load(Ordering::Acquire) > 1))
}

/// figOS's thread: the two frames have their pictures in their own pixels now; true once the composer reads none of the pictures any more.
#[unsafe(no_mangle)]
extern "C" fn wp2_live_flat(first: bool) -> bool {
    if first {
        for k in 0..2 {
            let px = MOTION.bufs[k][3].load(Ordering::Relaxed);
            if MOTION.bands[k].load(Ordering::Relaxed) != 0 && px != 0 {
                sync_psram(px as *mut u8, 466 * 466 * 3);
            }
            MOTION.bands[k].store(0, Ordering::Release);
        }
    }
    MOTION.newest.load(Ordering::Acquire) & (TAKING | TAKES) == 0 && MOTION.bufs.iter().all(|b| b[7].load(Ordering::Acquire) <= 1)
}

/// figOS's sender: a whole frame for the next vsync, the last one shown already (wp2_live_due). The composer lets go of
/// it once the panel has it: wp2_live_read.
/// bands: what of it goes where, n of them (0: all of it; C's board_band_t, board.h), `format` what the engine calls their pictures'.
#[unsafe(no_mangle)]
extern "C" fn wp2_live_frame(px: *mut u8, bands: *const Band, n: u32, format: u32) -> bool {
    if crate::event_paused() || !usable() {
        return false;
    }
    let first = !live();
    let k = if first { 0 } else { MOTION.want.load(Ordering::Relaxed) as usize ^ 1 };
    if if first { MOTION.phase.load(Ordering::Acquire) != IDLE || held() } else { MOTION.bufs[k][7].load(Ordering::Acquire) > 1 } {
        return false;
    }
    if !first && wp2_live_due() {
        MOTION.lost.store(1, Ordering::Relaxed); // (the last one never showed: the panel has what was before it)
    }
    let n = (n as usize).min(BANDS);
    MOTION.bands[k].store(0, Ordering::Relaxed);
    if n != 0 && !set_bands(k, unsafe { core::slice::from_raw_parts(bands, n) }, format) {
        return false;
    }
    if n == 0 {
        picture(k, px);
    } else {
        // only what the composer reads of it: the rest may wait in the CPU's cache till it does (all of it goes out before the frame is
        // shown in any other way: wp2_live_flat, picture, post_rgb)
        for b in unsafe { core::slice::from_raw_parts(bands, n) }.iter().filter(|b| !b.bare) {
            let (from, to) = (b.y0 as u32 * 466 * 3 & !31, (b.y1 as u32 * 466 * 3 + 31 & !31).min(466 * 466 * 3));
            sync_psram(px.wrapping_add(from as usize), to - from);
        }
        describe(&MOTION.bufs[k], px, 466);
    }
    MOTION.bands[k].store(n as u32, Ordering::Release);
    if first {
        MOTION.shown.store(1, Ordering::Relaxed);
        bank();
        BEGAN.store(true, Ordering::Relaxed);
        MOTION.how.store(LIVE, Ordering::Relaxed);
        MOTION.last.store(crate::millis().wrapping_sub(1000), Ordering::Relaxed);
    }
    MOTION.want.store(k as u32, Ordering::Release);
    if first {
        MOTION.phase.store(MOVING, Ordering::Release);
    }
    wake_ui();
    true
}

/// The last frame waits for its vsync.
#[unsafe(no_mangle)]
extern "C" fn wp2_live_due() -> bool {
    live() && MOTION.shown.load(Ordering::Acquire) != MOTION.want.load(Ordering::Relaxed)
}

/// The panel has the last frame: nothing of the composer's is on its way there (it posts a moving list's frames, and no others).
pub fn live_settled() -> bool {
    live() && !wp2_live_due() && MOTION.bufs[MOTION.want.load(Ordering::Relaxed) as usize & 1][7].load(Ordering::Acquire) <= 1
}

/// The composer still reads the frame before the last.
#[unsafe(no_mangle)]
extern "C" fn wp2_live_read() -> bool {
    let other = MOTION.want.load(Ordering::Relaxed) ^ 1;
    let taking = MOTION.newest.load(Ordering::Acquire);
    live() && (taking == TAKING || taking == TAKES | other & 1 || MOTION.bufs[other as usize & 1][7].load(Ordering::Acquire) > 1)
}

/// App thread, each pass of figOS's loop while a transition runs: the top picture is `out` (0…65536) of the way out, at
/// `speed` (65536 a second). The first call hands the pictures over: figOS writes neither until its next frame
/// (wp2_present_rgb), which ends it, was shown. Paused, nothing moves (RESUME repaints). icon: the circle the top one goes into
/// (motion.rs GROW), x, y, radius.
#[unsafe(no_mangle)]
extern "C" fn wp2_move(top: *mut u8, under: *mut u8, how: u32, out: i32, speed: i32, icon: &[i32; 3]) {
    if crate::event_paused() || !usable() {
        return;
    }
    let now = crate::millis();
    MOTION.place(out, speed, now);
    if MOTION.phase.load(Ordering::Acquire) == MOVING || held() {
        wake_ui();
        return;
    }
    MOTION.phase.store(IDLE, Ordering::Release);
    MOTION.over_at.store(0, Ordering::Relaxed);
    picture(0, top);
    picture(1, under);
    for (cell, v) in MOTION.icon.iter().zip(icon) {
        cell.store(*v, Ordering::Relaxed);
    }
    bank();
    BEGAN.store(true, Ordering::Relaxed);
    MOTION.how.store(how, Ordering::Relaxed);
    MOTION.last.store(now.wrapping_sub(1000), Ordering::Relaxed);
    MOTION.place(out, speed, crate::millis());
    MOTION.phase.store(MOVING, Ordering::Release);
    wake_ui(); // the first frame; each later call sees to it that the chain of them goes on (move_tick)
}

/// figOS's thread, after wp2_move (SIDE): px (RGB888, 466 a row, its first row the glass's y0) stays at [x0, x1) x [y0, y1) over both pages,
/// even numbers; null: nothing does. False: no place for it, what was there stays.
#[unsafe(no_mangle)]
extern "C" fn wp2_move_over(px: *mut u8, x0: u32, y0: u32, x1: u32, y1: u32) -> bool {
    if px.is_null() {
        MOTION.over_at.store(0, Ordering::Release);
        return true;
    }
    if (x0 | y0 | x1 | y1) & 1 != 0 || x0 >= x1 || y0 >= y1 || x1 > 466 || y1 > 466 || MOTION.phase.load(Ordering::Acquire) != MOVING {
        return false;
    }
    let at = MOTION.over_at.load(Ordering::Acquire) as usize;
    let Some(k) = (0..2).find(|&k| k + 1 != at && MOTION.over[k][7].load(Ordering::Acquire) <= 1) else { return false };
    sync_psram(px, (y1 - y0) * 466 * 3);
    describe(&MOTION.over[k], px, y1 - y0);
    MOTION.over_to[k][0].store(x0 | y0 << 16, Ordering::Relaxed);
    MOTION.over_to[k][1].store((x1 - 1) | (y1 - 1) << 16, Ordering::Relaxed);
    MOTION.over_at.store(k as u32 + 1, Ordering::Release);
    true
}

/// The composer may read px, or is about to.
#[unsafe(no_mangle)]
extern "C" fn wp2_move_over_busy(px: *const u8) -> bool {
    let at = if MOTION.phase.load(Ordering::Acquire) == IDLE { 0 } else { MOTION.over_at.load(Ordering::Acquire) as usize };
    (0..2).any(|k| MOTION.over[k][3].load(Ordering::Relaxed) == px as u32 && (k + 1 == at || MOTION.over[k][7].load(Ordering::Acquire) > 1))
}

/// frames the composer got for transitions since the last call, ms they took, the longest gap (console `fps`)
#[unsafe(no_mangle)]
extern "C" fn wp2_move_stats(out: &mut [u32; 3]) {
    bank();
    *out = [0, 1, 2].map(|i| SINCE[i].swap(0, Ordering::Relaxed));
}

/// UI thread, each tick: a transition's first frame, and the next one should the stub's chain of them have broken.
fn move_tick() {
    let ram = wp2_core::layout::stub_ram();
    ram.open_timer = &MOTION as *const Motion as u32;
    if crate::event_paused() {
        end_move(); // a popup over figOS, the screen off: the stock's frames
    } else if MOTION.phase.load(Ordering::Acquire) == HOLD && crate::millis().wrapping_sub(HELD_AT.load(Ordering::Relaxed)) > HOLD_MS {
        end_move(); // figOS's own frame didn't come through: never a picture that stays
        HOLDS_LOST.fetch_add(1, Ordering::Relaxed);
        crate::repaint();
    } else if MOTION.phase.load(Ordering::Acquire) == MOVING && (!live() || wp2_live_due()) {
        repaint();
    }
}

/// App thread: the queued frame is not posted yet, or the composer still reads the other frame buffer.
/// Gives up after ~300 ms and when paused so a lost reference can never stop figOS.
pub fn busy() -> bool {
    if crate::event_paused() || !usable() {
        BUSY_SINCE.store(0, Ordering::Relaxed);
        let t = T_POSTED.load(Ordering::Relaxed);
        if t != 0 && T_POSTED.swap(0, Ordering::Relaxed) == t {
            st_add(4, crate::millis().wrapping_sub(t));
        }
        return false;
    }
    let queued = RGB_PX.load(Ordering::Acquire) != 0;
    // the pixels figOS draws into next: under either description of them (after a motion the composer may still read the
    // last picture of it, and the first frames after one were drawn into that)
    let shown = MOTION.still[MOTION.shows.load(Ordering::Acquire) as usize & 1][3].load(Ordering::Relaxed);
    let other = MOTION.still.iter().chain(&MOTION.bufs).any(|b| {
        let px = b[3].load(Ordering::Relaxed);
        px != 0 && px != shown && b[7].load(Ordering::Acquire) > 1
    });
    let mut b = queued || other;
    if b {
        let now = crate::millis() | 1;
        let since = BUSY_SINCE.load(Ordering::Relaxed);
        if since == 0 {
            BUSY_SINCE.store(now, Ordering::Relaxed);
        } else if !queued && now.wrapping_sub(since) >= 300 {
            BUSY_SINCE.store(0, Ordering::Relaxed);
            b = false;
        }
    } else {
        BUSY_SINCE.store(0, Ordering::Relaxed);
    }
    let t = T_POSTED.load(Ordering::Relaxed);
    if !b && t != 0 && T_POSTED.swap(0, Ordering::Relaxed) == t {
        st_add(4, crate::millis().wrapping_sub(t));
    }
    b
}

/// UI thread: the view's FRAME_READY message.
pub fn on_message() {
    MESSAGE_PENDING.store(false, Ordering::Release);
    tick();
}

/// UI thread, each timer tick and on FRAME_READY.
pub fn tick() {
    give_up_lost();
    move_tick();
    if REPAUSE.swap(false, Ordering::Relaxed) {
        lvgl(false);
        if !crate::repaint() {
            REPAUSE.store(true, Ordering::Relaxed);
        }
    }
    if crate::event_paused() {
        RGB_PX.store(0, Ordering::Release); // dropped: figOS repaints everything on RESUME
        return;
    }
    let px = RGB_PX.load(Ordering::Acquire);
    if px == 0 || posting() {
        return;
    }
    let (a, b) = (RGB_AREA[0].load(Ordering::Relaxed), RGB_AREA[1].load(Ordering::Relaxed));
    let t0 = crate::millis();
    st_add(0, 1);
    st_add(1, t0.wrapping_sub(T_QUEUED.load(Ordering::Relaxed)));
    if post_rgb(px, [a as i16, (a >> 16) as i16, b as i16, (b >> 16) as i16]) {
        REFUSED_ROW.store(0, Ordering::Relaxed);
    } else {
        REFUSED.fetch_add(1, Ordering::Relaxed);
        if REFUSED_ROW.fetch_add(1, Ordering::Relaxed) < 20 {
            crate::repaint();
        }
    }
    let t2 = crate::millis();
    st_add(3, t2.wrapping_sub(t0));
    T_POSTED.store(t2 | 1, Ordering::Relaxed);
    WAITING_SINCE.store(t2 | 1, Ordering::Relaxed);
    BUSY_SINCE.store(0, Ordering::Relaxed);
    RGB_PX.store(0, Ordering::Release);
}

/// UI thread, the view going away: nothing queued, the stock's buffers all free again, LVGL draws the view again.
pub fn stop() {
    RGB_PX.store(0, Ordering::Release);
    BUSY_SINCE.store(0, Ordering::Relaxed);
    end_move();
    MOTION.surface.store(0, Ordering::Release);
    MOTION.shows.store(0, Ordering::Relaxed);
    for b in &MOTION.still {
        b[3].store(0, Ordering::Relaxed);
        b[7].store(0, Ordering::Relaxed);
    }
    wp2_core::layout::stub_ram().open_timer = 0; // the stub reads the state no more
    free_buffers();
    lvgl(true);
    SURFACE.store(0, Ordering::Relaxed);
    DISP.store(0, Ordering::Relaxed);
    VIEW_CTX.store(0, Ordering::Relaxed);
}

/// The display driver's draw buffers (driver +0x18: +0x10 u8 how many, +0x1C free, +0x20 held elsewhere) count one
/// more free each time the composer is done with a frame, and only LVGL's flush takes one: figOS's frames push the
/// count past all free, and the view's destroy waits for exactly all free (0x1018F760), forever: the OTA's app
/// switch timed out. LVGL draws nothing while figOS runs (paused), so all are free.
fn free_buffers() {
    let disp = DISP.load(Ordering::Relaxed);
    if disp == 0 {
        return;
    }
    unsafe {
        let q = (*(disp as *const u32) as *const u32).add(6).read_volatile();
        let n = ((q + 0x10) as *const u8).read_volatile() as u32;
        let held = ((q + 0x20) as *const u32).read_volatile();
        ((q + 0x1C) as *mut u32).write_volatile(n + held);
    }
}

/// Posts the area of figOS's RGB888 frame as is, through the view's own surface: its begin and end say what changed and
/// count the frame until the composer is done with it. What the composer then reads is `still` (../../stub/src/fx.rs), not
/// the surface's buffers: those once pointed at figOS's pixels for one post and at their own right after it, and a post
/// nobody of figOS's asked for (the charger, a brightness step) showed those, black or old, till figOS's next frame.
/// False: not taken.
fn post_rgb(px: u32, area: [i16; 4]) -> bool {
    let s = SURFACE.load(Ordering::Relaxed);
    let t = crate::millis();
    // all of it, not the area alone: a later post may show more than changed now
    sync_psram(px as *mut u8, 466 * 466 * 3);
    st_add(2, crate::millis().wrapping_sub(t));
    // the dirty box emptied: the stock copies nothing into the back buffer
    unsafe { ((s + 8) as *mut [i16; 4]).write_volatile([466, 466, 0, 0]) };
    if stock!(SURFACE_BEGIN_FRAME, fn(u32) -> i32)(s) != 0 {
        return false;
    }
    let mut buf = 0u32;
    let mut shown = false;
    if stock!(SURFACE_BEGIN_DRAW, fn(u32, u32, *mut u32) -> i32)(s, 3, &mut buf) == 0 && buf != 0 {
        if MOTION.surface.load(Ordering::Relaxed) == 0 {
            for b in &MOTION.still {
                b[3].store(0, Ordering::Relaxed);
                b[7].store(0, Ordering::Relaxed);
            }
        }
        let idx = if MOTION.still[0][3].load(Ordering::Relaxed) == px {
            0
        } else if MOTION.still[1][3].load(Ordering::Relaxed) == px {
            1
        } else {
            let free = if MOTION.still[0][3].load(Ordering::Relaxed) == 0 {
                0
            } else if MOTION.still[1][3].load(Ordering::Relaxed) == 0 {
                1
            } else if MOTION.still[0][7].load(Ordering::Acquire) <= 1 {
                0
            } else {
                1
            };
            describe(&MOTION.still[free], px as *mut u8, 466);
            free
        };
        MOTION.shows.store(idx as u32, Ordering::Release);
        MOTION.surface.store(s, Ordering::Release);
        MOTION.next.store(1, Ordering::Release);
        stock!(SURFACE_END_DRAW, fn(u32, *const [i16; 4]) -> i32)(s, &area);
        shown = true;
    }
    stock!(SURFACE_END_FRAME, fn(u32) -> i32)(s);
    shown
}
