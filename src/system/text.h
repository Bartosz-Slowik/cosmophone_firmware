#pragma once

#include <stddef.h>

namespace sys::text {

/// Converts UTF-8 to the display's ASCII font: Polish letters lose their diacritics, other
/// non-ASCII characters become '?', and line breaks/tabs become spaces.
void toAscii(const char *in, char *out, size_t capacity);

}  // namespace sys::text
