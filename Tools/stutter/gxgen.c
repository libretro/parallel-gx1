/* gxgen: writes the stutter harness's synthetic corpus, FIFO logs the
 * core's FIFO player replays (.dff).
 *
 *    gxgen [--without N | --hold N] <out.dff> [passes]
 *       [motion | kept | (random | textures | copies | vertices | tev | pixels |
 *       shapes | xfb | fields | cut) [seed]]
 *
 * With --hold, the first frame is there N times more before the second, as a
 * game stands still before it begins.
 *
 * With --without, frame N and every second one after it are left out, and the
 * others are as they were: the log of a frontend that runs one frame ahead and
 * takes it back (ahead.sh).
 *
 * Each frame draws two quads in one combination of the GX state that
 * decides which pipeline a draw needs, copied from the EFB to the XFB:
 * TEV stage count and colour/alpha operations, blending (factors,
 * subtraction, logic ops), depth test and update, culling, alpha test,
 * the vertex format (position and colour component formats) and the
 * primitive (quads, triangles, strips, fans, lines, points). The frames
 * walk every combination of blending, depth, vertex format and primitive,
 * with TEV, culling, alpha test and the copy (filter coefficients, their
 * overflow, gamma) cycling alongside, once per pass; from the second pass
 * on, every pipeline has been met before. Each frame also copies a square
 * of the EFB to a texture, in a format cycling through every colour,
 * intensity and depth copy format with the EFB with and without alpha,
 * and draws it textured over a corner, some read back in another format
 * of the same size, which the texture cache reinterprets. And each frame
 * draws a texture loaded from RAM over another corner: new contents
 * every frame, in a format and size cycling through every texture format
 * (palettes in each palette format, CMPR) at 32, 64 and 128 texels, so
 * each frame decodes one. The frame's number is drawn last,
 * over the top left corner: a row of black and white 16x16 squares, bit 0
 * first, which the harness reads back to tell which frame a picture is.
 * With "motion", each frame then draws a white band of three quads with
 * depth updated, moved 16 EFB pixels right of the frame before's through
 * position matrix 0 (back to the left every 16 frames), for the temporal
 * upscaler's motion vectors (stutter --upscaler).
 * With "kept", each frame draws a texture from the console's texture memory
 * in place of the one from RAM: it is loaded in every eighth, and in all the
 * others RAM has other contents where it was, for which nothing is to be
 * loaded again.
 * With "random" there are RANDOM_FRAMES frames, and each then draws
 * RANDOM_DRAWS strips and points with the TEV, the indirect stages, the
 * alpha test, fog, blending, depth, lighting, the texture coordinates and
 * the vertices' components set by chance, from the seed on: what a renderer
 * draws of them is to be the same with each kind of shader it has
 * (shaders.sh).
 * With "textures" there are TEXTURE_FRAMES frames of sixteen rectangles
 * instead, each of a texture of its own loaded from RAM and set by chance:
 * the format, that of the palette, the size, the texture map, the wrap
 * modes, the filters, the levels and the limits and bias of the level of
 * detail, colours or alpha. The levels of one with more than one are of
 * one colour each, for which level is drawn to show, and one with a single
 * level is drawn larger than it is. What is drawn is to be the same with
 * each renderer (textures.sh).
 * With "copies" the rectangles' textures are copies of the EFB instead, of
 * parts of a picture of cells with a colour, an alpha and a depth each,
 * set by chance too: the format copied to and the one read back, which can
 * be that of indices into a palette, the size, the filter, the gamma, half
 * the size, the clear, and whether it is alone or a part of a texture in
 * RAM.
 * With "vertices" the rectangles are of cells, each with vertices of its
 * own, and what is set by chance is what XF works on: the vertices'
 * attributes, their formats, whether they are indexed and through which
 * matrices they go, the projection, the lights, the colour channels and the
 * texture coordinates. Each shows a colour, an alpha or a coordinate.
 * With "tev" the cells have a colour, coordinates and a depth each, and what
 * is set by chance is what a pixel goes through: up to sixteen stages with
 * their inputs, constants and swaps, the indirect stages and matrices, the
 * depth texture, the fog, the alpha test and the depth test.
 * With "cut" the frames are those of "tev", and from CUT_FRAME on all are that
 * one: a scene that stays, after one where nothing is drawn twice alike.
 * With "pixels" the cells are drawn over one another, and what is set by
 * chance is how a color, an alpha and a depth go into the EFB: the blending,
 * the logic ops, the constant alpha, what is updated, the two tests and which
 * of them is first. Each shows the color, the alpha or the depth left there.
 * With "shapes" the rectangles have triangles, quads, strips, fans, lines and
 * points, some in part out of sight, and what is set by chance is where they
 * go: the viewport, which can mirror them, the scissor and its offset, the
 * perspective, the culling, the widths and a point's texture offset, and
 * zfreeze.
 * With "xfb" a frame is of cells, and what is set by chance is how it is
 * copied to the XFB: how many lines of the EFB, from which on, the vertical
 * scale, the filter, the gamma and the clamping. Some are copied to another
 * place first and drawn as a texture, which is what is in RAM of them.
 * With "fields" each line of a frame has a shade of its own, set by chance,
 * for an interlaced picture to show which lines its fields are of.
 *
 * C89, no dependencies: builds with any C compiler on Linux and Windows. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef unsigned int u32;
typedef unsigned char u8;

static u32 bp[256];
static u32 cp[256];
static u32 xfmem[4096];
static u32 xfregs[88];

/* the frame being built */
static u8 *buf;
static size_t len, cap;

static void put(const void *p, size_t n)
{
   if (len + n > cap)
   {
      u8 *grown;
      cap = (len + n) * 2;
      grown = (u8 *)realloc(buf, cap);
      if (!grown)
      {
         fprintf(stderr, "gxgen: out of memory\n");
         exit(1);
      }
      buf = grown;
   }
   memcpy(buf + len, p, n);
   len += n;
}

static void put8(u32 v)
{
   u8 b = (u8)v;
   put(&b, 1);
}

static void be16(u32 v)
{
   u8 b[2];
   b[0] = (u8)(v >> 8);
   b[1] = (u8)v;
   put(b, 2);
}

static void be32(u32 v)
{
   u8 b[4];
   b[0] = (u8)(v >> 24);
   b[1] = (u8)(v >> 16);
   b[2] = (u8)(v >> 8);
   b[3] = (u8)v;
   put(b, 4);
}

static u32 f32(float f)
{
   u32 v;
   memcpy(&v, &f, 4);
   return v;
}

static void bpw(u32 reg, u32 v)
{
   put8(0x61);
   be32((reg << 24) | (v & 0xffffff));
}

static void cpw(u32 reg, u32 v)
{
   put8(0x08);
   put8(reg);
   be32(v);
}

static void xfw(u32 reg, const u32 *vals, u32 n)
{
   u32 i;
   put8(0x10);
   be32(((n - 1) << 16) | reg);
   for (i = 0; i < n; i++)
      be32(vals[i]);
}

static void xf1(u32 reg, u32 v)
{
   xfw(reg, &v, 1);
}

/* The dimensions walked, each a list of choices. */

/* TEV: stage count, and what the stages do with the rasterized colour */
#define TEV_CHOICES 6
/* blending: off, factor pairs, subtraction, logic ops */
#define BLEND_CHOICES 7
/* depth: off, tests with and without update */
#define DEPTH_CHOICES 5
/* culling: none, back, front */
#define CULL_CHOICES 3
/* alpha test: always, a compare, two compares combined */
#define ALPHA_CHOICES 3
/* the copy: its filter coefficients (w0..w6, the rows above, the row and
 * the rows below), and its gamma */
#define COPY_CHOICES 5
static const u32 copy_filter[COPY_CHOICES][7] = {
   {0, 0, 21, 22, 21, 0, 0},     /* the row alone */
   {10, 0, 22, 0, 22, 0, 10},    /* every row, summing to 64 */
   {0, 0, 63, 63, 63, 0, 0},     /* the row alone, overflowing */
   {0, 0, 21, 22, 21, 0, 0},     /* the row alone, gamma 1.7 */
   {32, 32, 21, 22, 21, 32, 32}  /* every row, overflowing, gamma 2.2 */
};
static const u32 copy_gamma[COPY_CHOICES] = {0, 0, 0, 1, 2};
/* the copy to a texture: its EFB copy format, intensity, depth, and the
 * texture format that reads it back */
#define TEX_COPY_CHOICES 32
/* those at the end that are read back in another format */
#define TEX_COPY_REINTERPRETED 8
static const u32 tex_copy[TEX_COPY_CHOICES][4] = {
   /* EFB copy format, intensity, depth, texture format */
   {0x0, 0, 0, 0}, {0x8, 0, 0, 1}, {0x2, 0, 0, 2}, {0x3, 0, 0, 3},  /* R4 R8 RA4 RA8 */
   {0x0, 1, 0, 0}, {0x8, 1, 0, 1}, {0x2, 1, 0, 2}, {0x3, 1, 0, 3},  /* I4 I8 IA4 IA8 */
   {0x4, 0, 0, 4}, {0x5, 0, 0, 5}, {0x6, 0, 0, 6}, {0x7, 0, 0, 1},  /* 565 5A3 RGBA8 A8 */
   {0x9, 0, 0, 1}, {0xa, 0, 0, 1}, {0xb, 0, 0, 3}, {0xc, 0, 0, 3},  /* G8 B8 RG8 GB8 */
   {0x6, 0, 1, 6}, {0x8, 0, 1, 1}, {0x3, 0, 1, 3}, {0x9, 0, 1, 1},  /* Z24 Z8H Z16 Z8M */
   {0xa, 0, 1, 1}, {0xb, 0, 1, 3}, {0xc, 0, 1, 3}, {0x0, 0, 1, 0},  /* Z8L Z16R Z16L Z4 */
   /* read back in another format of the same size: reinterpreted */
   {0x8, 0, 0, 2}, {0x2, 0, 0, 1},                                  /* I8 as IA4, IA4 as I8 */
   {0x3, 0, 0, 4}, {0x3, 0, 0, 5}, {0x4, 0, 0, 3}, {0x4, 0, 0, 5},  /* IA8, RGB565 as the */
   {0x5, 0, 0, 3}, {0x5, 0, 0, 4}                                   /* others, RGB5A3 too */
};
/* vertex format: position float or s16, colour rgba8888, rgb565 or rgba4444 */
#define VTX_CHOICES 4
/* primitive */
#define PRIM_CHOICES 6

/* walked in every combination */
static const u32 radix[4] = {BLEND_CHOICES, DEPTH_CHOICES, VTX_CHOICES, PRIM_CHOICES};

static void tev(u32 choice)
{
   /* genmode: one colour channel, stages - 1 in bits 10..13 */
   static const u32 stages[TEV_CHOICES] = {1, 1, 2, 3, 4, 2};
   u32 n = stages[choice], i;
   bpw(0x00, 0x10 | ((n - 1) << 10) | (bp[0x00] & 0xc000));
   for (i = 0; i < n; i++)
   {
      u32 color, alpha;
      if (i == 0)
      {
         /* the first stage: rasterized colour in d, or in a with the rest zero */
         color = choice == 1 ? 0xafff : 0xfffa;
         alpha = 0xffd0;
      }
      else if (choice == 5)
      {
         /* the previous colour scaled by two and back: bias, scale */
         color = 0xfff0 | (1 << 20);
         alpha = 0xff80;
      }
      else
      {
         /* the previous stage's colour passed on */
         color = 0xfff0;
         alpha = 0xff80;
      }
      bpw(0xc0 + i * 2, color);
      bpw(0xc1 + i * 2, alpha);
   }
}

static void blend(u32 choice)
{
   /* bp 0x41: blend enable 0, logic enable 1, colour 3, alpha 4, dst
    * factor 5..7, src factor 8..10, subtract 11, logic mode 12..15 */
   u32 v = 0x18;
   switch (choice)
   {
      case 1: v |= 1 | (1 << 8); break;                  /* one, zero */
      case 2: v |= 1 | (4 << 8) | (5 << 5); break;        /* src alpha, 1 - src alpha */
      case 3: v |= 1 | (1 << 8) | (1 << 5); break;        /* one, one */
      case 4: v |= 1 | (1 << 11) | (1 << 8) | (1 << 5); break; /* subtract */
      case 5: v |= 2 | (3 << 12); break;                  /* logic copy */
      case 6: v |= 2 | (6 << 12); break;                  /* logic xor */
      default: break;
   }
   bpw(0x41, v);
}

static void depth(u32 choice)
{
   /* bp 0x40: test 0, func 1..3, update 4 */
   static const u32 v[DEPTH_CHOICES] = {0, 1 | (7 << 1), 1 | (7 << 1) | 0x10,
      1 | (3 << 1) | 0x10, 1 | (6 << 1)};
   bpw(0x40, v[choice]);
}

static void cull(u32 choice)
{
   /* genmode bits 14..15: none, back, front */
   static const u32 v[CULL_CHOICES] = {0, 2, 1};
   bp[0x00] = (bp[0x00] & ~0xc000u) | (v[choice] << 14);
}

static void alpha(u32 choice)
{
   /* bp 0xf3: ref0 0..7, ref1 8..15, comp0 16..18, comp1 19..21, logic
    * 22..23 (and, or, xor, xnor); 7 = always, 6 = greater or equal, 1 = less */
   static const u32 v[ALPHA_CHOICES] = {(7 << 16) | (7 << 19),
      (6 << 16) | (7 << 19), (6 << 16) | (1 << 19) | (1 << 22) | (0xff << 8)};
   bpw(0xf3, v[choice]);
}

/* the vertex format: cp VAT group 0, and how big a vertex is */
static u32 vtx_size;
static u32 vtx_choice;

static void vtx(u32 choice)
{
   /* position: count 0 (xyz=1), format 1..3 (3 s16, 4 float), frac 4..8;
    * colour 0: count 13 (rgba=1), format 14..16 (0 rgb565, 3 rgba4444,
    * 5 rgba8888); 30 byte dequant */
   static const u32 pos_float = 1 | (4 << 1);
   static const u32 pos_s16 = 1 | (3 << 1) | (8 << 4);
   u32 vat = 1u << 30;
   vtx_choice = choice;
   switch (choice)
   {
      case 0: vat |= pos_float | (1 << 13) | (5 << 14); vtx_size = 12 + 4; break;
      case 1: vat |= pos_s16 | (1 << 13) | (5 << 14); vtx_size = 6 + 4; break;
      case 2: vat |= pos_float | (0 << 13) | (0 << 14); vtx_size = 12 + 2; break;
      default: vat |= pos_s16 | (1 << 13) | (3 << 14); vtx_size = 6 + 2; break;
   }
   cpw(0x70, vat);
}

static void vertex(float x, float y, int white)
{
   if (vtx_choice == 0 || vtx_choice == 2)
   {
      be32(f32(x));
      be32(f32(y));
      be32(f32(0.0f));
   }
   else
   {
      be16((u32)(int)(x * 256.0f) & 0xffff);
      be16((u32)(int)(y * 256.0f) & 0xffff);
      be16(0);
   }
   switch (vtx_choice)
   {
      case 0:
      case 1: be32(white ? 0xffffffffu : 0x000000ffu); break;
      case 2: be16(white ? 0xffff : 0x0000); break;
      default: be16(white ? 0xffff : 0x000f); break;
   }
}

