// Copyright 2011 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/FifoPlayer/FifoPlayer.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <new>
#include <type_traits>

#include "Common/Assert.h"
#include "Common/CommonTypes.h"
#include "Common/MsgHandler.h"
#include "Core/Config/MainSettings.h"
#include "Core/Core.h"
#include "Core/CoreTiming.h"
#include "Core/FifoPlayer/FifoDataFile.h"
#include "Core/HW/CPU.h"
#include "Core/HW/GPFifo.h"
#include "Core/HW/Memmap.h"
#include "Core/HW/ProcessorInterface.h"
#include "Core/HW/SystemTimers.h"
#include "Core/HW/VideoInterface.h"
#include "Core/Host.h"
#include "Core/PowerPC/MMU.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/System.h"
#include "VideoCommon/BPMemory.h"
#include "VideoCommon/CommandProcessor.h"
#include "VideoCommon/OpcodeDecoding.h"
#include "VideoCommon/VertexLoaderBase.h"
#include "VideoCommon/VideoCommon.h"

// We need to include TextureDecoder.h for the texMem array.
// TODO: Move texMem somewhere else so this isn't an issue.
#include "VideoCommon/TextureDecoder.h"

bool AnalyzedFrameInfo::AddPart(FramePartType type, u32 start, u32 end, const CPState& cpmem)
{
  static_assert(std::is_trivially_copyable_v<FramePart>);
  if (part_count == part_capacity)
  {
    const size_t capacity = part_capacity ? part_capacity * 2 : 16;
    FramePart* const grown =
        static_cast<FramePart*>(std::realloc(parts, capacity * sizeof(FramePart)));
    if (!grown)
      return false;
    parts = grown;
    part_capacity = capacity;
  }
  FramePart& part = parts[part_count++];
  part.m_type = type;
  part.m_start = start;
  part.m_end = end;
  new (&part.m_cpmem) CPState(cpmem);
  return true;
}

/* Where a frame's commands change from state to primitive data and back, and its EFB copies:
 * the parts it is played back in */
typedef struct fifo_playback_analyzer
{
  bool start_of_primitives;
  bool end_of_primitives;
  bool efb_copy;
  bool was_primitive;
  CPState cpmem;
} fifo_playback_analyzer_t;

/* One command: its size, 0 where it is not all there */
static u32 AnalyzeCommand(fifo_playback_analyzer_t* analyzer, const u8* data, u32 available)
{
  opcode_command_t cmd;
  bool is_primitive = false, is_copy = false, is_nop = false;
  u32 size = opcode_parse(data, available, &cmd);
  if (size == 0)
    return 0;

  switch (cmd.kind)
  {
  case OPCODE_CP:
    analyzer->cpmem.LoadCPReg(cmd.sub_command, cmd.value);
    break;
  case OPCODE_BP:
    is_copy = cmd.sub_command == BPMEM_TRIGGER_EFB_COPY;
    break;
  case OPCODE_PRIMITIVE:
  {
    const u32 vertices_size =
        cmd.count * VertexLoaderBase::GetVertexSize(analyzer->cpmem.vtx_desc,
                                                    analyzer->cpmem.vtx_attr[cmd.sub_command]);
    if (available - size < vertices_size)
      return 0;
    size += vertices_size;
    is_primitive = true;
    break;
  }
  case OPCODE_NOP:
    is_nop = true;
    break;
  default:
    break;
  }

  analyzer->start_of_primitives = false;
  analyzer->end_of_primitives = false;
  analyzer->efb_copy = false;
  if (!is_nop)
  {
    if (is_primitive && !analyzer->was_primitive)
      analyzer->start_of_primitives = true;
    else if (analyzer->was_primitive && !is_primitive)
      analyzer->end_of_primitives = true;
    else if (is_copy)
      analyzer->efb_copy = true;
    analyzer->was_primitive = is_primitive;
  }
  return size;
}

