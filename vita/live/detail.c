/* publico= and lod= (detail.h). */
#include "detail.h"

#define ATTENDANCE 0x591BC4u           /* Home and away spectators 0-3 in match settings */
#define STADIUM_ATTENDANCE 0x51FF48u   /* Copy in the live stadium (0x1A34D0), read by 0x188AC0-0x189370 */
#define CROWD_GROUP 5u                 /* Crowd stadium part group (table 0x397020): 0x181AF0(5) */
#define LOD_CALM 25u                   /* Consecutive frames below 80 % of the threshold before removing lod= */
#define LOD_CAP 2u                     /* Deepest level lod= may add: levels 3 (13 bones) and 4 (5) bend legs and arms up close */
#define LOD_MARGIN 0x3D072B02u         /* 0.033: the picker's hysteresis before moving one level farther (0x1AAE90) */

static int publico = -1;
static unsigned lod_shift, lod_ms, lod_active, lod_calm, lod_toggle, lod_frames;
void detail_publico(u8 *ram, int n) {
    if (n < 0) return;
    publico = n > 3 ? 3 : n;
    ram[ATTENDANCE] = ram[ATTENDANCE + 1] = ram[STADIUM_ATTENDANCE] = ram[STADIUM_ATTENDANCE + 1] = (u8)publico;
}
int live_crowd(EE *c) { return publico == 0 && (u32)R(4) == CROWD_GROUP; }
void live_lod(unsigned shift, unsigned ms) { lod_shift = shift > 4 ? 4 : shift; lod_ms = ms; lod_active = !ms; lod_calm = 0; }
void live_lod_toggle(unsigned frames) { lod_toggle = frames; }
void live_lod_frame(u64 us) {
    if (lod_toggle) { lod_active = ++lod_frames / lod_toggle & 1; return; }   /* test only (LIVE_LOD_TOGGLE) */
    if (!lod_ms) return;
    if (us > lod_ms * 1000ull) lod_active = 1, lod_calm = 0;
    else if (lod_active && us * 5 < lod_ms * 4000ull) { if (++lod_calm >= LOD_CALM) lod_active = 0, lod_calm = 0; }
    else lod_calm = 0;
}
/* Distance thresholds at 0x397C20 (0,056 0,6 1,6 2,4 4,0): moving the table N entries earlier makes each
 * player N levels farther (simpler). Zeros precede the table: with N >= 2, nearest players stay at N - 1. */
u32 live_lod_bias(void) { return lod_active ? lod_shift * 4 : 0; }
/* At 0x1AAED8, after the picker stored its level in obj+442 with the shifted table (R6) and before it compares it with the old
 * one (R4) to switch meshes: a level past LOD_CAP stays only where the game's own table, with its hysteresis, would pick it. */
void live_lod_cap(EE *c) {
    u32 obj = (u32)R(16), level = c->ram[(obj + 442) & 0x1FFFFFFu], bias = live_lod_bias();
    if (!bias || level <= LOD_CAP || c->ram[(obj + 443) & 0x1FFFFFFu]) return;   /* off, shallow, or a forced level (0x1AAE18) */
    u32 table = (u32)R(6) + bias, old = (u32)R(4), natural = 0;
    float d = c->f[20];
    for (u32 k = level; k > 0; k--) {          /* level never exceeds the game's maximum; the same loop as 0x1AAE64 */
        float t;
        memcpy(&t, c->ram + ((table + k * 4) & 0x1FFFFFFu), 4);
        if (!(t < d)) continue;
        natural = !(d < ee_add(ee_float(LOD_MARGIN), t)) || old != k - 1 ? k : old;
        break;
    }
    c->ram[(obj + 442) & 0x1FFFFFFu] = (u8)(natural > LOD_CAP ? natural : LOD_CAP);
}

/* Pose gate (0x27AB50) reads last frame's visibility (node+3, set by 0x1A6B10): a model entering the view, mostly at a replay
 * camera cut, would be drawn once with the pose it had when last visible. Each of the loop's 23 iterations ends either at a
 * gate that skips the pose or at 0x27AD50 after posing; live_pose records which, live_stale reads it at drawing. Each
 * iteration runs on one core (split.c), so the slots need no lock. live_pose_frame (0x153E20, first step of every frame)
 * forgets the record, so frames without the loop (menus, edit mode) hide nothing. */
static struct { u32 node, posed; } pose[24];
int live_stale_off;                    /* measurement only (build/rep2/inst): draw stale poses as the game does */
void live_pose_frame(void) { memset(pose, 0, sizeof pose); }
void live_pose(u32 iteration, u32 node, u32 posed) { if (iteration < 24) pose[iteration].node = node, pose[iteration].posed = posed; }
int live_stale(EE *c, u32 model) {
    for (int i = 0; i < 24 && !live_stale_off; i++) {
        u32 node = pose[i].node, m;
        if (!node) continue;
        memcpy(&m, c->ram + ((node + 16) & 0x1FFFFFFu), 4);
        if (m + 0x50 == model) return !pose[i].posed;
    }
    return 0;
}