/* Two halves, one white and one black, as the primitive draws them. */
static void prim(u32 choice, int white_left)
{
   static const u32 cmd[PRIM_CHOICES] = {0x80, 0x90, 0x98, 0xa0, 0xa8, 0xb8};
   int half;
   for (half = 0; half < 2; half++)
   {
      float x0 = half ? 0.0f : -1.0f, x1 = half ? 1.0f : 0.0f;
      int white = half ? !white_left : white_left;
      switch (choice)
      {
         case 0: /* quads */
            put8(cmd[0]); be16(4);
            vertex(x0, 1.0f, white); vertex(x1, 1.0f, white);
            vertex(x1, -1.0f, white); vertex(x0, -1.0f, white);
            break;
         case 1: /* triangles */
            put8(cmd[1]); be16(6);
            vertex(x0, 1.0f, white); vertex(x1, 1.0f, white); vertex(x1, -1.0f, white);
            vertex(x0, 1.0f, white); vertex(x1, -1.0f, white); vertex(x0, -1.0f, white);
            break;
         case 2: /* strip */
            put8(cmd[2]); be16(4);
            vertex(x0, 1.0f, white); vertex(x1, 1.0f, white);
            vertex(x0, -1.0f, white); vertex(x1, -1.0f, white);
            break;
         case 3: /* fan */
            put8(cmd[3]); be16(4);
            vertex(x0, 1.0f, white); vertex(x1, 1.0f, white);
            vertex(x1, -1.0f, white); vertex(x0, -1.0f, white);
            break;
         case 4: /* lines: the outline */
            put8(cmd[4]); be16(8);
            vertex(x0, 1.0f, white); vertex(x1, 1.0f, white);
            vertex(x1, 1.0f, white); vertex(x1, -1.0f, white);
            vertex(x1, -1.0f, white); vertex(x0, -1.0f, white);
            vertex(x0, -1.0f, white); vertex(x0, 1.0f, white);
            break;
         default: /* points: the corners */
            put8(cmd[5]); be16(4);
            vertex(x0, 1.0f, white); vertex(x1, 1.0f, white);
            vertex(x1, -1.0f, white); vertex(x0, -1.0f, white);
            break;
      }
   }
}

/* 64x64 texels from the EFB's middle, where the halves meet, copied to a
 * texture in one of the formats, and drawn over the top right corner with
 * TEV taking the texture's colour and alpha alone. */
#define TEX_SIZE 64
#define TEX_ADDR 0x00200000u

static void tex_copy_draw(u32 choice, u32 gamma, u32 pixel_format)
{
   const u32 *c = tex_copy[choice];
   /* bytes per row of blocks, in 32-byte lines: 4 bits per texel (8x8
    * blocks), 8 (8x4), 16 (4x4) or 32 (4x4, two halves) */
   static const u32 tex_stride[7] = {8, 8, 8, 16, 16, 16, 32};
   /* the copy's format field: the real format rotated right by one */
   const u32 tpf = c[0] < 8 ? c[0] * 2 : (c[0] - 8) * 2 + 1;
   static const float quad[4][4] = {
      /* x, y, s, t */
      {0.5f, 1.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f, 0.0f},
      {1.0f, 0.5f, 1.0f, 1.0f}, {0.5f, 0.5f, 0.0f, 1.0f}};
   u32 i;

   bpw(0x49, (320 - TEX_SIZE / 2) | ((240 - TEX_SIZE / 2) << 10));
   bpw(0x4a, (TEX_SIZE - 1) | ((TEX_SIZE - 1) << 10));
   bpw(0x4b, TEX_ADDR >> 5);
   bpw(0x4d, tex_stride[c[3]]);
   if (c[2])
      bpw(0x43, 3); /* the depth buffer, Z24 */
   /* clamp both, the format, gamma, intensity with automatic conversion */
   bpw(0x52, 3 | (tpf << 3) | (gamma << 7) | (c[1] << 15) | (1u << 16));
   if (c[2])
      bpw(0x43, pixel_format);

   /* the texture: clamped, nearest, the copy's size, format and address */
   bpw(0x80, 0);
   bpw(0x84, 0);
   bpw(0x88, (TEX_SIZE - 1) | ((TEX_SIZE - 1) << 10) | (c[3] << 20));
   bpw(0x94, TEX_ADDR >> 5);
   bpw(0x30, TEX_SIZE - 1);
   bpw(0x31, TEX_SIZE - 1);
   /* one stage: texture map 0 with texture coordinate 0, its colour and
    * alpha alone; swap table 0 as RGBA */
   bpw(0x00, 0x11);
   bpw(0x28, (1 << 6) | (0x3f << 12) | (7 << 19));
   bpw(0xc0, 0xfff8);
   bpw(0xc1, 0xffc0);
   bpw(0xf6, 1 << 2);
   bpw(0xf7, 2 | (3 << 2));
   bpw(0x40, 0);
   bpw(0x41, 0x18);
   bpw(0xf3, (7 << 16) | (7 << 19));
   /* one texture coordinate, from the vertex's, through matrix 0 */
   xf1(0x1008, 1 | (1 << 4));
   xf1(0x103f, 1);
   xf1(0x1040, 5 << 7);
   /* VAT 1: position float xyz, colour rgba8888, texture coordinate float st */
   cpw(0x60, 1);
   cpw(0x71, 1 | (4 << 1) | (1 << 13) | (5 << 14) | (1 << 21) | (4 << 22) | (1u << 30));
   put8(0x81);
   be16(4);
   for (i = 0; i < 4; i++)
   {
      be32(f32(quad[i][0]));
      be32(f32(quad[i][1]));
      be32(f32(0.0f));
      be32(0xffffffffu);
      be32(f32(quad[i][2]));
      be32(f32(quad[i][3]));
   }
   cpw(0x60, 0);
   xf1(0x1008, 1);
   xf1(0x103f, 0);
   bpw(0xf6, 0);
   bpw(0xf7, 0);
}

/* The frame's RAM writes, made before its commands: the texture, and
 * its palette. */
/* in one of RAM_SLOTS places, a frame's not overwriting what the frames
 * before it, which the GPU thread may still be reading, wrote */
#define RAM_SLOTS 32
#define RAM_TEX_ADDR(k) (0x00500000u + ((k) % RAM_SLOTS) * 0x10000u)
#define RAM_TLUT_ADDR(k) (0x00800000u + ((k) % RAM_SLOTS) * 0x8000u)
#define RAM_TEX_CHOICES 17
static const u32 ram_tex[RAM_TEX_CHOICES][3] = {
   /* texture format, bits per texel, palette format */
   {0, 4, 0}, {1, 8, 0}, {2, 8, 0}, {3, 16, 0}, {4, 16, 0}, {5, 16, 0}, {6, 32, 0},
   {8, 4, 0}, {8, 4, 1}, {8, 4, 2}, {9, 8, 0}, {9, 8, 1}, {9, 8, 2},
   {10, 16, 0}, {10, 16, 1}, {10, 16, 2}, {14, 4, 0}};
static const u32 ram_tex_sizes[3] = {32, 64, 128};

struct ram_write
{
   u32 address;
   u8 *data;
   u32 size;
};
/* a texture and its palette for ram_texture_draw, or for each of the sixteen of textures_frame */
#define TEXTURE_DRAWS 16
#define FRAME_WRITES (2 * TEXTURE_DRAWS)
static struct ram_write *frame_writes[FRAME_WRITES];
static u32 *frame_nwrites;

static u32 rng_state;
static u32 rng(void)
{
   rng_state = rng_state * 1664525u + 1013904223u;
   return rng_state >> 8;
}

static u8 *random_bytes(u32 n, u32 seed)
{
   u8 *p = (u8 *)malloc(n);
   u32 i;
   if (!p)
   {
      fprintf(stderr, "gxgen: out of memory\n");
      exit(1);
   }
   rng_state = seed * 2654435761u + 1;
   for (i = 0; i < n; i++)
      p[i] = (u8)rng();
   return p;
}

static void ram_texture_draw(u32 k)
{
   const u32 *t = ram_tex[k % RAM_TEX_CHOICES];
   const u32 size = ram_tex_sizes[(k / 5) % 3];
   const u32 bytes = size * size * t[1] / 8;
   /* palette entries: 16, 256 or 16384 of 2 bytes, in 32-byte lines */
   const u32 entries = t[0] == 8 ? 16 : t[0] == 9 ? 256 : t[0] == 10 ? 16384 : 0;
   static const float quad[4][4] = {
      {0.5f, -0.5f, 0.0f, 0.0f}, {1.0f, -0.5f, 1.0f, 0.0f},
      {1.0f, -1.0f, 1.0f, 1.0f}, {0.5f, -1.0f, 0.0f, 1.0f}};
   u32 i, n = 0;

   frame_writes[0][k].address = RAM_TEX_ADDR(k);
   frame_writes[0][k].data = random_bytes(bytes, k);
   frame_writes[0][k].size = bytes;
   n = 1;
   if (entries)
   {
      frame_writes[1][k].address = RAM_TLUT_ADDR(k);
      frame_writes[1][k].data = random_bytes(entries * 2, k + 0x10000);
      frame_writes[1][k].size = entries * 2;
      n = 2;
      /* the palette into TMEM, to where map 0 then reads it from */
      bpw(0x64, RAM_TLUT_ADDR(k) >> 5);
      bpw(0x65, (entries * 2 / 32) << 10);
      bpw(0x98, t[2] << 10);
   }
   frame_nwrites[k] = n;

   bpw(0x80, 0);
   bpw(0x84, 0);
   bpw(0x88, (size - 1) | ((size - 1) << 10) | (t[0] << 20));
   bpw(0x94, RAM_TEX_ADDR(k) >> 5);
   bpw(0x30, size - 1);
   bpw(0x31, size - 1);
   bpw(0x00, 0x11);
   bpw(0x28, (1 << 6) | (0x3f << 12) | (7 << 19));
   bpw(0xc0, 0xfff8);
   bpw(0xc1, 0xffc0);
   bpw(0xf6, 1 << 2);
   bpw(0xf7, 2 | (3 << 2));
   bpw(0x40, 0);
   bpw(0x41, 0x18);
   bpw(0xf3, (7 << 16) | (7 << 19));
   xf1(0x1008, 1 | (1 << 4));
   xf1(0x103f, 1);
   xf1(0x1040, 5 << 7);
   cpw(0x60, 1);
   cpw(0x71, 1 | (4 << 1) | (1 << 13) | (5 << 14) | (1 << 21) | (4 << 22) | (1u << 30));
   put8(0x81);
   be16(4);
   for (i = 0; i < 4; i++)
   {
      be32(f32(quad[i][0]));
      be32(f32(quad[i][1]));
      be32(f32(0.0f));
      be32(0xffffffffu);
      be32(f32(quad[i][2]));
      be32(f32(quad[i][3]));
   }
   cpw(0x60, 0);
   xf1(0x1008, 1);
   xf1(0x103f, 0);
   bpw(0xf6, 0);
   bpw(0xf7, 0);
}

static int kept;

/* A 64x64 texture (RGB5A3) of map 1's, in a bank of 32 KiB of its own, over the left of the
 * middle */
#define KEPT_FRAMES 8
#define KEPT_ADDR 0x00900000u

static void kept_texture_draw(u32 k)
{
   static const float quad[4][4] = {
      {-1.0f, 0.25f, 0.0f, 0.0f}, {-0.5f, 0.25f, 1.0f, 0.0f},
      {-0.5f, -0.25f, 1.0f, 1.0f}, {-1.0f, -0.25f, 0.0f, 1.0f}};
   struct ram_write *write = &frame_writes[0][k];
   u32 i;

   write->address = KEPT_ADDR;
   write->size    = 64 * 64 * 2;
   write->data    = random_bytes(write->size, k + 0x20000);
   frame_nwrites[k]++;

   if (k % KEPT_FRAMES == 0)
      bpw(0x66, 0x1000);
   bpw(0x81, 0);
   bpw(0x85, 0);
   bpw(0x89, 63 | (63 << 10) | (5 << 20));
   bpw(0x8d, 0x400 | (3 << 15) | (3 << 18));
   bpw(0x91, 0x4400 | (3 << 15) | (3 << 18));
   bpw(0x95, KEPT_ADDR >> 5);
   bpw(0x30, 63);
   bpw(0x31, 63);
   bpw(0x00, 0x11);
   bpw(0x28, 1 | (1 << 6) | (0x3f << 12) | (7 << 19));
   bpw(0xc0, 0xfff8);
   bpw(0xc1, 0xffc0);
   bpw(0xf6, 1 << 2);
   bpw(0xf7, 2 | (3 << 2));
   bpw(0x40, 0);
   bpw(0x41, 0x18);
   bpw(0xf3, (7 << 16) | (7 << 19));
   xf1(0x1008, 1 | (1 << 4));
   xf1(0x103f, 1);
   xf1(0x1040, 5 << 7);
   cpw(0x60, 1);
   cpw(0x71, 1 | (4 << 1) | (1 << 13) | (5 << 14) | (1 << 21) | (4 << 22) | (1u << 30));
   put8(0x81);
   be16(4);
   for (i = 0; i < 4; i++)
   {
      be32(f32(quad[i][0]));
      be32(f32(quad[i][1]));
      be32(f32(0.0f));
      be32(0xffffffffu);
      be32(f32(quad[i][2]));
      be32(f32(quad[i][3]));
   }
   cpw(0x60, 0);
   xf1(0x1008, 1);
   xf1(0x103f, 0);
   bpw(0xf6, 0);
   bpw(0xf7, 0);
}

/* FRAME_BITS squares from the top left, white for a one */
#define FRAME_BITS 12

static void frame_number(u32 k)
{
   u32 i;
   bpw(0x00, 0x10);
   bpw(0x28, bp[0x28]);
   bpw(0xc0, 0xfffa);
   bpw(0xc1, 0xffd0);
   bpw(0x40, 0);
   bpw(0x41, 0x18);
   bpw(0xf3, (7 << 16) | (7 << 19));
   /* VAT 2: position float xyz, colour rgba8888 */
   cpw(0x72, 1 | (4 << 1) | (1 << 13) | (5 << 14) | (1u << 30));
   put8(0x82);
   be16(4 * FRAME_BITS);
   for (i = 0; i < FRAME_BITS; i++)
   {
      const float x0 = (float)(i * 16) / 320.0f - 1.0f, x1 = (float)(i * 16 + 16) / 320.0f - 1.0f;
      const float y0 = 1.0f, y1 = 1.0f - 16.0f / 240.0f;
      const u32 c = (k >> i) & 1 ? 0xffffffffu : 0x000000ffu;
      be32(f32(x0)); be32(f32(y0)); be32(f32(0.0f)); be32(c);
      be32(f32(x1)); be32(f32(y0)); be32(f32(0.0f)); be32(c);
      be32(f32(x1)); be32(f32(y1)); be32(f32(0.0f)); be32(c);
      be32(f32(x0)); be32(f32(y1)); be32(f32(0.0f)); be32(c);
   }
}

static int motion;

/* the band that moves: three quads, translated through position matrix 0,
 * then the matrix back to identity */
