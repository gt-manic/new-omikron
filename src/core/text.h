#pragma once

#include <string>
#include <string_view>

namespace omikron {

// CP1252 (game files) to UTF-8 (engine). The five undefined bytes (0x81, 0x8D, 0x8F, 0x90, 0x9D) become U+FFFD.
std::string cp1252ToUtf8(std::string_view text);

// NUL-terminated fixed-size field to UTF-8; bytes after the first NUL are ignored.
std::string fixedFieldToUtf8(const char* field, size_t size);

}  // namespace omikron
