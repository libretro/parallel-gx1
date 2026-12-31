/* readback: writes a GameCube program (.dol) that draws what is set by
 * chance and reads what the CPU gets back of it: pixels of the EFB, colors
 * and depths, some of which it writes itself, the bounding box, the
 * pixel engine's counters, and what was drawn with textures that changed in
 * RAM since. And compares what two renderers gave it.
 *
 *    readback <out.dol> [seed] [rounds] [idle]
 *    readback <ram> <ram of the software renderer> [-v]
 *
 * The second takes main RAM as stutter's --ram writes it. It prints how
 * many reads of each kind there were and how many differ, and exits 1 where
 * any does; -v lists those.
 *
 * The program goes through a list of steps, of which those that read have
 * room for what they got, so that what is in RAM at the end says it all.
 * The draws are of gxgen.c's cells, and of rectangles.
 *
 * It waits for the pixel engine to tell that all is drawn, as programs do.
 * With idle it only waits for the FIFO to be empty, but for the textures: on a
 * single core what was drawn has to be in what is read then, too.
 *
 * What is not told apart: colors two steps of the format off, three of 8 bits,
 * which blending over and over rounds away, and depths two off, as OpenGL ES's
 * range of them does. The counters of what goes into the depth test are not
 * compared, as a GPU counts what comes out.
 *
 * C89, no dependencies: builds with any C compiler on Linux and Windows. */
#define main gxgen_main
#include "gxgen.c"
#undef main

#define LOAD_ADDRESS 0x80003100u
#define LIST_ADDRESS 0x80600000u
#define FIFO_BASE 0x00400000u
#define FIFO_BYTES 0x00200000u
#define FIFO_END (FIFO_BASE + FIFO_BYTES - 32u)
/* a frame's time, or more, of a loop that does nothing */
#define PAUSE_LOOPS 9000000u
/* where the copies go */
#define COPY_ADDRESS 0x01000000u
/* the textures that change, and the picture that ends a frame between them */
#define TEXTURES_ADDRESS 0x01200000u
#define PICTURE_ADDRESS 0x01300000u
/* the program's last word: set once it is through */
#define DONE_ADDRESS 0x80003000u

/* The steps, and the words after each */
enum
{
   STEP_END = 0,
   STEP_SEND,    /* how many words, and those, to the gather pipe */
   STEP_WAIT,    /* for the GPU to have done all of it */
   STEP_PAUSE,   /* until a frame of the picture is over */
   STEP_WRITE32, /* where, what */
   STEP_WRITE16, /* where, what */
   STEP_READ32,  /* where, what it was, the kind and what it is of */
   STEP_READ16
};

/* What is read */
enum
{
   KIND_COLOR = 0,
   KIND_COLOR6, /* of 6 bits a channel */
   KIND_COLOR565,
   KIND_CHANGED, /* a color whose bits were of another format */
   KIND_DEPTH,
   KIND_POKED_COLOR,
   KIND_POKED_DEPTH,
   KIND_DEPTH16,
   KIND_BOX,
   KIND_COUNTER,
   KIND_COUNTER_IN,
   KINDS
};

static const char *const kind_names[KINDS] = {"colors", "colors of 6 bits",
   "colors of 565", "changed colors", "depths", "poked colors", "poked depths", "depths of 16 bits",
   "bounding box", "counters", "counters (not compared)"};

#define EFB_ADDRESS(x, y) (0xc8000000u + (x) * 4 + (y) * 0x1000u)
#define EFB_DEPTH 0x00400000u
#define PE_REGISTER(r) (0xcc001000u + (r))
#define VI_REGISTER(r) (0xcc002000u + (r))
/* what the pixel engine's control register has of the finish: clears it, and lets it be seen among
 * the causes of an interrupt, which the program has disabled */
#define PE_FINISH_ENABLE 0x02u
#define PE_FINISH 0x08u
#define PI_PE_FINISH 0x0400u
/* the command processor's status: it reads nothing, and has no commands left */
#define CP_IDLE 0x0cu
#define PE_ALPHA_READ PE_REGISTER(0x08)
#define PE_BOX PE_REGISTER(0x10)
#define PE_COUNTERS PE_REGISTER(0x18)

/* ---- the list */

