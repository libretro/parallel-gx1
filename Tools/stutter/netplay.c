/* netplay: two of the core in lockstep, as RetroArch plays a game in a netplay session: who joins
 * gets the host's state, and from then on both run the same fields of their own.
 *
 *    netplay <out.dol> [wii]
 *       writes the program: it gives the GPU work of its own, and counts until the GPU says it is
 *       done. How far it came each time, and what the controllers and the picture have by then, is
 *       in RAM.
 *    netplay <core> <dol> <system dir> <save dir> host|client <state> <fields> [option=value]...
 *       The host runs a while and writes its state, and the client runs for another while and loads
 *       it. Either then prints the hash of the console's RAM after each of the fields, and last in
 *       the line that of what the controllers had. An option with a + in front is changed from
 *       there on. What the core has to say is in stderr. Some are not the core's: port<n>=<type>
 *       is the device in a port, sensors=<x> has the machine's own say so, and TZ=<zone> is where
 *       it is. From the state on both have the same players, who hold this and that, and as in
 *       RetroArch nothing but their RetroPads. In the end <state>.<host|client> has the part of a
 *       state that is only there for who joins.
 *
 * C89, no dependencies but libretro.h and the loader of shared libraries. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#include <libretro.h>

typedef unsigned int u32;
typedef void (*func_t)(void);

/* The program */

#define LOAD_ADDRESS 0x80003100u
#define FIFO 0x00100000u
#define FIFO_SIZE 0x8000u
#define COUNTS 0x0020u /* the upper half: a ring of 64 KiB */
#define CLOCK 0x0022u  /* the console's, in seconds */
#define PICTURE 0x0023u /* the same: of 4 KiB, what was read of it */
#define PADS 0x0021u   /* the same: of 32 KiB, 8 bytes of each of the four */

#define BEQ 0x41820000u
#define BNE 0x40820000u

static u32 code[1024];
static u32 ncode;

static void emit(u32 op) { code[ncode++] = op; }

static void d_form(u32 op, u32 d, u32 a, u32 imm)
{
   emit((op << 26) | (d << 21) | (a << 16) | (imm & 0xffffu));
}

static void load(u32 reg, u32 value)
{
   d_form(15, reg, 0, value >> 16);               /* lis */
   d_form(24, reg, reg, value);                   /* ori */
}

static void branch_if(u32 bo_bi, u32 to)
{
   emit(bo_bi | (((to - ncode) * 4u) & 0xfffcu));
}

static void put16(u32 reg, u32 value)
{
   load(5, value);
   d_form(44, 5, 4, reg);                         /* sth r5, reg(r4) */
}

static void put16_both(u32 reg, u32 value)
{
   put16(reg, value & 0xffffu);
   put16(reg + 2u, value >> 16);
}

static void bp(u32 value)
{
   load(5, 0x61u);
   d_form(38, 5, 10, 0);                          /* stb r5, 0(r10) */
   load(5, value);
   d_form(36, 5, 10, 0);                          /* stw r5, 0(r10) */
}

/* 4 bytes, to or from what EXI_DATA is */
static void exi_transfer(u32 control)
{
   u32 wait;
   load(5, control);
   d_form(36, 5, 4, 0x680c);
   wait = ncode;
   d_form(32, 5, 4, 0x680c);
   d_form(28, 5, 5, 1);                           /* andi. */
   branch_if(BNE, wait);
}

/* The round's color, whose lower byte this register has */
static void bp_round(u32 reg)
{
   load(5, 0x61u);
   d_form(38, 5, 10, 0);
   load(9, reg << 24);
   emit((21u << 26) | (11u << 21) | (12u << 16) | (24u << 6) | (31u << 1)); /* r12 = r11 & 0xff */
   emit((31u << 26) | (9u << 21) | (5u << 16) | (12u << 11) | (444u << 1)); /* or r5, r9, r12 */
   d_form(36, 5, 10, 0);
}

/* A word from there into the round's entry */
static void keep_word(u32 address, u32 index)
{
   load(9, address);
   d_form(32, 5, 9, 0);
   emit((21u << 26) | (11u << 21) | (8u << 16) | (4u << 11) | (20u << 6) | (27u << 1));
   load(9, 0xc0000000u | (PICTURE << 16));
   emit((31u << 26) | (9u << 21) | (9u << 16) | (8u << 11) | (266u << 1)); /* add r9, r9, r8 */
   d_form(36, 5, 9, index * 4u);
}

