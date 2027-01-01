// SPDX-License-Identifier: MIT
//! GPU drawing's one call (boards/wp2 gpudraw.c): a path filled with smooth edges over a buffer by the watch's VG-Lite
//! GPU, through the VG-Lite functions the stock's own LVGL draws with. After CreepingEmeraldz's port (gpu.rs, MIT), which
//! found them; its `vg_lite_finish` waits for ever when the GPU stops, so here the wait is figOS's own, with an end.
use wp2_core::load::sync_psram;

// stock 1.0.0.73 app.bin, found by disassembling lv_gpu_vglite_fill (0x10144AF8), lv_draw_vglite_rect (0x10145318) and
// what they call. Integer arguments only here: the stock passes floats in FPU registers and this image doesn't, so the
// one call that takes floats (vg_lite_init_path) is made from C (gpudraw.c).
const MAP: usize = 0x101D_A029; // vg_lite_map(buffer, flag, fd)
const UNMAP: usize = 0x101D_A09F; // vg_lite_unmap(buffer)
const DRAW: usize = 0x1019_2CF9; // vg_lite_draw(target, path, fill_rule, matrix, blend, color)
const CLEAR: usize = 0x1019_1B29; // vg_lite_clear(target, rect, color): cut to the scissor, as the next
const BLIT: usize = 0x1019_1E3D; // vg_lite_blit(target, source, matrix, blend, color, filter)
const FLUSH: usize = 0x1019_2749; // vg_lite_flush(): hands what is queued to the GPU and doesn't wait
const KERNEL: usize = 0x100F_A715; // vg_lite_kernel(command, data)
const KERNEL_WAIT: u32 = 5;
const KERNEL_RESET: u32 = 6;
const SCHED_LOCK: usize = 0x1019_A929; // k_sched_lock: no other thread runs; interrupts do
const SCHED_UNLOCK: usize = 0x1019_AF6D;
const CONTEXT: usize = 0x3804_3BAC; // the driver's state, one for everybody
const CMD_BUFFER: usize = CONTEXT + 0x6D0; // its first command buffer: null until vg_lite_init ran
const CMD_COUNT: usize = CONTEXT + 0x6DC; // bytes queued in each of the two
const CMD_SIZE: usize = CONTEXT + 0x6D8; // and the room in each: a draw that needs more waits inside, for ever
const CMD_INDEX: usize = CONTEXT + 0x6E4; // which one is being filled
const SCISSOR: usize = CONTEXT + 0x724; // non-zero: draws are cut to the last scissor somebody set
const SCISSOR_BOX: usize = CONTEXT + 0x730; // … its left, top, right, bottom (the driver cuts to it itself: no register)
const SCISSOR_NEW: usize = CONTEXT + 0x72C; // non-zero: the next target set up gets the scissor's right and bottom as its size (a register)
const TARGET: usize = CONTEXT + 0x718; // a pointer to the driver's copy of the last target (a Buffer): the same again isn't set up
const JOB_OUT: usize = 0x3804_4374; // non-zero: the GPU has something nobody waited for yet
const HAL: usize = 0x3802_3578; // the driver's hardware part: a pointer; its semaphore's count is at +0x18 (given by the
const DONE_COUNT: usize = 0x18; // interrupt that ends a job)

const BGR888: u16 = 0x0428; // VG_LITE_BGR888: what the vendor SDK maps the display's RGB_888 to
const SRC_OVER: u32 = 0xF; // the blend the stock's rounded rectangles pass
const BILINEAR: u32 = 0x2000;
const AS_IT_IS: u16 = 0x1F00; // a source's image mode: its pixels; …
const TIMES: u16 = 0x1F01; // … each times the colour given
const HUNG_MS: u32 = 120; // the slowest shape measured took 1.2 ms

// vg_lite_buffer_t as this build of the driver lays it out: 0xB0 bytes, its enums short
#[repr(C)]
struct Buffer {
    width: i32,
    height: i32,
    stride: i32,
    tiled: u8,
    _pad0: u8,
    format: u16,
    handle: u32,
    memory: *mut u8,
    address: u32,
    _planes: [u8; 0x50 - 0x1C],
    mode: u16,
    _rest: [u8; 0xB0 - 0x52],
}

