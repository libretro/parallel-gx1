/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/IOS/FS/NandFs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <compat/strl.h>
#include <file/file_path.h>
#include <retro_dirent.h>
#include <retro_miscellaneous.h>
#include <streams/file_stream.h>

#include "Common/CommonPaths.h"
#include "Common/FileUtil.h"
#include "Common/LastingFiles.h"
#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "Common/NandPaths.h"
#include "Common/PointerWrap.h"
#include "Common/RFile.h"
#include "Common/StringUtil.h"
#include "Common/Swap.h"
#include "Core/HeldLog.h"

#define NAND_FS_NUM_HANDLES 16
/* Longer than any path the file system takes: a longer one does not open */
#define NAND_FS_HANDLE_PATH_SIZE 256
/* A host path: the root and an escaped path of the NAND */
#define NAND_FS_HOST_PATH_SIZE 2048
/* Files in savestates go through a buffer of this size */
#define NAND_FS_STATE_CHUNK_SIZE 65536
/* Where what is deleted goes while a held state has it, in the root: a longer name than the
 * emulated system can see */
#define NAND_FS_KEPT_DIRECTORY "deleted-since-a-savestate"

/* An entry in the FST's file: its name, not terminated when it is 12 characters, its uid, its
 * gid, whether it is a file, its modes, its attribute, 4 bytes unknown and how many children it
 * has, which come after it, all big endian */
#define NAND_FS_FST_ENTRY_SIZE 0x20
#define NAND_FS_FST_NAME_SIZE 12
#define NAND_FS_FST_UID 0x0c
#define NAND_FS_FST_GID 0x10
#define NAND_FS_FST_IS_FILE 0x12
#define NAND_FS_FST_MODES 0x13
#define NAND_FS_FST_ATTRIBUTE 0x16
#define NAND_FS_FST_NUM_CHILDREN 0x1c

/* The FST is only for metadata and the order of files. Whether one is there is asked of the host:
 * a NAND's directory need not have an FST, and files can be added to it and removed by hand. */
typedef struct nand_fs_entry
{
   /* A path's components are not held to a file name's length; the file keeps 12 characters */
   char name[NAND_FS_MAX_PATH_LENGTH + 1];
   nand_fs_metadata_t data;
   /* Owned, a directory's, the newest last */
   struct nand_fs_entry *children;
   uint32_t child_count;
   uint32_t child_capacity;
} nand_fs_entry_t;

typedef struct nand_fs_handle
{
   bool opened;
   uint8_t mode;
   char path[NAND_FS_HANDLE_PATH_SIZE];
   int host_file; /* into host_files, -1 for none */
   uint32_t offset;
} nand_fs_handle_t;

/* One file shared by every handle open on the same path, so all accesses to it are strongly
 * ordered like on the Wii */
typedef struct nand_fs_host_file
{
   RFILE *file;
   char path[NAND_FS_HOST_PATH_SIZE];
   unsigned refs;
   bool is_written;
} nand_fs_host_file_t;

/* What it takes to undo a change of the NAND, for held_log_add. Each is undone by one of the
 * others, or by one like it. */
typedef enum nand_fs_change_kind
{
   NAND_FS_WROTE, /* over data_size bytes at offset, in a file that was size long */
   NAND_FS_MADE,  /* the file or directory at path */
   NAND_FS_TOOK,  /* that, now in the kept directory, and its entry, which was at index */
   NAND_FS_MOVED, /* what was at path, its entry at index, to new_path */
   NAND_FS_SET    /* the metadata there, entry.data before */
} nand_fs_change_kind_t;

typedef struct nand_fs_change
{
   nand_fs_change_kind_t kind;
   char path[NAND_FS_HANDLE_PATH_SIZE];
   char new_path[NAND_FS_MAX_PATH_LENGTH + 1];
   uint32_t kept; /* the name in the kept directory, 0 for none */
   uint32_t index;
   bool has_entry;
   nand_fs_entry_t entry; /* its children owned */
   uint32_t offset;
   uint32_t data_size;
   uint32_t size;
   /* a write's bytes come after it */
} nand_fs_change_t;

/* In a netplay session of another's: where the directories are that came with its state */
#define NAND_FS_SHARED_DIRECTORIES 3
static struct
{
   char path[PATH_MAX_LENGTH]; /* "" for none */
   char directories[NAND_FS_SHARED_DIRECTORIES][NAND_FS_MAX_PATH_LENGTH + 1];
} s_guest;

struct nand_fs
{
   held_log_t log;
   bool has_kept; /* the kept directory was made */
   nand_fs_entry_t root;
   char *root_path; /* owned, without a trailing separator */
   uint64_t shared_title;
   nand_fs_host_file_t host_files[NAND_FS_NUM_HANDLES];
   nand_fs_handle_t handles[NAND_FS_NUM_HANDLES];
};

static void nand_fs_log_error(const char *what, const char *path)
{
   common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_FS, __FILE__, __LINE__, "%s: %s", what, path);
}

static void nand_fs_alert(const char *what)
{
   common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
         "IOS_FS: %s", what);
}

int32_t nand_fs_ipc_result(nand_fs_result_t result)
{
   return result == NAND_FS_SUCCESS ? 0 : -(int32_t)result - 100;
}

/* Paths */

static bool nand_fs_is_valid_non_root_path(const char *path)
{
   /* one past the longest valid length is enough to tell */
   const char *const end = (const char*)memchr(path, '\0', NAND_FS_MAX_PATH_LENGTH + 1);
   return end && end - path > 1 && path[0] == '/' && end[-1] != '/';
}

static bool nand_fs_is_valid_path(const char *path)
{
   return (path[0] == '/' && !path[1]) || nand_fs_is_valid_non_root_path(path);
}

/* The parent of a valid path but the root's into parent, of NAND_FS_MAX_PATH_LENGTH + 1; the file
 * name returned is the end of path */
static const char *nand_fs_split_path(const char *path, char *parent)
{
   const char *const separator = strrchr(path, '/');
   const size_t length         = separator == path ? 1 : (size_t)(separator - path);
   memcpy(parent, path, length);
   parent[length] = '\0';
   return separator + 1;
}

/* The host's path into out, of NAND_FS_HOST_PATH_SIZE; false when it does not fit */
static bool nand_fs_host_path(const nand_fs_t *fs, const char *path, char *out)
{
   const char *root = fs->root_path;
   size_t root_length;
   unsigned i;
   for (i = 0; s_guest.path[0] && i < NAND_FS_SHARED_DIRECTORIES; i++)
   {
      const size_t length = strlen(s_guest.directories[i]);
      if (length && !strncmp(path, s_guest.directories[i], length)
            && (!path[length] || path[length] == '/'))
         root = s_guest.path;
   }
   root_length = strlen(root);
   if (path[0] != '/' || root_length >= NAND_FS_HOST_PATH_SIZE)
      return false;
   memcpy(out, root, root_length);
   return common_nand_escape_path(path, out + root_length, NAND_FS_HOST_PATH_SIZE - root_length);
}

/* What was written is to last, but for what is in /tmp */
static void nand_fs_add_lasting(const nand_fs_t *fs, const char *path)
{
   char host_path[NAND_FS_HOST_PATH_SIZE];
   if (strncmp(path, "/tmp/", 5) && nand_fs_host_path(fs, path, host_path))
      lasting_files_add(host_path);
}

/* The FST */

static void nand_fs_free_children(nand_fs_entry_t *entry)
{
   uint32_t i;
   for (i = 0; i < entry->child_count; i++)
      nand_fs_free_children(&entry->children[i]);
   free(entry->children);
   entry->children       = NULL;
   entry->child_count    = 0;
   entry->child_capacity = 0;
}

/* A zeroed one after parent's other children, which it may move; NULL when out of memory */
static nand_fs_entry_t *nand_fs_add_child(nand_fs_entry_t *parent)
{
   nand_fs_entry_t *child;
   if (parent->child_count == parent->child_capacity)
   {
      const uint32_t capacity      = parent->child_capacity ? parent->child_capacity * 2 : 4;
      nand_fs_entry_t *const grown = (nand_fs_entry_t*)realloc(parent->children,
            capacity * sizeof(*grown));
      if (!grown)
         return NULL;
      parent->children       = grown;
      parent->child_capacity = capacity;
   }
   child = &parent->children[parent->child_count++];
   memset(child, 0, sizeof(*child));
   return child;
}

static nand_fs_entry_t *nand_fs_find_child(const nand_fs_entry_t *parent, const char *name)
{
   uint32_t i;
   for (i = 0; i < parent->child_count; i++)
   {
      if (!strcmp(parent->children[i].name, name))
         return &parent->children[i];
   }
   return NULL;
}

/* Closes the gap that child leaves, without what is under it */
static void nand_fs_drop_child(nand_fs_entry_t *parent, nand_fs_entry_t *child)
{
   const size_t after = parent->child_count - (size_t)(child - parent->children) - 1;
   memmove(child, child + 1, after * sizeof(*child));
   parent->child_count--;
}

static void nand_fs_set_modes(nand_fs_entry_t *entry, uint8_t owner, uint8_t others)
{
   entry->data.modes.owner = owner;
   entry->data.modes.group = others;
   entry->data.modes.other = others;
}

static void nand_fs_reset_fst(nand_fs_t *fs)
{
   nand_fs_free_children(&fs->root);
   memset(&fs->root, 0, sizeof(fs->root));
   fs->root.name[0] = '/';
   /* Mode 0x16 (Directory | Owner_None | Group_Read | Other_Read) in the FS sysmodule */
   nand_fs_set_modes(&fs->root, NAND_FS_NONE, NAND_FS_READ);
}

