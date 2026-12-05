// Copyright 2022 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <queues/retro_deque.h>
#include "Common/CommonTypes.h"
#include "Core/IOS/USB/Common.h"

// The maximum possible characters the portal can handle.
// The status array is 32 bits and every character takes 2 bits.
// 32/2 = 16
constexpr u8 MAX_SKYLANDERS = 16;

namespace IOS::HLE::USB
{
// A response the portal owes the next interrupt transfer
struct SkylanderQuery
{
  u8 bytes[64];
};
RETRO_DEQUE_DEFINE(skylander_queries, SkylanderQuery);

class SkylanderUSB final : public Device
{
public:
  SkylanderUSB();
  ~SkylanderUSB() override;
  DeviceDescriptor GetDeviceDescriptor() const override;
  size_t GetConfigurations(ConfigDescriptor* out, size_t max) const override;
  size_t GetInterfaces(u8 config, InterfaceDescriptor* out, size_t max) const override;
  size_t GetEndpoints(u8 config, u8 iface, u8 alt, EndpointDescriptor* out,
                      size_t max) const override;
  bool Attach() override;
  bool AttachAndChangeInterface(u8 iface) override;
  int CancelTransfer(u8 endpoint) override;
  int ChangeInterface(u8 iface) override;
  int GetNumberOfAltSettings(u8 iface) override;
  int SetAltSetting(u8 alt_setting) override;
  int SubmitTransfer(CtrlMessage* message) override;
  int SubmitTransfer(BulkMessage* message) override;
  int SubmitTransfer(IntrMessage* message) override;
  int SubmitTransfer(IsoMessage* message) override;
  // data: 64 bytes
  void ScheduleTransfer(TransferCommand* command, const u8* data, s32 expected_count,
                        u64 expected_time_us);

private:
  // What each SubmitTransfer does with its message, which it frees afterwards
  int HandleTransfer(CtrlMessage* cmd);
  int HandleTransfer(BulkMessage* cmd);
  int HandleTransfer(IntrMessage* cmd);
  int HandleTransfer(IsoMessage* cmd);
  u16 m_vid = 0;
  u16 m_pid = 0;
  u8 m_active_interface = 0;
  bool m_device_attached = false;
  DeviceDescriptor m_device_descriptor;
  // made with the portal: answering a query allocates nothing
  skylander_queries_t m_queries;
};

class SkylanderPortal final
{
public:
  SkylanderPortal() = default;
  SkylanderPortal(const SkylanderPortal&) = delete;
  SkylanderPortal& operator=(const SkylanderPortal&) = delete;

  SkylanderQuery GetStatus();
  void QueryBlock(u8 sky_num, u8 block, u8* reply_buf);
  void WriteBlock(u8 sky_num, u8 block, u8* reply_buf);

private:
  static bool IsSkylanderNumberValid(u8 sky_num);
  static bool IsBlockNumberValid(u8 block);

  u8 m_interrupt_counter = 0;
};

}  // namespace IOS::HLE::USB
