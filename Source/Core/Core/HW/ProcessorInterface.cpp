// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/HW/ProcessorInterface.h"

#include "Common/Assert.h"
#include "Common/ChunkFile.h"
#include "Common/CommonTypes.h"
#include "Common/Logging/Log.h"
#include "Core/Core.h"
#include "Core/CoreTiming.h"
#include "Core/HW/DVD/DVDInterface.h"
#include "Core/HW/GPFifo.h"
#include "Core/HW/MMIO.h"
#include "Core/HW/SystemTimers.h"
#include "Core/IOS/IOS.h"
#include "Core/IOS/STM/STM.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/System.h"
#include "VideoCommon/AsyncRequests.h"
#include "VideoCommon/CommandProcessor.h"
#include "VideoCommon/Fifo.h"

/* revisions A and B were 0x046500B0 and 0x146500B1 */
#define FLIPPER_REV_C 0x246500B1

#define PI_FIFO_ADDRESS_MASK(system) (cp_physical_address_mask((system).IsWii()) & 0xFFFFFFE0)

static void pi_toggle_reset_button_event(Core::System& system, u64 userdata, s64 cycles_late);
static void pi_ios_notify_reset_button_event(Core::System& system, u64 userdata, s64 cycles_late);
static void pi_ios_notify_power_button_event(Core::System& system, u64 userdata, s64 cycles_late);

void pi_construct(processor_interface_t* pi, Core::System* system)
{
  pi->system = system;
  pi->interrupt_cause = 0;
  pi->interrupt_mask = 0;
  pi->fifo_cpu_base = 0;
  pi->fifo_cpu_end = 0;
  pi->fifo_cpu_write_pointer = 0;
  pi->error_cause = 0;
  pi->error_address = 0;
  pi->unknown = 0x000001FF;
  pi->flipper_bus_strength = 0x02492492;
  pi->reset_code = 0;
  pi->event_type_toggle_reset_button = NULL;
  pi->event_type_ios_notify_reset_button = NULL;
  pi->event_type_ios_notify_power_button = NULL;
}

void pi_do_state(processor_interface_t* pi, PointerWrap& p)
{
  p.Do(pi->interrupt_mask);
  p.Do(pi->interrupt_cause);
  p.Do(pi->fifo_cpu_base);
  p.Do(pi->fifo_cpu_end);
  p.Do(pi->fifo_cpu_write_pointer);
  p.Do(pi->error_cause);
  p.Do(pi->error_address);
  p.Do(pi->reset_code);
  p.Do(pi->unknown);
  p.Do(pi->flipper_bus_strength);
}

void pi_init(processor_interface_t* pi)
{
  CoreTiming::CoreTimingManager& core_timing = pi->system->GetCoreTiming();

  pi->interrupt_mask = 0;
  pi->interrupt_cause = PI_INT_CAUSE_RST_BUTTON | PI_INT_CAUSE_VI;

  pi->fifo_cpu_base = 0;
  pi->fifo_cpu_end = 0;
  pi->fifo_cpu_write_pointer = 0;

  pi->error_cause = 0;
  pi->error_address = 0;
  pi->reset_code = 0; /* cold reset */
  pi->unknown = 0x000001FF;
  pi->flipper_bus_strength = 0x02492492;

  pi->event_type_toggle_reset_button =
      core_timing.RegisterEvent("ToggleResetButton", pi_toggle_reset_button_event);
  pi->event_type_ios_notify_reset_button =
      core_timing.RegisterEvent("IOSNotifyResetButton", pi_ios_notify_reset_button_event);
  pi->event_type_ios_notify_power_button =
      core_timing.RegisterEvent("IOSNotifyPowerButton", pi_ios_notify_power_button_event);
}

/* The PPC told of an external exception set or cleared */
static void pi_update_exception(processor_interface_t* pi)
{
  PowerPC::PowerPCState& ppc_state = pi->system->GetPPCState();
  if ((pi->interrupt_cause & pi->interrupt_mask) != 0)
    ppc_state.Exceptions |= EXCEPTION_EXTERNAL_INT;
  else
    ppc_state.Exceptions &= ~EXCEPTION_EXTERNAL_INT;
}

static void pi_reset_video_buffer_on_gpu(void* data)
{
  fifo_reset_video_buffer(&Core::System::GetInstance().GetFifo());
}

static void pi_interrupt_cause_write(Core::System& system, uintptr_t ctx, u32 addr, u32 val)
{
  processor_interface_t* const pi = &system.GetProcessorInterface();
  pi->interrupt_cause &= ~val;
  pi_update_exception(pi);
}

static void pi_interrupt_mask_write(Core::System& system, uintptr_t ctx, u32 addr, u32 val)
{
  processor_interface_t* const pi = &system.GetProcessorInterface();
  pi->interrupt_mask = val;
  pi_update_exception(pi);
}

static void pi_fifo_base_write(Core::System& system, uintptr_t ctx, u32 addr, u32 val)
{
  system.GetProcessorInterface().fifo_cpu_base = val & PI_FIFO_ADDRESS_MASK(system);
}

