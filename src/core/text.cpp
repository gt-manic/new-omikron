#include "core/text.h"

#include <cstdint>

namespace omikron {

namespace {

// Unicode code points of CP1252 0x80..0x9F (0: undefined byte).
constexpr uint16_t kCp1252High[32] = {
    0x20AC, 0,      0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160,
    0x2039, 0x0152, 0,      0x017D, 0,      0,      0x2018, 0x2019, 0x201C, 0x201D, 0x2022,
    0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0,      0x017E, 0x0178};

void appendUtf8(std::string& out, uint32_t cp) {
  if (cp < 0x80) {
    out += static_cast<char>(cp);
  } else if (cp < 0x800) {
    out += static_cast<char>(0xC0 | (cp >> 6));
    out += static_cast<char>(0x80 | (cp & 0x3F));
  } else {
    out += static_cast<char>(0xE0 | (cp >> 12));
    out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
    out += static_cast<char>(0x80 | (cp & 0x3F));
  }
}

}  // namespace

std::string cp1252ToUtf8(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (const char ch : text) {
    const auto c = static_cast<uint8_t>(ch);
    if (c < 0x80) {
      out += ch;
    } else if (c >= 0xA0) {
      appendUtf8(out, c);  // 0xA0..0xFF: same as Latin-1
    } else {
      const uint16_t cp = kCp1252High[c - 0x80];
      appendUtf8(out, cp ? cp : 0xFFFD);
    }
  }
  return out;
}

std::string fixedFieldToUtf8(const char* field, size_t size) {
  size_t len = 0;
  while (len < size && field[len] != '\0') ++len;
  return cp1252ToUtf8(std::string_view(field, len));
}

}  // namespace omikron
