#include "vm/tag_script_refs.h"

#include <algorithm>

namespace omikron::vm {

namespace {

std::vector<uint32_t> normalized(std::vector<uint32_t> v) {
  v.erase(std::remove(v.begin(), v.end(), 0u), v.end());
  std::sort(v.begin(), v.end());
  v.erase(std::unique(v.begin(), v.end()), v.end());
  return v;
}

}  // namespace

std::vector<uint32_t> tagScriptEntries(const formats::Scene& scene) {
  std::vector<uint32_t> v{scene.entryScript};
  for (const formats::SceneZone& z : scene.zones) v.insert(v.end(), std::begin(z.scriptMode), std::end(z.scriptMode));
  for (const formats::SceneAddress& a : scene.addresses) v.push_back(a.scriptOffset);
  return normalized(std::move(v));
}

std::vector<uint32_t> tagScriptEntries(const formats::Dialog& dialog) {
  std::vector<uint32_t> v;
  for (const formats::DialogEntry& e : dialog.entries) {
    v.insert(v.end(), std::begin(e.visibilityScript), std::end(e.visibilityScript));
    v.insert(v.end(), std::begin(e.choiceScript), std::end(e.choiceScript));
  }
  return normalized(std::move(v));
}

std::vector<uint32_t> tagScriptEntries(const formats::Global& global) {
  std::vector<uint32_t> v;
  for (const formats::GlobalEventScript& s : global.scripts) v.push_back(s.scriptOffset);
  return normalized(std::move(v));
}

}  // namespace omikron::vm
