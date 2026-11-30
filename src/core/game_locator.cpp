#include "core/game_locator.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <system_error>

#include "core/game_files.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace omikron {

namespace fs = std::filesystem;

namespace {

std::string lower(std::string_view s) {
  std::string out(s);
  std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return out;
}

bool mentionsOmikron(std::string_view name) { return lower(name).find("omikron") != std::string::npos; }

std::string readText(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  std::ostringstream text;
  text << in.rdbuf();
  return text.str();
}

// Valve KeyValues tokens: quoted strings (escapes `\\`, `\"`, `\n`, `\t`), bare words, braces; `//` comments to end of line.
struct VdfToken {
  enum class Kind { String, Open, Close } kind;
  std::string text;
};

std::vector<VdfToken> tokenizeVdf(std::string_view text) {
  std::vector<VdfToken> tokens;
  size_t i = 0;
  while (i < text.size()) {
    const char c = text[i];
    if (std::isspace(static_cast<unsigned char>(c))) {
      ++i;
    } else if (c == '/' && i + 1 < text.size() && text[i + 1] == '/') {
      while (i < text.size() && text[i] != '\n') ++i;
    } else if (c == '{' || c == '}') {
      tokens.push_back({c == '{' ? VdfToken::Kind::Open : VdfToken::Kind::Close, {}});
      ++i;
    } else if (c == '"') {
      std::string s;
      for (++i; i < text.size() && text[i] != '"'; ++i) {
        if (text[i] == '\\' && i + 1 < text.size()) {
          const char e = text[++i];
          s += e == 'n' ? '\n' : e == 't' ? '\t' : e;
        } else {
          s += text[i];
        }
      }
      ++i;  // closing quote
      tokens.push_back({VdfToken::Kind::String, std::move(s)});
    } else {
      std::string s;
      while (i < text.size() && !std::isspace(static_cast<unsigned char>(text[i])) && text[i] != '{' && text[i] != '}' && text[i] != '"') s += text[i++];
      tokens.push_back({VdfToken::Kind::String, std::move(s)});
    }
  }
  return tokens;
}

// String key/value pairs with their depth (1: inside the root block).
struct VdfPair {
  int depth;
  std::string key, value;
};

std::vector<VdfPair> vdfPairs(std::string_view text) {
  const std::vector<VdfToken> tokens = tokenizeVdf(text);
  std::vector<VdfPair> pairs;
  int depth = 0;
  for (size_t i = 0; i < tokens.size(); ++i) {
    if (tokens[i].kind == VdfToken::Kind::Close) {
      --depth;
    } else if (tokens[i].kind == VdfToken::Kind::Open) {
      ++depth;
    } else if (i + 1 < tokens.size() && tokens[i + 1].kind == VdfToken::Kind::String) {
      pairs.push_back({depth, tokens[i].text, tokens[i + 1].text});
      ++i;
    }
  }
  return pairs;
}

void addUnique(std::vector<fs::path>& out, const fs::path& path) {
  std::error_code ec;
  const fs::path canonical = fs::weakly_canonical(path, ec);
  const fs::path& key = ec ? path : canonical;
  for (const fs::path& p : out) {
    const fs::path other = fs::weakly_canonical(p, ec);
    if ((ec ? p : other) == key) return;
  }
  out.push_back(path);
}

#ifdef _WIN32

std::string toUtf8(const std::wstring& s) { return pathToUtf8(fs::path(s)); }

std::optional<std::wstring> registryString(HKEY root, const wchar_t* subKey, const wchar_t* value, DWORD flags) {
  DWORD size = 0;
  if (RegGetValueW(root, subKey, value, RRF_RT_REG_SZ | flags, nullptr, nullptr, &size) != ERROR_SUCCESS || size == 0) return std::nullopt;
  std::wstring s(size / sizeof(wchar_t), L'\0');
  if (RegGetValueW(root, subKey, value, RRF_RT_REG_SZ | flags, nullptr, s.data(), &size) != ERROR_SUCCESS) return std::nullopt;
  s.resize(wcsnlen(s.c_str(), s.size()));
  return s;
}

// GOG Galaxy and GOG offline installers: one subkey per game under `HKLM\SOFTWARE\GOG.com\Games` (32-bit view), values `gameName`, `path`.
std::vector<fs::path> gogGameInstalls() {
  std::vector<fs::path> found;
  HKEY games = nullptr;
  if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\GOG.com\\Games", 0, KEY_READ | KEY_WOW64_32KEY, &games) != ERROR_SUCCESS) return found;
  wchar_t name[256];
  for (DWORD index = 0;; ++index) {
    DWORD length = static_cast<DWORD>(std::size(name));
    if (RegEnumKeyExW(games, index, name, &length, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
    const auto gameName = registryString(games, name, L"gameName", 0);
    const auto path = registryString(games, name, L"path", 0);
    if (gameName && path && mentionsOmikron(toUtf8(*gameName))) found.emplace_back(*path);
  }
  RegCloseKey(games);
  return found;
}

std::vector<fs::path> steamRoots() {
  std::vector<fs::path> roots;
  if (const auto path = registryString(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath", 0)) roots.emplace_back(*path);
  if (const auto path = registryString(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Valve\\Steam", L"InstallPath", RRF_SUBKEY_WOW6432KEY)) roots.emplace_back(*path);
  return roots;
}

#elif defined(__linux__)

// Native Steam (`~/.steam/steam` links to `~/.local/share/Steam`) and Flatpak Steam.
std::vector<fs::path> steamRoots() {
  std::vector<fs::path> roots;
  const char* home = std::getenv("HOME");
  if (!home || !*home) return roots;
  const fs::path h(home);
  for (const fs::path& p : {h / ".steam" / "steam", h / ".local" / "share" / "Steam", h / ".var" / "app" / "com.valvesoftware.Steam" / ".local" / "share" / "Steam"}) roots.push_back(p);
  return roots;
}

#endif

}  // namespace

bool isGameInstall(const fs::path& dir) {
  std::error_code ec;
  if (dir.empty() || !fs::is_directory(dir, ec)) return false;
  const GameFiles files(dir);
  return files.resolve("IAM/START").ok() && files.resolve("IAM/GLOBAL").ok();
}

std::optional<fs::path> findGameInstallIn(const fs::path& dir) {
  if (isGameInstall(dir)) return dir;
  std::error_code ec;
  std::vector<fs::path> children;
  for (const auto& entry : fs::directory_iterator(dir, ec))
    if (entry.is_directory(ec)) children.push_back(entry.path());
  std::sort(children.begin(), children.end());
  for (const fs::path& child : children)
    if (isGameInstall(child)) return child;
  return std::nullopt;
}

std::vector<fs::path> executableGameDirCandidates(const fs::path& basePath, const fs::path& appImage) {
  std::vector<fs::path> candidates;
  if (!appImage.empty() && appImage.has_parent_path()) addUnique(candidates, appImage.parent_path());
  if (basePath.empty()) return candidates;
  const fs::path base = basePath.has_filename() ? basePath : basePath.parent_path();  // SDL ends it with a separator
  addUnique(candidates, base);
  for (fs::path p = base; p.has_relative_path(); p = p.parent_path()) {
    if (lower(pathToUtf8(p.filename())).ends_with(".app")) {
      addUnique(candidates, p.parent_path());
      break;
    }
  }
  return candidates;
}

std::optional<fs::path> gameInstallNextToExecutable(const fs::path& basePath, const fs::path& appImage) {
  for (const fs::path& dir : executableGameDirCandidates(basePath, appImage))
    if (isGameInstall(dir)) return dir;
  return std::nullopt;
}

std::vector<fs::path> parseSteamLibraryFolders(std::string_view vdf) {
  std::vector<fs::path> folders;
  for (const VdfPair& pair : vdfPairs(vdf)) {
    const bool numeric = !pair.key.empty() && std::all_of(pair.key.begin(), pair.key.end(), [](unsigned char c) { return std::isdigit(c) != 0; });
    if (lower(pair.key) == "path" || (numeric && pair.depth == 1)) folders.push_back(pathFromUtf8(pair.value));
  }
  return folders;
}

std::optional<SteamAppManifest> parseSteamAppManifest(std::string_view acf) {
  SteamAppManifest manifest;
  for (const VdfPair& pair : vdfPairs(acf)) {
    if (pair.depth != 1) continue;
    if (lower(pair.key) == "name") manifest.name = pair.value;
    if (lower(pair.key) == "installdir") manifest.installDir = pair.value;
  }
  if (manifest.installDir.empty()) return std::nullopt;
  return manifest;
}

std::vector<fs::path> steamGameInstalls(const fs::path& steamRoot) {
  std::vector<fs::path> found;
  std::error_code ec;
  std::vector<fs::path> libraries{steamRoot};
  for (const fs::path& library : parseSteamLibraryFolders(readText(steamRoot / "steamapps" / "libraryfolders.vdf"))) addUnique(libraries, library);
  for (const fs::path& library : libraries) {
    const fs::path steamapps = library / "steamapps";
    for (const auto& entry : fs::directory_iterator(steamapps, ec)) {
      const std::string file = pathToUtf8(entry.path().filename());
      if (!file.starts_with("appmanifest_") || !file.ends_with(".acf")) continue;
      const auto manifest = parseSteamAppManifest(readText(entry.path()));
      if (!manifest || !mentionsOmikron(manifest->name)) continue;
      if (const auto install = findGameInstallIn(steamapps / "common" / pathFromUtf8(manifest->installDir))) addUnique(found, *install);
    }
  }
  return found;
}

std::vector<fs::path> knownGameInstalls() {
  std::vector<fs::path> found;
#if defined(_WIN32)
  for (const fs::path& path : gogGameInstalls())
    if (const auto install = findGameInstallIn(path)) addUnique(found, *install);
#endif
#if defined(_WIN32) || defined(__linux__)
  for (const fs::path& root : steamRoots())
    for (const fs::path& install : steamGameInstalls(root)) addUnique(found, install);
#endif
  return found;
}

fs::path pathFromUtf8(std::string_view utf8) { return fs::path(std::u8string(reinterpret_cast<const char8_t*>(utf8.data()), utf8.size())); }

std::string pathToUtf8(const fs::path& path) {
  const std::u8string s = path.u8string();
  return std::string(reinterpret_cast<const char*>(s.data()), s.size());
}

}  // namespace omikron
