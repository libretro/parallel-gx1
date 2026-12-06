/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Common/Version.h"

#include "Common/scmrev.h"

#define EMULATOR_NAME "Dolphin"

#ifdef _DEBUG
#define BUILD_TYPE_STR "Debug "
#elif defined DEBUGFAST
#define BUILD_TYPE_STR "DebugFast "
#else
#define BUILD_TYPE_STR ""
#endif

/* Note this macro can be empty if the master branch does not exist. */
#if 1 - SCM_COMMITS_AHEAD_MASTER - 1 != 0
#define BRANCH_STR "[" SCM_BRANCH_STR "] "
#else
#define BRANCH_STR ""
#endif

#ifdef __INTEL_COMPILER
#define COMPILER_STR "-ICC"
#else
#define COMPILER_STR ""
#endif

const char *common_scm_desc_str(void)
{
   return SCM_DESC_STR;
}

const char *common_scm_rev_str(void)
{
   return EMULATOR_NAME " " BRANCH_STR BUILD_TYPE_STR SCM_DESC_STR COMPILER_STR;
}

const char *common_scm_rev_git_str(void)
{
   return SCM_REV_STR;
}
