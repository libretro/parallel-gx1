/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_CORE_H
#define CORE_CORE_H

#include <boolean.h>
#include <retro_common_api.h>

#include "Core/SystemC.h"

RETRO_BEGIN_DECLS

/* The run of the emulated console, as the frontend's thread has it: started, a field at a time,
 * and ended. What the emulator itself calls is in SystemC.h. */

typedef enum core_state
{
   CORE_STATE_UNINITIALIZED = 0,
   CORE_STATE_PAUSED,
   CORE_STATE_RUNNING,
   CORE_STATE_STOPPING,
   CORE_STATE_STARTING
} core_state_t;

core_state_t core_get_state(core_system_t *system);

/* Boots what core_init was given and runs it: in dual core on a thread of its own, false when that
 * cannot be made; in single core here, returning once it has booted. A boot that failed leaves the
 * state uninitialized. */
bool core_start(core_system_t *system);
/* Asks the emulation to end, where there is one */
void core_stop(core_system_t *system);
/* Waits until it has, and takes down what is left of it, also where it never began */
void core_shutdown(core_system_t *system);
/* Single core: the host's faults go to the frontend's handler again */
void core_release_fault_handler(void);
/* What core_init was given, where nothing took it */
void core_free_boot(void);

/* The caller is the CPU thread from here on, or not */
void core_declare_cpu_thread(bool is_cpu_thread);

/* The frame gate (dual core; Core.c): retro_run lets the CPU thread run the next field; whether
 * one is granted and has not ended */
void core_run_field(core_system_t *system);
/* Where the sound is in the field, which other states do without: for one that is gone back to in
 * play. A state that has none of it is loaded with core_restart_field_audio. */
struct pointer_wrap;
void core_field_audio_do_state(struct pointer_wrap *p);
void core_restart_field_audio(core_system_t *system);
bool core_is_field_in_flight(void);

RETRO_END_DECLS

#endif
