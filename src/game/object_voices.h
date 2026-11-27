#pragma once

#include "formats/ctl.h"
#include "game/character_control.h"
#include "game/effect_system.h"

namespace omikron::game {

// `UpdateChildVoices` (0x45b260) for character `slot`, after its model matrices are rebuilt by the caller. When a move with
// voices (byte +0x4C bit 3) starts, or its time goes backwards, registers all its voices (flag-2 ones without sprite); else, if
// time advanced, re-registers the flag-2 voices whose range holds the current time. `animTime`: Perso+0xBC.
void updateChildVoices(EffectSystem& fx, int slot, const formats::CtlFile& ctl, const CharacterControl& control, float animTime);

}  // namespace omikron::game