static bool nand_fs_fst_path(const nand_fs_t *fs, const char *suffix, char *out)
{
   /* a guest's has the whole NAND too */
   const int length = snprintf(out, NAND_FS_HOST_PATH_SIZE, "%s/fst.bin%s",
         s_guest.directories[0][0] ? s_guest.path : fs->root_path, suffix);
   return length >= 0 && length < NAND_FS_HOST_PATH_SIZE;
}

/* The entry at *data, and those under it; *data goes on past them */
static bool nand_fs_parse_entry(const uint8_t **data, const uint8_t *end, unsigned depth,
      nand_fs_entry_t *entry)
{
   const uint8_t *const in = *data;
   uint32_t num_children;
   uint32_t i;

   /* as deep as a path can name, which what is in a directory that was moved can be */
   if (depth > NAND_FS_MAX_PATH_LENGTH / 2 || end - in < NAND_FS_FST_ENTRY_SIZE)
      return false;
   *data += NAND_FS_FST_ENTRY_SIZE;

   memcpy(entry->name, in, NAND_FS_FST_NAME_SIZE);
   entry->name[NAND_FS_FST_NAME_SIZE] = '\0';
   entry->data.uid         = common_read_be32(in + NAND_FS_FST_UID);
   entry->data.gid         = common_read_be16(in + NAND_FS_FST_GID);
   entry->data.is_file     = in[NAND_FS_FST_IS_FILE] != 0;
   entry->data.modes.owner = in[NAND_FS_FST_MODES];
   entry->data.modes.group = in[NAND_FS_FST_MODES + 1];
   entry->data.modes.other = in[NAND_FS_FST_MODES + 2];
   entry->data.attribute   = in[NAND_FS_FST_ATTRIBUTE];

   num_children = common_read_be32(in + NAND_FS_FST_NUM_CHILDREN);
   for (i = 0; i < num_children; i++)
   {
      nand_fs_entry_t *const child = nand_fs_add_child(entry);
      if (!child || !nand_fs_parse_entry(data, end, depth + 1, child))
         return false;
   }
   return true;
}

static void nand_fs_load_fst(nand_fs_t *fs)
{
   char path[NAND_FS_HOST_PATH_SIZE];
   nand_fs_entry_t root;
   rfile_loan_t file;
   const uint8_t *data;

   if (!nand_fs_fst_path(fs, "", path) || !rfile_loan_begin(&file, path))
      return;

   memset(&root, 0, sizeof(root));
   data = file.data;
   if (data && nand_fs_parse_entry(&data, data + file.size, 0, &root))
   {
      nand_fs_free_children(&fs->root);
      fs->root = root;
   }
   else
   {
      nand_fs_log_error("Failed to parse the FST, as an entry was invalid", path);
      nand_fs_free_children(&root);
   }
   rfile_loan_end(&file);
}

static size_t nand_fs_count_entries(const nand_fs_entry_t *entry)
{
   size_t count = 1;
   uint32_t i;
   for (i = 0; i < entry->child_count; i++)
      count += nand_fs_count_entries(&entry->children[i]);
   return count;
}

/* The entry and those under it into zeroed memory; what is after them is returned */
static uint8_t *nand_fs_write_entry(const nand_fs_entry_t *entry, uint8_t *out)
{
   const uint32_t uid          = common_swap32(entry->data.uid);
   const uint16_t gid          = common_swap16(entry->data.gid);
   const uint32_t num_children = common_swap32(entry->child_count);
   const size_t name_length    = strlen(entry->name);
   uint32_t i;

   memcpy(out, entry->name,
         name_length < NAND_FS_FST_NAME_SIZE ? name_length : NAND_FS_FST_NAME_SIZE);
   memcpy(out + NAND_FS_FST_UID, &uid, sizeof(uid));
   memcpy(out + NAND_FS_FST_GID, &gid, sizeof(gid));
   out[NAND_FS_FST_IS_FILE]   = entry->data.is_file;
   out[NAND_FS_FST_MODES]     = entry->data.modes.owner;
   out[NAND_FS_FST_MODES + 1] = entry->data.modes.group;
   out[NAND_FS_FST_MODES + 2] = entry->data.modes.other;
   out[NAND_FS_FST_ATTRIBUTE] = entry->data.attribute;
   memcpy(out + NAND_FS_FST_NUM_CHILDREN, &num_children, sizeof(num_children));

   out += NAND_FS_FST_ENTRY_SIZE;
   for (i = 0; i < entry->child_count; i++)
      out = nand_fs_write_entry(&entry->children[i], out);
   return out;
}

static void nand_fs_save_fst(nand_fs_t *fs)
{
   const size_t size     = nand_fs_count_entries(&fs->root) * NAND_FS_FST_ENTRY_SIZE;
   /* The entries, and both paths, which are too large for the stack together */
   uint8_t *const data   = (uint8_t*)calloc(1, size + 2 * NAND_FS_HOST_PATH_SIZE);
   char *const path      = (char*)data + size;
   char *const temp_path = path + NAND_FS_HOST_PATH_SIZE;

   if (data)
      nand_fs_write_entry(&fs->root, data);
   if (!data || !nand_fs_fst_path(fs, "", path) || !nand_fs_fst_path(fs, ".xxx", temp_path)
         || !rfile_save(temp_path, data, (int64_t)size))
      nand_fs_alert("Failed to write new FST");
   else if (!common_file_rename(temp_path, path))
      nand_fs_alert("Failed to rename temporary FST file");
   else
      lasting_files_add(path);
   free(data);
}

/* The entry of a file or a directory that the host has, or NULL; those there is none of are made,
 * with defaults. info gets what the host has of it. */
static nand_fs_entry_t *nand_fs_get_entry(nand_fs_t *fs, const char *path,
      common_file_info_t *info)
{
   char host_path[NAND_FS_HOST_PATH_SIZE];
   nand_fs_entry_t *entry = &fs->root;
   const char *component  = path + 1;

   if (path[0] == '/' && !path[1])
   {
      info->size         = 0;
      info->exists       = true;
      info->is_directory = true;
      return entry;
   }
   if (!nand_fs_is_valid_non_root_path(path) || !nand_fs_host_path(fs, path, host_path))
      return NULL;
   common_file_stat(host_path, info);
   if (!info->exists)
      return NULL;

   while (*component)
   {
      const char *const separator = strchr(component, '/');
      const size_t length         = separator ? (size_t)(separator - component)
         : strlen(component);
      char name[NAND_FS_MAX_PATH_LENGTH + 1];
      nand_fs_entry_t *next;

      memcpy(name, component, length);
      name[length] = '\0';
      next         = nand_fs_find_child(entry, name);
      if (!next)
      {
         /* A NAND without an FST, or a file being created, whose metadata is filled in then */
         common_log(COMMON_LOG_LINFO, COMMON_LOG_IOS_FS, __FILE__, __LINE__,
               "Creating a default entry for %.*s", (int)(component + length - path), path);
         next = nand_fs_add_child(entry);
         if (!next)
            return NULL;
         memcpy(next->name, name, length + 1);
         nand_fs_set_modes(next, NAND_FS_READ_WRITE, NAND_FS_READ_WRITE);
      }
      entry      = next;
      component += length;
      if (*component)
         component++;
   }

   entry->data.is_file = !info->is_directory;
   if (entry->data.is_file && entry->child_count)
   {
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_IOS_FS, __FILE__, __LINE__,
            "%s is a file but also has children; clearing children", path);
      nand_fs_free_children(entry);
   }
   return entry;
}

static bool nand_fs_check_permission(const nand_fs_entry_t *entry, uint32_t uid, uint16_t gid,
      uint8_t mode)
{
   uint8_t allowed = entry->data.modes.other;
   if (uid == 0)
      return true;
   if (entry->data.uid == uid)
      allowed = entry->data.modes.owner;
   else if (entry->data.gid == gid)
      allowed = entry->data.modes.group;
   return (mode & allowed) == mode;
}

/* The host's files */

/* On the Wii, all file operations are strongly ordered. If a game opens the same file twice (or 8
 * times, looking at you PokePark Wii) and writes to one file handle, it will be able to
 * immediately read the written data from the other handle. On 'real' operating systems, there are
 * various buffers and caches meaning applications doing such naughty things will not get expected
 * results. So any attempt to open the same file twice is caught, and only one file is open.
 *
 * Hall of Shame:
 *    - PokePark Wii (gets stuck on the loading screen of Pikachu falling)
 *    - PokePark 2 (Also gets stuck while loading)
 *    - Wii System Menu (Can't access the system settings, gets stuck on blank screen)
 *    - The Beatles: Rock Band (saving doesn't work) */
static int nand_fs_open_host_file(nand_fs_t *fs, const char *host_path)
{
   nand_fs_host_file_t *host_file;
   int free_index = -1;
   int i;

   for (i = 0; i < NAND_FS_NUM_HANDLES; i++)
   {
      host_file = &fs->host_files[i];
      if (!host_file->refs)
      {
         if (free_index < 0)
            free_index = i;
      }
      else if (!strcmp(host_file->path, host_path))
      {
         host_file->refs++;
         return i;
      }
   }
   /* there is one for each handle, so one is always free */
   if (free_index < 0)
      return -1;

   /* All are opened to read and write; each handle has its own rights */
   host_file = &fs->host_files[free_index];
   while (!(host_file->file = rfile_open(host_path, "r+b")))
   {
      if (!rfile_may_write(host_path)
            || !common_msg_alert(true, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG,
               __FILE__, __LINE__,
               "File \"%s\" could not be opened!\n"
               "This may happen with improper permissions or use by another process.\n"
               "Press \"Yes\" to make another attempt.", host_path))
      {
         nand_fs_log_error("Could not open", host_path);
         return -1;
      }
   }
   strcpy(host_file->path, host_path);
   host_file->refs       = 1;
   host_file->is_written = false;
   return free_index;
}

