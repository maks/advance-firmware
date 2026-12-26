#include "tinyxml2adapter.h"
#include "System/Console/Trace.h"
#include "System/FileSystem/I_File.h"
#include <stdio.h>
#include <string.h>

namespace {

int WriteFormatted(I_File *file, const char *format, va_list args) {
  if (file == nullptr || format == nullptr) {
    return -1;
  }

  char buffer[256];
  va_list copy;
  va_copy(copy, args);
  const int32_t length =
      static_cast<int32_t>(vsnprintf(buffer, sizeof(buffer), format, copy));
  va_end(copy);
  if (length < 0 || static_cast<size_t>(length) >= sizeof(buffer)) {
    return -1;
  }

  const int32_t written = file->Write(buffer, 1, length);
  return written == length ? length : -1;
}

} // namespace

int tinyxml2_vfprintf(I_File *file, const char *format, va_list args) {
  return WriteFormatted(file, format, args);
}

int fprintf(I_File *file, const char *format, ...) {
  va_list args;
  va_start(args, format);
  const int result = tinyxml2_vfprintf(file, format, args);
  va_end(args);
  return result;
}
