/* gatherpipe: the write gather pipe (Core/HW/GPFifo.c) on its own, next to one
 * of a few lines that only ever gathers in a buffer.
 *
 *    gatherpipe [seed] [rounds]
 *
 * Random writes, of the interpreter's and of the JITs' kinds, go through both
 * into FIFOs of any size and place, linked to the GPU, which reads on at its
 * own pace, or not, as for a display list. In between the registers change,
 * the pipe is reset, and states are saved and loaded. After each of these
 * the memory has to be the same, but for what is in the pipe, which may be in
 * it only where the linked FIFO is free; and each block has to be there when
 * the command processor is told of it, or counts it as one of those it had
 * said it need not be told of.
 *
 * gatherpipe.sh builds and runs it. C89, on Linux, macOS and Windows. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Common/MsgHandler.h"
#include "Common/PointerWrap.h"
#include "Common/Swap.h"
#include "Core/HW/GPFifo.h"
#include "Core/HW/Memmap.h"
#include "Core/HW/ProcessorInterface.h"
#include "Core/PowerPC/JitInterface.h"
#include "VideoCommon/CommandProcessor.h"

#define BLOCK      GATHER_PIPE_SIZE
#define RAM_SIZE   0x3000u
#define EXRAM_SIZE 0x2000u
#define EXRAM_AT   0x10000000u
#define MEMORY     (RAM_SIZE + EXRAM_SIZE)

static gp_fifo_t gp;
static command_processor_t cp;
static processor_interface_t pi;
static memory_manager_t memory;
static u8 *write_ptr;
static u8 *base_ptr;

/* the emulated memory, EXRAM behind RAM, and what should be in it */
static u8 real[MEMORY];
static u8 plain[MEMORY];
/* what has gathered, and where the next block goes */
static u8 pipe_bytes[GATHER_PIPE_EXTRA_SIZE * 2];
static u32 pipe_count;
static u32 pipe_address;

/* where the pipe was in the FIFO before the step, or MEMORY, and the blocks sent since */
static u32 was_at = MEMORY;
static u32 sent[2 * GATHER_PIPE_EXTRA_SIZE / BLOCK];
static u32 num_sent;
/* the command processor's write pointer is not where the pipe's is */
static bool is_moved;

static u32 seed = 1;
static u32 step;
static u32 blocks_in_place;
static u32 blocks_copied;
static u32 blocks_quiet;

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

static u32 offset_of(u32 address)
{
   return address >= EXRAM_AT ? address - EXRAM_AT + RAM_SIZE : address;
}

/* ---- What the pipe goes through */