#define EFB(x, y) (0xc8000000u | ((x) << 2) | ((y) << 12))

static void put32(FILE *f, u32 v)
{
   unsigned char b[4];
   b[0] = (unsigned char)(v >> 24);
   b[1] = (unsigned char)(v >> 16);
   b[2] = (unsigned char)(v >> 8);
   b[3] = (unsigned char)v;
   fwrite(b, 1, 4, f);
}

static int write_program(const char *path, bool is_wii)
{
   u32 header[64];
   u32 again, more, wait, i;
   FILE *f;

   load(4, 0xcc000000u);
   load(10, 0xcc008000u);
   put16(0x02, 0);                                /* the command processor's FIFO is the CPU's */
   put16_both(0x20, FIFO);
   put16_both(0x24, FIFO + FIFO_SIZE - 32u);
   put16_both(0x28, FIFO_SIZE - 64u);
   put16_both(0x2c, FIFO_SIZE / 2u);
   put16_both(0x30, 0);
   put16_both(0x34, FIFO);
   put16_both(0x38, FIFO);
   load(5, FIFO);
   d_form(36, 5, 4, 0x300c);
   d_form(36, 5, 4, 0x3014);
   load(5, FIFO + FIFO_SIZE - 32u);
   d_form(36, 5, 4, 0x3010);
   put16(0x02, 0x11);                             /* linked, and read */
   for (i = 0; i < 4; i++)
   {
      load(5, 0x00400300u);
      d_form(36, 5, 4, 0x6400u + i * 12u);        /* what each controller is asked */
   }
   load(5, 0x80000000u);
   d_form(36, 5, 4, 0x6438);
   load(5, 0x00f702f0u);
   d_form(36, 5, 4, 0x6430);                      /* and when */
   d_form(14, 11, 0, 0);                          /* r11: the round */
   if (is_wii)
      emit(0x7cb3fba6u);                          /* mtspr HID4, r5: only a Wii has it */

   again = ncode;
   put16(0x100a, 0x0a);                           /* done: heard of, and to be told again */
   emit((21u << 26) | (11u << 21) | (12u << 16) | (24u << 6) | (31u << 1)); /* r12 = r11 & 0xff */
   d_form(14, 12, 12, 1);
   d_form(14, 5, 0, 0);
   more = ncode;                                  /* 32 to 8192 bytes of nothing */
   for (i = 0; i < 8; i++)
      d_form(36, 5, 10, 0);
   d_form(13, 12, 12, 0xffffu);                   /* addic. r12, r12, -1 */
   branch_if(BNE, more);
   /* the EFB is copied to a texture, and cleared to another color each time */
   bp(0x41000018u);
   bp(0x40000010u);
   bp_round(0x4f);
   bp_round(0x50);
   bp(0x49000000u);
   bp(0x4a000000u | (31u << 10) | 31u);
   bp(0x4b000000u | (0x00300000u >> 5));
   bp(0x4d000000u | 4u);
   bp(0x52000000u | (1u << 11) | (6u << 4));
   bp(0x45000002u);                               /* done */
   d_form(14, 5, 0, 0);
   d_form(44, 5, 10, 0);
   for (i = 0; i < 8; i++)
      d_form(36, 5, 10, 0);

   keep_word(EFB(8u, 8u), 0);                     /* whether the GPU is there yet or not */
   d_form(14, 6, 0, 0);
   wait = ncode;
   d_form(14, 6, 6, 1);
   d_form(32, 7, 4, 0x3000);                      /* lwz r7: what interrupts there are */
   d_form(28, 7, 7, 0x400);                       /* andi. */
   branch_if(BEQ, wait);
   keep_word(EFB(8u, 8u), 1);
   keep_word(0xc0300000u, 2);
   load(9, EFB(100u, 100u));
   d_form(36, 11, 9, 0);
   keep_word(EFB(100u, 100u), 3);

   emit((21u << 26) | (11u << 21) | (8u << 16) | (2u << 11) | (16u << 6) | (29u << 1));
   load(9, 0xc0000000u | (COUNTS << 16));
   emit((31u << 26) | (6u << 21) | (9u << 16) | (8u << 11) | (151u << 1)); /* stwx r6, r9, r8 */
   emit((21u << 26) | (11u << 21) | (8u << 16) | (5u << 11) | (17u << 6) | (26u << 1));
   load(9, 0xc0000000u | (PADS << 16));
   emit((31u << 26) | (9u << 21) | (9u << 16) | (8u << 11) | (266u << 1)); /* add r9, r9, r8 */
   for (i = 0; i < 4; i++)
   {
      d_form(32, 5, 4, 0x6404u + i * 12u);
      d_form(36, 5, 9, i * 8u);
      d_form(32, 5, 4, 0x6408u + i * 12u);
      d_form(36, 5, 9, i * 8u + 4u);
   }
   if (!is_wii)
   {
      load(5, 0x150u);
      d_form(36, 5, 4, 0x6800);                   /* the ROM's device, which has the clock */
      load(5, 0x20000000u);
      d_form(36, 5, 4, 0x6810);
      exi_transfer(0x35);
      exi_transfer(0x31);
      d_form(32, 12, 4, 0x6810);
      load(5, 0);
      d_form(36, 5, 4, 0x6800);
      load(9, 0xc0000000u | (CLOCK << 16));
      d_form(36, 12, 9, 0);
   }
   d_form(14, 11, 11, 1);
   emit((18u << 26) | (((again - ncode) * 4u) & 0x03fffffcu));
   while (ncode % 8u)
      emit(0);

   f = fopen(path, "wb");
   if (!f)
   {
      perror(path);
      return 1;
   }
   memset(header, 0, sizeof(header));
   header[0]  = 0x100;
   header[18] = LOAD_ADDRESS;
   header[36] = ncode * 4u;
   header[56] = LOAD_ADDRESS;
   for (i = 0; i < 64; i++)
      put32(f, header[i]);
   for (i = 0; i < ncode; i++)
      put32(f, code[i]);
   fclose(f);
   return 0;
}

