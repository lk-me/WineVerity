#include "engine/stress_actions.h"

#include "ai/privacy_guard.h"
#include "engine/gui_lifecycle.h"
#include "probe/control_probe.h"

#include <QElapsedTimer>
#include <QJsonArray>
#include <QThread>

#include <algorithm>
#include <cmath>
#include <limits>

namespace wv {

namespace {

struct ResolvedStressProfile {
    int rateHz = 10;
    int durationMs = 3000;
    int cooldownObserveMs = 2000;
    bool stopOnFocusLoss = true;
    double minLoadRatio = 0.5;
    int plannedCount = 30;
    int minRequiredCount = 15;
};

ResolvedStressProfile resolveStressProfile(const StepExecutionContext &ctx) {
    ResolvedStressProfile p;
    int explicitMinDispatched = 0;
    if (ctx.currentCase && ctx.currentCase->hasStressProfile) {
        const QJsonObject &sp = ctx.currentCase->stressProfile;
        p.rateHz = std::clamp(sp.value(QLatin1String("rate_hz")).toInt(10), 1, 30);
        p.durationMs = std::clamp(sp.value(QLatin1String("duration_ms")).toInt(3000), 200, 30000);
        p.cooldownObserveMs = std::clamp(sp.value(QLatin1String("cooldown_observe_ms")).toInt(2000), 0, 15000);
        p.stopOnFocusLoss = sp.value(QLatin1String("stop_on_focus_loss")).toBool(true);
        if (sp.contains(QLatin1String("min_load_ratio"))) {
            p.minLoadRatio = std::clamp(sp.value(QLatin1String("min_load_ratio")).toDouble(0.5), 0.1, 1.0);
        }
        explicitMinDispatched = sp.value(QLatin1String("min_dispatched")).toInt(0);
    }
    p.plannedCount = std::max(1, (p.rateHz * p.durationMs) / 1000);
    if (explicitMinDispatched > 0) {
        p.minRequiredCount = std::clamp(explicitMinDispatched, 1, p.plannedCount);
    } else {
        p.minRequiredCount = std::max(1, static_cast<int>(std::ceil(p.plannedCount * p.minLoadRatio)));
    }
    return p;
}

// Monotonic absolute-time stress slot scheduler shared by hotkey burst & control click stress (R3).
// Strictly enforces BOTH plannedCount AND durationMs ceilings, waits cleanly across long intervals
// (e.g. 1 Hz = 1000 ms) without truncating sleep, skips overdue slots instead of burst-catching up,
// enforces minimum start-to-start spacing, and separates driver active time from observation window.
class StressPacer {
public:
    StressPacer(int rateHz, int durationMs, int plannedCount)
        : m_intervalMs(1000.0 / static_cast<double>(std::max(1, rateHz))),
          m_durationMs(std::max(1, durationMs)),
          m_plannedCount(std::max(1, plannedCount)) {}

    void start() {
        m_timer.start();
        m_slotIndex = 0;
        m_dispatched = 0;
        m_skippedLateSlots = 0;
        m_lastDispatchStartMs = -1;
        m_driverActiveMs = 0;
        m_finalElapsedMs = -1;
        m_dispatchStartTimesMs.clear();
    }

    void finish() {
        if (m_finalElapsedMs < 0) {
            m_finalElapsedMs = m_timer.elapsed();
        }
    }

    enum class SlotState {
        Ready,
        Finished,
        Cancelled,
        FocusLost,
    };

