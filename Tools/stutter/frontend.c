/* frontend: what a frontend may do around a game besides running it, and what the core's options
 * come to.
 *
 *    frontend <out.dol>
 *    frontend <core> <dol> <system dir> <save dir> <check>
 *    frontend <core> <dol> <system dir> <save dir> options <seed>
 *
 * The checks are the names in checks[]. With options, every option the core declares gets one of
 * its values by the seed, or none by seed 0, the game loads and runs, all of them change while it
 * does, and it is unloaded: the settings are then in the save directory's INI files, for
 * frontend.sh to compare with another core's, and what the frontend was told is printed.
 *
 * frontend.sh runs it. Most of the frontend is exidev.c's.
 *
 * C89, no dependencies but libretro.h: builds on Linux (with -ldl) and on Windows. */
#define main exidev_main
#include "exidev.c"
#undef main

#define GBPLAYER 0x101
#define MAX_OPTIONS 512

/* The sound's DMA, again and again from SOUND on, then a loop that does nothing */
#define SOUND 0x00600000u
#define SOUND_FRAMES 32768u /* of 4 bytes: 0x1000 blocks */
static const u32 program[] = {
   0x3c60cc00u, /* lis r3, 0xcc00 */
   0x60635000u, /* ori r3, r3, 0x5000 */
   0x38800060u, /* li r4, SOUND >> 16 */
   0xb0830030u, /* sth r4, 0x30(r3) */
   0x38800000u, /* li r4, 0 */
   0xb0830032u, /* sth r4, 0x32(r3) */
   0x38809000u, /* li r4, 0x9000: on, and the blocks */
   0xb0830036u, /* sth r4, 0x36(r3) */
   0x38840001u, /* loop: addi r4, r4, 1 */
   0x4bfffffcu  /* b loop */
};

static struct
{
   const struct retro_core_option_v2_definition *definition;
   const char *value;
} options[MAX_OPTIONS];
static unsigned num_options;
static bool have_new_values;
static bool have_save_dir = true;
static bool is_loud;

static struct retro_disk_control_ext_callback disks;
static unsigned last_width, last_height;
static const char *scale = "1";
static const char *cpu_thread;

static bool (*p_load_game)(const struct retro_game_info *);
static bool (*p_load_game_special)(unsigned, const struct retro_game_info *, size_t);
static void (*p_unload_game)(void);
static void (*p_av_info)(struct retro_system_av_info *);
static size_t (*p_serialize_size)(void);
static bool (*p_serialize)(void *, size_t);
static bool (*p_unserialize)(const void *, size_t);
static void *(*p_memory_data)(unsigned);

static const char *dol;

/* Running ahead, besides what exidev.c has of it */
static bool is_managed;
static bool is_shown = true;
static unsigned told_ahead; /* what it was told in a run that is taken back */

static int write_dol(const char *path)
{
   u32 i;
   FILE *f = fopen(path, "wb");
   if (!f)
      return 2;
   for (i = 0; i < 64; i++)
      put32(f, i == 0 ? 0x100 : i == 18 || i == 56 ? LOAD_ADDRESS : i == 36 ? 64 : 0);
   for (i = 0; i < 16; i++)
      put32(f, i < sizeof(program) / 4 ? program[i] : 0);
   return fclose(f) ? 2 : 0;
}

/* ---- The frontend */

static void take_options(const struct retro_core_options_v2 *all)
{
   const struct retro_core_option_v2_definition *d;
   num_options = 0;
   for (d = all->definitions; d->key && num_options < MAX_OPTIONS; d++)
      options[num_options++].definition = d;
}

static const char *option_value(const char *key)
{
   unsigned i;
   if (cpu_thread && !strcmp(key, "dolphin_main_cpu_thread"))
      return cpu_thread;
   if (!strcmp(key, "dolphin_renderer"))
      return "Software";
   for (i = 0; is_loud && i < num_options; i++)
   {
      if (!strcmp(key, options[i].definition->key))
         return options[i].value;
   }
   if (!strcmp(key, "dolphin_efb_scale"))
      return scale;
   return NULL;
}