/* frame_info holds one zeroed entry per frame of file */
static void AnalyzeFrames(FifoDataFile* file, AnalyzedFrameInfo* frame_info)
{
  fifo_playback_analyzer_t analyzer;
  u32 frame_no;

  analyzer.start_of_primitives = false;
  analyzer.end_of_primitives = false;
  analyzer.efb_copy = false;
  analyzer.was_primitive = false;
  new (&analyzer.cpmem) CPState(file->GetCPMem());

  for (frame_no = 0; frame_no < file->GetFrameCount(); frame_no++)
  {
    const FifoFrameInfo& frame = file->GetFrame(frame_no);
    AnalyzedFrameInfo& analyzed = frame_info[frame_no];
    u32 offset = 0;
    u32 part_start = 0;
    CPState cpmem;

    while (offset < frame.fifoDataSize)
    {
      const u32 cmd_size =
          AnalyzeCommand(&analyzer, &frame.fifoData[offset], frame.fifoDataSize - offset);

      if (analyzer.start_of_primitives)
      {
        /* the start of an object's primitive data */
        analyzed.AddPart(FramePartType::Commands, part_start, offset, analyzer.cpmem);
        part_start = offset;
        /* copied now: the end of the primitives is only seen at the first command after them,
         * which may change it */
        memcpy((void*)&cpmem, (const void*)&analyzer.cpmem, sizeof(CPState));
      }
      if (analyzer.end_of_primitives)
      {
        /* the end of an object's primitive data, and so of the object */
        analyzed.AddPart(FramePartType::PrimitiveData, part_start, offset, cpmem);
        part_start = offset;
      }

      offset += cmd_size;

      if (analyzer.efb_copy)
      {
        /* after the offset moved on, so that the command that triggers it is in */
        analyzed.AddPart(FramePartType::EFBCopy, part_start, offset, analyzer.cpmem);
        part_start = offset;
      }
    }

    /* a frame ends with an EFB copy, which brought part_start to its end */
    ASSERT(part_start == frame.fifoDataSize);
    ASSERT(offset == frame.fifoDataSize);
  }
}

bool IsPlayingBackFifologWithBrokenEFBCopies = false;

FifoPlayer::FifoPlayer(Core::System& system) : m_system(system)
{
  m_config_changed_callback_id = Config::AddConfigChangedCallback(
      [](void* user) { static_cast<FifoPlayer*>(user)->RefreshConfig(); }, this);
  RefreshConfig();
}

FifoPlayer::~FifoPlayer()
{
  Config::RemoveConfigChangedCallback(m_config_changed_callback_id);
  delete m_File;
  FreeFrameInfo();
}

void FifoPlayer::FreeFrameInfo()
{
  for (u32 i = 0; i < m_frame_info_count; i++)
    std::free(m_FrameInfo[i].parts);
  std::free(m_FrameInfo);
  m_FrameInfo = nullptr;
  m_frame_info_count = 0;
}

bool FifoPlayer::Open(const char* filename)
{
  Close();

  m_File = FifoDataFile::Load(filename, false);

  if (m_File)
  {
    FreeFrameInfo();
    const u32 frame_count = m_File->GetFrameCount();
    m_FrameInfo = static_cast<AnalyzedFrameInfo*>(
        std::calloc(frame_count ? frame_count : 1, sizeof(AnalyzedFrameInfo)));
    if (!m_FrameInfo)
    {
      delete m_File;
      m_File = nullptr;
      return false;
    }
    m_frame_info_count = frame_count;
    AnalyzeFrames(m_File, m_FrameInfo);

    m_FrameRangeEnd = m_File->GetFrameCount() - 1;
  }

  return (m_File != nullptr);
}

void FifoPlayer::Close()
{
  delete m_File;
  m_File = nullptr;

  m_FrameRangeStart = 0;
  m_FrameRangeEnd = 0;
}

bool FifoPlayer::IsPlaying() const
{
  return GetFile() != nullptr && Core::IsRunning(m_system);
}

void FifoPlayerCPUCore::Init()
{
  IsPlayingBackFifologWithBrokenEFBCopies = m_parent->m_File->HasBrokenEFBCopies();
  // Without this call, we deadlock in initialization in dual core, as the FIFO is disabled and
  // thus ClearEfb()'s call to WaitForGPUInactive() never returns
  cpu_set_stepping(&m_parent->m_system.GetCPU(), false);

  m_parent->m_CurrentFrame = m_parent->m_FrameRangeStart;
  m_parent->LoadMemory();
}

