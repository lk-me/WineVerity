#include "engine/gui_lifecycle.h"
#include "engine/step_executor.h"
#include "engine/telemetry_actions.h"
#include "engine/ui_actions.h"

namespace wv {

void StepExecutor::registerHandler(const QString &actionName, Handler handler) {
    m_handlers.insert(actionName, std::move(handler));
}

bool StepExecutor::hasHandler(const QString &actionName) const {
    return m_handlers.contains(actionName);
}

StepResult StepExecutor::execute(const StepSpec &step,
                                 StepExecutionContext &ctx,
                                 RunSession &session,
                                 RunRecorder &recorder) const {
    StepResult sr;
    sr.stepId = step.id;
    sr.action = step.action;

    const ActionSpec *spec = session.actionRegistry().find(step.action);
    sr.isAssertion = (spec != nullptr && spec->isAssertion);

    if (session.isCancelled()) {
        session.result().runStatus = RunStatus::Cancelled;
        sr.outcome = StepOutcome::Cancelled;
        sr.reasonCode = QStringLiteral("CANCELLED");
        sr.expected = QStringLiteral("Execute step %1 (%2)").arg(step.id, step.action);
        sr.observed = QStringLiteral("Cancelled before executing step");
        return sr;
    }

    if (!spec) {
        sr.outcome = StepOutcome::Blocked;
        sr.reasonCode = QStringLiteral("UNREGISTERED_ACTION");
        sr.expected = QStringLiteral("Action registered in ActionRegistry");
        sr.observed = QStringLiteral("Step %1 uses unregistered action '%2'").arg(step.id, step.action);
        return sr;
    }

    if (!spec->implemented || !m_handlers.contains(step.action)) {
        sr.outcome = StepOutcome::Blocked;
        sr.reasonCode = QStringLiteral("ACTION_NOT_IMPLEMENTED");
        sr.expected = QStringLiteral("Implemented handler for action '%1'").arg(step.action);
        sr.observed = QStringLiteral("Step %1 action '%2' is registered but not implemented in current backend")
                          .arg(step.id, step.action);
        return sr;
    }

    QStringList missingCaps;
    for (const QString &cap : spec->requiredCapabilities) {
        if (!session.availableCaps.contains(cap)) {
            missingCaps.append(cap);
        }
    }
    if (!missingCaps.isEmpty()) {
        sr.outcome = StepOutcome::Blocked;
        sr.reasonCode = QStringLiteral("CAPABILITY_MISSING");
        sr.expected = QStringLiteral("Required capabilities present: %1").arg(spec->requiredCapabilities.join(QStringLiteral(", ")));
        sr.observed = QStringLiteral("Step %1 (%2) missing capabilities: %3")
                          .arg(step.id, step.action, missingCaps.join(QStringLiteral(", ")));
        return sr;
    }

    StepResult out = m_handlers.value(step.action)(step, ctx, session, recorder);
    out.stepId = step.id;
    out.action = step.action;
    out.isAssertion = spec->isAssertion;
    return out;
}

StepExecutor StepExecutor::createDefault() {
    StepExecutor ex;
    GuiLifecycle::registerActions(ex);
    UiActions::registerActions(ex);
    TelemetryActions::registerActions(ex);
    return ex;
}

} // namespace wv
