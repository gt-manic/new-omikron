#include "game/engine_settings.h"

#include <algorithm>
#include <charconv>
#include <fstream>
#include <iterator>
#include <sstream>

namespace omikron::game {

namespace {

std::string_view trim(std::string_view s) {
  const auto blank = [](char c) { return c == ' ' || c == '\t' || c == '\r'; };
  while (!s.empty() && blank(s.front())) s.remove_prefix(1);
  while (!s.empty() && blank(s.back())) s.remove_suffix(1);
  return s;
}

}  // namespace

EngineSettings EngineSettings::parse(std::string_view text) {
  EngineSettings s;
  while (!text.empty()) {
    const size_t end = text.find('\n');
    std::string_view line = text.substr(0, end);
    text = end == std::string_view::npos ? std::string_view() : text.substr(end + 1);
    if (const size_t eq = line.find('='); eq != std::string_view::npos && trim(line.substr(0, eq)) == "game_dir") {
      s.gameDir = std::string(trim(line.substr(eq + 1)));
      continue;
    }
    if (const size_t hash = line.find('#'); hash != std::string_view::npos) line = line.substr(0, hash);
    const size_t eq = line.find('=');
    if (eq == std::string_view::npos) continue;
    const std::string_view key = trim(line.substr(0, eq)), value = trim(line.substr(eq + 1));
    if (key == "texture_filter") {
      if (value == "bilinear") s.textureFilter = TextureFilter::Bilinear;
      else if (value == "nearest") s.textureFilter = TextureFilter::Nearest;
    } else if (key == "supersampling") {
      for (const int factor : kSupersamplingFactors) {
        if (value == std::to_string(factor)) s.supersampling = factor;
      }
    } else if (key == "msaa") {
      for (const int samples : kMsaaSamples) {
        if (value == std::to_string(samples)) s.msaa = samples;
      }
    } else if (key == "font_scaling") {
      if (value == "on") s.fontScaling = true;
      else if (value == "off") s.fontScaling = false;
    } else if (key == "vector_rune_font") {
      if (value == "on") s.vectorRuneFont = true;
      else if (value == "off") s.vectorRuneFont = false;
    } else if (key == "right_stick_aiming") {
      if (value == "on") s.rightStickAiming = true;
      else if (value == "off") s.rightStickAiming = false;
    } else if (key == "widescreen") {
      if (value == "on") s.widescreen = true;
      else if (value == "off") s.widescreen = false;
    } else if (key == "enhanced_lighting") {
      if (value == "on") s.enhancedLighting = true;
      else if (value == "off") s.enhancedLighting = false;
    } else if (key == "ambient_occlusion") {
      if (value == "on") s.ambientOcclusion = true;
      else if (value == "off") s.ambientOcclusion = false;
    } else if (key == "smooth_light_transitions") {
      if (value == "on") s.smoothLightTransitions = true;
      else if (value == "off") s.smoothLightTransitions = false;
    } else if (key == "film_grain") {
      for (int level = 0; level < static_cast<int>(std::size(kFilmGrainNames)); ++level) {
        if (value == kFilmGrainNames[level]) s.filmGrain = level;
      }
    } else if (key == "frame_rate") {
      for (const int rate : kFrameRates) {
        if (value == std::to_string(rate)) s.frameRate = rate;
      }
    } else if (key == "crowd_detail") {
      for (int level = 0; level < static_cast<int>(std::size(kCrowdDetailNames)); ++level) {
        if (value == kCrowdDetailNames[level]) s.crowdDetail = level;
      }
    } else if (key == "loading_logo") {
      if (value == "on") s.loadingLogo = true;
      else if (value == "off") s.loadingLogo = false;
    } else if (key == "subtitles") {
      if (value == "on") s.subtitles = true;
      else if (value == "off") s.subtitles = false;
    } else if (key == "fullscreen") {
      if (value == "on") s.fullscreen = true;
      else if (value == "off") s.fullscreen = false;
    } else if (key == "left_stick_sensitivity" || key == "right_stick_sensitivity") {
      int level = -1;
      const auto [last, ec] = std::from_chars(value.data(), value.data() + value.size(), level);
      if (ec == std::errc() && last == value.data() + value.size() && level >= 0 && level <= 100) (key == "left_stick_sensitivity" ? s.leftStickSensitivity : s.rightStickSensitivity) = level;
    }
  }
  return s;
}

std::string EngineSettings::serialize() const {
  std::ostringstream out;
  out << "# Reimplementation-only settings (Video Enhancement, Joypad Enhancement and Interface Enhancement pages of the options screen)\n";
  out << "texture_filter = " << (textureFilter == TextureFilter::Nearest ? "nearest" : "bilinear") << "  # bilinear | nearest (page Video Enhancement)\n";
  out << "supersampling = " << supersampling << "  # 1 | 2 | 4 (page Video Enhancement)\n";
  out << "msaa = " << msaa << "  # 1 | 2 | 4 | 8 (page Video Enhancement)\n";
  out << "font_scaling = " << (fontScaling ? "on" : "off") << "  # off | on (page Interface Enhancement)\n";
  out << "vector_rune_font = " << (vectorRuneFont ? "on" : "off") << "  # off | on (page Interface Enhancement)\n";
  out << "right_stick_aiming = " << (rightStickAiming ? "on" : "off") << "  # off | on (page Joypad Enhancement)\n";
  out << "widescreen = " << (widescreen ? "on" : "off") << "  # off | on (page Video Enhancement)\n";
  out << "enhanced_lighting = " << (enhancedLighting ? "on" : "off") << "  # off | on (page Video Enhancement)\n";
  out << "ambient_occlusion = " << (ambientOcclusion ? "on" : "off") << "  # off | on (page Video Enhancement)\n";
  out << "smooth_light_transitions = " << (smoothLightTransitions ? "on" : "off") << "  # off | on (page Video Enhancement)\n";
  out << "film_grain = " << kFilmGrainNames[filmGrain >= 0 && filmGrain < static_cast<int>(std::size(kFilmGrainNames)) ? filmGrain : 0] << "  # off | low | medium | high (page Video Enhancement)\n";
  out << "frame_rate = " << frameRate << "  # 30 | 60 (page Video Enhancement)\n";
  out << "crowd_detail = " << kCrowdDetailNames[crowdDetail >= 0 && crowdDetail < static_cast<int>(std::size(kCrowdDetailNames)) ? crowdDetail : 0]
      << "  # original | near | far | max (page Video Enhancement)\n";
  out << "loading_logo = " << (loadingLogo ? "on" : "off") << "  # on | off (page Interface Enhancement)\n";
  out << "subtitles = " << (subtitles ? "on" : "off") << "  # on | off (page Interface Enhancement)\n";
  out << "left_stick_sensitivity = " << leftStickSensitivity << "  # 0 .. 100 (page Joypad Enhancement)\n";
  out << "right_stick_sensitivity = " << rightStickSensitivity << "  # 0 .. 100 (page Joypad Enhancement)\n";
  out << "fullscreen = " << (fullscreen ? "on" : "off") << "  # off | on (F11 state when the game last quit)\n";
  if (!gameDir.empty()) out << "# Game installation folder (found or chosen on first launch)\ngame_dir = " << gameDir << "\n";
  return out.str();
}

Result<EngineSettings> loadEngineSettings(const std::filesystem::path& path) {
  std::error_code ec;
  if (path.empty() || !std::filesystem::exists(path, ec)) return EngineSettings{};
  std::ifstream in(path, std::ios::binary);
  if (!in) return fail("Engine settings: cannot read " + path.string());
  std::ostringstream text;
  text << in.rdbuf();
  return EngineSettings::parse(text.str());
}

bool saveEngineSettings(const std::filesystem::path& path, const EngineSettings& settings, std::string* error) {
  std::error_code ec;
  if (path.has_parent_path()) std::filesystem::create_directories(path.parent_path(), ec);
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (out) out << settings.serialize();
  if (!out) {
    if (error) *error = "Engine settings: cannot write " + path.string();
    return false;
  }
  return true;
}

}  // namespace omikron::game
