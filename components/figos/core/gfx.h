// (the OS's own side of fig_gfx.h)
#pragma once
#include "fig_gfx.h"

// design space (the device's 198 × 242 points) to pixels: the device's middle at the screen's
#define GFX_S 1.92f
#define GFX_PX(x) (233.0f + ((x) - 99.0f) * GFX_S)
#define GFX_PY(y) (233.0f + ((y) - 121.0f) * GFX_S)
#define GFX_DX(px) (99.0f + ((px) - 233.0f) / GFX_S)
#define GFX_DY(py) (121.0f + ((py) - 233.0f) / GFX_S)

// The 466 reference space to the panel (fig_gfx.h, FIG_REF_*). The drawing entry points that take reference pixels
// (fig_gfx_*, text, curved text, icons, app icons, the EdgeButton, gfx_frame_clip, gfx_cov_clip, shape_clip,
// shape_fill_rows, gfx_snap_blit) map them with these; the writers below them (spans, gfx_cov_row, gfx_scale_row,
// gfx_touch, shape_round_inset) are in panel pixels. GFX_SCALED is 0 on the 466 board: every map is the identity there
// and its code is the code it was.
#define GFX_SCALED (FIG_W != FIG_REF_W)
static inline float gfx_px(float v) { return v * FIG_REF_K; }       // reference px → panel px
static inline float gfx_ref(float v) { return v / FIG_REF_K; }      // panel px → reference px
/// The frame clip (gfx_frame_clip) and the text rows' clip (gfx_cov_clip) in panel pixels, for writers in panel pixels.
uint8_t *gfx__frame(int i);                // one of the two frames
bool gfx__on_frame(void);                 // what is drawn into now is one of them (no strip, no picture)
bool gfx__frame_clip_px(int *x0, int *y0, int *x1, int *y1);
void gfx__frame_clip_set_px(int x0, int y0, int x1, int y1);   // (what gfx_frame_clip_get gives back stays what was asked)
void gfx__cov_clip_px(int *y0, int *y1);
void gfx__cov_clip_set_px(int y0, int y1);   // (what gfx_cov_clip_get gives back stays what was asked)

