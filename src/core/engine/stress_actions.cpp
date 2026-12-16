#include "engine/stress_actions.h"

#include "ai/privacy_guard.h"
#include "probe/control_probe.h"

#include <QElapsedTimer>
#include <QJsonArray>
#include <QThread>

#include <algorithm>

namespace wv {

namespace {

struct ResolvedStressProfile {
    int rateHz = 10;
    int durationMs = 3000;
    int cooldownObserveMs = 2000;
    bool stopOnFocusLoss = true;
};

ResolvedStressProfile resolveStressProfile(const StepExecutionContext &ctx) {
    ResolvedStressProfile p;
    if (ctx.currentCase && ctx.currentCase->hasStressProfile) {
        const QJsonObject &sp = ctx.currentCase->stressProfile;
        p.rateHz = std::clamp(sp.value(QLatin1String("rate_hz")).toInt(10), 1, 30);
        p.durationMs = std::clamp(sp.value(QLatin1String("duration_ms")).toInt(3000), 200, 30000);
        p.cooldownObserveMs = std::clamp(sp.value(QLatin1String("cooldown_observe_ms")).toInt(2000), 0, 15000);
        p.stopOnFocusLoss = sp.value(QLatin1String("stop_on_focus_loss")).toBool(true);
    }
    return p;
}

bool hasAliveBusinessProc(const RunSession &session) {
    if (session.options().disableProcessTelemetry) {
        return true;
    }
    for (const auto &p : session.telemetry().scanTaskProcesses()) {
        if (p.role == ProcessRole::Business && p.state != 'Z') {
            return true;
        }
    }
    return false;
}

bool waitCooldown(int cooldownMs, RunSession &session) {
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < cooldownMs) {
        if (session.isCancelled()) return false;
        QThread::msleep(80);
    }
    return true;
}

StepResult executeStressHotkeyBurst(const StepSpec &step,
                                    StepExecutionContext &ctx,
                                    RunSession &session,
                                    RunRecorder &recorder) {
    StepResult sr;
    sr.stepId = step.id;
    sr.action = step.action;
    QElapsedTimer t;
    t.start();

    if (session.result().plan.intensity != Intensity::High) {
        sr.durationMs = t.elapsed();
        sr.outcome = StepOutcome::Blocked;
        sr.reasonCode = QStringLiteral("STRESS_FORBIDDEN_IN_LOW");
        sr.expected = QStringLiteral("stress_hotkey_burst only allowed under HIGH intensity");
        sr.observed = QStringLiteral("Refused stress_hotkey_burst under LOW intensity");
        return sr;
    }

    IDisplayDriver *display = session.display();
    if (!display || session.mainWindow.windowId == 0) {
        sr.durationMs = t.elapsed();
        sr.outcome = StepOutcome::Blocked;
        sr.reasonCode = QStringLiteral("NO_TARGET_WINDOW");
        sr.expected = QStringLiteral("Bounded hotkey burst on main window");
        sr.observed = QStringLiteral("No active main window available");
        return sr;
    }

    QList<QStringList> combos;
    for (const QJsonValue &cv : step.params.value(QLatin1String("combos")).toArray()) {
        QStringList keys;
        for (const QJsonValue &kv : cv.toArray()) {
            const QString k = kv.toString().trimmed();
            if (!k.isEmpty()) keys.append(k);
        }
        if (!keys.isEmpty()) combos.append(keys);
    }
    if (combos.isEmpty()) {
        sr.durationMs = t.elapsed();
        sr.outcome = StepOutcome::Blocked;
        sr.reasonCode = QStringLiteral("INVALID_STRESS_COMBOS");
        sr.expected = QStringLiteral("Non-empty combos list for stress_hotkey_burst");
        sr.observed = QStringLiteral("No valid key combos supplied");
        return sr;
    }

    const ResolvedStressProfile sp = resolveStressProfile(ctx);
    const int intervalMs = std::max(25, 1000 / sp.rateHz);
    sr.expected = QStringLiteral("Bounded hotkey burst (%1 Hz, %2 ms, cooldown %3 ms) without crash")
                      .arg(sp.rateHz).arg(sp.durationMs).arg(sp.cooldownObserveMs);

    if (!display->activateWindow(session.mainWindow.windowId)) {
        sr.durationMs = t.elapsed();
        sr.outcome = StepOutcome::Blocked;
        sr.reasonCode = QStringLiteral("WINDOW_ACTIVATE_FAILED");
        sr.observed = QStringLiteral("Could not focus main window before hotkey burst");
        return sr;
    }

    int sentCount = 0;
    bool stoppedOnFocusLoss = false;
    bool stoppedOnSensitive = false;
    QString stopReason;

    QElapsedTimer burstTimer;
    burstTimer.start();
    while (burstTimer.elapsed() < sp.durationMs) {
        if (session.isCancelled()) {
            display->releaseAllKeys();
            session.result().runStatus = RunStatus::Cancelled;
            sr.durationMs = t.elapsed();
            sr.outcome = StepOutcome::Cancelled;
            sr.reasonCode = QStringLiteral("CANCELLED");
            sr.observed = QStringLiteral("Cancelled during stress_hotkey_burst after %1 combo(s)").arg(sentCount);
            return sr;
        }

        if (sp.stopOnFocusLoss) {
            const quint64 activeId = display->activeWindow();
            if (activeId != 0 && activeId != session.mainWindow.windowId) {
                display->releaseAllKeys();
                stoppedOnFocusLoss = true;
                stopReason = QStringLiteral("Focus moved from 0x%1 to 0x%2 after %3 combo(s)")
                                 .arg(session.mainWindow.windowId, 0, 16)
                                 .arg(activeId, 0, 16)
                                 .arg(sentCount);
                break;
            }
        }

        // Check active window title for sudden login/sensitive dialog
        for (const WindowInfo &w : display->listWindows()) {
            if (w.windowId == display->activeWindow()) {
                const PrivacyCheckResult priv = PrivacyGuard::checkScreenContext(w.title);
                if (!priv.safeToSend) {
                    display->releaseAllKeys();
                    stoppedOnSensitive = true;
                    stopReason = priv.blockReason;
                }
                break;
            }
        }
        if (stoppedOnSensitive) break;

        if ((sentCount % 5) == 0 && !hasAliveBusinessProc(session)) {
            display->releaseAllKeys();
            sr.durationMs = t.elapsed();
            sr.outcome = StepOutcome::Fail;
            sr.reasonCode = QStringLiteral("STRESS_PROCESS_CRASHED");
            sr.observed = QStringLiteral("Business process disappeared mid-burst after %1 combo(s)").arg(sentCount);
            return sr;
        }

        const QStringList &combo = combos[sentCount % combos.size()];
        const KeyComboResult kr = display->sendKeyCombo(combo, session.mainWindow.windowId, session.options().cancelFlag);
        if (!kr.ok) {
            display->releaseAllKeys();
            if (kr.reasonCode == QLatin1String("CANCELLED")) {
                session.result().runStatus = RunStatus::Cancelled;
                sr.durationMs = t.elapsed();
                sr.outcome = StepOutcome::Cancelled;
                sr.reasonCode = QStringLiteral("CANCELLED");
                sr.observed = kr.detail;
                return sr;
            }
            if (sp.stopOnFocusLoss && kr.reasonCode == QLatin1String("WINDOW_FOCUS_LOST")) {
                stoppedOnFocusLoss = true;
                stopReason = kr.detail;
                break;
            }
            sr.durationMs = t.elapsed();
            sr.outcome = StepOutcome::Blocked;
            sr.reasonCode = kr.reasonCode;
            sr.observed = kr.detail;
            return sr;
        }

        sentCount += 1;
        const int elapsedSinceBurst = static_cast<int>(burstTimer.elapsed());
        const int nextTargetMs = sentCount * intervalMs;
        if (nextTargetMs > elapsedSinceBurst && nextTargetMs < sp.durationMs) {
            QThread::msleep(static_cast<unsigned long>(std::min(nextTargetMs - elapsedSinceBurst, 200)));
        }
    }

    display->releaseAllKeys();
    if (!waitCooldown(sp.cooldownObserveMs, session)) {
        session.result().runStatus = RunStatus::Cancelled;
        sr.durationMs = t.elapsed();
        sr.outcome = StepOutcome::Cancelled;
        sr.reasonCode = QStringLiteral("CANCELLED");
        sr.observed = QStringLiteral("Cancelled during stress cooldown");
        return sr;
    }

    const QImage postImg = display->captureWindow(session.mainWindow.windowId);
    const QString ev = recorder.saveScreenshot(
        QStringLiteral("%1_%2_post_stress").arg(ctx.caseId, step.id), postImg);
    if (!ev.isEmpty()) {
        sr.evidencePaths.append(ev);
        ctx.caseEvidence.append(ev);
    }

    sr.durationMs = t.elapsed();
    sr.extra = QJsonObject{
        {"sent_combos", sentCount},
        {"rate_hz", sp.rateHz},
        {"duration_ms", sp.durationMs},
        {"cooldown_observe_ms", sp.cooldownObserveMs},
        {"stopped_on_focus_loss", stoppedOnFocusLoss},
        {"stopped_on_sensitive", stoppedOnSensitive},
        {"stop_reason", stopReason},
    };
    if (stoppedOnFocusLoss || stoppedOnSensitive) {
        recorder.recordWarning(QStringLiteral("stress_hotkey_burst stopped early: %1").arg(stopReason));
    }
    sr.outcome = StepOutcome::Pass;
    sr.observed = QStringLiteral("Sent %1 bounded hotkey combo(s) in %2 ms (cooldown=%3 ms, focus_stop=%4, sensitive_stop=%5)")
                      .arg(sentCount)
                      .arg(burstTimer.elapsed())
                      .arg(sp.cooldownObserveMs)
                      .arg(stoppedOnFocusLoss ? QStringLiteral("true") : QStringLiteral("false"))
                      .arg(stoppedOnSensitive ? QStringLiteral("true") : QStringLiteral("false"));
    return sr;
}

StepResult executeStressApprovedControls(const StepSpec &step,
                                         StepExecutionContext &ctx,
                                         RunSession &session,
                                         RunRecorder &recorder) {
    StepResult sr;
    sr.stepId = step.id;
    sr.action = step.action;
    QElapsedTimer t;
    t.start();

    if (session.result().plan.intensity != Intensity::High) {
        sr.durationMs = t.elapsed();
        sr.outcome = StepOutcome::Blocked;
        sr.reasonCode = QStringLiteral("STRESS_FORBIDDEN_IN_LOW");
        sr.expected = QStringLiteral("stress_approved_controls only allowed under HIGH intensity");
        sr.observed = QStringLiteral("Refused stress_approved_controls under LOW intensity");
        return sr;
    }

    IDisplayDriver *display = session.display();
    if (!display || session.mainWindow.windowId == 0) {
        sr.durationMs = t.elapsed();
        sr.outcome = StepOutcome::Blocked;
        sr.reasonCode = QStringLiteral("NO_TARGET_WINDOW");
        sr.expected = QStringLiteral("Click safe discovered controls under bounded stress profile");
        sr.observed = QStringLiteral("No active main window available");
        return sr;
    }

    IControlProbe *probe = session.controlProbe();
    if (!probe || !probe->isAvailable()) {
        sr.durationMs = t.elapsed();
        sr.outcome = StepOutcome::Blocked;
        sr.reasonCode = QStringLiteral("CONTROL_PROBE_UNAVAILABLE");
        sr.expected = QStringLiteral("Win32/MSAA control probe available to identify safe interactive controls");
        sr.observed = QStringLiteral("Control probe unavailable; refusing blind coordinate clicking");
        return sr;
    }

    const ControlTreeSnapshot tree = probe->probe(session, 8000);
    if (!tree.valid) {
        sr.durationMs = t.elapsed();
        sr.outcome = StepOutcome::Blocked;
        sr.reasonCode = QStringLiteral("CONTROL_PROBE_FAILED");
        sr.expected = QStringLiteral("Valid control tree snapshot from probe");
        sr.observed = tree.error.isEmpty() ? QStringLiteral("Control probe returned invalid snapshot") : tree.error;
        return sr;
    }

    // Privacy gate: if any sensitive control/login UI is present, abort stress clicking immediately
    const PrivacyCheckResult priv = PrivacyGuard::checkScreenContext(session.mainWindow.title, &tree);
    if (!priv.safeToSend) {
        sr.durationMs = t.elapsed();
        sr.outcome = StepOutcome::Blocked;
        sr.reasonCode = QStringLiteral("SENSITIVE_UI_DETECTED");
        sr.expected = QStringLiteral("Non-sensitive window for control stress");
        sr.observed = priv.blockReason;
        return sr;
    }

    int totalDiscovered = 0;
    int skippedSensitive = 0;
    int skippedDestructive = 0;
    QList<ControlNode> approved;
    for (const auto &w : tree.windows) {
        for (const auto &c : w.controls) {
            totalDiscovered += 1;
            if (c.sensitive) skippedSensitive += 1;
            else if (c.destructive) skippedDestructive += 1;
            else if (c.isSafeInteractive()) approved.append(c);
        }
    }

    if (approved.isEmpty()) {
        sr.durationMs = t.elapsed();
        sr.outcome = StepOutcome::Blocked;
        sr.reasonCode = QStringLiteral("NO_APPROVED_CONTROLS");
        sr.expected = QStringLiteral("At least 1 safe interactive control discovered");
        sr.observed = QStringLiteral("Discovered %1 control(s), 0 safe approved (sensitive=%2, destructive=%3)")
                          .arg(totalDiscovered).arg(skippedSensitive).arg(skippedDestructive);
        return sr;
    }

    const ResolvedStressProfile sp = resolveStressProfile(ctx);
    const int intervalMs = std::max(40, 1000 / sp.rateHz);
    sr.expected = QStringLiteral("Click up to %1 approved safe control(s) within %2 ms")
                      .arg(approved.size()).arg(sp.durationMs);

    int clickedCount = 0;
    bool stoppedOnFocusLoss = false;
    QString stopReason;

    QElapsedTimer burstTimer;
    burstTimer.start();
    while (burstTimer.elapsed() < sp.durationMs) {
        if (session.isCancelled()) {
            display->releaseAllKeys();
            session.result().runStatus = RunStatus::Cancelled;
            sr.durationMs = t.elapsed();
            sr.outcome = StepOutcome::Cancelled;
            sr.reasonCode = QStringLiteral("CANCELLED");
            sr.observed = QStringLiteral("Cancelled during stress_approved_controls after %1 click(s)").arg(clickedCount);
            return sr;
        }
        if (sp.stopOnFocusLoss) {
            const quint64 activeId = display->activeWindow();
            if (activeId != 0 && activeId != session.mainWindow.windowId) {
                stoppedOnFocusLoss = true;
                stopReason = QStringLiteral("Focus changed to 0x%1 after %2 click(s)")
                                 .arg(activeId, 0, 16).arg(clickedCount);
                break;
            }
        }
        if ((clickedCount % 4) == 0 && !hasAliveBusinessProc(session)) {
            sr.durationMs = t.elapsed();
            sr.outcome = StepOutcome::Fail;
            sr.reasonCode = QStringLiteral("STRESS_PROCESS_CRASHED");
            sr.observed = QStringLiteral("Business process exited during control stress after %1 click(s)").arg(clickedCount);
            return sr;
        }

        const ControlNode &target = approved[clickedCount % approved.size()];
        const QPoint pt = target.rect.center();
        if (!display->sendClick(pt.x(), pt.y(), 1)) {
            sr.durationMs = t.elapsed();
            sr.outcome = StepOutcome::Blocked;
            sr.reasonCode = QStringLiteral("CLICK_SEND_FAILED");
            sr.observed = QStringLiteral("Driver rejected click on '%1' at (%2,%3)")
                              .arg(target.name).arg(pt.x()).arg(pt.y());
            return sr;
        }
        clickedCount += 1;
        QThread::msleep(static_cast<unsigned long>(std::min(intervalMs, 250)));
    }

    if (!waitCooldown(sp.cooldownObserveMs, session)) {
        session.result().runStatus = RunStatus::Cancelled;
        sr.durationMs = t.elapsed();
        sr.outcome = StepOutcome::Cancelled;
        sr.reasonCode = QStringLiteral("CANCELLED");
        sr.observed = QStringLiteral("Cancelled during control stress cooldown");
        return sr;
    }

    const QImage postImg = display->captureWindow(session.mainWindow.windowId);
    const QString ev = recorder.saveScreenshot(
        QStringLiteral("%1_%2_post_ctrl_stress").arg(ctx.caseId, step.id), postImg);
    if (!ev.isEmpty()) {
        sr.evidencePaths.append(ev);
        ctx.caseEvidence.append(ev);
    }

    sr.durationMs = t.elapsed();
    sr.extra = QJsonObject{
        {"discovered_controls", totalDiscovered},
        {"approved_controls", approved.size()},
        {"clicked_controls", clickedCount},
        {"skipped_sensitive", skippedSensitive},
        {"skipped_destructive", skippedDestructive},
        {"stopped_on_focus_loss", stoppedOnFocusLoss},
        {"stop_reason", stopReason},
    };
    if (stoppedOnFocusLoss) {
        recorder.recordWarning(QStringLiteral("stress_approved_controls stopped early: %1").arg(stopReason));
    }
    sr.outcome = StepOutcome::Pass;
    sr.observed = QStringLiteral("Clicked %1 safe control(s) from %2 approved (discovered=%3, skipped_sensitive=%4, skipped_destructive=%5)")
                      .arg(clickedCount).arg(approved.size()).arg(totalDiscovered)
                      .arg(skippedSensitive).arg(skippedDestructive);
    return sr;
}

} // namespace

void StressActions::registerActions(StepExecutor &executor) {
    executor.registerHandler(QStringLiteral("stress_hotkey_burst"), executeStressHotkeyBurst);
    executor.registerHandler(QStringLiteral("stress_approved_controls"), executeStressApprovedControls);
}

} // namespace wv
