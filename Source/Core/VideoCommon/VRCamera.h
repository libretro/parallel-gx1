/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOCOMMON_VR_CAMERA_H
#define VIDEOCOMMON_VR_CAMERA_H

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/CommonTypes.h"
#include "Common/Matrix.h"

RETRO_BEGIN_DECLS

/* Where the head looks, and what the eyes see */
typedef struct libretro_vr_pose
{
   /* Head rotation, applied after the game's view like the Free Look camera. */
   common_mat44_t view;
   /* The headset's eye frustums averaged into one centred projection, in Dolphin's layout. */
   float scale_x;
   float offset_x;
   float scale_y;
   float offset_y;
   /* How far the left eye's frustum sits from the centred one, in clip-space x per unit of w.
    * The right eye's is the negation. */
   float eye_offset_x;
} libretro_vr_pose_t;

/* Head-tracked camera for the libretro core's immersive VR mode. */
typedef struct libretro_vr_camera
{
   bool enabled;
   /* Set when the pose below changes, so the projection is reloaded. */
   bool dirty;
   /* Whether the projection currently loaded uses the headset camera, or the 2D screen. */
   bool applied;
   bool screen_applied;
   /* What the picture is drawn with: one pose from its first draw to its last. */
   libretro_vr_pose_t pose;
   /* Tangents of the game camera's half field of view, from its last projection; 0 until seen. */
   float game_tan_x;
   float game_tan_y;
   /* The display's shape, for the 2D screen before the game camera is seen. */
   float display_aspect;
   /* What the draw being flushed samples. 2D drawn from a copy of the frame (bloom, blur, fades
    * of the scene) must cover the scene exactly, so it is left at full size. */
   bool draw_textured;
   bool draw_samples_copy;
} libretro_vr_camera_t;

/* Starts with the identity view, unit scales and a 4:3 display */
extern libretro_vr_camera_t g_libretro_vr_camera;

/* The frontend's thread, between fields: the pose of the field that is run next. A picture that
 * was begun keeps the one it has. */
void vr_camera_set_pose(const libretro_vr_pose_t *pose);
/* Back to the game's own camera */
void vr_camera_disable(void);
/* After a field: whether the picture shown last was drawn for the headset */
bool vr_camera_is_shown(void);

/* A projection was loaded with the camera, or with the 2D screen in front of it */
void vr_camera_begin_picture(void);
/* The picture was copied to an XFB of that size in bytes */
void vr_camera_end_picture(u32 address, u32 size);
/* The XFB there is shown */
void vr_camera_show_picture(u32 address, u32 size);
/* The picture shown was drawn before the head was where it is now: what takes a place in it
 * (x and y from -1 to 1, y up, and 1) to where an eye sees it now, over the third. False where
 * that is the same place. */
bool vr_camera_warp(bool right_eye, float warp[3][4]);

RETRO_END_DECLS

#endif