/* The frontend */

#ifdef _WIN32
static void *lib_open(const char *path) { return (void *)LoadLibraryA(path); }
static func_t lib_sym(void *lib, const char *name)
{
   return (func_t)GetProcAddress((HMODULE)lib, name);
}
#else
static void *lib_open(const char *path) { return dlopen(path, RTLD_NOW); }
static func_t lib_sym(void *lib, const char *name)
{
   /* dlsym's object pointer, as the function pointer it is */
   void *p = dlsym(lib, name);
   func_t f;
   memcpy(&f, &p, sizeof(f));
   return f;
}
#endif

#ifdef _WIN32
#define putenv _putenv
#define tzset _tzset
#else
int putenv(char *string);
void tzset(void);
#endif

static const char *system_dir;
static const char *save_dir;
static char **options;
static int num_options;
static unsigned client_index;
static bool is_in_session;
static bool is_changed;
static int field;
static const char *sensors;

/* One that is not the core's, or NULL */
static const char *own_option(const char *key)
{
   const size_t length = strlen(key);
   int i;
   for (i = num_options - 1; i >= 0; i--)
      if (!strncmp(options[i], key, length) && options[i][length] == '=')
         return options[i] + length + 1;
   return NULL;
}

static bool set_sensor(unsigned port, enum retro_sensor_action action, unsigned rate)
{
   (void)port; (void)action; (void)rate;
   return true;
}

static float get_sensor(unsigned port, unsigned id)
{
   return (float)atof(sensors) + (float)(port + id) * 0.1f;
}

static bool env_cb(unsigned cmd, void *data)
{
   switch (cmd)
   {
      case RETRO_ENVIRONMENT_GET_SAVESTATE_CONTEXT:
         *(int *)data = RETRO_SAVESTATE_CONTEXT_ROLLBACK_NETPLAY;
         return true;
      case RETRO_ENVIRONMENT_SET_MESSAGE:
         fprintf(stderr, "message: %s\n", ((const struct retro_message *)data)->msg);
         return true;
      case RETRO_ENVIRONMENT_GET_NETPLAY_CLIENT_INDEX:
         *(unsigned *)data = client_index;
         return !client_index || is_in_session;
      case RETRO_ENVIRONMENT_GET_SENSOR_INTERFACE:
         if (!sensors)
            return false;
         ((struct retro_sensor_interface *)data)->set_sensor_state = set_sensor;
         ((struct retro_sensor_interface *)data)->get_sensor_input = get_sensor;
         return true;
      case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
         *(const char **)data = system_dir;
         return true;
      case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
         *(const char **)data = save_dir;
         return true;
      case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
         *(bool *)data = is_changed;
         is_changed    = false;
         return true;
      case RETRO_ENVIRONMENT_GET_VARIABLE:
      {
         struct retro_variable *v = (struct retro_variable *)data;
         int i;
         for (i = num_options - 1; i >= 0; i--)
         {
            const size_t length      = strlen(v->key);
            const char *const option = options[i] + (options[i][0] == '+');
            if (options[i][0] == '+' && !is_in_session)
               continue;
            if (!strncmp(option, v->key, length) && option[length] == '=')
            {
               v->value = option + length + 1;
               return true;
            }
         }
         if (strcmp(v->key, "dolphin_renderer"))
            return false;
         v->value = "Software";
         return true;
      }
      case RETRO_ENVIRONMENT_SET_GEOMETRY:
      case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
      case RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO:
         return true;
      default:
         return false;
   }
}

