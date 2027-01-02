/* Titles that are installed to the Wii's NAND (Core/IOS/ES/EsCore.c): esimport.sh builds this with
 * the NAND and runs it. The title is made up, with contents of the same IDs in its two versions.
 *
 *    esimport <directory> first             the first version, and a save
 *    esimport <directory> second [size]     the second, with no file longer than size as on a full
 *                                           disk
 *    esimport <directory> check <version>   that the title is that version, 0 for none, whole and
 *                                           with the save; 1 or 2 for either, 3
 */

#ifndef _WIN32
#include <signal.h>
#include <sys/resource.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <file/file_path.h>
#include <lrc_hash.h>

#include "Common/FileUtil.h"
#include "Common/Logging/LogC.h"
#include "Common/Swap.h"
#include "Core/IOS/ES/EsCore.h"
#include "Core/IOS/FS/FsCore.h"
#include "Core/IOS/FS/NandFs.h"
#include "Core/IOS/IOSC.h"
#include "VideoCommon/HeldStates.h"

#define TITLE_ID 0x0001000154455354ULL
#define SAVE_PATH "/title/00010001/54455354/data/save.bin"
#define NUM_CONTENTS 4
#define FIRST_ID 0x10 /* no shared one has its file's name */
#define CONTENT_SIZE(version, i) (20000u + (version) * 1000u + (i) * 16u)

static char s_root[1100];
static nand_fs_t *s_nand;
static fs_core_t s_fs;
static iosc_t s_iosc;
static es_core_t s_es;
static int s_failures;

void common_log(int level, int type, const char *file, int line, const char *format, ...)
{
   (void)level;
   (void)type;
   (void)file;
   (void)line;
   (void)format;
}

bool held_state_is_there(u32 index)
{
   (void)index;
   return false;
}

bool common_msg_alert(bool yes_no, int style, int log_type, const char *file, int line,
      const char *format, ...)
{
   (void)yes_no;
   (void)style;
   (void)log_type;
   (void)file;
   (void)line;
   (void)format;
   return true;
}

static void fail(const char *what)
{
   s_failures++;
   printf("%s\n", what);
}

/* The third is shared with other titles, and the last one is the same in both versions */
static void make_content(unsigned version, unsigned i, uint8_t *out)
{
   const uint32_t size = CONTENT_SIZE(i == 3 ? 1 : version, i);
   uint32_t k;
   for (k = 0; k < size; k++)
      out[k] = (uint8_t)(k * 31 + (k >> 8) + i * 77 + (i == 3 ? 1 : version) * 13);
}

static uint32_t content_size(unsigned version, unsigned i)
{
   return CONTENT_SIZE(i == 3 ? 1 : version, i);
}

static size_t make_tmd(unsigned version, uint8_t *out)
{
   static uint8_t content[0x10000];
   es_tmd_header_t *const header = (es_tmd_header_t*)out;
   es_content_t *const contents  = (es_content_t*)(out + sizeof(*header));
   unsigned i;
   memset(out, 0, sizeof(*header) + NUM_CONTENTS * sizeof(*contents));
   header->signature.type = common_swap32(0x10001);
   header->title_id       = common_swap64(TITLE_ID);
   header->title_version  = common_swap16((uint16_t)version);
   header->num_contents   = common_swap16(NUM_CONTENTS);
   for (i = 0; i < NUM_CONTENTS; i++)
   {
      make_content(version, i, content);
      contents[i].id    = common_swap32(FIRST_ID + i);
      contents[i].index = common_swap16((uint16_t)i);
      contents[i].type  = common_swap16(i == 2 ? 0x8001 : 1);
      contents[i].size  = common_swap64(content_size(version, i));
      SHA1Digest(content, content_size(version, i), contents[i].sha1);
   }
   return sizeof(*header) + NUM_CONTENTS * sizeof(*contents);
}

static void limit_files(const char *size)
{
#ifndef _WIN32
   struct rlimit limit;
   signal(SIGXFSZ, SIG_IGN);
   getrlimit(RLIMIT_FSIZE, &limit);
   limit.rlim_cur = (rlim_t)atoi(size);
   setrlimit(RLIMIT_FSIZE, &limit);
#else
   (void)size;
#endif
}

