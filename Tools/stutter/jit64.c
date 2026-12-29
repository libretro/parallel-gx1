/* jit64: compiles made-up blocks with the recompiler, and never runs them:
 * Jit64, or JitArm64 when built for ARM64.
 *
 *    jit64 [seed] [blocks]
 *
 * It checks that
 *  - every instruction and form of one, the invalid ones too, compiles without
 *    the emitter, the register caches or the recompiler complaining, for CPUs
 *    with and without each feature and with each setting of the core;
 *  - no register is left locked when a block is done;
 *  - a block fills no more than the code it says it does;
 *  - the same block, compiled again from nothing, is the same code;
 *  - a fault in a fastmem access, on ARM64, patches that access and no other code;
 *  - Jit64's routine for mfcr, which is run, gives the CR for any value of its fields, and those
 *    for the estimates give what the interpreter's do, with the same exceptions in the FPSCR.
 *
 * Exits 0 and prints PASS when every check holds. Builds on Linux and
 * Windows, for x86-64, and on Linux for ARM64. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <sys/mman.h>
#endif

#include "Common/CPUDetect.h"
#include "Common/Config/Config.h"
#include "Common/FloatUtils.h"
#include "Common/JitRegister.h"
#include "Common/Logging/LogC.h"
#include "Common/MemArena.h"
#include "Common/MemoryUtil.h"
#include "Common/MsgHandler.h"
#include "Core/Config/MainSettings.h"
#include "Core/Config/SessionSettings.h"
#include "Core/ConfigManager.h"
#include "Core/CoreTiming.h"
#include "Core/Debugger/Debugger_SymbolMap.h"
#include "Core/FifoPlayer/FifoPlayer.h"
#include "Core/HLE/HLE.h"
#include "Core/HW/CPU.h"
#include "Core/HW/GPFifo.h"
#include "Core/HW/MMIO.h"
#include "Core/HW/Memmap.h"
#include "Core/HW/ProcessorInterface.h"
#include "Core/HW/SystemTimers.h"
#include "Core/MemTools.h"
#include "Core/PowerPC/Interpreter/Interpreter.h"
#ifdef _M_ARM_64
#include "Core/MachineContext.h"
#include "Core/PowerPC/JitArm64/Jit.h"
#else
#include "Core/PowerPC/Jit64/Jit.h"
#endif
#include "Core/PowerPC/JitInterface.h"
#include "Core/PowerPC/MMU.h"
#include "Core/PowerPC/PPCTables.h"
#include "Core/PowerPC/PowerPC.h"

#ifdef _M_ARM_64
#define JIT(name) jit_arm64_##name
#else
#define JIT(name) jit64_##name
#endif

#define CODE_WORDS 4096
#define BLOCKS_PER_SETUP 100

#define UNUSED(name, args) void name args {}
#define NOTHING(type, name, args) type name args { return 0; }

static power_pc_t s_ppc;
static mmu_t s_mmu;
static memory_manager_t s_memory;
static interpreter_t s_interpreter;
static cpu_manager_t s_cpu;
static core_timing_t s_timing;
static processor_interface_t s_processor_interface;
static u32 s_code[CODE_WORDS];
static u32 s_random = 1;
static u32 s_setup;
static const jit_base_t *s_jit;
static int s_failures;

static u32 rnd(void)
{
   s_random ^= s_random << 13;
   s_random ^= s_random >> 17;
   s_random ^= s_random << 5;
   return s_random;
}

static bool chance(u32 of)
{
   return (rnd() >> 8) % of == 0;
}

/* ---- What complains */

bool common_msg_alert(bool yes_no, int style, int log_type, const char *file, int line,
      const char *format, ...)
{
   const ppc_code_op_t *op = s_jit ? s_jit->js.op : NULL;
   if (s_failures++ < 20)
      printf("jit64: %s:%d: %.60s, for %s (%08x)\n", file, line, format,
            op ? op->opinfo->opname : "no instruction", op ? (unsigned)op->inst.hex : 0);
   return true;
}

/* ---- The settings: each as the setup's number has it */

CPUInfo cpu_info;
core_config_t g_core_config;
retro_atomic_64_t common_config_version;

