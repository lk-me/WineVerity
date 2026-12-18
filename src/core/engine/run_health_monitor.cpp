#include "engine/run_health_monitor.h"

#include "engine/failure_attributor.h"

namespace wv {

RunHealthMonitor::RunHealthMonitor(RunHealthConfig cfg)
    : m_cfg(cfg) {}

HealthCheckResult RunHealthMonitor::recordCaseOutcome(const CaseResult &cr,
                                                      qint64 monoMs,
                                                      bool dependencyChainBlock) {
    HealthCheckResult res;
    res.circuitOpen = m_circuitOpen;

    // Review-7 #5: Strictly exclude plan-time NOT_SUPPORTED, N/A, user SKIP / CANCELLED,
    // and upstream dependency-chain blocks from tripping the circuit breaker!
    const QString rcUpper = cr.reasonCode.trimmed().toUpper();
    if (cr.status == CaseStatus::NotSupported
        || cr.status == CaseStatus::NotApplicable
        || cr.status == CaseStatus::Skip
        || rcUpper == QLatin1String("CANCELLED")
        || rcUpper == QLatin1String("USER_CANCELLED")) {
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

    const QString rc = cr.reasonCode.trimmed().isEmpty()
        ? toString(cr.status)
        : cr.reasonCode.trimmed().toUpper();
    const bool isFastNonPass = (cr.durationMs >= 0 && cr.durationMs < m_cfg.fastFailDurationThresholdMs);
    m_window.append(WindowSample{monoMs, isFastNonPass, rc});

    if (rc == m_lastReasonCode) {
        m_consecutiveSameReason += 1;
    } else {
        m_lastReasonCode = rc;
        m_consecutiveSameReason = 1;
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