static void motion_band(u32 k)
{
   const float tx = (float)(k % 16) * (16.0f / 320.0f);
   u32 m[12];
   u32 i;
   memcpy(m, xfmem, sizeof(m));
   m[3] = f32(tx);
   xfw(0x0000, m, 12);
   bpw(0x40, 1 | (7 << 1) | 0x10); /* always, updated */
   put8(0x82);
   be16(12);
   for (i = 0; i < 3; i++)
   {
      const float x0 = -0.9f, x1 = -0.6f;
      const float y0 = 0.5f - (float)i * 0.3f, y1 = y0 - 0.25f;
      be32(f32(x0)); be32(f32(y0)); be32(f32(-0.5f)); be32(0xffffffffu);
      be32(f32(x1)); be32(f32(y0)); be32(f32(-0.5f)); be32(0xffffffffu);
      be32(f32(x1)); be32(f32(y1)); be32(f32(-0.5f)); be32(0xffffffffu);
      be32(f32(x0)); be32(f32(y1)); be32(f32(-0.5f)); be32(0xffffffffu);
   }
   bpw(0x40, 0);
   xfw(0x0000, xfmem, 12);
}

#define RANDOM_FRAMES 16
#define RANDOM_DRAWS 32
static int random_draws;
static u32 random_seed = 12345;
static u32 random_state;

static u32 below(u32 n)
{
   random_state ^= random_state << 13;
   random_state ^= random_state >> 17;
   random_state ^= random_state << 5;
   return (random_state >> 4) % n;
}

/* a register set to v, or one time in three to what it was */
static void random_bp(u32 reg, u32 v)
{
   static u32 last[256];
   if (below(3))
      last[reg] = v;
   bpw(reg, last[reg]);
}

/* the same of XF's, from 0x1000 on */
static void random_xf(u32 reg, u32 v)
{
   static u32 last[0x60];
   if (below(3))
      last[reg - 0x1000] = v;
   xf1(reg, last[reg - 0x1000]);
}

/* n words of XF memory, each from -1 to 1 */
static void random_floats(u32 address, u32 n)
{
   u32 v[16], i;
   for (i = 0; i < n; i++)
      v[i] = f32((float)below(200) / 100.0f - 1.0f);
   xfw(address, v, n);
}

/* one thing of the state */
static void random_register(void)
{
   u32 v[12], a, b, c;
   switch (below(32))
   {
      case 0: /* the lighting channels, and their colours */
         a = below(4);
         random_xf(0x100e + a, below(2) ? 1 : below(0x8000));
         break;
      case 1:
         a = below(4);
         random_xf(0x100a + a, below(0x7fffffff));
         break;
      case 2:
         random_xf(0x1012, below(2));
         break;
      case 3: /* the texture coordinates */
         a = below(3);
         b = below(4) << 1;
         /* of the lights and the first coordinate, or of a colour */
         if (a && !below(3))
            b = ((1 + below(3)) << 4) | (below(3) << 15);
         random_xf(0x1040 + a, b | ((below(3) ? 5 : below(2)) << 7));
         break;
      case 4:
         a = below(3);
         b = below(61);
         random_xf(0x1050 + a, b | (below(2) << 8));
         break;
      case 5:
         xfw(0x101a, &xfregs[0x1a], 6);
         break;
      case 6:
         xfw(0x1020, &xfregs[0x20], 7);
         break;
      case 7: /* the combiners */
      case 8:
      case 9:
      case 10:
         a = below(6);
         random_bp(0xc0 + a, below(0xffffff));
         break;
      case 11: /* the indirect ones, with the matrices and the kinds there are */
         a = below(3);
         b = below(0x200) | (below(4) << 9);
         c = below(3) << 11;
         random_bp(0x10 + a, below(3) ? b | c | (below(256) << 13) : 0);
         break;
      case 12:
         a = below(2);
         b = below(3) << 3;
         c = below(16) << 6;
         random_bp(0x28 + a, b | c | (below(16) << 18));
         break;
      case 13:
         random_bp(0x27, below(0x1000));
         break;
      case 14: /* depth, blending, the constant alpha and the EFB's format */
         a = below(2);
         random_bp(0x40, a | (7 << 1) | (below(2) << 4));
         break;
      case 15:
         a = below(8);
         random_bp(0x41, 0x18 | a | (below(64) << 5));
         break;
      case 16:
         random_bp(0x42, below(0x200));
         break;
      case 17:
         a = below(2);
         random_bp(0x43, a | (below(2) << 6));
         break;
      case 18: /* the alpha test */
         a = below(65536);
         b = below(2) ? 7 : below(8);
         c = below(2) ? 7 : below(8);
         random_bp(0xf3, a | (b << 16) | (c << 19) | (below(4) << 22));
         break;
      case 19: /* the depth texture */
         a = below(3);
         random_bp(0xf5, a | (below(3) << 2));
         break;
      case 20: /* the constants' selection and the swaps */
         a = below(8);
         random_bp(0xf6 + a, below(0xffffff));
         break;
      case 21: /* fog */
         random_bp(0xf1, below(0x1000000));
         break;
      case 22:
         random_bp(0xe8, below(0x800));
         break;
      case 23:
         a = below(3);
         random_bp(0xee + a, below(0xffffff));
         break;
      case 24:
         random_bp(0xf2, below(0xffffff));
         break;
      case 25: /* the TEV's colours */
         a = below(8);
         bpw(0xe0 + a, below(0xffffff));
         break;
      case 26: /* a light: its colour, and where it is */
         a = 0x600 + 16 * below(3);
         xf1(a + 3, below(0x7fffffff));
         random_floats(a + 4, 12);
         break;
      case 27: /* matrices */
         a = below(61);
         random_floats(0x500 + 4 * a, 12);
         break;
      case 28:
         a = below(4);
         random_floats(0x400 + 3 * a, 9);
         break;
      case 29:
         a = below(9);
         random_bp(0x06 + a, below(0xffffff));
         break;
      case 30:
         a = below(2);
         random_bp(0x25 + a, below(0xffff));
         break;
      default:
         memset(v, 0, sizeof(v));
         v[0] = v[5] = v[10] = f32(1.0f);
         v[3] = f32((float)below(5) / 10.0f);
         xfw(4 * 60, v, 12);
         break;
   }
}

static void random_frame(u32 k)
{
   static const u32 cleared[6] = {0x40, 0x42, 0x43, 0xe8, 0xf1, 0xf5};
   u32 texgens = 1, channels = 1, stages = 0, indirect = 0, normal = 0, color0 = 1, color1 = 0;
   u32 d, i;
   random_state = random_seed * 100003 + k * 7919 + 1;
   /* VAT 1: float position, normal and coordinates, both colours rgba8888 */
   cpw(0x71, 1 | (4 << 1) | (4 << 10) | (1 << 13) | (5 << 14) | (1 << 17) | (5 << 18) | (1 << 21)
         | (4 << 22) | (1u << 30));
   cpw(0x60, 1);
   cpw(0x50, (1 << 9) | (1 << 13));
   xf1(0x1008, 1 | (1 << 4));
   xf1(0x103f, texgens);
   xf1(0x1040, 5 << 7);
   cpw(0x30, 60 << 6);
   xf1(0x1018, 60 << 6);
   bpw(0x28, 1 << 6);
   /* the texture is the first frame's */
   bpw(0x80, 0);
   bpw(0x84, 0);
   bpw(0x88, 63 | (63 << 10) | (4 << 20));
   bpw(0x94, RAM_TEX_ADDR(0) >> 5);
   bpw(0x30, 63);
   bpw(0x31, 63);
   for (d = 0; d < RANDOM_DRAWS; d++)
   {
      u32 m[12], n = below(6);
      memset(m, 0, sizeof(m));
      m[0] = m[5] = m[10] = f32(1.0f);
      m[3] = f32(((float)below(3) - 1.0f) / 3.0f);
      m[7] = f32(((float)below(3) - 1.0f) / 3.0f);
      xfw(0, m, 12);
      while (n--)
         random_register();
      if (!below(6))
      {
         texgens = below(3);
         xf1(0x103f, texgens);
      }
      if (!below(6))
      {
         channels = below(3);
         xf1(0x1009, channels);
      }
      if (!below(4))
         stages = below(3);
      if (!below(4))
         indirect = below(5);
      if (!below(3))
      {
         normal = below(2);
         color0 = below(2);
         color1 = below(2);
         xf1(0x1008, (color0 + color1) | (normal << 2) | (1 << 4));
         cpw(0x50, (1 << 9) | (normal << 11) | (color0 << 13) | (color1 << 15));
      }
      /* now and then culled, or with the depth of the triangle before */
      n = below(4) ? 0 : below(3) << 14;
      n |= below(16) ? 0 : 1u << 19;
      /* no indirect stages without a coordinate, which there is no telling what they do with */
      bpw(0x00, n | texgens | (channels << 4) | (stages << 10) | ((texgens ? indirect : 0) << 16));
      put8(below(3) ? 0x99 : 0xb9);
      be16(24);
      for (i = 0; i < 24; i++)
      {
         be32(f32((float)(i / 2) * 0.02f));
         be32(f32(i & 1 ? 0.1f : 0.0f));
         be32(f32(0.0f));
         for (n = 0; n < 3 * normal; n++)
            be32(f32((float)below(200) / 100.0f - 1.0f));
         for (n = 0; n < color0 + color1; n++)
            be32(below(0x7fffffff));
         be32(f32((float)i / 24.0f));
         be32(f32(i & 1 ? 1.0f : 0.0f));
      }
   }
   /* and back, for what the next frame draws first */
   for (i = 0; i < 16; i++)
      bpw(0x10 + i, 0);
   for (i = 0; i < 6; i++)
      bpw(cleared[i], 0);
   cpw(0x30, 0);
   cpw(0x50, cp[0x50]);
   cpw(0x60, 0);
   xf1(0x1008, 1);
   xf1(0x1009, 1);
   xf1(0x1012, 0);
   xf1(0x1018, 0);
   xf1(0x103f, 0);
   xf1(0x1040, 5 << 7);
   xfw(0x0000, xfmem, 12);
}

#define TEXTURE_FRAMES 64
#define CUT_FRAMES 240
#define CUT_FRAME 24
static int textures;
/* the textures are copies */
static int copies;
/* or meshes instead */
static int vertices;
/* or what the TEV makes of cells */
static int tevs;
/* or what is made of theirs and of what is there */
static int pixels;
/* or which pixels primitives are of */
static int shapes;
/* or how a picture is copied to the XFB */
static int xfbs;
/* or which lines of it a field has */
static int fields;

/* apart from what ram_texture_draw writes; four frames' beside each other */
#define DRAW_TEX_ADDR(k, d) (0x00a00000u + ((k) % 4 * TEXTURE_DRAWS + (d)) * 0x10000u)
#define DRAW_TLUT_ADDR(k, d) (0x00e00000u + ((k) % 4 * TEXTURE_DRAWS + (d)) * 0x8000u)

/* A level of width by height texels, in whole blocks, in bytes */
static u32 level_bytes(const u32 *t, u32 width, u32 height)
{
   const u32 block_width = t[1] == 4 || t[1] == 8 ? 8 : 4;
   const u32 block_height = t[1] == 4 ? 8 : 4;
   width = (width + block_width - 1) / block_width * block_width;
   height = (height + block_height - 1) / block_height * block_height;
   return width * height * t[1] / 8;
}

/* One colour all over: a texel's bytes over and over */
static void one_color(const u32 *t, u8 *p, u32 bytes)
{
   u8 texel[4];
   u32 i;
   for (i = 0; i < 4; i++)
      texel[i] = (u8)below(256);
   if (t[1] == 4)
      texel[0] = (u8)((texel[0] & 15) * 17);
   for (i = 0; i < bytes; i++)
   {
      if (t[0] == 14) /* CMPR: two colours, and all of the first */
         p[i] = i % 8 < 4 ? texel[i % 4] : 0;
      else if (t[1] == 32) /* RGBA8: a line of alpha and red, and one of green and blue */
         p[i] = texel[(i / 32 % 2) * 2 + i % 2];
      else
         p[i] = texel[t[1] == 16 ? i % 2 : 0];
   }
}

/* A texture unit's registers, and one TEV stage of its texture's colour, or of its alpha */
static void texture_state(u32 map, u32 mode0, u32 mode1, u32 format, u32 width, u32 height,
      u32 address, u32 alpha_shown)
{
   const u32 regs = map < 4 ? 0x80 + map : 0xa0 + map - 4;
   bpw(regs, mode0);
   bpw(regs + 4, mode1);
   bpw(regs + 8, (width - 1) | ((height - 1) << 10) | (format << 20));
   bpw(regs + 0x14, address >> 5);
   bpw(0x30, width - 1);
   bpw(0x31, height - 1);
   bpw(0x28, map | (1 << 6) | (0x3f << 12) | (7 << 19));
   bpw(0xc0, 0xfff8);
   bpw(0xc1, 0xffc0);
   bpw(0xf6, alpha_shown ? 3 | (3 << 2) : 1 << 2);
   bpw(0xf7, alpha_shown ? 3 | (3 << 2) : 2 | (3 << 2));
}

/* The d-th of the sixteen, in rows of four */
static void texture_quad(u32 d, float s0, float t0, float s1, float t1)
{
   const u32 x = d % 4, y = d / 4;
   u32 i;
   put8(0x81);
   be16(4);
   for (i = 0; i < 4; i++)
   {
      const u32 right = i == 1 || i == 2, bottom = i >= 2;
      be32(f32((float)(x + right) * 0.5f - 1.0f));
      be32(f32(1.0f - (float)(y + bottom) * 0.5f));
      be32(f32(0.0f));
      be32(0xffffffffu);
      be32(f32(right ? s1 : s0));
      be32(f32(bottom ? t1 : t0));
   }
}

/* The palette into TMEM, to where the unit then reads it from */
static void texture_palette(u32 map, u32 address, u32 entries, u32 format, u32 place)
{
   bpw(0x64, address >> 5);
   bpw(0x65, place | ((entries * 2 / 32) << 10));
   bpw((map < 4 ? 0x98 + map : 0xb8 + map - 4), place | (format << 10));
}