void FifoPlayerCPUCore::Shutdown()
{
  IsPlayingBackFifologWithBrokenEFBCopies = false;
}

void FifoPlayerCPUCore::SingleStep()
{
  // NOTE: AdvanceFrame() will get stuck forever in Dual Core because the FIFO
  //   is disabled by cpu_set_stepping(true) so the frame never gets displayed.
  PanicAlert("Cannot SingleStep the FIFO. Use Frame Advance instead.");
}

void FifoPlayerCPUCore::Run()
{
  cpu_manager_t* const cpu = &m_parent->m_system.GetCPU();
  while (cpu_state(cpu) == CPU_STATE_RUNNING)
  {
    switch (m_parent->AdvanceFrame())
    {
    case CPU_STATE_POWER_DOWN:
      cpu_break(cpu);
      Host_Message(HostMessageID::WMUserStop);
      break;

    case CPU_STATE_STEPPING:
      cpu_break(cpu);
      break;

    case CPU_STATE_RUNNING:
    case CPU_STATE_RUN_JOBS:
      break;
    }
  }
}

cpu_state_t FifoPlayer::AdvanceFrame()
{
  if (m_CurrentFrame > m_FrameRangeEnd)
  {
    if (!m_Loop)
      return CPU_STATE_POWER_DOWN;

    // When looping, reload the contents of all the BP/CP/CF registers.
    // This ensures that each time the first frame is played back, the state of the
    // GPU is the same for each playback loop.
    m_CurrentFrame = m_FrameRangeStart;
    LoadRegisters();
    LoadTextureMemory();
    FlushWGP();
  }

  if (m_EarlyMemoryUpdates && m_CurrentFrame == m_FrameRangeStart)
    WriteAllMemoryUpdates();

  WriteFrame(m_File->GetFrame(m_CurrentFrame), m_FrameInfo[m_CurrentFrame]);

  ++m_CurrentFrame;
  return CPU_STATE_RUNNING;
}

CPUCoreBase* FifoPlayer::GetCPUCore()
{
  if (!m_File || m_File->GetFrameCount() == 0)
    return nullptr;

  return &m_cpu_core;
}

void FifoPlayer::RefreshConfig()
{
  m_Loop = Config::Get(Config::MAIN_FIFOPLAYER_LOOP_REPLAY);
  m_EarlyMemoryUpdates = Config::Get(Config::MAIN_FIFOPLAYER_EARLY_MEMORY_UPDATES);
}

bool FifoPlayer::IsRunningWithFakeVideoInterfaceUpdates() const
{
  if (!m_File || m_File->GetFrameCount() == 0)
  {
    return false;
  }

  return m_File->ShouldGenerateFakeVIUpdates();
}

void FifoPlayer::WriteFrame(const FifoFrameInfo& frame, const AnalyzedFrameInfo& info)
{
  // Core timing information
  video_interface_t* const vi = &m_system.GetVideoInterface();
  m_CyclesPerFrame = static_cast<u64>(st_ticks_per_second(&m_system.GetSystemTimers())) *
                     vi_target_refresh_rate_denominator(vi) /
                     vi_target_refresh_rate_numerator(vi);
  m_ElapsedCycles = 0;
  m_FrameFifoSize = frame.fifoDataSize;

  u32 memory_update = 0;
  u32 object_num = 0;

  // Skip all memory updates if early memory updates are enabled, as we already wrote them
  if (m_EarlyMemoryUpdates)
  {
    memory_update = frame.numMemoryUpdates;
  }

  for (size_t p = 0; p < info.part_count; p++)
  {
    const FramePart& part = info.parts[p];
    bool show_part;

    if (part.m_type == FramePartType::PrimitiveData)
    {
      show_part = m_ObjectRangeStart <= object_num && object_num <= m_ObjectRangeEnd;
      object_num++;
    }
    else
    {
      // We always include commands and EFB copies, as commands from earlier objects still apply to
      // later ones (games generally do not reconfigure everything for each object)
      show_part = true;
    }

    if (show_part)
      WriteFramePart(part, &memory_update, frame);
  }

  FlushWGP();
  WaitForGPUInactive();
}

