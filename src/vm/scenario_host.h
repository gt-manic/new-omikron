#pragma once

#include "formats/iam_state.h"
#include "vm/tag_interpreter.h"

namespace omikron::vm {

// Interpreter scenario variables, backed by the game scenario state (`g_pScenarioContext`).
class ScenarioHost : public TagHost {
 public:
  explicit ScenarioHost(formats::ScenarioState& state) : state_(state) {}

  Result<int32_t> getVariable(int32_t index) override { return state_.getScenarioVariable(index); }
  bool setVariable(int32_t index, int32_t value) override { return state_.setScenarioVariable(index, value); }

 private:
  formats::ScenarioState& state_;
};

}  // namespace omikron::vm