static bool frontend_env_cb(unsigned cmd, void *data)
{
   switch (cmd)
   {
      case RETRO_ENVIRONMENT_SET_SAVESTATE_LIFETIME:
         lifetime = *(const struct retro_savestate_lifetime *)data;
         /* version 1 is the 16 states a core that says nothing else keeps */
         if (lifetime.version != 1 && (lifetime.version != 2 || lifetime.max_states > 4096))
            printf("FAIL the states the core says it keeps: version %u, %u\n",
                  (unsigned)lifetime.version, lifetime.max_states);
         return is_managed;
      case RETRO_ENVIRONMENT_GET_SAVESTATE_CONTEXT:
         *(int *)data = state_context;
         return true;
      case RETRO_ENVIRONMENT_GET_EXECUTION_PHASE:
         *(int *)data = phase;
         return true;
      case RETRO_ENVIRONMENT_GET_AUDIO_VIDEO_ENABLE:
         *(int *)data = (is_shown ? RETRO_AV_ENABLE_VIDEO : 0)
            | (phase == RETRO_EXECUTION_PHASE_RETAINED ? RETRO_AV_ENABLE_AUDIO : 0);
         return true;
      case RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION:
         *(unsigned *)data = 2;
         return true;
      case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2:
         take_options((const struct retro_core_options_v2 *)data);
         return true;
      case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2_INTL:
         take_options(((const struct retro_core_options_v2_intl *)data)->us);
         return true;
      case RETRO_ENVIRONMENT_GET_VARIABLE:
      {
         struct retro_variable *const v = (struct retro_variable *)data;
         v->value = option_value(v->key);
         return v->value != NULL;
      }
      case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
         *(bool *)data   = have_new_values;
         have_new_values = false;
         return true;
      case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
         return have_save_dir && env_cb(cmd, data);
      case RETRO_ENVIRONMENT_SET_DISK_CONTROL_EXT_INTERFACE:
         disks = *(const struct retro_disk_control_ext_callback *)data;
         return true;
      case RETRO_ENVIRONMENT_SET_GEOMETRY:
      case RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO:
      {
         const struct retro_system_av_info *const info = (const struct retro_system_av_info *)data;
         told_ahead += phase != RETRO_EXECUTION_PHASE_RETAINED;
         if (is_loud)
            printf("told %ux%u of %ux%u, %.4f\n", info->geometry.base_width,
                  info->geometry.base_height, info->geometry.max_width, info->geometry.max_height,
                  info->geometry.aspect_ratio);
         return true;
      }
      default:
         return env_cb(cmd, data);
   }
}

static void frontend_video_cb(const void *data, unsigned width, unsigned height, size_t pitch)
{
   (void)data; (void)pitch;
   if (is_loud && (width != last_width || height != last_height))
      printf("pictures of %ux%u\n", width, height);
   last_width  = width;
   last_height = height;
}

static bool load(void)
{
   struct retro_game_info game;
   memset(&game, 0, sizeof(game));
   game.path = dol;
   return p_load_game(&game);
}

static void run_frames(int count)
{
   while (count--)
      run();
}

/* ---- The checks: each 0 when it holds */

static int fail(const char *what)
{
   printf("FAIL %s\n", what);
   return 1;
}

/* No content, and content without a path */
static int check_no_content(void)
{
   struct retro_game_info game;
   memset(&game, 0, sizeof(game));
   if (p_load_game(NULL) || p_load_game(&game))
      return fail("nothing was loaded");
   if (!load())
      return fail("the game after it did not load");
   run_frames(3);
   p_unload_game();
   return 0;
}

/* The Game Boy Player's content with its second part missing */
static int check_short_subsystem(void)
{
   struct retro_game_info info[2];
   memset(info, 0, sizeof(info));
   info[1].path = dol; /* past the end of what is given */
   if (p_load_game_special(GBPLAYER, info, 1))
      return fail("what is past the end was loaded");
   if (p_load_game_special(GBPLAYER, NULL, 2) || p_load_game_special(GBPLAYER + 1, info, 2))
      return fail("nothing was loaded");
   return 0;
}

