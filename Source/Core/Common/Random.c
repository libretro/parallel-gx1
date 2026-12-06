/* Copyright 2018 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Common/Random.h"

#include <crypto/kdf.h>

#include "Common/Logging/LogC.h"

void common_random_generate(void *buffer, size_t size)
{
   if (crypto_random_bytes((unsigned char*)buffer, size) != 0)
      common_log(COMMON_LOG_LERROR, COMMON_LOG_COMMON, __FILE__, __LINE__,
            "No random bytes could be generated");
}