void gfx_init(void);
/// The frame itself: 8-bit RGB, row after row (for drawing that writes it directly; call gfx_touch for what's drawn).
uint8_t *gfx_rgb(void);
/// The panel takes the frame's top 5, 6 and 5 bits as they are, no dither (the watch: its LCDC reads the RGB888 frame): a
/// fading grey's channels then step at different moments and it goes green, blue, red. There gfx_end dithers the frame
/// itself, one threshold for all three channels, and the theme's colours are levels the panel has.
#ifndef gfx_trunc                 // (boards/wp2/Makefile: 1, a constant; the simulator: --whole)
extern bool gfx_trunc;
#endif
void gfx__dither(uint8_t *f, int x0, int y0, int x1, int y1);
fig_color_t fig__panel_true(uint32_t rgb);   // the colour as the panel shows it flat (theme.c)
/// The frame the panel shows now, whole, as gfx_rgb's: only on a board that shows whole frames (else NULL: the sender clears
/// the rows it sent). Good until the next gfx_begin.
const uint8_t *gfx_shown(void);
/// Start a frame: everything drawn last frame is cleared to black.
void gfx_begin(void);
/// Mark a pixel rectangle as drawn this frame (it will be sent, and cleared next frame).
void gfx_touch(int x0, int y0, int x1, int y1);
/// Send what changed to the panel.
void gfx_end(void);
/// A transition the board shows (board.h board_move). gfx_move_next, then a frame drawn as ever: the destination at rest,
/// kept back by gfx_end. Until gfx_move_end nothing else is drawn (a gfx_begin ends it): gfx_move says where the two
/// pictures are, `fresh_top`: the kept one is on top, not the panel's. gfx_move_end sends the kept frame (landed), or the
/// one before it again.
void gfx_move_next(void);
bool gfx_moving(void);
void gfx_move(int how, bool fresh_top, float out, float speed, const float from[3]);
void gfx_move_end(bool landed);
/// Two pages that slide side by side (BOARD_MOVE_SIDE), after gfx_move with the same fresh_top: what draw draws in the rows from y0 down, between the
/// columns x0 and x1, stays where it is over both. gfx_move_mark: it, in the frame that is shown next (landed, as gfx_move_end's) or, before
/// the first gfx_move, in the one that is there; anew: those rows are black first.
bool gfx_move_over(bool fresh_top, float out, int x0, int x1, int y0, void (*draw)(void));
void gfx_move_mark(bool landed, int y0, bool anew, void (*draw)(void));
/// While a list moves on a board that takes frames one after another (board.h board_live_frame): the frame gfx_end sends
/// next is one of those, whole and without its dither; the first after them is drawn whole (gfx_invalidate). gfx_live_end:
/// the last one again, as any frame.
void gfx_live_next(bool on);
/// What those frames cost since `perf start`: pictures put (and us), the frame blackened first (and us).
/// released: times the display had to let go of its pictures first.
/// part: what else they draw, from gfx_live_part's t0 to its call (the clock turns once a ms on the watch: a sum, no single one).
enum { GFX_PART_LOOKS, GFX_PART_SCREEN, GFX_PART_BARS, GFX_PART_OVER, GFX_PART_END, GFX_PART_WAIT, GFX_PART_LATE, GFX_PART_PACKED, GFX_PART_AHEAD, GFX_PART_SHAPES, GFX_PART_KEEP, GFX_PART_TOP, GFX_PART_LET, GFX_PARTS };   // pictures looked at again; the screen with its rows; of it the scroll indicator and the bottom button; what is over the screen; the frame handed over; the board's pictures waited for; pictures drawn on the way, and put by the CPU from packed ones; those of the next rows; rows drawn as shapes, no pictures; pictures packed, and made from packed ones; the top bar and the fade under it; the display made to let go of pictures
typedef struct { uint32_t pics, clears, released; uint64_t pics_us, clears_us; struct { uint32_t n; uint64_t us; } part[GFX_PARTS]; } gfx_live_cost_t;
void gfx_live_part(int part, int64_t t0);
extern gfx_live_cost_t gfx_live_cost;
bool gfx_live(void);
void gfx_live_end(void);
/// A part of such a frame that only moves, shrinks and fades (a list's row, an icon): draw puts it once, sw × sh px at
/// (x, y) of the frame, on black, and from then on its picture is scaled to w × h at (x, y) by the board (board.h
/// board_picture), cut at the rows [y0, y1). Opaque: it blackens its box's corners. of, id: whose, which. false: draw it
/// (another frame, a board without, no memory). The clips (shapes.h) are reset. gfx_sprites_drop: they are as good as
/// gone (another screen, or no memory). They stay while the screen is still, and are looked at again after it changed
/// (gfx_sprites_recheck: whenever it may have, a finger down or a motion with none): one that would look otherwise is drawn again.
bool gfx_sprite(const void *of, uint32_t id, int sw, int sh, void (*draw)(void *ctx, int x, int y), void *ctx,
                float x, float y, float w, float h, int y0, int y1, float a);