static bool install_contents(es_title_transfer_t *transfer, unsigned version)
{
   unsigned i;
   for (i = 0; i < NUM_CONTENTS; i++)
   {
      const uint32_t size = (content_size(version, i) + 15) & ~15u;
      uint8_t iv[16]      = { 0 };
      uint8_t *data;
      if (es_import_content_begin(transfer, TITLE_ID, FIRST_ID + i) < 0)
         return false;
      data = es_import_content_data(transfer, size);
      if (!data)
         return false;
      memset(data, 0, size);
      make_content(version, i, data);
      iv[1] = (uint8_t)i;
      if (iosc_encrypt(&s_iosc, transfer->key, iv, data, size, data, 1) != IPC_SUCCESS
            || es_import_content_end(&s_es, transfer) < 0)
         return false;
   }
   return true;
}

static bool install(unsigned version)
{
   static uint8_t tmd[0x1000];
   es_title_transfer_t transfer;
   es_ticket_t ticket;
   const size_t tmd_size = make_tmd(version, tmd);
   bool is_installed;

   memset(&transfer, 0, sizeof(transfer));
   transfer.is_lasting = true;
   memset(&ticket, 0, sizeof(ticket));
   ticket.signature.type = common_swap32(0x10001);
   ticket.title_id       = common_swap64(TITLE_ID);
   ticket.title_key[0]   = (uint8_t)version;
   is_installed = es_import_ticket(&s_es, (const uint8_t*)&ticket, sizeof(ticket), NULL, 0, false,
         false) >= 0
      && es_import_title(&s_es, &transfer, tmd, tmd_size, NULL, 0, false) >= 0
      && install_contents(&transfer, version) && es_import_done(&s_es, &transfer) >= 0;
   if (!is_installed)
   {
      transfer.content.valid = false;
      es_import_cancel(&s_es, &transfer);
   }
   es_transfer_free(&transfer);
   return is_installed;
}

/* The installed version, 0 for none */
static unsigned check_title(void)
{
   es_blob_t tmd    = { NULL, 0 };
   es_blob_t ticket = { NULL, 0 };
   nand_fs_list_t entries;
   unsigned version = 0;

   es_find_tmd(&s_es, TITLE_ID, &tmd, NULL);
   if (es_tmd_is_valid(&tmd))
   {
      version = es_tmd_title_version(&tmd);
      if (es_stored_content_count(&s_es, &tmd, true) != NUM_CONTENTS)
         fail("the title is not whole");
      es_find_ticket(&s_es, TITLE_ID, ES_ANY_TICKET_VERSION, &ticket);
      if (!es_ticket_is_valid(&ticket))
         fail("the title has no ticket");
      es_blob_free(&ticket);
      /* nothing but the TMD and the three that are its own */
      nand_fs_read_directory(s_nand, 0, 0, "/title/00010001/54455354/content", &entries);
      if (entries.count != NUM_CONTENTS)
         fail("the title has other files");
      nand_fs_list_free(&entries);
   }
   es_blob_free(&tmd);
   if (nand_fs_read_directory(s_nand, 0, 0, "/import/00010001/54455354/new", &entries)
         != NAND_FS_NOT_FOUND)
      fail("there is an import");
   nand_fs_list_free(&entries);
   return version;
}

static void check(unsigned wanted)
{
   char save[8];
   const unsigned version = check_title();
   if (wanted == 3 ? version != 1 && version != 2 : wanted == 4 ? version == 1 : version != wanted)
   {
      printf("version %u, not %u\n", version, wanted);
      s_failures++;
   }
   if (version == 1 || wanted == 3 || wanted == 1)
   {
      if (!nand_fs_read_file(s_nand, SAVE_PATH, save, sizeof(save)) || memcmp(save, "the save", 8))
         fail("the save is gone");
   }
}

int main(int argc, char **argv)
{
   if (argc < 3)
      return 2;
   sprintf(s_root, "%.1000s/nand", argv[1]);
   path_mkdir(argv[1]);
   common_file_create_dir(s_root);
   s_nand = nand_fs_new(s_root);
   iosc_init(&s_iosc, false);
   fs_core_init(&s_fs, s_nand, 80);
   es_core_init(&s_es, s_nand, &s_fs, &s_iosc);
   if (!strcmp(argv[2], "first"))
   {
      if (!install(1) || !nand_fs_write_file(s_nand, 0, 0, SAVE_PATH, "the save", 8))
         fail("the first version is not installed");
   }
   else if (!strcmp(argv[2], "second"))
   {
      if (argc > 3)
         limit_files(argv[3]);
      if (install(2) != (argc <= 3))
         fail(argc > 3 ? "it is installed without room" : "the second version is not installed");
      if (argc > 3 && check_title() != 1)
         fail("the first version is not back");
   }
   else if (!strcmp(argv[2], "check") && argc > 3)
      check((unsigned)atoi(argv[3]));
   es_core_free(&s_es);
   nand_fs_free(s_nand);
   return s_failures != 0;
}
