#pragma once

#include <cstdint>
#include <vector>

#include "formats/iam_area.h"
#include "formats/iam_dialog.h"
#include "formats/iam_global.h"
#include "formats/iam_scene.h"

namespace omikron::vm {

// Tag script entry points of a resource: offsets into `record`, sorted, deduplicated (zones may share a script),
// without 0 ("no script").

// Scene entry script, the three mode scripts of each zone, each address's script. Also applies to an area.
std::vector<uint32_t> tagScriptEntries(const formats::Scene& scene);

// Visibility condition and action of the four choices of each entry.
std::vector<uint32_t> tagScriptEntries(const formats::Dialog& dialog);

// Engine event scripts.
std::vector<uint32_t> tagScriptEntries(const formats::Global& global);

}  // namespace omikron::vm