static nand_fs_handle_t *nand_fs_get_handle(nand_fs_t *fs, uint32_t fd)
{
   return fd < NAND_FS_NUM_HANDLES && fs->handles[fd].opened ? &fs->handles[fd] : NULL;
}

/* The handle, with the host's file it is open on; NULL when there is none */
static nand_fs_handle_t *nand_fs_get_file(nand_fs_t *fs, uint32_t fd, RFILE **file)
{
   nand_fs_handle_t *const handle = nand_fs_get_handle(fs, fd);
   if (!handle || handle->host_file < 0)
      return NULL;
   *file = fs->host_files[handle->host_file].file;
   return handle;
}

/* False when the disk did not take all that was written */
static bool nand_fs_close_host_file(nand_fs_t *fs, nand_fs_handle_t *handle)
{
   nand_fs_host_file_t *const host_file = &fs->host_files[handle->host_file];
   bool is_written                      = true;
   if (!--host_file->refs)
   {
      is_written      = rfile_close(host_file->file) || !host_file->is_written;
      host_file->file = NULL;
      if (host_file->is_written)
         nand_fs_add_lasting(fs, handle->path);
   }
   handle->host_file = -1;
   return is_written;
}

static bool nand_fs_close_handle(nand_fs_t *fs, nand_fs_handle_t *handle)
{
   const bool is_written = handle->host_file < 0 || nand_fs_close_host_file(fs, handle);
   memset(handle, 0, sizeof(*handle));
   handle->host_file = -1;
   return is_written;
}

static void nand_fs_close_all(nand_fs_t *fs)
{
   int i;
   for (i = 0; i < NAND_FS_NUM_HANDLES; i++)
      nand_fs_close_handle(fs, &fs->handles[i]);
}

/* The host's path of a kept one, or of their directory for 0 */
static bool nand_fs_kept_path(const nand_fs_t *fs, uint32_t number, char *out)
{
   int length;
   if (number)
      length = snprintf(out, NAND_FS_HOST_PATH_SIZE, "%s/" NAND_FS_KEPT_DIRECTORY "/%u",
            fs->root_path, (unsigned)number);
   else
      length = snprintf(out, NAND_FS_HOST_PATH_SIZE, "%s/" NAND_FS_KEPT_DIRECTORY, fs->root_path);
   return length >= 0 && length < NAND_FS_HOST_PATH_SIZE;
}

static void nand_fs_undo(void *user, void *data);
static void nand_fs_forget(void *user, void *data);
static const held_log_ops_t nand_fs_log_ops = { nand_fs_undo, nand_fs_forget };

nand_fs_t *nand_fs_new(const char *root_path)
{
   size_t length       = strlen(root_path);
   nand_fs_t *const fs = (nand_fs_t*)calloc(1, sizeof(*fs));
   int i;

   while (length && root_path[length - 1] == '/')
      length--;
   if (!fs || !(fs->root_path = (char*)malloc(length + 2)))
   {
      free(fs);
      return NULL;
   }
   /* with the separator at first, for common_file_create_full_path to make it too */
   memcpy(fs->root_path, root_path, length);
   fs->root_path[length]     = '/';
   fs->root_path[length + 1] = '\0';
   common_file_create_full_path(fs->root_path);
   fs->root_path[length]     = '\0';

   fs->log.ops  = &nand_fs_log_ops;
   fs->log.user = fs;
   for (i = 0; i < NAND_FS_NUM_HANDLES; i++)
      fs->handles[i].host_file = -1;
   nand_fs_reset_fst(fs);
   nand_fs_load_fst(fs);
   return fs;
}

void nand_fs_set_shared_title(nand_fs_t *fs, uint64_t title_id)
{
   fs->shared_title = title_id;
}

void nand_fs_set_guest_path(const char *path)
{
   memset(&s_guest, 0, sizeof(s_guest));
   if (!path)
      return;
   strlcpy(s_guest.path, path, sizeof(s_guest.path));
   if (path_is_directory(path))
      common_file_delete_dir_recursively(path);
}

void nand_fs_free(nand_fs_t *fs)
{
   if (!fs)
      return;
   nand_fs_close_all(fs);
   held_log_free(&fs->log);
   if (fs->has_kept)
   {
      char host_path[NAND_FS_HOST_PATH_SIZE];
      if (nand_fs_kept_path(fs, 0, host_path))
         path_rmdir(host_path);
   }
   nand_fs_free_children(&fs->root);
   free(fs->root_path);
   free(fs);
}

nand_fs_result_t nand_fs_format(nand_fs_t *fs, uint32_t uid)
{
   char host_path[NAND_FS_HOST_PATH_SIZE];
   if (uid != 0 || !*fs->root_path)
      return NAND_FS_ACCESS_DENIED;
   held_log_free(&fs->log);
   if (!nand_fs_host_path(fs, "/", host_path) || !common_file_delete_dir_recursively(host_path)
         || !common_file_create_dir(host_path))
      return NAND_FS_UNKNOWN_ERROR;
   nand_fs_reset_fst(fs);
   nand_fs_save_fst(fs);
   nand_fs_close_all(fs);
   return NAND_FS_SUCCESS;
}

/* What a held state can go back over */

static nand_fs_change_t *nand_fs_add_change(nand_fs_t *fs, nand_fs_change_kind_t kind,
      const char *path, uint32_t data_size)
{
   nand_fs_change_t *const change = (nand_fs_change_t*)held_log_add(&fs->log,
         sizeof(*change) + data_size);
   if (!change)
      return NULL;
   memset(change, 0, sizeof(*change));
   change->kind = kind;
   strcpy(change->path, path);
   return change;
}

static bool nand_fs_delete_host(const char *host_path, bool is_directory)
{
   return is_directory ? common_file_delete_dir_recursively(host_path)
      : common_file_delete(host_path);
}

/* The entry at a path and the one it is in, without making any; NULL where there is none */
static nand_fs_entry_t *nand_fs_find_entry(nand_fs_t *fs, const char *path,
      nand_fs_entry_t **parent)
{
   nand_fs_entry_t *entry = &fs->root;
   const char *component  = path + 1;
   *parent                = NULL;
   while (entry && *component)
   {
      const char *const separator = strchr(component, '/');
      const size_t length = separator ? (size_t)(separator - component) : strlen(component);
      char name[NAND_FS_MAX_PATH_LENGTH + 1];
      if (length > NAND_FS_MAX_PATH_LENGTH)
         return NULL;
      memcpy(name, component, length);
      name[length] = '\0';
      *parent      = entry;
      entry        = nand_fs_find_child(entry, name);
      component   += length;
      if (*component)
         component++;
   }
   return entry;
}

/* Puts it where it is told among parent's, or last, with what is under it. It is freed where there
 * is no memory: those it is for get defaults then. */
static void nand_fs_insert_child(nand_fs_entry_t *parent, uint32_t index, nand_fs_entry_t *entry)
{
   nand_fs_entry_t *const last = parent ? nand_fs_add_child(parent) : NULL;
   if (!last)
      nand_fs_free_children(entry);
   else
   {
      nand_fs_entry_t *const at = index < parent->child_count ? &parent->children[index] : last;
      memmove(at + 1, at, (size_t)(last - at) * sizeof(*at));
      *at = *entry;
   }
}

/* Out of the host's directory and the FST, to be kept where a held state has it. index is where
 * its entry was, or UINT32_MAX. Where nothing has it and another is_to_replace it, it stays until
 * then, so that there is always one of them. */
static bool nand_fs_take(nand_fs_t *fs, const char *path, bool is_to_replace, uint32_t *index)
{
   static uint32_t last_kept; /* no two have the same, whichever NAND they are of */
   char host_path[NAND_FS_HOST_PATH_SIZE];
   common_file_info_t info;
   nand_fs_change_t *change;
   nand_fs_entry_t *parent;
   nand_fs_entry_t *const entry = nand_fs_find_entry(fs, path, &parent);

   *index = entry && parent ? (uint32_t)(entry - parent->children) : UINT32_MAX;
   if (!nand_fs_host_path(fs, path, host_path))
      return false;
   common_file_stat(host_path, &info);

   change = nand_fs_add_change(fs, NAND_FS_TOOK, path, 0);
   if (change)
   {
      char *const kept_path = (char*)malloc(NAND_FS_HOST_PATH_SIZE);
      if (!last_kept && kept_path && nand_fs_kept_path(fs, 0, kept_path))
         /* one that a session which did not end left */
         common_file_delete_dir_recursively(kept_path);
      if (kept_path && nand_fs_kept_path(fs, 0, kept_path)
            && (common_file_is_directory(kept_path) || common_file_create_dir(kept_path))
            && nand_fs_kept_path(fs, last_kept + 1, kept_path)
            && common_file_rename(host_path, kept_path))
      {
         change->kept = ++last_kept;
         fs->has_kept = true;
      }
      free(kept_path);
      if (!change->kept)
      {
         held_log_drop_newest(&fs->log);
         change = NULL;
      }
   }
   if (!change && !is_to_replace && !nand_fs_delete_host(host_path, info.is_directory))
      nand_fs_log_error("Failed to delete", host_path);
   if (*index == UINT32_MAX)
      return true;
   if (change)
   {
      change->index     = *index;
      change->has_entry = true;
      change->entry     = *entry;
   }
   else
      nand_fs_free_children(entry);
   nand_fs_drop_child(parent, entry);
   return true;
}

