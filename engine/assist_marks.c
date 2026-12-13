//
// assist_marks.c -- doom-assist's "where have I been / what's hidden here"
// overlays, drawn into the 3D view:
//
//   - Footprints: a trail stamped on the floor as the player walks. Each
//     print disappears PRINT_LIFETIME seconds after it was last stepped on.
//   - Door marks: a gold outline around every door that has never opened.
//   - Secret marks: a green outline on a hidden wall you open by using it,
//     a blue outline on a switch or wall elsewhere that opens a secret,
//     and a blue line on the floor where walking across does the same.
//
// Each is toggled from the Map pane in web/shell.html. Recording runs
// whether or not they're shown, so turning one on mid-level shows the
// whole history. Cleared on each new level and on loading a saved game
// (assist_marks_level_loaded, from P_SetupLevel) -- none of it is saved.
//
// This file also works out, once per level, which lines open which secret
// (see find_direct_triggers), which the sidebar map uses too (assist.c).
//
// The hooks: P_SetupLevel, P_Ticker, R_RenderSegLoop (wall outlines) and
// R_MapPlane (floor).

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <emscripten.h>

#include "doomdef.h"
#include "doomstat.h"
#include "m_fixed.h"
#include "p_local.h"    // bmaporgx/y, bmapwidth/height
#include "r_state.h"    // lines[], sectors[], viewheight
#include "w_wad.h"
#include "z_zone.h"
#include "assist_marks.h"

// Owned by r_draw.c: where view pixel (x, y) lives in the screen buffer.
extern byte *ylookup[];
extern int columnofs[];
extern int detailshift; // r_main.c

#define PRINT_UNITS     2       // map units per floor texel
#define STRIDE          48      // map units between prints
#define FOOT_OFFSET     11      // map units left/right of center

#define PRINT_LIFETIME  60      // seconds of game time a print stays

#define MARK_HIDDEN     1       // line_kind: use this wall to open it
#define MARK_TRIGGER    2       // line_kind: opens a secret from elsewhere

#define MAXSECRETS      64
#define SEARCH_DEPTH    3       // see infer_triggers

static int show_footprints, show_doormarks, show_secretmarks;

// Both floor_w * floor_h texels.
static unsigned short *print_time;  // when a print covered it (now_stamp), or 0
static byte *trip_bits;             // 1 where a walk-over trigger line runs
static int floor_w, floor_h;
static byte *door_closed;       // per sector: a door that has never opened
static byte *line_secret;       // per line: secret number it opens, or 0
static byte *line_kind;         // per line: MARK_HIDDEN / MARK_TRIGGER
static int *line_len;           // per line, map units
static int num_marked_lines, num_marked_sectors;
static int secret_sector[MAXSECRETS];
static int num_secrets;
static int secrets_left = -1;   // to notice when trip lines need redrawing

static double last_x, last_y;
static int have_last;
static int foot = 1;

static byte color_print, color_door, color_hidden, color_trigger;

EMSCRIPTEN_KEEPALIVE int assist_set_footprints(int on) { show_footprints = on; return 1; }
EMSCRIPTEN_KEEPALIVE int assist_set_doormarks(int on) { show_doormarks = on; return 1; }
EMSCRIPTEN_KEEPALIVE int assist_set_secretmarks(int on) { show_secretmarks = on; return 1; }

static byte nearest_color(const byte *pal, int r, int g, int b)
{
    int i, best = 0, best_dist = 1 << 30;
    for (i = 0; i < 256; i++)
    {
        int dr = pal[i * 3] - r, dg = pal[i * 3 + 1] - g, db = pal[i * 3 + 2] - b;
        int dist = dr * dr + dg * dg + db * db;
        if (dist < best_dist)
        {
            best_dist = dist;
            best = i;
        }
    }
    return best;
}

// Line specials that open or move something when used (switches, manual
// doors) as opposed to walked across.
static int is_walk_special(int s)
{
    static const short walk[] = {
        2,3,4,5,6,8,10,12,13,16,17,19,22,25,30,35,36,37,38,39,40,44,52,53,54,
        56,57,58,59,72,73,74,75,76,77,79,80,81,82,83,84,86,87,88,89,90,91,92,
        93,94,95,96,97,98,100,104,105,106,107,108,109,110,119,120,121,124,125,
        126,128,129,130,141
    };
    size_t i;
    for (i = 0; i < sizeof(walk) / sizeof(walk[0]); i++)
        if (walk[i] == s)
            return 1;
    return 0;
}

