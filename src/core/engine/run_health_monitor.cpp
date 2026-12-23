#include "engine/run_health_monitor.h"

#include "engine/failure_attributor.h"

#include <QSet>

namespace wv {

namespace {

bool isSessionFatalAnomaly(const QString &rcUpper) {
    static const QSet<QString> kSessionFatalReasons = {
        QStringLiteral("WINDOW_ACTIVATE_FAILED"),
        QStringLiteral("DISPLAY_CAPTURE_FAILED"),
        QStringLiteral("FRAME_CAPTURE_FAILED"),
        QStringLiteral("APP_SESSION_LOST"),
        QStringLiteral("SESSION_UNOBSERVABLE"),
        QStringLiteral("WINDOW_FOCUS_LOST"),
        QStringLiteral("NO_TARGET_WINDOW"),
        QStringLiteral("TARGET_WINDOW_MISSING"),
        QStringLiteral("CONTROL_PROBE_CRASHED"),
        QStringLiteral("CONTROL_PROBE_FAILED"),
        QStringLiteral("CONTROL_PROBE_UNAVAILABLE"),
        QStringLiteral("CLICK_SEND_FAILED"),
        QStringLiteral("TEXT_INPUT_FAILED"),
        QStringLiteral("FAST_PASS_NO_EVIDENCE_GUARD"),
        QStringLiteral("DISPLAY_DRIVER_ERROR"),
    };
    return kSessionFatalReasons.contains(rcUpper);
}

bool isSessionOrFrameworkAnomaly(const CaseResult &cr, const QString &rcUpper) {
    if (isSessionFatalAnomaly(rcUpper) || rcUpper == QLatin1String("CLICK_TARGET_NOT_FOUND")) {
        return true;
    }
    return cr.attribution == FailureAttribution::Framework;
}

} // namespace

RunHealthMonitor::RunHealthMonitor(RunHealthConfig cfg)
    : m_cfg(cfg) {}

HealthCheckResult RunHealthMonitor::recordCaseOutcome(const CaseResult &cr,
                                                      qint64 monoMs,
                                                      bool dependencyChainBlock) {
    HealthCheckResult res;
    res.circuitOpen = m_circuitOpen;

    // Review-7 #5 & Follow-up Item #5:
    // Strictly exclude DISPATCHED_UNVERIFIED, plan-time NOT_SUPPORTED, N/A, SKIP/CANCELLED,
    // NO_BUSINESS_ASSERTION / NO_VERIFIED_ASSERTION / NO_ACTION_DISPATCHED, and dependency-chain blocks!
    // Circuit breaker ONLY counts session or framework anomalies (activation fail, null capture, session loss).
    const QString rcUpper = cr.reasonCode.trimmed().toUpper();
    if (cr.status == CaseStatus::DispatchedUnverified
        || cr.status == CaseStatus::NotSupported
        || cr.status == CaseStatus::NotApplicable
        || cr.status == CaseStatus::Skip
        || rcUpper == QLatin1String("CANCELLED")
        || rcUpper == QLatin1String("USER_CANCELLED")
        || rcUpper == QLatin1String("NO_BUSINESS_ASSERTION")
        || rcUpper == QLatin1String("NO_VERIFIED_ASSERTION")
        || rcUpper == QLatin1String("NO_ACTION_DISPATCHED")
        || rcUpper == QLatin1String("NO_BUSINESS_ASSERTION_DESIGN")) {
        return res;
    }
    if (dependencyChainBlock || FailureAttributor::isDependencyChainBlock(cr.reasonCode, cr.detail)) {
        return res;
    }

    // Prune sliding time window older than fastFailWindowMs
    const qint64 cutoff = monoMs - m_cfg.fastFailWindowMs;
    while (!m_window.isEmpty() && m_window.first().monoMs < cutoff) {
        m_window.removeFirst();
    }

    if (cr.status == CaseStatus::Pass) {
        m_lastReasonCode.clear();
        m_consecutiveSameReason = 0;
        m_window.append(WindowSample{monoMs, false, QString()});
        return res;
    }

    // Ignore non-session / non-framework outcomes (e.g. normal app functional FAILs or missing baselines)
    if (!isSessionOrFrameworkAnomaly(cr, rcUpper)) {
        return res;
    }

    const QString rc = cr.reasonCode.trimmed().isEmpty()
        ? toString(cr.status)
        : cr.reasonCode.trimmed().toUpper();
    const bool isFastNonPass = (cr.durationMs >= 0 && cr.durationMs < m_cfg.fastFailDurationThresholdMs);

    // U5: Genuine slow locator misses (CLICK_TARGET_NOT_FOUND with duration >= 50ms) mean a specific UI label
    // wasn't found — NOT a dead app or broken X11 session! Never trigger CONSECUTIVE_SAME_REASON app restarts
    // or abort 80+ downstream keyboard/editing cases on slow locator misses (still track <50ms spin loops in FAST_FAIL_STORM!).
    if (rc == QLatin1String("CLICK_TARGET_NOT_FOUND") && !isFastNonPass) {
        m_lastReasonCode.clear();
        m_consecutiveSameReason = 0;
        m_window.append(WindowSample{monoMs, false, rc});
        return res;
    }

    m_window.append(WindowSample{monoMs, isFastNonPass, rc});

    if (isSessionFatalAnomaly(rc)) {
        if (rc == m_lastReasonCode) {
            m_consecutiveSameReason += 1;
        } else {
            m_lastReasonCode = rc;
            m_consecutiveSameReason = 1;
        }
    } else {
        m_lastReasonCode.clear();
        m_consecutiveSameReason = 0;
    }
    res.consecutiveCount = m_consecutiveSameReason;
    res.dominantReasonCode = rc;

    if (m_cfg.consecutiveSameReasonLimit > 0
        && m_consecutiveSameReason >= m_cfg.consecutiveSameReasonLimit) {
        m_circuitOpen = true;
        res.circuitOpen = true;
        res.triggerCode = QStringLiteral("CONSECUTIVE_SAME_REASON");
        res.triggerReason = QStringLiteral("Reason '%1' repeated %2 consecutive runtime cases (limit=%3)")
                                .arg(rc).arg(m_consecutiveSameReason).arg(m_cfg.consecutiveSameReasonLimit);
        return res;
    }

    if (m_window.size() >= m_cfg.fastFailMinSamples) {
        int fastCnt = 0;
        for (const auto &s : m_window) {
            if (s.isFastNonPass) ++fastCnt;
        }
        const double ratio = static_cast<double>(fastCnt) / static_cast<double>(m_window.size());
        res.fastFailRatioObserved = ratio;
        if (ratio >= m_cfg.fastFailRatioThreshold) {
            m_circuitOpen = true;
            res.circuitOpen = true;
            res.triggerCode = QStringLiteral("FAST_FAIL_STORM");
            res.triggerReason = QStringLiteral("%1/%2 (%3%) runtime cases ended non-PASS in <%4 ms within %5 s window")
                                    .arg(fastCnt)
                                    .arg(m_window.size())
                                    .arg(ratio * 100.0, 0, 'f', 1)
                                    .arg(m_cfg.fastFailDurationThresholdMs)
                                    .arg(m_cfg.fastFailWindowMs / 1000);
            return res;
        }
    }

    return res;
}

void RunHealthMonitor::resetAfterRecovery() {
    m_lastReasonCode.clear();
    m_consecutiveSameReason = 0;
    m_window.clear();
    m_circuitOpen = false;
}

} // namespace wv