void FifoPlayer::WriteFramePart(const FramePart& part, u32* next_mem_update,
                                const FifoFrameInfo& frame)
{
  const u8* const data = frame.fifoData;

  u32 data_start = part.m_start;
  const u32 data_end = part.m_end;

  while (*next_mem_update < frame.numMemoryUpdates && data_start < data_end)
  {
    const MemoryUpdate& memUpdate = frame.memoryUpdates[*next_mem_update];

    if (memUpdate.fifoPosition < data_end)
    {
      if (data_start < memUpdate.fifoPosition)
      {
        WriteFifo(data, data_start, memUpdate.fifoPosition);
        data_start = memUpdate.fifoPosition;
      }

      WriteMemory(memUpdate);

      ++*next_mem_update;
    }
    else
    {
      WriteFifo(data, data_start, data_end);
      data_start = data_end;
    }
  }

  if (data_start < data_end)
    WriteFifo(data, data_start, data_end);
}

void FifoPlayer::WriteAllMemoryUpdates()
{
  ASSERT(m_File);

  for (u32 frameNum = 0; frameNum < m_File->GetFrameCount(); ++frameNum)
  {
    const FifoFrameInfo& frame = m_File->GetFrame(frameNum);
    for (u32 i = 0; i < frame.numMemoryUpdates; ++i)
      WriteMemory(frame.memoryUpdates[i]);
  }
}

void FifoPlayer::WriteMemory(const MemoryUpdate& memUpdate)
{
  auto& memory = m_system.GetMemory();
  u8* mem = nullptr;

  if (memUpdate.address & 0x10000000)
    mem = &memory.exram[memUpdate.address & memory.exram_mask];
  else
    mem = &memory.ram[memUpdate.address & memory.ram_mask];

  std::memcpy(mem, memUpdate.data, memUpdate.dataSize);
}

void FifoPlayer::WriteFifo(const u8* data, u32 start, u32 end)
{
  u32 written = start;
  u32 lastBurstEnd = end - 1;

  cpu_manager_t* const cpu = &m_system.GetCPU();
  auto& core_timing = m_system.GetCoreTiming();
  gp_fifo_t* const gpfifo = &m_system.GetGPFifo();
  auto& ppc_state = m_system.GetPPCState();

  // Write up to 256 bytes at a time
  while (written < end)
  {
    while (IsHighWatermarkSet())
    {
      if (cpu_state(cpu) != CPU_STATE_RUNNING)
        break;
      ct_idle(&core_timing);
      ct_advance(&core_timing);
    }

    u32 burstEnd = std::min(written + 255, lastBurstEnd);

    std::copy(data + written, data + burstEnd, ppc_state.gather_pipe_ptr);
    ppc_state.gather_pipe_ptr += burstEnd - written;
    written = burstEnd;

    gp_fifo_write8(gpfifo, data[written++]);

    // Advance core timing
    u32 elapsedCycles = u32(((u64)written * m_CyclesPerFrame) / m_FrameFifoSize);
    u32 cyclesUsed = elapsedCycles - m_ElapsedCycles;
    m_ElapsedCycles = elapsedCycles;

    ppc_state.downcount -= cyclesUsed;
    ct_advance(&core_timing);
  }
}

