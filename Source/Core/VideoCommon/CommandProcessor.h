/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOCOMMON_COMMAND_PROCESSOR_H
#define VIDEOCOMMON_COMMAND_PROCESSOR_H

/* The command processor: the FIFO's registers, which the CPU thread and the GPU side share,
 * its MMIO and its interrupt. A plain struct and functions on it, as everything here is to
 * be. */

#include <boolean.h>
#include <retro_atomic.h>
#include <retro_common_api.h>
#include <retro_inline.h>

#include "Common/CommonTypes.h"
#include "Core/HW/GPFifo.h"
#include "Core/SystemC.h"

RETRO_BEGIN_DECLS

struct pointer_wrap;
struct mmio_mapping;
struct ct_event_type;

/* The FIFO registers the CPU and GPU threads share: u32 values in atomic words. */
static INLINE u32 cp_load_reg(const retro_atomic_int_t* reg)
{
  return (u32)retro_atomic_load_relaxed_int(reg);
}

static INLINE void cp_store_reg(retro_atomic_int_t* reg, u32 value)
{
  retro_atomic_store_relaxed_int(reg, (int)value);
}

/* Of what tells the GPU's thread that there is more for it: whatever was written before is there
 * for a thread that loads this. RAM the distance covers, and the registers behind the switch
 * that turns reads on. */
static INLINE u32 cp_load_reg_acquire(const retro_atomic_int_t* reg)
{
  return (u32)retro_atomic_load_acquire_int(reg);
}

static INLINE void cp_store_reg_release(retro_atomic_int_t* reg, u32 value)
{
  retro_atomic_store_release_int(reg, (int)value);
}

/* Apart from what comes before by this, a member shares no cache line with it: 128 bytes are one
 * on Apple's processors, and two that Intel's fetch together. */
#define CP_LINE_SIZE 128

/* In the order of who writes them, each part away from the others': a block of the FIFO takes no
 * more lines from one thread to the other than it has to. How far the GPU is behind is what the
 * CPU has counted less what the GPU has (cp_distance): neither writes the other's count. */
typedef struct cp_fifo
{
  /* the CPU, seldom: the game sets the FIFO up */
  retro_atomic_int_t CPBase;
  retro_atomic_int_t CPEnd;
  retro_atomic_int_t CPHiWatermark;
  retro_atomic_int_t CPLoWatermark;
  retro_atomic_int_t CPBreakpoint;

  retro_atomic_int_t bFF_GPLinkEnable;
  retro_atomic_int_t bFF_GPReadEnable;
  retro_atomic_int_t bFF_BPEnable;
  retro_atomic_int_t bFF_BPInt;
  retro_atomic_int_t bFF_LoWatermarkInt;
  retro_atomic_int_t bFF_HiWatermarkInt;

  /* either, when they change */
  retro_atomic_int_t bFF_Breakpoint;
  retro_atomic_int_t bFF_LoWatermark;
  retro_atomic_int_t bFF_HiWatermark;
  u8 pad0[CP_LINE_SIZE];

  /* the CPU, each block */
  retro_atomic_int_t CPWritePointer;
  retro_atomic_int_t bytes_written;
  /* the CPU's alone: bytes_read as it last looked, which can be less than it is now */
  u32 bytes_read_seen;
  /* and how many bytes more go into the FIFO with nothing to look at but these counts
   * (cp_find_quiet_bytes): 0 once a register is written, or the GPU is told of what there is */
  u32 quiet_bytes;
  u8 pad1[CP_LINE_SIZE];

  /* the GPU, each run of blocks */
  retro_atomic_int_t CPReadPointer;
  retro_atomic_int_t SafeCPReadPointer;
  retro_atomic_int_t bytes_read;
  u8 pad2[CP_LINE_SIZE];
} cp_fifo_t;

/* The bytes that wait in the FIFO, the register that is called the read/write distance. What was
 * written is loaded so that all of it is in RAM for the GPU's thread. The counts wrap around. */
static INLINE u32 cp_distance(const cp_fifo_t* fifo)
{
  const u32 bytes_read = cp_load_reg(&fifo->bytes_read);
  return cp_load_reg_acquire(&fifo->bytes_written) - bytes_read;
}

