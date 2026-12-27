/* gxgen: writes the stutter harness's synthetic corpus, FIFO logs the
 * core's FIFO player replays (.dff).
 *
 *    gxgen <out.dff> [passes] [motion | random [seed] | textures [seed]]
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
static int textures;
/* the textures are copies */
static int copies;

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

static void copy_source(void)
{
   /* the vertices' z as it is */
   static const float proj_z[2] = {1.0f, 0.0f};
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
   be16(4 * CELLS_ACROSS * CELLS_DOWN);
   for (cell = 0; cell < CELLS_ACROSS * CELLS_DOWN; cell++)
   {
      const u32 color = below(0x10000) | (below(0x10000) << 16);
      /* in the middle of 16, for no renderer's rounding to change more than the lowest bits */
      const u32 depth = f32((float)(below(1u << 20) * 16 + 8) / 16777215.0f - 1.0f);
      for (i = 0; i < 4; i++)
      {
         const u32 x = cell % CELLS_ACROSS + (i == 1 || i == 2);
         const u32 y = cell / CELLS_ACROSS + (i >= 2);
         be32(f32((float)(x * CELL) / 320.0f - 1.0f));
         be32(f32(1.0f - (float)(y * CELL) / 240.0f));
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
   copy_source();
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

   if (textures)
   {
      if (copies)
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

int main(int argc, char **argv)
{
   static const float viewport[6] = {320.0f, -240.0f, 16777215.0f, 342.0f + 320.0f,
      342.0f + 240.0f, 16777215.0f};
   static const float proj[6] = {1.0f, 0.0f, 1.0f, 0.0f, 0.0f, -0.5f};
   const unsigned long hdr = 128, frame_info = 8 + 4 + 4 + 4 + 8 + 4 + 32;
   unsigned long off, bp_off, cp_off, xfm_off, xfr_off, tex_off, fl_off;
   u32 passes = argc > 2 ? (u32)atoi(argv[2]) : 2;
   u32 combos = 1, nframes, k, i;
   unsigned long *data_off, *mu_off;
   size_t *data_len;
   u8 **data;
   FILE *f;

   if (argc < 2 || !passes)
   {
      fprintf(stderr, "usage: gxgen <out.dff> [passes]"
                      " [motion | random [seed] | textures [seed] | copies [seed]]\n");
      return 2;
   }
   motion = argc > 3 && !strcmp(argv[3], "motion");
   for (i = 0; i < 4; i++)
      combos *= radix[i];
   nframes = combos * passes;
   random_draws = argc > 3 && !strcmp(argv[3], "random");
   copies = argc > 3 && !strcmp(argv[3], "copies");
   textures = copies || (argc > 3 && !strcmp(argv[3], "textures"));
   if (random_draws || textures)
   {
      nframes = textures ? TEXTURE_FRAMES : RANDOM_FRAMES;
      if (argc > 4)
         random_seed = (u32)atoi(argv[4]);
   }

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
   bp[0x4a] = 639 | ((textures ? 527 : 479) << 10);
   bp[0x4b] = 0x00100000 >> 5;
   bp[0x4d] = 640 * 2 / 32;
   bp[0x4e] = 0x100;
   bp[0x4f] = 0xff80;
   bp[0x50] = 0x8080;
   /* copy filter: coefficients 0 0 21 22 21 0 0 (sum 64); all zero would
    * scale every copy to black */
   bp[0x53] = 0x595000;
   bp[0x54] = 0x000015;

   for (i = 0; i < FRAME_WRITES; i++)
   {
      frame_writes[i] = (struct ram_write *)calloc(nframes, sizeof(struct ram_write));
      if (!frame_writes[i])
         return 1;
   }
   frame_nwrites = (u32 *)calloc(nframes, sizeof(u32));
   mu_off = (unsigned long *)calloc(nframes, sizeof(*mu_off));
   if (!frame_nwrites || !mu_off)
      return 1;
   data = (u8 **)calloc(nframes, sizeof(*data));
   data_len = (size_t *)calloc(nframes, sizeof(*data_len));
   data_off = (unsigned long *)calloc(nframes, sizeof(*data_off));
   if (!data || !data_len || !data_off)
      return 1;
   for (k = 0; k < nframes; k++)
   {
      buf = NULL;
      len = cap = 0;
      frame(k, combos);
      data[k] = buf;
      data_len[k] = len;
   }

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
   le64(f, fl_off); le32(f, nframes); le32(f, 0);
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
      le64(f, data_off[k]);
      le32(f, (u32)data_len[k]);
      le32(f, 0x00300000);
      le32(f, 0x003fffe0);
      le64(f, mu_off[k]);
      le32(f, frame_nwrites[k]);
      zeros(f, 32);
   }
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