/* The files of an entry at path, which were moved there, perhaps before the disk had them. path, of
 * NAND_FS_HANDLE_PATH_SIZE, is as it was after. */
static void nand_fs_add_lasting_entry(const nand_fs_t *fs, char *path,
      const nand_fs_entry_t *entry)
{
   const size_t length = strlen(path);
   uint32_t i;
   if (entry->data.is_file)
      nand_fs_add_lasting(fs, path);
   for (i = 0; i < entry->child_count; i++)
   {
      const nand_fs_entry_t *const child = &entry->children[i];
      if (length + 1 + strlen(child->name) >= NAND_FS_HANDLE_PATH_SIZE)
         continue;
      path[length] = '/';
      strcpy(path + length + 1, child->name);
      nand_fs_add_lasting_entry(fs, path, child);
      path[length] = '\0';
   }
}

/* Moves it on the host, where nothing but a file for a file is in the way, and its entry to index
 * among those of the new parent once it is out of the old one's */
static bool nand_fs_move(nand_fs_t *fs, const char *old_path, const char *new_path,
      uint32_t index)
{
   nand_fs_change_t *change;
   nand_fs_entry_t *parent;
   nand_fs_entry_t *entry;
   nand_fs_entry_t moved;
   uint32_t old_index = UINT32_MAX;
   /* too large for the stack together */
   char *const host_paths = (char*)malloc(2 * NAND_FS_HOST_PATH_SIZE);
   bool is_moved = host_paths && nand_fs_host_path(fs, old_path, host_paths)
      && nand_fs_host_path(fs, new_path, host_paths + NAND_FS_HOST_PATH_SIZE)
      && common_file_rename(host_paths, host_paths + NAND_FS_HOST_PATH_SIZE);
   free(host_paths);
   if (!is_moved)
      return false;

   entry = nand_fs_find_entry(fs, old_path, &parent);
   if (entry && parent)
   {
      char path[NAND_FS_HANDLE_PATH_SIZE];
      strlcpy(path, new_path, sizeof(path));
      nand_fs_add_lasting_entry(fs, path, entry);
      old_index = (uint32_t)(entry - parent->children);
      moved     = *entry;
      nand_fs_drop_child(parent, entry);
      nand_fs_find_entry(fs, new_path, &parent);
      strcpy(moved.name, strrchr(new_path, '/') + 1);
      nand_fs_insert_child(parent, index, &moved);
   }
   change = nand_fs_add_change(fs, NAND_FS_MOVED, old_path, 0);
   if (change)
   {
      strcpy(change->new_path, new_path);
      change->index = old_index;
   }
   return true;
}

/* Undoes a take: back from where it is kept */
static void nand_fs_put_back(nand_fs_t *fs, nand_fs_change_t *change)
{
   char *const host_paths = (char*)malloc(2 * NAND_FS_HOST_PATH_SIZE);
   if (host_paths && nand_fs_kept_path(fs, change->kept, host_paths)
         && nand_fs_host_path(fs, change->path, host_paths + NAND_FS_HOST_PATH_SIZE)
         && common_file_rename(host_paths, host_paths + NAND_FS_HOST_PATH_SIZE))
   {
      change->kept = 0;
      if (change->has_entry)
      {
         nand_fs_entry_t *parent;
         nand_fs_find_entry(fs, change->path, &parent);
         nand_fs_insert_child(parent, change->index, &change->entry);
         change->has_entry = false;
      }
      nand_fs_add_change(fs, NAND_FS_MADE, change->path, 0);
   }
   free(host_paths);
}

/* Before size bytes at offset are written, or the file is cut off within them */
static void nand_fs_keep_bytes(nand_fs_t *fs, const char *path, RFILE *file, uint32_t offset,
      uint32_t size)
{
   nand_fs_change_t *change;
   uint32_t file_size;
   uint32_t kept_size;

   if (!held_log_is_on(&fs->log))
      return;
   file_size = (uint32_t)rfile_size(file);
   kept_size = offset < file_size ? file_size - offset : 0;
   if (kept_size > size)
      kept_size = size;
   change = nand_fs_add_change(fs, NAND_FS_WROTE, path, kept_size);
   if (!change)
      return;
   change->offset    = offset;
   change->size      = file_size;
   change->data_size = kept_size;
   if (!rfile_seek(file, offset, RETRO_VFS_SEEK_POSITION_START)
         || !rfile_read(file, change + 1, kept_size))
      held_log_drop_newest(&fs->log);
}

/* Undoes a write, with what is there now kept as before one */
static void nand_fs_write_back(nand_fs_t *fs, const nand_fs_change_t *change)
{
   char host_path[NAND_FS_HOST_PATH_SIZE];
   RFILE *const file = nand_fs_host_path(fs, change->path, host_path)
      ? rfile_open(host_path, "r+b") : NULL;
   if (!file)
      return;
   nand_fs_keep_bytes(fs, change->path, file, change->offset,
         rfile_size(file) > change->size ? UINT32_MAX : change->data_size);
   if (!rfile_seek(file, change->offset, RETRO_VFS_SEEK_POSITION_START)
         || !rfile_write(file, change + 1, change->data_size)
         || (rfile_size(file) > change->size && !rfile_truncate(file, change->size)))
      nand_fs_log_error("Failed to take back a write", host_path);
   rfile_close(file);
   nand_fs_add_lasting(fs, change->path);
}

static void nand_fs_keep_metadata(nand_fs_t *fs, const char *path,
      const nand_fs_metadata_t *metadata)
{
   nand_fs_change_t *const change = nand_fs_add_change(fs, NAND_FS_SET, path, 0);
   if (change)
      change->entry.data = *metadata;
}

/* With all files closed */
static void nand_fs_undo(void *user, void *data)
{
   nand_fs_t *const fs            = (nand_fs_t*)user;
   nand_fs_change_t *const change = (nand_fs_change_t*)data;
   nand_fs_entry_t *parent;
   nand_fs_entry_t *entry;
   uint32_t index;

   switch (change->kind)
   {
      case NAND_FS_WROTE:
         nand_fs_write_back(fs, change);
         break;
      case NAND_FS_MADE:
         nand_fs_take(fs, change->path, false, &index);
         break;
      case NAND_FS_TOOK:
         nand_fs_put_back(fs, change);
         break;
      case NAND_FS_MOVED:
         nand_fs_move(fs, change->new_path, change->path, change->index);
         break;
      case NAND_FS_SET:
         entry = nand_fs_find_entry(fs, change->path, &parent);
         if (!entry)
            break;
         nand_fs_keep_metadata(fs, change->path, &entry->data);
         entry->data = change->entry.data;
         break;
   }
}

static void nand_fs_forget(void *user, void *data)
{
   nand_fs_t *const fs            = (nand_fs_t*)user;
   nand_fs_change_t *const change = (nand_fs_change_t*)data;
   char host_path[NAND_FS_HOST_PATH_SIZE];

   if (change->has_entry)
      nand_fs_free_children(&change->entry);
   if (!change->kept || !nand_fs_kept_path(fs, change->kept, host_path))
      return;
   nand_fs_delete_host(host_path, common_file_is_directory(host_path));
}

/* Open files */

nand_fs_result_t nand_fs_open(nand_fs_t *fs, const char *path, uint8_t mode, uint32_t *fd)
{
   char host_path[NAND_FS_HOST_PATH_SIZE];
   common_file_info_t info;
   nand_fs_handle_t *handle;
   uint32_t i;

   if (strlen(path) >= NAND_FS_HANDLE_PATH_SIZE)
      return NAND_FS_INVALID;
   for (i = 0; i < NAND_FS_NUM_HANDLES && fs->handles[i].opened; i++)
      ;
   if (i == NAND_FS_NUM_HANDLES)
      return NAND_FS_NO_FREE_HANDLE;
   if (!nand_fs_host_path(fs, path, host_path))
      return NAND_FS_INVALID;
   common_file_stat(host_path, &info);
   if (info.is_directory)
      return NAND_FS_INVALID;
   if (!info.exists)
      return NAND_FS_NOT_FOUND;

   handle            = &fs->handles[i];
   handle->host_file = nand_fs_open_host_file(fs, host_path);
   if (handle->host_file < 0)
      return NAND_FS_ACCESS_DENIED;
   strcpy(handle->path, path);
   handle->opened = true;
   handle->mode   = mode;
   handle->offset = 0;
   *fd            = i;
   return NAND_FS_SUCCESS;
}

nand_fs_result_t nand_fs_create_and_open(nand_fs_t *fs, uint32_t uid, uint16_t gid,
      const char *path, nand_fs_modes_t modes, uint32_t *fd)
{
   nand_fs_result_t result = nand_fs_open(fs, path, NAND_FS_READ_WRITE, fd);
   if (result != NAND_FS_SUCCESS)
   {
      result = nand_fs_create_file(fs, uid, gid, path, 0, modes);
      if (result == NAND_FS_SUCCESS)
         result = nand_fs_open(fs, path, NAND_FS_READ_WRITE, fd);
   }
   return result;
}

nand_fs_result_t nand_fs_close(nand_fs_t *fs, uint32_t fd)
{
   nand_fs_handle_t *const handle = nand_fs_get_handle(fs, fd);
   if (!handle)
      return NAND_FS_INVALID;
   return nand_fs_close_handle(fs, handle) ? NAND_FS_SUCCESS : NAND_FS_ACCESS_DENIED;
}