static void pi_fifo_end_write(Core::System& system, uintptr_t ctx, u32 addr, u32 val)
{
  system.GetProcessorInterface().fifo_cpu_end = val & PI_FIFO_ADDRESS_MASK(system);
}

static void pi_fifo_write_pointer_write(Core::System& system, uintptr_t ctx, u32 addr, u32 val)
{
  system.GetProcessorInterface().fifo_cpu_write_pointer = val & PI_FIFO_ADDRESS_MASK(system);
}

/* used by GXAbortFrame */
static void pi_fifo_reset_write(Core::System& system, uintptr_t ctx, u32 addr, u32 val)
{
  INFO_LOG(PROCESSORINTERFACE, "Wrote PI_FIFO_RESET: %08x", val);
  if ((val & 1) == 0)
    return;
  /* CPU state only: reset here. Still needed now that the CP's registers are reset? */
  gp_fifo_reset_gather_pipe(&system.GetGPFifo());
  /* some of the CP's registers; may run the GPU for a slice */
  cp_reset_fifo(&system.GetCommandProcessor());
  /* The video buffer's pointers are the video thread's, so it resets them. On one core the
   * requests run where they are made, on the CPU thread. */
  async_requests_push(pi_reset_video_buffer_on_gpu, NULL, 0);
}

static u32 pi_reset_code_read(Core::System& system, uintptr_t ctx, u32 addr)
{
  const processor_interface_t* const pi = &system.GetProcessorInterface();
  DEBUG_LOG(PROCESSORINTERFACE, "Read PI_RESET_CODE: %08x", pi->reset_code);
  return pi->reset_code;
}

static void pi_reset_code_write(Core::System& system, uintptr_t ctx, u32 addr, u32 val)
{
  processor_interface_t* const pi = &system.GetProcessorInterface();
  pi->reset_code = val;
  INFO_LOG(PROCESSORINTERFACE, "Wrote PI_RESET_CODE: %08x", pi->reset_code);
  if (!system.IsWii() && (~pi->reset_code & 0x4))
    system.GetDVDInterface().ResetDrive(true);
}

void pi_register_mmio(processor_interface_t* pi, MMIO::Mapping* mmio, u32 base)
{
  u32 i;

  mmio->Register(base | PI_INTERRUPT_CAUSE, MMIO::DirectRead<u32>(&pi->interrupt_cause),
                 MMIO::ComplexWrite<u32>(pi_interrupt_cause_write));

  mmio->Register(base | PI_INTERRUPT_MASK, MMIO::DirectRead<u32>(&pi->interrupt_mask),
                 MMIO::ComplexWrite<u32>(pi_interrupt_mask_write));

  mmio->Register(base | PI_FIFO_BASE, MMIO::DirectRead<u32>(&pi->fifo_cpu_base),
                 MMIO::ComplexWrite<u32>(pi_fifo_base_write));

  mmio->Register(base | PI_FIFO_END, MMIO::DirectRead<u32>(&pi->fifo_cpu_end),
                 MMIO::ComplexWrite<u32>(pi_fifo_end_write));

  mmio->Register(base | PI_FIFO_WPTR, MMIO::DirectRead<u32>(&pi->fifo_cpu_write_pointer),
                 MMIO::ComplexWrite<u32>(pi_fifo_write_pointer_write));

  mmio->Register(base | PI_FIFO_RESET, MMIO::InvalidRead<u32>(),
                 MMIO::ComplexWrite<u32>(pi_fifo_reset_write));

  mmio->Register(base | PI_ERROR_CAUSE, MMIO::DirectRead<u32>(&pi->error_cause),
                 MMIO::DirectWrite<u32>(&pi->error_cause, 0x00000007));

  mmio->Register(base | PI_ERROR_ADDRESS, MMIO::DirectRead<u32>(&pi->error_address),
                 MMIO::InvalidWrite<u32>());

  mmio->Register(base | PI_RESET_CODE, MMIO::ComplexRead<u32>(pi_reset_code_read),
                 MMIO::ComplexWrite<u32>(pi_reset_code_write));

  mmio->Register(base | PI_UNKNOWN, MMIO::DirectRead<u32>(&pi->unknown),
                 MMIO::DirectWrite<u32>(&pi->unknown, 0x000003FF));

  mmio->Register(base | PI_FLIPPER_REV, MMIO::Constant<u32>(FLIPPER_REV_C),
                 MMIO::InvalidWrite<u32>());

  mmio->Register(base | PI_FLIPPER_BUS_STRENGTH, MMIO::DirectRead<u32>(&pi->flipper_bus_strength),
                 MMIO::DirectWrite<u32>(&pi->flipper_bus_strength, 0x07FFFFFF));

  /* 16-bit reads are the 32-bit ones' halves */
  for (i = 0; i < 0x1000; i += 4)
  {
    mmio->Register(base | i, MMIO::ReadToLarger<u16>(mmio, base | i, 16),
                   MMIO::InvalidWrite<u16>());
    mmio->Register(base | (i + 2), MMIO::ReadToLarger<u16>(mmio, base | i, 0),
                   MMIO::InvalidWrite<u16>());
  }
}

