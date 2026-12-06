// Copyright 2014 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Common/Network.h"

#include <bit>
#include <string_view>
#include <vector>

#ifndef _WIN32
#include <cstdio>
#include <cstring>
#include <netinet/in.h>
#include <sys/socket.h>
#else
#include <winsock2.h>
#endif

#include "Common/BitUtils.h"
#include "Common/CommonFuncs.h"
#include "Common/Logging/Log.h"
#include "Common/Random.h"
#include "Common/StringUtil.h"
#include "Common/Swap.h"

namespace Common
{

static constexpr auto GetMaskFromNetworkPrefixLength(u32 network_prefix_length)
{
  return (network_prefix_length == 0) ?
             u32(0) :
             u32(BigEndianValue(u32(-1) >> (32 - network_prefix_length)));
}

u32 IPv4Port::GetIPAddressValue() const
{
  return std::bit_cast<Common::BigEndianValue<u32>>(ip_address);
}

u16 IPv4Port::GetPortValue() const
{
  return std::bit_cast<Common::BigEndianValue<u16>>(port);
}

bool IPv4PortRange::IsMatch(IPv4Port subject) const
{
  const u32 ip_u32 = subject.GetIPAddressValue();
  const u16 port_u16 = subject.GetPortValue();

  return ip_u32 >= first.GetIPAddressValue() && ip_u32 <= last.GetIPAddressValue() &&
         port_u16 >= first.GetPortValue() && port_u16 <= last.GetPortValue();
}

std::string IPv4PortRange::ToString() const
{
  const u32 first_ip_value = first.GetIPAddressValue();
  const u32 last_ip_value = last.GetIPAddressValue();
  const u32 different_bits = first_ip_value ^ last_ip_value;
  const u32 common_high_bits = std::countl_zero(different_bits);

  char buf[64];
  std::string ip_range = Common::IPAddressToString(first.ip_address);
  if (common_high_bits == 32)
  {
    // Identical first and last IP.
  }
  else if ((last_ip_value - first_ip_value + 1) << common_high_bits == 0)
  {
    // An exact network range can use CIDR notation.
    snprintf(buf, sizeof(buf), "/%u", common_high_bits);
    ip_range += buf;
  }
  else if (common_high_bits >= 24)
  {
    // Only the last octet is different.
    snprintf(buf, sizeof(buf), "-%u", last.ip_address.bytes[IPV4_ADDR_LEN - 1]);
    ip_range += buf;
  }
  else
  {
    // Plainly specified range.
    ip_range += '-';
    ip_range += Common::IPAddressToString(last.ip_address);
  }

  if (first.port == 0)
    return ip_range;

  if (first.port == last.port)
    snprintf(buf, sizeof(buf), ":%u", first.GetPortValue());
  else
    snprintf(buf, sizeof(buf), ":%u-%u", first.GetPortValue(), last.GetPortValue());
  ip_range += buf;
  return ip_range;
}

std::string IPAddressToString(IPAddress ip_address)
{
  char buf[16];
  snprintf(buf, sizeof(buf), "%u.%u.%u.%u", ip_address.bytes[0], ip_address.bytes[1],
           ip_address.bytes[2], ip_address.bytes[3]);
  return buf;
}

bool StringToIPv4PortRange(std::string_view subject, IPv4PortRange* result)
{
  // TODO: This could be optimized and improved a lot.

  size_t read_index = subject.find_first_of("-/:");
  if (read_index == std::string_view::npos)
    read_index = subject.size();
  auto read_pos = subject.begin() + read_index;

  std::string_view first_ip_octets[4];
  if (!SplitStringIntoArray(subject.substr(0, read_index), '.', first_ip_octets, 4))
    return false;  // Wrong number of octets.

  *result = IPv4PortRange{};

  for (u32 i = 0; i != IPV4_ADDR_LEN; ++i)
  {
    if (!TryParse(std::string(first_ip_octets[i]), &result->first.ip_address.bytes[i]))
      return false;  // Bad octet.
  }

  if (read_pos == subject.end())
  {
    // Last IP and ports not specified.
    result->last.ip_address = result->first.ip_address;
    result->first.port = 0;
    result->last.port = u16(-1);
    return true;
  }

  if (*read_pos == '-')
  {
    // Read last IP.
    ++read_pos;

    auto last_ip_end = read_pos;
    while (last_ip_end != subject.end() && *last_ip_end != ':')
      ++last_ip_end;
    const auto last_ip_octets = SplitString({read_pos, last_ip_end}, '.');

    // Copy octets from first_ip when less than 4 are specified.
    // FYI: This currently allows for syntax like: 10.0.0.1-7.255
    // I don't know if it's desirable or not to allow 2 or 3 octets on the last IP.
    const std::size_t octet_share_count = 4 - last_ip_octets.size();

    if (octet_share_count >= 4)
      return false;  // Too many octets.

    std::memcpy(result->last.ip_address.bytes, result->first.ip_address.bytes, octet_share_count);

    std::size_t i = octet_share_count;
    for (auto&& octet_str : last_ip_octets)
    {
      if (!TryParse(octet_str, &result->last.ip_address.bytes[i]))
        return false;  // Bad octet.
      ++i;
    }

    if (std::memcmp(result->first.ip_address.bytes, result->last.ip_address.bytes, IPV4_ADDR_LEN) >
        0)
      return false;  // Reversed range.

    read_pos = last_ip_end;
  }
  else if (*read_pos == '/')
  {
    // Read network prefix length.
    ++read_pos;

    u32 network_prefix_length{};
    const auto [parse_end, ec] = FromChars({read_pos, subject.end()}, network_prefix_length);

    if (ec != std::errc{} || network_prefix_length > 32)
      return false;  // Bad network prefix.

    read_pos += parse_end - std::to_address(read_pos);  // Working around MSVC iterators..

    const auto net_mask = GetMaskFromNetworkPrefixLength(network_prefix_length);
    const auto first_ip_address_u32 = std::bit_cast<u32>(result->first.ip_address) & net_mask;
    result->first.ip_address = std::bit_cast<IPAddress>(first_ip_address_u32);
    result->last.ip_address = std::bit_cast<IPAddress>(first_ip_address_u32 | ~net_mask);
  }
  else
  {
    // Last IP not specified.
    result->last.ip_address = result->first.ip_address;
  }

  if (read_pos == subject.end())
  {
    // Ports not specified.
    result->first.port = 0;
    result->last.port = u16(-1);
    return true;
  }

  if (*read_pos != ':')
    return false;  // Unexpected character.

  u16 first_port_u16{};
  {
    // Read first port.
    ++read_pos;

    const auto [parse_end, ec] = FromChars({read_pos, subject.end()}, first_port_u16);
    if (ec != std::errc{})
      return false;  // Bad first port.

    result->first.port = std::bit_cast<u16>(Common::BigEndianValue(first_port_u16));

    read_pos += parse_end - std::to_address(read_pos);  // Working around MSVC iterators..
  }

  if (read_pos == subject.end())
  {
    // Last port not specified.
    result->last.port = result->first.port;
    return true;
  }

  if (*read_pos != '-')
    return false;  // Unexpected character.

  u16 first_last_u16{};
  {
    // Read last port.
    ++read_pos;

    const auto [parse_end, ec] = FromChars({read_pos, subject.end()}, first_last_u16);
    if (ec != std::errc{} || first_last_u16 < first_port_u16)
      return false;  // Bad last port.

    result->last.port = std::bit_cast<u16>(Common::BigEndianValue(first_last_u16));

    read_pos += parse_end - std::to_address(read_pos);  // Working around MSVC iterators..
  }

  if (read_pos != subject.end())
    return false;

  return true;
}

MACAddress GenerateMacAddress(const MACConsumer type)
{
  static const u8 oui_bba[3] = {0x00, 0x09, 0xbf};
  static const u8 oui_ios[3] = {0x00, 0x17, 0xab};

  MACAddress mac{};

  switch (type)
  {
  case MACConsumer::BBA:
    std::memcpy(mac.bytes, oui_bba, sizeof(oui_bba));
    break;
  case MACConsumer::IOS:
    std::memcpy(mac.bytes, oui_ios, sizeof(oui_ios));
    break;
  }

  // Generate the 24-bit NIC-specific portion of the MAC address.
  common_random_generate(&mac.bytes[3], 3);
  return mac;
}

std::string MacAddressToString(const MACAddress& mac)
{
  char buf[18];
  snprintf(buf, sizeof(buf), "%02x:%02x:%02x:%02x:%02x:%02x", mac.bytes[0], mac.bytes[1],
           mac.bytes[2], mac.bytes[3], mac.bytes[4], mac.bytes[5]);
  return buf;
}

bool StringToMacAddress(std::string_view mac_string, MACAddress* out)
{
  if (mac_string.empty())
    return false;

  int x = 0;
  MACAddress mac{};

  for (size_t i = 0; i < mac_string.size() && x < (MAC_ADDRESS_SIZE * 2); ++i)
  {
    char c = Common::ToLower(mac_string.at(i));
    if (c >= '0' && c <= '9')
    {
      mac.bytes[x / 2] |= (c - '0') << ((x & 1) ? 0 : 4);
      ++x;
    }
    else if (c >= 'a' && c <= 'f')
    {
      mac.bytes[x / 2] |= (c - 'a' + 10) << ((x & 1) ? 0 : 4);
      ++x;
    }
  }

  // A valid 48-bit MAC address consists of 6 octets, where each
  // nibble is a character in the MAC address, making 12 characters
  // in total.
  if (x / 2 != MAC_ADDRESS_SIZE)
    return false;

  *out = mac;
  return true;
}

EthernetHeader::EthernetHeader() = default;

EthernetHeader::EthernetHeader(u16 ether_type) : ethertype(htons(ether_type))
{
}

EthernetHeader::EthernetHeader(const MACAddress& dest, const MACAddress& src, u16 ether_type)
    : destination(dest), source(src), ethertype(htons(ether_type))
{
}

u16 EthernetHeader::Size() const
{
  return static_cast<u16>(SIZE);
}

IPv4Header::IPv4Header() = default;

IPv4Header::IPv4Header(u16 data_size, u8 ip_proto, const sockaddr_in& from, const sockaddr_in& to)
{
  version_ihl = 0x45;
  total_len = htons(Size() + data_size);
  flags_fragment_offset = htons(0x4000);
  ttl = 0x40;
  protocol = ip_proto;
  std::memcpy(source_addr.bytes, &from.sin_addr, IPV4_ADDR_LEN);
  std::memcpy(destination_addr.bytes, &to.sin_addr, IPV4_ADDR_LEN);

  header_checksum = htons(ComputeNetworkChecksum(this, Size()));
}

u16 IPv4Header::Size() const
{
  return static_cast<u16>(SIZE);
}

u8 IPv4Header::DefinedSize() const
{
  return (version_ihl & 0xf) * 4;
}

TCPHeader::TCPHeader() = default;

TCPHeader::TCPHeader(const sockaddr_in& from, const sockaddr_in& to, u32 seq, const u8* data,
                     u16 length)
{
  std::memcpy(&source_port, &from.sin_port, 2);
  std::memcpy(&destination_port, &to.sin_port, 2);
  sequence_number = htonl(seq);

  // TODO: Write flags
  // Write data offset
  std::memset(&properties, 0x50, 1);

  window_size = 0xFFFF;

  // Compute the TCP checksum with its pseudo header
  const u32 source_addr = ntohl(from.sin_addr.s_addr);
  const u32 destination_addr = ntohl(to.sin_addr.s_addr);
  const u32 initial_value = (source_addr >> 16) + (source_addr & 0xFFFF) +
                            (destination_addr >> 16) + (destination_addr & 0xFFFF) + IPProto() +
                            Size() + length;
  u32 tcp_checksum = ComputeNetworkChecksum(this, Size(), initial_value);
  tcp_checksum += ComputeNetworkChecksum(data, length);
  while (tcp_checksum > 0xFFFF)
    tcp_checksum = (tcp_checksum >> 16) + (tcp_checksum & 0xFFFF);
  checksum = htons(static_cast<u16>(tcp_checksum));
}

TCPHeader::TCPHeader(const sockaddr_in& from, const sockaddr_in& to, u32 seq, u32 ack, u16 flags)
{
  source_port = from.sin_port;
  destination_port = to.sin_port;
  sequence_number = htonl(seq);
  acknowledgement_number = htonl(ack);
  properties = htons(flags);

  window_size = 0x7c;
  checksum = 0;
}

u8 TCPHeader::GetHeaderSize() const
{
  return (ntohs(properties) & 0xf000) >> 10;
}

u16 TCPHeader::Size() const
{
  return static_cast<u16>(SIZE);
}

u8 TCPHeader::IPProto() const
{
  return static_cast<u8>(IPPROTO_TCP);
}

UDPHeader::UDPHeader() = default;

UDPHeader::UDPHeader(const sockaddr_in& from, const sockaddr_in& to, u16 data_length)
{
  std::memcpy(&source_port, &from.sin_port, 2);
  std::memcpy(&destination_port, &to.sin_port, 2);
  length = htons(Size() + data_length);
}

u16 UDPHeader::Size() const
{
  return static_cast<u16>(SIZE);
}

u8 UDPHeader::IPProto() const
{
  return static_cast<u8>(IPPROTO_UDP);
}

ARPHeader::ARPHeader() = default;

ARPHeader::ARPHeader(u32 from_ip, const MACAddress& from_mac, u32 to_ip, const MACAddress& to_mac)
{
  hardware_type = htons(BBA_HARDWARE_TYPE);
  protocol_type = IPV4_HEADER_TYPE;
  hardware_size = MAC_ADDRESS_SIZE;
  protocol_size = IPV4_ADDR_LEN;
  opcode = 0x200;
  sender_ip = from_ip;
  target_ip = to_ip;
  targer_address = to_mac;
  sender_address = from_mac;
}

u16 ARPHeader::Size() const
{
  return static_cast<u16>(SIZE);
}

DHCPBody::DHCPBody() = default;

DHCPBody::DHCPBody(u32 transaction, const MACAddress& client_address, u32 new_ip, u32 serv_ip)
{
  transaction_id = transaction;
  message_type = DHCPConst::MESSAGE_REPLY;
  hardware_type = BBA_HARDWARE_TYPE;
  hardware_addr = MAC_ADDRESS_SIZE;
  client_mac = client_address;
  your_ip = new_ip;
  server_ip = serv_ip;
}

DHCPPacket::DHCPPacket() = default;

DHCPPacket::DHCPPacket(const u8* data, size_t size)
{
  if (size < DHCPBody::SIZE)
    return;
  body = Common::BitCastPtr<DHCPBody>(data);
  std::size_t offset = DHCPBody::SIZE;

  while (offset < size - 1)
  {
    const u8 fnc = data[offset];
    if (fnc == 0)
    {
      ++offset;
      continue;
    }
    if (fnc == 255)
      break;
    const u8 len = data[offset + 1];
    const u8* const opt_begin = data + offset;
    offset += 2 + len;
    if (offset > size || options_size + 2u + len > sizeof(options))
      break;
    std::memcpy(options + options_size, opt_begin, 2u + len);
    options_size += 2 + len;
  }
}

void DHCPPacket::AddOption(u8 fnc, const u8* params, size_t size)
{
  if (size > 255 || options_size + 2 + size > sizeof(options))
    return;
  options[options_size] = fnc;
  options[options_size + 1] = u8(size);
  if (size)
    std::memcpy(options + options_size + 2, params, size);
  options_size += static_cast<u16>(2 + size);
}

size_t DHCPPacket::Build(u8* out, size_t capacity) const
{
  static constexpr u8 no_option[] = {255, 0, 0, 0};
  const size_t size = DHCPBody::SIZE + options_size + sizeof(no_option);
  if (size > capacity)
    return 0;
  std::memcpy(out, &body, DHCPBody::SIZE);
  std::memcpy(out + DHCPBody::SIZE, options, options_size);
  std::memcpy(out + DHCPBody::SIZE + options_size, no_option, sizeof(no_option));
  return size;
}

// Compute the network checksum with a 32-bit accumulator using the
// "Normal" order, see RFC 1071 for more details.
u16 ComputeNetworkChecksum(const void* data, u16 length, u32 initial_value)
{
  u32 checksum = initial_value;
  std::size_t index = 0;
  const std::string_view data_view{static_cast<const char*>(data), length};
  for (u8 b : data_view)
  {
    const bool is_hi = index++ % 2 == 0;
    checksum += is_hi ? b << 8 : b;
  }
  while (checksum > 0xFFFF)
    checksum = (checksum >> 16) + (checksum & 0xFFFF);
  return ~static_cast<u16>(checksum);
}

// Compute the TCP checksum with its pseudo header
u16 ComputeTCPNetworkChecksum(const IPAddress& from, const IPAddress& to, const void* data,
                              u16 length, u8 protocol)
{
  const u32 source_addr = ntohl(std::bit_cast<u32>(from));
  const u32 destination_addr = ntohl(std::bit_cast<u32>(to));
  const u32 initial_value = (source_addr >> 16) + (source_addr & 0xFFFF) +
                            (destination_addr >> 16) + (destination_addr & 0xFFFF) + protocol +
                            length;
  const u32 tcp_checksum = ComputeNetworkChecksum(data, length, initial_value);
  return htons(static_cast<u16>(tcp_checksum));
}

// Appends size bytes to the frame
static inline void Append(NetworkFrame* frame, const void* bytes, size_t size)
{
  if (size)
    std::memcpy(frame->bytes + frame->size, bytes, size);
  frame->size = static_cast<u16>(frame->size + size);
}

ARPPacket::ARPPacket() = default;

u16 ARPPacket::Size() const
{
  return static_cast<u16>(SIZE);
}

ARPPacket::ARPPacket(const MACAddress& destination, const MACAddress& source)
{
  eth_header.destination = destination;
  eth_header.source = source;
  eth_header.ethertype = htons(ARP_ETHERTYPE);
}

bool ARPPacket::Build(NetworkFrame* out) const
{
  out->size = 0;
  Append(out, &eth_header, sizeof(eth_header));
  Append(out, &arp_header, sizeof(arp_header));
  return true;
}

TCPPacket::TCPPacket() = default;

TCPPacket::TCPPacket(const MACAddress& destination, const MACAddress& source,
                     const sockaddr_in& from, const sockaddr_in& to, u32 seq, u32 ack, u16 flags)
    : eth_header(destination, source, IPV4_ETHERTYPE),
      ip_header(Common::TCPHeader::SIZE, IPPROTO_TCP, from, to),
      tcp_header(from, to, seq, ack, flags)
{
}

bool TCPPacket::Build(NetworkFrame* out) const
{
  if (Size() > sizeof(out->bytes))
    return false;

  // Copy data
  out->size = 0;
  Append(out, &eth_header, sizeof(eth_header));
  u8* const ip_ptr = out->bytes + out->size;
  Append(out, &ip_header, sizeof(ip_header));
  Append(out, ipv4_options, ipv4_options_size);
  u8* const tcp_ptr = out->bytes + out->size;
  Append(out, &tcp_header, sizeof(tcp_header));
  Append(out, tcp_options, tcp_options_size);
  Append(out, data, data_size);

  // Adjust size and checksum fields
  const u16 tcp_length = static_cast<u16>(TCPHeader::SIZE + tcp_options_size + data_size);
  const u16 tcp_properties = (ntohs(tcp_header.properties) & 0xfff) |
                             (static_cast<u16>((tcp_options_size + TCPHeader::SIZE) & 0x3c) << 10);
  Common::BitCastPtr<u16>(tcp_ptr + offsetof(TCPHeader, properties)) = htons(tcp_properties);

  const u16 ip_header_size = static_cast<u16>(IPv4Header::SIZE + ipv4_options_size);
  const u16 ip_total_len = ip_header_size + tcp_length;
  Common::BitCastPtr<u16>(ip_ptr + offsetof(IPv4Header, total_len)) = htons(ip_total_len);

  auto ip_checksum_bitcast_ptr =
      Common::BitCastPtr<u16>(ip_ptr + offsetof(IPv4Header, header_checksum));
  ip_checksum_bitcast_ptr = u16(0);
  ip_checksum_bitcast_ptr = htons(Common::ComputeNetworkChecksum(ip_ptr, ip_header_size));

  auto checksum_bitcast_ptr = Common::BitCastPtr<u16>(tcp_ptr + offsetof(TCPHeader, checksum));
  checksum_bitcast_ptr = u16(0);
  checksum_bitcast_ptr = ComputeTCPNetworkChecksum(
      ip_header.source_addr, ip_header.destination_addr, tcp_ptr, tcp_length, IPPROTO_TCP);

  return true;
}

u16 TCPPacket::Size() const
{
  return static_cast<u16>(MIN_SIZE + data_size + ipv4_options_size + tcp_options_size);
}

void TCPPacket::SetTCPOptions(const u8* bytes, size_t size)
{
  if (size > sizeof(tcp_options))
    size = sizeof(tcp_options);
  std::memcpy(tcp_options, bytes, size);
  tcp_options_size = static_cast<u8>(size);
}

UDPPacket::UDPPacket() = default;

UDPPacket::UDPPacket(const MACAddress& destination, const MACAddress& source,
                     const sockaddr_in& from, const sockaddr_in& to, const u8* payload,
                     u16 payload_size)
    : eth_header(destination, source, IPV4_ETHERTYPE),
      ip_header(static_cast<u16>(payload_size + Common::UDPHeader::SIZE), IPPROTO_UDP, from, to),
      udp_header(from, to, payload_size), data(payload), data_size(payload_size)
{
}

bool UDPPacket::Build(NetworkFrame* out) const
{
  if (Size() > sizeof(out->bytes))
    return false;

  // Copy data
  out->size = 0;
  Append(out, &eth_header, sizeof(eth_header));
  u8* const ip_ptr = out->bytes + out->size;
  Append(out, &ip_header, sizeof(ip_header));
  Append(out, ipv4_options, ipv4_options_size);
  u8* const udp_ptr = out->bytes + out->size;
  Append(out, &udp_header, sizeof(udp_header));
  Append(out, data, data_size);

  // Adjust size and checksum fields
  const u16 udp_length = static_cast<u16>(UDPHeader::SIZE + data_size);
  Common::BitCastPtr<u16>(udp_ptr + offsetof(UDPHeader, length)) = htons(udp_length);

  const u16 ip_header_size = static_cast<u16>(IPv4Header::SIZE + ipv4_options_size);
  const u16 ip_total_len = ip_header_size + udp_length;
  Common::BitCastPtr<u16>(ip_ptr + offsetof(IPv4Header, total_len)) = htons(ip_total_len);

  auto ip_checksum_bitcast_ptr =
      Common::BitCastPtr<u16>(ip_ptr + offsetof(IPv4Header, header_checksum));
  ip_checksum_bitcast_ptr = u16(0);
  ip_checksum_bitcast_ptr = htons(Common::ComputeNetworkChecksum(ip_ptr, ip_header_size));

  auto checksum_bitcast_ptr = Common::BitCastPtr<u16>(udp_ptr + offsetof(UDPHeader, checksum));
  checksum_bitcast_ptr = u16(0);
  checksum_bitcast_ptr = ComputeTCPNetworkChecksum(
      ip_header.source_addr, ip_header.destination_addr, udp_ptr, udp_length, IPPROTO_UDP);

  return true;
}

u16 UDPPacket::Size() const
{
  return static_cast<u16>(MIN_SIZE + data_size + ipv4_options_size);
}

PacketView::PacketView(const u8* ptr, std::size_t size) : m_ptr(ptr), m_size(size)
{
}

bool PacketView::GetEtherType(u16* ether_type) const
{
  if (m_size < EthernetHeader::SIZE)
    return false;
  const std::size_t offset = offsetof(EthernetHeader, ethertype);
  *ether_type = ntohs(Common::BitCastPtr<u16>(m_ptr + offset));
  return true;
}

bool PacketView::GetARPPacket(ARPPacket* packet) const
{
  if (m_size < ARPPacket::SIZE)
    return false;
  *packet = Common::BitCastPtr<ARPPacket>(m_ptr);
  return true;
}

bool PacketView::GetIPProto(u8* ip_proto) const
{
  if (m_size < EthernetHeader::SIZE + IPv4Header::SIZE)
    return false;
  *ip_proto = m_ptr[EthernetHeader::SIZE + offsetof(IPv4Header, protocol)];
  return true;
}

bool PacketView::GetTCPPacket(TCPPacket* packet) const
{
  if (m_size < TCPPacket::MIN_SIZE)
    return false;
  TCPPacket& result = *packet;
  result.eth_header = Common::BitCastPtr<EthernetHeader>(m_ptr);
  result.ip_header = Common::BitCastPtr<IPv4Header>(m_ptr + EthernetHeader::SIZE);
  const u16 offset = result.ip_header.DefinedSize() + EthernetHeader::SIZE;
  if (m_size < offset + TCPHeader::SIZE)
    return false;
  if (offset - EthernetHeader::SIZE - IPv4Header::SIZE > sizeof(result.ipv4_options))
    return false;
  result.ipv4_options_size = static_cast<u8>(offset - EthernetHeader::SIZE - IPv4Header::SIZE);
  std::memcpy(result.ipv4_options, m_ptr + EthernetHeader::SIZE + IPv4Header::SIZE,
              result.ipv4_options_size);
  result.tcp_header = Common::BitCastPtr<TCPHeader>(m_ptr + offset);
  const u16 data_offset = result.tcp_header.GetHeaderSize() + offset;

  const u16 total_len = ntohs(result.ip_header.total_len);
  const std::size_t end = EthernetHeader::SIZE + total_len;

  if (m_size < end || end < data_offset)
    return false;

  if (data_offset < offset + TCPHeader::SIZE ||
      data_offset - offset - TCPHeader::SIZE > sizeof(result.tcp_options))
    return false;
  result.tcp_options_size = static_cast<u8>(data_offset - offset - TCPHeader::SIZE);
  std::memcpy(result.tcp_options, m_ptr + offset + TCPHeader::SIZE, result.tcp_options_size);
  result.data = m_ptr + data_offset;
  result.data_size = static_cast<u16>(end - data_offset);

  return true;
}

bool PacketView::GetUDPPacket(UDPPacket* packet) const
{
  if (m_size < UDPPacket::MIN_SIZE)
    return false;
  UDPPacket& result = *packet;
  result.eth_header = Common::BitCastPtr<EthernetHeader>(m_ptr);
  result.ip_header = Common::BitCastPtr<IPv4Header>(m_ptr + EthernetHeader::SIZE);
  const u16 offset = result.ip_header.DefinedSize() + EthernetHeader::SIZE;
  if (m_size < offset + UDPHeader::SIZE)
    return false;
  if (offset - EthernetHeader::SIZE - IPv4Header::SIZE > sizeof(result.ipv4_options))
    return false;
  result.ipv4_options_size = static_cast<u8>(offset - EthernetHeader::SIZE - IPv4Header::SIZE);
  std::memcpy(result.ipv4_options, m_ptr + EthernetHeader::SIZE + IPv4Header::SIZE,
              result.ipv4_options_size);
  result.udp_header = Common::BitCastPtr<UDPHeader>(m_ptr + offset);
  const u16 data_offset = UDPHeader::SIZE + offset;

  const u16 total_len = ntohs(result.udp_header.length);
  const std::size_t end = offset + total_len;

  if (m_size < end || end < data_offset)
    return false;

  result.data = m_ptr + data_offset;
  result.data_size = static_cast<u16>(end - data_offset);

  return true;
}

NetworkErrorState SaveNetworkErrorState()
{
  return {
      errno,
#ifdef _WIN32
      WSAGetLastError(),
#endif
  };
}

void RestoreNetworkErrorState(const NetworkErrorState& state)
{
  errno = state.error;
#ifdef _WIN32
  WSASetLastError(state.wsa_error);
#endif
}

const char* DecodeNetworkError(s32 error_code)
{
  thread_local char buffer[1024];

#ifdef _WIN32
  FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS |
                     FORMAT_MESSAGE_MAX_WIDTH_MASK,
                 nullptr, error_code, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT), buffer,
                 sizeof(buffer), nullptr);
  return buffer;
#else
  return Common::StrErrorWrapper(error_code, buffer, sizeof(buffer));
#endif
}

const char* StrNetworkError()
{
#ifdef _WIN32
  const s32 error_code = WSAGetLastError();
#else
  const s32 error_code = errno;
#endif
  return DecodeNetworkError(error_code);
}

bool SetPlatformSocketOptions(int fd [[maybe_unused]])
{
#if defined(__APPLE__) || defined(__FreeBSD__) || defined(__NetBSD__)
  int opt_no_sigpipe = 1;
  if (setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &opt_no_sigpipe, sizeof(opt_no_sigpipe)) < 0)
  {
    ERROR_LOG(COMMON, "Failed to set SO_NOSIGPIPE on socket: %s", StrNetworkError());
    return false;
  }
#endif
  return true;
}

}  // namespace Common