/* The Game Boy Player where the frontend has no save directory */
static int check_no_save_directory(void)
{
   struct retro_game_info info[2];
   memset(info, 0, sizeof(info));
   info[1].path  = dol;
   have_save_dir = false;
   if (!p_load_game_special(GBPLAYER, info, 2))
      return fail("the disc did not load");
   run_frames(3);
   p_unload_game();
   return 0;
}

static int check_disks(void)
{
   struct retro_game_info info;
   char path[4096];
   memset(&info, 0, sizeof(info));
   if (!disks.set_eject_state)
      return fail("there is no disk control");
   disks.set_initial_image(3, "no such disc");
   if (!load())
      return fail("the game did not load");
   run_frames(3);
   if (disks.get_num_images() != 1 || disks.get_image_index() != 0)
      return fail("one disc, the first");
   if (disks.set_image_index(0))
      return fail("the disc changed with the drive closed");
   disks.add_image_index();
   disks.add_image_index();
   info.path = dol;
   if (disks.get_num_images() != 3 || disks.get_image_path(1, path, sizeof(path))
         || !disks.replace_image_index(1, &info) || !disks.get_image_path(1, path, sizeof(path))
         || strcmp(path, dol) || !disks.get_image_label(1, path, sizeof(path)))
      return fail("discs added");
   if (!disks.set_eject_state(true) || disks.set_eject_state(true) || !disks.get_eject_state()
         || !disks.set_image_index(2))
      return fail("the drive opened");
   run_frames(3);
   /* no info takes a disc off the list, as info without a path does */
   if (!disks.replace_image_index(1, NULL) || disks.get_num_images() != 2
         || disks.get_image_index() != 1)
      return fail("a disc taken off");
   info.path = NULL;
   if (!disks.replace_image_index(0, &info) || disks.get_num_images() != 1
         || disks.get_image_index() != 0 || disks.replace_image_index(1, NULL))
      return fail("another taken off");
   /* the one left has no path yet */
   if (!disks.set_eject_state(false))
      return fail("the drive closed");
   run_frames(3);
   disks.set_eject_state(true);
   disks.replace_image_index(0, NULL);
   if (disks.get_num_images() || disks.get_image_index() < disks.get_num_images())
      return fail("no disc left");
   disks.set_eject_state(false);
   run_frames(3);
   p_unload_game();
   disks.set_initial_image(0, dol);
   return 0;
}

/* The game before was shown at twice the size */
static int check_second_game(void)
{
   struct retro_system_av_info info;
   int round;
   for (round = 0; round < 2; round++)
   {
      scale = round ? "1" : "2";
      if (!load())
         return fail("the game did not load");
      p_av_info(&info);
      run();
      if (last_width != info.geometry.base_width || last_height != info.geometry.base_height)
      {
         printf("%ux%u, not %ux%u: ", last_width, last_height, info.geometry.base_width,
               info.geometry.base_height);
         return fail("the first picture's size");
      }
      run_frames(3);
      p_unload_game();
   }
   return 0;
}

static int check_states(void)
{
   void *state, *again;
   size_t size;
   if (p_serialize_size() || p_serialize(&size, 1) || p_unserialize(&size, 1))
      return fail("a state without a game");
   if (!load())
      return fail("the game did not load");
   run_frames(3);
   size  = p_serialize_size();
   state = calloc(1, size + 16);
   if (!size || !state || !p_serialize(state, size))
      return fail("a state");
   if (p_serialize_size() != size)
      return fail("its size");
   if (p_serialize(state, size / 2))
      return fail("a state in too little room was good");
   /* the same state twice is the same memory, whatever that had */
   again = malloc(size);
   if (!again)
      return fail("no memory");
   memset(state, 0x55, size);
   memset(again, 0xaa, size);
   if (!p_serialize(state, size) || !p_serialize(again, size) || memcmp(state, again, size))
      return fail("another state");
   free(again);
   run_frames(3);
   if (!p_unserialize(state, size) || p_unserialize(state, size / 2)
         || !p_unserialize(state, size))
      return fail("loading it");
   run_frames(3);
   free(state);
   p_unload_game();
   return 0;
}