/// wp2.h struct wp2_gpu_pic
#[repr(C)]
pub struct Pic {
    src: *mut u8,
    stride: i32,
    width: i32,
    height: i32,
    m: [u32; 9],
    rect: [i32; 4],
    color: u32,
    back: u32,
    blend: u32,
    fresh: u32,
}
const _: () = assert!(core::mem::size_of::<Buffer>() == 0xB0);
const _: () = assert!(core::mem::offset_of!(Buffer, address) == 0x18);
const _: () = assert!(core::mem::offset_of!(Buffer, mode) == 0x50);

// what vg_lite_kernel's wait takes (0x100FA578): reset 0 leaves the GPU as it is when the time is up
#[repr(C)]
struct Wait {
    context: usize,
    ticks: i32, // 1 ms each
    mask: u32,
    flags: u32, // the interrupts that came
    reset: u32,
}

fn rd(at: usize) -> u32 {
    unsafe { (at as *const u32).read_volatile() }
}
fn wr(at: usize, v: u32) {
    unsafe { (at as *mut u32).write_volatile(v) }
}

/// figOS's thread. px: width × height RGB888 pixels in PSRAM, rows packed, aligned to 64. path: a vg_lite_path_t set up
/// by vg_lite_init_path, its data `bytes` long. rule: 0x1900 even-odd, 0x1901 non-zero. matrix: 3 × 3 floats, path to pixels. color: 0xAABBGGRR,
/// over what is there. 0 done; -1 the GPU was never started; -2 map refused; -3 draw refused; -5 the stock is drawing
/// with it now: nothing was done; -6 it didn't end: it was reset, and it must not be used again before a restart. `error`
/// takes the driver's own code. -7: more points than a command buffer holds; nothing was done.
///
/// The driver has one state and no lock, and the stock's LVGL draws with it on the UI thread: no other thread runs from
/// the look at whether it is free until the job has ended (about a ms).
#[unsafe(no_mangle)]
extern "C" fn wp2_gpu_path(px: *mut u8, width: i32, height: i32, path: *mut u32, bytes: u32, matrix: *const u32, color: u32, rule: u32, error: &mut i32) -> i32 {
    *error = 0;
    let hal = rd(HAL) as usize;
    if rd(CMD_BUFFER) == 0 || hal == 0 {
        return -1;
    }
    if bytes + 2048 > rd(CMD_SIZE) {
        return -7;
    }
    let mut b: Buffer = unsafe { core::mem::zeroed() };
    (b.width, b.height, b.stride, b.format, b.memory) = (width, height, width * 3, BGR888, px);
    let len = (width * height * 3) as u32;
    sync_psram(px, len);
    stock!(SCHED_LOCK, fn())();
    let result = draw(&mut b, hal, path, matrix, color, rule, error);
    stock!(SCHED_UNLOCK, fn())();
    if result == -6 {
        // (it may sleep, so not under the lock)
        stock!(KERNEL, fn(u32, *mut Wait) -> i32)(KERNEL_RESET, core::ptr::null_mut());
        wr(JOB_OUT, 0);
    }
    sync_psram(px, len);
    result
}

/// Under the scheduler's lock: 0 nobody's work is in the driver, 1 a job is out, 2 something is queued and not sent. vg_lite_flush leaves its
/// job marked as out until somebody waits for it (the stock's last frame, when the UI stopped there): one that has ended, its
/// semaphore given and nobody asleep on it, is put away here, or the GPU would look busy for ever.
fn busy(hal: usize) -> i32 {
    if rd(JOB_OUT) != 0 && rd(hal + DONE_COUNT) != 0 {
        ended(hal);
    }
    if rd(JOB_OUT) != 0 {
        1
    } else if rd(CMD_COUNT + 4 * (rd(CMD_INDEX) as usize & 1)) != 0 {
        2
    } else {
        0
    }
}

/// figOS's thread: as busy(), -1 when the GPU was never started.
#[unsafe(no_mangle)]
extern "C" fn wp2_gpu_busy() -> i32 {
    let hal = rd(HAL) as usize;
    if rd(CMD_BUFFER) == 0 || hal == 0 {
        return -1;
    }
    stock!(SCHED_LOCK, fn())();
    let result = busy(hal);
    stock!(SCHED_UNLOCK, fn())();
    result
}