static void texture_rectangle(u32 k, u32 d)
{
   const u32 *t = ram_tex[below(RAM_TEX_CHOICES)];
   const u32 entries = t[0] == 8 ? 16 : t[0] == 9 ? 256 : t[0] == 10 ? 16384 : 0;
   const u32 map = below(8);
   const u32 mipmapped = below(2), alpha_shown = below(3) == 0;
   u32 width = 1u << below(8), height = 1u << below(8), wrap = below(3) | (below(3) << 2);
   u32 levels = 1, bytes = 0, seed, i, mode0, mode1;
   float texel, s0, t0, s1, t1;
   u8 *p;

   /* no power of two: only to clamp */
   if (!mipmapped && !below(4))
   {
      width = 1 + below(100);
      height = 1 + below(100);
      wrap = 0;
   }
   if (mipmapped)
   {
      width = height = 8u << below(4);
      while ((width >> levels) && below(5))
         levels++;
   }
   while (level_bytes(t, width, height) * 3 / 2 > 0x10000)
      height = (height + 1) / 2;
   if (mipmapped)
      width = height;

   for (i = 0; i < levels; i++)
      bytes += level_bytes(t, width >> i, height >> i);
   seed = below(0x10000000);
   p = random_bytes(bytes, seed);
   frame_writes[2 * d][k].address = DRAW_TEX_ADDR(k, d);
   frame_writes[2 * d][k].data = p;
   frame_writes[2 * d][k].size = bytes;
   if (mipmapped)
   {
      for (i = 0; i < levels; i++)
      {
         const u32 n = level_bytes(t, width >> i, height >> i);
         one_color(t, p, n);
         p += n;
      }
   }
   frame_nwrites[k]++;
   if (entries)
   {
      frame_writes[2 * d + 1][k].address = DRAW_TLUT_ADDR(k, d);
      /* one as long as the texture is the same bytes: a cache is not to mix up two such pairs */
      if (entries * 2 != bytes)
         seed = below(0x10000000);
      frame_writes[2 * d + 1][k].data = random_bytes(entries * 2, seed);
      frame_writes[2 * d + 1][k].size = entries * 2;
      /* the palette into TMEM, the smaller ones to one of eight places */
      i = entries > 256 ? 0 : below(8);
      texture_palette(map, DRAW_TLUT_ADDR(k, d), entries, t[2], i);
      frame_nwrites[k]++;
   }

   /* the wraps, the filters, and the bias of the level, in quarters of one */
   mode0 = wrap | (below(2) << 4) | (below(2) << 7) | (below(2) << 8);
   mode1 = 0;
   if (mipmapped)
   {
      mode0 |= (below(3) << 5) | (((below(9) - 4) * 8 & 0xff) << 9);
      mode1 = (levels - 1) << 12;
      if (levels > 1 && !below(3))
         mode1 |= below(levels) << 4;
   }
   texture_state(map, mode0, mode1, t[0], width, height, DRAW_TEX_ADDR(k, d), alpha_shown);

   /* from below the first texel to past the last; a mipmap shrunk to between two levels */
   if (mipmapped)
      texel = 1.0f / (1.25f * (float)(1u << below(5)));
   else
      texel = 3.0f + (float)below(40) / 4.0f;
   s0 = (float)below(48) / 16.0f - 1.5f;
   t0 = (float)below(48) / 16.0f - 1.5f;
   s1 = s0 + 160.0f / (texel * (float)width);
   t1 = t0 + 120.0f / (texel * (float)height);
   texture_quad(d, s0, t0, s1, t1);
}

/* What the rectangles are drawn with: one texture coordinate, through matrix 0, and VAT 1 */
static void textures_begin(void)
{
   bpw(0x00, 0x11);
   bpw(0x40, 0);
   bpw(0x41, 0x18);
   bpw(0xf3, (7 << 16) | (7 << 19));
   xf1(0x1008, 1 | (1 << 4));
   xf1(0x103f, 1);
   xf1(0x1040, 5 << 7);
   cpw(0x71, 1 | (4 << 1) | (1 << 13) | (5 << 14) | (1 << 21) | (4 << 22) | (1u << 30));
   cpw(0x50, (1 << 9) | (1 << 13));
   cpw(0x60, 1);
}

static void textures_end(void)
{
   cpw(0x60, 0);
   xf1(0x1008, 1);
   xf1(0x103f, 0);
   bpw(0xf6, 0);
   bpw(0xf7, 0);
}

static void textures_frame(u32 k)
{
   u32 d;
   random_state = random_seed * 100003 + k * 7919 + 1;
   textures_begin();
   for (d = 0; d < TEXTURE_DRAWS; d++)
      texture_rectangle(k, d);
   textures_end();
}

/* The picture the copies are taken of: cells of a colour, an alpha and a depth each */
#define CELL 16
#define CELLS_ACROSS (640 / CELL)
#define CELLS_DOWN (480 / CELL)

static void copy_source(u32 size)
{
   /* the vertices' z as it is */
   static const float proj_z[2] = {1.0f, 0.0f};
   const u32 across = 640 / size, down = 480 / size;
   u32 z[2], cell, i;

   z[0] = f32(proj_z[0]);
   z[1] = f32(proj_z[1]);
   xfw(0x1024, z, 2);
   bpw(0x00, 0x10);
   bpw(0x28, bp[0x28]);
   bpw(0xc0, 0xfffa);
   bpw(0xc1, 0xffd0);
   bpw(0x40, 1 | (7 << 1) | 0x10);
   bpw(0x41, 0x18);
   bpw(0xf3, (7 << 16) | (7 << 19));
   cpw(0x72, 1 | (4 << 1) | (1 << 13) | (5 << 14) | (1u << 30));
   put8(0x82);
   be16(4 * across * down);
   for (cell = 0; cell < across * down; cell++)
   {
      const u32 color = below(0x10000) | (below(0x10000) << 16);
      /* in the middle of 16, for no renderer's rounding to change more than the lowest bits */
      const u32 depth = f32((float)(below(1u << 20) * 16 + 8) / 16777215.0f - 1.0f);
      for (i = 0; i < 4; i++)
      {
         const u32 x = cell % across + (i == 1 || i == 2);
         const u32 y = cell / across + (i >= 2);
         be32(f32((float)(x * size) / 320.0f - 1.0f));
         be32(f32(1.0f - (float)(y * size) / 240.0f));
         be32(depth);
         be32(color);
      }
   }
   xfw(0x1024, &xfregs[0x24], 2);
}

/* A palette where entries next to each other are nearly the same: an index a step off is no other
 * colour */
static u8 *ramp_palette(u32 entries, u32 format)
{
   u8 *p = (u8 *)malloc(entries * 2);
   u32 i;
   if (!p)
   {
      fprintf(stderr, "gxgen: out of memory\n");
      exit(1);
   }
   for (i = 0; i < entries; i++)
   {
      const u32 v = i * 255 / (entries - 1);
      u32 texel;
      if (format == 0) /* IA8 */
         texel = ((255 - v) << 8) | v;
      else if (format == 1) /* RGB565 */
         texel = ((v >> 3) << 11) | ((v >> 2) << 5) | ((255 - v) >> 3);
      else /* RGB5A3, opaque */
         texel = 0x8000 | ((v >> 3) << 10) | ((v >> 3) << 5) | ((255 - v) >> 3);
      p[i * 2] = (u8)(texel >> 8);
      p[i * 2 + 1] = (u8)texel;
   }
   return p;
}

/* One of the sixteen copies: how its texture is drawn after them all */
struct copied
{
   u32 width;
   u32 height;
   u32 format;
   u32 palette_format;
   u32 is_depth;
};

#define BIG_SIZE 128

/* The registers of a copy of width by height texels from a place set by chance */
static void copy_part(const u32 *c, u32 width, u32 height, u32 half, u32 gamma, u32 address,
      u32 across, u32 pixel_format)
{
   const u32 *filter = copy_filter[below(3) ? 0 : below(COPY_CHOICES)];
   /* the copy's format field: the real format rotated right by one */
   const u32 tpf = c[0] < 8 ? c[0] * 2 : (c[0] - 8) * 2 + 1;
   const u32 clear = below(6) == 0;
   const u32 x = below((640 - width * (1 + half)) / 2) * 2;
   const u32 y = below((480 - height * (1 + half)) / 2) * 2;

   bpw(0x49, x | (y << 10));
   bpw(0x4a, (width * (1 + half) - 1) | ((height * (1 + half) - 1) << 10));
   bpw(0x4b, address >> 5);
   bpw(0x4d, across / 32);
   bpw(0x53, filter[0] | (filter[1] << 6) | (filter[2] << 12) | (filter[3] << 18));
   bpw(0x54, filter[4] | (filter[5] << 6) | (filter[6] << 12));
   if (c[2])
      bpw(0x43, 3); /* the depth buffer, Z24 */
   bpw(0x52, below(4) | (tpf << 3) | (gamma << 7) | (half << 9) | (clear << 11) | (c[1] << 15)
         | (1u << 16));
   if (c[2])
      bpw(0x43, pixel_format);
}

/* A copy set by chance, alone, or up to three into a texture in RAM, over each other or not */
static void copy_texture(u32 k, u32 d, u32 pixel_format, struct copied *out)
{
   const u32 choice = below(TEX_COPY_CHOICES);
   const u32 *c = tex_copy[choice];
   const u32 indices = below(3) == 0;
   /* Where a texel's low bits end up above others, what makes them by rounding is left out */
   const u32 exact = choice >= TEX_COPY_CHOICES - TEX_COPY_REINTERPRETED || (indices && c[3] >= 3);
   const u32 gamma = below(3) || exact ? 0 : below(3);
   /* and of the four depths it takes one or the middle of them, by renderer */
   const u32 half = !exact && !c[2] && below(3) == 0;
   const u32 inside = below(4) == 0;
   const u32 bits = c[3] == 0 ? 4 : c[3] < 3 ? 8 : c[3] < 6 ? 16 : 32;
   const u32 block_width = bits <= 8 ? 8 : 4, block_height = bits == 4 ? 8 : 4;
   const u32 block_bytes = bits == 32 ? 64 : 32;
   u32 width = (1 + below(12)) * 8, height = (1 + below(12)) * 8;
   const u32 address = DRAW_TEX_ADDR(k, d);
   u32 across, entries = 0, parts;

   /* no whole blocks */
   if (!inside && !below(4))
   {
      width = 1 + below(96);
      height = 1 + below(96);
   }
   out->width = width;
   out->height = height;
   out->format = c[3];
   out->palette_format = below(3);
   out->is_depth = c[2];
   if (inside)
      out->width = out->height = BIG_SIZE;
   if (bits < 32 && indices)
   {
      /* read as the indices of a palette */
      out->format = bits == 4 ? 8 : bits == 8 ? 9 : 10;
      entries = bits == 4 ? 16 : bits == 8 ? 256 : 16384;
   }

   if (inside)
   {
      const u32 bytes = BIG_SIZE * BIG_SIZE * bits / 8;
      frame_writes[2 * d][k].address = address;
      frame_writes[2 * d][k].data = (u8 *)malloc(bytes);
      if (!frame_writes[2 * d][k].data)
      {
         fprintf(stderr, "gxgen: out of memory\n");
         exit(1);
      }
      /* not 0, which is also what RAM has of a copy that is not written there */
      memset(frame_writes[2 * d][k].data, (int)below(255) + 1, bytes);
      frame_writes[2 * d][k].size = bytes;
      frame_nwrites[k]++;
   }
   if (entries)
   {
      frame_writes[2 * d + 1][k].address = DRAW_TLUT_ADDR(k, d);
      frame_writes[2 * d + 1][k].data = ramp_palette(entries, out->palette_format);
      frame_writes[2 * d + 1][k].size = entries * 2;
      frame_nwrites[k]++;
   }
   across = (out->width + block_width - 1) / block_width * block_bytes;
   if (!inside)
   {
      copy_part(c, width, height, half, gamma, address, across, pixel_format);
      return;
   }
   for (parts = 1 + below(3); parts; parts--)
   {
      u32 to = address + below((BIG_SIZE - width) / block_width + 1) * block_bytes;
      to += below((BIG_SIZE - height) / block_height + 1) * across;
      copy_part(c, width, height, half, gamma, to, across, pixel_format);
      width = (1 + below(12)) * 8;
      height = (1 + below(12)) * 8;
   }
}

static void copies_frame(u32 k)
{
   static struct copied copied[TEXTURE_DRAWS];
   u32 pixel_format, d;

   random_state = random_seed * 100003 + k * 7919 + 1;
   pixel_format = below(2);
   bpw(0x43, pixel_format);
   copy_source(CELL);
   for (d = 0; d < TEXTURE_DRAWS; d++)
      copy_texture(k, d, pixel_format, &copied[d]);
   textures_begin();
   for (d = 0; d < TEXTURE_DRAWS; d++)
   {
      /* Some again the one before, by what its palette is in another format: there the entries next
       * to each other are not alike, so none of a depth, whose lowest bits may be a step off */
      const u32 again = d && copied[d - 1].format >= 8 && !copied[d - 1].is_depth && !below(3);
      const struct copied *c = &copied[d - again];
      const u32 palette_format = (c->palette_format + again) % 3;
      const u32 map = below(8);
      const u32 entries = c->format == 8 ? 16 : c->format == 9 ? 256 : 16384;
      if (c->format >= 8)
         texture_palette(map, DRAW_TLUT_ADDR(k, d - again), entries, palette_format,
               entries > 256 ? 0 : below(8));
      texture_state(map, 0, 0, c->format, c->width, c->height, DRAW_TEX_ADDR(k, d - again),
            below(3) == 0);
      texture_quad(d, 0.0f, 0.0f, 1.0f, 1.0f);
   }
   textures_end();
}

/* ---- vertices */

/* The attributes, in the order a vertex has them after its matrix indices */
enum
{
   ATTR_POSITION,
   ATTR_NORMAL,
   ATTR_COLOR,
   ATTR_TEX = ATTR_COLOR + 2,
   ATTRS = ATTR_TEX + 8
};

/* A rectangle's cells, of 20 by 20 pixels */
#define MESH_ACROSS 8
#define MESH_DOWN 6
#define MESH_CELLS (MESH_ACROSS * MESH_DOWN)
#define MESH_POINTS ((MESH_ACROSS + 1) * (MESH_DOWN + 1))
#define MESH_RAM 0x2000u
/* the ramp the texture coordinates are shown with */
#define RAMP_ADDR 0x00f80000u
#define RAMP_SIZE 64
#define RAMP_BYTES (RAMP_SIZE * RAMP_SIZE * 2)

/* How a rectangle's vertices have an attribute */
struct attribute
{
   u32 kind;   /* 0 not at all, 1 direct, 2 and 3 by an index of 8 or 16 bits */
   u32 count;  /* its elements */
   u32 format; /* 0 to 4: u8, s8, u16, s16 and float; a colour's own */
   u32 frac;   /* the bits below the point */
   u32 size;   /* bytes */
   u32 index3; /* a normal, a tangent and a binormal by an index each */
   u32 first;  /* the index of its first */
   u8 *data;   /* what is indexed, or is put in the vertices: cell after cell, or point */
};

static u32 element_size(u32 format)
{
   return format < 2 ? 1 : format < 4 ? 2 : 4;
}

static void store_element(u8 *p, u32 format, u32 v)
{
   const u32 size = element_size(format);
   u32 i;
   for (i = 0; i < size; i++)
      p[i] = (u8)(v >> (8 * (size - 1 - i)));
}

static float random_float(float limit)
{
   return ((float)below(2001) / 1000.0f - 1.0f) * limit;
}

static void random_row(u32 row, float x, float y, float z, float w)
{
   u32 v[4];
   v[0] = f32(x);
   v[1] = f32(y);
   v[2] = f32(z);
   v[3] = f32(w);
   xfw(row * 4, v, 4);
}

/* A row that makes a coordinate, and one that makes what it is divided by: nowhere near 0, or 0,
 * which is a case of its own */
static void random_coordinate_row(u32 row)
{
   random_row(row, random_float(1.0f), random_float(1.0f), random_float(1.0f), random_float(1.0f));
}

static void random_divisor_row(u32 row)
{
   if (below(8))
      random_row(row, random_float(0.1f), random_float(0.1f), random_float(0.1f), 3.0f);
   else
      random_row(row, 0.0f, 0.0f, 0.0f, 0.0f);
}

