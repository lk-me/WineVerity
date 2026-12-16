#pragma once

#include "engine/step_executor.h"

namespace wv {

// Implements UI interaction and observation actions (capture_frame,
// assert_frame_not_blank, hotkey, assert_menu_state, assert_window_responsive).
class UiActions {
public:
    static void registerActions(StepExecutor &executor);

    static StepResult captureFrame(const StepSpec &step, StepExecutionContext &ctx, RunSession &session, RunRecorder &recorder);
    static StepResult assertFrameNotBlank(const StepSpec &step, StepExecutionContext &ctx, RunSession &session, RunRecorder &recorder);
    static StepResult hotkey(const StepSpec &step, StepExecutionContext &ctx, RunSession &session, RunRecorder &recorder);
    static StepResult assertMenuState(const StepSpec &step, StepExecutionContext &ctx, RunSession &session, RunRecorder &recorder);
    static StepResult assertWindowResponsive(const StepSpec &step, StepExecutionContext &ctx, RunSession &session, RunRecorder &recorder);
};

} // namespace wv