static const char* pi_interrupt_name(u32 cause_mask)
{
  switch (cause_mask)
  {
  case PI_INT_CAUSE_PI:
    return "INT_CAUSE_PI";
  case PI_INT_CAUSE_DI:
    return "INT_CAUSE_DI";
  case PI_INT_CAUSE_RSW:
    return "INT_CAUSE_RSW";
  case PI_INT_CAUSE_SI:
    return "INT_CAUSE_SI";
  case PI_INT_CAUSE_EXI:
    return "INT_CAUSE_EXI";
  case PI_INT_CAUSE_AI:
    return "INT_CAUSE_AI";
  case PI_INT_CAUSE_DSP:
    return "INT_CAUSE_DSP";
  case PI_INT_CAUSE_MEMORY:
    return "INT_CAUSE_MEMORY";
  case PI_INT_CAUSE_VI:
    return "INT_CAUSE_VI";
  case PI_INT_CAUSE_PE_TOKEN:
    return "INT_CAUSE_PE_TOKEN";
  case PI_INT_CAUSE_PE_FINISH:
    return "INT_CAUSE_PE_FINISH";
  case PI_INT_CAUSE_CP:
    return "INT_CAUSE_CP";
  case PI_INT_CAUSE_DEBUG:
    return "INT_CAUSE_DEBUG";
  case PI_INT_CAUSE_WII_IPC:
    return "INT_CAUSE_WII_IPC";
  case PI_INT_CAUSE_HSP:
    return "INT_CAUSE_HSP";
  case PI_INT_CAUSE_RST_BUTTON:
    return "INT_CAUSE_RST_BUTTON";
  default:
    return "!!! ERROR-unknown Interrupt !!!";
  }
}

void pi_set_interrupt(processor_interface_t* pi, u32 cause_mask, bool set)
{
  DEBUG_ASSERT_MSG(POWERPC, Core::IsCPUThread(), "SetInterrupt from wrong thread");

  if (set && !(pi->interrupt_cause & cause_mask))
    DEBUG_LOG(PROCESSORINTERFACE, "Setting Interrupt %s (set)", pi_interrupt_name(cause_mask));

  if (!set && (pi->interrupt_cause & cause_mask))
    DEBUG_LOG(PROCESSORINTERFACE, "Setting Interrupt %s (clear)", pi_interrupt_name(cause_mask));

  /* the hardware clears a cause in the PI once it is gone, not software */
  if (set)
    pi->interrupt_cause |= cause_mask;
  else
    pi->interrupt_cause &= ~cause_mask;
  pi_update_exception(pi);
}

static void pi_toggle_reset_button_event(Core::System& system, u64 userdata, s64 cycles_late)
{
  /* the cause bit is set while the button is up */
  pi_set_interrupt(&system.GetProcessorInterface(), PI_INT_CAUSE_RST_BUTTON, !userdata);
}

static IOS::HLE::STMEventHookDevice* pi_stm_event_hook(Core::System& system)
{
  IOS::HLE::EmulationKernel* const ios = system.GetIOS();
  if (!ios)
    return NULL;
  return static_cast<IOS::HLE::STMEventHookDevice*>(ios->GetDeviceByName("/dev/stm/eventhook"));
}

static void pi_ios_notify_reset_button_event(Core::System& system, u64 userdata, s64 cycles_late)
{
  IOS::HLE::STMEventHookDevice* const stm = pi_stm_event_hook(system);
  if (stm)
    stm->ResetButton();
}

static void pi_ios_notify_power_button_event(Core::System& system, u64 userdata, s64 cycles_late)
{
  IOS::HLE::STMEventHookDevice* const stm = pi_stm_event_hook(system);
  if (stm)
    stm->PowerButton();
}

void pi_reset_button_tap(processor_interface_t* pi)
{
  CoreTiming::CoreTimingManager* core_timing;
  if (!Core::IsRunning(*pi->system))
    return;

  core_timing = &pi->system->GetCoreTiming();
  core_timing->ScheduleEvent(0, pi->event_type_toggle_reset_button, true,
                             CoreTiming::FromThread::ANY);
  core_timing->ScheduleEvent(0, pi->event_type_ios_notify_reset_button, 0,
                             CoreTiming::FromThread::ANY);
  core_timing->ScheduleEvent(st_ticks_per_second(&pi->system->GetSystemTimers()) / 2,
                             pi->event_type_toggle_reset_button, false,
                             CoreTiming::FromThread::ANY);
}

void pi_power_button_tap(processor_interface_t* pi)
{
  if (!Core::IsRunning(*pi->system))
    return;

  pi->system->GetCoreTiming().ScheduleEvent(0, pi->event_type_ios_notify_power_button, 0,
                                            CoreTiming::FromThread::ANY);
}
