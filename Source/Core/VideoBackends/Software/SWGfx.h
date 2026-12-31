/* Copyright 2015 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */
/* The software backend: textures in memory, which the rasterizer's EFB is copied into, and the
 * picture handed to the frontend */
#ifndef VIDEOBACKENDS_SOFTWARE_SWGFX_H
#define VIDEOBACKENDS_SOFTWARE_SWGFX_H

#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "VideoCommon/GfxBackend.h"

RETRO_BEGIN_DECLS

/* Makes the backend interface the software backend's (g_gfx_ops) */
void sw_gfx_install(void);

/* Draws what is gathered (SWVertexLoader.c) */
void sw_draw_current_batch(struct gfx_vertex_manager *self, uint32_t base_index,
      uint32_t num_indices, uint32_t base_vertex);
struct gfx_data_reader sw_prepare_for_additional_data(struct gfx_vertex_manager *self,
      uint32_t primitive, uint32_t count, uint32_t stride, bool cullall);
/* The EFB (SWEfbInterface.c): what the registers say of it is cleared, as far as its updates are
 * on */
void sw_clear_efb(void);
/* The EFB as the CPU peeks and pokes it: color as ARGB, and depth of 24 bits */
uint32_t sw_peek_color(uint32_t x, uint32_t y);
uint32_t sw_peek_depth(uint32_t x, uint32_t y);
void sw_poke_color(uint32_t x, uint32_t y, uint32_t color);
void sw_poke_depth(uint32_t x, uint32_t y, uint32_t depth);
/* The EFB as the other renderers have it in a savestate, a texture of RGBA8 and one of floats for
 * the depths, which may be a multiple of its size: written into them, and read back */
void sw_save_efb(struct gfx_texture *color, struct gfx_texture *depth);
void sw_load_efb(const struct gfx_texture *color, const struct gfx_texture *depth);
void sw_reset_queries(void);
uint32_t sw_query_result(uint32_t type);
/* The counters, and what of a quad each has */
void sw_save_queries(uint32_t *counts);
void sw_load_queries(const uint32_t *counts);

RETRO_END_DECLS

#endif
