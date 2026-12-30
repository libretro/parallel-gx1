/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <stdarg.h>
#include <string.h>

#include "VideoCommon/ShaderArena.h"
#include "VideoCommon/ShaderBuild.h"

#define SB_MAX_ARGS 8

void shader_build_init(struct shader_build *sb, struct rslc_builder *b, unsigned api,
      unsigned flags, enum rslc_stage stage)
{
   unsigned k;
   memset(sb, 0, sizeof(*sb));
   sb->b       = b;
   sb->api     = api;
   sb->flags   = flags;
   sb->compute = stage == RSLC_STAGE_COMPUTE;
   sb->vertex  = stage == RSLC_STAGE_VERTEX;
   for (k = 1; k <= 4; k++)
   {
      sb->f[k] = rslc_b_vec(b, RSLC_BASE_FLOAT, k);
      sb->i[k] = rslc_b_vec(b, RSLC_BASE_INT, k);
      sb->u[k] = rslc_b_vec(b, RSLC_BASE_UINT, k);
   }
   sb->bl = rslc_b_vec(b, RSLC_BASE_BOOL, 1);
   sb->v  = rslc_b_void(b);
}

bool shader_build_compile(shader_build_fn fn, const void *arg, enum rslc_stage stage,
      unsigned api, unsigned flags, struct rslc_opts *opts, struct rslc_result *result)
{
   for (;;)
   {
      struct shader_build  sb;
      struct rslc_builder *b;
      bool                 built;
      opts->err[0] = '\0';
      shader_arena_use(opts);
      b = rslc_b_begin(opts, stage);
      if (!b)
         return false;
      shader_build_init(&sb, b, api, flags, stage);
      built = fn(&sb, arg);
      if (rslc_b_end(b, result))
      {
         if (built)
            return true;
         shader_arena_blob_release(result->blob);
         return false;
      }
      if (!shader_arena_grow(opts->err))
         return false;
   }
}

/* OpenGL without the layouts its GLSL lacks binds by name after linking. */
#define SB_GL_NO(sb, flag) ((sb)->api == SHADER_BUILD_OPENGL && !((sb)->flags & (flag)))

uint32_t sb_attribute_location(const struct shader_build *sb, unsigned x)
{
   return SB_GL_NO(sb, SHADER_BUILD_GL_LOCATIONS) ? RSLC_NO_BINDING : x;
}

uint32_t sb_output_location(const struct shader_build *sb, unsigned x)
{
   return SB_GL_NO(sb, SHADER_BUILD_GL_LOCATIONS) ? RSLC_NO_BINDING : x;
}

uint32_t sb_varying_location(const struct shader_build *sb, unsigned x)
{
   return sb->api == SHADER_BUILD_OPENGL ? RSLC_NO_BINDING : x;
}

/* Vulkan: uniform blocks in set 0, from binding 0; graphics samplers in
 * set 1, texel buffers after the eight samplers, storage blocks in set 2;
 * compute packs everything into set 0. Direct3D: registers by kind, the
 * uniform blocks from 0. OpenGL: bindings by kind as given. Metal: the
 * index a stage's argument is at, by kind, blocks and buffers sharing
 * theirs: the vertex stage has the vertices it loads itself at 0, its
 * constants at 1 and those of expanded lines and points at 2; the others
 * have the uniform blocks from 0 and storage from 2. */
void sb_ubo(const struct shader_build *sb, struct rslc_b_quals *q, unsigned x)
{
   q->storage = RSLC_B_ST_UNIFORM;
   q->std140  = true;
   if (SB_GL_NO(sb, SHADER_BUILD_GL_BINDINGS))
      return;
   /* the vertex stage's blocks 2, 4 and 5 are its buffers 1 to 3 */
   if (sb->api == SHADER_BUILD_METAL && sb->vertex)
      q->binding = x / 2 + x % 2;
   else
      q->binding = sb->api == SHADER_BUILD_OPENGL ? x : x - 1;
   if (sb->api == SHADER_BUILD_VULKAN)
      q->set = 0;
}