/// Before each operation: the driver sets its target up whole, and doesn't first send and wait for what is queued already (it does
/// when its copy of the last one has memory: this build of it would run a list's rows one at a time). With a scissor somebody set
/// just before, a target's size was left the first picture's right and bottom, and the next ones were cut there.
fn target_anew() {
    wr(SCISSOR_NEW, 0);
    let t = rd(TARGET) as usize;
    if t != 0 {
        wr(t, 0);
        wr(t + core::mem::offset_of!(Buffer, memory), 0);
    }
}

fn draw(b: &mut Buffer, hal: usize, path: *mut u32, matrix: *const u32, color: u32, rule: u32, error: &mut i32) -> i32 {
    if busy(hal) != 0 {
        return -5;
    }
    *error = stock!(MAP, fn(*mut Buffer, u32, i32) -> i32)(b, 0, -1);
    if *error != 0 {
        return -2;
    }
    let scissor = rd(SCISSOR);
    wr(SCISSOR, 0);
    target_anew();
    *error = stock!(DRAW, fn(*const Buffer, *mut u32, u32, *const u32, u32, u32) -> i32)(b, path, rule, matrix, SRC_OVER, color);
    // sent even after a refusal: whatever is queued must not run later, on memory that is gone
    let sent = stock!(FLUSH, fn() -> i32)();
    wr(SCISSOR, scissor);
    wr(SCISSOR_NEW, 1);
    if !ended(hal) {
        return -6;
    }
    stock!(UNMAP, fn(*mut Buffer) -> i32)(b);
    if *error == 0 && sent != 0 {
        *error = sent;
    }
    if *error != 0 { -3 } else { 0 }
}

/// What was sent has run, and the driver knows. false: it didn't in time.
fn ended(hal: usize) -> bool {
    if rd(JOB_OUT) != 0 {
        let from = crate::millis();
        while rd(hal + DONE_COUNT) == 0 {
            if crate::millis().wrapping_sub(from) > HUNG_MS {
                return false;
            }
            core::hint::spin_loop();
        }
        // (it has ended: this takes the semaphore and clears the interrupt's flags, at once)
        let mut w = Wait { context: CONTEXT, ticks: 1, mask: !0, flags: 0, reset: 0 };
        stock!(KERNEL, fn(u32, *mut Wait) -> i32)(KERNEL_WAIT, &mut w);
        wr(JOB_OUT, 0);
    }
    true
}

// what the pictures being put down have mapped: theirs, then the frame's
const MOST: usize = 30;
static mut HELD: [u32; MOST + 1] = [0; MOST + 1];
static mut HELD_N: usize = 0;

/// figOS's thread: starts n pictures (30 at most) on the frame at px, whose rows from the first box to the last the CPU is done with,
/// hasn't in its cache and leaves alone until wp2_gpu_end. `format`: what the driver calls their RGB565. Answers as wp2_gpu_path; they
/// go in one job, and other threads run meanwhile: the stock's driver waits for it by itself before it sends its own.
#[unsafe(no_mangle)]
extern "C" fn wp2_gpu_pictures(px: *mut u8, width: i32, height: i32, pics: *const Pic, n: i32, format: u32, error: &mut i32) -> i32 {
    *error = 0;
    let hal = rd(HAL) as usize;
    if rd(CMD_BUFFER) == 0 || hal == 0 {
        return -1;
    }
    if n < 1 || n as usize > MOST || n as u32 * 1024 + 1024 > rd(CMD_SIZE) {
        return -7;
    }
    let pics = unsafe { core::slice::from_raw_parts(pics, n as usize) };
    for p in pics.iter().filter(|p| p.fresh != 0) {
        sync_psram(p.src, (p.stride * p.height) as u32);
    }
    stock!(SCHED_LOCK, fn())();
    let result = put(hal, px, width, height, pics, format as u16, error);
    stock!(SCHED_UNLOCK, fn())();
    if result == 0 || result == -5 {
        return result;
    }
    if wp2_gpu_end() != 0 { -6 } else { result }
}

