/* Copyright 2014 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/DSP/DSPCaptureLogger.h"

#include <string.h>

/* The packets stored in PCAP capture files, packed, each field as the host has it.
 *
 * IFX access: magic (IFX_ACCESS_PACKET_MAGIC), is_read (0 for writes, 1 for reads), u16
 * address, u16 value.
 *
 * DMA: magic (DMA_PACKET_MAGIC), u16 value of the DMA control register, u32 address in the GC
 * RAM, u16 address in the DSP RAM, u16 length in bytes; followed by the bytes of the DMA. */

#define IFX_ACCESS_PACKET_MAGIC 0
#define DMA_PACKET_MAGIC 1

#define IFX_ACCESS_PACKET_SIZE 6
#define DMA_PACKET_SIZE 11

void dsp_capture_ifx_access(common_pcap_t *pcap, bool read, uint16_t address, uint16_t value)
{
   uint8_t pkt[IFX_ACCESS_PACKET_SIZE];
   pkt[0] = IFX_ACCESS_PACKET_MAGIC;
   pkt[1] = read ? 1 : 0;
   memcpy(&pkt[2], &address, 2);
   memcpy(&pkt[4], &value, 2);
   common_pcap_add_packet(pcap, pkt, sizeof(pkt), NULL, 0);
}

void dsp_capture_dma(common_pcap_t *pcap, uint16_t control, uint32_t gc_address,
      uint16_t dsp_address, uint16_t length, const uint8_t *data)
{
   uint8_t pkt[DMA_PACKET_SIZE];
   pkt[0] = DMA_PACKET_MAGIC;
   memcpy(&pkt[1], &control, 2);
   memcpy(&pkt[3], &gc_address, 4);
   memcpy(&pkt[7], &dsp_address, 2);
   memcpy(&pkt[9], &length, 2);
   common_pcap_add_packet(pcap, pkt, sizeof(pkt), data, length);
}
