/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Common/Image.h"

#include <stdlib.h>

#include <formats/image.h>
#include <formats/rpng.h>
#include <libretro.h>
#include <streams/interface_stream.h>

#include "Common/Logging/LogC.h"

bool common_load_png(const uint8_t *input, size_t input_size, common_image_alloc_t alloc,
      void *user, uint32_t *width_out, uint32_t *height_out)
{
   struct rpng_info info;
   rpng_t *rpng    = rpng_alloc();
   void *out       = NULL;
   unsigned width  = 0;
   unsigned height = 0;
   int ret         = IMAGE_PROCESS_ERROR;

   if (!rpng)
      return false;
   /* rpng only reads the buffer it is lent */
   if (rpng_set_buf_ptr(rpng, (void*)input, input_size) && rpng_start(rpng))
   {
      while (rpng_iterate_image(rpng))
      {
      }
      if (rpng_is_valid(rpng) && rpng_get_info(rpng, &info))
      {
         /* decoded straight into the caller's buffer: R, G, B, A bytes */
         uint8_t *pixels = alloc(user, (size_t)info.width * info.height * 4);
         if (pixels && rpng_set_output(rpng, (uint32_t*)pixels, info.width))
         {
            do
               ret = rpng_process_image(rpng, &out, input_size, &width, &height, true);
            while (ret == IMAGE_PROCESS_NEXT);
         }
      }
   }
   rpng_free(rpng);
   if (ret != IMAGE_PROCESS_END)
      return false;
   *width_out  = width;
   *height_out = height;
   return true;
}

bool common_save_png(const char *path, const uint8_t *input, uint32_t width, uint32_t height,
      uint32_t stride)
{
   bool ok;
   intfstream_t *stream = intfstream_open_file(path, RETRO_VFS_FILE_ACCESS_WRITE,
         RETRO_VFS_FILE_ACCESS_HINT_NONE);

   if (!stream)
      return false;
   ok = rpng_save_image_stream_fmt(input, stream, width, height, (signed)stride,
         RPNG_PIXFMT_RGBA32, NULL);
   intfstream_close(stream);
   free(stream);
   if (!ok)
      common_log(COMMON_LOG_LERROR, COMMON_LOG_FRAMEDUMP, __FILE__, __LINE__,
            "Failed to save %u by %u image to %s", (unsigned)width, (unsigned)height, path);
   return ok;
}