static void random_attribute(struct attribute *a, u32 attribute, u32 present)
{
   memset(a, 0, sizeof(*a));
   if (!present)
      return;
   a->kind = 1 + below(3);
   if (attribute == ATTR_COLOR || attribute == ATTR_COLOR + 1)
   {
      static const u32 sizes[6] = {2, 3, 4, 2, 3, 4};
      a->format = below(6);
      a->size = sizes[a->format];
      a->count = a->format >= 3;
   }
   else
   {
      static const u32 normal_formats[3] = {1, 3, 4};
      a->format = attribute == ATTR_NORMAL ? normal_formats[below(3)] : below(5);
      if (attribute == ATTR_POSITION)
      {
         a->count = 2 + below(2);
         a->frac = a->format < 2 ? below(4) : below(9);
      }
      else if (attribute == ATTR_NORMAL)
      {
         a->count = below(2) ? 9 : 3;
         a->frac = a->format == 1 ? 6 : 14;
         a->index3 = a->count == 9 && a->kind > 1 && below(2);
      }
      else
      {
         a->count = 1 + below(2);
         a->frac = (a->format < 2 ? 6 : 14) + below(3);
      }
      a->size = a->count * element_size(a->format);
   }
   a->first = a->kind == 1 ? 0 : a->kind == 2 ? below(60) : below(1000);
}

/* What the cells or points have of it: the position is the point's of the grid, all else is set by
 * chance */
static void attribute_data(struct attribute *a, u32 attribute, u32 no_length)
{
   const u32 n = attribute == ATTR_POSITION ? MESH_POINTS : MESH_CELLS;
   u32 i, e;
   if (!a->kind)
      return;
   a->data = (u8 *)calloc(n, a->size);
   if (!a->data)
   {
      fprintf(stderr, "gxgen: out of memory\n");
      exit(1);
   }
   for (i = 0; i < n; i++)
   {
      u8 *p = a->data + i * a->size;
      if (no_length && attribute == ATTR_NORMAL && below(3) == 0)
         continue;
      if (attribute == ATTR_COLOR || attribute == ATTR_COLOR + 1)
      {
         for (e = 0; e < a->size; e++)
            p[e] = (u8)below(256);
         continue;
      }
      for (e = 0; e < a->count; e++, p += element_size(a->format))
      {
         float value;
         u32 whole;
         if (attribute == ATTR_POSITION)
            value = (float)(e == 0 ? i % (MESH_ACROSS + 1) : e == 1 ? i / (MESH_ACROSS + 1) :
                                                                      below(8));
         else if (attribute == ATTR_NORMAL)
            /* of some length */
            value = e % 4 == 0 ? (below(2) ? 0.5f : -0.5f) : random_float(1.0f);
         else
            value = random_float(1.0f) * 2.0f;
         if (a->format == 0 || a->format == 2)
            value = value < 0.0f ? -value : value;
         if (a->format == 4)
            whole = f32(value);
         else
         {
            const float limit = a->format == 0 ? 255.0f : a->format == 1 ? 127.0f :
                  a->format == 2 ? 65535.0f : 32767.0f;
            value *= (float)(1u << a->frac);
            value = value > limit ? limit : value < -limit ? -limit : value;
            whole = (u32)(int)value;
         }
         store_element(p, a->format, whole);
      }
   }
}

/* One of a vertex's attributes, or its index */
static void put_attribute(const struct attribute *a, u32 i)
{
   u32 n;
   if (a->kind == 1)
      put(a->data + i * a->size, a->size);
   else if (a->kind)
   {
      for (n = 0; n < (a->index3 ? 3u : 1u); n++)
      {
         if (a->kind == 2)
            put8(a->first + i);
         else
            be16(a->first + i);
      }
   }
}

static void random_light(u32 i)
{
   /* A direction is of length 1, as games have it: the GPU renderers make it that, and the software
    * one takes it as it is. */
   static const float directions[5][4] = {{2.0f, 3.0f, 6.0f, 7.0f}, {1.0f, 4.0f, 8.0f, 9.0f},
      {4.0f, 4.0f, 7.0f, 9.0f}, {2.0f, 6.0f, 9.0f, 11.0f}, {6.0f, 6.0f, 7.0f, 11.0f}};
   const float *direction = directions[below(5)];
   const u32 turn = below(3);
   u32 v[13], n;
   v[0] = below(0x10000) | (below(0x10000) << 16);
   for (n = 1; n < 4; n++)
      v[n] = f32(random_float(1.0f));
   /* what the light is divided by: not near 0 */
   v[4] = f32(1.0f + random_float(0.5f));
   v[5] = f32((float)below(100) / 100.0f);
   v[6] = f32((float)below(100) / 100.0f);
   for (n = 7; n < 10; n++)
      v[n] = f32(random_float(4.0f));
   for (n = 10; n < 13; n++)
   {
      const float part = direction[(n + turn) % 3] / direction[3];
      v[n] = f32(below(2) ? part : -part);
   }
   xfw(0x603 + 16 * i, v, 13);
}

/* A rectangle of cells whose vertices have all their attributes, formats and matrices set by
 * chance, and which shows one thing XF makes of them */
static void mesh(u32 k, u32 d)
{
   struct attribute attrs[ATTRS];
   u32 lights = below(3) ? below(256) : 1u << below(8);
   u32 matrices[3], tex_matrices[8], cell_matrix[MESH_CELLS], cell_tex_matrix[8][MESH_CELLS];
   u32 index_bits = 0, vcd_lo, vcd_hi = 0, normals, texgens, shown, vat, i, n, c;
   u32 colors, channels, ram = 0, group[3], index_a, index_b;
   /* With normals of no length, and the lights on the points at the top: there no vector has a
    * direction. The numbers are such that the points are where the lights are to the last bit. */
   const u32 no_length = below(6) == 0;
   const u32 perspective = no_length || below(3) == 0, base = below(4);
   const u32 dual = below(3) == 0, triangles = below(3) == 0;
   struct ram_write *write = &frame_writes[2 * d][k];
   u32 v[7];

   /* the vertex */
   for (i = 0; i < ATTRS; i++)
      random_attribute(&attrs[i], i,
            i == ATTR_POSITION || (i < ATTR_TEX ? below(4) != 0 : below(2) == 0));
   /* the second colour is only what it is with the first */
   if (!attrs[ATTR_COLOR].kind)
      attrs[ATTR_COLOR + 1].kind = 0;
   for (i = 0; i < ATTRS; i++)
      attribute_data(&attrs[i], i, no_length);
   normals = attrs[ATTR_NORMAL].kind ? (attrs[ATTR_NORMAL].count == 9 ? 2 : 1) : 0;
   if (below(2))
      index_bits |= 1;
   for (i = 0; i < 8; i++)
      index_bits |= (u32)(below(4) == 0) << (1 + i);

   /* the matrices: three for the positions, whose normal ones are the same of 32, and three rows
    * after each one for the coordinates */
   for (i = 0; i < 3; i++)
   {
      const float left = (float)(d % 4 * 160) / 320.0f - 1.0f;
      const float top = 1.0f - (float)(d / 4 * 120) / 240.0f;
      const float away = no_length ? 1.5f : perspective ? 1.0f + (float)below(100) / 100.0f : 1.0f;
      matrices[i] = base + 10 * i + 32 * below(2);
      random_row(matrices[i], 20.0f / 320.0f * away, 0.0f, 0.0f, left * away);
      random_row(matrices[i] + 1, 0.0f, -20.0f / 240.0f * away, 0.0f, top * away);
      if (perspective)
         random_row(matrices[i] + 2, 0.0f, 0.0f, 0.0f, -away);
      else
         random_row(matrices[i] + 2, random_float(0.2f), random_float(0.2f), random_float(0.2f),
               random_float(1.0f));
      random_coordinate_row(matrices[i] + 3);
      random_coordinate_row(matrices[i] + 4);
      random_divisor_row(matrices[i] + 5);
      for (n = 0; n < 3; n++)
      {
         for (c = 0; c < 3; c++)
            v[c] = f32((n == c ? 1.0f : 0.0f) + random_float(0.4f));
         xfw(0x400 + 3 * ((matrices[i] & 31) + n), v, 3);
      }
   }
   for (i = 0; i < 8; i++)
      tex_matrices[i] = matrices[below(3)] + 3;
   for (c = 0; c < MESH_CELLS; c++)
   {
      cell_matrix[c] = matrices[below(3)];
      for (i = 0; i < 8; i++)
         cell_tex_matrix[i][c] = matrices[below(3)] + 3;
   }
   index_a = matrices[0] | (tex_matrices[0] << 6) | (tex_matrices[1] << 12)
         | (tex_matrices[2] << 18) | (tex_matrices[3] << 24);
   index_b = tex_matrices[4] | (tex_matrices[5] << 6) | (tex_matrices[6] << 12)
         | (tex_matrices[7] << 18);
   cpw(0x30, index_a);
   cpw(0x40, index_b);
   xf1(0x1018, index_a);
   xf1(0x1019, index_b);
   memset(v, 0, sizeof(v));
   v[0] = v[2] = f32(1.0f);
   v[5] = f32(-0.5f);
   v[6] = !perspective;
   xfw(0x1020, v, 7);

   /* the lights and the colours */
   for (i = 0; i < 8; i++)
   {
      random_light(i);
      if (no_length)
      {
         v[0] = f32(((float)(d % 4 * 160 + i * 20) / 320.0f - 1.0f) * 1.5f);
         v[1] = f32((1.0f - (float)(d / 4 * 120) / 240.0f) * 1.5f);
         v[2] = f32(-1.5f);
         xfw(0x60a + 16 * i, v, 3);
      }
   }
   for (i = 0; i < 4; i++)
      xf1(0x100a + i, below(0x10000) | (below(0x10000) << 16));
   for (i = 0; i < 4; i++)
   {
      const u32 lit = below(4) != 0;
      if (!below(3))
         lights = below(256);
      xf1(0x100e + i, below(2) | (lit << 1) | ((lights & 15) << 2) | (below(2) << 6)
            | (below(3) << 7) | (below(4) << 9) | ((lights >> 4) << 11));
   }
   channels = 1 + below(2);
   xf1(0x1009, channels);

   /* the texture coordinates */
   texgens = below(3) ? 1 + below(8) : 0;
   for (i = 0; i < texgens; i++)
   {
      u32 info = (below(2) << 1) | (below(2) << 2), source, type = 0;
      source = below(8);
      /* mostly one the vertices have */
      for (n = 0; n < 8 && !attrs[ATTR_TEX + source].kind && below(16); n++)
         source = (source + 1) % 8;
      source = below(6) == 0 ? 0 : 5 + source;
      if (normals && below(6) == 0)
         source = normals == 2 && below(2) ? 3 + below(2) : 1;
      if (!below(5))
      {
         type = normals == 2 && i ? 1 + below(3) : 2 + below(2);
         source = type == 1 ? 5 : 2;
         if (type == 1)
            info |= (below(i) << 12) | (below(8) << 15);
      }
      xf1(0x1040 + i, info | (type << 4) | (source << 7));
      xf1(0x1050 + i, below(4) * 3 | ((u32)!below(3) << 8));
   }
   xf1(0x103f, texgens);
   xf1(0x1012, dual);
   for (i = 0; i < 4; i++)
   {
      random_coordinate_row(0x140 + 3 * i);
      random_coordinate_row(0x141 + 3 * i);
      random_divisor_row(0x142 + 3 * i);
   }

   /* and what is shown: a colour, its alpha or a texture coordinate */
   shown = texgens && below(2) ? 2 + below(texgens) : below(channels);
   texture_state(0, 2 | (2 << 2) | (1 << 4) | (4 << 5), 0, 4, RAMP_SIZE, RAMP_SIZE, RAMP_ADDR,
         shown < 2 && below(2));
   bpw(0x00, texgens | (channels << 4));
   if (shown < 2)
   {
      bpw(0x28, (shown << 7) | (7 << 19));
      bpw(0xc0, 0xfffa);
      bpw(0xc1, 0xffd0);
   }
   else
   {
      shown -= 2;
      bpw(0x30 + 2 * shown, RAMP_SIZE - 1);
      bpw(0x31 + 2 * shown, RAMP_SIZE - 1);
      bpw(0x28, (shown << 3) | (1 << 6) | (7 << 19));
   }

   /* its format */
   colors = (attrs[ATTR_COLOR].kind != 0) + (attrs[ATTR_COLOR + 1].kind != 0);
   vcd_lo = index_bits | (attrs[ATTR_POSITION].kind << 9) | (attrs[ATTR_NORMAL].kind << 11)
         | (attrs[ATTR_COLOR].kind << 13) | (attrs[ATTR_COLOR + 1].kind << 15);
   for (i = 0, n = 0; i < 8; i++)
   {
      vcd_hi |= attrs[ATTR_TEX + i].kind << (2 * i);
      n += attrs[ATTR_TEX + i].kind != 0;
   }
   cpw(0x50, vcd_lo);
   cpw(0x60, vcd_hi);
   xf1(0x1008, colors | (normals << 2) | (n << 4));
   vat = (attrs[ATTR_POSITION].count == 3) | (attrs[ATTR_POSITION].format << 1)
         | (attrs[ATTR_POSITION].frac << 4) | ((u32)(attrs[ATTR_NORMAL].count == 9) << 9)
         | (attrs[ATTR_NORMAL].format << 10) | (attrs[ATTR_COLOR].count << 13)
         | (attrs[ATTR_COLOR].format << 14) | (attrs[ATTR_COLOR + 1].count << 17)
         | (attrs[ATTR_COLOR + 1].format << 18) | (1u << 30)
         | (attrs[ATTR_NORMAL].index3 << 31);
   group[0] = vat;
   group[1] = 1u << 31;
   group[2] = 0;
   for (i = 0; i < 8; i++)
   {
      /* where the elements, format and fraction of each are; the fifth's is in two registers */
      static const u32 place[8][2] = {{0, 21}, {1, 0}, {1, 9}, {1, 18}, {1, 27}, {2, 5}, {2, 14},
         {2, 23}};
      const struct attribute *a = &attrs[ATTR_TEX + i];
      const u32 bits = (a->count == 2) | (a->format << 1);
      group[place[i][0]] |= bits << place[i][1];
      if (i == 4)
         group[2] |= a->frac;
      else
         group[place[i][0]] |= a->frac << (place[i][1] + 4);
   }
   for (i = 0; i < 3; i++)
      cpw(0x72 + 0x10 * i, group[i]);

   /* the arrays */
   write->address = DRAW_TEX_ADDR(k, d);
   write->data = random_bytes(MESH_RAM, below(0x10000000));
   write->size = MESH_RAM;
   frame_nwrites[k]++;
   for (i = 0; i < ATTRS; i++)
   {
      const u32 bytes = attrs[i].size * (i == ATTR_POSITION ? MESH_POINTS : MESH_CELLS);
      if (attrs[i].kind < 2)
         continue;
      memcpy(write->data + ram, attrs[i].data, bytes);
      cpw(0xa0 + i, write->address + ram - attrs[i].first * attrs[i].size);
      cpw(0xb0 + i, attrs[i].size);
      ram = (ram + bytes + 31) & ~31u;
   }

   put8((triangles ? 0x90 : 0x80) | 2);
   be16(MESH_CELLS * (triangles ? 6 : 4));
   for (c = 0; c < MESH_CELLS; c++)
   {
      static const u32 corners[2][6] = {{0, 1, 2, 3, 0, 0}, {0, 1, 2, 0, 2, 3}};
      for (n = 0; n < (triangles ? 6u : 4u); n++)
      {
         const u32 corner = corners[triangles][n];
         const u32 x = c % MESH_ACROSS + (corner == 1 || corner == 2);
         const u32 y = c / MESH_ACROSS + (corner >= 2);
         if (index_bits & 1)
            put8(cell_matrix[c]);
         for (i = 0; i < 8; i++)
         {
            if (index_bits & (2u << i))
               put8(cell_tex_matrix[i][c]);
         }
         put_attribute(&attrs[ATTR_POSITION], y * (MESH_ACROSS + 1) + x);
         for (i = 1; i < ATTRS; i++)
            put_attribute(&attrs[i], c);
      }
   }
   for (i = 0; i < ATTRS; i++)
      free(attrs[i].data);
}