static int is_manual_door(int s)
{
    return s == 1 || (s >= 26 && s <= 28) || (s >= 31 && s <= 34)
        || s == 117 || s == 118;
}

static void mark_line(int i, int secret, int kind)
{
    if (!line_secret[i])
    {
        line_secret[i] = secret;
        line_kind[i] = kind;
    }
}

static int borders(const line_t *ld, const sector_t *sec)
{
    return ld->frontsector == sec || ld->backsector == sec;
}

static int sectors_adjacent(const sector_t *a, const sector_t *b)
{
    int i;
    for (i = 0; i < a->linecount; i++)
        if (borders(a->lines[i], b))
            return 1;
    return 0;
}

// Marks every line that opens `sec`: a tagged switch or trip line, or the
// manual door that is `sec` itself. Returns how many it found.
static int mark_gates(const sector_t *sec, int secret)
{
    int i, found = 0;
    for (i = 0; i < numlines; i++)
    {
        line_t *ld = &lines[i];
        if (!ld->special)
            continue;
        if ((sec->tag && ld->tag == sec->tag)
            || (is_manual_door(ld->special) && ld->backsector == sec))
        {
            mark_line(i, secret, MARK_TRIGGER);
            found++;
        }
    }
    return found;
}

// Which lines open secret number `secret`, whose area is `sec`. Every
// secret gets this direct search before any gets the inferred one below,
// so a guess about one can't claim another's real trigger:
//
//   1. Any special line tagged to the secret sector, from anywhere.
//   2. A line on its own boundary that is a manual door, or whose tag
//      moves a neighboring sector (the wall or door in front of it). A
//      boundary line tagged to something unrelated doesn't count.
static int find_direct_triggers(sector_t *sec, int secret)
{
    int i, j, found = 0;

    for (i = 0; i < numlines; i++)
    {
        line_t *ld = &lines[i];
        int here = borders(ld, sec);
        int opens = 0;

        if (!ld->special)
            continue;
        if (sec->tag && ld->tag == sec->tag)
            opens = 1;
        else if (here && is_manual_door(ld->special))
            opens = 1;
        else if (here && ld->tag)
            for (j = 0; j < numsectors && !opens; j++)
                opens = sectors[j].tag == ld->tag
                        && sectors_adjacent(sec, &sectors[j]);
        if (opens)
        {
            mark_line(i, secret, here && !is_walk_special(ld->special)
                                 ? MARK_HIDDEN : MARK_TRIGGER);
            found++;
        }
    }
    return found;
}

// For a secret with no direct trigger: look outward through up to
// SEARCH_DEPTH sectors for the nearest door, lift or moving wall and take
// its triggers. This is an inference about the route, not a certainty. A
// secret with nothing gated nearby needs no trigger.
static void infer_triggers(sector_t *sec, int secret)
{
    int i, j, depth, found = 0;
    byte *seen;

    seen = calloc(numsectors, 1);       // 0 = unseen, else depth + 1
    seen[sec - sectors] = 1;
    for (depth = 1; depth <= SEARCH_DEPTH && !found; depth++)
    {
        for (i = 0; i < numsectors; i++)
        {
            if (seen[i] != depth)
                continue;
            for (j = 0; j < sectors[i].linecount; j++)
            {
                line_t *ld = sectors[i].lines[j];
                sector_t *other = ld->frontsector == &sectors[i]
                                  ? ld->backsector : ld->frontsector;
                if (!other || seen[other - sectors])
                    continue;
                seen[other - sectors] = depth + 1;
                found += mark_gates(other, secret);
            }
        }
    }
    free(seen);
}

// A sector that starts closed and that something can open.
static int is_door_sector(const sector_t *sec)
{
    int i;
    if (sec->ceilingheight != sec->floorheight)
        return 0;
    for (i = 0; i < numlines; i++)
    {
        line_t *ld = &lines[i];
        if (!ld->special)
            continue;
        if ((sec->tag && ld->tag == sec->tag)
            || (is_manual_door(ld->special) && ld->backsector == sec))
            return 1;
    }
    return 0;
}

