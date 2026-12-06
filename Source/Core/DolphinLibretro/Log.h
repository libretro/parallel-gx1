#pragma once

#include <libretro.h>
#include "Common/MsgHandler.h"

namespace Libretro
{
extern unsigned msg_interface_version;
namespace Log
{
void Init();
retro_log_level GetRetroLogLevel(Common::Log::LogLevel level);
retro_log_level GetRetroLogLevelForMsgType(int style);
void DoLogFrontEnd(retro_log_level level, const char* text, unsigned int duration);
void LogFrontEnd(Common::Log::LogLevel level, const char* text, unsigned int duration);
void LogFrontEnd(int style, const char* caption, const char* text, unsigned int duration);
}
}  // namespace Libretro