static void video_cb(const void *d, unsigned w, unsigned h, size_t p)
{
   (void)d; (void)w; (void)h; (void)p;
}
static void audio_cb(int16_t l, int16_t r) { (void)l; (void)r; }
static size_t audio_batch_cb(const int16_t *d, size_t n) { (void)d; return n; }
static void input_poll_cb(void) {}
static int16_t input_state_cb(unsigned p, unsigned d, unsigned i, unsigned id)
{
   /* each holds something else every seventh field */
   const u32 held = (p * 8191u + (u32)(field / 7) * 127u + i * 31u + 1u) * 2654435761u;
   if (!is_in_session)
      return 0;
   if (d == RETRO_DEVICE_JOYPAD)
      return id == RETRO_DEVICE_ID_JOYPAD_MASK ? (int16_t)(held >> 16)
         : (int16_t)((held >> (16u + id)) & 1u);
   if (d == RETRO_DEVICE_ANALOG && i <= RETRO_DEVICE_INDEX_ANALOG_RIGHT)
      return (int16_t)(held >> (id ? 12 : 4));
   return 0;
}

static u32 hash(const unsigned char *p, size_t size)
{
   u32 h = 0x811c9dc5u;
   size_t i;
   for (i = 0; i < size; i++)
      h = (h ^ p[i]) * 0x01000193u;
   return h;
}

/* It is behind its size, and that behind a word that says that it is there */
static bool save_shared(const char *state_path, const char *who, size_t (*serialize_size)(void),
      bool (*serialize)(void *, size_t))
{
   char path[1024];
   const size_t size    = serialize_size();
   unsigned char *state = (unsigned char *)calloc(1, size + 8);
   bool ok              = state && serialize(state, size);
   FILE *f;
   u32 length;
   if (!ok)
      fprintf(stderr, "no state at the end\n");
   sprintf(path, "%.1000s.%s", state_path, who);
   f = ok ? fopen(path, "wb") : NULL;
   if (ok)
      memcpy(&length, state + 4, 4);
   ok = f && length < size && fwrite(state + 8, 1, length, f) == length;
   if (f)
      fclose(f);
   free(state);
   return ok;
}

#define SYM(var, type, name) do { var = (type)lib_sym(core, name); \
   if (!var) { fprintf(stderr, "the core has no %s\n", name); return 1; } } while (0)

