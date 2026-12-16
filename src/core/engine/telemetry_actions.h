#pragma once

#include "engine/step_executor.h"

namespace wv {

// Implements process, memory, and CPU telemetry observation actions.
class TelemetryActions {
public:
    static void registerActions(StepExecutor &executor);

    static StepResult snapshotProcessTree(const StepSpec &step, StepExecutionContext &ctx, RunSession &session, RunRecorder &recorder);
    static StepResult waitIdle(const StepSpec &step, StepExecutionContext &ctx, RunSession &session, RunRecorder &recorder);
    static StepResult assertBusinessProcessAlive(const StepSpec &step, StepExecutionContext &ctx, RunSession &session, RunRecorder &recorder);
    static StepResult sampleMemoryWindow(const StepSpec &step, StepExecutionContext &ctx, RunSession &session, RunRecorder &recorder);
    static StepResult assertNoOomCrash(const StepSpec &step, StepExecutionContext &ctx, RunSession &session, RunRecorder &recorder);
    static StepResult sampleCpuWindow(const StepSpec &step, StepExecutionContext &ctx, RunSession &session, RunRecorder &recorder);
};

} // namespace wv