    SlotState waitForNextSlot(IDisplayDriver *display,
                              RunSession &session,
                              bool stopOnFocusLoss,
                              QString *stopReasonOut) {
        if (stopReasonOut) stopReasonOut->clear();
        if (m_dispatched >= m_plannedCount || m_slotIndex >= m_plannedCount) {
            return SlotState::Finished;
        }
        if (m_timer.elapsed() >= m_durationMs) {
            return SlotState::Finished;
        }

        // R3: Skip any expired slot past a small grace window (15% of interval) so slow driver calls
        // NEVER trigger a back-to-back catch-up burst against the next slot.
        const qint64 graceMs = static_cast<qint64>(std::floor(m_intervalMs * 0.15));
        const qint64 minSpacingMs = std::max<qint64>(1, static_cast<qint64>(std::floor(m_intervalMs * 0.85)));
        qint64 nowMs = m_timer.elapsed();
        while (m_slotIndex < m_plannedCount) {
            const qint64 slotMs = slotTargetMs(m_slotIndex);
            if (m_slotIndex > 0 && nowMs > slotMs + graceMs) {
                m_slotIndex += 1;
                m_skippedLateSlots += 1;
                continue;
            }
            break;
        }
        if (m_slotIndex >= m_plannedCount || nowMs >= m_durationMs) {
            return SlotState::Finished;
        }

        const qint64 minAllowedStartMs = (m_lastDispatchStartMs >= 0)
            ? (m_lastDispatchStartMs + minSpacingMs)
            : 0;
        const qint64 targetMs = std::max(slotTargetMs(m_slotIndex), minAllowedStartMs);
        if (targetMs >= m_durationMs && m_slotIndex > 0) {
            return SlotState::Finished;
        }

        // Wait in small cancellable slices until monotonic elapsed reaches exact slot target
        while (true) {
            if (session.isCancelled()) {
                return SlotState::Cancelled;
            }
            nowMs = m_timer.elapsed();
            if (nowMs >= m_durationMs) {
                return SlotState::Finished;
            }
            if (stopOnFocusLoss && display && session.mainWindow.windowId != 0) {
                const quint64 activeId = display->activeWindow();
                if (activeId != 0 && activeId != session.mainWindow.windowId) {
                    if (stopReasonOut) {
                        *stopReasonOut = QStringLiteral("Focus moved from 0x%1 to 0x%2 after %3 operation(s)")
                                             .arg(session.mainWindow.windowId, 0, 16)
                                             .arg(activeId, 0, 16)
                                             .arg(m_dispatched);
                    }
                    return SlotState::FocusLost;
                }
            }
            if (nowMs >= targetMs) {
                return SlotState::Ready;
            }
            const qint64 rem = std::min<qint64>(targetMs - nowMs, m_durationMs - nowMs);
            if (rem <= 0) {
                return (m_timer.elapsed() >= m_durationMs) ? SlotState::Finished : SlotState::Ready;
            }
            QThread::msleep(static_cast<unsigned long>(std::min<qint64>(rem, 25)));
        }
    }

    qint64 beginDispatch() const {
        return m_timer.elapsed();
    }

    void completeDispatch(qint64 dispatchStartMs) {
        const qint64 endMs = m_timer.elapsed();
        m_dispatchStartTimesMs.append(dispatchStartMs);
        m_lastDispatchStartMs = dispatchStartMs;
        if (endMs > dispatchStartMs) {
            m_driverActiveMs += (endMs - dispatchStartMs);
        }
        m_dispatched += 1;
        m_slotIndex += 1;
    }

    int dispatched() const { return m_dispatched; }
    int skippedLateSlots() const { return m_skippedLateSlots; }
    qint64 elapsedMs() const { return (m_finalElapsedMs >= 0) ? m_finalElapsedMs : m_timer.elapsed(); }
    qint64 driverActiveMs() const { return m_driverActiveMs; }

    qint64 observationWindowMs(bool stoppedEarly) const {
        const qint64 elapsed = elapsedMs();
        if (stoppedEarly) {
            return std::max<qint64>(elapsed, 1);
        }
        return std::max<qint64>(elapsed, static_cast<qint64>(m_durationMs));
    }

    double effectiveRateHz(bool stoppedEarly) const {
        if (m_dispatched <= 0) return 0.0;
        const qint64 winMs = observationWindowMs(stoppedEarly);
        return (winMs > 0)
            ? (static_cast<double>(m_dispatched) * 1000.0 / static_cast<double>(winMs))
            : 0.0;
    }

    void fillIntervalStats(QJsonObject *obj, bool stoppedEarly) const {
        if (!obj) return;
        const qint64 winMs = observationWindowMs(stoppedEarly);
        const double effHz = std::round(effectiveRateHz(stoppedEarly) * 100.0) / 100.0;
        obj->insert(QStringLiteral("skipped_late_slots"), m_skippedLateSlots);
        obj->insert(QStringLiteral("driver_active_ms"), m_driverActiveMs);
        obj->insert(QStringLiteral("observation_window_ms"), winMs);
        obj->insert(QStringLiteral("effective_rate_hz"), effHz);
        if (m_dispatchStartTimesMs.size() >= 2) {
            qint64 minGap = std::numeric_limits<qint64>::max();
            qint64 maxGap = 0;
            qint64 sumGap = 0;
            for (int i = 1; i < m_dispatchStartTimesMs.size(); ++i) {
                const qint64 g = std::max<qint64>(0, m_dispatchStartTimesMs[i] - m_dispatchStartTimesMs[i - 1]);
                minGap = std::min(minGap, g);
                maxGap = std::max(maxGap, g);
                sumGap += g;
            }
            const double avgGap = static_cast<double>(sumGap) / static_cast<double>(m_dispatchStartTimesMs.size() - 1);
            obj->insert(QStringLiteral("has_adjacent_interval"), true);
            obj->insert(QStringLiteral("min_interval_ms"), static_cast<int>(minGap));
            obj->insert(QStringLiteral("max_interval_ms"), static_cast<int>(maxGap));
            obj->insert(QStringLiteral("avg_interval_ms"), std::round(avgGap * 100.0) / 100.0);
        } else {
            obj->insert(QStringLiteral("has_adjacent_interval"), false);
            obj->insert(QStringLiteral("min_interval_ms"), QJsonValue::Null);
            obj->insert(QStringLiteral("max_interval_ms"), QJsonValue::Null);
            obj->insert(QStringLiteral("avg_interval_ms"), QJsonValue::Null);
        }
    }

private:
    qint64 slotTargetMs(int idx) const {
        return static_cast<qint64>(std::llround(static_cast<double>(idx) * m_intervalMs));
    }

