// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <memory>
#include <string>

#include "Common/CommonTypes.h"
#include "Common/DFile.h"
#include "DiscIO/Blob.h"

namespace DiscIO
{
class PlainFileReader final : public BlobReaderOfKind<BlobReaderKind::Plain>
{
public:
  // takes file, closed where it is not open
  static PlainFileReader* Create(dfile_t* file);
  ~PlainFileReader();
  PlainFileReader(const PlainFileReader&) = delete;
  PlainFileReader& operator=(const PlainFileReader&) = delete;

  BlobType GetBlobType() const { return BlobType::PLAIN; }
  BlobReader* CopyReader() const;

  u64 GetRawSize() const { return m_size; }
  u64 GetDataSize() const { return m_size; }
  DataSizeType GetDataSizeType() const { return DataSizeType::Accurate; }

  u64 GetBlockSize() const { return 0; }
  bool HasFastRandomAccessInBlock() const { return true; }
  std::string GetCompressionMethod() const { return {}; }

  bool Read(u64 offset, u64 nbytes, u8* out_ptr);
  const u8* View(u64 offset, u64 size) const { return dfile_view(&m_file, offset, size); }
  void Prefetch(u64 offset, u64 size) const { dfile_prefetch(&m_file, offset, size); }

private:
  PlainFileReader(dfile_t* file);

  dfile_t m_file{};
  u64 m_size;
};

}  // namespace DiscIO