static void ramp_texture(u32 k)
{
   struct ram_write *write = &frame_writes[1][k];
   u32 i;
   /* the ramp: brighter to the right, and half as much to the bottom */
   write->address = RAMP_ADDR;
   write->data = random_bytes(RAMP_BYTES, 1);
   write->size = RAMP_BYTES;
   frame_nwrites[k]++;
   for (i = 0; i < RAMP_SIZE * RAMP_SIZE; i++)
   {
      /* RGB565, in blocks of four by four */
      const u32 x = i / 16 % (RAMP_SIZE / 4) * 4 + i % 4;
      const u32 y = i / 16 / (RAMP_SIZE / 4) * 4 + i / 4 % 4;
      const u32 v = (x * 2 + y) * 63 / ((RAMP_SIZE - 1) * 3);
      const u32 texel = ((v >> 1) << 11) | (v << 5) | (v >> 1);
      write->data[i * 2] = (u8)(texel >> 8);
      write->data[i * 2 + 1] = (u8)texel;
   }
}

static void vertices_frame(u32 k)
{
   u32 d;

   random_state = random_seed * 100003 + k * 7919 + 1;
   ramp_texture(k);
   bpw(0x40, 0);
   bpw(0x41, 0x18);
   bpw(0xf3, (7 << 16) | (7 << 19));
   for (d = 0; d < TEXTURE_DRAWS; d++)
      mesh(k, d);

   /* and all of it back for the frame's number */
   cpw(0x50, cp[0x50]);
   cpw(0x30, 0);
   cpw(0x40, 0);
   xf1(0x1009, 1);
   xf1(0x100e, 1);
   xf1(0x100f, 1);
   xf1(0x1010, 1);
   xf1(0x1011, 1);
   xf1(0x1012, 0);
   xf1(0x1018, 0);
   xf1(0x1019, 0);
   xfw(0x1020, &xfregs[0x20], 7);
   xfw(0x0000, xfmem, 12);
   textures_end();
}

/* ---- the TEV */

/* the textures there are: of noise, 32 bits a texel */
#define NOISE_TEXTURES 4
#define NOISE_SIZE 64
#define NOISE_BYTES (NOISE_SIZE * NOISE_SIZE * 4)
#define NOISE_ADDR(i) (0x00f80000u + (i) * NOISE_BYTES)
#define TEV_COORDS 3

/* A float in 20 bits: 11 of mantissa, 8 of exponent and the sign */
static u32 f20(float f)
{
   return f32(f) >> 12;
}

/* Fog as the SDK works it out: from start to end, for a view from 1 to away */
static void random_fog(void)
{
   static const u32 types[5] = {2, 4, 5, 6, 7};
   const float away = 2.0f + (float)below(100);
   const float start = (float)below(1000) / 1000.0f * away;
   const float length = (0.05f + (float)below(1000) / 1000.0f) * away;
   const u32 flat = below(2), type = types[below(5)];
   float a, b, c;
   u32 shift = 1, i, k;
   if (!below(3))
   {
      bpw(0xf1, 0);
      return;
   }
   if (flat)
   {
      a = (away - 1.0f) / length;
      b = 0.0f;
      c = (start - 1.0f) / length;
   }
   else
   {
      a = away / ((away - 1.0f) * length);
      b = away / (away - 1.0f);
      c = start / length;
      while (b > 1.0f)
      {
         b *= 0.5f;
         a *= 0.5f;
         shift++;
      }
      a *= 0.5f;
   }
   bpw(0xee, f20(a));
   bpw(0xef, (u32)(b * 8388638.0f));
   bpw(0xf0, shift);
   bpw(0xf1, f20(c) | (flat << 20) | (type << 21));
   bpw(0xf2, below(0x1000000));
   bpw(0xe8, (342 + 320) | ((u32)!below(3) << 10));
   for (i = 0, k = 200 + below(300); i < 5; i++)
   {
      const u32 first = k;
      k += below(200);
      bpw(0xe9 + i, first | (k << 12));
      k += below(200);
   }
}

/* An indirect stage's is one of those there are */
static void random_stage(u32 i, u32 indirect, u32 *orders)
{
   /* those there are: the colours, the alpha bumps and none */
   static const u32 rasters[5] = {0, 1, 5, 6, 7};
   const u32 matrix = below(3) ? below(4) : 0, bump = below(4), sampled = below(4);
   u32 raster = rasters[below(5)];
   u32 order;
   /* The bump of a stage without one is an earlier one's to a shader and none to the software
    * renderer, and what the console makes of it isn't known */
   if ((raster == 5 || raster == 6) && (!bump || sampled >= indirect))
      raster = 7;
   order = below(8) | (below(5) ? below(TEV_COORDS) << 3 : below(8) << 3)
         | ((u32)(below(4) != 0) << 6) | (raster << 7);
   if (i & 1)
      *orders = (*orders & 0xfff) | (order << 12);
   else
      *orders = order;
   bpw(0x28 + i / 2, *orders);
   bpw(0xc0 + 2 * i, below(0x1000000));
   bpw(0xc1 + 2 * i, below(0x1000000));
   bpw(0x10 + i, sampled | (below(4) << 2) | (below(8) << 4) | (bump << 7) | (matrix << 9)
         | ((matrix ? below(3) : 0) << 11) | (below(7) << 13) | (below(7) << 16)
         | (below(2) << 19) | ((u32)!below(4) << 20));
}

/* A rectangle's cells at depths set by chance, in the middle of 16 for no renderer's rounding to
 * change more than the lowest bits, with colours and coordinates in the middle of a texel */
static void tev_cells(u32 d)
{
   u32 c, i;
   put8(0x83);
   be16(MESH_CELLS * 4);
   for (c = 0; c < MESH_CELLS; c++)
   {
      const u32 depth = f32((float)(below(1u << 20) * 16 + 8) / 16777215.0f - 1.0f);
      u32 colors[2], coords[2 * TEV_COORDS];
      for (i = 0; i < 2; i++)
         colors[i] = below(0x10000) | (below(0x10000) << 16);
      for (i = 0; i < 2 * TEV_COORDS; i++)
         coords[i] = f32(((float)below(2 * NOISE_SIZE) + 0.5f) / (float)NOISE_SIZE);
      for (i = 0; i < 4; i++)
      {
         const u32 x = d % 4 * 160 + (c % MESH_ACROSS + (i == 1 || i == 2)) * 20;
         const u32 y = d / 4 * 120 + (c / MESH_ACROSS + (i >= 2)) * 20;
         u32 n;
         be32(f32((float)x / 320.0f - 1.0f));
         be32(f32(1.0f - (float)y / 240.0f));
         be32(depth);
         for (n = 0; n < 2; n++)
            be32(colors[n]);
         for (n = 0; n < 2 * TEV_COORDS; n++)
            be32(coords[n]);
      }
   }
}

static void tev_rectangle(u32 d, u32 pixel_format)
{
   const u32 stages = below(3) ? 1 + below(4) : 1 + below(16);
   const u32 texgens = below(8) ? 1 + below(TEV_COORDS) : 0;
   /* without a coordinate there is no telling what an indirect stage does */
   const u32 indirect = texgens && below(2) ? 1 + below(4) : 0;
   const u32 channels = below(3);
   u32 orders = 0, i;

   /* the background: its colour and depth as they are */
   xf1(0x1009, 1);
   xf1(0x103f, 0);
   bpw(0x00, 1 << 4);
   bpw(0x40, 1 | (7 << 1) | 0x10);
   bpw(0x43, pixel_format);
   bpw(0xf1, 0);
   bpw(0xf3, (7 << 16) | (7 << 19));
   bpw(0xf5, 0);
   bpw(0xf6, 0);
   bpw(0xf7, 0);
   bpw(0x10, 0);
   bpw(0x28, 7 << 19);
   bpw(0xc0, 0xfffa);
   bpw(0xc1, 0xffd0);
   tev_cells(d);

   for (i = 0; i < 8; i++)
      bpw(0xf6 + i, below(0x1000000));
   for (i = 0; i < 4; i++)
   {
      /* a register's 11 bits, and a constant's 8 */
      bpw(0xe0 + 2 * i, below(0x800) | (below(0x800) << 12));
      bpw(0xe1 + 2 * i, below(0x800) | (below(0x800) << 12));
      bpw(0xe0 + 2 * i, below(0x100) | (below(0x100) << 12) | (1u << 23));
      bpw(0xe1 + 2 * i, below(0x100) | (below(0x100) << 12) | (1u << 23));
   }
   for (i = 0; i < stages; i++)
      random_stage(i, indirect, &orders);
   for (i = 0; i < 9; i++)
      bpw(0x06 + i, below(0x1000000));
   for (i = 0; i < 2; i++)
      bpw(0x25 + i, below(0x10000) & (below(2) ? 0x3333 : 0xffff));
   bpw(0x27, below(0x1000000));
   random_fog();
   bpw(0xf4, below(0x1000000));
   bpw(0xf5, below(3) | ((below(3) ? 0 : 1 + below(2)) << 2));
   /* the depth compared after the texture */
   bpw(0x43, pixel_format | (below(2) << 6));
   bpw(0x40, below(2) | ((below(2) ? 7 : below(8)) << 1) | (below(2) << 4));
   bpw(0xf3, below(0x10000) | ((below(2) ? 7 : below(8)) << 16)
         | ((below(2) ? 7 : below(8)) << 19) | (below(4) << 22));
   bpw(0x00, texgens | (channels << 4) | ((stages - 1) << 10) | (indirect << 16));
   xf1(0x1009, channels);
   xf1(0x103f, texgens);
   tev_cells(d);
}

/* The state for tev_cells: what XF and CP make of their vertices */
static void cells_begin(void)
{
   u32 depth_as_is[2];
   depth_as_is[0] = f32(1.0f);
   depth_as_is[1] = 0;
   xfw(0x1024, depth_as_is, 2);
   xf1(0x1008, 2 | (TEV_COORDS << 4));
   xf1(0x100f, 1);
   xf1(0x1011, 1);
   cpw(0x50, (1 << 9) | (1 << 13) | (1 << 15));
   cpw(0x60, 1 | (1 << 2) | (1 << 4));
   cpw(0x73, 1 | (4 << 1) | (1 << 13) | (5 << 14) | (1 << 17) | (5 << 18) | (1 << 21) | (4 << 22)
         | (1u << 30));
   cpw(0x83, 1 | (4 << 1) | (1 << 9) | (4 << 10) | (1u << 31));
   cpw(0x93, 0);
}

/* The pixel format stays the frame's, for the copy to the XFB comes after this */
static void cells_end(u32 pixel_format)
{
   bpw(0x43, pixel_format);
   bpw(0xf3, (7 << 16) | (7 << 19));
   xf1(0x1009, 1);
   xfw(0x1020, &xfregs[0x20], 7);
   cpw(0x50, cp[0x50]);
   textures_end();
}

static void tev_frame(u32 k)
{
   static const u32 cleared[5] = {0x40, 0xe8, 0xf1, 0xf5, 0x10};
   u32 pixel_format, i;

   random_state = random_seed * 100003 + k * 7919 + 1;
   /* the frame's, for a change of it is what the bits of a color are to the other */
   pixel_format = below(2);
   for (i = 0; i < NOISE_TEXTURES; i++)
   {
      struct ram_write *write = &frame_writes[i][k];
      write->address = NOISE_ADDR(i);
      write->data = random_bytes(NOISE_BYTES, i + 1);
      write->size = NOISE_BYTES;
      frame_nwrites[k]++;
   }
   for (i = 0; i < 8; i++)
   {
      const u32 regs = i < 4 ? 0x80 + i : 0xa0 + i - 4;
      bpw(regs, 1 | (1 << 2));
      bpw(regs + 4, 0);
      bpw(regs + 8, (NOISE_SIZE - 1) | ((NOISE_SIZE - 1) << 10) | (6 << 20));
      bpw(regs + 0x14, NOISE_ADDR(i % NOISE_TEXTURES) >> 5);
   }
   for (i = 0; i < TEV_COORDS; i++)
   {
      bpw(0x30 + 2 * i, NOISE_SIZE - 1);
      bpw(0x31 + 2 * i, NOISE_SIZE - 1);
      xf1(0x1040 + i, (5 + i) << 7);
   }
   bpw(0x41, 0x18);
   cells_begin();
   for (i = 0; i < TEXTURE_DRAWS; i++)
      tev_rectangle(i, pixel_format);

   for (i = 0; i < 5; i++)
      bpw(cleared[i], 0);
   cells_end(pixel_format);
}

/* ---- the pixels: what is done with a color, an alpha and a depth */

/* What a rectangle of cells is of: the vertices' first color and alpha as they are */
static void plain_cells(u32 d, u32 blend, u32 depth)
{
   bpw(0x41, blend);
   bpw(0x40, depth);
   tev_cells(d);
}

/* One of the colors that are made of a color and of what is there. Exact is whether every renderer
 * has the same bits there: a logic op makes much of one that differs. */
static void random_blend(int *exact)
{
   u32 blend = (below(8) << 5) | (below(8) << 8) | (below(16) << 12)
         | ((u32)(below(4) != 0) << 3) | ((u32)(below(4) != 0) << 4);
   const u32 kind = below(4);
   /* a constant alpha beside a logic op is not for the renderers to do in one draw */
   const u32 constant = !(kind == 0 && *exact) && !below(3);
   if (kind == 0 && *exact)
      blend |= 2;
   else if (kind)
   {
      /* blended or as they are, and dithered or not */
      blend |= (u32)(kind != 1) | ((u32)!below(5) << 11) | (below(2) << 2);
      *exact = 0;
   }
   bpw(0x42, below(256) | (constant << 8));
   bpw(0x41, blend);
}

static void pixels_rectangle(u32 d, u32 pixel_format)
{
   const u32 draws = 1 + below(3), shown = below(4);
   int exact = 1;
   u32 i;

   /* the background: its color, alpha and depth as they are */
   bpw(0x42, 0);
   bpw(0xf3, (7 << 16) | (7 << 19));
   plain_cells(d, 0x18, 1 | (7 << 1) | 0x10);

   for (i = 0; i < draws; i++)
   {
      random_blend(&exact);
      bpw(0xf3, below(0x10000) | ((below(2) ? 7 : below(8)) << 16)
            | ((below(2) ? 7 : below(8)) << 19) | (below(4) << 22));
      /* the depth compared before the alpha or after it */
      bpw(0x43, (pixel_format) | (below(2) << 6));
      bpw(0x40, (u32)(below(4) != 0) | ((below(2) ? 7 : below(8)) << 1) | (below(2) << 4));
      tev_cells(d);
   }

   /* and what they left there: the color, the alpha as a gray, or which cells are nearer */
   bpw(0x42, 0);
   bpw(0xf3, (7 << 16) | (7 << 19));
   if (shown == 1)
   {
      bpw(0xc0, 0xfffc);
      plain_cells(d, 0x18 | 1 | (6 << 8), 0);
      bpw(0xc0, 0xfffa);
   }
   else if (shown == 2)
      plain_cells(d, 0x18, 1 | (4 << 1));
}