static u32 *steps;
static u32 nsteps, steps_cap;
static u32 round_now;
static int waits_idle;

static void step(u32 word)
{
   if (nsteps == steps_cap)
   {
      steps_cap = steps_cap ? steps_cap * 2 : 1u << 16;
      steps = (u32 *)realloc(steps, steps_cap * sizeof(*steps));
      if (!steps)
         exit(1);
   }
   steps[nsteps++] = word;
}

static void write32(u32 address, u32 value)
{
   step(STEP_WRITE32);
   step(address);
   step(value);
}

static void write16(u32 address, u32 value)
{
   step(STEP_WRITE16);
   step(address);
   step(value);
}

static void read_step(u32 size, u32 address, u32 kind)
{
   step(size);
   step(address);
   step(0);
   step(kind | (round_now << 8));
}

/* What gxgen made up to here is sent, and that it is drawn waited for */
static void send(void)
{
   size_t i;
   if (waits_idle)
      for (i = 0; i < 5; i++)
         put8(0);
   else
      bpw(0x45, 2);
   while (len % 32)
      put8(0);
   if (len > FIFO_BYTES / 2)
   {
      fprintf(stderr, "readback: too much for the FIFO\n");
      exit(1);
   }
   step(STEP_SEND);
   step((u32)(len / 4));
   for (i = 0; i < len; i += 4)
      step((u32)buf[i] << 24 | (u32)buf[i + 1] << 16 | (u32)buf[i + 2] << 8 | buf[i + 3]);
   step(STEP_WAIT);
   len = 0;
}

/* ---- what is drawn and read */

#define FORMAT_RGB8 0
#define FORMAT_RGBA6 1
#define FORMAT_RGB565 2
#define FORMAT_Z24 3

static u32 pixel_format, depth_format;

static void set_pixel_format(u32 format, u32 early)
{
   pixel_format = format;
   bpw(0x43, format | (depth_format << 3) | (early << 6));
}

/* One to draw in, all over what was there: each in its turn */
static void random_format(void)
{
   depth_format = below(4);
   set_pixel_format(round_now / 7 % 3, 0);
}

/* A rectangle of a color at a depth, in tev_cells' vertices */
static void rectangle(u32 x, u32 y, u32 width, u32 height, u32 depth, u32 color)
{
   u32 i, n;
   put8(0x83);
   be16(4);
   for (i = 0; i < 4; i++)
   {
      be32(f32((float)(x + (i == 1 || i == 2 ? width : 0)) / 320.0f - 1.0f));
      be32(f32(1.0f - (float)(y + (i >= 2 ? height : 0)) / 240.0f));
      be32(f32((float)depth / 16777215.0f - 1.0f));
      be32(color);
      be32(color);
      for (n = 0; n < 2 * TEV_COORDS; n++)
         be32(0);
   }
}

static u32 random_color(void)
{
   return below(0x10000) | (below(0x10000) << 16);
}

/* in the middle of 16, for no rounding to matter */
static u32 random_depth(void)
{
   return below(1u << 20) * 16 + 8;
}

/* The state in which a rectangle's color and depth go into the EFB as they are */
static void plain_state(void)
{
   xf1(0x1009, 1);
   xf1(0x103f, 0);
   bpw(0x00, 1 << 4);
   bpw(0x28, 7 << 19);
   bpw(0xc0, 0xfffa);
   bpw(0xc1, 0xffd0);
   bpw(0xf6, 0 | (1 << 2));
   bpw(0xf7, 2 | (3 << 2));
   bpw(0x42, 0);
   bpw(0xf3, (7 << 16) | (7 << 19));
   bpw(0x40, 1 | (7 << 1) | (1 << 4));
   bpw(0x41, 0x18);
}

/* In the middle of a cell, or anywhere in it but its border */
static void random_place(u32 *x, u32 *y)
{
   *x = below(32) * 20 + 2 + below(16);
   *y = below(24) * 20 + 2 + below(16);
}

static void peek(u32 x, u32 y, int poked)
{
   const int is_565 = pixel_format == FORMAT_RGB565;
   if (below(3))
      read_step(STEP_READ32, EFB_ADDRESS(x, y),
            is_565 ? KIND_COLOR565 : poked ? KIND_POKED_COLOR :
            pixel_format == FORMAT_RGBA6 ? KIND_COLOR6 : KIND_COLOR);
   if (below(3))
      read_step(STEP_READ32, EFB_ADDRESS(x, y) | EFB_DEPTH,
            is_565 ? KIND_DEPTH16 : poked ? KIND_POKED_DEPTH : KIND_DEPTH);
}

