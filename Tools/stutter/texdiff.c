/* Compares the pictures two renderers made of a stream of gxgen.c's
 * rectangles with a texture each (textures.sh).
 *
 *    texdiff <directory> <directory of the software renderer's>
 *
 * The pictures are stutter.c's: <number>-<width>x<height>.rgba. Those of
 * the same frame are found by the number drawn at the top left, as the
 * squares of its bits. In each rectangle a pixel counts where its
 * brightness is not within NEAR_LUMA of that of any pixel around it in the
 * other's: the software renderer's colours went through the console's
 * YUV 4:2:2 and are smeared to the side, a texel's edge may be a pixel
 * further where a coordinate is right on it, and the level of detail a
 * 16th of a level more. SHARE of a hundred of its pixels may count.
 *
 * Exits 0 where every rectangle is the same, 1 otherwise and with a line
 * for each that is not.
 *
 * C89, no dependencies. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define WIDTH 640
#define HEIGHT 528
#define SIZE (WIDTH * HEIGHT * 4)
#define PICTURES 256
#define NUMBER_BITS 12
#define NEAR_LUMA 20
#define SHARE 5
#define RECT_WIDTH 160
#define RECT_HEIGHT 120

static unsigned char s_luma[2][WIDTH * HEIGHT];
static unsigned char s_picture[SIZE];

/* A picture's brightness, and the number drawn in it; -1 where there is none */
static int load(const char *dir, int n, int swapped, unsigned char *luma)
{
   char path[4096];
   FILE *file;
   size_t size;
   int i, number = 0, rows = 1;

   if (strlen(dir) > sizeof(path) - 64)
      return -1;
   sprintf(path, "%s/%05d-%dx%d.rgba", dir, n, WIDTH, HEIGHT);
   file = fopen(path, "rb");
   if (!file)
   {
      /* a field of the software renderer's, which stretches nothing */
      sprintf(path, "%s/%05d-%dx%d.rgba", dir, n, WIDTH, HEIGHT / 2);
      file = fopen(path, "rb");
      rows = 2;
   }
   if (!file)
      return -1;
   size = fread(s_picture, 1, SIZE / rows, file);
   fclose(file);
   if (size != (size_t)(SIZE / rows))
      return -1;
   for (i = HEIGHT - 1; rows == 2 && i > 0; i--)
      memmove(s_picture + i * WIDTH * 4, s_picture + i / 2 * WIDTH * 4, WIDTH * 4);
   for (i = 0; i < WIDTH * HEIGHT; i++)
   {
      const unsigned char *p = s_picture + i * 4;
      const int red = p[swapped ? 2 : 0];
      const int blue = p[swapped ? 0 : 2];
      luma[i] = (unsigned char)((66 * red + 129 * p[1] + 25 * blue) >> 8);
   }
   for (i = 0; i < NUMBER_BITS; i++)
   {
      if (luma[6 * WIDTH + 8 + 16 * i] > 100)
         number |= 1 << i;
   }
   return number;
}

/* Whether the other picture has it there or next to it */
static int has_near(const unsigned char *other, int x, int y, int value)
{
   int dx, dy;
   for (dy = -1; dy <= 1; dy++)
   {
      for (dx = -1; dx <= 1; dx++)
      {
         const int d = other[(y + dy) * WIDTH + x + dx] - value;
         if (d <= NEAR_LUMA && d >= -NEAR_LUMA)
            return 1;
      }
   }
   return 0;
}

/* The pixels of a rectangle that count, in hundredths */
static int differing(int rect)
{
   const int left = rect % 4 * RECT_WIDTH + 2;
   const int top = rect / 4 * RECT_HEIGHT + (rect ? 2 : 20);
   const int right = (rect % 4 + 1) * RECT_WIDTH - 2;
   const int bottom = (rect / 4 + 1) * RECT_HEIGHT - 2;
   int x, y, n = 0;

   for (y = top; y < bottom; y++)
   {
      for (x = left; x < right; x++)
      {
         const int i = y * WIDTH + x;
         n += !has_near(s_luma[1], x, y, s_luma[0][i]) || !has_near(s_luma[0], x, y, s_luma[1][i]);
      }
   }
   return n * 100 / ((right - left) * (bottom - top));
}

int main(int argc, char **argv)
{
   static int numbers[PICTURES];
   int i, j, rect, frames = 0, bad = 0;

   if (argc != 3)
   {
      fprintf(stderr, "usage: %s <directory> <the software renderer's>\n", argv[0]);
      return 2;
   }
   for (j = 0; j < PICTURES; j++)
      numbers[j] = load(argv[2], j, 1, s_luma[1]);
   for (i = 0; i < PICTURES; i++)
   {
      const int number = load(argv[1], i, 0, s_luma[0]);
      if (number < 0)
         continue;
      for (j = 0; j < PICTURES && numbers[j] != number; j++)
         ;
      if (j == PICTURES)
         continue;
      load(argv[2], j, 1, s_luma[1]);
      frames++;
      for (rect = 0; rect < 16; rect++)
      {
         const int share = differing(rect);
         if (share > SHARE)
         {
            printf("frame %d rectangle %d: %d%% differs\n", number, rect, share);
            bad++;
         }
      }
   }
   printf("frames=%d different=%d\n", frames, bad);
   return bad != 0;
}