#define SETTINGS(X) \
   X(MAIN_ACCURATE_CPU_CACHE, 6) \
   X(MAIN_ACCURATE_FMADDS, 2) \
   X(MAIN_ACCURATE_NANS, 2) \
   X(MAIN_DEBUG_JIT_BRANCH_OFF, 20) \
   X(MAIN_DEBUG_JIT_FLOATING_POINT_OFF, 20) \
   X(MAIN_DEBUG_JIT_INTEGER_OFF, 20) \
   X(MAIN_DEBUG_JIT_LOAD_STORE_FLOATING_OFF, 20) \
   X(MAIN_DEBUG_JIT_LOAD_STORE_LBZX_OFF, 20) \
   X(MAIN_DEBUG_JIT_LOAD_STORE_LWZ_OFF, 20) \
   X(MAIN_DEBUG_JIT_LOAD_STORE_LXZ_OFF, 20) \
   X(MAIN_DEBUG_JIT_LOAD_STORE_OFF, 20) \
   X(MAIN_DEBUG_JIT_LOAD_STORE_PAIRED_OFF, 20) \
   X(MAIN_DEBUG_JIT_OFF, 40) \
   X(MAIN_DEBUG_JIT_PAIRED_OFF, 20) \
   X(MAIN_DEBUG_JIT_REGISTER_CACHE_OFF, 20) \
   X(MAIN_DEBUG_JIT_SYSTEM_REGISTERS_OFF, 20) \
   X(MAIN_DIVIDE_BY_ZERO_EXCEPTIONS, 6) \
   X(MAIN_FASTMEM, 2) \
   X(MAIN_FASTMEM_ARENA, 2) \
   X(MAIN_FLOAT_EXCEPTIONS, 6) \
   X(MAIN_FPRF, 2) \
   X(MAIN_JIT_FOLLOW_BRANCH, 2) \
   X(MAIN_LOW_DCBZ_HACK, 2) \
   X(MAIN_PAGE_TABLE_FASTMEM, 2) \
   X(SESSION_USE_FMA, 2)

#define DEFINE_SETTING(name, of) config_bool_t name;
SETTINGS(DEFINE_SETTING)
config_bool_t MAIN_LARGE_ENTRY_POINTS_MAP;
config_string_t MAIN_PERF_MAP_DIR;

bool config_reread_bool(config_bool_t *setting)
{
   u32 number = 0;
   u32 mixed;
#define CHECK_SETTING(name, of) \
   number++; \
   if (setting == &name) \
   { \
      mixed = (s_setup * 31 + number) * 2654435761u; \
      return (mixed >> 12) % (of) == 0; \
   }
   SETTINGS(CHECK_SETTING)
   return false;
}

char *config_get_string(const config_string_t *setting)
{
   return NULL;
}

static bool feature(u32 number)
{
   return (((s_setup * 37 + number) * 2654435761u) >> 15) % 3 != 0;
}

static void set_cpu_features(void)
{
   memset(&cpu_info, 0, sizeof(cpu_info));
#ifdef _M_ARM_64
   cpu_info.bAFP    = feature(1);
#else
   cpu_info.bSSSE3  = feature(1);
   cpu_info.bSSE4_1 = cpu_info.bSSSE3 && feature(2);
   cpu_info.bAVX    = cpu_info.bSSE4_1 && feature(3);
   cpu_info.bFMA    = cpu_info.bAVX && feature(4);
   cpu_info.bBMI1   = cpu_info.bAVX && feature(5);
   cpu_info.bBMI2   = cpu_info.bBMI1 && feature(6);
   cpu_info.bMOVBE  = feature(7);
   cpu_info.bLZCNT  = feature(8);
   cpu_info.bAtom   = !feature(9);
   cpu_info.bBMI2FastParallelBitOps = cpu_info.bBMI2;
#endif
}

/* ---- The memory: the made-up program again and again, and addresses of each kind */

static u32 word_at(u32 address)
{
   return s_code[(address >> 2) % CODE_WORDS];
}

mmu_read_instruction_t mmu_try_read_instruction(mmu_t *mmu, u32 address)
{
   mmu_read_instruction_t result;
   result.valid            = true;
   result.from_bat         = true;
   result.hex              = word_at(address);
   result.physical_address = address % sizeof(s_code);
   return result;
}

bool mmu_peek_instruction(mmu_t *mmu, u32 address, u32 *hex, u32 *in_memory)
{
   *hex = word_at(address);
   if (in_memory)
      *in_memory = *hex;
   return true;
}

mmu_translation_t mmu_jit_cache_translate_address(mmu_t *mmu, u32 address, bool is_fetch)
{
   mmu_translation_t result;
   memset(&result, 0, sizeof(result));
   result.valid   = true;
   result.address = address;
   return result;
}

bool mmu_is_code_in_bat(const mmu_t *mmu, u32 address) { return true; }
bool mmu_is_code_page(mmu_t *mmu, u32 address, u32 physical_address) { return true; }

bool mmu_host_is_instruction_ram_address(u32 address)
{
   return true;
}

