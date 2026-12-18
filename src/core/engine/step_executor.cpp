#include "engine/document_actions.h"
#include "engine/gui_lifecycle.h"
#include "engine/network_actions.h"
#include "engine/step_executor.h"
#include "engine/stress_actions.h"
#include "engine/telemetry_actions.h"
#include "engine/ui_actions.h"

#include <time.h>

namespace wv {

namespace {

qint64 monotonicClockMs() {
    struct timespec ts{};
#ifdef CLOCK_MONOTONIC_RAW
    if (::clock_gettime(CLOCK_MONOTONIC_RAW, &ts) == 0) {
#else
    if (::clock_gettime(CLOCK_MONOTONIC, &ts) == 0) {
#endif
        return static_cast<qint64>(ts.tv_sec) * 1000LL + static_cast<qint64>(ts.tv_nsec / 1000000LL);
    }
    return -1;
}

QStringList effectiveStepCapabilities(const ActionSpec &spec, LifecycleType lifecycle) {
    if (lifecycle == LifecycleType::Gui) {
        return spec.requiredCapabilities;
    }
    const bool isLifecycleAction = (spec.name == QLatin1String("wait_business_ready")
                                    || spec.name == QLatin1String("assert_window_ready")
                                    || spec.name == QLatin1String("request_graceful_exit"));
    if (isLifecycleAction && (lifecycle == LifecycleType::Service || lifecycle == LifecycleType::Cli)) {
        return QStringList{QStringLiteral("process_monitor")};
    }
    if (lifecycle == LifecycleType::Tray && spec.name == QLatin1String("request_graceful_exit")) {
        return QStringList{QStringLiteral("process_monitor")};
    }
    return spec.requiredCapabilities;
}

} // namespace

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

    const QStringList reqCaps = effectiveStepCapabilities(*spec, session.result().plan.lifecycle);
    QStringList missingCaps;
    for (const QString &cap : reqCaps) {
        if (!session.availableCaps.contains(cap)) {
            missingCaps.append(cap);
        }
    }
    if (!missingCaps.isEmpty()) {
        sr.outcome = StepOutcome::Blocked;
        sr.reasonCode = QStringLiteral("CAPABILITY_MISSING");
        sr.expected = QStringLiteral("Required capabilities present: %1").arg(reqCaps.join(QStringLiteral(", ")));
        sr.observed = QStringLiteral("Step %1 (%2) missing capabilities: %3")
                          .arg(step.id, step.action, missingCaps.join(QStringLiteral(", ")));
        return sr;
    }

    const qint64 startMono = monotonicClockMs();
    StepResult out = m_handlers.value(step.action)(step, ctx, session, recorder);
    const qint64 endMono = monotonicClockMs();
    out.stepId = step.id;
    out.action = step.action;
    out.isAssertion = spec->isAssertion;
    if (out.startMonoMs < 0) out.startMonoMs = startMono;
    if (out.endMonoMs < 0) out.endMonoMs = endMono;
    return out;
}

StepExecutor StepExecutor::createDefault() {
    StepExecutor ex;
    GuiLifecycle::registerActions(ex);
    UiActions::registerActions(ex);
    TelemetryActions::registerActions(ex);
    DocumentActions::registerActions(ex);
    NetworkActions::registerActions(ex);
    StressActions::registerActions(ex);
    return ex;
}

} // namespace wv