void FifoPlayer::SetupFifo()
{
  WriteCP(CP_CTRL_REGISTER, 0);   // disable read, BP, interrupts
  WriteCP(CP_CLEAR_REGISTER, 7);  // clear overflow, underflow, metrics

  const FifoFrameInfo& frame = m_File->GetFrame(m_CurrentFrame);

  // Set fifo bounds
  WriteCP(CP_FIFO_BASE_LO, frame.fifoStart);
  WriteCP(CP_FIFO_BASE_HI, frame.fifoStart >> 16);
  WriteCP(CP_FIFO_END_LO, frame.fifoEnd);
  WriteCP(CP_FIFO_END_HI, frame.fifoEnd >> 16);

  // Set watermarks, high at 75%, low at 0%
  u32 hi_watermark = (frame.fifoEnd - frame.fifoStart) * 3 / 4;
  WriteCP(CP_FIFO_HI_WATERMARK_LO, hi_watermark);
  WriteCP(CP_FIFO_HI_WATERMARK_HI, hi_watermark >> 16);
  WriteCP(CP_FIFO_LO_WATERMARK_LO, 0);
  WriteCP(CP_FIFO_LO_WATERMARK_HI, 0);

  // Set R/W pointers to fifo start
  WriteCP(CP_FIFO_RW_DISTANCE_LO, 0);
  WriteCP(CP_FIFO_RW_DISTANCE_HI, 0);
  WriteCP(CP_FIFO_WRITE_POINTER_LO, frame.fifoStart);
  WriteCP(CP_FIFO_WRITE_POINTER_HI, frame.fifoStart >> 16);
  WriteCP(CP_FIFO_READ_POINTER_LO, frame.fifoStart);
  WriteCP(CP_FIFO_READ_POINTER_HI, frame.fifoStart >> 16);

  // Set fifo bounds
  WritePI(PI_FIFO_BASE, frame.fifoStart);
  WritePI(PI_FIFO_END, frame.fifoEnd);

  // Set write pointer
  WritePI(PI_FIFO_WPTR, frame.fifoStart);
  FlushWGP();
  WritePI(PI_FIFO_WPTR, frame.fifoStart);

  WriteCP(CP_CTRL_REGISTER, 17);  // enable read & GP link
}

void FifoPlayer::ClearEfb()
{
  // Trigger a bogus EFB copy to clear the screen
  // The target address is 0, and there shouldn't be anything there,
  // but even if there is it should be loaded in by LoadTextureMemory afterwards
  X10Y10 tl = bpmem.copyTexSrcXY;
  tl.x = 0;
  tl.y = 0;
  LoadBPReg(BPMEM_EFB_TL, tl.hex);
  X10Y10 wh = bpmem.copyTexSrcWH;
  wh.x = EFB_WIDTH - 1;
  wh.y = EFB_HEIGHT - 1;
  LoadBPReg(BPMEM_EFB_WH, wh.hex);
  LoadBPReg(BPMEM_EFB_STRIDE, 0x140);
  // The clear color and Z value have already been loaded via LoadRegisters()
  LoadBPReg(BPMEM_EFB_ADDR, 0);
  UPE_Copy copy = bpmem.triggerEFBCopy;
  copy.clamp_top = false;
  copy.clamp_bottom = false;
  copy.unknown_bit = false;
  copy.target_pixel_format = static_cast<u32>(EFBCopyFormat::RGBA8) << 1;
  copy.gamma = GammaCorrection::Gamma1_0;
  copy.half_scale = false;
  copy.scale_invert = false;
  copy.clear = true;
  copy.frame_to_field = FrameToField::Progressive;
  copy.copy_to_xfb = false;
  copy.intensity_fmt = false;
  copy.auto_conv = false;
  LoadBPReg(BPMEM_TRIGGER_EFB_COPY, copy.Hex);
  // Restore existing data - this only works at the start of the fifolog.
  // In practice most fifologs probably explicitly specify the size each time, but this is still
  // probably a good idea.
  LoadBPReg(BPMEM_EFB_TL, m_File->GetBPMem()[BPMEM_EFB_TL]);
  LoadBPReg(BPMEM_EFB_WH, m_File->GetBPMem()[BPMEM_EFB_WH]);
  LoadBPReg(BPMEM_EFB_STRIDE, m_File->GetBPMem()[BPMEM_EFB_STRIDE]);
  LoadBPReg(BPMEM_EFB_ADDR, m_File->GetBPMem()[BPMEM_EFB_ADDR]);
  // Wait for the EFB copy to finish.  That way, the EFB copy (which will be performed at a later
  // time) won't clobber any memory updates.
  FlushWGP();
  WaitForGPUInactive();
}

