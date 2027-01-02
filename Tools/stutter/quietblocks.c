/* quietblocks: the blocks of the gather pipe that the command processor says
 * it need not be told of (cp_find_quiet_bytes), with Core/HW/GPFifo.c,
 * VideoCommon/CommandProcessor.c and Fifo.c as they are.
 *
 *    quietblocks [seed] [rounds]
 *
 * Blocks go into a FIFO at random, on one core and on two, while its registers
 * are written, the GPU takes some of it and what waits for the GPU tells it of
 * the rest. For each block that went quietly, cp_gather_pipe_bursted runs on a
 * copy of what there was before it: it must not raise or clear an interrupt,
 * ask for exceptions to be looked at, tell the GPU or complain, and leave
 * every register as the quiet block did.
 *
 * gatherpipe.sh builds and runs it. C89, on Linux, macOS and Windows. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Common/Config/Config.h"
#include "Common/FPURoundMode.h"
#include "Common/Logging/LogC.h"
#include "Common/MemoryUtil.h"
#include "Common/MsgHandler.h"
#include "Core/Config/MainSettings.h"
#include "Core/CoreTiming.h"
#include "Core/HW/GPFifo.h"
#include "Core/HW/MMIO.h"
#include "Core/HW/Memmap.h"
#include "Core/HW/ProcessorInterface.h"
#include "Core/PowerPC/JitInterface.h"
#include "Core/SystemC.h"
#include "VideoCommon/AsyncRequests.h"
#include "VideoCommon/CommandProcessor.h"
#include "VideoCommon/Fifo.h"
#include "VideoCommon/FramebufferManager.h"
#include "VideoCommon/OpcodeDecoding.h"
#include "VideoCommon/VertexManager.h"

#define BLOCK    GATHER_PIPE_SIZE
#define RAM_SIZE 0x20000u
#define CP_BASE  0x0C000000u

static gp_fifo_t gp;
static command_processor_t cp;
static processor_interface_t pi;
static memory_manager_t memory;
static fifo_manager_t gpu;
static u8 *write_ptr;
static u8 *base_ptr;
static u8 ram[RAM_SIZE];
static mmio_mapping_t *mmio;

static u32 seed = 1;
static u32 step;
/* the GPU gets on well, or is far behind */
static bool is_gpu_slow;
static u32 quiet_blocks;
static u32 other_blocks;

/* what a block can do besides counting */
static u32 num_actions;
/* the event the GPU's thread has asked for, and its data */
static ct_callback_t interrupt_event;
static ct_callback_t sync_gpu_event;
static bool is_interrupt_due;
static u64 interrupt_data;

static u32 any(void)
{
   seed = seed * 1103515245u + 12345u;
   return (seed >> 16) ^ (seed << 11);
}

static u32 below(u32 n)
{
   return (any() & 0x7fffffff) % n;
}

static void fail(const char *what)
{
   printf("FAIL: %s, at step %u\n", what, step);
   exit(1);
}

/* ---- What these files use of the others */

struct gfx_vertex_manager g_vertex_manager;
config_bool_t MAIN_SYNC_GPU;
config_int_t MAIN_SYNC_GPU_MAX_DISTANCE;
config_int_t MAIN_SYNC_GPU_MIN_DISTANCE;
config_float_t MAIN_SYNC_GPU_OVERCLOCK;
retro_atomic_64_t common_config_version;

bool config_reread_bool(config_bool_t *setting) { (void)setting; return false; }
int32_t config_reread_int(config_int_t *setting) { (void)setting; return 0; }
float config_get_float(config_float_t *setting) { (void)setting; return 1.0f; }
void common_config_remove_callback(size_t id) { (void)id; }
size_t common_config_add_callback(void (*func)(void *user), void *user)
{
   (void)func;
   (void)user;
   return 1;
}

bool main_gpu_is_deterministic(void) { return false; }
bool core_system_is_wii(void) { return false; }
command_processor_t *core_system_command_processor(core_system_t *s) { (void)s; return &cp; }
fifo_manager_t *core_system_fifo(core_system_t *system) { (void)system; return &gpu; }
gp_fifo_t *core_system_gp_fifo(core_system_t *system) { (void)system; return &gp; }
struct power_pc *core_system_ppc(core_system_t *system) { (void)system; return NULL; }

