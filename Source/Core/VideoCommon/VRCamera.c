/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoCommon/VRCamera.h"

#include <string.h>

/* As many as there are XFBs a game shows, and then some */
#define NUM_PICTURES 8

#define IDENTITY \
   {{1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, \
         1.0f}}

/* A picture in an XFB, by what it was drawn with */
struct vr_picture
{
   libretro_vr_pose_t pose;
   u32 address;
   u32 size; /* 0 for none */
   /* it has the game's 3D, which stays where it is as the head turns, not 2D alone */
   bool has_world;
};

/* What the frontend's thread asks for */
struct vr_orders
{
   libretro_vr_pose_t pose;
   float display_aspect;
   u32 session; /* another each time the camera is turned on, 0 for off */
};

#define START \
   {false, false, false, false, {IDENTITY, 1.0f, 0.0f, 1.0f, 0.0f, 0.0f}, 0.0f, 0.0f, \
         4.0f / 3.0f, false, false}

static const libretro_vr_camera_t s_start = START;
libretro_vr_camera_t g_libretro_vr_camera = START;

/* Three places: one that is written, one that is read, and the latest between them, which either
 * side swaps for its own. Neither waits, and what is read is whole. */
static struct vr_orders s_mail[3];
retro_atomic_int_t g_vr_camera_mail = RETRO_ATOMIC_INT_INITIALIZER(1);

/* The frontend's thread's */
static int s_writing = 0;
static u32 s_sessions;
static bool s_is_on;

/* Whether the picture shown last was drawn for the headset, for that thread */
static retro_atomic_int_t s_is_shown = RETRO_ATOMIC_INT_INITIALIZER(0);

/* ---- The GPU thread's from here on */

static int s_reading = 2;
static u32 s_session;

/* The field's, for the next picture */
static libretro_vr_pose_t s_pose;
static bool s_begun;
static bool s_has_world;

/* The latest last, in a ring */
static struct vr_picture s_pictures[NUM_PICTURES];
static u32 s_next;
/* What the one shown was, as its place in the ring is used again; no size where that isn't known */
static struct vr_picture s_shown;

static void send(void)
{
   s_writing = retro_atomic_exchange_int(&g_vr_camera_mail, s_writing | VR_CAMERA_NEWS)
         & ~VR_CAMERA_NEWS;
}

void vr_camera_set_pose(const libretro_vr_pose_t *pose, float display_aspect)
{
   struct vr_orders *const orders = &s_mail[s_writing];
   if (!s_is_on && ++s_sessions == 0)
      s_sessions = 1;
   s_is_on                = true;
   orders->pose           = *pose;
   orders->display_aspect = display_aspect;
   orders->session        = s_sessions;
   send();
}

void vr_camera_disable(void)
{
   if (!s_is_on)
      return;
   s_is_on = false;
   s_mail[s_writing].session = 0;
   send();
}

bool vr_camera_is_shown(void)
{
   return retro_atomic_load_acquire_int(&s_is_shown) != 0;
}

static void forget_pictures(void)
{
   s_begun = s_has_world = false;
   s_shown.size = 0;
   memset(s_pictures, 0, sizeof(s_pictures));
   retro_atomic_store_release_int(&s_is_shown, 0);
}

void vr_camera_reset(void)
{
   s_writing = 0;
   s_reading = 2;
   s_session = 0;
   s_is_on   = false;
   retro_atomic_store_release_int(&g_vr_camera_mail, 1);
   g_libretro_vr_camera = s_start;
   forget_pictures();
}

static void take_pose(void)
{
   if (!memcmp(&g_libretro_vr_camera.pose, &s_pose, sizeof(s_pose)))
      return;
   g_libretro_vr_camera.pose  = s_pose;
   g_libretro_vr_camera.dirty = true;
}

void vr_camera_read_mail(void)
{
   const struct vr_orders *orders;
   s_reading = retro_atomic_exchange_int(&g_vr_camera_mail, s_reading) & ~VR_CAMERA_NEWS;
   orders    = &s_mail[s_reading];
   if (orders->session != s_session)
   {
      s_session = orders->session;
      g_libretro_vr_camera.enabled = s_session != 0;
      g_libretro_vr_camera.dirty   = true;
      forget_pictures();
   }
   if (!s_session)
      return;
   s_pose = orders->pose;
   g_libretro_vr_camera.display_aspect = orders->display_aspect;
   if (!s_begun)
      take_pose();
}

