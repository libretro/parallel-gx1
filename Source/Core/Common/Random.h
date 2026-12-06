/* Copyright 2018 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef COMMON_RANDOM_H
#define COMMON_RANDOM_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Fills buffer with random bytes using a cryptographically secure pseudo-random number
 * generator. */
void common_random_generate(void *buffer, size_t size);

#ifdef __cplusplus
}
#endif

#endif
