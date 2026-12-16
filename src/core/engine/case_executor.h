#pragma once

#include "engine/run_recorder.h"
#include "engine/run_session.h"
#include "engine/step_executor.h"
#include "plan/plan_compiler.h"

namespace wv {

// Executes one frozen TestCaseSpec: enforces platform/lifecycle applicability (R3),
// cancellation (R4), dependencies, login/precondition gates (R2), capability &
// implementation pre-checks, per-case isolated StepExecutionContext, real assertion
// counting (G1), and single final case/defect recording.
class CaseExecutor {
public:
    explicit CaseExecutor(const StepExecutor &stepExecutor);

    CaseStatus executeCase(const TestCaseSpec &spec,
                           const QString &stage,
                           RunSession &session,
                           RunRecorder &recorder) const;

private:
    const StepExecutor &m_stepExecutor;
};

} // namespace wv
