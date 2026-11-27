#include "core/game_files.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <system_error>

namespace omikron {

namespace fs = std::filesystem;

namespace {

std::string lower(std::string_view s) {
  std::string out(s);
  std::transform(out.begin(), out.end(), out.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return out;
}

std::vector<std::string> splitPath(std::string_view path) {
  std::vector<std::string> parts;
  std::string current;
  for (const char c : path) {
    if (c == '/' || c == '\\') {
      if (!current.empty()) parts.push_back(std::move(current));
      current.clear();
    } else {
      current += c;
    }
  }
  if (!current.empty()) parts.push_back(std::move(current));
  return parts;
}

}  // namespace

Result<fs::path> GameFiles::resolve(std::string_view relative) const {
  fs::path current = root_;
  for (const std::string& part : splitPath(relative)) {
    if (part == "." || part == "..") return fail("Game files: path not allowed: " + std::string(relative));

    std::error_code ec;
    const fs::path direct = current / part;
    if (fs::exists(direct, ec)) {
      current = direct;
      continue;
    }

    // Case-insensitive lookup.
    const std::string wanted = lower(part);
    bool found = false;
    for (const auto& entry : fs::directory_iterator(current, ec)) {
      if (lower(entry.path().filename().string()) == wanted) {
        current = entry.path();
        found = true;
        break;
      }
    }
    if (!found) return fail("Game files: not found: " + std::string(relative));
  }
  return current;
}

Result<std::vector<uint8_t>> GameFiles::read(std::string_view relative) const {
  const auto path = resolve(relative);
  if (!path) return fail(path.error());

  std::ifstream in(path.value(), std::ios::binary | std::ios::ate);
  if (!in) return fail("Game files: cannot read: " + std::string(relative));
  const std::streamsize size = in.tellg();
  in.seekg(0);
  std::vector<uint8_t> data(static_cast<size_t>(size));
  if (size > 0 && !in.read(reinterpret_cast<char*>(data.data()), size)) {
    return fail("Game files: incomplete read: " + std::string(relative));
  }
  return data;
}

Result<std::vector<std::string>> GameFiles::list(std::string_view directory) const {
  const auto path = resolve(directory);
  if (!path) return fail(path.error());

  std::error_code ec;
  std::vector<std::string> names;
  for (const auto& entry : fs::directory_iterator(path.value(), ec)) {
    names.push_back(entry.path().filename().string());
  }
  if (ec) return fail("Game files: cannot list folder: " + std::string(directory));
  std::sort(names.begin(), names.end());
  return names;
}

}  // namespace omikron
