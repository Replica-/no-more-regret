/* The port's follow camera. See follow.h. */
#include "follow.h"
#include "gamestate.h"
#include "camera.h"
#include "crusys.h"
#include "enhancements.h"
#include "itemcach.h"
#include "itemdata.h"
#include "itemutil.h"
#include "pointer.h"
#include "screen.h"
#include "systimer.h"
#include "viewport.h"
#include "world.h"

#include <cstdint>

namespace {

using i32 = std::int32_t;
using i64 = std::int64_t;

/* Fixed point: the view's place and speed in 256ths of a pixel (the
 * scroll's, on the 640x480 screen), the eases' fractions in 65536ths. */
constexpr i32 FP = 256;
constexpr i64 ONE = 65536;
/* The ticks (60 Hz) of a stride, over which his pace and his offset are
 * taken; the ticks he stands still before he is taken for standing. */
constexpr int STRIDE = 32;
constexpr int STILL = 8;
/* Still this many ticks, the view's speed eases to none (he may be
 * stopping; walking on, it picks up again). */
constexpr int SLOWING = 3;
/* Standing, each tick's part of the speed taken off. */
constexpr i64 BRAKE = 32768;
/* Each tick's part of the way, as open-ultima8's eases (1 - e^(-tick/t)):
 * the speed to his pace speeding up (t 0.12 s) and slowing or turned about
 * (0.05 s); the offset over the stride put right (0.5 s). Standing, the
 * speed aims at the way left over 6 ticks (0.1 s). */
constexpr i64 PACE_UP = 8500;
constexpr i64 PACE_DOWN = 18580;
constexpr i64 PUT_RIGHT = 2150;
constexpr i32 CATCH_UP = 6;
/* Off by more than this (pixels): taken at once. Within this (256ths):
 * there. */
constexpr i32 SNAP = 240;
/* Standing within this of the middle (pixels), he is left there: the view
 * stops; further, it eases onto him. */
constexpr i32 SETTLE = 96;
constexpr i32 THERE = FP / 4;
/* Ticks gone by that are stepped; more (a pause) count as these. */
constexpr u32 MOST_STEPS = 4;
/* With the native resolution, the world drawn this far round the frame
 * shown (screen.h's screenSetViewMargin), and the camera moved only once
 * the view is this far off it, the window showing the frame shifted by the
 * rest: the world drawn again in full only every few ticks, the view's
 * glide the window's at each frame (pixels). */
constexpr u16 MARGIN = 24;
constexpr i16 STEP = 16;

/* The view's place (the scroll it wants), its speed a tick, his scroll
 * (where the view would put him in the middle) and the offsets over the
 * last stride, the ticks he has stood, and what the last tick saw: the
 * timer, the scroll left, where he stood. */
struct Follow {
    u8 known;
    u8 paused;
    u16 item;
    u32 tick;
    i16 scrollX;
    i16 scrollY;
    u16 x;
    u16 y;
    u8 z;
    i32 atX;
    i32 atY;
    i32 velX;
    i32 velY;
    i32 lastX;
    i32 lastY;
    i32 seenX[STRIDE];
    i32 seenY[STRIDE];
    i32 offX[STRIDE];
    i32 offY[STRIDE];
    u8 head;
    u8 count;
    u8 still;
    /* The scroll the camera is to take when it next draws. */
    u8 pending;
    i16 pendingX;
    i16 pendingY;
};
Follow &follow = gameGlobal<Follow>();

i32 magnitude(i32 value)
{
    return value < 0 ? -value : value;
}

/* part (65536ths) of value. */
i32 partOf(i32 value, i64 part)
{
    return static_cast<i32>((static_cast<i64>(value) * part) / ONE);
}

/* How fast a speed eases to to: speeding up the slow way; slowing, or
 * turned against the way it goes, the quick way. */
i64 ease(i32 vx, i32 vy, i32 toX, i32 toY)
{
    const i64 from = (static_cast<i64>(vx) * vx) + (static_cast<i64>(vy) * vy);
    const i64 to = (static_cast<i64>(toX) * toX) + (static_cast<i64>(toY) * toY);
    const i64 along = (static_cast<i64>(vx) * toX) + (static_cast<i64>(vy) * toY);
    return to >= from && along >= 0 ? PACE_UP : PACE_DOWN;
}

void restart(i32 atX, i32 atY)
{
    follow.atX = atX;
    follow.atY = atY;
    follow.velX = 0;
    follow.velY = 0;
    follow.count = 0;
    follow.head = 0;
    follow.still = 0;
}

/* A tick of the view after his scroll toX,toY (256ths). */
void step(i32 toX, i32 toY)
{
    i32 offX = toX - follow.atX;
    i32 offY = toY - follow.atY;
    if (magnitude(offX) > SNAP * FP || magnitude(offY) > SNAP * FP) {
        restart(toX, toY);
        follow.lastX = toX;
        follow.lastY = toY;
        return;
    }
    if (toX == follow.lastX && toY == follow.lastY) {
        if (follow.still < 255U) {
            follow.still++;
        }
    } else {
        follow.still = 0;
    }
    follow.lastX = toX;
    follow.lastY = toY;
    if (follow.still >= STILL && magnitude(offX) <= SETTLE * FP && magnitude(offY) <= SETTLE * FP) {
        /* Standing near the middle: the view slows to a stop where it is
         * and stays there until he moves again (not put on him). */
        follow.count = 0;
        follow.velX -= partOf(follow.velX, BRAKE);
        follow.velY -= partOf(follow.velY, BRAKE);
        if (magnitude(follow.velX) < FP / 16 && magnitude(follow.velY) < FP / 16) {
            follow.velX = 0;
            follow.velY = 0;
        }
        follow.atX += follow.velX;
        follow.atY += follow.velY;
        return;
    }
    if (follow.still >= STILL) {
        /* Standing far from it: eased onto him, and stopped there, never
         * past him. */
        follow.count = 0;
        const i32 wantX = offX / CATCH_UP;
        const i32 wantY = offY / CATCH_UP;
        const i64 k = ease(follow.velX, follow.velY, wantX, wantY);
        follow.velX += partOf(wantX - follow.velX, k);
        follow.velY += partOf(wantY - follow.velY, k);
        follow.atX += follow.velX;
        follow.atY += follow.velY;
        const i32 afterX = toX - follow.atX;
        const i32 afterY = toY - follow.atY;
        const i64 across = (static_cast<i64>(offX) * afterX) + (static_cast<i64>(offY) * afterY);
        if (across < 0 || (magnitude(afterX) <= THERE && magnitude(afterY) <= THERE)) {
            follow.atX = toX;
            follow.atY = toY;
            follow.velX = 0;
            follow.velY = 0;
        }
        return;
    }
    /* Moving: his pace over the stride seen so far (the oldest and the
     * newest of it), the speed eased to it. */
    const int newest = follow.head;
    follow.seenX[newest] = toX;
    follow.seenY[newest] = toY;
    follow.head = static_cast<u8>((follow.head + 1) % STRIDE);
    if (follow.count < STRIDE) {
        follow.count++;
    }
    const int oldest = (newest + STRIDE - (follow.count - 1)) % STRIDE;
    i32 paceX = 0;
    i32 paceY = 0;
    if (follow.count > 1 && follow.still < SLOWING) {
        paceX = (toX - follow.seenX[oldest]) / (follow.count - 1);
        paceY = (toY - follow.seenY[oldest]) / (follow.count - 1);
    }
    const i64 k = ease(follow.velX, follow.velY, paceX, paceY);
    follow.velX += partOf(paceX - follow.velX, k);
    follow.velY += partOf(paceY - follow.velY, k);
    follow.atX += follow.velX;
    follow.atY += follow.velY;
    /* Put right by how far he has been from it over the stride. */
    follow.offX[newest] = toX - follow.atX;
    follow.offY[newest] = toY - follow.atY;
    i64 sumX = 0;
    i64 sumY = 0;
    for (int i = 0; i < follow.count; i++) {
        const int at = (oldest + i) % STRIDE;
        sumX += follow.offX[at];
        sumY += follow.offY[at];
    }
    follow.atX += partOf(static_cast<i32>(sumX / follow.count), PUT_RIGHT);
    follow.atY += partOf(static_cast<i32>(sumY / follow.count), PUT_RIGHT);
}

/* The camera's map point (at height 0) whose scroll is x,y (camera.cpp's
 * cameraMoved), the nearest when none is exactly. */
void scrollTo(i16 x, i16 y)
{
    const i32 a = x + 320;
    const i32 b = y + 300;
    const i32 baseX = a + (2 * b);
    const i32 baseY = (2 * b) - a;
    i32 bestX = baseX;
    i32 bestY = baseY;
    i32 best = 0x7fffffff;
    for (i32 dx = -3; dx <= 3; dx++) {
        for (i32 dy = -3; dy <= 3; dy++) {
            const i32 mx = baseX + dx;
            const i32 my = baseY + dy;
            if (mx < 0 || my < 0 || mx > 0xffff || my > 0xffff) {
                continue;
            }
            const i32 sx = (mx >> 1) - (my >> 1) - 320;
            const i32 sy = (mx >> 2) + (my >> 2) - 300;
            const i32 miss = magnitude(sx - x) + magnitude(sy - y);
            if (miss < best) {
                best = miss;
                bestX = mx;
                bestY = my;
            }
        }
    }
    moveCamera(static_cast<u16>(bestX), static_cast<u16>(bestY), 0, 0);
}

}