static void random_peeks(u32 count)
{
   u32 x, y, i;
   for (i = 0; i < count; i++)
   {
      if (!below(8))
         write16(PE_ALPHA_READ, below(3));
      random_place(&x, &y);
      peek(x, y, 0);
   }
}

/* gxgen's cells over one another, whatever the blending and the tests are, and pixels of them */
static void pixels_round(u32 k)
{
   pixels_frame(k);
   /* which the frame has set by the same numbers */
   random_state = random_seed * 100003 + k * 7919 + 1;
   set_pixel_format(below(2), 0);
   send();
   random_peeks(48);
}

/* Pixels written by the CPU: they are what is read, they are under what is drawn after them, and
 * what is drawn over them is what is read then */
static void pokes_round(void)
{
   u32 xs[32], ys[32], i, n;
   cells_begin();
   plain_state();
   random_format();
   for (i = 0; i < TEXTURE_DRAWS; i++)
      tev_cells(i);
   send();
   /* whether they are read back already when they are written */
   random_peeks(below(2) * 8);
   for (i = 0; i < 32; i++)
   {
      random_place(&xs[i], &ys[i]);
      for (n = 1 + below(2); n; n--)
      {
         if (below(4))
            write32(EFB_ADDRESS(xs[i], ys[i]), random_color());
         if (below(4))
            write32(EFB_ADDRESS(xs[i], ys[i]) | EFB_DEPTH, random_depth());
      }
      if (below(2))
         peek(xs[i], ys[i], 1);
   }
   for (n = 0; n < 2; n++)
   {
      /* some of them are behind it, and some in front */
      bpw(0x40, 1 | (1 << 1) | (below(2) << 4));
      bpw(0x41, 0x18 | (below(2) ? 1 | (4 << 8) | (5 << 5) : 0));
      rectangle(below(200), below(200), 200 + below(200), 200 + below(80), random_depth(),
            random_color());
      send();
      for (i = 0; i < 32; i++)
      {
         peek(xs[i], ys[i], 1);
         /* and beside it */
         if (!below(4))
            peek(xs[i] + 1, ys[i], 1);
         if (!below(4))
            peek(xs[i], ys[i] - 1, 1);
      }
   }
}

/* Rectangles, some pixels of which don't pass a test. Left out is what a GPU has no way to tell:
 *  - whether a pixel failed the alpha test or the depth test, where it is in the way of a depth
 *    that is written after both;
 *  - of the counters, how many passed a depth test that the alpha test comes after, and whether
 *    what is drawn with the depth test off is counted, which the renderers don't agree on. */
static void random_rectangles(u32 count, int is_counted)
{
   u32 i;
   for (i = 0; i < count; i++)
   {
      const u32 x = below(560), y = below(420);
      const u32 early = below(2), depth_test = is_counted || below(4);
      const u32 alpha_test = below(3) || (is_counted && early);
      u32 update = below(2);
      if (!alpha_test && !early && !is_counted)
         update = 0;
      set_pixel_format(pixel_format, early);
      bpw(0x40, depth_test | ((below(3) ? 7 : below(8)) << 1) | (update << 4));
      bpw(0xf3, 128 | (128 << 8) | ((alpha_test ? 7 : below(8)) << 16) | (7 << 19));
      bpw(0x41, below(4) ? 0x18 : 0);
      rectangle(x, y, 1 + below(80), 1 + below(60), random_depth(), random_color());
   }
}

/* What is drawn or written stays as it is in memory when the format changes, and is read as the new
 * one's. Between 24 bits a color and 16 it is not known how, so RGB565 is not among them. The
 * formats that nothing is drawn in change nothing either. */