void sb_sampler(const struct shader_build *sb, struct rslc_b_quals *q, unsigned x)
{
   q->storage = RSLC_B_ST_UNIFORM;
   if (SB_GL_NO(sb, SHADER_BUILD_GL_BINDINGS))
      return;
   if (sb->api == SHADER_BUILD_VULKAN)
   {
      q->set     = sb->compute ? 0 : 1;
      q->binding = sb->compute ? 1 + x : x;
   }
   else
      q->binding = x;
}

void sb_ssbo(const struct shader_build *sb, struct rslc_b_quals *q, unsigned x)
{
   q->storage = RSLC_B_ST_BUFFER;
   if (SB_GL_NO(sb, SHADER_BUILD_GL_BINDINGS))
      return;
   if (sb->api == SHADER_BUILD_VULKAN)
   {
      q->set     = 2;
      q->binding = x;
   }
   else if (sb->api == SHADER_BUILD_METAL)
      q->binding = sb->vertex ? x - 1 : x + 2;
   else
      q->binding = sb->api == SHADER_BUILD_D3D ? x + 2 : x;
}

uint32_t sb_f(const struct shader_build *sb, double v)
{
   return rslc_b_float(sb->b, v);
}

uint32_t sb_i(const struct shader_build *sb, int32_t v)
{
   return rslc_b_int(sb->b, v);
}

uint32_t sb_u(const struct shader_build *sb, uint32_t v)
{
   return rslc_b_uint(sb->b, v);
}

uint32_t sb_ref(const struct shader_build *sb, const struct rslc_var *v)
{
   return rslc_b_ref(sb->b, v);
}

uint32_t sb_bi(const struct shader_build *sb, const char *name)
{
   return rslc_b_ref(sb->b, rslc_b_builtin_var(sb->b, name));
}

uint32_t sb_swz(const struct shader_build *sb, uint32_t e, const char *s)
{
   return rslc_b_swizzle(sb->b, e, s);
}

uint32_t sb_mem(const struct shader_build *sb, uint32_t e, uint32_t field)
{
   return rslc_b_member(sb->b, e, field);
}

uint32_t sb_idx(const struct shader_build *sb, uint32_t e, uint32_t idx)
{
   return rslc_b_index(sb->b, e, idx);
}

uint32_t sb_bin(const struct shader_build *sb, enum rslc_b_binop op, uint32_t l, uint32_t r)
{
   return rslc_b_binary(sb->b, op, l, r);
}

uint32_t sb_un(const struct shader_build *sb, enum rslc_b_unop op, uint32_t e)
{
   return rslc_b_unary(sb->b, op, e);
}

uint32_t sb_con(const struct shader_build *sb, const struct rslc_type *type, unsigned n, ...)
{
   uint32_t a[SB_MAX_ARGS];
   unsigned k;
   va_list  ap;
   if (n > SB_MAX_ARGS)
      return 0;
   va_start(ap, n);
   for (k = 0; k < n; k++)
      a[k] = va_arg(ap, uint32_t);
   va_end(ap);
   return rslc_b_construct(sb->b, type, a, n);
}

uint32_t sb_call(const struct shader_build *sb, const char *name, unsigned n, ...)
{
   uint32_t a[SB_MAX_ARGS];
   unsigned k;
   va_list  ap;
   if (n > SB_MAX_ARGS)
      return 0;
   va_start(ap, n);
   for (k = 0; k < n; k++)
      a[k] = va_arg(ap, uint32_t);
   va_end(ap);
   return rslc_b_builtin(sb->b, name, n ? a : NULL, n);
}