namespace {
/* The window shows the frame shifted: the margin there, the view following
 * him over the world played. */
bool shiftNow()
{
    return followCameraSetting() && worldActive != 0U && worldFrozen == 0U && follow.known != 0U &&
           follow.paused == 0U && screenViewMargin() == MARGIN;
}
}

bool followCameraOn()
{
    return followCameraSetting();
}

void followTick()
{
    if (!followCameraSetting() || worldActive == 0U || followedItem == 0U || gameCamera == nullptr ||
        static_cast<ui16>(itemMap[followedItem]) != currentMap) {
        follow.known = 0;
        return;
    }
    const u16 id = followedItem;
    const u16 x = itemX[id];
    const u16 y = itemY[id];
    const u8 z = itemZ[id];
    const u32 now = systemTimer->ticks;
    const bool moved = x != follow.x || y != follow.y || z != follow.z;
    if (follow.known == 0U || follow.item != id) {
        follow.known = 1;
        follow.paused = 0;
        follow.item = id;
        follow.tick = now;
        restart(scrollX * FP, scrollY * FP);
    } else if (scrollX != follow.scrollX || scrollY != follow.scrollY) {
        /* Something else moved the camera: left there until he moves. */
        follow.paused = 1;
    }
    if (follow.paused != 0U && moved) {
        follow.paused = 0;
        restart(scrollX * FP, scrollY * FP);
    }
    follow.x = x;
    follow.y = y;
    follow.z = z;
    u32 steps = now - follow.tick;
    follow.tick = now;
    /* A screen over the world (the options, a message): the camera put
     * where the view is, so that the screen drawn on the picture is not
     * shifted. */
    if (worldFrozen != 0U) {
        const i16 wantX = static_cast<i16>((follow.atX + (FP / 2)) >> 8);
        const i16 wantY = static_cast<i16>((follow.atY + (FP / 2)) >> 8);
        if (wantX != scrollX || wantY != scrollY) {
            scrollTo(wantX, wantY);
        }
        restart(scrollX * FP, scrollY * FP);
        steps = 0;
    }
    if (follow.paused == 0U && steps != 0U) {
        if (steps > MOST_STEPS) {
            steps = MOST_STEPS;
        }
        /* His scroll: the one that puts him where the original's own
         * centring does (itemcach.cpp's middle edge). */
        i16 screenX;
        i16 screenY;
        mapToScreen(x, y, &screenX, &screenY);
        screenY = static_cast<i16>(screenY - z);
        const i32 toX = (scrollX + screenX - (screenViewport->width() / 2)) * FP;
        const i32 toY = (scrollY + screenY - (screenViewport->height() / 2 + 40)) * FP;
        for (u32 i = 0; i < steps; i++) {
            step(toX, toY);
        }
        /* The whole pixels of it (rounded): the camera there at once
         * without the margin; with it, only once the view is a step off,
         * the window showing the frame shifted by the rest. */
        const i16 wantX = static_cast<i16>((follow.atX + (FP / 2)) >> 8);
        const i16 wantY = static_cast<i16>((follow.atY + (FP / 2)) >> 8);
        const bool shifting = screenViewMargin() == MARGIN;
        const bool far = magnitude(wantX - scrollX) >= STEP || magnitude(wantY - scrollY) >= STEP;
        if ((wantX != scrollX || wantY != scrollY) && (!shifting || far)) {
            /* Moved when the camera next draws (followBeforeDraw), so that
             * the frame, the overlay and the shift are of the same scroll. */
            follow.pending = 1;
            follow.pendingX = wantX;
            follow.pendingY = wantY;
        }
    }
    follow.scrollX = scrollX;
    follow.scrollY = scrollY;
}