nand_fs_result_t nand_fs_read(nand_fs_t *fs, uint32_t fd, void *data, uint32_t size,
      uint32_t *bytes_read)
{
   RFILE *file;
   nand_fs_handle_t *const handle = nand_fs_get_file(fs, fd, &file);
   uint32_t file_size;
   uint32_t left;

   if (!handle)
      return NAND_FS_INVALID;
   if (!(handle->mode & NAND_FS_READ))
      return NAND_FS_ACCESS_DENIED;

   /* A read stops at the end of the file, as IOS's does. What is left is counted from the offset,
    * which a savestate can put past the end of a file since shrunk. */
   file_size = (uint32_t)rfile_size(file);
   left      = handle->offset < file_size ? file_size - handle->offset : 0;
   if (size > left)
      size = left;

   /* another handle can have moved the file's own position */
   rfile_seek(file, handle->offset, RETRO_VFS_SEEK_POSITION_START);
   if (filestream_read(file, data, size) != (int64_t)size)
      return NAND_FS_ACCESS_DENIED;
   handle->offset += size;
   *bytes_read     = size;
   return NAND_FS_SUCCESS;
}

nand_fs_result_t nand_fs_write(nand_fs_t *fs, uint32_t fd, const void *data, uint32_t size,
      uint32_t *bytes_written)
{
   RFILE *file;
   nand_fs_handle_t *const handle = nand_fs_get_file(fs, fd, &file);

   if (!handle)
      return NAND_FS_INVALID;
   if (!(handle->mode & NAND_FS_WRITE))
      return NAND_FS_ACCESS_DENIED;

   nand_fs_keep_bytes(fs, handle->path, file, handle->offset, size);
   rfile_seek(file, handle->offset, RETRO_VFS_SEEK_POSITION_START);
   fs->host_files[handle->host_file].is_written = true;
   lasting_files_touch();
   if (!rfile_write(file, data, size))
      return NAND_FS_ACCESS_DENIED;
   handle->offset += size;
   *bytes_written  = size;
   return NAND_FS_SUCCESS;
}

nand_fs_result_t nand_fs_seek(nand_fs_t *fs, uint32_t fd, uint32_t offset, uint32_t whence,
      uint32_t *new_offset)
{
   RFILE *file;
   nand_fs_handle_t *const handle = nand_fs_get_file(fs, fd, &file);
   uint64_t size;

   if (!handle || whence > NAND_FS_SEEK_END)
      return NAND_FS_INVALID;

   size = rfile_size(file);
   if (whence == NAND_FS_SEEK_CURRENT)
      offset += handle->offset;
   else if (whence == NAND_FS_SEEK_END)
      offset += (uint32_t)size;
   /* Unlike in POSIX, there is no going past the end of the file */
   if (size < offset)
      return NAND_FS_INVALID;
   handle->offset = offset;
   *new_offset    = offset;
   return NAND_FS_SUCCESS;
}

nand_fs_result_t nand_fs_get_file_status(nand_fs_t *fs, uint32_t fd, nand_fs_file_status_t *out)
{
   RFILE *file;
   const nand_fs_handle_t *const handle = nand_fs_get_file(fs, fd, &file);
   if (!handle)
      return NAND_FS_INVALID;
   out->offset = handle->offset;
   out->size   = (uint32_t)rfile_size(file);
   return NAND_FS_SUCCESS;
}

bool nand_fs_read_file(nand_fs_t *fs, const char *path, void *data, uint32_t size)
{
   uint32_t fd;
   uint32_t moved = 0;
   bool is_read;

   if (nand_fs_open(fs, path, NAND_FS_READ, &fd) != NAND_FS_SUCCESS)
      return false;
   is_read = nand_fs_read(fs, fd, data, size, &moved) == NAND_FS_SUCCESS && moved == size;
   nand_fs_close(fs, fd);
   return is_read;
}

bool nand_fs_write_file(nand_fs_t *fs, uint32_t uid, uint16_t gid, const char *path,
      const void *data, uint32_t size)
{
   static const nand_fs_modes_t modes = {
      NAND_FS_READ_WRITE, NAND_FS_READ_WRITE, NAND_FS_READ_WRITE
   };
   uint32_t fd;
   uint32_t moved = 0;
   bool is_written;

   nand_fs_create_full_path(fs, uid, gid, path, 0, modes);
   if (nand_fs_create_and_open(fs, uid, gid, path, modes, &fd) != NAND_FS_SUCCESS)
      return false;
   is_written = nand_fs_write(fs, fd, data, size, &moved) == NAND_FS_SUCCESS;
   return nand_fs_close(fs, fd) == NAND_FS_SUCCESS && is_written;
}

bool nand_fs_sync(const nand_fs_t *fs, const char *path)
{
   char host_path[NAND_FS_HOST_PATH_SIZE];
   return nand_fs_host_path(fs, path, host_path) && path_sync(host_path);
}

static bool nand_fs_is_file_open(const nand_fs_t *fs, const char *path)
{
   int i;
   for (i = 0; i < NAND_FS_NUM_HANDLES; i++)
   {
      if (fs->handles[i].opened && !strcmp(fs->handles[i].path, path))
         return true;
   }
   return false;
}

static bool nand_fs_is_directory_in_use(const nand_fs_t *fs, const char *path)
{
   const size_t length = strlen(path);
   int i;
   for (i = 0; i < NAND_FS_NUM_HANDLES; i++)
   {
      if (fs->handles[i].opened && !strncmp(fs->handles[i].path, path, length))
         return true;
   }
   return false;
}

/* Files and directories by path */

static nand_fs_result_t nand_fs_create(nand_fs_t *fs, uint32_t uid, uint16_t gid,
      const char *path, uint8_t attribute, nand_fs_modes_t modes, bool is_file)
{
   char host_path[NAND_FS_HOST_PATH_SIZE];
   char parent_path[NAND_FS_MAX_PATH_LENGTH + 1];
   common_file_info_t info;
   const nand_fs_entry_t *parent;
   nand_fs_entry_t *entry;
   const char *name;
   const char *c;
   int depth = 0;

   if (!nand_fs_is_valid_non_root_path(path))
      return NAND_FS_INVALID;
   for (c = path; *c; c++)
   {
      if (!common_char_is_printable(*c))
         return NAND_FS_INVALID;
      if (*c == '/')
         depth++;
   }
   if (!is_file && depth > NAND_FS_MAX_PATH_DEPTH)
      return NAND_FS_TOO_MANY_PATH_COMPONENTS;
   if (!nand_fs_host_path(fs, path, host_path))
      return NAND_FS_INVALID;

   name   = nand_fs_split_path(path, parent_path);
   parent = nand_fs_get_entry(fs, parent_path, &info);
   if (!parent)
      return NAND_FS_NOT_FOUND;
   if (!nand_fs_check_permission(parent, uid, gid, NAND_FS_WRITE))
      return NAND_FS_ACCESS_DENIED;
   if (common_file_exists(host_path))
      return NAND_FS_ALREADY_EXISTS;

   if (!(is_file ? common_file_create_empty(host_path) : common_file_create_dir(host_path)))
   {
      nand_fs_log_error("Failed to create file or directory", host_path);
      return NAND_FS_UNKNOWN_ERROR;
   }

   entry = nand_fs_get_entry(fs, path, &info);
   if (!entry)
      return NAND_FS_UNKNOWN_ERROR;
   nand_fs_add_change(fs, NAND_FS_MADE, path, 0);
   nand_fs_free_children(entry);
   memset(entry, 0, sizeof(*entry));
   strcpy(entry->name, name);
   entry->data.is_file   = is_file;
   entry->data.modes     = modes;
   entry->data.uid       = uid;
   entry->data.gid       = gid;
   entry->data.attribute = attribute;
   nand_fs_save_fst(fs);
   return NAND_FS_SUCCESS;
}

nand_fs_result_t nand_fs_create_file(nand_fs_t *fs, uint32_t uid, uint16_t gid, const char *path,
      uint8_t attribute, nand_fs_modes_t modes)
{
   return nand_fs_create(fs, uid, gid, path, attribute, modes, true);
}

nand_fs_result_t nand_fs_create_directory(nand_fs_t *fs, uint32_t uid, uint16_t gid,
      const char *path, uint8_t attribute, nand_fs_modes_t modes)
{
   return nand_fs_create(fs, uid, gid, path, attribute, modes, false);
}

nand_fs_result_t nand_fs_create_full_path(nand_fs_t *fs, uint32_t uid, uint16_t gid,
      const char *path, uint8_t attribute, nand_fs_modes_t modes)
{
   const char *separator = path[0] ? strchr(path + 1, '/') : NULL;

   for (; separator; separator = strchr(separator + 1, '/'))
   {
      char parent[NAND_FS_MAX_PATH_LENGTH + 1];
      const size_t length = (size_t)(separator - path);
      nand_fs_metadata_t metadata;
      nand_fs_result_t result;

      if (length > NAND_FS_MAX_PATH_LENGTH)
         return NAND_FS_INVALID;
      memcpy(parent, path, length);
      parent[length] = '\0';

      result = nand_fs_get_metadata(fs, uid, gid, parent, &metadata);
      if (result == NAND_FS_SUCCESS && metadata.is_file)
         return NAND_FS_INVALID;
      if (result == NAND_FS_NOT_FOUND)
         result = nand_fs_create_directory(fs, uid, gid, parent, attribute, modes);
      if (result != NAND_FS_SUCCESS)
         return result;
   }
   return NAND_FS_SUCCESS;
}