static void formats_round(void)
{
   u32 n, i, x, y;
   cells_begin();
   plain_state();
   set_pixel_format(below(2), 0);
   for (i = 0; i < TEXTURE_DRAWS; i++)
      tev_cells(i);
   for (n = 0; n < 6; n++)
   {
      send();
      for (i = below(8); i; i--)
      {
         random_place(&x, &y);
         write32(EFB_ADDRESS(x, y), random_color());
         read_step(STEP_READ32, EFB_ADDRESS(x, y), KIND_CHANGED);
      }
      if (!below(3))
         set_pixel_format(4 + below(4), 0);
      i = below(3);
      set_pixel_format(i == 2 ? FORMAT_Z24 : i, 0);
      send();
      for (i = 0; i < 24; i++)
      {
         random_place(&x, &y);
         read_step(STEP_READ32, EFB_ADDRESS(x, y), KIND_CHANGED);
      }
      if (below(2))
         rectangle(below(400), below(300), 1 + below(200), 1 + below(150), random_depth(),
               random_color());
   }
}

/* Copies of a part, which clear it: in what the format keeps of the color and the depth, as far as
 * the updates are on */
static void clears_round(void)
{
   u32 n, i, x, y;
   cells_begin();
   plain_state();
   random_format();
   for (i = 0; i < TEXTURE_DRAWS; i++)
      tev_cells(i);
   for (n = 0; n < 4; n++)
   {
      const u32 left = below(200) * 2, top = below(150) * 2;
      const u32 width = 16 + below(110) * 2, height = 16 + below(80) * 2;
      const u32 color = random_color();
      bpw(0x40, 1 | (7 << 1) | ((u32)(below(4) != 0) << 4));
      bpw(0x41, (below(4) ? 0x8 : 0) | (below(4) ? 0x10 : 0));
      bpw(0x49, left | (top << 10));
      bpw(0x4a, (width - 1) | ((height - 1) << 10));
      bpw(0x4b, COPY_ADDRESS >> 5);
      bpw(0x4d, 0x80);
      bpw(0x4f, color >> 16);
      bpw(0x50, color & 0xffff);
      bpw(0x51, below(8) ? random_depth() : 0xffffff);
      /* RGBA8, and clears */
      bpw(0x52, 0x3 | (6 << 4) | (1 << 11));
      send();
      for (i = 0; i < 16; i++)
      {
         x = left + below(width);
         y = top + below(height);
         peek(x, y, 1);
      }
      random_peeks(4);
   }
}

static void box_round(void)
{
   u32 n, i;
   cells_begin();
   plain_state();
   random_format();
   for (i = 0; i < TEXTURE_DRAWS; i++)
      tev_cells(i);
   for (n = 0; n < 4; n++)
   {
      /* nothing yet, or something */
      const u32 none = below(3);
      const u32 left = none ? 0x3ff : below(640), right = none ? 0 : below(640);
      const u32 top = none ? 0x3ff : below(480), bottom = none ? 0 : below(480);
      bpw(0x55, left | (right << 10));
      bpw(0x56, top | (bottom << 10));
      random_rectangles(below(5), 0);
      send();
      for (i = 0; i < 4; i++)
         read_step(STEP_READ16, PE_BOX + i * 2, KIND_BOX);
      /* it is off once it is read */
      if (below(2))
      {
         random_rectangles(1 + below(3), 0);
         send();
         for (i = 0; i < 4; i++)
            read_step(STEP_READ16, PE_BOX + i * 2, KIND_BOX);
      }
   }
}

static void counters_round(void)
{
   u32 n, i;
   cells_begin();
   plain_state();
   random_format();
   for (i = 0; i < TEXTURE_DRAWS; i++)
      tev_cells(i);
   for (n = 0; n < 4; n++)
   {
      /* or they go on from what they were */
      if (n == 0 || below(2))
         bpw(0x57, 0xaaa);
      random_rectangles(below(6), 1);
      send();
      /* a frame may end before they are read, and a frontend that runs ahead go back there */
      if (n % 2)
         step(STEP_PAUSE);
      /* two for each test, of what goes in and what comes out, then what is blended */
      for (i = 0; i < 10; i++)
         read_step(STEP_READ16, PE_COUNTERS + i * 2,
               i == 0 || i == 1 || i == 4 || i == 5 ? KIND_COUNTER_IN : KIND_COUNTER);
   }
}

