/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_DSP_DSP_CORE_API_H
#define CORE_DSP_DSP_CORE_API_H

#include <stdint.h>

#include <boolean.h>

/* The DSP core (DSP::DSPCore, DSPCore.h) for C: what the LLE drives it with. */

#ifdef __cplusplus
extern "C" {
#endif

typedef struct dsp_core dsp_core_t;

/* The exceptions the accelerator raises (DSP::ExceptionType) */
#define DSP_EXCEPTION_ACCELERATOR_RAW_READ_OVERFLOW    3
#define DSP_EXCEPTION_ACCELERATOR_RAW_WRITE_OVERFLOW   4
#define DSP_EXCEPTION_ACCELERATOR_SAMPLE_READ_OVERFLOW 5

/* An exception, a DSP_EXCEPTION_*, raised in dsp, the state of an LLE DSP (a DSP::SDSP) */
void dsp_sdsp_set_exception(void *dsp, int type);

/* An instruction's opcode, as the tables have it (DSPTables.cpp) */
typedef struct dsp_opcode_info
{
   uint16_t opcode;
   uint8_t size;
   bool extended;
   bool branch;
   bool uncond_branch;
   bool updates_sr;
} dsp_opcode_info_t;

/* false when inst is no opcode; the instruction tables are made first
 * (DSP::InitInstructionTable) */
bool dsp_opcode_lookup(uint16_t inst, dsp_opcode_info_t *info);

/* NULL when out of memory; made stopped */
dsp_core_t *dsp_core_new(void);
void dsp_core_delete(dsp_core_t *core);

void dsp_core_shutdown(dsp_core_t *core);
void dsp_core_reset(dsp_core_t *core);
bool dsp_core_is_jit_created(const dsp_core_t *core);

/* By the JIT if made, else the interpreter */
int dsp_core_run_cycles(dsp_core_t *core, int cycles);
/* By the interpreter, as the DSP thread does */
int dsp_core_run_cycles_thread(dsp_core_t *core, int cycles);

void dsp_core_set_external_interrupt(dsp_core_t *core, bool val);
void dsp_core_check_external_interrupt(dsp_core_t *core);
bool dsp_core_check_exceptions(dsp_core_t *core);

/* The mailboxes: the CPU's, or the DSP's */
uint32_t dsp_core_peek_mailbox(const dsp_core_t *core, bool cpu_mailbox);
uint16_t dsp_core_read_mailbox_high(dsp_core_t *core, bool cpu_mailbox);
uint16_t dsp_core_read_mailbox_low(dsp_core_t *core, bool cpu_mailbox);
void dsp_core_write_mailbox_high(dsp_core_t *core, bool cpu_mailbox, uint16_t value);
void dsp_core_write_mailbox_low(dsp_core_t *core, bool cpu_mailbox, uint16_t value);

/* The control register, as the CPU sees it */
uint16_t dsp_core_read_control_register(dsp_core_t *core);
void dsp_core_write_control_register(dsp_core_t *core, uint16_t value);

#ifdef __cplusplus
}
#endif

#endif
