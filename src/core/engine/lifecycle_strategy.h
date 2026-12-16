#pragma once

#include "engine/step_executor.h"
#include "plan/plan_compiler.h"

namespace wv {

// Dispatches readiness, responsiveness, and graceful-exit behavior according to
// TestPlan::lifecycle (GUI, TRAY, SERVICE, CLI). GUI delegates directly to GuiLifecycle.
class LifecycleStrategy {
public:
    // Adapts baseline L0 capability requirements for non-GUI lifecycles (SERVICE/CLI/TRAY)
    // before freezing the plan, without weakening any GUI assertions.
    static void adaptBaselineForLifecycle(TestPlan *plan);

    static bool requiresDisplayDriver(LifecycleType lifecycle);

    static StepResult waitBusinessReady(const StepSpec &step,
                                        StepExecutionContext &ctx,
                                        RunSession &session,
                                        RunRecorder &recorder);

    static StepResult assertBusinessReady(const StepSpec &step,
                                          StepExecutionContext &ctx,
                                          RunSession &session,
                                          RunRecorder &recorder);

    static StepResult assertResponsive(const StepSpec &step,
                                       StepExecutionContext &ctx,
                                       RunSession &session,
                                       RunRecorder &recorder);

    static StepResult requestGracefulExit(const StepSpec &step,
                                          StepExecutionContext &ctx,
                                          RunSession &session,
                                          RunRecorder &recorder);
};

} // namespace wv