    double m_intervalMs = 100.0;
    int m_durationMs = 3000;
    int m_plannedCount = 30;
    QElapsedTimer m_timer;
    int m_slotIndex = 0;
    int m_dispatched = 0;
    int m_skippedLateSlots = 0;
    qint64 m_lastDispatchStartMs = -1;
    qint64 m_driverActiveMs = 0;
    qint64 m_finalElapsedMs = -1;
    QList<qint64> m_dispatchStartTimesMs;
};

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
        QThread::msleep(50);
    }
    return true;
}

bool probeRecovery(IDisplayDriver *display, const RunSession &session, int *recoveryMsOut) {
    if (recoveryMsOut) *recoveryMsOut = -1;
    if (!display || session.mainWindow.windowId == 0) return false;
    if (session.mainWindow.supportsPing && session.availableCaps.contains(QStringLiteral("window_ping"))) {
        int rtt = -1;
        const bool ok = display->pingWindow(session.mainWindow.windowId, 5000, &rtt);
        if (recoveryMsOut) *recoveryMsOut = rtt;
        return ok;
    }
    return hasAliveBusinessProc(session);
}

// Non-blocking observable response check during burst (never counts unknown focus=0 as response!)
bool probeObservableFeedback(IDisplayDriver *display, const RunSession &session) {
    if (!display || session.mainWindow.windowId == 0) return false;
    if (session.mainWindow.supportsPing && session.availableCaps.contains(QStringLiteral("window_ping"))) {
        int rtt = -1;
        return display->pingWindow(session.mainWindow.windowId, 300, &rtt);
    }
    return false;
}