int main(int argc, char **argv)
{
   void (*p_set)(retro_environment_t);
   void (*p_set_video)(retro_video_refresh_t);
   void (*p_set_audio)(retro_audio_sample_t);
   void (*p_set_batch)(retro_audio_sample_batch_t);
   void (*p_set_poll)(retro_input_poll_t);
   void (*p_set_state)(retro_input_state_t);
   void (*p_init)(void);
   void (*p_run)(void);
   void (*p_set_port)(unsigned, unsigned);
   void (*p_unload_game)(void);
   void (*p_deinit)(void);
   bool (*p_load_game)(const struct retro_game_info *);
   size_t (*p_serialize_size)(void);
   bool (*p_serialize)(void *, size_t);
   bool (*p_unserialize)(const void *, size_t);
   void *(*p_memory_data)(unsigned);
   size_t (*p_memory_size)(unsigned);
   struct retro_game_info game;
   unsigned char *state;
   const unsigned char *ram;
   size_t size;
   void *core;
   FILE *f;
   int fields, i;
   bool ok;

   if (argc == 2 || argc == 3)
      return write_program(argv[1], argc == 3);
   if (argc < 8)
   {
      fprintf(stderr, "see the top of netplay.c\n");
      return 2;
   }
   core = lib_open(argv[1]);
   if (!core)
   {
      fprintf(stderr, "%s does not load\n", argv[1]);
      return 1;
   }
   system_dir   = argv[3];
   save_dir     = argv[4];
   client_index = !strcmp(argv[5], "client");
   fields       = atoi(argv[7]);
   options      = argv + 8;
   num_options  = argc - 8;
   sensors      = own_option("sensors");
   for (i = 0; i < num_options; i++)
   {
      if (!strncmp(options[i], "TZ=", 3))
      {
         putenv(options[i]);
         tzset();
      }
   }

   SYM(p_set, void (*)(retro_environment_t), "retro_set_environment");
   SYM(p_set_video, void (*)(retro_video_refresh_t), "retro_set_video_refresh");
   SYM(p_set_audio, void (*)(retro_audio_sample_t), "retro_set_audio_sample");
   SYM(p_set_batch, void (*)(retro_audio_sample_batch_t), "retro_set_audio_sample_batch");
   SYM(p_set_poll, void (*)(retro_input_poll_t), "retro_set_input_poll");
   SYM(p_set_state, void (*)(retro_input_state_t), "retro_set_input_state");
   SYM(p_init, void (*)(void), "retro_init");
   SYM(p_load_game, bool (*)(const struct retro_game_info *), "retro_load_game");
   SYM(p_run, void (*)(void), "retro_run");
   SYM(p_set_port, void (*)(unsigned, unsigned), "retro_set_controller_port_device");
   SYM(p_unload_game, void (*)(void), "retro_unload_game");
   SYM(p_deinit, void (*)(void), "retro_deinit");
   SYM(p_serialize_size, size_t (*)(void), "retro_serialize_size");
   SYM(p_serialize, bool (*)(void *, size_t), "retro_serialize");
   SYM(p_unserialize, bool (*)(const void *, size_t), "retro_unserialize");
   SYM(p_memory_data, void *(*)(unsigned), "retro_get_memory_data");
   SYM(p_memory_size, size_t (*)(unsigned), "retro_get_memory_size");
   p_set(env_cb);
   p_set_video(video_cb);
   p_set_audio(audio_cb);
   p_set_batch(audio_batch_cb);
   p_set_poll(input_poll_cb);
   p_set_state(input_state_cb);
   p_init();
   memset(&game, 0, sizeof(game));
   game.path = argv[2];
   if (!p_load_game(&game))
   {
      fprintf(stderr, "%s does not load\n", argv[2]);
      return 1;
   }

   for (i = 0; i < 8; i++)
   {
      char key[8];
      const char *type;
      sprintf(key, "port%d", i);
      type = own_option(key);
      if (type)
         p_set_port((unsigned)i, (unsigned)atoi(type));
   }

   for (i = client_index ? 17 : 60; i > 0; i--)
      p_run();
   size  = p_serialize_size();
   state = (unsigned char *)calloc(1, size ? size : 1);
   f     = fopen(argv[6], client_index ? "rb" : "wb");
   if (client_index)
      is_in_session = true;
   if (client_index)
      ok = state && f && fread(state, 1, size, f) > 0 && p_unserialize(state, size);
   else
      ok = state && f && p_serialize(state, size) && fwrite(state, 1, size, f) == size;
   if (f)
      fclose(f);
   free(state);
   if (!ok)
   {
      fprintf(stderr, "no state\n");
      return 1;
   }

   is_in_session = true;
   is_changed    = true;
   ram           = (const unsigned char *)p_memory_data(RETRO_MEMORY_SYSTEM_RAM);
   size          = p_memory_size(RETRO_MEMORY_SYSTEM_RAM);
   for (i = 0; i <= fields; i++)
   {
      const unsigned char *const count = ram + (COUNTS << 16) + (size_t)(i % 16) * 4u;
      field = i;
      if (i)
         p_run();
      printf("%d %08x %02x%02x %08x\n", i, hash(ram, size), count[2], count[3],
            hash(ram + (PADS << 16), 0x8000));
   }
   ok = save_shared(argv[6], argv[5], p_serialize_size, p_serialize);
   p_unload_game();
   p_deinit();
   return !ok;
}