/* The sound of the program is a number that counts up: with each frame run ahead of, one or
 * several, none may be missing or come twice. Of states that are not just gone back to, only
 * that there is as much of it as without them. */
static unsigned sound_frames, sound_breaks;
static int last_sound;

static size_t count_sound(const int16_t *samples, size_t frames)
{
   size_t i;
   if (phase != RETRO_EXECUTION_PHASE_RETAINED)
   {
      told_ahead++;
      return frames;
   }
   for (i = 0; i < frames; i++)
   {
      const int value = samples[i * 2];
      if (last_sound >= 0 && value != (int)((last_sound + 1) % SOUND_FRAMES))
         sound_breaks++;
      last_sound = value;
   }
   sound_frames += (unsigned)frames;
   return frames;
}

static int check_ahead_on(const char *thread)
{
   void *state;
   size_t size;
   unsigned i, plain = 0;
   int round;
   cpu_thread = thread;
   if (!load())
      return fail("the game did not load");
   run_frames(5);
   ram = (unsigned char *)p_memory_data(RETRO_MEMORY_SYSTEM_RAM);
   if (!ram)
      return fail("no RAM");
   for (i = 0; i < SOUND_FRAMES * 4; i += 2)
   {
      ram[SOUND + i]     = (unsigned char)(i >> 10);
      ram[SOUND + i + 1] = (unsigned char)(i >> 2);
   }
   run_frames(5);
   /* the managed states are as large as others, or less */
   size  = p_serialize_size();
   state = calloc(1, size);
   if (!state)
      return fail("no memory");

   for (round = 0; round < 6; round++)
   {
      /* without; one ahead and three, in states of each kind; and one saved and loaded as a file */
      static const int contexts[] = { RETRO_SAVESTATE_CONTEXT_NORMAL,
         RETRO_SAVESTATE_CONTEXT_SAME_INSTANCE_MANAGED,
         RETRO_SAVESTATE_CONTEXT_SAME_INSTANCE_MANAGED,
         RETRO_SAVESTATE_CONTEXT_RUNAHEAD_SAME_INSTANCE,
         RETRO_SAVESTATE_CONTEXT_RUNAHEAD_SAME_INSTANCE, RETRO_SAVESTATE_CONTEXT_NORMAL };
      static const int counts[] = { 0, 1, 3, 1, 3, 1 };
      const int context         = contexts[round];
      const int ahead           = counts[round];
      run_frames(2);
      sound_frames = sound_breaks = 0;
      last_sound   = -1;
      for (i = 0; i < 120; i++)
      {
         int k;
         is_shown = !ahead;
         run();
         if (!ahead)
            continue;
         state_context = context;
         if (!p_serialize(state, size))
            return fail("a state");
         state_context = RETRO_SAVESTATE_CONTEXT_NORMAL;
         phase         = RETRO_EXECUTION_PHASE_SPECULATIVE;
         for (k = 1; k <= ahead; k++)
         {
            is_shown = k == ahead;
            run();
         }
         phase         = RETRO_EXECUTION_PHASE_RETAINED;
         state_context = context;
         if (!p_unserialize(state, size))
            return fail("loading it");
         if (context == RETRO_SAVESTATE_CONTEXT_SAME_INSTANCE_MANAGED)
            lifetime.release(state, size);
         state_context = RETRO_SAVESTATE_CONTEXT_NORMAL;
      }
      is_shown = true;
      printf("round %d: %u frames of sound, %u breaks\n", round, sound_frames, sound_breaks);
      if (!round)
         plain = sound_frames;
      /* a file has not where the mixing was: some samples of each frame are lost */
      if (!plain || sound_frames + (round < 5 ? 32 : 640) < plain || sound_frames > plain + 32)
         return fail("the length of the sound");
      if (sound_breaks && round < 5)
         return fail("the sound has breaks");
   }
   if (told_ahead)
      return fail("the frontend heard of a run that was taken back");
   free(state);
   p_unload_game();
   return 0;
}