static struct rslc_var *sb_ind_local(const struct shader_build *sb, const char *stem,
      unsigned n, uint32_t init)
{
   char     name[16];
   unsigned k = 0;
   while (stem[k] && k < sizeof(name) - 2)
   {
      name[k] = stem[k];
      k++;
   }
   name[k]     = (char)('0' + n % 10);
   name[k + 1] = '\0';
   return rslc_b_local(sb->b, name, sb->f[2], init, false);
}

uint32_t sb_ind_coord(const struct shader_build *sb, const struct rslc_var *coord,
      const struct rslc_var *shift, const struct rslc_var *efb_scale, uint32_t surface,
      unsigned n)
{
   static const char *const axes[2] = {"x", "y"};
   struct rslc_var *uv, *dx, *dy, *nat, *off, *step;
   uint32_t         at, coarse[2], snap;
   unsigned         k;

   uv  = sb_ind_local(sb, "ind_uv", n, sb_con(sb, sb->f[2], 1, sb_ref(sb, coord)));
   dx  = sb_ind_local(sb, "ind_dx", n, sb_call(sb, "dFdx", 1, sb_ref(sb, uv)));
   dy  = sb_ind_local(sb, "ind_dy", n, sb_call(sb, "dFdy", 1, sb_ref(sb, uv)));
   /* where the pixel is among the console's, and from it to the center of the one it is in */
   nat = sb_ind_local(sb, "ind_nat", n,
         sb_bin(sb, RSLC_B_MUL, sb_swz(sb, sb_bi(sb, "gl_FragCoord"), "xy"),
               sb_swz(sb, sb_ref(sb, efb_scale), "xy")));
   off = sb_ind_local(sb, "ind_off", n,
         sb_bin(sb, RSLC_B_DIV,
               sb_bin(sb, RSLC_B_SUB,
                     sb_bin(sb, RSLC_B_ADD, sb_call(sb, "floor", 1, sb_ref(sb, nat)),
                           sb_f(sb, 0.5)),
                     sb_ref(sb, nat)),
               sb_swz(sb, sb_ref(sb, efb_scale), "xy")));
   /* how far the coordinate moves from one of the console's pixels to the next */
   step = sb_ind_local(sb, "ind_step", n,
         sb_bin(sb, RSLC_B_DIV,
               sb_call(sb, "max", 2, sb_call(sb, "abs", 1, sb_ref(sb, dx)),
                     sb_call(sb, "abs", 1, sb_ref(sb, dy))),
               sb_swz(sb, sb_ref(sb, efb_scale), "xy")));
   at = sb_con(sb, sb->i[2], 1,
         sb_call(sb, "floor", 1,
               sb_bin(sb, RSLC_B_ADD,
                     sb_bin(sb, RSLC_B_ADD, sb_ref(sb, uv),
                           sb_bin(sb, RSLC_B_ADD,
                                 sb_bin(sb, RSLC_B_MUL, sb_ref(sb, dx),
                                       sb_swz(sb, sb_ref(sb, off), "x")),
                                 sb_bin(sb, RSLC_B_MUL, sb_ref(sb, dy),
                                       sb_swz(sb, sb_ref(sb, off), "y")))),
                     sb_f(sb, 0.5))));
   /* a texel or more to a pixel of the console's, on either axis */
   for (k = 0; k < 2; k++)
      coarse[k] = sb_bin(sb, RSLC_B_GE, sb_swz(sb, sb_ref(sb, step), axes[k]),
            sb_con(sb, sb->f[1], 1,
                  sb_bin(sb, RSLC_B_SHL, sb_i(sb, 128),
                        sb_swz(sb, sb_ref(sb, shift), axes[k]))));
   snap = sb_bin(sb, RSLC_B_AND,
         sb_bin(sb, RSLC_B_LT, sb_swz(sb, sb_ref(sb, efb_scale), "x"), sb_f(sb, 0.75)),
         sb_bin(sb, RSLC_B_OR, coarse[0], coarse[1]));
   if (surface)
      snap = sb_bin(sb, RSLC_B_AND, snap, sb_un(sb, RSLC_B_NOT, surface));
   return rslc_b_select(sb->b, snap, at, sb_ref(sb, coord));
}