void vr_camera_begin_picture(void)
{
   s_begun      = true;
   s_has_world |= g_libretro_vr_camera.applied;
}

void vr_camera_end_picture(u32 address, u32 size)
{
   struct vr_picture *picture;
   vr_camera_follow();
   if (!g_libretro_vr_camera.enabled)
      return;

   picture = &s_pictures[s_next];
   picture->pose      = g_libretro_vr_camera.pose;
   picture->address   = address;
   picture->size      = size;
   picture->has_world = s_has_world;
   s_next             = (s_next + 1) % NUM_PICTURES;

   s_begun = s_has_world = false;
   take_pose();
   /* a projection the next picture goes on with begins it as well */
   if (g_libretro_vr_camera.applied || g_libretro_vr_camera.screen_applied)
      g_libretro_vr_camera.dirty = true;
}

void vr_camera_show_picture(u32 address, u32 size)
{
   u32 i;
   vr_camera_follow();
   s_shown.size = 0;
   for (i = 1; i <= NUM_PICTURES && g_libretro_vr_camera.enabled; i++)
   {
      const struct vr_picture *const picture =
            &s_pictures[(s_next + NUM_PICTURES - i) % NUM_PICTURES];
      /* the latest that is in it: a field starts a line into its picture, and one that was
       * copied in parts has more than one */
      if (address < picture->address + picture->size && picture->address < address + size)
      {
         s_shown = *picture;
         break;
      }
   }
   retro_atomic_store_release_int(&s_is_shown, s_shown.size != 0);
}

/* to = a * b */
static void mul(float to[3][3], const float a[3][3], const float b[3][3])
{
   int y, x;
   for (y = 0; y < 3; y++)
      for (x = 0; x < 3; x++)
         to[y][x] = a[y][0] * b[0][x] + a[y][1] * b[1][x] + a[y][2] * b[2][x];
}

bool vr_camera_warp(bool right_eye, float warp[3][4])
{
   const libretro_vr_pose_t *const to = &s_pose;
   const libretro_vr_pose_t *from;
   float ray[3][3];
   float turn[3][3];
   float project[3][3];
   float turned[3][3];
   float result[3][3];
   float eye;
   int y, x, i;

   if (!s_shown.size || !s_shown.has_world || !memcmp(&s_shown.pose, to, sizeof(*to)))
      return false;
   from = &s_shown.pose;

   /* the ray a place was drawn from, in front of the head as it was */
   memset(ray, 0, sizeof(ray));
   eye       = right_eye ? -from->eye_offset_x : from->eye_offset_x;
   ray[0][0] = 1.0f / from->scale_x;
   ray[0][2] = (from->offset_x - eye) / from->scale_x;
   ray[1][1] = 1.0f / from->scale_y;
   ray[1][2] = from->offset_y / from->scale_y;
   ray[2][2] = -1.0f;

   /* that ray in front of the head as it is: back to the world, whose rotation is undone by its
    * transpose, and from there */
   for (y = 0; y < 3; y++)
      for (x = 0; x < 3; x++)
      {
         turn[y][x] = 0.0f;
         for (i = 0; i < 3; i++)
            turn[y][x] += to->view.data[y * 4 + i] * from->view.data[x * 4 + i];
      }

   /* and where the eye has that: as the vertex and geometry shaders project it */
   memset(project, 0, sizeof(project));
   eye           = right_eye ? -to->eye_offset_x : to->eye_offset_x;
   project[0][0] = to->scale_x;
   project[0][2] = to->offset_x - eye;
   project[1][1] = to->scale_y;
   project[1][2] = to->offset_y;
   project[2][2] = -1.0f;

   mul(turned, (const float (*)[3])turn, (const float (*)[3])ray);
   mul(result, (const float (*)[3])project, (const float (*)[3])turned);
   for (y = 0; y < 3; y++)
   {
      for (x = 0; x < 3; x++)
         warp[y][x] = result[y][x];
      warp[y][3] = 0.0f;
   }
   return true;
}