void async_requests_pull(void) {}
void vertex_manager_draw_batch(void) {}
void fbm_refresh_peeks(void) {}
void common_fpu_save_simd_state(void) {}
void common_fpu_load_simd_state(void) {}
void common_fpu_load_default_simd_state(void) {}
void *common_allocate_memory_pages(size_t size) { return calloc(1, size); }
void opcode_decoder_start_preprocessing(void) {}
u8 *opcode_decoder_preprocess_fifo(u8 *src, u8 *end, u32 *cycles)
{
   (void)src;
   *cycles = 0;
   return end;
}

bool common_free_memory_pages(void *ptr, size_t size)
{
   (void)size;
   free(ptr);
   return true;
}

u8 *opcode_decoder_run_fifo(u8 *src, u8 *end, u32 *cycles, u32 *missing)
{
   if (cycles)
      *cycles = (u32)(end - src) * 2;
   if (missing)
      *missing = 0;
   return end;
}

void common_log(int level, int type, const char *file, int line, const char *format, ...)
{
   (void)level;
   (void)type;
   (void)file;
   (void)line;
   (void)format;
}

bool common_msg_alert(bool yes_no, int style, int log_type, const char *file, int line,
      const char *format, ...)
{
   (void)yes_no;
   (void)style;
   (void)log_type;
   (void)file;
   (void)line;
   fail(format);
   return false;
}

void mem_copy_to_emu(memory_manager_t *mem, u32 address, const void *data, size_t size)
{
   (void)mem;
   memcpy(ram + address, data, size);
}

void mem_copy_from_emu(const memory_manager_t *mem, void *data, u32 address, size_t size)
{
   (void)mem;
   memcpy(data, ram + address, size);
}

void jiti_compile_exception_check(jit_interface_t *jit, enum jiti_exception_type type)
{
   (void)jit;
   (void)type;
}

void pi_set_interrupt(processor_interface_t *processor, u32 cause, bool set)
{
   (void)processor;
   (void)cause;
   (void)set;
   num_actions++;
}

void ct_force_exception_check(core_timing_t *timing, s64 cycles)
{
   (void)timing;
   (void)cycles;
   num_actions++;
}

ct_event_type_t *ct_register_event(core_timing_t *timing, const char *name, ct_callback_t callback)
{
   (void)timing;
   if (strcmp(name, "CPInterrupt") == 0)
      interrupt_event = callback;
   else
      sync_gpu_event = callback;
   return NULL;
}

void ct_schedule_event(core_timing_t *timing, s64 cycles, ct_event_type_t *type, u64 data,
      ct_from_t from)
{
   (void)timing;
   (void)cycles;
   (void)type;
   num_actions++;
   if (from != CT_FROM_NON_CPU)
      return;
   is_interrupt_due = true;
   interrupt_data   = data;
}

/* ---- The oracle */

typedef struct snapshot
{
   command_processor_t cp;
   processor_interface_t pi;
   bool burst_waits;
   u32 burst_from;
   u32 burst_slices;
} snapshot_t;

static void take_snapshot(snapshot_t *s)
{
   memcpy(&s->cp, &cp, sizeof(cp));
   s->pi           = pi;
   s->burst_waits  = gpu.burst_waits;
   s->burst_from   = gpu.burst_from;
   s->burst_slices = gpu.burst_slices;
}