nand_fs_result_t nand_fs_delete(nand_fs_t *fs, uint32_t uid, uint16_t gid, const char *path)
{
   char host_path[NAND_FS_HOST_PATH_SIZE];
   char parent_path[NAND_FS_MAX_PATH_LENGTH + 1];
   common_file_info_t info;
   const nand_fs_entry_t *parent;
   uint32_t index;

   if (!nand_fs_is_valid_non_root_path(path) || !nand_fs_host_path(fs, path, host_path))
      return NAND_FS_INVALID;

   nand_fs_split_path(path, parent_path);
   parent = nand_fs_get_entry(fs, parent_path, &info);
   if (!parent)
      return NAND_FS_NOT_FOUND;
   if (!nand_fs_check_permission(parent, uid, gid, NAND_FS_WRITE))
      return NAND_FS_ACCESS_DENIED;

   common_file_stat(host_path, &info);
   if (!info.exists)
      return NAND_FS_NOT_FOUND;
   if (info.is_directory ? nand_fs_is_directory_in_use(fs, path) : nand_fs_is_file_open(fs, path))
      return NAND_FS_IN_USE;
   nand_fs_take(fs, path, false, &index);
   nand_fs_save_fst(fs);
   return NAND_FS_SUCCESS;
}

nand_fs_result_t nand_fs_rename(nand_fs_t *fs, uint32_t uid, uint16_t gid, const char *old_path,
      const char *new_path)
{
   char old_parent_path[NAND_FS_MAX_PATH_LENGTH + 1];
   char new_parent_path[NAND_FS_MAX_PATH_LENGTH + 1];
   common_file_info_t info;
   nand_fs_entry_t *old_parent;
   nand_fs_entry_t *new_parent;
   nand_fs_entry_t *entry;
   const char *old_name;
   const char *new_name;
   char host_path[NAND_FS_HOST_PATH_SIZE];
   uint32_t old_index;
   uint32_t index = UINT32_MAX;

   if (!nand_fs_is_valid_non_root_path(old_path) || !nand_fs_is_valid_non_root_path(new_path))
      return NAND_FS_INVALID;
   old_name = nand_fs_split_path(old_path, old_parent_path);
   new_name = nand_fs_split_path(new_path, new_parent_path);

   old_parent = nand_fs_get_entry(fs, old_parent_path, &info);
   new_parent = nand_fs_get_entry(fs, new_parent_path, &info);
   if (!old_parent || !new_parent)
      return NAND_FS_NOT_FOUND;
   /* A default entry made for the new parent can have moved the old one */
   old_parent = nand_fs_get_entry(fs, old_parent_path, &info);
   if (!old_parent || !nand_fs_check_permission(old_parent, uid, gid, NAND_FS_WRITE)
         || !nand_fs_check_permission(new_parent, uid, gid, NAND_FS_WRITE))
      return NAND_FS_ACCESS_DENIED;

   entry = nand_fs_get_entry(fs, old_path, &info);
   if (!entry)
      return NAND_FS_NOT_FOUND;
   /* A file keeps its name */
   if (entry->data.is_file && strcmp(old_name, new_name))
      return NAND_FS_INVALID;
   if (entry->data.is_file ? nand_fs_is_file_open(fs, old_path)
         : nand_fs_is_directory_in_use(fs, old_path))
      return NAND_FS_IN_USE;

   if (!nand_fs_host_path(fs, new_path, host_path))
      return NAND_FS_INVALID;
   old_index = (uint32_t)(entry - old_parent->children);
   if (strcmp(old_path, new_path))
   {
      const bool is_same_parent = !strcmp(old_parent_path, new_parent_path);
      const bool is_file        = entry->data.is_file;

      common_file_stat(host_path, &info);
      if (info.exists)
      {
         if (info.is_directory == is_file)
            return NAND_FS_INVALID;
         /* The one it replaces has its place among the others */
         nand_fs_take(fs, new_path, is_file, &index);
         if (is_same_parent && index != UINT32_MAX && old_index < index)
            index--;
      }
      if (!nand_fs_move(fs, old_path, new_path, index))
      {
         common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_FS, __FILE__, __LINE__,
               "Rename %s to %s - failed", old_path, new_path);
         return NAND_FS_NOT_FOUND;
      }
   }
   nand_fs_save_fst(fs);
   return NAND_FS_SUCCESS;
}

/* Directories */

void nand_fs_list_free(nand_fs_list_t *list)
{
   free(list->names);
   list->names = NULL;
   list->count = 0;
}

/* Adds a host's entry under the name the emulated system sees, if it can see it */
static bool nand_fs_list_add(nand_fs_list_t *list, uint32_t *capacity, const char *host_name)
{
   /* Each escape sequence takes six characters for one, so a longer name cannot unescape to a
    * valid one */
   char name[NAND_FS_MAX_FILE_NAME_LENGTH * 6 + 1];
   size_t length = strlen(host_name);
   if (length >= sizeof(name))
      return true;
   memcpy(name, host_name, length + 1);

   /* Decode escaped invalid file system characters so that games (such as Harry Potter and the
    * Half-Blood Prince) can find what they expect, and drop files that have too long filenames */
   length = common_nand_unescape_file_name(name, length);
   if (length > NAND_FS_MAX_FILE_NAME_LENGTH || memchr(name, '/', length))
      return true;

   if (list->count == *capacity)
   {
      const uint32_t new_capacity = *capacity ? *capacity * 2 : 16;
      void *const grown           = realloc(list->names, new_capacity * sizeof(*list->names));
      if (!grown)
         return false;
      list->names = (char(*)[NAND_FS_MAX_FILE_NAME_LENGTH + 1])grown;
      *capacity   = new_capacity;
   }
   memcpy(list->names[list->count++], name, length + 1);
   return true;
}

static bool nand_fs_is_dot_name(const char *name)
{
   return name[0] == '.' && (!name[1] || (name[1] == '.' && !name[2]));
}

/* Puts the names in the order of a Wii: from the newest in the FST to the oldest, as Nintendo walks
 * a linked list in which new ones are inserted at the front. Those not in it go after them, from
 * the last to the first by name, not to depend on the host. */
static bool nand_fs_list_sort(nand_fs_list_t *list, const nand_fs_entry_t *entry)
{
   const uint32_t count = list->count;
   uint32_t *const keys = (uint32_t*)malloc(count * sizeof(*keys));
   uint32_t i;
   if (!keys)
      return false;
   for (i = 0; i < count; i++)
   {
      const nand_fs_entry_t *const child = nand_fs_find_child(entry, list->names[i]);
      const uint32_t key                 = child ? (uint32_t)(child - entry->children) + 1 : 0;
      char name[NAND_FS_MAX_FILE_NAME_LENGTH + 1];
      uint32_t j;

      memcpy(name, list->names[i], sizeof(name));
      for (j = i; j > 0; j--)
      {
         if (key != keys[j - 1] ? key < keys[j - 1] : strcmp(name, list->names[j - 1]) <= 0)
            break;
         keys[j] = keys[j - 1];
         memcpy(list->names[j], list->names[j - 1], sizeof(name));
      }
      keys[j] = key;
      memcpy(list->names[j], name, sizeof(name));
   }
   free(keys);
   return true;
}

nand_fs_result_t nand_fs_read_directory(nand_fs_t *fs, uint32_t uid, uint16_t gid,
      const char *path, nand_fs_list_t *list)
{
   char host_path[NAND_FS_HOST_PATH_SIZE];
   common_file_info_t info;
   const nand_fs_entry_t *entry;
   struct RDIR *dir;
   uint32_t capacity  = 0;
   bool ok            = true;
   const bool is_root = !path[0] || !path[1];

   list->names = NULL;
   list->count = 0;
   if (!nand_fs_is_valid_path(path))
      return NAND_FS_INVALID;
   entry = nand_fs_get_entry(fs, path, &info);
   if (!entry)
      return NAND_FS_NOT_FOUND;
   if (!nand_fs_check_permission(entry, uid, gid, NAND_FS_READ))
      return NAND_FS_ACCESS_DENIED;
   if (entry->data.is_file || !nand_fs_host_path(fs, path, host_path))
      return NAND_FS_INVALID;

   dir = retro_opendir_include_hidden(host_path, true);
   if (!dir)
      return NAND_FS_SUCCESS;
   while (ok && retro_readdir(dir))
   {
      const char *const name = retro_dirent_get_name(dir);
      /* The files in the root are ours, and not for the emulated system to know about */
      if (name && !nand_fs_is_dot_name(name) && (!is_root || retro_dirent_is_dir(dir, NULL)))
         ok = nand_fs_list_add(list, &capacity, name);
   }
   retro_closedir(dir);

   if (ok && (!list->count || nand_fs_list_sort(list, entry)))
      return NAND_FS_SUCCESS;
   nand_fs_list_free(list);
   return NAND_FS_UNKNOWN_ERROR;
}

nand_fs_result_t nand_fs_get_metadata(nand_fs_t *fs, uint32_t uid, uint16_t gid, const char *path,
      nand_fs_metadata_t *out)
{
   common_file_info_t info;
   const nand_fs_entry_t *entry;

   if (!nand_fs_is_valid_path(path))
      return NAND_FS_INVALID;
   if (path[1])
   {
      char parent_path[NAND_FS_MAX_PATH_LENGTH + 1];
      nand_fs_split_path(path, parent_path);
      entry = nand_fs_get_entry(fs, parent_path, &info);
      if (!entry)
         return NAND_FS_NOT_FOUND;
      if (!nand_fs_check_permission(entry, uid, gid, NAND_FS_READ))
         return NAND_FS_ACCESS_DENIED;
   }
   entry = nand_fs_get_entry(fs, path, &info);
   if (!entry)
      return NAND_FS_NOT_FOUND;
   *out      = entry->data;
   out->size = (uint32_t)info.size;
   return NAND_FS_SUCCESS;
}

