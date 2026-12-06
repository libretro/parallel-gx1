#include "Common/WindowsRegistry.h"

#include <windows.h>

bool common_registry_read_u64(uint64_t *value, const char *subkey, const char *name)
{
   DWORD value_len = sizeof(*value);
   return RegGetValueA(HKEY_LOCAL_MACHINE, subkey, name, RRF_RT_REG_QWORD, NULL, value,
                &value_len) == ERROR_SUCCESS;
}

bool common_registry_read_string(char *value, size_t size, const char *subkey, const char *name)
{
   DWORD value_len = (DWORD)size;
   if (!size)
      return false;
   if (RegGetValueA(HKEY_LOCAL_MACHINE, subkey, name, RRF_RT_REG_SZ | RRF_NOEXPAND, NULL, value,
             &value_len) != ERROR_SUCCESS)
   {
      value[0] = '\0';
      return false;
   }
   /* RegGetValueA ends the string; nothing past its first terminator is kept */
   value[size - 1] = '\0';
   return true;
}
