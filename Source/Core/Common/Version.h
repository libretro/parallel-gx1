/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef COMMON_VERSION_H
#define COMMON_VERSION_H

#ifdef __cplusplus
extern "C" {
#endif

/* The revision the core was built from, as strings that live as long as the program */

/* git describe's output */
const char *common_scm_desc_str(void);
/* The emulator's name, the build type and branch where they say something, then the description */
const char *common_scm_rev_str(void);
/* The commit's full hash */
const char *common_scm_rev_git_str(void);

#ifdef __cplusplus
}
#endif

#endif