uint32_t sb_rgba6(const struct shader_build *sb, uint32_t e, unsigned n)
{
   /* v << 2 | v >> 4 */
   e = sb_bin(sb, RSLC_B_MUL, sb_bin(sb, RSLC_B_SHR, e, sb_i(sb, 2)), sb_i(sb, 65));
   e = sb_bin(sb, RSLC_B_SHR, e, sb_i(sb, 4));
   return sb_bin(sb, RSLC_B_DIV, sb_con(sb, sb->f[n], 1, e), sb_f(sb, 255.0));
}

void sb_dither(
      const struct shader_build *sb, const struct rslc_var *rawpos, const struct rslc_var *color)
{
#define RGB() sb_swz(sb, sb_ref(sb, color), "rgb")
#define AT(axis) sb_swz(sb, sb_ref(sb, dither), axis)
   /* Flipper uses a standard 2x2 Bayer Matrix for 6 bit dithering */
   struct rslc_var *dither;
   uint32_t at = sb_con(sb, sb->i[2], 1, sb_swz(sb, sb_ref(sb, rawpos), "xy"));
   /* OpenGL's rows are counted from the bottom, and the EFB has an even number of them */
   if (sb->api == SHADER_BUILD_OPENGL)
      at = sb_bin(sb, RSLC_B_BXOR, at, sb_con(sb, sb->i[2], 2, sb_i(sb, 0), sb_i(sb, 1)));
   dither = rslc_b_local(
         sb->b, "dither", sb->i[2], sb_bin(sb, RSLC_B_BAND, at, sb_i(sb, 1)), false);
   sb_set(sb, RGB(),
         sb_bin(sb, RSLC_B_ADD,
               sb_bin(sb, RSLC_B_ADD,
                     sb_bin(sb, RSLC_B_SUB, RGB(), sb_bin(sb, RSLC_B_SHR, RGB(), sb_i(sb, 6))),
                     sb_bin(sb, RSLC_B_MUL, sb_bin(sb, RSLC_B_BXOR, AT("x"), AT("y")),
                           sb_i(sb, 2))),
               AT("y")));
#undef AT
#undef RGB
}

uint32_t sb_divisor(const struct shader_build *sb, uint32_t e)
{
   /* no denormal, which could be 0 again */
   return sb_call(sb, "max", 2, e, sb_f(sb, 1e-37));
}

bool sb_normalize(const struct shader_build *sb, const struct rslc_var *v)
{
   const uint32_t length2 = sb_call(sb, "dot", 2, sb_ref(sb, v), sb_ref(sb, v));
   return sb_op_set(sb, RSLC_B_MUL, sb_ref(sb, v),
         sb_call(sb, "inversesqrt", 1, sb_divisor(sb, length2)));
}

uint32_t sb_normalized(const struct shader_build *sb, const char *name, uint32_t e)
{
   struct rslc_var *const v = rslc_b_local(sb->b, name, sb->f[3], e, false);
   sb_normalize(sb, v);
   return sb_ref(sb, v);
}

bool sb_set(const struct shader_build *sb, uint32_t l, uint32_t r)
{
   return rslc_b_stmt(sb->b, rslc_b_expr(sb->b, rslc_b_assign(sb->b, RSLC_B_SET, l, r)));
}

bool sb_op_set(const struct shader_build *sb, enum rslc_b_binop op, uint32_t l, uint32_t r)
{
   return rslc_b_stmt(sb->b, rslc_b_expr(sb->b, rslc_b_assign(sb->b, op, l, r)));
}

bool sb_do(const struct shader_build *sb, uint32_t e)
{
   return rslc_b_stmt(sb->b, rslc_b_expr(sb->b, e));
}
