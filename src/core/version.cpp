#include "core/version.h"

#include "version_generated.h"

namespace omikron {

std::string_view engineVersion() { return OMIKRON_VERSION_STRING; }

}  // namespace omikron
