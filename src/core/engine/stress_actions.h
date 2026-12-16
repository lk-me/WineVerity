#pragma once

#include "engine/step_executor.h"

namespace wv {

// Implements HIGH-intensity bounded stress actions:
//   stress_hotkey_burst, stress_approved_controls.
// Strictly enforces rate_hz, duration_ms, cooldown_observe_ms, stop_on_focus_loss,
// cancellation, and sensitive/destructive control exclusion.
class StressActions {
public:
    static void registerActions(StepExecutor &executor);
};

} // namespace wv