/* The video interface shows it, 640 by 480 in two fields: a frame is over with every new one */
static void show_picture(void)
{
   static const u32 timing[6] = {
      0x476901ad, 0x02ea5140, 0x00030018, 0x00020019, 0x410c410c, 0x40ed40ed};
   u32 i;
   write16(VI_REGISTER(0x00), 0x0f06);
   for (i = 0; i < 6; i++)
      write32(VI_REGISTER(0x04 + i * 4), timing[i]);
   write32(VI_REGISTER(0x1c), 0x10000000 | PICTURE_ADDRESS >> 5);
   write32(VI_REGISTER(0x24), 0x10000000 | (PICTURE_ADDRESS + 640 * 2) >> 5);
   write16(VI_REGISTER(0x48), 0x2850);
   write16(VI_REGISTER(0x4a), 0x0100);
   write16(VI_REGISTER(0x02), 0x0001);
}

/* The end of a frame, as far as the renderer knows, which clears nothing */
static void picture_copy(void)
{
   bpw(0x49, 0);
   bpw(0x4a, 639 | (479 << 10));
   bpw(0x4b, PICTURE_ADDRESS >> 5);
   bpw(0x4d, 640 * 2 / 32);
   bpw(0x4e, 0x100);
   bpw(0x53, 0x595000);
   bpw(0x54, 0x000015);
   bpw(0x52, (1 << 14) | 3);
}

/* Textures the CPU writes over once they are drawn with, some of them after a picture that is
 * not shown yet: what was drawn before stays what it was. Nothing is read until all are. An
 * empty FIFO does not tell that a texture has been read, so this never goes by that. */
static void textures_round(void)
{
   const int waited_idle = waits_idle;
   u32 d, i;
   waits_idle = 0;
   cells_begin();
   plain_state();
   random_format();
   for (d = 0; d < TEXTURE_DRAWS; d++)
      tev_cells(d);
   textures_begin();
   for (d = 0; d < TEXTURE_DRAWS; d++)
   {
      /* of 8 by 8 or 16 by 8, in RGB5A3's blocks of 4 by 4 with a color each */
      const u32 wide = below(2);
      const u32 address = TEXTURES_ADDRESS + wide * 0x1000;
      u32 block, color;
      for (block = 0; block < 4u << wide; block++)
      {
         color = 0x8000 | below(0x8000);
         for (i = 0; i < 8; i++)
            write32(0x80000000u | (address + block * 32 + i * 4), color << 16 | color);
      }
      bpw(0x66, 0x1000);
      texture_state(0, 0, 0, 5, 8u << wide, 8, address, 0);
      texture_quad(d, 0.0f, 0.0f, 1.0f, 1.0f);
      if (below(3))
         picture_copy();
      send();
   }
   textures_end();
   waits_idle = waited_idle;
   for (i = 0; i < 48; i++)
      peek(below(32) * 20 + 10, below(16) * 30 + 15, 0);
}

/* All the registers, as gxgen has them in the log's header */
static void initial_state(void)
{
   u32 i, zeros16[16];
   memset(zeros16, 0, sizeof(zeros16));
   for (i = 0; i < 256; i++)
   {
      /* not those that do something */
      if ((i >= 0x45 && i <= 0x48) || i == 0x52 || (i >= 0x55 && i <= 0x57)
            || (i >= 0x60 && i <= 0x67) || i == 0xfe)
         continue;
      bpw(i, bp[i]);
   }
   for (i = 0; i < 8; i++)
   {
      cpw(0x70 + i, cp[0x70 + i]);
      cpw(0x80 + i, 0x80000000u);
      cpw(0x90 + i, 0);
   }
   cpw(0x30, 0);
   cpw(0x40, 0);
   cpw(0x50, cp[0x50]);
   cpw(0x60, 0);
   for (i = 0; i < 0x100; i += 16)
      xfw(i, zeros16, 16);
   xfw(0, xfmem, 12);
   for (i = 0; i < 0x58; i++)
      xf1(0x1000 + i, xfregs[i]);
}

/* ---- the program */

static u32 code[192];
static u32 ncode;

static void emit(u32 insn)
{
   if (ncode == sizeof(code) / sizeof(code[0]))
   {
      fprintf(stderr, "readback: the program is too long\n");
      exit(1);
   }
   code[ncode++] = insn;
}

#define ADDI 14u
#define ADDIS 15u
#define CMPWI 11u
#define ORI 24u
#define ANDI 28u
#define LWZ 32u
#define STW 36u
#define LHZ 40u
#define STH 44u