void mem_copy_to_emu(memory_manager_t *mem, u32 address, const void *data, size_t size)
{
   (void)mem;
   memcpy(real + offset_of(address), data, size);
   blocks_copied++;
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

void jiti_compile_exception_check(jit_interface_t *jit, enum jiti_exception_type type)
{
   (void)jit;
   (void)type;
}

static u32 length_of_fifo(void)
{
   return pi.fifo_cpu_end - pi.fifo_cpu_base + BLOCK;
}

/* The GPU reads @bytes more, and the CPU may look how far it is */
static void gpu_reads(u32 bytes)
{
   cp_store_reg(&cp.fifo.bytes_read, cp_load_reg(&cp.fifo.bytes_read) + bytes);
   if (below(2))
      cp.fifo.bytes_read_seen = cp_load_reg(&cp.fifo.bytes_read);
}

/* Any number of blocks, which end when a register is written */
void cp_find_quiet_bytes(command_processor_t *processor, u32 most)
{
   if (most % BLOCK || most > length_of_fifo())
      fail("how many blocks there is room for");
   processor->fifo.quiet_bytes = below(3) ? below(most / BLOCK + 1) * BLOCK : 0;
}

/* A block has gone from the pipe. Returns where the next one goes. */
static u32 block_goes(void)
{
   if (pipe_count < BLOCK)
      fail("a block before it was whole");
   memcpy(plain + offset_of(pipe_address), pipe_bytes, BLOCK);
   pipe_count -= BLOCK;
   memmove(pipe_bytes, pipe_bytes + BLOCK, pipe_count);
   if (memcmp(real + offset_of(pipe_address), plain + offset_of(pipe_address), BLOCK))
      fail("a block is not in memory");
   sent[num_sent++] = offset_of(pipe_address);
   return pipe_address == pi.fifo_cpu_end ? pi.fifo_cpu_base : pipe_address + BLOCK;
}

void cp_gather_pipe_bursted(command_processor_t *processor)
{
   u32 next = block_goes();
   (void)processor;

   if (pi.fifo_cpu_write_pointer != next)
      fail("the write pointer");
   pipe_address = next;

   if (!cp.cp_ctrl_reg.GPLinkEnable)
      return;
   /* it goes by the command processor's from then on */
   next = cp_load_reg(&cp.fifo.CPWritePointer);
   next = next == pi.fifo_cpu_end ? pi.fifo_cpu_base : next + BLOCK;
   cp_store_reg(&cp.fifo.CPWritePointer, next);
   pi.fifo_cpu_write_pointer = next;
   pipe_address              = next;
   cp_store_reg(&cp.fifo.bytes_written, cp_load_reg(&cp.fifo.bytes_written) + BLOCK);
   /* a game does not fill it: the GPU is waited for */
   if (cp_distance(&cp.fifo) > length_of_fifo() - 2 * BLOCK)
      gpu_reads(BLOCK * (1 + below(cp_distance(&cp.fifo) / BLOCK)));
}

/* ---- What is checked after each step */

static void check(void)
{
   u32 at, i;
   /* those the command processor was not told of */
   if (pipe_count >= BLOCK)
   {
      while (pipe_count >= BLOCK)
      {
         pipe_address = block_goes();
         blocks_quiet++;
      }
      if (pi.fifo_cpu_write_pointer != pipe_address)
         fail("the write pointer after blocks that are quiet");
   }
   if (cp.cp_ctrl_reg.GPLinkEnable && !is_moved
         && cp_load_reg(&cp.fifo.CPWritePointer) != pipe_address)
      fail("the command processor's write pointer");
   if (cp_distance(&cp.fifo) > length_of_fifo() && cp.cp_ctrl_reg.GPLinkEnable)
      fail("more is in the FIFO than fits");
   at = offset_of(pipe_address);
   for (i = 0; i < num_sent; i++)
   {
      /* unless the game goes on right there, over what the GPU may not have read yet */
      if (is_moved && sent[i] + BLOCK > at && sent[i] < at + GATHER_PIPE_EXTRA_SIZE)
         continue;
      if (memcmp(real + sent[i], plain + sent[i], BLOCK))
         fail("a block that was sent is written to again");
   }
   if (num_sent)
      is_moved = false;
   num_sent = 0;
   /* what gathered in free memory may stay behind there */
   if (was_at != MEMORY)
      memcpy(plain + was_at, real + was_at, GATHER_PIPE_EXTRA_SIZE);
   was_at = MEMORY;

   if ((u32)(write_ptr - base_ptr) != pipe_count)
      fail("how much has gathered");
   if (memcmp(base_ptr, pipe_bytes, pipe_count))
      fail("what has gathered");
   if (base_ptr != gp.gather_pipe)
   {
      /* where it is allowed: the block after the last, in what the GPU has read */
      if (base_ptr != real + at)
         fail("the pipe is in another place of memory");
      if (!cp.cp_ctrl_reg.GPLinkEnable)
         fail("the pipe is in memory that is not the FIFO's");
      if (cp_distance(&cp.fifo) + GATHER_PIPE_EXTRA_SIZE > length_of_fifo()
            || pi.fifo_cpu_end + BLOCK - pipe_address < GATHER_PIPE_EXTRA_SIZE)
         fail("the pipe has no room where it is");
      blocks_in_place++;
      memcpy(plain + at, real + at, GATHER_PIPE_EXTRA_SIZE);
      was_at = at;
   }
   if (memcmp(real, plain, MEMORY))
      fail("memory the pipe has nothing to do with was written to");
}

/* ---- The steps */

static void gathers(const u8 *bytes, u32 size)
{
   memcpy(pipe_bytes + pipe_count, bytes, size);
   pipe_count += size;
}

static void write_as_interpreter(void)
{
   const u32 value = any();
   u8 bytes[4];
   bytes[0] = (u8)(value >> 24);
   bytes[1] = (u8)(value >> 16);
   bytes[2] = (u8)(value >> 8);
   bytes[3] = (u8)value;
   switch (below(3))
   {
      case 0:
         gathers(bytes + 3, 1);
         gp_fifo_write8(&gp, (u8)value);
         break;
      case 1:
         gathers(bytes + 2, 2);
         gp_fifo_write16(&gp, (u16)value);
         break;
      default:
         gathers(bytes, 4);
         gp_fifo_write32(&gp, value);
         break;
   }
}

/* Many at once, by the pointer */
static void write_as_jit(void)
{
   const u32 room = GATHER_PIPE_EXTRA_SIZE - BLOCK;
   const u32 size = below(4) ? below(2 * BLOCK) : below(room);
   u32 i;
   for (i = 0; i < size; i++)
   {
      const u8 value = (u8)any();
      gathers(&value, 1);
      *write_ptr++ = value;
   }
   if (below(2))
      gp_fifo_fast_check_gather_pipe(&gp);
   else
      gp_fifo_update_gather_pipe(&gp);
}

/* Another FIFO, as from writes to the registers, one after another */
static void set_up_fifo(void)
{
   const u32 linked  = below(4) != 0;
   const bool exram  = below(3) == 0;
   const u32 most    = (exram ? EXRAM_SIZE : RAM_SIZE) / BLOCK;
   const u32 length  = below(8) ? 24 + below(most - 24) : 2 + below(20);
   const u32 first   = below(2) ? most - length : below(most - length + 1);
   u32 address;

   gp_fifo_leave_fifo(&gp);
   pi.fifo_cpu_base          = (exram ? EXRAM_AT : 0) + first * BLOCK;
   pi.fifo_cpu_end           = pi.fifo_cpu_base + (length - 1) * BLOCK;
   address                   = pi.fifo_cpu_base + below(length) * BLOCK;
   pi.fifo_cpu_write_pointer = address;
   pipe_address              = address;

   cp.cp_ctrl_reg.GPLinkEnable = linked;
   cp.fifo.quiet_bytes         = 0;
   if (linked)
   {
      cp_store_reg(&cp.fifo.CPBase, pi.fifo_cpu_base);
      cp_store_reg(&cp.fifo.CPEnd, pi.fifo_cpu_end);
      cp_store_reg(&cp.fifo.CPWritePointer, address);
      cp_store_reg(&cp.fifo.bytes_read, any());
      cp.fifo.bytes_read_seen = cp_load_reg(&cp.fifo.bytes_read);
      cp_store_reg(&cp.fifo.bytes_written, cp.fifo.bytes_read_seen + below(length) * BLOCK);
   }
}

/* Only the command processor is told of another place to write to */
static void move_write_pointer(void)
{
   if (!cp.cp_ctrl_reg.GPLinkEnable)
      return;
   cp_store_reg(&cp.fifo.CPWritePointer,
         pi.fifo_cpu_base + below(length_of_fifo() / BLOCK) * BLOCK);
   cp.fifo.quiet_bytes = 0;
   is_moved            = true;
}

/* The game writes to memory the FIFO is not using, once it is not linked */
static void write_elsewhere(void)
{
   const u32 at    = below(MEMORY);
   const u32 bytes = 1 + below(MEMORY - at);
   if (base_ptr != gp.gather_pipe)
      return;
   memset(real + at, (int)(any() & 0xff), bytes);
   memcpy(plain + at, real + at, bytes);
}

static void save_and_load(void)
{
   static u8 state[GATHER_PIPE_EXTRA_SIZE + 64];
   static u8 saved[MEMORY];
   u8 before[GATHER_PIPE_EXTRA_SIZE];
   const u32 count = pipe_count;
   pointer_wrap_t p;
   u8 *at = state;

   memcpy(before, pipe_bytes, count);
   memcpy(saved, real, MEMORY);
   pointer_wrap_init(&p, &at, sizeof(state), POINTER_WRAP_WRITE);
   gp_fifo_do_state(&gp, &p);
   check();
   if (below(2))
      return;

   /* on for a little, and back: the memory is loaded first */
   write_as_interpreter();
   check();
   if (pipe_count < count)
      return; /* a block went, and with it the registers */
   memcpy(real, saved, MEMORY);
   memcpy(plain, saved, MEMORY);
   at = state;
   pointer_wrap_init(&p, &at, sizeof(state), POINTER_WRAP_READ);
   gp_fifo_do_state(&gp, &p);
   memcpy(pipe_bytes, before, count);
   pipe_count = count;
   was_at     = MEMORY;
}

int main(int argc, char **argv)
{
   const u32 rounds = argc > 2 ? (u32)atoi(argv[2]) : 200000;
   u32 i;
   seed = argc > 1 ? (u32)atoi(argv[1]) : 1;

   memory.ram             = real;
   memory.ram_size_real   = RAM_SIZE;
   memory.exram           = real + RAM_SIZE;
   memory.exram_size_real = EXRAM_SIZE;
   for (i = 0; i < MEMORY; i++)
      real[i] = (u8)any();
   memcpy(plain, real, MEMORY);
   gp_fifo_construct(&gp, &write_ptr, &base_ptr, &pi, &memory, &cp, NULL);
   gp_fifo_init(&gp);
   set_up_fifo();

   for (step = 0; step < rounds; step++)
   {
      const u32 what = below(1000);
      if (what < 500)
         write_as_interpreter();
      else if (what < 960)
         write_as_jit();
      else if (what < 975)
      {
         /* the GPU, which another thread is */
         if (cp.cp_ctrl_reg.GPLinkEnable && cp_distance(&cp.fifo))
            gpu_reads(BLOCK * (1 + below(cp_distance(&cp.fifo) / BLOCK)));
      }
      else if (what < 985)
         save_and_load();
      else if (what < 990)
         write_elsewhere();
      else if (what < 992)
         move_write_pointer();
      else if (what < 995)
      {
         gp_fifo_reset_gather_pipe(&gp);
         pipe_count = 0;
      }
      else
         set_up_fifo();
      check();
   }

   if (     blocks_in_place < rounds / 10 || blocks_copied < rounds / 100
         || blocks_quiet < rounds / 100)
      fail("the pipe was hardly ever in one of its two places, or never quiet");
   printf("PASS: seed %s, in the FIFO after %u steps of %u, %u blocks copied, %u quiet\n",
         argc > 1 ? argv[1] : "1", blocks_in_place, rounds, blocks_copied, blocks_quiet);
   return 0;
}
