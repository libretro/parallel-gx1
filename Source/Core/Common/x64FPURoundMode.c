/* Copyright 2013 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Common/FPURoundMode.h"

#include <xmmintrin.h>

/* OR-mask for disabling FPU exceptions (bits 7-12 in the MXCSR register) */
#define EXCEPTION_MASK 0x1F80u
/* Flush-To-Zero (non-IEEE mode: denormal outputs are set to +/- 0) */
#define FTZ 0x8000u

static uint32_t saved_sse_state;
static uint32_t default_sse_state;

void common_fpu_init(void)
{
   default_sse_state = _mm_getcsr();
   saved_sse_state   = default_sse_state;
}

void common_fpu_set_simd_mode(uint32_t rounding_mode, bool non_ieee_mode)
{
   /* lookup table for FPSCR.RN-to-MXCSR.RC translation */
   static const uint32_t simd_rounding_table[] = {
      (0 << 13) | EXCEPTION_MASK, /* nearest */
      (3 << 13) | EXCEPTION_MASK, /* zero */
      (2 << 13) | EXCEPTION_MASK, /* +inf */
      (1 << 13) | EXCEPTION_MASK, /* -inf */
   };
   uint32_t csr = simd_rounding_table[rounding_mode];

   if (non_ieee_mode)
      csr |= FTZ;
   _mm_setcsr(csr);
}

void common_fpu_save_simd_state(void)
{
   saved_sse_state = _mm_getcsr();
}

void common_fpu_load_simd_state(void)
{
   _mm_setcsr(saved_sse_state);
}

void common_fpu_load_default_simd_state(void)
{
   _mm_setcsr(default_sse_state);
}
