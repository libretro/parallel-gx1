/* vmem: the memory at 0x7e000000 that a GameCube game without the MMU is given
 * for the pages it keeps in ARAM, and the frontend that has a program use it.
 *
 *    vmem <out.dol>
 *    vmem <core> <dol> <system dir> <save dir> save <file>
 *    vmem <core> <dol> <system dir> <save dir> load <file>
 *
 * Nothing is mapped there until the first write. It has to be zero before,
 * and what was written after, at each of the addresses it has, also when the
 * first write is of a frame that is taken back, and when states from before
 * and after it are loaded. save writes one from after to the file, and load
 * loads it where nothing was written yet.
 *
 * vmem.sh runs it. The program and most of the frontend are exidev.c's.
 *
 * C89, no dependencies but libretro.h: builds on Linux (with -ldl) and on
 * Windows. */
#define main exidev_main
#include "exidev.c"
#undef main

#define PAGES 40u

/* The same page at each */
static const u32 bases[] = { 0x7e000000u, 0x40000000u, 0x42000000u, 0x70000000u };
#define NUM_BASES (sizeof(bases) / sizeof(bases[0]))

static int failures;

static u32 value_of(u32 seed, u32 page)
{
   return seed ? (seed * 0x01000193u ^ page * 0x9e3779b1u) & ~1u : 0u;
}

/* Page by page, over all of the 32 MB */
static u32 address_of(u32 base, u32 page) { return bases[base] + page * 0xc3000u + page * 4u; }

static void write_all(u32 base, u32 seed)
{
   u32 page;
   list_length = 0;
   for (page = 0; page < PAGES; page++)
      list_add(address_of(base, page), value_of(seed, page));
   if (!list_run())
      failures++;
}

static void check(const char *when, u32 seed)
{
   u32 at[NUM_BASES][PAGES];
   u32 base, page;
   u32 wrong   = 0;
   list_length = 0;
   for (base = 0; base < NUM_BASES; base++)
      for (page = 0; page < PAGES; page++)
         at[base][page] = list_add(address_of(base, page) + 1u, 0);
   if (!list_run())
      wrong = 1;
   for (base = 0; base < NUM_BASES; base++)
      for (page = 0; page < PAGES; page++)
         wrong += mail_get(at[base][page]) != value_of(seed, page);
   printf("%s: %s\n", when, wrong ? "wrong" : "right");
   failures += wrong != 0;
}

static void ahead(const char *when, u32 base, u32 seed)
{
   if (!ahead_begin())
      failures++;
   write_all(base, seed);
   check(when, seed);
   if (!ahead_end())
      failures++;
}

static int save(const char *path)
{
   const size_t size = p_serialize_size();
   void *before      = malloc(size);
   void *after       = malloc(size);
   FILE *f           = fopen(path, "wb");
   if (!before || !after || !f)
      return 1;
   check("before", 0);
   ahead("run ahead", 1, 1);
   check("taken back", 0);
   failures += !p_serialize(before, size);
   write_all(0, 2);
   check("written", 2);
   failures += !p_serialize(after, size);
   write_all(3, 3);
   check("written again", 3);
   ahead("run ahead again", 2, 4);
   check("taken back again", 3);
   failures += !p_unserialize(after, size);
   check("a state from after", 2);
   failures += !p_unserialize(before, size);
   check("a state from before", 0);
   failures += !p_unserialize(after, size);
   check("and from after", 2);
   failures += fwrite(after, 1, size, f) != size;
   fclose(f);
   free(before);
   free(after);
   return failures;
}

static int load(const char *path)
{
   const size_t size = p_serialize_size();
   void *state       = calloc(1, size);
   FILE *f           = fopen(path, "rb");
   if (!state || !f)
      return 1;
   failures += fread(state, 1, size, f) != size;
   fclose(f);
   check("before", 0);
   failures += !p_unserialize(state, size);
   check("the other's state", 2);
   write_all(1, 5);
   check("written", 5);
   free(state);
   return failures;
}

int main(int argc, char **argv)
{
   void *core;
   void (*p_set_environment)(retro_environment_t);
   void (*p_set_video_refresh)(retro_video_refresh_t);
   void (*p_set_audio_sample)(retro_audio_sample_t);
   void (*p_set_audio_sample_batch)(retro_audio_sample_batch_t);
   void (*p_set_input_poll)(retro_input_poll_t);
   void (*p_set_input_state)(retro_input_state_t);
   void (*p_init)(void);
   bool (*p_load_game)(const struct retro_game_info *);
   void (*p_unload_game)(void);
   void (*p_deinit)(void);
   void *(*p_memory_data)(unsigned);
   struct retro_game_info game;
   int k, failed;

   if (argc == 2)
      return write_program(argv[1]);
   if (argc != 7)
   {
      fprintf(stderr, "usage: vmem <out.dol>\n"
            "       vmem <core> <dol> <system dir> <save dir> save|load <file>\n");
      return 2;
   }
   system_dir = argv[3];
   save_dir   = argv[4];
   sp1_option = "255";
   core       = lib_open(argv[1]);
   if (!core)
   {
      fprintf(stderr, "cannot open %s\n", argv[1]);
      return 2;
   }
   SYM(p_set_environment, void (*)(retro_environment_t), "retro_set_environment");
   SYM(p_set_video_refresh, void (*)(retro_video_refresh_t), "retro_set_video_refresh");
   SYM(p_set_audio_sample, void (*)(retro_audio_sample_t), "retro_set_audio_sample");
   SYM(p_set_audio_sample_batch, void (*)(retro_audio_sample_batch_t),
         "retro_set_audio_sample_batch");
   SYM(p_set_input_poll, void (*)(retro_input_poll_t), "retro_set_input_poll");
   SYM(p_set_input_state, void (*)(retro_input_state_t), "retro_set_input_state");
   SYM(p_init, void (*)(void), "retro_init");
   SYM(p_load_game, bool (*)(const struct retro_game_info *), "retro_load_game");
   SYM(run, void (*)(void), "retro_run");
   SYM(p_serialize_size, size_t (*)(void), "retro_serialize_size");
   SYM(p_serialize, bool (*)(void *, size_t), "retro_serialize");
   SYM(p_unserialize, bool (*)(const void *, size_t), "retro_unserialize");
   SYM(p_unload_game, void (*)(void), "retro_unload_game");
   SYM(p_deinit, void (*)(void), "retro_deinit");
   SYM(p_memory_data, void *(*)(unsigned), "retro_get_memory_data");

   p_set_environment(env_cb);
   p_set_video_refresh(video_cb);
   p_set_audio_sample(audio_cb);
   p_set_audio_sample_batch(audio_batch_cb);
   p_set_input_poll(input_poll_cb);
   p_set_input_state(input_state_cb);
   p_init();
   memset(&game, 0, sizeof(game));
   game.path = argv[2];
   if (!p_load_game(&game))
   {
      fprintf(stderr, "the core did not load %s\n", argv[2]);
      return 1;
   }
   for (k = 0; k < 20; k++)
      run();
   ram = (unsigned char *)p_memory_data(RETRO_MEMORY_SYSTEM_RAM);
   if (!ram)
      return 1;
   failed = strcmp(argv[5], "load") ? save(argv[6]) : load(argv[6]);
   p_unload_game();
   p_deinit();
   return failed != 0;
}
