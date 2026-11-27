#include <doctest/doctest.h>

#include <cstdint>
#include <vector>

#include "formats/lzss.h"

using omikron::formats::decompressLzss;

namespace {

// Builds an LZSS stream: initial literal, then tokens (flags read most significant bit first,
// one flag byte every 8 tokens).
class Stream {
 public:
  explicit Stream(uint8_t first) { bytes_.push_back(first); }

  Stream& literal(uint8_t b) {
    startToken(false);
    bytes_.push_back(b);
    return *this;
  }
  Stream& literals(size_t n, uint8_t start = 0) {
    for (size_t k = 0; k < n; ++k) literal(static_cast<uint8_t>(start + k));
    return *this;
  }
  // Reference: `code` = (val << 2) | type, followed by the offset bytes.
  Stream& ref(uint8_t code, std::initializer_list<uint8_t> operands = {}) {
    startToken(true);
    bytes_.push_back(code);
    for (uint8_t o : operands) bytes_.push_back(o);
    return *this;
  }
  const std::vector<uint8_t>& bytes() const { return bytes_; }

 private:
  void startToken(bool isRef) {
    if (tokens_ % 8 == 0) {
      flagsPos_ = bytes_.size();
      bytes_.push_back(0);
    }
    if (isRef) bytes_[flagsPos_] |= static_cast<uint8_t>(0x80 >> (tokens_ % 8));
    ++tokens_;
  }

  std::vector<uint8_t> bytes_;
  size_t tokens_ = 0;
  size_t flagsPos_ = 0;
};

std::vector<uint8_t> decode(const std::vector<uint8_t>& src, size_t capacity) {
  std::vector<uint8_t> dst(capacity);
  const auto n = decompressLzss(src, dst);
  REQUIRE_MESSAGE(n.ok(), (n.ok() ? std::string() : n.error()));
  dst.resize(n.value());
  return dst;
}

}  // namespace

TEST_CASE("LZSS: literals only, the initial literal outside the flags") {
  Stream s(0x41);
  s.literals(8, 0x42);  // exactly one flag byte
  CHECK(decode(s.bytes(), 64) ==
        std::vector<uint8_t>{0x41, 0x42, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49});
}

TEST_CASE("LZSS: the stream may end right after the last token of a flag byte") {
  Stream s(0x10);
  s.literals(16, 0x20);  // two full flag bytes, no extra flag byte
  CHECK(decode(s.bytes(), 64).size() == 17);
}

TEST_CASE("LZSS type 0: repeats the last byte val + 2 times") {
  Stream s(0x41);
  s.ref(3 << 2);  // val = 3, type 0
  CHECK(decode(s.bytes(), 64) == std::vector<uint8_t>(6, 0x41));
}

TEST_CASE("LZSS type 1: one-byte back-reference, overlapping") {
  Stream s(0x41);
  s.literal(0x42).ref((1 << 2) | 1, {0x01});  // distance 2, length 4
  CHECK(decode(s.bytes(), 64) == std::vector<uint8_t>{0x41, 0x42, 0x41, 0x42, 0x41, 0x42});
}

TEST_CASE("LZSS type 2: two-byte distance, high byte first, plus 1") {
  Stream s(0x00);
  s.literals(299, 1);  // 300 output bytes: 0, 1, 2, ... (low byte)
  const auto before = decode(s.bytes(), 600);
  REQUIRE(before.size() == 300);

  // distance = 1 + 0x00 + 0x01 * 0x100 = 257, length = 2 + 3 = 5
  s.ref((2 << 2) | 2, {0x01, 0x00});
  const auto out = decode(s.bytes(), 600);
  REQUIRE(out.size() == 305);
  for (size_t k = 0; k < 5; ++k) CHECK(out[300 + k] == out[300 - 257 + k]);
}

TEST_CASE("LZSS type 3: distance is a multiple of 256, without the +1") {
  Stream s(0x00);
  s.literals(299, 1);
  // distance = 0x01 * 0x100 = 256, length = 0 + 3
  s.ref((0 << 2) | 3, {0x01});
  const auto out = decode(s.bytes(), 600);
  REQUIRE(out.size() == 303);
  for (size_t k = 0; k < 3; ++k) CHECK(out[300 + k] == out[300 - 256 + k]);
}

TEST_CASE("LZSS: malformed streams are rejected, never read or written out of bounds") {
  std::vector<uint8_t> dst(64);

  SUBCASE("stream too short") {
    CHECK_FALSE(decompressLzss(std::vector<uint8_t>{0x41}, dst).ok());
  }
  SUBCASE("empty output") {
    CHECK_FALSE(decompressLzss(Stream(0x41).bytes(), std::span<uint8_t>{}).ok());
  }
  SUBCASE("output overflow") {
    Stream s(0x41);
    s.literals(8, 0x42);
    std::vector<uint8_t> small(4);
    CHECK_FALSE(decompressLzss(s.bytes(), small).ok());
  }
  SUBCASE("reference before start of output") {
    Stream s(0x41);
    s.ref((0 << 2) | 1, {0x09});  // distance 10, but only one byte written
    CHECK_FALSE(decompressLzss(s.bytes(), dst).ok());
  }
  SUBCASE("zero distance (type 3 with a zero byte)") {
    Stream s(0x41);
    s.ref((0 << 2) | 3, {0x00});
    CHECK_FALSE(decompressLzss(s.bytes(), dst).ok());
  }
  SUBCASE("truncated reference") {
    Stream s(0x41);
    s.ref((0 << 2) | 2, {0x00});  // type 2 expects two bytes
    CHECK_FALSE(decompressLzss(s.bytes(), dst).ok());
  }
}