static void pixels_frame(u32 k)
{
   u32 pixel_format, i;
   random_state = random_seed * 100003 + k * 7919 + 1;
   cells_begin();
   xf1(0x1009, 1);
   xf1(0x103f, 0);
   bpw(0x00, 1 << 4);
   bpw(0x28, 7 << 19);
   bpw(0xc0, 0xfffa);
   bpw(0xc1, 0xffd0);
   /* red, green, blue and alpha */
   bpw(0xf6, 0 | (1 << 2));
   bpw(0xf7, 2 | (3 << 2));
   pixel_format = below(2);
   bpw(0x43, pixel_format);
   for (i = 0; i < TEXTURE_DRAWS; i++)
      pixels_rectangle(i, pixel_format);
   bpw(0x40, 0);
   bpw(0x41, 0x18);
   cells_end(pixel_format);
}

/* ---- the shapes: which pixels a primitive is of, and what it has there */

/* the depths of the perspective: w at the nearest and at the farthest */
#define NEAREST 1.0f
#define FARTHEST 10.0f

/* from low to high, in 1024 steps */
static float between(float low, float high)
{
   return low + (high - low) * (float)below(1025) / 1024.0f;
}

/* that of every vertex of a shape, or 0 for each to have its own */
static u32 shape_color;

/* A vertex anywhere in the rectangle or a bit past it, its position given on the viewport */
static void shape_vertex(float x, float y, float depth, int perspective, int clipped)
{
   if (perspective)
   {
      /* some nearer or farther than there is anything, and some behind the eye */
      const float w = clipped ? between(-2.0f, FARTHEST * 1.5f) : between(1.1f, 8.0f);
      const float scale = w > 0.25f ? w : 0.25f;
      be32(f32(x * scale));
      be32(f32(y * scale));
      be32(f32(-w));
   }
   else
   {
      be32(f32(x));
      be32(f32(y));
      be32(f32(clipped ? depth * 1.5f + 0.25f : depth));
   }
   be32(shape_color ? shape_color : below(0x10000) | (below(0x10000) << 16));
   be32(f32(between(0.0f, 1.0f)));
   be32(f32(between(0.0f, 1.0f)));
}

/* Triangles, quads, strips, fans, lines or points of a few vertices */
static void random_shape(int perspective, int clipped, int one_color)
{
   static const u8 kinds[8] = {0x80, 0x90, 0x98, 0xa0, 0xa8, 0xb0, 0xb8, 0x90};
   static const u8 counts[8] = {4, 6, 6, 6, 6, 5, 6, 3};
   const u32 kind = below(8);
   const float past = clipped ? 1.4f : 0.95f;
   const float x = between(-0.6f, 0.6f), y = between(-0.6f, 0.6f);
   u32 i;
   /* Over a perspective the software renderer has the colors go evenly over the screen, and the
    * others over the shape. Which is the console's isn't known. */
   shape_color = one_color ? below(0x10000) | (below(0x10000) << 16) : 0;
   put8((u8)(kinds[kind] | 1));
   be16(counts[kind]);
   for (i = 0; i < counts[kind]; i++)
   {
      if (kind == 0)
      {
         /* around its middle, for it to be convex */
         const float dx = between(0.1f, 0.35f), dy = between(0.1f, 0.35f);
         shape_vertex(x + (i == 1 || i == 2 ? dx : -dx), y + (i >= 2 ? dy : -dy),
               between(-0.9f, -0.1f), perspective, clipped);
      }
      else if (kind == 6)
         shape_vertex(between(-0.45f, 0.45f), between(-0.45f, 0.45f), between(-0.9f, -0.1f),
               perspective, clipped);
      else
         shape_vertex(between(-past, past), between(-past, past), between(-0.9f, -0.1f),
               perspective, clipped);
   }
}

static void shapes_rectangle(u32 d)
{
   const u32 left = d % 4 * 160, top = d / 4 * 120;
   const u32 textured = below(2), zfreeze = !below(4), draws = 1 + below(3);
   const int perspective = (int)below(2), clipped = !below(3);
   /* where the console's 342 is, by twos: what is drawn is moved by it, and the scissor */
   const u32 moved_x = below(2) ? below(200) : 171, moved_y = below(2) ? below(200) : 171;
   float view[6], proj[7];
   u32 values[7], largest, i;

   view[0] = (float)(below(4) ? 80 : 20 + below(60)) + (below(2) ? 0.0f : 0.25f);
   view[1] = (float)(below(4) ? 60 : 20 + below(40));
   /* upside down or mirrored, the two sides of a triangle are the other way around */
   if (below(4))
      view[1] = -view[1];
   if (!below(6))
      view[0] = -view[0];
   view[2] = 16777215.0f;
   view[3] = (float)(left + 80 + moved_x * 2) + (float)below(16) / 16.0f;
   view[4] = (float)(top + 60 + moved_y * 2) + (float)below(16) / 16.0f;
   view[5] = 16777215.0f;
   for (i = 0; i < 6; i++)
      values[i] = f32(view[i]);
   xfw(0x101a, values, 6);

   memset(proj, 0, sizeof(proj));
   proj[0] = proj[2] = proj[4] = 1.0f;
   if (perspective)
   {
      proj[4] = -NEAREST / (FARTHEST - NEAREST);
      proj[5] = -FARTHEST * NEAREST / (FARTHEST - NEAREST);
   }
   for (i = 0; i < 6; i++)
      values[i] = f32(proj[i]);
   values[6] = !perspective;
   xfw(0x1020, values, 7);

   /* the rectangle, or a part of it */
   {
      const u32 part = below(2);
      const u32 x0 = left + moved_x * 2 + (part ? below(60) : 0);
      const u32 y0 = top + moved_y * 2 + (part ? below(40) : 0);
      const u32 x1 = left + moved_x * 2 + 159 - (part ? below(60) : 0);
      const u32 y1 = top + moved_y * 2 + 119 - (part ? below(40) : 0);
      bpw(0x20, y0 | (x0 << 12));
      bpw(0x21, y1 | (x1 << 12));
      bpw(0x59, moved_x | (moved_y << 10));
   }

   bpw(0xc0, textured ? 0xfff8 : 0xfffa);
   bpw(0x28, textured ? 1 << 6 : 0);
   bpw(0x40, below(2) ? 1 | (3 << 1) | (1 << 4) : 1 | (7 << 1) | (1 << 4));
   /* a point's offset alone: which of a line's sides has it goes by the line's direction on the
    * software renderer, and not on the others, and which is the console's isn't known */
   bpw(0x30, (RAMP_SIZE - 1) | ((u32)(below(3) != 0) << 19));
   bpw(0x31, RAMP_SIZE - 1);
   if (zfreeze)
   {
      /* A slope for them to be compared with, and then one that is as it should be, whose slope the
       * others get. All of theirs are the same, and so none of them leaves its depth. */
      shape_color = perspective && !textured ? 0x8040c0ffu : 0;
      bpw(0x00, 0x11);
      bpw(0x40, 1 | (7 << 1) | (1 << 4));
      put8(0x99);
      be16(4);
      shape_vertex(-0.9f, -0.9f, between(-0.9f, -0.1f), perspective, 0);
      shape_vertex(0.9f, -0.9f, between(-0.9f, -0.1f), perspective, 0);
      shape_vertex(-0.9f, 0.9f, between(-0.9f, -0.1f), perspective, 0);
      shape_vertex(0.9f, 0.9f, between(-0.9f, -0.1f), perspective, 0);
      bpw(0x40, 1 | ((below(2) ? 3 : 7) << 1));
      put8(0x91);
      be16(3);
      shape_vertex(between(-0.9f, -0.5f), between(0.5f, 0.9f), -0.3f, perspective, 0);
      shape_vertex(between(0.5f, 0.9f), between(0.5f, 0.9f), -0.5f, perspective, 0);
      shape_vertex(between(-0.4f, 0.4f), between(-0.9f, -0.5f), -0.7f, perspective, 0);
      if (below(2))
      {
         /* and one out of sight, whose slope they don't: a draw of its own for another state */
         bpw(0x22, 0);
         put8(0x91);
         be16(3);
         shape_vertex(between(1.1f, 1.5f), between(0.5f, 0.9f), -0.7f, perspective, 0);
         shape_vertex(between(1.1f, 1.5f), between(0.5f, 0.9f), -0.5f, perspective, 0);
         shape_vertex(between(1.1f, 1.5f), between(-0.9f, -0.5f), -0.3f, perspective, 0);
      }
   }
   /* Points stay within the viewport, and lines nearly, which the others clip their squares to,
    * and the software renderer doesn't */
   largest = 240;
   for (i = 0; i < 2; i++)
   {
      const u32 most = (u32)(6.0f * (view[i] < 0.0f ? -view[i] : view[i])) - 6;
      largest = most < largest ? most : largest;
   }
   for (i = 0; i < draws; i++)
   {
      bpw(0x22, (6 + below(largest / 4)) | ((6 + below(largest)) << 8) | (below(8) << 16)
            | (below(8) << 19));
      bpw(0x00, 0x11 | (below(3) ? 0 : below(4) << 14) | (zfreeze << 19));
      random_shape(perspective, clipped, perspective && !textured);
   }
}

static void shapes_frame(u32 k)
{
   u32 d;
   random_state = random_seed * 100003 + k * 7919 + 1;
   ramp_texture(k);
   textures_begin();
   texture_state(0, 2 | (2 << 2) | (1 << 4) | (4 << 5), 0, 4, RAMP_SIZE, RAMP_SIZE, RAMP_ADDR, 0);
   xf1(0x1009, 1);
   xf1(0x1011, 1);
   bpw(0xc1, 0xffd0);
   bpw(0xf6, 0 | (1 << 2));
   bpw(0xf7, 2 | (3 << 2));
   bpw(0x43, 0);
   /* a gray background, as far as can be: the frame before's depth is there still */
   bpw(0x00, 0x11);
   bpw(0x28, 0);
   bpw(0xc0, 0xfffa);
   bpw(0x40, 1 | (7 << 1) | (1 << 4));
   put8(0x81);
   be16(4);
   for (d = 0; d < 4; d++)
   {
      be32(f32(d == 1 || d == 2 ? 1.0f : -1.0f));
      be32(f32(d >= 2 ? 1.0f : -1.0f));
      be32(f32(0.49f));
      be32(0x606060ffu);
      be32(0);
      be32(0);
   }
   for (d = 0; d < TEXTURE_DRAWS; d++)
      shapes_rectangle(d);

   for (d = 0x20; d < 0x22; d++)
      bpw(d, bp[d]);
   bpw(0x59, bp[0x59]);
   bpw(0x00, 0x10);
   bpw(0x40, 0);
   bpw(0xc0, 0xfffa);
   bpw(0x28, bp[0x28]);
   bpw(0x22, 6 | (6 << 8));
   xfw(0x101a, &xfregs[0x1a], 6);
   xfw(0x1020, &xfregs[0x20], 7);
   textures_end();
}

static void copy_to_xfb(const u32 *copy_regs, u32 gamma)
{
   u32 i;
   for (i = 0; i < 10; i++)
      bpw(copy_regs[i], bp[copy_regs[i]]);
   /* the gather pipe moves 32 bytes at a time: NOPs before the copy, so
    * the frame ends with it, as the player expects */
   while ((len + 5) % 32)
      put8(0);
   bpw(0x52, (1 << 14) | (1 << 11) | (gamma << 7) | 3);
}

/* ---- the copy to the XFB */

/* Lines of the EFB and a scale, as its register has it, that make XFB_LINES lines */
#define XFB_LINES 528
static void random_scale(u32 *lines, u32 *scale)
{
   do
   {
      *lines = below(4) ? XFB_LINES / 2 + below(XFB_LINES / 2 + 1) : XFB_LINES;
      *scale = 128 + below(129);
   } while ((u32)(1.0f + (float)(*lines - 1) * (256.0f / (float)*scale)) != XFB_LINES);
}

/* The filter's seven weights, of 64 altogether for a picture as bright as it was. The frame's
 * number is to be read after: neither so little that white is dark, nor what white is dark of for
 * the ninth bit being cut off. */
static void random_filter(u32 weights[7])
{
   u32 sum, i;
   do
   {
      const u32 most = below(3) ? 20 : 64;
      for (i = 0, sum = 0; i < 7; i++)
         sum += weights[i] = below(most);
   } while (sum < 40 || (sum > 126 && sum < 165) || sum > 189);
}

/* The copy itself, from the EFB's line top on */
static void xfb_copy(u32 address, u32 top, u32 lines, u32 scale, const u32 weights[7], u32 control)
{
   u32 i;
   bpw(0x49, top << 10);
   bpw(0x4a, 639 | ((lines - 1) << 10));
   bpw(0x4b, address >> 5);
   bpw(0x4d, bp[0x4d]);
   bpw(0x4e, scale);
   for (i = 0x4f; i < 0x52; i++)
      bpw(i, bp[i]);
   bpw(0x53, weights[0] | (weights[1] << 6) | (weights[2] << 12) | (weights[3] << 18));
   bpw(0x54, weights[4] | (weights[5] << 6) | (weights[6] << 12));
   while ((len + 5) % 32)
      put8(0);
   bpw(0x52, (1 << 14) | (1 << 11) | (1 << 10) | control);
}

#define OTHER_XFB_ADDR 0x00f00000u

/* What is in RAM of the copy is drawn as a texture: two bytes a pixel are IA8's alpha, which is
 * shown, and intensity. Its blocks of 4 by 4 have 16 pixels of a line each. */
static void draw_xfb(void)
{
   u32 i;
   textures_begin();
   texture_state(0, 0, 0, 3, 640, XFB_LINES, OTHER_XFB_ADDR, 1);
   put8(0x81);
   be16(4);
   for (i = 0; i < 4; i++)
   {
      const u32 right = i == 1 || i == 2, bottom = i >= 2;
      be32(f32(right ? 1.0f : -1.0f));
      be32(f32(bottom ? -1.0f : 1.0f));
      be32(f32(0.0f));
      be32(0xffffffffu);
      be32(f32(right ? 1.0f : 0.0f));
      be32(f32(bottom ? 480.0f / (float)XFB_LINES : 0.0f));
   }
   textures_end();
   bpw(0xf6, 0 | (1 << 2));
   bpw(0xf7, 2 | (3 << 2));
}

static void xfb_frame(u32 k)
{
   static const u32 as_is[7] = {0, 0, 21, 22, 21, 0, 0};
   u32 viewport[6], weights[7], lines, scale, top, control;

   random_state = random_seed * 100003 + k * 7919 + 1;
   bpw(0x43, below(2));
   /* red, green, blue and alpha */
   bpw(0xf6, 0 | (1 << 2));
   bpw(0xf7, 2 | (3 << 2));
   copy_source(40);
   random_scale(&lines, &scale);
   random_filter(weights);
   top = below(XFB_LINES - lines + 1);
   /* the gamma, and whether the lines beyond the copy's are the filter's */
   control = (below(4) << 7) | below(4);

   if (below(2))
   {
      xfb_copy(OTHER_XFB_ADDR, top, lines, scale, weights, control);
      draw_xfb();
      frame_number(k);
      xfb_copy(bp[0x4b] << 5, 0, XFB_LINES, 256, as_is, 3);
      return;
   }
   /* the frame's number where the copy starts */
   memcpy(viewport, &xfregs[0x1a], sizeof(viewport));
   viewport[4] = f32(342.0f + 240.0f + (float)top);
   xfw(0x101a, viewport, 6);
   frame_number(k);
   xfb_copy(bp[0x4b] << 5, top, lines, scale, weights, control);
}

