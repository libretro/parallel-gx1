/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/GPFifo.h"

#include <string.h>

#include "Common/PointerWrap.h"
#include "Common/Swap.h"
#include "Core/HW/Memmap.h"
#include "Core/HW/ProcessorInterface.h"
#include "Core/PowerPC/JitInterface.h"
#include "VideoCommon/CommandProcessor.h"

/* What the CPU writes gathers in the FIFO itself, in emulated RAM, where that has room for it: a
 * block is there when it is whole. Elsewhere, as at the FIFO's end or while a display list is
 * made, it gathers in a buffer, which is copied. */

/* How much has gathered */
#define GP_FIFO_COUNT(gp) ((size_t)(*(gp)->write_ptr - *(gp)->base_ptr))

void gp_fifo_construct(gp_fifo_t *gp, u8 **write_ptr, u8 **base_ptr,
      struct processor_interface *pi, struct memory_manager *memory,
      struct command_processor *cp, struct jit_interface *jit)
{
   memset(gp->gather_pipe, 0, sizeof(gp->gather_pipe));
   gp->in_fifo         = false;
   gp->in_fifo_address = 0;
   gp->write_ptr = write_ptr;
   gp->base_ptr  = base_ptr;
   gp->pi        = pi;
   gp->memory    = memory;
   gp->cp        = cp;
   gp->jit       = jit;
}

void gp_fifo_do_state(gp_fifo_t *gp, pointer_wrap_t *p)
{
   u32 count;
   /* before a state that is loaded, too: what the pipe has is not what is in memory by now */
   gp_fifo_leave_fifo(gp);
   count = (u32)GP_FIFO_COUNT(gp);
   memset(gp->gather_pipe + count, 0, sizeof(gp->gather_pipe) - count);
   POINTER_WRAP_DO(p, gp->gather_pipe);
   POINTER_WRAP_DO(p, count);
   /* Whatever the state held, it stays in the pipe. */
   *gp->write_ptr = gp->gather_pipe + count % GATHER_PIPE_EXTRA_SIZE;
}

void gp_fifo_init(gp_fifo_t *gp)
{
   gp->in_fifo   = false;
   *gp->base_ptr = gp->gather_pipe;
   gp_fifo_reset_gather_pipe(gp);
   memset(gp->gather_pipe, 0, sizeof(gp->gather_pipe));
}

void gp_fifo_reset_gather_pipe(gp_fifo_t *gp)
{
   *gp->write_ptr = *gp->base_ptr;
}

void gp_fifo_leave_fifo(gp_fifo_t *gp)
{
   const size_t count = GP_FIFO_COUNT(gp);
   if (!gp->in_fifo)
      return;
   gp->cp->fifo.quiet_bytes = 0;
   memcpy(gp->gather_pipe, *gp->base_ptr, count);
   gp->in_fifo    = false;
   *gp->base_ptr  = gp->gather_pipe;
   *gp->write_ptr = gp->gather_pipe + count;
}

/* The FIFO's next block, where the pipe can be there: all it may gather is RAM of the FIFO in one
 * piece, which nothing else is in. NULL otherwise. */
static u8 *gp_fifo_place_in_fifo(const gp_fifo_t *gp)
{
   const processor_interface_t *const pi = gp->pi;
   const memory_manager_t *const memory  = gp->memory;
   const u32 address                     = pi->fifo_cpu_write_pointer;
   const u32 end                         = pi->fifo_cpu_end;
   if (     address > end || end - address < GATHER_PIPE_EXTRA_SIZE
         || cp_free_bytes(gp->cp, address) < GATHER_PIPE_EXTRA_SIZE)
      return NULL;
   if (address < memory->ram_size_real)
      return end <= memory->ram_size_real ? memory->ram + address : NULL;
   if (     memory->exram && address >> 28 == 1
         && end - 0x10000000 <= memory->exram_size_real)
      return memory->exram + (address - 0x10000000);
   return NULL;
}