/* Bytes taken from the FIFO, by the thread that is the GPU */
static INLINE void cp_take_bytes(cp_fifo_t* fifo, u32 size)
{
  cp_store_reg_release(&fifo->bytes_read, cp_load_reg(&fifo->bytes_read) + size);
}

/* Internal hardware addresses */
enum
{
  CP_STATUS_REGISTER = 0x00,
  CP_CTRL_REGISTER = 0x02,
  CP_CLEAR_REGISTER = 0x04,
  CP_PERF_SELECT = 0x06,
  CP_UNK_0A_REGISTER = 0x0A,
  CP_FIFO_BASE_LO = 0x20,
  CP_FIFO_BASE_HI = 0x22,
  CP_FIFO_END_LO = 0x24,
  CP_FIFO_END_HI = 0x26,
  CP_FIFO_HI_WATERMARK_LO = 0x28,
  CP_FIFO_HI_WATERMARK_HI = 0x2a,
  CP_FIFO_LO_WATERMARK_LO = 0x2c,
  CP_FIFO_LO_WATERMARK_HI = 0x2e,
  CP_FIFO_RW_DISTANCE_LO = 0x30,
  CP_FIFO_RW_DISTANCE_HI = 0x32,
  CP_FIFO_WRITE_POINTER_LO = 0x34,
  CP_FIFO_WRITE_POINTER_HI = 0x36,
  CP_FIFO_READ_POINTER_LO = 0x38,
  CP_FIFO_READ_POINTER_HI = 0x3A,
  CP_FIFO_BP_LO = 0x3C,
  CP_FIFO_BP_HI = 0x3E,
  CP_XF_RASBUSY_L = 0x40,
  CP_XF_RASBUSY_H = 0x42,
  CP_XF_CLKS_L = 0x44,
  CP_XF_CLKS_H = 0x46,
  CP_XF_WAIT_IN_L = 0x48,
  CP_XF_WAIT_IN_H = 0x4a,
  CP_XF_WAIT_OUT_L = 0x4c,
  CP_XF_WAIT_OUT_H = 0x4e,
  CP_VCACHE_METRIC_CHECK_L = 0x50,
  CP_VCACHE_METRIC_CHECK_H = 0x52,
  CP_VCACHE_METRIC_MISS_L = 0x54,
  CP_VCACHE_METRIC_MISS_H = 0x56,
  CP_VCACHE_METRIC_STALL_L = 0x58,
  CP_VCACHE_METRIC_STALL_H = 0x5A,
  CP_CLKS_PER_VTX_IN_L = 0x60,
  CP_CLKS_PER_VTX_IN_H = 0x62,
  CP_CLKS_PER_VTX_OUT = 0x64
};

/* FIFO status register */
typedef union cp_status_reg
{
  struct
  {
    u16 OverflowHiWatermark : 1;
    u16 UnderflowLoWatermark : 1;
    u16 ReadIdle : 1;
    u16 CommandIdle : 1;
    u16 Breakpoint : 1;
    u16 : 11;
  };
  u16 Hex;
} cp_status_reg_t;

/* FIFO control register */
typedef union cp_ctrl_reg
{
  struct
  {
    u16 GPReadEnable : 1;
    u16 BPEnable : 1;
    u16 FifoOverflowIntEnable : 1;
    u16 FifoUnderflowIntEnable : 1;
    u16 GPLinkEnable : 1;
    u16 BPInt : 1;
    u16 : 10;
  };
  u16 Hex;
} cp_ctrl_reg_t;

/* FIFO clear register */
typedef union cp_clear_reg
{
  struct
  {
    u16 ClearFifoOverflow : 1;
    u16 ClearFifoUnderflow : 1;
    /* set by GXClearGPMetric */
    u16 ClearMetrics : 1;
    u16 : 13;
  };
  u16 Hex;
} cp_clear_reg_t;

/* The CP's physical addresses ignore some of the upper bits, which depend on the platform: seen
 * by setting its MMIO registers to 0xffffffff and reading them back. */