/* The blocks that went quietly after the snapshot, as they would have gone */
static void check_quiet(snapshot_t *before, u32 blocks)
{
   const u32 actions = num_actions;
   cp_fifo_t *const fifo = &before->cp.fifo;
   before->cp.pi         = &before->pi;
   gpu.cp                = &before->cp;
   for (; blocks; blocks--)
   {
      /* gp_fifo_update_gather_pipe's part */
      before->pi.fifo_cpu_write_pointer =
         before->pi.fifo_cpu_write_pointer == before->pi.fifo_cpu_end ?
         before->pi.fifo_cpu_base : before->pi.fifo_cpu_write_pointer + BLOCK;
      cp_gather_pipe_bursted(&before->cp);
      if (num_actions != actions)
         fail("a quiet block had something to do");
      if (gpu.burst_waits != before->burst_waits || gpu.burst_from != before->burst_from
            || gpu.burst_slices != before->burst_slices)
         fail("the GPU was to be told of a quiet block");
      quiet_blocks++;
   }
   gpu.cp = &cp;

   /* these two are what the quiet ones are spared */
   fifo->quiet_bytes     = cp.fifo.quiet_bytes;
   fifo->bytes_read_seen = cp.fifo.bytes_read_seen;
   before->cp.pi         = cp.pi;
   if (memcmp(&before->cp, &cp, sizeof(cp)))
      fail("a quiet block left other registers");
   if (before->pi.fifo_cpu_write_pointer != pi.fifo_cpu_write_pointer)
      fail("a quiet block left another write pointer");
}

/* ---- The steps */

static void write_register(u32 address, u32 value)
{
   mmio_write16(mmio, NULL, CP_BASE | address, (u16)value);
}

static void write_both(u32 address, u32 value)
{
   write_register(address, value & 0xffff);
   write_register(address + 2, value >> 16);
}

static u32 length_of_fifo(void)
{
   return cp_load_reg(&cp.fifo.CPEnd) - cp_load_reg(&cp.fifo.CPBase) + BLOCK;
}

/* One that is near, or anywhere */
static u32 watermark(void)
{
   const u32 distance = cp_distance(&cp.fifo);
   switch (below(4))
   {
      case 0:
         return below(4) * BLOCK;
      case 1:
         return distance + below(40) * BLOCK;
      default:
         return below(length_of_fifo() / BLOCK + 1) * BLOCK;
   }
}

/* Part of the FIFO, by the GPU: on one core as the callback has it, on two as its loop does */
static void gpu_takes(void)
{
   const u32 distance = cp_distance(&cp.fifo);
   if (!gpu.is_dual_core)
   {
      if (!gpu.syncing_suspended)
         sync_gpu_event(NULL, below(3000), 0);
      return;
   }
   if (!distance || !cp_load_reg(&cp.fifo.bFF_GPReadEnable) || fifo_at_breakpoint(&cp.fifo))
      cp_set_status_from_gpu(&cp);
   else
   {
      u32 blocks = 1 + below(distance / BLOCK);
      for (; blocks && !fifo_at_breakpoint(&cp.fifo); blocks--)
      {
         const u32 at = cp_load_reg(&cp.fifo.CPReadPointer);
         cp_store_reg(&cp.fifo.CPReadPointer, at == cp_load_reg(&cp.fifo.CPEnd) ?
               cp_load_reg(&cp.fifo.CPBase) : at + BLOCK);
         cp_take_bytes(&cp.fifo, BLOCK);
         cp_set_status_from_gpu(&cp);
      }
   }
}

static void interrupt_comes(void)
{
   if (!is_interrupt_due)
      return;
   is_interrupt_due = false;
   interrupt_event(NULL, interrupt_data, 0);
}

static void write_control(void)
{
   /* linked, and most often read from */
   write_register(CP_CTRL_REGISTER, 0x10 | below(0x40) | (below(4) ? 1 : 0));
}

static void set_up(void)
{
   const u32 blocks = below(2) ? 64 + below(200) : 600 + below(3000);
   const u32 base   = below(RAM_SIZE / BLOCK - blocks + 1) * BLOCK;
   const u32 first  = below(blocks) * BLOCK;

   write_register(CP_CTRL_REGISTER, 0);
   fifo_update_deterministic_gpu_thread(&gpu, below(2) != 0);
   fifo_reset_video_buffer(&gpu);
   is_interrupt_due = false;
   is_gpu_slow      = below(2) != 0;
   gp_fifo_reset_gather_pipe(&gp);
   gp_fifo_leave_fifo(&gp);
   pi.fifo_cpu_base          = base;
   pi.fifo_cpu_end           = base + (blocks - 1) * BLOCK;
   pi.fifo_cpu_write_pointer = base + first;
   write_both(CP_FIFO_BASE_LO, pi.fifo_cpu_base);
   write_both(CP_FIFO_END_LO, pi.fifo_cpu_end);
   write_both(CP_FIFO_WRITE_POINTER_LO, base + first);
   write_both(CP_FIFO_READ_POINTER_LO, base + first);
   write_both(CP_FIFO_RW_DISTANCE_LO, 0);
   write_both(CP_FIFO_HI_WATERMARK_LO, below(3) ? (blocks - 32) * BLOCK : watermark());
   write_both(CP_FIFO_LO_WATERMARK_LO, below(3) ? blocks / 2 * BLOCK : watermark());
   write_control();
}