void FifoPlayer::LoadMemory()
{
  auto& ppc_state = m_system.GetPPCState();

  UReg_MSR newMSR;
  newMSR.DR = 1;
  newMSR.IR = 1;
  ppc_state.msr.Hex = newMSR.Hex;
  ppc_state.spr[SPR_IBAT0U] = 0x80001fff;
  ppc_state.spr[SPR_IBAT0L] = 0x00000002;
  ppc_state.spr[SPR_DBAT0U] = 0x80001fff;
  ppc_state.spr[SPR_DBAT0L] = 0x00000002;
  ppc_state.spr[SPR_DBAT1U] = 0xc0001fff;
  ppc_state.spr[SPR_DBAT1L] = 0x0000002a;
  if (m_File->GetIsWii())
  {
    ppc_state.spr[SPR_IBAT4U] = 0x90001fff;
    ppc_state.spr[SPR_IBAT4L] = 0x10000002;
    ppc_state.spr[SPR_DBAT4U] = 0x90001fff;
    ppc_state.spr[SPR_DBAT4L] = 0x10000002;
    ppc_state.spr[SPR_DBAT5U] = 0xd0001fff;
    ppc_state.spr[SPR_DBAT5L] = 0x1000002a;
    HID4(ppc_state).SBE = 1;
  }

  ppc_msr_updated(m_system.GetPowerPC());

  auto& mmu = m_system.GetMMU();
  mmu_dbat_updated(&mmu, true);
  mmu_ibat_updated(&mmu, true);

  SetupFifo();
  LoadRegisters();
  ClearEfb();
  LoadTextureMemory();
  FlushWGP();
}

void FifoPlayer::LoadRegisters()
{
  const u32* regs = m_File->GetBPMem();
  for (int i = 0; i < FifoDataFile::BP_MEM_SIZE; ++i)
  {
    if (ShouldLoadBP(i))
      LoadBPReg(i, regs[i]);
  }

  regs = m_File->GetCPMem();
  LoadCPReg(MATINDEX_A, regs[MATINDEX_A]);
  LoadCPReg(MATINDEX_B, regs[MATINDEX_B]);
  LoadCPReg(VCD_LO, regs[VCD_LO]);
  LoadCPReg(VCD_HI, regs[VCD_HI]);

  for (int i = 0; i < CP_NUM_VAT_REG; ++i)
  {
    LoadCPReg(CP_VAT_REG_A + i, regs[CP_VAT_REG_A + i]);
    LoadCPReg(CP_VAT_REG_B + i, regs[CP_VAT_REG_B + i]);
    LoadCPReg(CP_VAT_REG_C + i, regs[CP_VAT_REG_C + i]);
  }

  for (int i = 0; i < CP_NUM_ARRAYS; ++i)
  {
    LoadCPReg(ARRAY_BASE + i, regs[ARRAY_BASE + i]);
    LoadCPReg(ARRAY_STRIDE + i, regs[ARRAY_STRIDE + i]);
  }

  regs = m_File->GetXFMem();
  for (int i = 0; i < FifoDataFile::XF_MEM_SIZE; i += 16)
    LoadXFMem16(i, &regs[i]);

  regs = m_File->GetXFRegs();
  for (int i = 0; i < FifoDataFile::XF_REGS_SIZE; ++i)
  {
    if (ShouldLoadXF(i))
      LoadXFReg(i, regs[i]);
  }
}

void FifoPlayer::LoadTextureMemory()
{
  static_assert(static_cast<size_t>(TMEM_SIZE) == static_cast<size_t>(FifoDataFile::TEX_MEM_SIZE),
                "TMEM_SIZE matches the size of texture memory in FifoDataFile");
  /* what the file has of it, the rest zero */
  if (m_File->GetTexMemSize())
    std::memcpy(s_tex_mem, m_File->GetTexMem(), m_File->GetTexMemSize());
  std::memset(s_tex_mem + m_File->GetTexMemSize(), 0,
              FifoDataFile::TEX_MEM_SIZE - m_File->GetTexMemSize());
}

void FifoPlayer::WriteCP(u32 address, u16 value)
{
  mmu_write_u16(&m_system.GetMMU(), value, 0xCC000000 | address);
}

void FifoPlayer::WritePI(u32 address, u32 value)
{
  mmu_write_u32(&m_system.GetMMU(), value, 0xCC003000 | address);
}