void gfx_sprites_drop(void);
/// The next gfx_sprite's (one call's): its rows r0…r1 straight into out (5 bits a colour, pitch px a row), by who has them already, in place of draw,
/// which is then asked only for how it looks (its hash). draw must put the same.
void gfx_sprite_fill(void (*fill)(void *ctx, uint16_t *out, int pitch, int r0, int r1));
/// In a picture's id: it is all colours (icons), not worth keeping packed.
#define GFX_SPRITE_RICH 0x80000000u
/// A step of a picture gfx_sprite will want soon, before it is in sight: in a moving frame that drew no late one, best before
/// anything else of it (else what it lies on is put by, and comes back to 5 bits a colour), or in a probe (a finger rests on what may move next). Its pixels don't show. False: nothing to do, or not now.
bool gfx_sprite_ahead(const void *of, uint32_t id, int sw, int sh, void (*draw)(void *ctx, int x, int y), void *ctx);
/// A still screen's probe, after what is near: a step of a row anywhere in the list, kept packed (a tenth of a picture) for when it comes in
/// sight. 1: it did some, 0: that row has all it may, 2: enough for this probe. gfx_sprites_keep: is there any use in asking;
/// gfx_sprites_kept: every row was asked for.
bool gfx_sprites_keep(void);
int gfx_sprite_keep(const void *of, uint32_t id, int sw, int sh, void (*draw)(void *ctx, int x, int y), void *ctx);
void gfx_sprites_kept(void);
/// Before anything of a moving frame is drawn: a picture it will put, drawn now if it isn't ready (on a black frame it costs half).
void gfx_sprite_ready(const void *of, uint32_t id, int sw, int sh, void (*draw)(void *ctx, int x, int y), void *ctx);
/// The pictures put so far go to the board now, all at once; the frame loop goes on beside it (gfx_sprite_ahead, where
/// gfx_sprites_apart). Whatever draws on the frame next waits for them by itself.
void gfx_sprites_go(void);
/// Pictures are drawn in memory of their own, not on the frame: gfx_sprite_ahead is best right after gfx_sprites_go.
bool gfx_sprites_apart(void);
/// The board's GPU puts a moving frame's pictures down (sys/gpu_draw.c: an option), each where it really is, between pixels too: the
/// n of q on the frame at fb. Starts, and says which it took, a bit each; the rest are board_picture's. gfx_gpu_pics_end waits until
/// they are there (false: they aren't). NULL: all are board_picture's. src is the picture's first
/// pixel: it has GFX_PIC_L black ones before each row, GFX_PIC_T such rows over it, and at least three after and under it.
#define GFX_PIC_L 4
#define GFX_PIC_T 1
typedef struct {
    const uint16_t *px;                     // from its row cut at the glass's end or the bar, for board_picture: w × h at (x, y)
    int pitch, sw, sh, x, y, w, h, alpha;
    bool fresh;
    const uint16_t *src;                    // all of it, srcw × srch: its corner at (fx, fy), a pixel of it sx × sy, seen in the box above
    int srcw, srch;
    float fx, fy, sx, sy;
    uint32_t id; int s0, sx0;               // px NULL: a packed row's (gfx.c pack_t), from its row s0 and column sx0
} gfx_pic_t;
extern uint32_t (*gfx_gpu_pics)(uint8_t *fb, const gfx_pic_t *q, int n);
extern bool (*gfx_gpu_pics_end)(void);
extern uint32_t gfx_gpu_pics_done;          // pictures, since it was turned on
/// The GPU and the board's other engine with a moving list's pictures, a motion each in turn, till it is known which is quicker:
/// [0] the other's frames and their us in all, [1] the GPU's. done: gpu says who keeps them. All 0 begins again.
bool gfx_pics_padded(void);                 // pictures are made with the GPU's border
typedef struct { float us[2]; uint16_t n[2]; bool done, gpu; } gfx_race_t;
extern gfx_race_t gfx_race;
void gfx_race_frame(float us);              // a moving list's frame took the loop that long, all but waiting to begin
/// The moving frames come at every refresh: less of the next pictures in each (gfx_sprite_ahead).
void gfx_sprites_quick(bool on);
/// The rows above y1 of a moving frame are its screen's top bar and nothing of what scrolls: what is there stays as it is from one
/// such frame to the next. gfx_band, before the screen draws: pictures keep off them (false: draw the screen as ever). gfx_band_kept,
/// after it: they are as this key's were drawn already; else they are black now, and the caller draws them whole.
bool gfx_band(int y1);
bool gfx_band_kept(uint32_t key);
bool gfx_board_busy(void);               // pictures are with it: what it would be asked now comes after them all
void gfx_sprites_recheck(void);
/// What they lie on in place of black (a blind's colour, 0: black again), as the panel shows it (gfx_panel_rgb): the frame's
/// own ground there must be that colour too. gfx_live_now: the frame being drawn is one of a moving list's.
void gfx_sprites_on(uint32_t rgb);
bool gfx_sprites_backed(void);
uint32_t gfx_panel_rgb(uint32_t rgb);
bool gfx_live_now(void);
/// At most n of them drawn in one frame, for a caller with a quick way to draw the rest (0: as many as it needs).
void gfx_sprites_most(int n);
/// It moves too fast for what its pictures look like to matter: those drawn now may be drawn the quick way (gfx_sprites_hurried, in draw),
/// and are drawn well once it is slow or still.
void gfx_sprites_hurry(bool on);
bool gfx_sprites_hurried(void);
int gfx_sprites_kb(void);                // what they hold
/// A still screen's probe that also gets the next motion's pictures ready, a step or two a round, while memory is plenty.
/// gfx_sprites_due: something on the screen has some to make. gfx_ahead_ok: gfx_sprite_ahead may be asked in this pass.
void gfx_sprites_rest(bool on);
/// Both frames are the display's (a transition it shows): pictures are drawn in memory of their own, or not at all.
void gfx_sprites_away(bool on);
/// [y0, y1) of the frame is about to be drawn over in many small pieces: what lies there is in it first, all at once (gfx.c dir_under).
void gfx_under(int y0, int y1);
bool gfx_sprites_due(void);
bool gfx_ahead_ok(void);
/// Memory: down to what a still screen may hold; all of them, for an allocation that failed (false: none to give, or in use).
void gfx_sprites_spare(void);
bool gfx_sprites_give(void);
/// The frame rate of a board that sets its own (os.c): twice the base now, rounds in a row that say otherwise, slowed once.
typedef struct { bool fast, slowed; int n; } fig__pace_t;
double fig__frame_period(int hz, double work, double send, fig__pace_t *p);
/// A moving list's, by what its frames take of late (mine: this thread's share, whole: with the board's pictures waited for): one that runs
/// over is shown a refresh later and changes nothing.
typedef struct { double mine, whole; int n; bool fast; } fig__live_pace_t;
double fig__live_period(int hz, double mine, double whole, fig__live_pace_t *p);
bool gfx_blank(void);                    // nothing drawn in this pass yet: black
/// The whole frame again on the next gfx_end (after the screen woke).
void gfx_invalidate(void);
/// The panel's timing split and present-interval stats since the last call, to the log.
void gfx_log_stats(void);
void gfx_log_stats_quiet(void);   // the same, reset without logging
extern char gfx_speed[96];        // the last logged window with 20 frames or more, in a line (Settings › About on a board with board_diag)
void gfx_log_stats_now(void);     // even while a measuring window holds them
extern volatile bool gfx_stats_hold;
/// One row of RGB888 (column x, row y) to w panel pixels (RGB565, dithered, byte-swapped): the scan-out's conversion.
void gfx__conv_row(const uint8_t *src, uint16_t *out, int w, int x, int y);
extern volatile int gfx_conv_variant;
/// A pixel blended over what's there: c in 0…1, a its coverage (0…1), not premultiplied.
void gfx_blend(int x, int y, fig_color_t c, float a);
/// A premultiplied colour over what's there.
void gfx_over(int x, int y, float r, float g, float b, float a);
/// A row of coverage in one colour (rgb 0xRRGGBB): pixel x + i gets the colour at cov[i] / 255 × alpha / 256 (alpha
/// 0…256). Integer blending; clipped to the frame; doesn't mark what it draws (call gfx_touch). For text.c.
void gfx_cov_row(int x, int y, const uint8_t *cov, int n, uint32_t rgb, int alpha);
/// h rows of gfx_cov_row from one mask, its rows w apart (a text layer). A board may blend it whole: gfx_hw_cov.
void gfx_cov_rect(int x, int y, const uint8_t *cov, int w, int h, uint32_t rgb, int alpha);
/// A board's blend of a whole mask (NULL: none; the watch's Display Engine, boards/wp2/board.c): w × h px at px, FIG_W px
/// a row, under cov (w bytes a row) in rgb at alpha 1…256. true: done; false: nothing was drawn, the rows' loop does it.
/// Its pixels may differ from the loop's by a rounding step, so the host never has one outside its self-test.
extern bool (*gfx_hw_cov)(uint8_t *px, int w, int h, const uint8_t *cov, uint32_t rgb, int alpha);
/// A board's rectangle alpha blend (NULL: none; WP2 Display Engine de_acts): blends argb (0xAARRGGBB) over w × h px at px.
extern bool (*gfx_hw_blend)(uint8_t *px, int w, int h, uint32_t argb);
/// A board's RGB565 picture scaler/blender (NULL: none; WP2 Display Engine de_acts): scales sw × sh px from src
/// (spitch_px pixels a row) into dw × dh px at dst (RGB888, FIG_W * 3 bytes a row), plane alpha 1..255.
/// over_bg: blend over dst instead of black. base/ver identify the source image for cache-sync deduplication.
extern bool (*gfx_hw_img565)(uint8_t *dst, int dw, int dh, const uint16_t *src, int spitch_px, int sw, int sh, int alpha, bool over_bg, const void *base, uint32_t ver);
/// A board's whole frame at src (RGB888, FIG_W × FIG_H) into an RGB565 picture of dw × dh px (NULL: none, the CPU's loop).
extern bool (*gfx_hw_to565)(uint16_t *dst, int dw, int dh, const uint8_t *src);
/// Two still pictures a transition moves through gfx_hw_img565 (sys/nav.c): 0 the screen under, 1 the one on top. alloc: both,
/// as big as there is room for (false: no such board, or none). Drawing between begin (false: a probe, or the frame isn't
/// empty) and end(i) becomes picture i. blit: it scaled k about the middle, moved (tx, ty), at alpha a on black or `over` what
/// is drawn, inside a disc of radius r (0: whole), rows [y0, y1); false: refused, nothing drawn.
bool gfx_pics_alloc(void);
void gfx_pics_release(void);
void gfx_pics_swap(void);
bool gfx_pic_begin(void);
void gfx_pic_end(int i);
bool gfx_pic_blit(int i, float k, float tx, float ty, float a, bool over, float r, int y0, int y1);
void gfx_pics_sizes(int *under, int *top);
#define GFX_HW_COV_MIN 1024   // px: under it the call costs more than the loop (design/os/performance.md, the engine's blend)
/// gfx_cov_row's loop: n px at p under cov in rgb at alpha 0…256, no clip (boards/wp2: its console times the stock's
/// blitter against it).
void gfx__cov_px(uint8_t *p, const uint8_t *cov, int n, uint32_t rgb, int alpha);
// n pixels of premultiplied R G B A (4 bytes each) over the frame at (x, y), panel px, scaled by alpha (0…256); the same
// clips as gfx_cov_row (text's colour glyphs)
void gfx_rgba_row(int x, int y, const uint8_t *px, int n, int alpha);
/// Where the n opaque pixels (RGB) from x of row y go, for a picture that covers what is under it; NULL: not all of them may be
/// drawn (a clip, a probe): gfx_rgba_row. The caller calls gfx_touch, as for that.
/// This frame goes out without its dither (a screen that scrolls in colours the panel has: launcher.c): a third of its work.
void gfx_coarse(void);
uint8_t *gfx_solid_row(int x, int y, int n);
/// Rows outside [y0, y1) are skipped by gfx_cov_row (so text can be clipped to a scrolling window); (0, FIG_REF_H) resets.
/// Reference pixels (gfx_cov_clip_get gives back what was asked for).
void gfx_cov_clip(int y0, int y1);
/// The rows gfx_cov_row draws now.
void gfx_cov_clip_get(int *y0, int *y1);
/// Pixels [x0, x1) of row y multiplied by k / 256 (0…256; 0 clears them): a layer's fade or a dim, integers only,
/// black pixels untouched. Doesn't mark anything (it only changes what was drawn this frame).
void gfx_scale_row(int y, int x0, int x1, int k);
void gfx_scale_rect(int x0, int y0, int x1, int y1, int k);
// text (text.c; these are the old calls, on Google Sans Flex: text.h has the type roles)
// px here is the font's ascent-to-descent height (as stbtt_ScaleForPixelHeight had it), not its em.
typedef enum { FONT_SANS, FONT_SANS_BOLD, FONT_MONO } gfx_font;
/// Width of a string in pixels.
float gfx_text_width(gfx_font f, float px, const char *s);
/// A string with its left end at x and its baseline at y.
void gfx_text(gfx_font f, float px, float x, float y, const char *s, fig_color_t c, float a);
/// Text wrapped into lines no wider than w, centred on cx, from the top y; at most maxLines (the last ending in …).
/// Returns the lines drawn.
int gfx_text_box(gfx_font f, float px, float cx, float y, float w, int maxLines, float lineH, const char *s, fig_color_t c, float a);
/// A probe pass: drawing calls hash what they would draw and write nothing.
void gfx_probe_begin(void);
/// Ends it: true when the frame would be the one already on the panel.
bool gfx_probe_end(void);
bool gfx_probing(void);
/// Whether the next frame is worth probing (the last one drawn equalled the one before it, nothing invalidated).
bool gfx_probe_worth(void);
/// Waits until both frames have been sent (before the panel sleeps); false after ms.
bool gfx_wait_idle(int ms);
/// The frame loop skipped a frame (counted for the frame log).
void gfx_skip(void);
extern volatile int gfx_skipped;          // frames skipped since the frame log last read it
extern bool gfx_skip_off;                 // never skip (the host's full-render reference)
/// Adds values to the frame's hash (an entry point's arguments; floats as their bits).
void gfx_hash_f(int tag, const float *v, int n);
void gfx_hash_bytes(const void *p, size_t n);
/// Something was drawn that the hash can't describe: the frame counts as changed.
void gfx_hash_dirty(void);
/// A drawing call, for the frame's tiles: gfx_op gives the box it can touch at most (panel px; too big is only slower, too
/// small leaves stale pixels), then it hashes itself, then `if (gfx_op_skip()) return;`: true in a probe, or when the
/// frame clip leaves nothing of the box. What is hashed without a box counts as anywhere.
void gfx_op(float x0, float y0, float x1, float y1);
bool gfx_op_skip(void);
/// What's hashed next is a clip's new value (−1: no more): it counts for the calls drawn under it, not on its own.
enum { GFX_STATE_COV, GFX_STATE_CLIP, GFX_STATE_ROUND, GFX_STATE_ROWS, GFX_STATES };
void gfx_state(int which);
/// After a probe of a whole frame: the boxes (reference px, one a row of tiles) where it differs from the panel's; 0: the
/// same pixels (the frame is done), −1: can't tell, draw all of it. gfx_damage_commit: the frame drawn next is them.
#define GFX_DAMAGE_MAX 16
bool gfx_damage_worth(void);              // a probe now could tell
int gfx_damage(int r[GFX_DAMAGE_MAX][4]);
void gfx_damage_commit(void);
/// Before gfx_begin: the frame will be a retained one (a board that shows whole frames has it drawn over the last).
void gfx_retain_next(void);
/// The same for a frame that redraws only what turns round the glass's middle, outside the circle r, and the box (a face's
/// ring): gfx_begin clears just that, over the last frame. Only where gfx_ring_ok: a board that shows whole frames.
void gfx_ring_next(int r, const int box[4]);
bool gfx_ring_ok(void);
/// While on, drawing adds nothing to the hash (and gfx_hash_dirty does nothing): the caller hashed a token of its own
/// for it first (a still element that writes the frame itself, such as a face's hero that isn't animating). Off by default.
void gfx_hash_hold(bool on);
/// Clip every drawing call to [x0, x1) × [y0, y1) (reference pixels) until gfx_frame_clip_off or gfx_end (it doesn't
/// change the hash).
void gfx_frame_clip(int x0, int y0, int x1, int y1);
void gfx_frame_clip_off(void);
/// The clip off, and whatever a writer that doesn't clip (a bitmap blit) drew outside it cleared to black: a layer drawn
/// under a band of another (nav's screen under a sheet) leaves nothing where the other one draws.
void gfx_frame_clip_end_clean(void);
/// A layer as a picture: drawing between gfx_snap_begin (false: no memory, or a probe) and gfx_snap_end goes into a frame of
/// its own; gfx_snap_blit copies it onto the frame scaled k about the middle and moved (tx, ty), at alpha a (on black),
/// under a black disc (dcx, dcy, dr) of alpha da, inside the glass. tx, ty and the disc in reference pixels.
bool gfx_snap_begin(void);
void gfx_snap_end(void);
const uint8_t *gfx_snap_px(void);         // that frame's pixels, as gfx_rgb's (NULL: none)
/// The picture's frame back to the heap (a transition over); the next gfx_snap_begin makes it again.
void gfx_snap_release(void);
void gfx_snap_blit(float k, float tx, float ty, float a, float dcx, float dcy, float dr, float da);
/// The frame clip now, in reference pixels; false when there is none.
bool gfx_frame_clip_get(int *x0, int *y0, int *x1, int *y1);
/// This frame redrew only its frame clip: gfx_end sends just that and the panel keeps the rest (call it after drawing,
/// with the clip still on; the caller knows nothing outside it changed).
/// The frame clip now is one of this retained frame's regions; gfx_end sends each on its own (os.c, .moving_boxes).
void gfx_frame_region(void);
void gfx_retain(void);
/// Whether a retained frame may be drawn now: the panel's content is known, nothing invalidated it, no screenshot is
/// waiting for a whole frame, and this isn't the full-render reference (gfx_skip_off).
bool gfx_retain_ok(void);
/// Ends a probe (gfx_probe_begin) and gives its hash; *dirty when something drew that the hash can't describe. Unlike
/// gfx_probe_end it doesn't compare it with the panel's.
uint32_t gfx_probe_hash(bool *dirty);
/// The picture asked for (`shot`, `shot panel`, `burst get`) over the console as encoded rows (shot_codec.h), for
/// tools/board/capture.py. The frame loop calls it.
void gfx_dump(void);
/// Ask the next gfx_end to keep a copy of a whole frame for gfx_dump (the sender clears rows as it sends them). Retained
/// and skipped frames stop for that frame.
extern volatile bool gfx_want_snap;
/// `shot panel`: gfx_dump sends what went to the panel (`panel on` first), with no frame drawn for it.
extern volatile bool gfx_want_panel;
/// Rows of the last dump again.
void gfx_dump_rows(int y0, int y1);
