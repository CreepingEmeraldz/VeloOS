// The health apps' page: a list that says the reading first and then, as it is scrolled, the day by hour, its figures, the
// last week and what the numbers mean. An app fills the rows; how they look is here, the same in every app.
#pragma once
#include "figos.h"

#define FIG_HP_ROWS 14
typedef enum { FIG_HP_VIVID, FIG_HP_MOVE, FIG_HP_EXERCISE, FIG_HP_STAND, FIG_HP_PRIMARY } fig__hp_color_t;
typedef struct {
    uint8_t kind, n, color;
    int16_t lo[FIG_HEALTH_HOURS], hi[FIG_HEALTH_HOURS];      // a bar from lo to hi (0: none); lo 0 with a hi: from the bottom
    int16_t base, top, goal;                                 // the plot's scale, and a line across it (0: none)
    char title[28], cap[28];
    const char *note;                                        // (a literal)
    void (*custom)(const fig_xf_t *f, float a, float w, float h, float r);
    char a[4][14], b[4][18];                                 // figures and what each is; a table's labels and values
} fig__hp_row_t;
typedef struct fig__hp {
    fig_list_t L;
    int n;
    fig__hp_row_t row[FIG_HP_ROWS];
    /// Row 0, in its own coordinates (its width is the glass's: x as on the screen).
    void (*hero)(const fig_xf_t *f, float a, float h);
    int hero_h;
    fig_xf_t hf; float ha; bool hseen;                       // where row 0 stood in the last drawing (its moving part)
} fig__hp_t;

/// Rows from the start: the hero first. Between begin and end the rows are added; end lays them out (top: from the top).
void fig__hp_begin(fig__hp_t *p, void (*hero)(const fig_xf_t *f, float a, float h), int hero_h);
void fig__hp_end(fig__hp_t *p, float pad_top, bool top);
/// A button in the page, the screen's own act ("Measure"); its row number, for the tap.
int fig__hp_button(fig__hp_t *p, int icon, const char *label, bool tonal);
/// Today by hour: each hour's lowest to highest (lo NULL: from the bottom, a count).
int fig__hp_hours(fig__hp_t *p, const char *title, const char *cap, const int16_t *lo, const int16_t *hi, int base, int top, fig__hp_color_t c);
/// The last seven days, today last.
int fig__hp_week(fig__hp_t *p, const char *title, const char *cap, const int16_t *lo, const int16_t *hi, int base, int top, int goal, fig__hp_color_t c);
/// Two or three figures side by side ("58" "Lowest").
int fig__hp_figures(fig__hp_t *p, int n, const char *const a[], const char *const b[]);
/// Up to four lines, a label and its value, under a title.
int fig__hp_table(fig__hp_t *p, const char *title, int n, const char *const a[], const char *const b[]);
/// A card of the app's own, h px tall: draw fills it (its container too).
int fig__hp_custom(fig__hp_t *p, int h, void (*draw)(const fig_xf_t *f, float a, float w, float h, float r));
/// Words about the numbers.
int fig__hp_note(fig__hp_t *p, const char *text);

/// The screen's callbacks forward to these. hit: the row, −1 for none.
void fig__hp_draw(fig__hp_t *p, const fig_xf_t *f, float a);
int fig__hp_hit(fig__hp_t *p, float x, float y);
/// One row drawn by itself, for a list that has its own rows (Sleep's week); its height.
void fig__hp_row_draw(const fig__hp_row_t *r, const fig_xf_t *f, float a, float w, float h, float rad, bool pressed);
#define FIG_HP_WEEK_H 216
void fig__hp_week_fill(fig__hp_row_t *r, const char *title, const char *cap, const int16_t *lo, const int16_t *hi, int base, int top, int goal, fig__hp_color_t c);
/// "Health data is off", the whole glass.
void fig__hp_off(const fig_xf_t *f, float a, int icon);