void FifoPlayer::FlushWGP()
{
  gp_fifo_t* const gpfifo = &m_system.GetGPFifo();

  // Send 31 0s through the WGP
  for (int i = 0; i < 7; ++i)
    gp_fifo_write32(gpfifo, 0);
  gp_fifo_write16(gpfifo, 0);
  gp_fifo_write8(gpfifo, 0);

  gp_fifo_reset_gather_pipe(gpfifo);
}

void FifoPlayer::WaitForGPUInactive()
{
  auto& core_timing = m_system.GetCoreTiming();
  cpu_manager_t* const cpu = &m_system.GetCPU();

  // Idle while the GPU is active, and not once the CPU is asked to stop running: a pause (a
  // savestate, say) waits for this thread while the GPU loop it would wait for is held with it.
  while (!IsIdleSet() && cpu_state(cpu) == CPU_STATE_RUNNING)
  {
    ct_idle(&core_timing);
    ct_advance(&core_timing);
  }
}

void FifoPlayer::LoadBPReg(u8 reg, u32 value)
{
  gp_fifo_t* const gpfifo = &m_system.GetGPFifo();

  gp_fifo_write8(gpfifo, 0x61);  // load BP reg

  u32 cmd = (reg << 24) & 0xff000000;
  cmd |= (value & 0x00ffffff);
  gp_fifo_write32(gpfifo, cmd);
}

void FifoPlayer::LoadCPReg(u8 reg, u32 value)
{
  gp_fifo_t* const gpfifo = &m_system.GetGPFifo();

  gp_fifo_write8(gpfifo, 0x08);  // load CP reg
  gp_fifo_write8(gpfifo, reg);
  gp_fifo_write32(gpfifo, value);
}

void FifoPlayer::LoadXFReg(u16 reg, u32 value)
{
  gp_fifo_t* const gpfifo = &m_system.GetGPFifo();

  gp_fifo_write8(gpfifo, 0x10);                      // load XF reg
  gp_fifo_write32(gpfifo, (reg & 0x0fff) | 0x1000);  // load 4 bytes into reg
  gp_fifo_write32(gpfifo, value);
}

void FifoPlayer::LoadXFMem16(u16 address, const u32* data)
{
  gp_fifo_t* const gpfifo = &m_system.GetGPFifo();

  // Loads 16 * 4 bytes in xf memory starting at address
  gp_fifo_write8(gpfifo, 0x10);                              // load XF reg
  gp_fifo_write32(gpfifo, 0x000f0000 | (address & 0xffff));  // load 16 * 4 bytes into address
  for (int i = 0; i < 16; ++i)
    gp_fifo_write32(gpfifo, data[i]);
}

bool FifoPlayer::ShouldLoadBP(u8 address)
{
  switch (address)
  {
  case BPMEM_SETDRAWDONE:
  case BPMEM_PE_TOKEN_ID:
  case BPMEM_PE_TOKEN_INT_ID:
  case BPMEM_TRIGGER_EFB_COPY:
  case BPMEM_LOADTLUT1:
  case BPMEM_PRELOAD_MODE:
  case BPMEM_PERF1:
    return false;
  default:
    return true;
  }
}

bool FifoPlayer::ShouldLoadXF(u8 reg)
{
  // Ignore unknown addresses
  u16 address = reg + 0x1000;
  return !(address == XFMEM_UNKNOWN_1007 ||
           (address >= XFMEM_UNKNOWN_GROUP_1_START && address <= XFMEM_UNKNOWN_GROUP_1_END) ||
           (address >= XFMEM_UNKNOWN_GROUP_2_START && address <= XFMEM_UNKNOWN_GROUP_2_END) ||
           (address >= XFMEM_UNKNOWN_GROUP_3_START && address <= XFMEM_UNKNOWN_GROUP_3_END));
}

bool FifoPlayer::IsIdleSet() const
{
  cp_status_reg_t status;
  status.Hex = mmu_read_u16(&m_system.GetMMU(), 0xCC000000 | CP_STATUS_REGISTER);
  return status.CommandIdle;
}

bool FifoPlayer::IsHighWatermarkSet() const
{
  cp_status_reg_t status;
  status.Hex = mmu_read_u16(&m_system.GetMMU(), 0xCC000000 | CP_STATUS_REGISTER);
  return status.OverflowHiWatermark;
}