void assist_marks_level_loaded(void)
{
    int i;
    byte *pal;
    byte direct[MAXSECRETS];

    free(print_time);
    free(trip_bits);
    free(door_closed);
    free(line_secret);
    free(line_kind);
    free(line_len);

    floor_w = bmapwidth * MAPBLOCKUNITS / PRINT_UNITS;
    floor_h = bmapheight * MAPBLOCKUNITS / PRINT_UNITS;
    print_time = calloc(floor_w * floor_h, sizeof(*print_time));
    trip_bits = calloc(floor_w, floor_h);
    door_closed = calloc(numsectors, 1);
    line_secret = calloc(numlines, 1);
    line_kind = calloc(numlines, 1);
    line_len = calloc(numlines, sizeof(*line_len));
    num_marked_lines = numlines;
    num_marked_sectors = numsectors;
    num_secrets = 0;
    secrets_left = -1;
    have_last = 0;

    for (i = 0; i < numlines; i++)
    {
        double dx = lines[i].dx >> FRACBITS, dy = lines[i].dy >> FRACBITS;
        line_len[i] = (int) sqrt(dx * dx + dy * dy);
    }

    for (i = 0; i < numsectors; i++)
        door_closed[i] = is_door_sector(&sectors[i]);

    for (i = 0; i < numsectors && num_secrets < MAXSECRETS; i++)
    {
        if (sectors[i].special != 9)
            continue;
        secret_sector[num_secrets++] = i;
        direct[num_secrets - 1] =
            find_direct_triggers(&sectors[i], num_secrets) != 0;
    }
    for (i = 0; i < num_secrets; i++)
        if (!direct[i])
            infer_triggers(&sectors[secret_sector[i]], i + 1);

    pal = W_CacheLumpName("PLAYPAL", PU_STATIC);
    color_print = nearest_color(pal, 200, 160, 100);
    color_door = nearest_color(pal, 255, 200, 0);
    color_hidden = nearest_color(pal, 40, 255, 40);
    color_trigger = nearest_color(pal, 60, 90, 255);
    W_ReleaseLumpName("PLAYPAL");
}

// The secret number a line or sector belongs to, while still worth showing:
// 0 once that secret has been found (the engine clears sector special 9) or
// a one-shot trigger has been used up (it clears the line special).
int assist_secret_of_line(int i)
{
    int n;
    if (i < 0 || i >= num_marked_lines || !(n = line_secret[i]))
        return 0;
    if (!lines[i].special || sectors[secret_sector[n - 1]].special != 9)
        return 0;
    return n;
}

int assist_secret_of_sector(int sector)
{
    int i;
    for (i = 0; i < num_secrets; i++)
        if (secret_sector[i] == sector)
            return i + 1;
    return 0;
}

// The floor texel under a map position, or -1 off the map.
static int floor_index(double x, double y)
{
    int tx = (int) (x - (bmaporgx >> FRACBITS)) / PRINT_UNITS;
    int ty = (int) (y - (bmaporgy >> FRACBITS)) / PRINT_UNITS;
    if (tx < 0 || ty < 0 || tx >= floor_w || ty >= floor_h)
        return -1;
    return ty * floor_w + tx;
}

// Seconds of level time, starting at 1 so that 0 can mean "no print".
// leveltime stands still while the game is paused or in a menu, so prints
// don't age then.
static int now_stamp(void)
{
    return leveltime / TICRATE + 1;
}

// One boot print: a sole and a smaller heel, pointing along (dx, dy).
static void stamp_print(double cx, double cy, double dx, double dy)
{
    double rx, ry;
    int i, now = now_stamp();
    for (ry = -16; ry <= 16; ry += 1)
    {
        for (rx = -16; rx <= 16; rx += 1)
        {
            double along = rx * dx + ry * dy;
            double across = ry * dx - rx * dy;
            double sa = (along - 3) / 8, sw = across / 5.5;
            double ha = (along + 9) / 4, hw = across / 4.5;
            if ((sa * sa + sw * sw <= 1 || ha * ha + hw * hw <= 1)
                && (i = floor_index(cx + rx, cy + ry)) >= 0)
                print_time[i] = now;
        }
    }
}

// Redraws every still-useful walk-over trigger on the floor.
static void stamp_trip_lines(void)
{
    int i, f;

    memset(trip_bits, 0, floor_w * floor_h);

    for (i = 0; i < num_marked_lines; i++)
    {
        line_t *ld = &lines[i];
        double x, y, dx, dy, t, w;
        if (!assist_secret_of_line(i) || !is_walk_special(ld->special)
            || !line_len[i])
            continue;
        x = ld->v1->x >> FRACBITS;
        y = ld->v1->y >> FRACBITS;
        dx = (double) (ld->dx >> FRACBITS) / line_len[i];
        dy = (double) (ld->dy >> FRACBITS) / line_len[i];
        for (t = 0; t <= line_len[i]; t += 1)
            for (w = -4; w <= 4; w += 1)
                if ((f = floor_index(x + dx * t - dy * w,
                                     y + dy * t + dx * w)) >= 0)
                    trip_bits[f] = 1;
    }
}

