/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* What a power loss would leave of the files with saves, for memcard.sh, nand.sh, gbadev.sh,
 * sdsync.sh and tricards.sh: a library loaded before the core, on Linux, that has in the folder
 * POWERLOSS the bytes of each file as they were when the disk last had them for certain. A rename
 * reaches the disk at once, as on file systems that write names first, so a file renamed without
 * waiting for the disk is an empty one there.
 *
 * With POWERLOSS_FAILS=n the disk takes none of the first n files it is waited for. */

#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int waited;

static const char *kept_name(const char *path)
{
   static const char *const kinds[] = { ".gci", ".raw", ".srm", ".bin", ".tmp" };
   const char *name                 = strrchr(path, '/');
   unsigned i;
   for (i = 0; getenv("POWERLOSS") && i < sizeof(kinds) / sizeof(*kinds); i++)
   {
      if (strstr(path, kinds[i]))
         return name ? name + 1 : path;
   }
   return NULL;
}

/* A file, or an empty one for none, into the folder */
static void keep(const char *from, const char *name)
{
   static char block[65536];
   char to[4096];
   FILE *in, *out;
   size_t got;
   if (strlen(getenv("POWERLOSS")) + strlen(name) + 2 > sizeof(to))
      return;
   sprintf(to, "%s/%s", getenv("POWERLOSS"), name);
   in  = from ? fopen(from, "rb") : NULL;
   out = fopen(to, "wb");
   while (in && out && (got = fread(block, 1, sizeof(block), in)) > 0)
      fwrite(block, 1, got, out);
   if (in)
      fclose(in);
   if (out)
      fclose(out);
}

int fsync(int fd)
{
   static int (*next)(int);
   char link[64], path[4096];
   const char *name;
   const char *fails = getenv("POWERLOSS_FAILS");
   ssize_t length;
   if (!next)
      *(void **)&next = dlsym(RTLD_NEXT, "fsync");
   sprintf(link, "/proc/self/fd/%d", fd);
   length = readlink(link, path, sizeof(path) - 1);
   path[length > 0 ? length : 0] = '\0';
   name = kept_name(path);
   if (!name)
      return next(fd);
   if (fails && waited++ < atoi(fails))
   {
      errno = EIO;
      return -1;
   }
   keep(path, name);
   return 0;
}

int rename(const char *from, const char *to)
{
   static int (*next)(const char *, const char *);
   const char *name = kept_name(to);
   int result;
   if (!next)
      *(void **)&next = dlsym(RTLD_NEXT, "rename");
   result = next(from, to);
   /* only moved elsewhere, it is as it was there */
   if (!result && name && (!kept_name(from) || strcmp(kept_name(from), name)))
   {
      char synced[4096];
      const char *old = kept_name(from);
      synced[0] = '\0';
      if (old && strlen(getenv("POWERLOSS")) + strlen(old) + 2 <= sizeof(synced))
         sprintf(synced, "%s/%s", getenv("POWERLOSS"), old);
      keep(synced, name);
      if (synced[0])
         remove(synced);
   }
   return result;
}