static void d_form(u32 op, u32 rt, u32 ra, u32 imm)
{
   emit((op << 26) | (rt << 21) | (ra << 16) | (imm & 0xffffu));
}

static void li32(u32 r, u32 v)
{
   d_form(ADDIS, r, 0, v >> 16);
   d_form(ORI, r, r, v);
}

#define BEQ 0x41820000u
#define BNE 0x40820000u
#define BDNZ 0x42000000u

static void branch(u32 to)
{
   emit((18u << 26) | (((to - ncode) * 4u) & 0x03fffffcu));
}

static u32 branch_if(u32 how, u32 to)
{
   emit(how | (((to - ncode) * 4u) & 0xfffcu));
   return ncode - 1;
}

static void aim(u32 at)
{
   code[at] = (code[at] & 0xffff0003u) | (((ncode - at) * 4u) & 0xfffcu);
}

#define R_CP 3u
#define R_PI 5u
#define R_GP 6u
#define R_LIST 7u
#define R_STEP 8u
#define R_A 9u
#define R_B 10u

static void store16(u32 base, u32 offset, u32 v)
{
   li32(R_A, v);
   d_form(STH, R_A, base, offset);
}

static void store32(u32 base, u32 offset, u32 v)
{
   li32(R_A, v);
   d_form(STW, R_A, base, offset);
}

static void address_register(u32 offset, u32 v)
{
   store16(R_CP, offset, v & 0xffffu);
   store16(R_CP, offset + 2, v >> 16);
}

static void write_code(void)
{
   u32 next, skip, loop, i;

   li32(R_CP, 0xcc000000u);
   li32(R_PI, 0xcc003000u);
   li32(R_GP, 0xcc008000u);
   li32(R_LIST, LIST_ADDRESS);

   /* the FIFO, linked: its start and end, watermarks, distance and both pointers */
   store16(R_CP, 0x02, 0);
   address_register(0x20, FIFO_BASE);
   address_register(0x24, FIFO_END);
   address_register(0x28, FIFO_BYTES - 0x4000u);
   address_register(0x2c, 0x4000u);
   address_register(0x30, 0);
   address_register(0x34, FIFO_BASE);
   address_register(0x38, FIFO_BASE);
   store32(R_PI, 0x0c, FIFO_BASE);
   store32(R_PI, 0x10, FIFO_END);
   store32(R_PI, 0x14, FIFO_BASE);
   store16(R_CP, 0x02, 0x11);
   li32(R_B, PE_REGISTER(0));
   store16(R_B, 0x0a, PE_FINISH | PE_FINISH_ENABLE);

   next = ncode;
   d_form(LWZ, R_STEP, R_LIST, 0);

   d_form(CMPWI, 0, R_STEP, STEP_SEND);
   skip = branch_if(BNE, 0);
   d_form(LWZ, R_A, R_LIST, 4);
   emit(0x7c0903a6u | (R_A << 21)); /* mtctr */
   d_form(ADDI, R_LIST, R_LIST, 8);
   loop = ncode;
   d_form(LWZ, R_A, R_LIST, 0);
   d_form(ADDI, R_LIST, R_LIST, 4);
   d_form(STW, R_A, R_GP, 0);
   branch_if(BDNZ, loop);
   branch(next);
   aim(skip);

   d_form(CMPWI, 0, R_STEP, STEP_WAIT);
   skip = branch_if(BNE, 0);
   emit(0x7c0004acu); /* sync */
   loop = ncode;
   if (waits_idle)
   {
      d_form(LHZ, R_A, R_CP, 0);
      d_form(ANDI, R_A, R_A, CP_IDLE);
      d_form(CMPWI, 0, R_A, CP_IDLE);
      branch_if(BNE, loop);
   }
   else
   {
      d_form(LWZ, R_A, R_PI, 0);
      d_form(ANDI, R_A, R_A, PI_PE_FINISH);
      branch_if(BEQ, loop);
   }
   li32(R_B, PE_REGISTER(0));
   store16(R_B, 0x0a, PE_FINISH | PE_FINISH_ENABLE);
   d_form(ADDI, R_LIST, R_LIST, 4);
   branch(next);
   aim(skip);

   d_form(CMPWI, 0, R_STEP, STEP_PAUSE);
   skip = branch_if(BNE, 0);
   li32(R_A, PAUSE_LOOPS);
   emit(0x7c0903a6u | (R_A << 21)); /* mtctr */
   branch_if(BDNZ, ncode);
   d_form(ADDI, R_LIST, R_LIST, 4);
   branch(next);
   aim(skip);

   for (i = STEP_WRITE32; i <= STEP_READ16; i++)
   {
      const int is_read = i >= STEP_READ32, is_half = i == STEP_WRITE16 || i == STEP_READ16;
      d_form(CMPWI, 0, R_STEP, i);
      skip = branch_if(BNE, 0);
      d_form(LWZ, R_A, R_LIST, 4);
      if (is_read)
      {
         d_form(is_half ? LHZ : LWZ, R_B, R_A, 0);
         d_form(STW, R_B, R_LIST, 8);
      }
      else
      {
         d_form(LWZ, R_B, R_LIST, 8);
         d_form(is_half ? STH : STW, R_B, R_A, 0);
      }
      d_form(ADDI, R_LIST, R_LIST, is_read ? 16 : 12);
      branch(next);
      aim(skip);
   }

   /* the end */
   li32(R_B, DONE_ADDRESS);
   store32(R_B, 0, 1);
   branch(ncode);
   while (ncode % 8u)
      emit(0x60000000u);
}

