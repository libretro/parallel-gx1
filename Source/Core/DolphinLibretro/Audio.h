#pragma once

#include <libretro.h>

namespace Libretro
{
extern double g_core_refresh_rate;
namespace Audio
{
// The output rate the frontend is told, in Hz.
double GetSampleRate();
// From retro_run, once the frame has run: every field that ended goes to the frontend whole,
// straight from the buffer the emulated hardware wrote it into.
void PushFields();
// From retro_run, before the frame is over: the fields that have ended go now, unless the rate
// has changed, which PushFields tells the frontend; false then.
bool PushFieldsEarly();
}  // namespace Audio
}  // namespace Libretro
