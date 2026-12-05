// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "DiscIO/FileBlob.h"

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "Common/Assert.h"
#include "Common/FileUtil.h"
#include "Common/MsgHandler.h"

namespace DiscIO
{
PlainFileReader::PlainFileReader(dfile_t* file)
{
  dfile_move(&m_file, file);
  m_size = dfile_size(&m_file);
}

PlainFileReader* PlainFileReader::Create(dfile_t* file)
{
  if (file->file)
    return new PlainFileReader(file);

  dfile_close(file);
  return nullptr;
}

PlainFileReader::~PlainFileReader()
{
  dfile_close(&m_file);
}

BlobReader* PlainFileReader::CopyReader() const
{
  dfile_t copy{};
  dfile_duplicate(&copy, &m_file);
  return Create(&copy);
}

bool PlainFileReader::Read(u64 offset, u64 nbytes, u8* out_ptr)
{
  return dfile_read_at(&m_file, offset, out_ptr, nbytes);
}

}  // namespace DiscIO