static void word_to(FILE *f, u32 v)
{
   fputc((int)(v >> 24), f);
   fputc((int)((v >> 16) & 0xffu), f);
   fputc((int)((v >> 8) & 0xffu), f);
   fputc((int)(v & 0xffu), f);
}

static int write_program(const char *path)
{
   u32 header[64], i;
   FILE *f;
   write_code();
   while (nsteps % 8u)
      step(STEP_END);
   f = fopen(path, "wb");
   if (!f)
   {
      fprintf(stderr, "readback: cannot write %s\n", path);
      return 1;
   }
   /* a text section and a data one */
   memset(header, 0, sizeof(header));
   header[0] = 0x100;
   header[7] = 0x100 + ncode * 4u;
   header[18] = LOAD_ADDRESS;
   header[25] = LIST_ADDRESS;
   header[36] = ncode * 4u;
   header[43] = nsteps * 4u;
   header[56] = LOAD_ADDRESS;
   for (i = 0; i < 64; i++)
      word_to(f, header[i]);
   for (i = 0; i < ncode; i++)
      word_to(f, code[i]);
   for (i = 0; i < nsteps; i++)
      word_to(f, steps[i]);
   fclose(f);
   printf("%s: %u steps' words\n", path, nsteps);
   return 0;
}

static int generate(const char *path, u32 seed, u32 rounds)
{
   u32 k, i;
   /* gxgen's registers, by its own hand: a log goes nowhere */
   gxgen_registers(480);
   random_seed = seed;
   for (i = 0; i < FRAME_WRITES; i++)
   {
      frame_writes[i] = (struct ram_write *)calloc(rounds, sizeof(struct ram_write));
      if (!frame_writes[i])
         return 1;
   }
   frame_nwrites = (u32 *)calloc(rounds, sizeof(u32));
   if (!frame_nwrites)
      return 1;

   initial_state();
   show_picture();
   for (k = 0; k < rounds; k++)
   {
      round_now = k;
      random_state = seed * 100003 + k * 7919 + 1;
      switch (k % 7)
      {
         case 0:
            pixels_round(k);
            break;
         case 1:
            pokes_round();
            break;
         case 2:
            formats_round();
            break;
         case 3:
            clears_round();
            break;
         case 4:
            box_round();
            break;
         case 5:
            counters_round();
            break;
         default:
            textures_round();
            break;
      }
      step(STEP_PAUSE);
   }
   step(STEP_END);
   return write_program(path);
}

/* ---- the comparison */

static u8 *load_ram(const char *path, u32 *size)
{
   FILE *f = fopen(path, "rb");
   u8 *data = NULL;
   long bytes = 0;
   if (f && !fseek(f, 0, SEEK_END) && (bytes = ftell(f)) > 0 && !fseek(f, 0, SEEK_SET)
         && (data = (u8 *)malloc((size_t)bytes)) != NULL)
   {
      if (fread(data, 1, (size_t)bytes, f) != (size_t)bytes)
      {
         free(data);
         data = NULL;
      }
   }
   if (f)
      fclose(f);
   if (!data)
      fprintf(stderr, "readback: cannot read %s\n", path);
   *size = (u32)bytes;
   return data;
}