bool mmu_is_optimizable_ram_address(const mmu_t *mmu, u32 address, u32 access_size)
{
   return ((address >> 12) & 3) > 1;
}

u32 mmu_is_optimizable_mmio_access(const mmu_t *mmu, u32 address, u32 access_size)
{
   return ((address >> 12) & 3) == 1 ? 0x0c000000 | (address & 0xfffc) : 0;
}

bool mmu_is_optimizable_gather_pipe_write(const mmu_t *mmu, u32 address)
{
   return address == 0xcc008000;
}

static u8 s_mmio_register[4];

#define MMIO_READ(bits) \
   static uint##bits##_t read_register##bits(mmio_system_t *system, uintptr_t ctx, uint32_t addr) \
   { \
      return 0; \
   } \
   const mmio_read##bits##_t *mmio_read##bits##_method(mmio_mapping_t *mmio, uint32_t addr) \
   { \
      static mmio_read##bits##_t method; \
      method.fn    = read_register##bits; \
      method.ctx   = addr; \
      method.ptr   = (const uint##bits##_t *)(const void *)s_mmio_register; \
      method.mask  = (addr & 16) ? 0xffffffff : 15; \
      method.value = (uint##bits##_t)(addr * 7); \
      method.kind  = (uint8_t)(MMIO_HANDLER_CONSTANT + ((addr >> 2) & 3)); \
      return &method; \
   }
MMIO_READ(8)
MMIO_READ(16)
MMIO_READ(32)

#ifdef _M_ARM_64
#define MMIO_WRITE(bits) \
   static void write_register##bits( \
         mmio_system_t *system, uintptr_t ctx, uint32_t addr, uint##bits##_t value) \
   { \
   } \
   const mmio_write##bits##_t *mmio_write##bits##_method(mmio_mapping_t *mmio, uint32_t addr) \
   { \
      static mmio_write##bits##_t method; \
      method.fn   = write_register##bits; \
      method.ctx  = addr; \
      method.ptr  = (uint##bits##_t *)(void *)s_mmio_register; \
      method.mask = (addr & 16) ? 0xffffffff : 15; \
      method.kind = (uint8_t)(MMIO_HANDLER_DIRECT + ((addr >> 2) % 3)); \
      return &method; \
   }
MMIO_WRITE(8)
MMIO_WRITE(16)
MMIO_WRITE(32)

UNUSED(common_jit_page_write_enable_execute_disable, (void *ptr))
UNUSED(common_jit_page_write_disable_execute_enable, (void *ptr))

bool core_is_cpu_thread(void)
{
   return true;
}
#endif

/* The code of a JIT: plain memory, as it never runs */
void *common_allocate_executable_memory(size_t size)
{
   return malloc(size);
}

bool common_free_memory_pages(void *ptr, size_t size)
{
   free(ptr);
   return true;
}

void *common_allocate_memory_pages(size_t size)
{
   return calloc(1, size);
}

#ifdef _WIN32
UNUSED(lazy_region_make_block_writable, (lazy_region_t *region, size_t index))
#endif

/* ---- The rest of the core, called by the blocks if they ran, or of no use to these */

#define READER(name) NOTHING(u32, name, (mmu_t *mmu, u32 address))
#define WRITER(name) UNUSED(name, (mmu_t *mmu, u32 value, u32 address))
READER(mmu_read_u8)
READER(mmu_read_u16)
READER(mmu_read_u32)
READER(mmu_read_opcode)
NOTHING(u64, mmu_read_u64, (mmu_t *mmu, u32 address))
NOTHING(u32, mmu_host_read_u32, (u32 address))
WRITER(mmu_write_u8)
WRITER(mmu_write_u16)
WRITER(mmu_write_u32)
WRITER(mmu_write_u16_swap)
WRITER(mmu_write_string_u8)
WRITER(mmu_write_string_u16)
WRITER(mmu_write_string_u32)
UNUSED(mmu_write_string, (mmu_t *mmu, u32 data, u32 address, u32 size))
WRITER(mmu_write_u32_swap)
UNUSED(mmu_write_u64, (mmu_t *mmu, u64 value, u32 address))
UNUSED(mmu_write_u64_swap, (mmu_t *mmu, u64 value, u32 address))
UNUSED(mmu_clear_dcache_line, (mmu_t *mmu, u32 address))
UNUSED(mmu_store_dcache_line, (mmu_t *mmu, u32 address))
UNUSED(mmu_flush_dcache_line, (mmu_t *mmu, u32 address))
UNUSED(mmu_invalidate_dcache_line, (mmu_t *mmu, u32 address))
UNUSED(mmu_invalidate_tlb_entry, (mmu_t *mmu, u32 address))
UNUSED(mmu_dbat_updated, (mmu_t *mmu, bool flush))
UNUSED(mmu_ibat_updated, (mmu_t *mmu, bool flush))
UNUSED(mmu_sdr_updated, (mmu_t *mmu))
UNUSED(mmu_sr_updated, (mmu_t *mmu))
UNUSED(mmu_page_table_updated, (mmu_t *mmu))
UNUSED(mmu_dma_lc_to_memory, (mmu_t *mmu, u32 mem, u32 cache, u32 blocks))
UNUSED(mmu_dma_memory_to_lc, (mmu_t *mmu, u32 cache, u32 mem, u32 blocks))
NOTHING(bool, mmu_map_page_for_fastmem_fault,
   (mmu_t *mmu, u32 address, bool is_write, bool *missing))

UNUSED(jiti_invalidate_icache_line, (jit_interface_t *jiti, u32 address))
UNUSED(jiti_invalidate_icache_lines, (jit_interface_t *jiti, u32 address, u32 count))
UNUSED(jiti_compile_exception_check, (jit_interface_t *jiti, enum jiti_exception_type type))
UNUSED(jiti_update_membase, (jit_interface_t *jiti))

UNUSED(ppc_invalidate_instruction, (power_pc_t *ppc, u32 address))
UNUSED(ppc_invalidate_instruction_lines, (power_pc_t *ppc, u32 address, u32 count))
UNUSED(ppc_invalidate_instructions, (power_pc_t *ppc))
UNUSED(ppc_check_exceptions, (power_pc_t *ppc))
UNUSED(ppc_check_external_exceptions, (power_pc_t *ppc))
UNUSED(ppc_msr_updated, (power_pc_t *ppc))
UNUSED(ppc_mmcr_updated, (ppc_state_t *state))
UNUSED(ppc_rounding_mode_updated, (const ppc_state_t *state))
UNUSED(ppc_set_cr, (ppc_state_t *state, u32 cr))
UNUSED(ppc_update_fprf_double, (ppc_state_t *state, double value))
UNUSED(ppc_update_fprf_single, (ppc_state_t *state, float value))
UNUSED(ppc_update_performance_monitor, (u32 cycles, u32 num_load_stores, u32 num_fp_inst,
      ppc_state_t *state))
UNUSED(ppc_write_full_time_base_value, (power_pc_t *ppc, u64 value))
NOTHING(u32, ppc_cr, (const ppc_state_t *state))
NOTHING(const symbol_t *, ppc_symbols_from_addr, (const symbol_db_t *db, u32 address))
UNUSED(symbol_rename, (symbol_t *symbol, const char *name))
const u64 ppc_cr_table[16] = {0};

enum ppc_core_mode ppc_mode(const power_pc_t *ppc)
{
   return PPC_CORE_MODE_JIT;
}

UNUSED(st_decrementer_set, (system_timers_t *st))
UNUSED(st_time_base_set, (system_timers_t *st))
NOTHING(u32, st_fake_decrementer, (const system_timers_t *st))
NOTHING(u64, st_fake_time_base, (const system_timers_t *st))
UNUSED(ct_advance, (core_timing_t *ct))
UNUSED(ct_global_advance, (void))
UNUSED(ct_global_idle, (void))
UNUSED(gp_fifo_reset_gather_pipe, (gp_fifo_t *gp))
UNUSED(gp_fifo_fast_check_gather_pipe, (gp_fifo_t *gp))
UNUSED(gp_fifo_update_gather_pipe, (gp_fifo_t *gp))
UNUSED(cpu_break, (cpu_manager_t *cpu))
NOTHING(size_t, cpu_config_add_callback, (void (*func)(void *user), void *user))
UNUSED(cpu_config_remove_callback, (size_t id))
UNUSED(debugger_print_callstack, (core_system_t *system, int type, int level))
UNUSED(hle_execute, (u32 hook_index))

/* A function hooked at its start here and there, or replaced */
enum hle_hook_type hle_try_replace_function(const symbol_db_t *symbols, u32 address,
      enum ppc_core_mode mode, u32 *hook_index)
{
   *hook_index = 1;
   if (s_setup % 3 || (address >> 2) % 97)
      return HLE_HOOK_NONE;
   return (address & 4) ? HLE_HOOK_START : HLE_HOOK_REPLACE;
}

UNUSED(common_log, (int level, int type, const char *file, int line, const char *format, ...))
NOTHING(bool, common_log_is_enabled, (int type, int level))
UNUSED(common_jit_register_init, (const char *perf_dir))
UNUSED(common_jit_register_shutdown, (void))
NOTHING(bool, common_jit_register_is_enabled, (void))
UNUSED(common_jit_register, (const void *start, const void *end, const char *format, ...))
NOTHING(bool, common_write_protect_memory, (void *ptr, size_t size, bool allow_execute))
NOTHING(bool, common_unwrite_protect_memory, (void *ptr, size_t size, bool allow_execute))
UNUSED(lazy_region_construct, (lazy_region_t *region))
UNUSED(lazy_region_destroy, (lazy_region_t *region))
NOTHING(void *, lazy_region_create, (lazy_region_t *region, size_t size))
UNUSED(lazy_region_clear, (lazy_region_t *region))
UNUSED(lazy_region_release, (lazy_region_t *region))
UNUSED(mem_shutdown_fastmem_arena, (memory_manager_t *mem))

bool mem_is_address_in_fastmem_area(const memory_manager_t *mem, const u8 *address)
{
   return true;
}

bool mem_init_fastmem_arena(memory_manager_t *mem)
{
   return true;
}

bool emm_is_exception_handler_supported(void)
{
   return true;
}

bool core_is_running(core_system_t *system)
{
   return true;
}

#define OTHER_CORE(name, type) \
   UNUSED(name##_init, (type *core)) \
   UNUSED(name##_shutdown, (type *core)) \
   UNUSED(name##_clear_cache, (type *core)) \
   UNUSED(name##_run, (type *core)) \
   UNUSED(name##_single_step, (type *core))
OTHER_CORE(cached_interp, jit_base_t)
OTHER_CORE(fifop_core, fifo_player_t)
UNUSED(cached_interp_compile, (jit_base_t *jit, u32 em_address))
UNUSED(cached_interp_write_destroyed, (const jit_block_t *block))

NOTHING(core_system_t *, core_system_instance, (void))
NOTHING(struct gp_fifo *, core_system_gp_fifo, (core_system_t *system))
NOTHING(struct jit_interface *, core_system_jit_interface, (core_system_t *system))
NOTHING(struct system_timers *, core_system_timers, (core_system_t *system))
NOTHING(bool, core_system_is_dual_core, (const core_system_t *system))
NOTHING(bool, core_system_is_pause_on_panic, (const core_system_t *system))

struct memory_manager *core_system_memory(core_system_t *system)
{
   return &s_memory;
}

struct mmu *core_system_mmu(core_system_t *system)
{
   return &s_mmu;
}

struct cpu_manager *core_system_cpu(core_system_t *system)
{
   return &s_cpu;
}

struct core_timing *core_system_timing(core_system_t *system)
{
   return &s_timing;
}

struct processor_interface *core_system_processor_interface(core_system_t *system)
{
   return &s_processor_interface;
}

struct power_pc *core_system_ppc(core_system_t *system)
{
   return &s_ppc;
}

struct interpreter *core_system_interpreter(core_system_t *system)
{
   return &s_interpreter;
}

bool core_system_is_mmu_enabled(const core_system_t *system)
{
   return s_setup % 2 != 0;
}

/* ---- The checks */

/* An instruction at random; its registers are few, so that one's is often another's */
static u32 make_instruction(void)
{
   static const u16 spr[] = {1, 8, 9, 18, 19, 22, 26, 27, 268, 269, 272, 284, 285, 528, 536, 560,
      912, 913, 919, 920, 921, 936, 952, 953, 1008, 1009, 1010, 1017};
   static const u8 secondary[] = {4, 4, 31, 31, 31, 59, 63, 63};

   for (;;)
   {
      const ppc_op_info_t *info;
      UGeckoInstruction inst;
      u32 number;

      inst.hex = rnd();
      if (chance(2))
         inst.OPCD = secondary[(rnd() >> 8) % 8];
      if (!chance(8))
      {
         inst.RD = inst.RD % 8;
         inst.RA = inst.RA % 8;
         inst.RB = inst.OPCD == 21 || inst.OPCD == 20 ? inst.RB : inst.RB % 8;
      }
      if (inst.OPCD == 31 && chance(8))
      {
         inst.SUBOP10 = chance(2) ? 339 : 467;
         number       = spr[(rnd() >> 8) % (sizeof(spr) / sizeof(spr[0]))];
         inst.SPRU    = number >> 5;
         inst.SPRL    = number & 31;
      }
      info = ppc_get_op_info(inst);
      if (info->type == PPC_OP_UNKNOWN || ((info->flags & FL_ENDBLOCK) && !chance(12)))
         continue;
      return inst.hex;
   }
}

static void make_setup(jit_base_t **jit)
{
   u32 i;

   if (*jit)
   {
      JIT(shutdown)(*jit);
      JIT(destroy)(*jit);
   }

   s_setup = rnd() >> 8;
   retro_atomic_fetch_add_64(&common_config_version, 1);
   set_cpu_features();
   g_core_config.jit_no_block_linking = chance(4);
   s_ppc.ppc_state.feature_flags      = chance(4) ? 0 : FEATURE_FLAG_MSR_DR | FEATURE_FLAG_MSR_IR;
   s_ppc.ppc_state.m_enable_dcache    = chance(8);
   for (i = 0; i < PPC_BAT_PAGE_COUNT; i++)
      s_mmu.dbat_table[i] = (i & 1) ? PPC_BAT_MAPPED_BIT | PPC_BAT_PHYSICAL_BIT : 0;

   *jit  = JIT(create)(NULL);
   s_jit = *jit;
   JIT(init)(*jit);
}

/* What a block's code is: the jumps in it stay in the same region */
static u64 hash_block(const jit_block_t *block)
{
   u64 hash = UINT64_C(1469598103934665603);
   const u8 *at;
   for (at = block->near_begin; at < block->near_end; at++)
      hash = (hash ^ *at) * UINT64_C(1099511628211);
   for (at = block->far_begin; at < block->far_end; at++)
      hash = (hash ^ *at) * UINT64_C(1099511628211);
   return hash;
}

/* The host registers in use: none, but on ARM64 those that hold guest registers still do */
static bool is_all_unlocked(jit_base_t *jit)
{
#ifdef _M_ARM_64
   jit_arm64_t *jit_arm64 = (jit_arm64_t *)jit;
   arm64_reg_cache_t *caches[2];
   u32 i, k;

   caches[0] = &jit_arm64->gpr;
   caches[1] = &jit_arm64->fpr;
   for (i = 0; i < 2; i++)
   {
      u32 guests = 0;
      for (k = 0; k < ARM64_GUEST_REGS; k++)
      {
         if (caches[i]->guest[k].in_host_reg)
            guests |= COMMON_BIT(common_arm64_decode_reg(caches[i]->guest[k].host_reg));
      }
      if (caches[i]->locked != guests)
         return false;
   }
   return true;
#else
   jit64_t *jit64 = (jit64_t *)jit;
   return rc_is_all_unlocked(&jit64->gpr) && rc_is_all_unlocked(&jit64->fpr);
#endif
}

/* All of the code cache free again. On ARM64 that writes over all 256 MiB of it: only the block
 * is given back there. */
static void forget_blocks(jit_base_t *jit)
{
#ifdef _M_ARM_64
   jit_blocks_destroy_at(&jit->blocks, 0, sizeof(s_code));
#else
   jit64_clear_cache(jit);
#endif
}

static jit_block_t *compile(jit_base_t *jit, u32 address)
{
   jit_block_t *block;

   forget_blocks(jit);
   jit->js.curBlock = NULL;
   JIT(compile)(jit, address);
   block = jit->js.curBlock;

   if (!block || block->near_end <= block->near_begin || block->far_end < block->far_begin)
   {
      printf("jit64: no code for the block at %08x\n", (unsigned)address);
      s_failures++;
      return NULL;
   }
   if (!is_all_unlocked(jit))
   {
      printf("jit64: a register is left locked by the block at %08x\n", (unsigned)address);
      s_failures++;
   }
   return block;
}

#ifdef _M_ARM_64
/* A fault at each instruction of the block: at one of a fastmem access that access becomes a call
 * of its slow path in the far code, to be run instead, and the next fault there finds none. At any
 * other instruction there is nothing to patch. */
static u32 check_faults(jit_base_t *jit, const jit_block_t *block)
{
   const uintptr_t access = (uintptr_t)s_memory.logical_base + 0x1000;
   static SContext context;
   u32 *code              = (u32 *)(void *)block->near_begin;
   const u32 num          = (u32)(block->near_end - block->near_begin) / 4;
   u32 patched            = 0;
   u32 i;

   for (i = 0; i < num; i++)
   {
      const u32 before = code[i];
      u32 start, target;

      context.CTX_PC = (uintptr_t)&code[i];
      if (!jit_arm64_handle_fault(jit, access, &context))
      {
         if (code[i] == before)
            continue;
         printf("jit64: code was changed where no access faulted\n");
         s_failures++;
         break;
      }

      start  = (u32)((uintptr_t)context.CTX_PC - (uintptr_t)code) / 4;
      target = start + (u32)(((s32)(code[start] << 6)) >> 6);
      patched++;
      if (start > i || i - start > 8 || (code[start] >> 26) != 0x25
            || (u8 *)&code[(s32)target] < block->far_begin
            || (u8 *)&code[(s32)target] >= block->far_end)
      {
         printf("jit64: the access at %u is not patched into a call of its slow path\n",
               (unsigned)i);
         s_failures++;
      }
      if (jit_arm64_handle_fault(jit, access, &context))
      {
         printf("jit64: the access at %u is patched twice\n", (unsigned)i);
         s_failures++;
      }
   }
   return patched;
}
#endif

#ifdef _M_X86_64
typedef double pair_t __attribute__((vector_size(16)));

/* A routine of the recompiler's, whose result is in RAX, or else in XMM0 as its argument is, and
 * that may write any register its caller is to save. RBP is the state's, and what is below the
 * stack pointer may be in use. The stack is as in a block. */
static u32 call_with_state(const u8 *routine, const u8 *state, pair_t *value)
{
   register pair_t xmm0 __asm__("xmm0") = *value;
   u64 result = (u64)(uintptr_t)routine;
   __asm__ volatile("push %%rbx\n\tpush %%rbp\n\tmov %%rsp, %%rbx\n\tsub $192, %%rsp\n\t"
                    "and $-16, %%rsp\n\tmov %1, %%rbp\n\tcall *%0\n\t"
                    "mov %%rbx, %%rsp\n\tpop %%rbp\n\tpop %%rbx"
         : "+a"(result), "+d"(state), "+x"(xmm0)
         : : "rcx", "rsi", "rdi", "r8", "r9", "r10", "r11", "xmm1", "xmm2", "xmm3", "xmm4",
         "xmm5", "cc", "memory");
   *value = xmm0;
   return (u32)result;
}

/* The memory of the code is not executable here: the pages that this routine is in are now */
static bool make_executable(const u8 *routine)
{
   u8 *const page = (u8 *)((uintptr_t)routine & ~(uintptr_t)0xfff);
#ifdef _WIN32
   DWORD before;
   return VirtualProtect(page, 0x2000, PAGE_EXECUTE_READWRITE, &before) != 0;
#else
   return !mprotect(page, 0x2000, PROT_READ | PROT_WRITE | PROT_EXEC);
#endif
}

/* The fields hold more than what their four flags are made of: what an instruction gave */
static void check_mfcr(const jit_base_t *jit)
{
   static const u32 halves[] = {0, 1, 0x7fffffff, 0x80000000, 0x80000001, 0xffffffff, 0x08000000,
      0x40000000, 0x48000000};
   ppc_state_t *const state = &s_ppc.ppc_state;
   u32 n, i;

   if (!make_executable(jit->routines->mfcr))
   {
      printf("jit64: mfcr cannot be run\n");
      s_failures++;
      return;
   }
   for (n = 0; n < 20000; n++)
   {
      pair_t unused = {0, 0};
      u32 expected  = 0;
      u32 cr;

      for (i = 0; i < 8; i++)
      {
         const u32 low  = chance(2) ? halves[rnd() % 9] : rnd();
         const u32 high = chance(2) ? halves[rnd() % 9] : rnd();
         state->cr[i]   = (u64)high << 32 | low;
         expected       = expected << 4 | ppc_cr_field(state, i);
      }
      cr = call_with_state(jit->routines->mfcr, (const u8 *)state + 0x80, &unused);
      if (cr == expected)
         continue;
      printf("jit64: mfcr gives %08x and not %08x\n", (unsigned)cr, (unsigned)expected);
      s_failures++;
      return;
   }
}

static double rnd_estimated(void)
{
   static const u32 exponents[] = {0, 1, 894, 895, 896, 1022, 1023, 1148, 1149, 2046, 2047};
   const u32 exponent = chance(4) ? exponents[rnd() % 11] : chance(4) ? rnd() & 0x7ff
      : 895 + rnd() % 254;
   const u32 sign     = chance(4) ? 0x80000000 : 0;
   if (chance(8))
      return ppc_bits_double((u64)(sign | exponent << 20) << 32);
   return ppc_bits_double((u64)(sign | exponent << 20 | (rnd() & 0xfffff)) << 32 | rnd());
}

/* fres, frsqrte, ps_res and ps_rsqrte: the values, and the exceptions the interpreter raises, but
 * for the NaNs' */
static void check_estimates(const jit_base_t *jit)
{
   ppc_state_t *const state = &s_ppc.ppc_state;
   const u8 *routines[4];
   u32 n, i;

   routines[0] = jit->routines->fres;
   routines[1] = jit->routines->frsqrte;
   routines[2] = jit->routines->ps_res;
   routines[3] = jit->routines->ps_rsqrte;
   for (i = 0; i < 4; i++)
   {
      if (make_executable(routines[i]))
         continue;
      printf("jit64: the estimates cannot be run\n");
      s_failures++;
      return;
   }
   for (n = 0; n < 200000; n++)
   {
      const u32 which = n & 3;
      const bool root = (which & 1) != 0;
      u32 flags       = 0;
      double input[2], expected[2], result[2];
      pair_t value;

      for (i = 0; i < 2; i++)
      {
         input[i] = rnd_estimated();
         if (i == 0 || which >= 2)
         {
            if (input[i] == 0)
               flags |= FPSCR_FX | FPSCR_ZX;
            else if (root && input[i] < 0)
               flags |= FPSCR_FX | FPSCR_VXSQRT;
         }
         expected[i] = root ? common_approximate_reciprocal_square_root(input[i])
            : common_approximate_reciprocal(input[i]);
      }
      memcpy(&value, input, sizeof(value));
      state->fpscr.Hex = 0;
      call_with_state(routines[which], (const u8 *)state + 0x80, &value);
      memcpy(result, &value, sizeof(result));
      if (     !memcmp(result, expected, which < 2 ? sizeof(result[0]) : sizeof(result))
            && state->fpscr.Hex == flags)
         continue;
      printf("jit64: %s of %g and %g gives %g and %g, not %g and %g, FPSCR %08x and not %08x\n",
            root ? "rsqrte" : "res", input[0], input[1], result[0], result[1], expected[0],
            expected[1], (unsigned)state->fpscr.Hex, (unsigned)flags);
      s_failures++;
      return;
   }
}
#endif

int main(int argc, char **argv)
{
   u32 blocks      = argc > 2 ? (u32)strtoul(argv[2], NULL, 0) : 6000;
   u32 done        = 0;
#ifdef _M_ARM_64
   u32 patched     = 0;
#endif
   jit_base_t *jit = NULL;
   u32 seen[PPC_OP_UNKNOWN];
   u32 n, i;

   if (argc > 1)
      s_random = (u32)strtoul(argv[1], NULL, 0) * 2654435761u | 1;
   memset(seen, 0, sizeof(seen));
   ppc_tables_init();

   for (n = 0; n < blocks && s_failures < 20; n++)
   {
      const u32 address = (rnd() >> 8) % CODE_WORDS * 4;
      const jit_block_t *block;
      u64 hash;

      if (n % BLOCKS_PER_SETUP == 0)
         make_setup(&jit);

      for (i = 0; i < CODE_WORDS; i++)
         s_code[i] = 0x4e800020; /* blr */
      for (i = 0; i < 40; i++)
      {
         u32 *const word = &s_code[(address / 4 + i) % CODE_WORDS];
         *word = make_instruction();
         seen[ppc_get_op_info(*(UGeckoInstruction *)word)->type]++;
      }
      for (i = 0; i < 32; i++)
         s_ppc.ppc_state.gpr[i] = chance(6) ? 0xcc008000 : rnd();
      for (i = 0; i < 8; i++)
         s_ppc.ppc_state.spr[SPR_GQR0 + i] = chance(2) ? 0 : rnd() & 0x3f073f07;
      s_ppc.ppc_state.pc = address;

      block = compile(jit, address);
      if (!block)
         continue;
      hash  = hash_block(block);
      done += jit->code_block.num_instructions;
      block = compile(jit, address);
      if (block && hash_block(block) != hash)
      {
         printf("jit64: the block at %08x compiled again is other code\n", (unsigned)address);
         s_failures++;
      }
#ifdef _M_ARM_64
      if (block && n % 8 == 0)
         patched += check_faults(jit, block);
#endif
   }

#ifdef _M_X86_64
   if (jit)
   {
      check_mfcr(jit);
      check_estimates(jit);
   }
#endif
   if (jit)
   {
      JIT(shutdown)(jit);
      JIT(destroy)(jit);
   }

   for (i = 0; i < PPC_OP_UNKNOWN; i++)
   {
      if (seen[i])
         continue;
      printf("jit64: no instruction of type %u was made up\n", (unsigned)i);
      s_failures++;
   }

#ifdef _M_ARM_64
   if (!patched)
   {
      printf("jit64: no access was patched\n");
      s_failures++;
   }
#endif

   if (s_failures)
   {
      printf("jit64: FAIL (%d)\n", s_failures);
      return 1;
   }
   printf("jit64: PASS (%u instructions compiled)\n", (unsigned)done);
   return 0;
}