void assist_marks_tick(void)
{
    mobj_t *mo = players[consoleplayer].mo;
    int i, left = 0;
    double x, y, dx, dy, dist;

    if (!print_time)
        return;

    for (i = 0; i < num_marked_sectors; i++)
        if (door_closed[i] && sectors[i].ceilingheight > sectors[i].floorheight)
            door_closed[i] = 0;

    for (i = 0; i < num_secrets; i++)
        left += sectors[secret_sector[i]].special == 9;
    if (left != secrets_left)
    {
        secrets_left = left;
        stamp_trip_lines();
    }

    if (demoplayback || !mo)
        return;
    x = mo->x >> FRACBITS;
    y = mo->y >> FRACBITS;
    dx = x - last_x;
    dy = y - last_y;
    dist = sqrt(dx * dx + dy * dy);
    if (!have_last || dist > 200)       // level start or teleport
    {
        last_x = x;
        last_y = y;
        have_last = 1;
        return;
    }
    if (dist < STRIDE)
        return;
    dx /= dist;
    dy /= dist;
    foot = -foot;
    stamp_print(x - dy * FOOT_OFFSET * foot, y + dx * FOOT_OFFSET * foot, dx, dy);
    last_x = x;
    last_y = y;
}

static void put_pixel(int x, int y, byte color)
{
    byte *dest = ylookup[y] + columnofs[x << detailshift];
    *dest = color;
    if (detailshift)
        ylookup[y][columnofs[(x << 1) + 1]] = color;
}

// One screen column of one wall tier. top/bottom are the tier's true edges
// (which may be off screen or hidden); clip_top/clip_bottom are what was
// actually drawn. u is the distance along the line from its start, and
// scale the pixels per map unit (16.16) at this column.
void assist_marks_column(const line_t *ld, const sector_t *back, int tier,
                         int x, int top, int bottom,
                         int clip_top, int clip_bottom, int u, fixed_t scale)
{
    int i = ld - lines;
    int side, thick, edge, y;
    byte color;

    if (i < 0 || i >= num_marked_lines)
        return;

    if (show_secretmarks && assist_secret_of_line(i))
        color = line_kind[i] == MARK_HIDDEN ? color_hidden : color_trigger;
    else if (show_secretmarks && (ld->flags & ML_SECRET) && back
             && door_closed[back - sectors])
        color = color_hidden;   // a disguised door, secret sector or not
    else if (show_doormarks && tier == ASSIST_TIER_TOP && back
             && !(ld->flags & ML_SECRET) && door_closed[back - sectors])
        color = color_door;
    else
        return;

    // At least 3 map units, and never thinner than a pixel or so far away.
    edge = scale > 0 ? (FRACUNIT * 3 / 2) / scale : 3;
    if (edge < 3)
        edge = 3;
    thick = (scale * 2) >> FRACBITS;
    if (thick < 1)
        thick = 1;
    side = u < edge || u >= line_len[i] - edge;

    if (clip_top < 0)
        clip_top = 0;
    if (clip_bottom >= viewheight)
        clip_bottom = viewheight - 1;
    for (y = clip_top; y <= clip_bottom; y++)
        if (side || y < top + thick || y > bottom - thick)
            put_pixel(x, y, color);
}

// Recolors a just-drawn floor span wherever a footprint or trip line lies.
// xfrac/yfrac are the span's world position (yfrac negated, as the flat
// texture mapper wants it).
void assist_marks_span(int y, int x1, int x2,
                       fixed_t xfrac, fixed_t yfrac,
                       fixed_t xstep, fixed_t ystep)
{
    int x, now = now_stamp();

    if (!(show_footprints || show_secretmarks) || !print_time
        || y <= viewheight / 2)     // ceilings
        return;

    for (x = x1; x <= x2; x++, xfrac += xstep, yfrac += ystep)
    {
        int tx = ((xfrac - bmaporgx) >> FRACBITS) / PRINT_UNITS;
        int ty = ((-yfrac - bmaporgy) >> FRACBITS) / PRINT_UNITS;
        int i;
        if (tx < 0 || ty < 0 || tx >= floor_w || ty >= floor_h)
            continue;
        i = ty * floor_w + tx;
        if (show_secretmarks && trip_bits[i])
            put_pixel(x, y, color_trigger);
        else if (show_footprints && print_time[i]
                 && now - print_time[i] < PRINT_LIFETIME)
            put_pixel(x, y, color_print);
    }
}