static u32 word_at(const u8 *ram, u32 address)
{
   const u8 *p = ram + (address & 0x01ffffffu);
   return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3];
}

static u32 apart(u32 a, u32 b)
{
   return a > b ? a - b : b - a;
}

static int is_same(u32 kind, u32 a, u32 b)
{
   u32 i;
   switch (kind)
   {
      case KIND_COLOR:
      case KIND_COLOR6:
      case KIND_COLOR565:
      case KIND_POKED_COLOR:
         /* the last are of 6 bits or 8 */
         for (i = 0; i < 32; i += 8)
         {
            if (apart(a >> i & 0xff, b >> i & 0xff)
                  > (kind == KIND_COLOR ? 3u : kind == KIND_COLOR565 ? 17u : 9u))
               return 0;
         }
         return 1;
      case KIND_DEPTH:
      case KIND_POKED_DEPTH:
      case KIND_DEPTH16:
         return apart(a, b) <= 2;
      case KIND_COUNTER_IN:
         return 1;
      default:
         return a == b;
   }
}

static int compare(const char *path, const char *reference, int is_verbose)
{
   u32 total[KINDS], off[KINDS], size, reference_size, at = LIST_ADDRESS, i;
   u8 *a = load_ram(path, &size), *b = load_ram(reference, &reference_size);
   int status = 0;
   if (!a || !b)
      return 1;
   memset(total, 0, sizeof(total));
   memset(off, 0, sizeof(off));
   if (word_at(a, DONE_ADDRESS) != 1 || word_at(b, DONE_ADDRESS) != 1)
   {
      printf("not through: %s\n", word_at(a, DONE_ADDRESS) != 1 ? path : reference);
      return 1;
   }
   for (;;)
   {
      const u32 what = word_at(b, at);
      if ((at & 0x01ffffffu) + 16 > size || (at & 0x01ffffffu) + 16 > reference_size
            || what > STEP_READ16)
      {
         printf("not a list of steps\n");
         return 1;
      }
      if (what == STEP_END)
         break;
      if (what == STEP_SEND)
         at += 8 + word_at(b, at + 4) * 4;
      else if (what == STEP_WAIT || what == STEP_PAUSE)
         at += 4;
      else if (what < STEP_READ32)
         at += 12;
      else
      {
         const u32 address = word_at(b, at + 4), info = word_at(b, at + 12);
         const u32 kind = info & 0xff, mine = word_at(a, at + 8), its = word_at(b, at + 8);
         total[kind]++;
         if (!is_same(kind, mine, its))
         {
            off[kind]++;
            status = 1;
            if (is_verbose)
               printf("round %u %s at %08x (%u, %u): %08x, and %08x of the software renderer\n",
                     info >> 8, kind_names[kind], address, address >> 2 & 0x3ff,
                     address >> 12 & 0x3ff, mine, its);
         }
         at += 16;
      }
   }
   for (i = 0; i < KINDS; i++)
      printf("%s=%u/%u%s", i == KIND_COLOR6 ? "colors6" : kind_names[i], off[i], total[i],
            i + 1 < KINDS ? ", " : "\n");
   free(a);
   free(b);
   return status;
}

int main(int argc, char **argv)
{
   const size_t length = argc > 1 ? strlen(argv[1]) : 0;
   if (length > 4 && !strcmp(argv[1] + length - 4, ".dol"))
   {
      waits_idle = argc > 4 && !strcmp(argv[4], "idle");
      return generate(argv[1], argc > 2 ? (u32)atoi(argv[2]) : 1,
            argc > 3 ? (u32)atoi(argv[3]) : 48);
   }
   if (argc < 3)
   {
      fprintf(stderr, "usage: readback <out.dol> [seed] [rounds] [idle]\n"
                      "       readback <ram> <ram of the software renderer> [-v]\n");
      return 2;
   }
   return compare(argv[1], argv[2], argc > 3 && !strcmp(argv[3], "-v"));
}