nand_fs_result_t nand_fs_set_metadata(nand_fs_t *fs, uint32_t caller_uid, const char *path,
      uint32_t uid, uint16_t gid, uint8_t attribute, nand_fs_modes_t modes)
{
   common_file_info_t info;
   nand_fs_metadata_t *data;
   nand_fs_entry_t *entry;

   if (!nand_fs_is_valid_path(path))
      return NAND_FS_INVALID;
   entry = nand_fs_get_entry(fs, path, &info);
   if (!entry)
      return NAND_FS_NOT_FOUND;

   data = &entry->data;
   if (caller_uid != 0 && (caller_uid != data->uid || uid != data->uid))
      return NAND_FS_ACCESS_DENIED;
   if (data->uid != uid && data->is_file && info.size)
      return NAND_FS_FILE_NOT_EMPTY;

   if (data->uid != uid || data->gid != gid || data->attribute != attribute
         || memcmp(&data->modes, &modes, sizeof(modes)))
   {
      nand_fs_keep_metadata(fs, path, data);
      data->uid       = uid;
      data->gid       = gid;
      data->attribute = attribute;
      data->modes     = modes;
      nand_fs_save_fst(fs);
   }
   return NAND_FS_SUCCESS;
}

/* The entries, and the clusters of their files, under the directory whose host's path is the
 * length chars in path, a buffer their paths are built in. They are counted as the emulated system
 * sees them: those whose names are too long once unescaped are left out with what is under them,
 * as are the files in the root, which are ours. */
static void nand_fs_count_directory(char *path, size_t length, bool is_root, uint64_t *entries,
      uint64_t *clusters)
{
   struct RDIR *dir;
   path[length] = '\0';
   dir          = retro_opendir_include_hidden(path, true);
   if (!dir)
      return;
   if (length && path[length - 1] != DIR_SEP_CHR)
      path[length++] = DIR_SEP_CHR;
   while (retro_readdir(dir))
   {
      const char *const name = retro_dirent_get_name(dir);
      size_t name_length;
      size_t unescaped_length;
      bool is_dir;

      if (!name || nand_fs_is_dot_name(name))
         continue;
      is_dir      = retro_dirent_is_dir(dir, NULL);
      name_length = strlen(name);
      if ((is_root && !is_dir) || length + name_length >= NAND_FS_HOST_PATH_SIZE)
         continue;
      memcpy(path + length, name, name_length + 1);
      unescaped_length = common_nand_unescape_file_name(path + length, name_length);
      if (unescaped_length > NAND_FS_MAX_FILE_NAME_LENGTH
            || memchr(path + length, '/', unescaped_length))
         continue;

      ++*entries;
      if (is_dir)
      {
         /* the name again, as unescaping rewrote it */
         memcpy(path + length, name, name_length + 1);
         nand_fs_count_directory(path, length + name_length, false, entries, clusters);
      }
      else
      {
         int64_t size = 0;
         if (retro_dirent_stat(dir, &size, NULL) && size > 0)
            *clusters += ((uint64_t)size + NAND_FS_CLUSTER_SIZE - 1) / NAND_FS_CLUSTER_SIZE;
      }
   }
   retro_closedir(dir);
}

nand_fs_result_t nand_fs_get_directory_stats(nand_fs_t *fs, const char *path,
      nand_fs_directory_stats_t *out)
{
   char host_path[NAND_FS_HOST_PATH_SIZE];
   common_file_info_t info;
   uint64_t entries  = 1; /* the directory itself */
   uint64_t clusters = 0;
   size_t length;

   if (!nand_fs_is_valid_path(path) || !nand_fs_host_path(fs, path, host_path))
      return NAND_FS_INVALID;
   common_file_stat(host_path, &info);
   if (!info.exists)
      return NAND_FS_NOT_FOUND;
   if (!info.is_directory)
      return NAND_FS_INVALID;

   length = strlen(host_path);
   while (length > 1 && host_path[length - 1] == DIR_SEP_CHR)
      length--;
   nand_fs_count_directory(host_path, length, !path[1], &entries, &clusters);
   out->used_inodes   = entries < NAND_FS_TOTAL_INODES ? (uint32_t)entries : NAND_FS_TOTAL_INODES;
   out->used_clusters = clusters < NAND_FS_USABLE_CLUSTERS ? (uint32_t)clusters
      : NAND_FS_USABLE_CLUSTERS;
   return NAND_FS_SUCCESS;
}

nand_fs_result_t nand_fs_get_stats(nand_fs_t *fs, nand_fs_stats_t *out)
{
   nand_fs_directory_stats_t root;
   const nand_fs_result_t result = nand_fs_get_directory_stats(fs, "/", &root);
   if (result != NAND_FS_SUCCESS)
      return result;
   out->cluster_size      = NAND_FS_CLUSTER_SIZE;
   out->free_clusters     = NAND_FS_USABLE_CLUSTERS - root.used_clusters;
   out->used_clusters     = root.used_clusters;
   out->bad_clusters      = 0;
   out->reserved_clusters = NAND_FS_RESERVED_CLUSTERS;
   out->free_inodes       = NAND_FS_TOTAL_INODES - root.used_inodes;
   out->used_inodes       = root.used_inodes;
   return NAND_FS_SUCCESS;
}

/* Savestates: the directory /tmp with all in it, and the open files */

/* Stops the load or the save there */
static void nand_fs_state_failed(pointer_wrap_t *p, const char *what, const char *path,
      nand_fs_result_t result)
{
   common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_FS, __FILE__, __LINE__,
         "The savestate failed to %s %s: %d", what, path, (int)result);
   p->mode = POINTER_WRAP_MEASURE;
}

static void nand_fs_do_metadata(pointer_wrap_t *p, nand_fs_metadata_t *metadata)
{
   POINTER_WRAP_DO(p, metadata->uid);
   POINTER_WRAP_DO(p, metadata->gid);
   POINTER_WRAP_DO(p, metadata->attribute);
   POINTER_WRAP_DO(p, metadata->modes);
   pointer_wrap_do_bool(p, &metadata->is_file);
   POINTER_WRAP_DO(p, metadata->size);
   POINTER_WRAP_DO(p, metadata->fst_index);
}

/* path, a buffer of NAND_FS_MAX_PATH_LENGTH + 1, goes on with the name; its length before is
 * length */
static bool nand_fs_append_name(char *path, size_t length, const char *name)
{
   const size_t name_length = strlen(name);
   if (length + 1 + name_length > NAND_FS_MAX_PATH_LENGTH)
      return false;
   path[length] = '/';
   memcpy(path + length + 1, name, name_length + 1);
   return true;
}

/* Makes the file or directory with its owner; uid 0 can do so anywhere */
static bool nand_fs_restore_entry(nand_fs_t *fs, pointer_wrap_t *p, const char *path,
      const nand_fs_metadata_t *metadata, bool is_file)
{
   nand_fs_result_t result = nand_fs_create(fs, 0, 0, path, metadata->attribute, metadata->modes,
         is_file);
   if (result == NAND_FS_SUCCESS)
      result = nand_fs_set_metadata(fs, 0, path, metadata->uid, metadata->gid,
            metadata->attribute, metadata->modes);
   if (result == NAND_FS_SUCCESS)
      return true;
   nand_fs_state_failed(p, "create", path, result);
   return false;
}

/* The size bytes of a file, to or from the state */
static void nand_fs_do_file(nand_fs_t *fs, pointer_wrap_t *p, const char *path, uint32_t size,
      uint8_t *buffer)
{
   const bool is_read = pointer_wrap_is_read(p);
   uint32_t fd;
   uint32_t done;
   nand_fs_result_t result = nand_fs_open(fs, path, is_read ? NAND_FS_WRITE : NAND_FS_READ, &fd);

   if (result != NAND_FS_SUCCESS)
   {
      nand_fs_state_failed(p, "open", path, result);
      return;
   }
   for (done = 0; done < size;)
   {
      const uint32_t chunk = size - done < NAND_FS_STATE_CHUNK_SIZE ? size - done
         : NAND_FS_STATE_CHUNK_SIZE;
      uint32_t moved = 0;
      if (is_read)
      {
         pointer_wrap_do(p, buffer, chunk);
         result = nand_fs_write(fs, fd, buffer, chunk, &moved);
      }
      else
         result = nand_fs_read(fs, fd, buffer, chunk, &moved);
      if (result != NAND_FS_SUCCESS || moved != chunk)
      {
         nand_fs_state_failed(p, is_read ? "write" : "read", path, result);
         break;
      }
      if (!is_read)
         pointer_wrap_do(p, buffer, chunk);
      done += chunk;
   }
   nand_fs_close(fs, fd);
}

/* They are listed the newest first, and were made in that order */
static void nand_fs_reverse_children(nand_fs_t *fs, const char *path)
{
   nand_fs_entry_t *parent;
   nand_fs_entry_t *const entry = nand_fs_find_entry(fs, path, &parent);
   uint32_t i;
   if (!entry || entry->child_count < 2)
      return;
   for (i = 0; i < entry->child_count / 2; i++)
   {
      nand_fs_entry_t *const other = &entry->children[entry->child_count - 1 - i];
      const nand_fs_entry_t kept   = entry->children[i];
      entry->children[i]           = *other;
      *other                       = kept;
   }
   nand_fs_save_fst(fs);
}