static void blocks_go(void)
{
   const u32 blocks = below(4) ? 1 : 1 + below(12);
   snapshot_t before;
   u32 i;

   /* a game does not fill it */
   while (cp_distance(&cp.fifo) + (blocks + 20) * BLOCK > length_of_fifo())
   {
      const u32 distance = cp_distance(&cp.fifo);
      gpu_takes();
      interrupt_comes();
      if (cp_distance(&cp.fifo) == distance)
      {
         set_up();
         return;
      }
   }
   take_snapshot(&before);
   for (i = 0; i < blocks * BLOCK; i++)
      *write_ptr++ = (u8)any();
   gp_fifo_fast_check_gather_pipe(&gp);
   if (before.cp.fifo.quiet_bytes >= blocks * BLOCK)
      check_quiet(&before, blocks);
   else
      other_blocks += blocks;
}

int main(int argc, char **argv)
{
   const u32 rounds = argc > 2 ? (u32)atoi(argv[2]) : 300000;
   seed = argc > 1 ? (u32)atoi(argv[1]) : 1;

   memory.ram           = ram;
   memory.ram_size_real = RAM_SIZE;
   retro_atomic_int_init(&MAIN_SYNC_GPU.value, 0);
   mmio = mmio_mapping_new();
   cp_construct(&cp, NULL, &gpu, &pi, NULL);
   fifo_construct(&gpu, &cp, NULL, &memory);
   gp_fifo_construct(&gp, &write_ptr, &base_ptr, &pi, &memory, &cp, NULL);
   fifo_init(&gpu);
   cp_init(&cp);
   fifo_prepare(&gpu);
   gp_fifo_init(&gp);
   cp_register_mmio(&cp, mmio, CP_BASE);
   set_up();

   for (step = 0; step < rounds; step++)
   {
      switch (below(100))
      {
         case 0:
            write_both(CP_FIFO_HI_WATERMARK_LO, watermark());
            break;
         case 1:
            write_both(CP_FIFO_LO_WATERMARK_LO, watermark());
            break;
         case 2:
            write_both(CP_FIFO_BP_LO, cp_load_reg(&cp.fifo.CPBase)
                  + below(length_of_fifo() / BLOCK) * BLOCK);
            break;
         case 3:
            if (!below(3))
               write_control();
            break;
         case 4:
            mmio_read16(mmio, NULL, CP_BASE | CP_STATUS_REGISTER);
            break;
         case 5:
            write_register(CP_CLEAR_REGISTER, any());
            break;
         case 6:
            if (!below(20))
               set_up();
            else if (!below(10))
            {
               /* as GXAbortFrame does */
               gp_fifo_reset_gather_pipe(&gp);
               cp_reset_fifo(&cp);
            }
            else if (!below(3)) /* half of it, with what is there or less */
               write_register(CP_FIFO_RW_DISTANCE_LO, cp_distance(&cp.fifo) & below(0x10000));
            break;
         case 7:
         case 8:
            fifo_signal_burst(&gpu);
            break;
         case 9:
         case 10:
         case 11:
         case 12:
            if (!is_gpu_slow || !below(20))
               gpu_takes();
            break;
         case 13:
         case 14:
            interrupt_comes();
            break;
         default:
            blocks_go();
            break;
      }
   }

   if (quiet_blocks < rounds / 10 || other_blocks < rounds / 10)
      fail("hardly any blocks of one of the two kinds");
   printf("PASS: seed %s, %u quiet blocks and %u others\n", argc > 1 ? argv[1] : "1",
         quiet_blocks, other_blocks);
   mmio_mapping_free(mmio);
   return 0;
}