/// figOS's thread: what wp2_gpu_pictures started is there. -6: it didn't end: the GPU was reset, and must not be used again before a restart.
#[unsafe(no_mangle)]
extern "C" fn wp2_gpu_end() -> i32 {
    let hal = rd(HAL) as usize;
    let from = crate::millis();
    let mut hung = false;
    loop {
        stock!(SCHED_LOCK, fn())();
        if rd(JOB_OUT) != 0 && rd(hal + DONE_COUNT) != 0 {
            ended(hal);
        }
        // (the stock's own job, sent after ours had ended, is waited for too: no harm)
        let out = rd(JOB_OUT) != 0;
        stock!(SCHED_UNLOCK, fn())();
        if !out {
            break;
        }
        if crate::millis().wrapping_sub(from) > HUNG_MS {
            hung = true;
            break;
        }
        for _ in 0..200 {
            core::hint::spin_loop();
        }
    }
    if hung {
        stock!(KERNEL, fn(u32, *mut Wait) -> i32)(KERNEL_RESET, core::ptr::null_mut());
        wr(JOB_OUT, 0);
        unsafe { HELD_N = 0 };
        return -6;
    }
    stock!(SCHED_LOCK, fn())();
    let mut b: Buffer = unsafe { core::mem::zeroed() };
    for i in 0..unsafe { HELD_N } {
        b.handle = unsafe { HELD[i] };
        stock!(UNMAP, fn(*mut Buffer) -> i32)(&mut b);
    }
    unsafe { HELD_N = 0 };
    stock!(SCHED_UNLOCK, fn())();
    0
}

fn map(b: &mut Buffer) -> i32 {
    let e = stock!(MAP, fn(*mut Buffer, u32, i32) -> i32)(b, 0, -1);
    if e == 0 {
        unsafe {
            HELD[HELD_N] = b.handle;
            HELD_N += 1;
        }
    }
    e
}

fn put(hal: usize, px: *mut u8, width: i32, height: i32, pics: &[Pic], format: u16, error: &mut i32) -> i32 {
    if busy(hal) != 0 {
        return -5;
    }
    unsafe { HELD_N = 0 };
    let mut b: Buffer = unsafe { core::mem::zeroed() };
    (b.width, b.height, b.stride, b.format, b.memory) = (width, height, width * 3, BGR888, px);
    *error = map(&mut b);
    if *error != 0 {
        return -2;
    }
    let was: [u32; 5] = core::array::from_fn(|i| if i == 4 { rd(SCISSOR) } else { rd(SCISSOR_BOX + 4 * i) });
    for p in pics {
        let mut s: Buffer = unsafe { core::mem::zeroed() };
        (s.width, s.height, s.stride, s.format, s.memory) = (p.width, p.height, p.stride, format, p.src);
        s.mode = if p.blend != 0 { TIMES } else { AS_IT_IS };
        *error = map(&mut s);
        if *error != 0 {
            break;
        }
        for i in 0..4 {
            wr(SCISSOR_BOX + 4 * i, p.rect[i] as u32);
        }
        wr(SCISSOR, 1);
        if p.blend != 0 {
            let r = [p.rect[0], p.rect[1], p.rect[2] - p.rect[0], p.rect[3] - p.rect[1]];
            target_anew();
            *error = stock!(CLEAR, fn(*const Buffer, *const i32, u32) -> i32)(&b, r.as_ptr(), p.back);
            if *error != 0 {
                break;
            }
        }
        target_anew();
        *error = stock!(BLIT, fn(*const Buffer, *const Buffer, *const u32, u32, u32, u32) -> i32)(&b, &s, p.m.as_ptr(), p.blend, p.color, BILINEAR);
        if *error != 0 {
            break;
        }
    }
    // sent even after a refusal: whatever is queued must not run later, on memory that is gone
    let sent = stock!(FLUSH, fn() -> i32)();
    for i in 0..4 {
        wr(SCISSOR_BOX + 4 * i, was[i]);
    }
    wr(SCISSOR, was[4]);
    wr(SCISSOR_NEW, 1);
    if *error == 0 && sent != 0 {
        *error = sent;
    }
    if *error != 0 { -3 } else { 0 }
}

/// What the CPU wrote there is in memory, and what it reads next comes from there.
#[unsafe(no_mangle)]
extern "C" fn wp2_sync_psram(at: *mut u8, len: u32) {
    sync_psram(at, len);
}