static INLINE u32 cp_physical_address_mask(bool is_wii)
{
  return is_wii ? 0x1fffffff : 0x03ffffff;
}

struct core_timing;
struct fifo_manager;
struct processor_interface;

typedef struct command_processor
{
  core_system_t* system;
  struct fifo_manager* gpu;
  struct processor_interface* pi;
  struct core_timing* timing;

  /* shared by the GPU side and the CPU thread: only the FIFO and the CP use it */
  cp_fifo_t fifo;
  /* cp_ctrl_reg.GPReadEnable for the GPU's side, which cannot look at the register: off before
   * bFF_GPReadEnable, which the GPU still catches up under */
  retro_atomic_int_t is_reading_asked;

  struct ct_event_type* event_type_update_interrupts;

  /* STATE_TO_SAVE */
  cp_status_reg_t cp_status_reg;
  cp_ctrl_reg_t cp_ctrl_reg;
  cp_clear_reg_t cp_clear_reg;
  u16 perf_select;
  u16 unk_0a_reg;

  retro_atomic_int_t interrupt_set;
  retro_atomic_int_t interrupt_waiting;

  bool is_fifo_error_seen;
} command_processor_t;

/* Made with the system, and what it goes through, before Init */
void cp_construct(command_processor_t* cp, core_system_t* system, struct fifo_manager* gpu,
                  struct processor_interface* pi, struct core_timing* timing);

void cp_init(command_processor_t* cp);
void cp_do_state(command_processor_t* cp, struct pointer_wrap* p);

void cp_register_mmio(command_processor_t* cp, struct mmio_mapping* mmio, u32 base);

void cp_set_status_from_gpu(command_processor_t* cp);
void cp_gather_pipe_bursted(command_processor_t* cp);

/* After a block of the gather pipe's: sets quiet_bytes, @most at most. The blocks they are, the
 * FIFO is under both watermarks, short of where the GPU's thread is told of them, and as the
 * CPU's, so that cp_gather_pipe_bursted would find nothing to do for them. */
void cp_find_quiet_bytes(command_processor_t* cp, u32 most);

/* In place of cp_gather_pipe_bursted for whole blocks, @size bytes of the quiet ones, short of
 * the FIFO's end */
static INLINE void cp_gather_pipe_quiet(command_processor_t* cp, u32 size)
{
  cp_fifo_t* const fifo = &cp->fifo;
  fifo->quiet_bytes -= size;
  cp_store_reg(&fifo->CPWritePointer, cp_load_reg(&fifo->CPWritePointer) + size);
  cp_store_reg_release(&fifo->bytes_written, cp_load_reg(&fifo->bytes_written) + size);
}

/* How many bytes from where the CPU writes next, at @address, are the linked FIFO's, with nothing
 * in them that the GPU has yet to read. For the CPU's thread, which may find too much in it, by
 * how far the GPU was when it last looked. */
static INLINE u32 cp_free_bytes(const command_processor_t* cp, u32 address)
{
  const cp_fifo_t* const fifo = &cp->fifo;
  const u32 used = cp_load_reg(&fifo->bytes_written) - fifo->bytes_read_seen;
  const u32 length =
      cp_load_reg(&fifo->CPEnd) - cp_load_reg(&fifo->CPBase) + GATHER_PIPE_SIZE;
  if (!cp->cp_ctrl_reg.GPLinkEnable || address != cp_load_reg(&fifo->CPWritePointer) ||
      used > length)
  {
    return 0;
  }
  return length - used;
}
void cp_update_interrupts(command_processor_t* cp, bool set);

static INLINE bool cp_is_interrupt_waiting(const command_processor_t* cp)
{
  return retro_atomic_load_seq_cst_int((retro_atomic_int_t*)&cp->interrupt_waiting) != 0;
}

void cp_set_control_register(command_processor_t* cp);
void cp_set_status_register(command_processor_t* cp);
void cp_reset_fifo(command_processor_t* cp);

void cp_handle_unknown_opcode(command_processor_t* cp, u8 cmd_byte, const u8* buffer,
                              bool preprocess);

RETRO_END_DECLS

#endif
