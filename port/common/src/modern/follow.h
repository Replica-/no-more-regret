/* The port's follow camera, a setting of the enhancements page (FOLLOW
 * CAMERA, off by default), after open-ultima8's smooth camera: the view keeps
 * a pace of its own rather than the followed item's (the Silencer, or the
 * robot he controls), whose frames carry him unevenly, so the world glides
 * by at an even speed while he surges a little about the middle. Each tick
 * of the 60 Hz timer its speed eases to his steady pace (his move over the
 * last stride, which cancels the stride's surge; quicker slowing than
 * speeding up, so it does not run on past him), and it is put right slowly by
 * how far he has been from the middle over that stride. Still a few ticks,
 * its speed eases off; standing, it stops where it is and stays there
 * until he moves again (eased onto him only when he stands far from the
 * middle). A jump too big to glide (a
 * teleport, a map) is taken at once. The original's edge scrolling and the
 * snap eggs' fixed views are off while it is on. When something else moves
 * the camera (a script showing a door, the camera back key) it stays there
 * until he moves again. With the native resolution and the port's controls
 * the view is decoupled from the game's camera (followShiftX below). */
#ifndef PORT_FOLLOW_H
#define PORT_FOLLOW_H
#include "common.h"

/* The setting is on: the original's edge scrolling (itemcach.cpp) and the
 * snap eggs (snap.cpp) leave the camera alone. */
[[nodiscard]] bool followCameraOn();
/* A tick of the controller (Controller::run): the camera glides on. */
void followTick();
/* With the native resolution the game's camera keeps to the view only by
 * steps: the world is drawn with a margin round the frame, and the window
 * shows the frame shifted by how far the view is off the camera, at each
 * frame (platform/screen.h's screenSetViewMargin and screenSetViewShift),
 * so the world is drawn again in full only every few ticks; the window runs
 * the view on at its speed at each of the display's refreshes, by its own
 * clock between the game's frames (window.cpp). Its whole
 * pixels: the world under the pointer is that much further on (pointer.h's
 * pointerScreenX). 0 while the window shows the frame as it is. */
[[nodiscard]] i16 followShiftX();
[[nodiscard]] i16 followShiftY();
/* The margin and the shift for the frame handed now (hud.cpp's overlay, at
 * each frame). */
void followPublish();
/* The camera's step the tick asked for, taken as the camera starts to draw
 * a frame (Camera::flush): the frame, the overlay gathered after it and the
 * shift then all of the same scroll (a step taken after the frame was drawn
 * showed it a step off for a frame). */
void followBeforeDraw();
#endif