void followBeforeDraw()
{
    if (follow.pending == 0U) {
        return;
    }
    follow.pending = 0;
    if (!followCameraSetting() || worldActive == 0U || follow.known == 0U || follow.paused != 0U ||
        scrollX != follow.scrollX || scrollY != follow.scrollY) {
        return;
    }
    scrollTo(follow.pendingX, follow.pendingY);
    follow.scrollX = scrollX;
    follow.scrollY = scrollY;
}

i16 followShiftX()
{
    return static_cast<i16>(shiftNow() ? (follow.atX - (scrollX * FP) + (FP / 2)) >> 8 : 0);
}

i16 followShiftY()
{
    return static_cast<i16>(shiftNow() ? (follow.atY - (scrollY * FP) + (FP / 2)) >> 8 : 0);
}

void followPublish()
{
    /* The margin while the setting is on with the port's controls (whose
     * pointer is the overlay's, drawn where it is; the original's is the
     * picture's) and the native resolution (screen.h: none without it). */
    screenSetViewMargin(followCameraSetting() && pointerSetting() ? MARGIN : 0);
    if (!shiftNow()) {
        screenSetViewShift(0, 0, 0, 0);
        return;
    }
    screenSetViewShift(follow.atX - (scrollX * FP), follow.atY - (scrollY * FP), follow.velX, follow.velY);
}
