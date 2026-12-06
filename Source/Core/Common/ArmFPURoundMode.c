/* Copyright 2014 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Common/FPURoundMode.h"

#ifdef _MSC_VER
#include <intrin.h>
#endif

#include "Common/Logging/LogC.h"

/* When AH is disabled, FZ controls flush-to-zero for both inputs and outputs. When AH is
 * enabled, FZ controls flush-to-zero for outputs, and FIZ controls flush-to-zero for inputs. */
#define FZ (1u << 24)
#define AH (1u << 1)
#define FIZ (1u << 0)
#define FLUSH_TO_ZERO_MASK (FZ | AH | FIZ)
#define ROUNDING_MODE_MASK (3u << 22)

static uint64_t default_fpcr;
static uint64_t saved_fpcr;

static uint64_t get_fpcr(void)
{
#ifdef _MSC_VER
   return _ReadStatusReg(ARM64_FPCR);
#else
   uint64_t fpcr;
   __asm__ __volatile__("mrs %0, fpcr" : "=r"(fpcr));
   return fpcr;
#endif
}

static void set_fpcr(uint64_t fpcr)
{
#ifdef _MSC_VER
   _WriteStatusReg(ARM64_FPCR, fpcr);
#else
   __asm__ __volatile__("msr fpcr, %0" : : "ri"(fpcr));
#endif
}

void common_fpu_init(void)
{
   default_fpcr = get_fpcr();
   saved_fpcr   = default_fpcr;
}

void common_fpu_set_simd_mode(uint32_t rounding_mode, bool non_ieee_mode)
{
   /* lookup table for FPSCR.RN-to-FPCR.RMode translation */
   static const uint32_t rounding_mode_table[] = {
      (0u << 22), /* nearest */
      (3u << 22), /* zero */
      (1u << 22), /* +inf */
      (2u << 22), /* -inf */
   };
   static bool afp_warning_shown = false;
   /* On CPUs with FEAT_AFP support, setting AH = 1, FZ = 1, FIZ = 0 emulates the GC/Wii CPU's
    * "non-IEEE mode". Unfortunately, FEAT_AFP didn't exist until 2020, so we can't count on
    * setting AH actually doing anything. But flushing both inputs and outputs seems to cause
    * less problems than flushing nothing, so let's just set FZ and AH and roll with whatever
    * behavior we get. */
   const uint32_t flush_to_zero_bits = non_ieee_mode ? FZ | AH : 0;
   const uint64_t base = default_fpcr & ~(uint64_t)(FLUSH_TO_ZERO_MASK | ROUNDING_MODE_MASK);

   if (!afp_warning_shown && non_ieee_mode && !common_cpu_has_afp())
   {
      afp_warning_shown = true;
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_POWERPC, __FILE__, __LINE__,
            "Non-IEEE mode was requested, but host CPU is not known to support FEAT_AFP");
   }

   set_fpcr(base | rounding_mode_table[rounding_mode] | flush_to_zero_bits);
}

void common_fpu_save_simd_state(void)
{
   saved_fpcr = get_fpcr();
}

void common_fpu_load_simd_state(void)
{
   set_fpcr(saved_fpcr);
}

void common_fpu_load_default_simd_state(void)
{
   set_fpcr(default_fpcr);
}
