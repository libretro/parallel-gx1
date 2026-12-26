/* Copyright 2022 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */
/* The Metal backend's part of the interface: its device, vertices, queries and bounding box */

#ifndef METAL_MTL_GFX_H
#define METAL_MTL_GFX_H

#include <boolean.h>

/* On the context there is, with its functions in g_gfx_ops from here on. False where something
 * is not to be had: mtl_gfx_destroy after either. */
bool mtl_gfx_create(void);
/* Where its pictures go (gfx_output_*), which it deletes, at a scale of what is drawn */
void mtl_gfx_set_output(void *output, float scale);
/* Once every object it made is gone */
void mtl_gfx_destroy(void);

#endif