static int check_ahead(void)
{
   return check_ahead_on("enabled") || check_ahead_on("disabled");
}

/* ---- The options */

static void choose_values(unsigned long *seed)
{
   unsigned i, n;
   if (!*seed)
      return;
   for (i = 0; i < num_options; i++)
   {
      const struct retro_core_option_v2_definition *const d = options[i].definition;
      for (n = 0; n < RETRO_NUM_CORE_OPTION_VALUES_MAX && d->values[n].value; n++)
         ;
      *seed            = (*seed * 1103515245ul + 12345ul) & 0x7ffffffful;
      options[i].value = n ? d->values[(*seed >> 8) % n].value : NULL;
   }
}

static int run_options(unsigned long seed)
{
   struct retro_system_av_info info;
   int i;
   if (num_options < 50)
      return fail("the core has no options");
   is_loud = true;
   choose_values(&seed);
   if (!load())
      return fail("the game did not load");
   p_av_info(&info);
   printf("%ux%u of %ux%u, %.4f, %.3f Hz, %.1f\n", info.geometry.base_width,
         info.geometry.base_height, info.geometry.max_width, info.geometry.max_height,
         info.geometry.aspect_ratio, info.timing.fps, info.timing.sample_rate);
   run_frames(3);
   for (i = 0; i < 4; i++)
   {
      choose_values(&seed);
      have_new_values = true;
      run_frames(3);
   }
   p_unload_game();
   return 0;
}

static const struct
{
   const char *name;
   int (*run)(void);
} checks[] = {
   { "no-content", check_no_content },
   { "short-subsystem", check_short_subsystem },
   { "no-save-directory", check_no_save_directory },
   { "disks", check_disks },
   { "second-game", check_second_game },
   { "states", check_states },
   { "ahead", check_ahead }
};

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
   void (*p_deinit)(void);
   int status = 2;
   unsigned i;

   if (argc == 2)
      return write_dol(argv[1]);
   if (argc < 6 || !(core = lib_open(argv[1])))
   {
      fprintf(stderr, "usage: frontend <out.dol>\n"
            "       frontend <core> <dol> <system dir> <save dir> <check>|options [<seed>]\n");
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
   SYM(p_deinit, void (*)(void), "retro_deinit");
   SYM(p_load_game, bool (*)(const struct retro_game_info *), "retro_load_game");
   SYM(p_load_game_special, bool (*)(unsigned, const struct retro_game_info *, size_t),
         "retro_load_game_special");
   SYM(p_unload_game, void (*)(void), "retro_unload_game");
   SYM(p_av_info, void (*)(struct retro_system_av_info *), "retro_get_system_av_info");
   SYM(p_serialize_size, size_t (*)(void), "retro_serialize_size");
   SYM(p_serialize, bool (*)(void *, size_t), "retro_serialize");
   SYM(p_unserialize, bool (*)(const void *, size_t), "retro_unserialize");
   SYM(p_memory_data, void *(*)(unsigned), "retro_get_memory_data");
   SYM(run, void (*)(void), "retro_run");
   is_managed = !strcmp(argv[5], "ahead");

   dol        = argv[2];
   system_dir = argv[3];
   save_dir   = argv[4];
   setvbuf(stdout, NULL, _IONBF, 0);
   p_set_environment(frontend_env_cb);
   p_set_video_refresh(frontend_video_cb);
   p_set_audio_sample(audio_cb);
   p_set_audio_sample_batch(is_managed ? count_sound : audio_batch_cb);
   p_set_input_poll(input_poll_cb);
   p_set_input_state(input_state_cb);
   p_init();

   if (!strcmp(argv[5], "options") && argc == 7)
      status = run_options(strtoul(argv[6], NULL, 10));
   for (i = 0; i < sizeof(checks) / sizeof(checks[0]); i++)
   {
      if (!strcmp(argv[5], checks[i].name))
         status = checks[i].run();
   }
   p_deinit();
   return status;
}