/* path is a buffer of NAND_FS_MAX_PATH_LENGTH + 1 */
static void nand_fs_load_directory(nand_fs_t *fs, pointer_wrap_t *p, char *path, uint8_t *buffer)
{
   const size_t length = strlen(path);
   nand_fs_metadata_t metadata;
   uint32_t child_count = 0;
   uint32_t i;
   const nand_fs_result_t result = nand_fs_delete(fs, 0, 0, path);

   if (result != NAND_FS_SUCCESS && result != NAND_FS_NOT_FOUND)
   {
      nand_fs_state_failed(p, "delete", path, result);
      return;
   }
   memset(&metadata, 0, sizeof(metadata));
   nand_fs_do_metadata(p, &metadata);
   if (!nand_fs_restore_entry(fs, p, path, &metadata, false))
      return;

   POINTER_WRAP_DO(p, child_count);
   for (i = 0; i < child_count && pointer_wrap_is_read(p); i++)
   {
      char name[NAND_FS_MAX_FILE_NAME_LENGTH + 1];
      uint32_t name_length = 0;

      memset(&metadata, 0, sizeof(metadata));
      POINTER_WRAP_DO(p, metadata);
      POINTER_WRAP_DO(p, name_length);
      if (name_length > NAND_FS_MAX_FILE_NAME_LENGTH)
      {
         nand_fs_state_failed(p, "read a name in", path, NAND_FS_INVALID);
         break;
      }
      pointer_wrap_do(p, name, name_length);
      name[name_length] = '\0';
      if (!nand_fs_append_name(path, length, name))
      {
         nand_fs_state_failed(p, "name a file in", path, NAND_FS_INVALID);
         break;
      }
      if (!metadata.is_file)
         nand_fs_load_directory(fs, p, path, buffer);
      else if (nand_fs_restore_entry(fs, p, path, &metadata, true))
         nand_fs_do_file(fs, p, path, metadata.size, buffer);
      path[length] = '\0';
   }
   nand_fs_reverse_children(fs, path);
}

/* For the modes that do not read the state */
static void nand_fs_save_directory(nand_fs_t *fs, pointer_wrap_t *p, char *path, uint8_t *buffer)
{
   const size_t length = strlen(path);
   nand_fs_metadata_t metadata;
   nand_fs_list_t children;
   uint32_t i;
   nand_fs_result_t result = nand_fs_get_metadata(fs, 0, 0, path, &metadata);

   if (result != NAND_FS_SUCCESS)
   {
      nand_fs_state_failed(p, "find", path, result);
      return;
   }
   nand_fs_do_metadata(p, &metadata);

   result = nand_fs_read_directory(fs, 0, 0, path, &children);
   if (result != NAND_FS_SUCCESS)
   {
      nand_fs_state_failed(p, "list", path, result);
      return;
   }
   POINTER_WRAP_DO(p, children.count);
   for (i = 0; i < children.count; i++)
   {
      char *const name     = children.names[i];
      uint32_t name_length = (uint32_t)strlen(name);

      if (!nand_fs_append_name(path, length, name))
      {
         nand_fs_state_failed(p, "name a file in", path, NAND_FS_INVALID);
         continue;
      }
      result = nand_fs_get_metadata(fs, 0, 0, path, &metadata);
      if (result != NAND_FS_SUCCESS)
         nand_fs_state_failed(p, "find", path, result);
      else
      {
         POINTER_WRAP_DO(p, metadata);
         POINTER_WRAP_DO(p, name_length);
         pointer_wrap_do(p, name, name_length);
         if (metadata.is_file)
            nand_fs_do_file(fs, p, path, metadata.size, buffer);
         else
            nand_fs_save_directory(fs, p, path, buffer);
      }
      path[length] = '\0';
   }
   nand_fs_list_free(&children);
}

/* The handles, whose files stay open where they are open already */
static void nand_fs_do_handles(nand_fs_t *fs, pointer_wrap_t *p)
{
   int i;
   for (i = 0; i < NAND_FS_NUM_HANDLES; i++)
   {
      nand_fs_handle_t *const handle = &fs->handles[i];
      uint32_t path_length           = (uint32_t)strlen(handle->path);
      char path[NAND_FS_HANDLE_PATH_SIZE];

      memcpy(path, handle->path, path_length);
      pointer_wrap_do_bool(p, &handle->opened);
      POINTER_WRAP_DO(p, handle->mode);
      POINTER_WRAP_DO(p, path_length);
      if (path_length >= sizeof(path))
      {
         p->mode = POINTER_WRAP_MEASURE;
         return;
      }
      pointer_wrap_do(p, path, path_length);
      path[path_length] = '\0';
      POINTER_WRAP_DO(p, handle->offset);
      if (handle->host_file >= 0 && (!handle->opened || strcmp(path, handle->path)))
         nand_fs_close_host_file(fs, handle);
      strcpy(handle->path, path);
      if (handle->opened && handle->host_file < 0)
      {
         char host_path[NAND_FS_HOST_PATH_SIZE];
         if (nand_fs_host_path(fs, handle->path, host_path))
            handle->host_file = nand_fs_open_host_file(fs, host_path);
      }
   }
}

/* The NAND stays where it is, open files and all: only what changed since is taken back */
static void nand_fs_do_held_state(nand_fs_t *fs, pointer_wrap_t *p)
{
   int i;
   if (pointer_wrap_is_read(p) && fs->log.newest)
   {
      for (i = 0; i < NAND_FS_NUM_HANDLES; i++)
      {
         if (fs->handles[i].host_file >= 0)
            nand_fs_close_host_file(fs, &fs->handles[i]);
      }
   }
   if (held_log_do_state(&fs->log, p))
      nand_fs_save_fst(fs);
   nand_fs_do_handles(fs, p);
}

/* What a title has of the NAND that others can have otherwise. The size in front is for who keeps
 * his own. */
static void nand_fs_do_shared(nand_fs_t *fs, pointer_wrap_t *p, uint8_t *buffer)
{
   char directories[NAND_FS_SHARED_DIRECTORIES][NAND_FS_MAX_PATH_LENGTH + 1];
   char path[NAND_FS_MAX_PATH_LENGTH + 1];
   uint8_t *const size_at = pointer_wrap_skip(p, sizeof(uint32_t));
   uint32_t size          = 0;
   unsigned i;

   if (size_at && pointer_wrap_is_read(p))
   {
      memcpy(&size, size_at, sizeof(size));
      if (p->is_outdated || !s_guest.path[0])
      {
         pointer_wrap_skip(p, size);
         return;
      }
   }

   memset(directories, 0, sizeof(directories));
   strcpy(directories[0], "/tmp");
   strcpy(directories[1], "/shared2");
   snprintf(directories[2], sizeof(directories[2]), "/title/%08x/%08x/data",
         (unsigned)(fs->shared_title >> 32), (unsigned)fs->shared_title);
   for (i = 0; i < NAND_FS_SHARED_DIRECTORIES; i++)
   {
      nand_fs_metadata_t metadata;
      bool is_there;
      pointer_wrap_do(p, directories[i], sizeof(directories[i]));
      directories[i][NAND_FS_MAX_PATH_LENGTH] = '\0';
      strcpy(path, directories[i]);
      is_there = nand_fs_get_metadata(fs, 0, 0, path, &metadata) == NAND_FS_SUCCESS;
      if (!pointer_wrap_is_read(p))
      {
         pointer_wrap_do_bool(p, &is_there);
         if (is_there)
            nand_fs_save_directory(fs, p, path, buffer);
         continue;
      }

      /* the player's own stays where it is, as no file is written but the guest's */
      if (is_there)
         nand_fs_delete(fs, 0, 0, path);
      strcpy(s_guest.directories[i], path);
      pointer_wrap_do_bool(p, &is_there);
      if (is_there && pointer_wrap_is_read(p))
      {
         char host_path[NAND_FS_HOST_PATH_SIZE];
         if (nand_fs_host_path(fs, path, host_path))
            common_file_create_full_path(host_path);
         nand_fs_load_directory(fs, p, path, buffer);
      }
   }

   if (size_at && p->mode == POINTER_WRAP_WRITE)
   {
      size = (uint32_t)(*p->ptr_current - size_at - sizeof(size));
      memcpy(size_at, &size, sizeof(size));
   }
}

void nand_fs_do_state(nand_fs_t *fs, pointer_wrap_t *p)
{
   char path[NAND_FS_MAX_PATH_LENGTH + 1] = "/tmp";
   /* Whether the whole NAND follows, which only movies had, and its size: it is passed over */
   bool has_nand      = false;
   uint32_t nand_size = 0;
   nand_fs_handle_t *handles;
   uint8_t *buffer;
   int i;

   if (pointer_wrap_goes_back(p))
   {
      nand_fs_do_held_state(fs, p);
      return;
   }

   /* All files are closed: loading can replace them, and all the handles can be in use, while going
    * through /tmp takes one. Saving puts them back. Both are too large for the stack. */
   handles = (nand_fs_handle_t*)malloc(sizeof(fs->handles) + NAND_FS_STATE_CHUNK_SIZE);
   if (!handles)
   {
      p->mode = POINTER_WRAP_MEASURE;
      return;
   }
   buffer = (uint8_t*)(handles + NAND_FS_NUM_HANDLES);
   memcpy(handles, fs->handles, sizeof(fs->handles));
   nand_fs_close_all(fs);

   if (p->is_shared)
      nand_fs_do_shared(fs, p, buffer);
   else
      pointer_wrap_do_bool(p, &has_nand);
   if (!pointer_wrap_is_read(p))
   {
      if (!p->is_shared)
      {
         nand_fs_save_directory(fs, p, path, buffer);
         POINTER_WRAP_DO(p, nand_size);
      }
      memcpy(fs->handles, handles, sizeof(fs->handles));
      for (i = 0; i < NAND_FS_NUM_HANDLES; i++)
         fs->handles[i].host_file = -1;
   }
   else if (!p->is_shared)
   {
      nand_fs_load_directory(fs, p, path, buffer);
      pointer_wrap_do_external(p, &nand_size);
   }
   free(handles);

   nand_fs_do_handles(fs, p);
}
