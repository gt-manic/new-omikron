#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "core/result.h"

namespace omikron {

// Read-only access to the original game installation. Relative paths may use `/` or `\` and ignore case
// (the original runs on Windows; the installation may sit on a case-sensitive file system).
class GameFiles {
 public:
  explicit GameFiles(std::filesystem::path root) : root_(std::move(root)) {}

  const std::filesystem::path& root() const { return root_; }

  // Actual path of file or folder `relative`.
  Result<std::filesystem::path> resolve(std::string_view relative) const;

  Result<std::vector<uint8_t>> read(std::string_view relative) const;

  // Sorted entry names (without path) of a folder.
  Result<std::vector<std::string>> list(std::string_view directory) const;

 private:
  std::filesystem::path root_;
};

}  // namespace omikron