/* A shade for each line, for it to show which of them a field has: alike enough for one that is
 * stretched over two lines, and filtered, to be near it still */
static void fields_frame(u32 k)
{
   static const u32 as_is[7] = {0, 0, 21, 22, 21, 0, 0};
   u32 line, i;

   random_state = random_seed * 100003 + k * 7919 + 1;
   bpw(0x43, 0);
   frame_number(k);
   put8(0x82);
   be16(4 * 464);
   for (line = 16; line < 480; line++)
   {
      const u32 shade = 90 + below(75);
      for (i = 0; i < 4; i++)
      {
         be32(f32(i == 1 || i == 2 ? 1.0f : -1.0f));
         be32(f32(1.0f - (float)(line + (i >= 2)) / 240.0f));
         be32(f32(0.0f));
         be32((shade << 24) | (shade << 16) | (shade << 8) | 0xff);
      }
   }
   xfb_copy(bp[0x4b] << 5, 0, XFB_LINES, 256, as_is, 3);
}

static void frame(u32 k, u32 combos)
{
   static const u32 xf_viewport_n = 6, xf_proj_n = 7;
   static const u32 copy_regs[10] = {0x49, 0x4a, 0x4b, 0x4d, 0x4e, 0x4f, 0x50, 0x51, 0x53, 0x54};
   static const u32 state_regs[4] = {0x20, 0x21, 0x59, 0x28};
   u32 digit[4], c = k % combos, i;

   for (i = 0; i < 4; i++)
   {
      digit[i] = c % radix[i];
      c /= radix[i];
   }

   /* the state, all of it, as the player loads it again at the start */
   cpw(0x50, cp[0x50]);
   cpw(0x30, 0);
   xf1(0x1008, 1);
   xf1(0x1009, 1);
   xf1(0x100e, 1);
   xf1(0x1010, 1);
   xf1(0x1018, 0);
   xfw(0x101a, &xfregs[0x1a], xf_viewport_n);
   xfw(0x1020, &xfregs[0x20], xf_proj_n);
   xf1(0x103f, 0);
   xfw(0x0000, xfmem, 12);
   for (i = 0; i < 4; i++)
      bpw(state_regs[i], bp[state_regs[i]]);
   bpw(0x22, 6 | (6 << 8)); /* line width and point size, in sixths */
   /* the EFB without and with alpha */
   bpw(0x43, (k / 3) & 1);
   bpw(0x44, bp[0x44]);

   if (xfbs)
   {
      xfb_frame(k);
      return;
   }
   if (fields)
   {
      fields_frame(k);
      return;
   }
   if (textures)
   {
      if (shapes)
         shapes_frame(k);
      else if (pixels)
         pixels_frame(k);
      else if (tevs)
         tev_frame(k);
      else if (vertices)
         vertices_frame(k);
      else if (copies)
         copies_frame(k);
      else
         textures_frame(k);
      frame_number(k);
      copy_to_xfb(copy_regs, 0);
      return;
   }

   vtx(digit[2]);
   /* cycling alongside, at strides that keep meeting new partners */
   cull(k % CULL_CHOICES);
   tev(k % TEV_CHOICES); /* writes genmode with the cull bits */
   blend(digit[0]);
   depth(digit[1]);
   alpha((k / 7) % ALPHA_CHOICES);

   prim(digit[3], (k & 1) == 0);
   /* the copy filter, both copies' */
   {
      const u32 *w = copy_filter[(k / 2) % COPY_CHOICES];
      bp[0x53] = w[0] | (w[1] << 6) | (w[2] << 12) | (w[3] << 18);
      bp[0x54] = w[4] | (w[5] << 6) | (w[6] << 12);
   }
   bpw(0x53, bp[0x53]);
   bpw(0x54, bp[0x54]);
   tex_copy_draw((k / 4) % TEX_COPY_CHOICES, copy_gamma[(k / 2) % COPY_CHOICES], (k / 3) & 1);
   /* a palette of its own would have the others loaded again */
   if (kept)
      kept_texture_draw(k);
   else
      ram_texture_draw(k);
   frame_number(k);
   if (motion)
      motion_band(k);
   if (random_draws)
      random_frame(k);

   copy_to_xfb(copy_regs, copy_gamma[(k / 2) % COPY_CHOICES]);
}

static void le32(FILE *f, u32 v)
{
   u8 b[4];
   b[0] = (u8)v;
   b[1] = (u8)(v >> 8);
   b[2] = (u8)(v >> 16);
   b[3] = (u8)(v >> 24);
   fwrite(b, 1, 4, f);
}

static void le64(FILE *f, unsigned long v)
{
   le32(f, (u32)v);
   le32(f, 0);
}

static void zeros(FILE *f, unsigned long n)
{
   static const u8 z[4096] = {0};
   while (n)
   {
      unsigned long k = n < sizeof(z) ? n : sizeof(z);
      fwrite(z, 1, k, f);
      n -= k;
   }
}

/* The registers a log starts with, for a picture of so many lines */
static void gxgen_registers(u32 lines)
{
   static const float viewport[6] = {320.0f, -240.0f, 16777215.0f, 342.0f + 320.0f,
      342.0f + 240.0f, 16777215.0f};
   static const float proj[6] = {1.0f, 0.0f, 1.0f, 0.0f, 0.0f, -0.5f};
   u32 i;

   /* position matrix 0: identity, 3 rows of 4 */
   for (i = 0; i < 3; i++)
      xfmem[i * 4 + i] = f32(1.0f);
   xfregs[0x08] = 1;
   xfregs[0x09] = 1;
   xfregs[0x0e] = 1;
   xfregs[0x10] = 1;
   for (i = 0; i < 6; i++)
      xfregs[0x1a + i] = f32(viewport[i]);
   for (i = 0; i < 6; i++)
      xfregs[0x20 + i] = f32(proj[i]);
   xfregs[0x26] = 1; /* orthographic */

   cp[0x50] = (1 << 9) | (1 << 13); /* position and colour 0 direct */
   cp[0x70] = 1 | (4 << 1) | (1 << 13) | (5 << 14) | (1u << 30);

   bp[0x00] = 0x10;
   bp[0x20] = 342 | (342 << 12);
   bp[0x21] = (342 + 479) | ((342 + 639) << 12);
   bp[0x59] = 171 | (171 << 10);
   bp[0x28] = 0x3f | (0x3f << 12) | (7 << 19);
   bp[0xc0] = 0xfffa;
   bp[0xc1] = 0xffd0;
   bp[0xf3] = 0x3f0000;
   bp[0x41] = 0x18;
   bp[0x44] = 3;
   /* all the lines there are for the textures: each renderer shows those as they are, with nothing
    * to scale */
   bp[0x4a] = 639 | ((lines - 1) << 10);
   bp[0x4b] = 0x00100000 >> 5;
   bp[0x4d] = 640 * 2 / 32;
   bp[0x4e] = 0x100;
   bp[0x4f] = 0xff80;
   bp[0x50] = 0x8080;
   /* copy filter: coefficients 0 0 21 22 21 0 0 (sum 64); all zero would
    * scale every copy to black */
   bp[0x53] = 0x595000;
   bp[0x54] = 0x000015;
}

/* Frame 0 is never one, which the log starts with */
static int is_left_out(u32 k, u32 without)
{
   return without && k >= without && (k - without) % 2 == 0;
}

int main(int argc, char **argv)
{
   const unsigned long hdr = 128, frame_info = 8 + 4 + 4 + 4 + 8 + 4 + 32;
   unsigned long off, bp_off, cp_off, xfm_off, xfr_off, tex_off, fl_off;
   u32 passes, without = 0, hold = 0, nlisted = 0;
   u32 combos = 1, nframes, k, i;
   int cut;
   unsigned long *data_off, *mu_off;
   size_t *data_len;
   u8 **data;
   FILE *f;

   if (argc > 2 && !strcmp(argv[1], "--hold"))
   {
      hold  = (u32)atoi(argv[2]);
      argc -= 2;
      argv += 2;
   }
   if (argc > 2 && !strcmp(argv[1], "--without"))
   {
      without = (u32)atoi(argv[2]);
      argc   -= 2;
      argv   += 2;
   }
   passes = argc > 2 ? (u32)atoi(argv[2]) : 2;
   if (argc < 2 || !passes)
   {
      fprintf(stderr, "usage: gxgen [--without N | --hold N] <out.dff> [passes]"
                      " [motion | kept | (random | textures | copies | vertices | tev | pixels |"
                      " shapes | xfb | fields | cut) [seed]]\n");
      return 2;
   }
   motion = argc > 3 && !strcmp(argv[3], "motion");
   kept = argc > 3 && !strcmp(argv[3], "kept");
   for (i = 0; i < 4; i++)
      combos *= radix[i];
   nframes = combos * passes;
   random_draws = argc > 3 && !strcmp(argv[3], "random");
   copies = argc > 3 && !strcmp(argv[3], "copies");
   vertices = argc > 3 && !strcmp(argv[3], "vertices");
   cut = argc > 3 && !strcmp(argv[3], "cut");
   tevs = cut || (argc > 3 && !strcmp(argv[3], "tev"));
   pixels = argc > 3 && !strcmp(argv[3], "pixels");
   xfbs = argc > 3 && !strcmp(argv[3], "xfb");
   fields = argc > 3 && !strcmp(argv[3], "fields");
   shapes = argc > 3 && !strcmp(argv[3], "shapes");
   textures = copies || vertices || tevs || pixels || shapes || xfbs || fields
         || (argc > 3 && !strcmp(argv[3], "textures"));
   if (random_draws || textures)
   {
      nframes = cut ? CUT_FRAMES : textures ? TEXTURE_FRAMES : RANDOM_FRAMES;
      if (argc > 4)
         random_seed = (u32)atoi(argv[4]);
   }

   gxgen_registers(textures ? 528 : 480);

   for (i = 0; i < FRAME_WRITES; i++)
   {
      frame_writes[i] = (struct ram_write *)calloc(nframes + hold, sizeof(struct ram_write));
      if (!frame_writes[i])
         return 1;
   }
   frame_nwrites = (u32 *)calloc(nframes + hold, sizeof(u32));
   mu_off = (unsigned long *)calloc(nframes + hold, sizeof(*mu_off));
   if (!frame_nwrites || !mu_off)
      return 1;
   data = (u8 **)calloc(nframes + hold, sizeof(*data));
   data_len = (size_t *)calloc(nframes + hold, sizeof(*data_len));
   data_off = (unsigned long *)calloc(nframes + hold, sizeof(*data_off));
   if (!data || !data_len || !data_off)
      return 1;
   for (k = 0; k < nframes; k++)
   {
      buf = NULL;
      len = cap = 0;
      /* what the cut's frame has in RAM stays there */
      if (cut && k > CUT_FRAME)
         put(data[CUT_FRAME], data_len[CUT_FRAME]);
      else
         frame(k, combos);
      data[k] = buf;
      data_len[k] = len;
   }

   /* what the first has in RAM stays there */
   for (k = nframes; hold && k-- > 1;)
   {
      data[k + hold]          = data[k];
      data_len[k + hold]      = data_len[k];
      frame_nwrites[k + hold] = frame_nwrites[k];
      for (i = 0; i < FRAME_WRITES; i++)
         frame_writes[i][k + hold] = frame_writes[i][k];
   }
   for (k = 1; k <= hold; k++)
   {
      buf = NULL;
      len = cap = 0;
      put(data[0], data_len[0]);
      data[k]          = buf;
      data_len[k]      = len;
      frame_nwrites[k] = 0;
      for (i = 0; i < FRAME_WRITES; i++)
         frame_writes[i][k].data = NULL;
   }
   nframes += hold;

   for (k = 0; k < nframes; k++)
      nlisted += !is_left_out(k, without);

   off = hdr;
   bp_off = off; off += 256 * 4;
   cp_off = off; off += 256 * 4;
   xfm_off = off; off += 4096 * 4;
   xfr_off = off; off += 88 * 4;
   tex_off = off; off += 1024 * 1024;
   fl_off = off; off += frame_info * nframes;
   for (k = 0; k < nframes; k++)
   {
      data_off[k] = off;
      off += (unsigned long)data_len[k];
   }
   /* each frame's RAM writes (24 bytes each), then what they write */
   for (k = 0; k < nframes; k++)
   {
      mu_off[k] = off;
      off += 24ul * frame_nwrites[k];
   }

   f = fopen(argv[1], "wb");
   if (!f)
   {
      fprintf(stderr, "gxgen: cannot write %s\n", argv[1]);
      return 1;
   }
   /* header */
   le32(f, 0x0d01f1f0);
   le32(f, 5);
   le32(f, 1);
   le64(f, bp_off); le32(f, 256);
   le64(f, cp_off); le32(f, 256);
   le64(f, xfm_off); le32(f, 4096);
   le64(f, xfr_off); le32(f, 88);
   le64(f, fl_off); le32(f, nlisted); le32(f, 0);
   le64(f, tex_off); le32(f, 1024 * 1024);
   le32(f, 0x01800000);
   le32(f, 0x04000000);
   zeros(f, 8 + 24);
   for (i = 0; i < 256; i++)
      le32(f, bp[i]);
   for (i = 0; i < 256; i++)
      le32(f, cp[i]);
   for (i = 0; i < 4096; i++)
      le32(f, xfmem[i]);
   for (i = 0; i < 88; i++)
      le32(f, xfregs[i]);
   zeros(f, 1024 * 1024);
   for (k = 0; k < nframes; k++)
   {
      if (is_left_out(k, without))
         continue;
      le64(f, data_off[k]);
      le32(f, (u32)data_len[k]);
      le32(f, 0x00300000);
      le32(f, 0x003fffe0);
      le64(f, mu_off[k]);
      le32(f, frame_nwrites[k]);
      zeros(f, 32);
   }
   zeros(f, frame_info * (nframes - nlisted));
   for (k = 0; k < nframes; k++)
   {
      fwrite(data[k], 1, data_len[k], f);
      free(data[k]);
   }
   for (k = 0; k < nframes; k++)
   {
      for (i = 0; i < FRAME_WRITES; i++)
      {
         const struct ram_write *w = &frame_writes[i][k];
         if (!w->data)
            continue;
         le32(f, 0); /* before the frame's first command */
         le32(f, w->address);
         le64(f, off);
         le32(f, w->size);
         fputc(1, f); /* a texture */
         zeros(f, 3);
         off += w->size;
      }
   }
   for (k = 0; k < nframes; k++)
   {
      for (i = 0; i < FRAME_WRITES; i++)
      {
         if (!frame_writes[i][k].data)
            continue;
         fwrite(frame_writes[i][k].data, 1, frame_writes[i][k].size, f);
         free(frame_writes[i][k].data);
      }
   }
   fclose(f);
   free(data);
   free(data_len);
   free(data_off);
   free(mu_off);
   for (i = 0; i < FRAME_WRITES; i++)
      free(frame_writes[i]);
   free(frame_nwrites);
   printf("%s: %u combinations, %u frames\n", argv[1], combos, nframes);
   return 0;
}