void gp_fifo_update_gather_pipe(gp_fifo_t *gp)
{
   processor_interface_t *const pi = gp->pi;
   size_t count                    = GP_FIFO_COUNT(gp);
   u8 *block                       = *gp->base_ptr;
   u8 *next;

   /* most often: in the FIFO, with nothing to look at for these blocks */
   if (count - GATHER_PIPE_SIZE < gp->cp->fifo.quiet_bytes)
   {
      const u32 size = (u32)count & ~(GATHER_PIPE_SIZE - 1);
      pi->fifo_cpu_write_pointer += size;
      gp->in_fifo_address        += size;
      *gp->base_ptr               = block + size;
      cp_gather_pipe_quiet(gp->cp, size);
      return;
   }
   gp->cp->fifo.quiet_bytes = 0;

   for (; count >= GATHER_PIPE_SIZE; block += GATHER_PIPE_SIZE)
   {
      if (gp->in_fifo && pi->fifo_cpu_write_pointer != gp->in_fifo_address)
      {
         /* a block went, and the next is for another place, which the rest may be in the way of */
         memcpy(gp->gather_pipe, block, count);
         block       = gp->gather_pipe;
         gp->in_fifo = false;
      }
      if (!gp->in_fifo)
         mem_copy_to_emu(gp->memory, pi->fifo_cpu_write_pointer, block, GATHER_PIPE_SIZE);
      gp->in_fifo_address += GATHER_PIPE_SIZE;
      count -= GATHER_PIPE_SIZE;

      /* the CPU's write pointer moves on */
      if (pi->fifo_cpu_write_pointer == pi->fifo_cpu_end)
         pi->fifo_cpu_write_pointer = pi->fifo_cpu_base;
      else
         pi->fifo_cpu_write_pointer += GATHER_PIPE_SIZE;

      cp_gather_pipe_bursted(gp->cp);
   }

   /* on from here, or the bytes past the last block to where the pipe is next */
   next = gp_fifo_place_in_fifo(gp);
   if (!next || !gp->in_fifo || pi->fifo_cpu_write_pointer != gp->in_fifo_address)
   {
      gp->in_fifo         = next != NULL;
      gp->in_fifo_address = pi->fifo_cpu_write_pointer;
      if (!next)
         next = gp->gather_pipe;
      if (count)
         memmove(next, block, count);
      *gp->write_ptr = next + count;
   }
   *gp->base_ptr = next;
   if (gp->in_fifo)
   {
      /* as many as leave room for the pipe behind them */
      const u32 address = pi->fifo_cpu_write_pointer;
      const u32 to_end  = pi->fifo_cpu_end - address;
      const u32 free    = cp_free_bytes(gp->cp, address);
      cp_find_quiet_bytes(gp->cp, (to_end < free ? to_end : free) - GATHER_PIPE_EXTRA_SIZE);
   }
}

void gp_fifo_fast_check_gather_pipe(gp_fifo_t *gp)
{
   if (GP_FIFO_COUNT(gp) >= GATHER_PIPE_SIZE)
      gp_fifo_update_gather_pipe(gp);
}

static void gp_fifo_check_gather_pipe(gp_fifo_t *gp)
{
   if (GP_FIFO_COUNT(gp) >= GATHER_PIPE_SIZE)
   {
      gp_fifo_update_gather_pipe(gp);
      /* where slow FIFO writes are, for the JIT to check after them */
      jiti_compile_exception_check(gp->jit, JITI_EXCEPTION_FIFO_WRITE);
   }
}

void gp_fifo_write8(gp_fifo_t *gp, u8 value)
{
   **gp->write_ptr  = value;
   *gp->write_ptr  += sizeof(value);
   gp_fifo_check_gather_pipe(gp);
}

void gp_fifo_write16(gp_fifo_t *gp, u16 value)
{
   value = common_swap16(value);
   memcpy(*gp->write_ptr, &value, sizeof(value));
   *gp->write_ptr += sizeof(value);
   gp_fifo_check_gather_pipe(gp);
}

void gp_fifo_write32(gp_fifo_t *gp, u32 value)
{
   value = common_swap32(value);
   memcpy(*gp->write_ptr, &value, sizeof(value));
   *gp->write_ptr += sizeof(value);
   gp_fifo_check_gather_pipe(gp);
}