// Records the actual effective target_descriptors into the run's frozen plan step so that
// later FixedStressReplay runs targeting the exact same controls have an explicit comparable contract (R2).
void freezeEffectiveTargetsIntoPlan(RunSession &session,
                                    const QString &caseId,
                                    const QString &stepId,
                                    const QJsonArray &targetDescriptors) {
    if (targetDescriptors.isEmpty()) return;
    for (TestCaseSpec &tc : session.result().plan.cases) {
        if (tc.caseId != caseId) continue;
        for (StepSpec &st : tc.steps) {
            if (st.id == stepId && !st.params.contains(QLatin1String("target_descriptors"))) {
                st.params.insert(QStringLiteral("target_descriptors"), targetDescriptors);
            }
        }
    }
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
    (void)GuiLifecycle::ensureLiveMainWindow(session, &recorder);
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
    sr.expected = QStringLiteral("Dispatch %1..%2 bounded hotkey combos (%3 Hz, %4 ms, cooldown %5 ms) and recover")
                      .arg(sp.minRequiredCount).arg(sp.plannedCount)
                      .arg(sp.rateHz).arg(sp.durationMs).arg(sp.cooldownObserveMs);

    if (!display->activateWindow(session.mainWindow.windowId)) {
        sr.durationMs = t.elapsed();
        sr.outcome = StepOutcome::Blocked;
        sr.reasonCode = QStringLiteral("WINDOW_ACTIVATE_FAILED");
        sr.observed = QStringLiteral("Could not focus main window before hotkey burst");
        return sr;
    }

    int focusIntactCount = 0;
    int focusUnknownCount = 0;
    int observedFeedbackProbes = 0;
    int responsiveFeedbackProbes = 0;
    bool stoppedOnFocusLoss = false;
    bool stoppedOnSensitive = false;
    QString stopReason;

    const int probeStride = std::max(1, sp.plannedCount / 6);
    StressPacer pacer(sp.rateHz, sp.durationMs, sp.plannedCount);
    pacer.start();

    while (true) {
        QString waitStop;
        const StressPacer::SlotState st = pacer.waitForNextSlot(display, session, sp.stopOnFocusLoss, &waitStop);
        if (st == StressPacer::SlotState::Finished) break;
        if (st == StressPacer::SlotState::Cancelled) {
            display->releaseAllKeys();
            session.result().runStatus = RunStatus::Cancelled;
            sr.durationMs = t.elapsed();
            sr.outcome = StepOutcome::Cancelled;
            sr.reasonCode = QStringLiteral("CANCELLED");
            sr.observed = QStringLiteral("Cancelled during stress_hotkey_burst after %1 combo(s)").arg(pacer.dispatched());
            return sr;
        }
        if (st == StressPacer::SlotState::FocusLost) {
            display->releaseAllKeys();
            stoppedOnFocusLoss = true;
            stopReason = waitStop;
            break;
        }

        const quint64 activeId = display->activeWindow();
        for (const WindowInfo &w : display->listWindows()) {
            if (w.windowId == activeId) {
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

        if ((pacer.dispatched() % 5) == 0 && !hasAliveBusinessProc(session)) {
            display->releaseAllKeys();
            sr.durationMs = t.elapsed();
            sr.outcome = StepOutcome::Fail;
            sr.reasonCode = QStringLiteral("STRESS_PROCESS_CRASHED");
            sr.observed = QStringLiteral("Business process disappeared mid-burst after %1 combo(s)").arg(pacer.dispatched());
            return sr;
        }

        const QStringList &combo = combos[pacer.dispatched() % combos.size()];
        const qint64 dispatchStartMs = pacer.beginDispatch();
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
            stopReason = kr.detail;
            break;
        }

        pacer.completeDispatch(dispatchStartMs);
        const quint64 postActive = display->activeWindow();
        if (postActive == session.mainWindow.windowId) {
            focusIntactCount += 1;
        } else if (postActive == 0) {
            focusUnknownCount += 1;
        }

        if ((pacer.dispatched() % probeStride) == 0 || pacer.dispatched() == sp.plannedCount) {
            observedFeedbackProbes += 1;
            if (probeObservableFeedback(display, session)) {
                responsiveFeedbackProbes += 1;
            }
        }
    }

    pacer.finish();
    const bool stoppedEarly = stoppedOnFocusLoss || stoppedOnSensitive || !stopReason.isEmpty();
    const int dispatchedCount = pacer.dispatched();
    const qint64 actualDurationMs = pacer.elapsedMs();
    const double actualRateHz = pacer.effectiveRateHz(stoppedEarly);

    display->releaseAllKeys();
    if (!waitCooldown(sp.cooldownObserveMs, session)) {
        session.result().runStatus = RunStatus::Cancelled;
        sr.durationMs = t.elapsed();
        sr.outcome = StepOutcome::Cancelled;
        sr.reasonCode = QStringLiteral("CANCELLED");
        sr.observed = QStringLiteral("Cancelled during stress cooldown");
        return sr;
    }

    if (!hasAliveBusinessProc(session)) {
        sr.durationMs = t.elapsed();
        sr.outcome = StepOutcome::Fail;
        sr.reasonCode = QStringLiteral("STRESS_POST_COOLDOWN_CRASH");
        sr.observed = QStringLiteral("Business process absent after cooldown (dispatched=%1/%2)")
                          .arg(dispatchedCount).arg(sp.plannedCount);
        return sr;
    }

    int recoveryMs = -1;
    const bool recoveredResponsive = probeRecovery(display, session, &recoveryMs);

    const QImage postImg = recorder.captureRootEvidenceFrame(session.mainWindow.windowId);
    const QString ev = recorder.saveScreenshot(
        QStringLiteral("%1_%2_post_stress").arg(ctx.caseId, step.id), postImg);
    if (!ev.isEmpty()) {
        sr.evidencePaths.append(ev);
        ctx.caseEvidence.append(ev);
    }

    sr.durationMs = t.elapsed();
    sr.extra = QJsonObject{
        {"case_id", ctx.caseId},
        {"step_id", step.id},
        {"action", step.action},
        {"planned_count", sp.plannedCount},
        {"min_required_count", sp.minRequiredCount},
        {"dispatched_count", dispatchedCount},
        {"sent_combos", dispatchedCount},
        {"focus_intact_count", focusIntactCount},
        {"focus_unknown_count", focusUnknownCount},
        {"observed_feedback_probes", observedFeedbackProbes},
        {"responsive_feedback_probes", responsiveFeedbackProbes},
        {"effective_response_count", responsiveFeedbackProbes},
        {"target_rate_hz", sp.rateHz},
        {"actual_rate_hz", std::round(actualRateHz * 100.0) / 100.0},
        {"planned_duration_ms", sp.durationMs},
        {"actual_duration_ms", actualDurationMs},
        {"cooldown_observe_ms", sp.cooldownObserveMs},
        {"stopped_early", stoppedEarly},
        {"stopped_on_focus_loss", stoppedOnFocusLoss},
        {"stopped_on_sensitive", stoppedOnSensitive},
        {"stop_reason", stopReason},
        {"recovered_responsive", recoveredResponsive},
        {"recovery_ms", recoveryMs},
    };
    pacer.fillIntervalStats(&sr.extra, stoppedEarly);
    session.stressStepResults.append(sr.extra);

    if (stoppedEarly) {
        recorder.recordWarning(QStringLiteral("stress_hotkey_burst stopped early: %1").arg(stopReason));
    }

    if (dispatchedCount <= 0) {
        sr.outcome = StepOutcome::Blocked;
        sr.reasonCode = QStringLiteral("STRESS_ZERO_LOAD");
        sr.observed = QStringLiteral("Dispatched 0/%1 hotkey combos (min_required=%2, stop_reason=%3)")
                          .arg(sp.plannedCount).arg(sp.minRequiredCount)
                          .arg(stopReason.isEmpty() ? QStringLiteral("none") : stopReason);
        return sr;
    }
    if (dispatchedCount < sp.minRequiredCount) {
        sr.outcome = StepOutcome::Blocked;
        sr.reasonCode = QStringLiteral("STRESS_LOAD_INSUFFICIENT");
        sr.observed = QStringLiteral("Dispatched %1/%2 hotkey combos (< min_required=%3, rate=%4 Hz, stop_reason=%5)")
                          .arg(dispatchedCount).arg(sp.plannedCount).arg(sp.minRequiredCount)
                          .arg(actualRateHz, 0, 'f', 2)
                          .arg(stopReason.isEmpty() ? QStringLiteral("rate_limited") : stopReason);
        return sr;
    }
    if (!recoveredResponsive) {
        sr.outcome = StepOutcome::Fail;
        sr.reasonCode = QStringLiteral("STRESS_RECOVERY_UNRESPONSIVE");
        sr.observed = QStringLiteral("Window did not recover responsiveness after %1/%2 combos")
                          .arg(dispatchedCount).arg(sp.plannedCount);
        return sr;
    }

    ctx.hadInteractiveAction = true;
    ctx.hadObservableBusinessEffect = true;
    ctx.hadBusinessAssertionVerified = true;
    sr.dispatchStatus = DispatchStatus::Dispatched;
    sr.verificationStatus = VerificationStatus::Verified;
    sr.isAssertion = true;
    sr.assertionExecuted = true;
    sr.outcome = StepOutcome::Pass;
    sr.observed = QStringLiteral("Dispatched %1/%2 hotkey combos (rate=%3 Hz, focus_intact=%4, probes=%5/%6, recovery=%7 ms)")
                      .arg(dispatchedCount).arg(sp.plannedCount)
                      .arg(actualRateHz, 0, 'f', 2)
                      .arg(focusIntactCount)
                      .arg(responsiveFeedbackProbes).arg(observedFeedbackProbes)
                      .arg(recoveryMs);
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
    (void)GuiLifecycle::ensureLiveMainWindow(session, &recorder);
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
    QList<ControlNode> allSafe;
    for (const auto &w : tree.windows) {
        for (const auto &c : w.controls) {
            totalDiscovered += 1;
            if (c.sensitive) skippedSensitive += 1;
            else if (c.destructive) skippedDestructive += 1;
            else if (c.isSafeInteractive()) allSafe.append(c);
        }
    }

    QList<ControlNode> approved;
    const QJsonArray explicitDescs = step.params.value(QLatin1String("target_descriptors")).toArray();
    if (!explicitDescs.isEmpty()) {
        // R5: Relocate EVERY declared semantic target uniquely and preserve exact order!
        // Any missing or ambiguous target MUST BLOCK rather than silently skipping it.
        for (int i = 0; i < explicitDescs.size(); ++i) {
            const QJsonObject d = explicitDescs[i].toObject();
            const QString wantName = d.value(QLatin1String("name")).toString().trimmed();
            const QString wantRole = d.value(QLatin1String("role")).toString().trimmed();
            const QString wantClass = d.value(QLatin1String("class_name")).toString().trimmed();

            QList<ControlNode> matches;
            for (const ControlNode &c : allSafe) {
                if (!wantName.isEmpty() && c.name.compare(wantName, Qt::CaseInsensitive) != 0) continue;
                if (!wantRole.isEmpty() && c.role.compare(wantRole, Qt::CaseInsensitive) != 0) continue;
                if (!wantClass.isEmpty() && c.className.compare(wantClass, Qt::CaseInsensitive) != 0) continue;
                matches.append(c);
            }
            if (matches.isEmpty()) {
                sr.durationMs = t.elapsed();
                sr.outcome = StepOutcome::Blocked;
                sr.reasonCode = QStringLiteral("STRESS_TARGET_MISSING");
                sr.expected = QStringLiteral("Relocate declared target[%1] ('%2' / '%3' / '%4')")
                                  .arg(i).arg(wantName, wantRole, wantClass);
                sr.observed = QStringLiteral("Declared semantic target[%1] '%2' (role=%3, class=%4) not found in live control tree")
                                  .arg(i).arg(wantName, wantRole, wantClass);
                return sr;
            }
            if (matches.size() > 1) {
                sr.durationMs = t.elapsed();
                sr.outcome = StepOutcome::Blocked;
                sr.reasonCode = QStringLiteral("STRESS_TARGET_AMBIGUOUS");
                sr.expected = QStringLiteral("Unique semantic match for target[%1] ('%2')").arg(i).arg(wantName);
                sr.observed = QStringLiteral("Declared semantic target[%1] '%2' matched %3 controls ambiguously")
                                  .arg(i).arg(wantName).arg(matches.size());
                return sr;
            }
            approved.append(matches.first());
        }
    } else {
        const QString wantName = step.params.value(QLatin1String("target_name")).toString().trimmed();
        const QString wantRole = step.params.value(QLatin1String("target_role")).toString().trimmed();
        const QString wantClass = step.params.value(QLatin1String("target_class")).toString().trimmed();
        for (const ControlNode &c : allSafe) {
            if (!wantName.isEmpty() && c.name.compare(wantName, Qt::CaseInsensitive) != 0) continue;
            if (!wantRole.isEmpty() && c.role.compare(wantRole, Qt::CaseInsensitive) != 0) continue;
            if (!wantClass.isEmpty() && c.className.compare(wantClass, Qt::CaseInsensitive) != 0) continue;
            approved.append(c);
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

    QJsonArray targetDescriptors;
    for (const ControlNode &c : approved) {
        targetDescriptors.append(QJsonObject{
            {"name", c.name},
            {"role", c.role},
            {"class_name", c.className},
        });
    }
    // R2: Freeze discovered effective targets onto the run's plan step for honest comparability
    freezeEffectiveTargetsIntoPlan(session, ctx.caseId, step.id, targetDescriptors);

    const ResolvedStressProfile sp = resolveStressProfile(ctx);
    sr.expected = QStringLiteral("Dispatch %1..%2 clicks across %3 approved control(s) (%4 Hz, %5 ms) and recover")
                      .arg(sp.minRequiredCount).arg(sp.plannedCount).arg(approved.size())
                      .arg(sp.rateHz).arg(sp.durationMs);

    // R5: Total stress budget MUST cover at least 1 planned click per approved target; NEVER leave a target at 0 quota!
    if (sp.plannedCount < approved.size()) {
        sr.durationMs = t.elapsed();
        sr.outcome = StepOutcome::Blocked;
        sr.reasonCode = QStringLiteral("STRESS_BUDGET_INSUFFICIENT_FOR_TARGETS");
        sr.observed = QStringLiteral("Total planned_count (%1) is smaller than approved target count (%2); refusing partial-target stress without inflating dispatch count")
                          .arg(sp.plannedCount).arg(approved.size());
        sr.extra = QJsonObject{
            {"case_id", ctx.caseId},
            {"step_id", step.id},
            {"action", step.action},
            {"discovered_controls", totalDiscovered},
            {"approved_controls", approved.size()},
            {"target_descriptors", targetDescriptors},
            {"planned_count", sp.plannedCount},
            {"min_required_count", sp.minRequiredCount},
            {"dispatched_count", 0},
        };
        return sr;
    }

    if (!display->activateWindow(session.mainWindow.windowId)) {
        sr.durationMs = t.elapsed();
        sr.outcome = StepOutcome::Blocked;
        sr.reasonCode = QStringLiteral("WINDOW_ACTIVATE_FAILED");
        sr.observed = QStringLiteral("Could not focus main window before control stress");
        return sr;
    }

    QVector<int> perTargetDispatched(approved.size(), 0);
    QVector<int> perTargetPlanned(approved.size(), 0);
    for (int k = 0; k < sp.plannedCount; ++k) {
        perTargetPlanned[k % approved.size()] += 1;
    }

    int focusIntactCount = 0;
    int focusUnknownCount = 0;
    int observedFeedbackProbes = 0;
    int responsiveFeedbackProbes = 0;
    bool stoppedOnFocusLoss = false;
    bool stoppedOnSensitive = false;
    QString stopReason;

    const int probeStride = std::max(1, sp.plannedCount / 6);
    StressPacer pacer(sp.rateHz, sp.durationMs, sp.plannedCount);
    pacer.start();

    while (true) {
        QString waitStop;
        const StressPacer::SlotState st = pacer.waitForNextSlot(display, session, sp.stopOnFocusLoss, &waitStop);
        if (st == StressPacer::SlotState::Finished) break;
        if (st == StressPacer::SlotState::Cancelled) {
            display->releaseAllKeys();
            session.result().runStatus = RunStatus::Cancelled;
            sr.durationMs = t.elapsed();
            sr.outcome = StepOutcome::Cancelled;
            sr.reasonCode = QStringLiteral("CANCELLED");
            sr.observed = QStringLiteral("Cancelled during stress_approved_controls after %1 click(s)").arg(pacer.dispatched());
            return sr;
        }
        if (st == StressPacer::SlotState::FocusLost) {
            stoppedOnFocusLoss = true;
            stopReason = waitStop;
            break;
        }

        const quint64 activeId = display->activeWindow();
        for (const WindowInfo &w : display->listWindows()) {
            if (w.windowId == activeId) {
                const PrivacyCheckResult activePriv = PrivacyGuard::checkScreenContext(w.title);
                if (!activePriv.safeToSend) {
                    stoppedOnSensitive = true;
                    stopReason = activePriv.blockReason;
                }
                break;
            }
        }
        if (stoppedOnSensitive) break;

        if ((pacer.dispatched() % 4) == 0 && !hasAliveBusinessProc(session)) {
            sr.durationMs = t.elapsed();
            sr.outcome = StepOutcome::Fail;
            sr.reasonCode = QStringLiteral("STRESS_PROCESS_CRASHED");
            sr.observed = QStringLiteral("Business process exited during control stress after %1 click(s)").arg(pacer.dispatched());
            return sr;
        }

        const int targetIdx = pacer.dispatched() % approved.size();
        const ControlNode &target = approved[targetIdx];
        const QPoint pt = target.rect.center();
        const qint64 dispatchStartMs = pacer.beginDispatch();
        if (!display->sendClick(pt.x(), pt.y(), 1)) {
            stopReason = QStringLiteral("Driver rejected click on '%1' at (%2,%3)")
                             .arg(target.name).arg(pt.x()).arg(pt.y());
            break;
        }

        pacer.completeDispatch(dispatchStartMs);
        perTargetDispatched[targetIdx] += 1;

        const quint64 postActive = display->activeWindow();
        if (postActive == session.mainWindow.windowId) {
            focusIntactCount += 1;
        } else if (postActive == 0) {
            focusUnknownCount += 1;
        }

        if ((pacer.dispatched() % probeStride) == 0 || pacer.dispatched() == sp.plannedCount) {
            observedFeedbackProbes += 1;
            if (probeObservableFeedback(display, session)) {
                responsiveFeedbackProbes += 1;
            }
        }
    }

    pacer.finish();
    const bool stoppedEarly = stoppedOnFocusLoss || stoppedOnSensitive || !stopReason.isEmpty();
    const int dispatchedCount = pacer.dispatched();
    const qint64 actualDurationMs = pacer.elapsedMs();
    const double actualRateHz = pacer.effectiveRateHz(stoppedEarly);

    if (!waitCooldown(sp.cooldownObserveMs, session)) {
        session.result().runStatus = RunStatus::Cancelled;
        sr.durationMs = t.elapsed();
        sr.outcome = StepOutcome::Cancelled;
        sr.reasonCode = QStringLiteral("CANCELLED");
        sr.observed = QStringLiteral("Cancelled during control stress cooldown");
        return sr;
    }

    if (!hasAliveBusinessProc(session)) {
        sr.durationMs = t.elapsed();
        sr.outcome = StepOutcome::Fail;
        sr.reasonCode = QStringLiteral("STRESS_POST_COOLDOWN_CRASH");
        sr.observed = QStringLiteral("Business process exited during cooldown after %1/%2 click(s)")
                          .arg(dispatchedCount).arg(sp.plannedCount);
        return sr;
    }

    int recoveryMs = -1;
    const bool recoveredResponsive = probeRecovery(display, session, &recoveryMs);

    const QImage postImg = recorder.captureRootEvidenceFrame(session.mainWindow.windowId);
    const QString ev = recorder.saveScreenshot(
        QStringLiteral("%1_%2_post_ctrl_stress").arg(ctx.caseId, step.id), postImg);
    if (!ev.isEmpty()) {
        sr.evidencePaths.append(ev);
        ctx.caseEvidence.append(ev);
    }

    QJsonArray perTargetArr;
    bool anyTargetStarved = false;
    QString starvedDetail;
    for (int i = 0; i < approved.size(); ++i) {
        const int minForTarget = std::max(1, static_cast<int>(std::ceil(perTargetPlanned[i] * sp.minLoadRatio)));
        perTargetArr.append(QJsonObject{
            {"name", approved[i].name},
            {"role", approved[i].role},
            {"class_name", approved[i].className},
            {"planned_count", perTargetPlanned[i]},
            {"min_required_count", minForTarget},
            {"dispatched_count", perTargetDispatched[i]},
        });
        if (perTargetPlanned[i] < 1 || perTargetDispatched[i] < minForTarget) {
            anyTargetStarved = true;
            starvedDetail = QStringLiteral("target '%1' received %2/%3 clicks (< min=%4)")
                                .arg(approved[i].name)
                                .arg(perTargetDispatched[i])
                                .arg(perTargetPlanned[i])
                                .arg(minForTarget);
        }
    }

    sr.durationMs = t.elapsed();
    sr.extra = QJsonObject{
        {"case_id", ctx.caseId},
        {"step_id", step.id},
        {"action", step.action},
        {"discovered_controls", totalDiscovered},
        {"approved_controls", approved.size()},
        {"target_descriptors", targetDescriptors},
        {"per_target_counts", perTargetArr},
        {"planned_count", sp.plannedCount},
        {"min_required_count", sp.minRequiredCount},
        {"dispatched_count", dispatchedCount},
        {"clicked_controls", dispatchedCount},
        {"focus_intact_count", focusIntactCount},
        {"focus_unknown_count", focusUnknownCount},
        {"observed_feedback_probes", observedFeedbackProbes},
        {"responsive_feedback_probes", responsiveFeedbackProbes},
        {"effective_response_count", responsiveFeedbackProbes},
        {"target_rate_hz", sp.rateHz},
        {"actual_rate_hz", std::round(actualRateHz * 100.0) / 100.0},
        {"planned_duration_ms", sp.durationMs},
        {"actual_duration_ms", actualDurationMs},
        {"cooldown_observe_ms", sp.cooldownObserveMs},
        {"skipped_sensitive", skippedSensitive},
        {"skipped_destructive", skippedDestructive},
        {"stopped_early", stoppedEarly},
        {"stopped_on_focus_loss", stoppedOnFocusLoss},
        {"stopped_on_sensitive", stoppedOnSensitive},
        {"stop_reason", stopReason},
        {"recovered_responsive", recoveredResponsive},
        {"recovery_ms", recoveryMs},
    };
    pacer.fillIntervalStats(&sr.extra, stoppedEarly);
    session.stressStepResults.append(sr.extra);

    if (stoppedEarly) {
        recorder.recordWarning(QStringLiteral("stress_approved_controls stopped early: %1").arg(stopReason));
    }

    if (dispatchedCount <= 0) {
        sr.outcome = StepOutcome::Blocked;
        sr.reasonCode = QStringLiteral("STRESS_ZERO_LOAD");
        sr.observed = QStringLiteral("Clicked 0/%1 approved controls (min_required=%2, stop_reason=%3)")
                          .arg(sp.plannedCount).arg(sp.minRequiredCount)
                          .arg(stopReason.isEmpty() ? QStringLiteral("none") : stopReason);
        return sr;
    }
    if (dispatchedCount < sp.minRequiredCount || anyTargetStarved) {
        sr.outcome = StepOutcome::Blocked;
        sr.reasonCode = QStringLiteral("STRESS_LOAD_INSUFFICIENT");
        sr.observed = anyTargetStarved
            ? QStringLiteral("Control load insufficient: %1 (total=%2/%3, stop_reason=%4)")
                  .arg(starvedDetail).arg(dispatchedCount).arg(sp.plannedCount)
                  .arg(stopReason.isEmpty() ? QStringLiteral("rate_limited") : stopReason)
            : QStringLiteral("Clicked %1/%2 approved controls (< min_required=%3, rate=%4 Hz, stop_reason=%5)")
                  .arg(dispatchedCount).arg(sp.plannedCount).arg(sp.minRequiredCount)
                  .arg(actualRateHz, 0, 'f', 2)
                  .arg(stopReason.isEmpty() ? QStringLiteral("rate_limited") : stopReason);
        return sr;
    }
    if (!recoveredResponsive) {
        sr.outcome = StepOutcome::Fail;
        sr.reasonCode = QStringLiteral("STRESS_RECOVERY_UNRESPONSIVE");
        sr.observed = QStringLiteral("Window failed responsiveness recovery after %1/%2 clicks")
                          .arg(dispatchedCount).arg(sp.plannedCount);
        return sr;
    }

    ctx.hadInteractiveAction = true;
    ctx.hadObservableBusinessEffect = true;
    ctx.hadBusinessAssertionVerified = true;
    sr.dispatchStatus = DispatchStatus::Dispatched;
    sr.verificationStatus = VerificationStatus::Verified;
    sr.isAssertion = true;
    sr.assertionExecuted = true;
    sr.outcome = StepOutcome::Pass;
    sr.observed = QStringLiteral("Clicked %1/%2 safe control(s) across %3 target(s) (rate=%4 Hz, focus_intact=%5, probes=%6/%7, recovery=%8 ms)")
                      .arg(dispatchedCount).arg(sp.plannedCount).arg(approved.size())
                      .arg(actualRateHz, 0, 'f', 2)
                      .arg(focusIntactCount)
                      .arg(responsiveFeedbackProbes).arg(observedFeedbackProbes)
                      .arg(recoveryMs);
    return sr;
}

} // namespace

void StressActions::registerActions(StepExecutor &executor) {
    executor.registerHandler(QStringLiteral("stress_hotkey_burst"), executeStressHotkeyBurst);
    executor.registerHandler(QStringLiteral("stress_approved_controls"), executeStressApprovedControls);
}

} // namespace wv
