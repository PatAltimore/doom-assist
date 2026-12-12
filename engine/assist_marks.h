// Footprint, unopened-door and secret overlays -- see assist_marks.c.
#ifndef ASSIST_MARKS_H
#define ASSIST_MARKS_H

#include "m_fixed.h"
#include "r_defs.h"

#define ASSIST_TIER_MID     0
#define ASSIST_TIER_TOP     1
#define ASSIST_TIER_BOTTOM  2

void assist_marks_level_loaded(void);
void assist_marks_tick(void);
int assist_secret_of_line(int line);
int assist_secret_of_sector(int sector);
void assist_marks_column(const line_t *ld, const sector_t *back, int tier,
                         int x, int top, int bottom,
                         int clip_top, int clip_bottom, int u, fixed_t scale);
void assist_marks_span(int y, int x1, int x2,
                       fixed_t xfrac, fixed_t yfrac,
                       fixed_t xstep, fixed_t ystep);

#endif
