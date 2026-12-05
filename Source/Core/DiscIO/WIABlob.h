// Copyright 2018 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <memory>
#include <string>

#include "Common/CommonTypes.h"
#include "Common/DFile.h"
#include "DiscIO/Blob.h"

struct rvz;
struct rvz_request;

namespace DiscIO
{
constexpr u32 WIA_MAGIC = 0x01414957;  // "WIA\x1" (byteswapped to little endian)
constexpr u32 RVZ_MAGIC = 0x015A5652;  // "RVZ\x1" (byteswapped to little endian)

// WIA and RVZ images, read through libretro-common's formats/rvz
class WIARVZFileReader final : public BlobReaderOfKind<BlobReaderKind::WIARVZ>
{
public:
  ~WIARVZFileReader();
  WIARVZFileReader(const WIARVZFileReader&) = delete;
  WIARVZFileReader& operator=(const WIARVZFileReader&) = delete;

  // takes file, closed where it is no WIA or RVZ
  static WIARVZFileReader* Create(dfile_t* file, const char* path);

  BlobType GetBlobType() const { return m_rvz ? BlobType::RVZ : BlobType::WIA; }
  BlobReader* CopyReader() const;

  u64 GetRawSize() const { return m_raw_size; }
  u64 GetDataSize() const { return m_data_size; }
  DataSizeType GetDataSizeType() const { return DataSizeType::Accurate; }

  u64 GetBlockSize() const { return m_block_size; }
  bool HasFastRandomAccessInBlock() const { return false; }
  std::string GetCompressionMethod() const;

  bool Read(u64 offset, u64 size, u8* out_ptr);
  bool SupportsReadWiiDecrypted(u64 offset, u64 size, u64 partition_data_offset) const;
  bool ReadWiiDecrypted(u64 offset, u64 size, u8* out_ptr, u64 partition_data_offset);

private:
  WIARVZFileReader(dfile_t* file, const char* path, bool rvz);
  bool Fetch(const rvz_request* req);
  bool Open();
  bool RunRead(int armed, u64 size);

  dfile_t m_file{};
  char* m_path = nullptr;  // owned
  struct rvz* m_reader = nullptr;
  bool m_rvz;
  int m_compression = 0;
  u64 m_raw_size = 0;
  u64 m_data_size = 0;
  u64 m_block_size = 0;
};

}  // namespace DiscIO
