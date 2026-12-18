#pragma once

#include "report/result_aggregator.h"

#include <QList>
#include <QString>
#include <QtGlobal>

namespace wv {

struct RunHealthConfig {
    int consecutiveSameReasonLimit = 5;
    qint64 fastFailWindowMs = 60000;
    int fastFailMinSamples = 6;
    double fastFailRatioThreshold = 0.80;
    qint64 fastFailDurationThresholdMs = 50;
};

struct HealthCheckResult {
    bool circuitOpen = false;
    QString triggerCode;   // "CONSECUTIVE_SAME_REASON" | "FAST_FAIL_STORM"
    QString triggerReason;
    QString dominantReasonCode;
    int consecutiveCount = 0;
    double fastFailRatioObserved = 0.0;
};

// A5: Runtime health monitor & circuit breaker.
// Explicitly excludes upstream dependency blocks (UPSTREAM_FAILED / dependency PRECONDITION_NOT_MET),
// plan-time NOT_SUPPORTED, and user-initiated SKIP/CANCELLED from tripping the breaker (Review-7 #5).
class RunHealthMonitor {
public:
    explicit RunHealthMonitor(RunHealthConfig cfg = RunHealthConfig{});

    HealthCheckResult recordCaseOutcome(const CaseResult &cr,
                                        qint64 monoMs,
                                        bool dependencyChainBlock = false);
    void resetAfterRecovery();

    bool isCircuitOpen() const { return m_circuitOpen; }
    const RunHealthConfig &config() const { return m_cfg; }

private:
    struct WindowSample {
        qint64 monoMs = 0;
        bool isFastNonPass = false;
        QString reasonCode;
    };

    RunHealthConfig m_cfg;
    QString m_lastReasonCode;
    int m_consecutiveSameReason = 0;
    QList<WindowSample> m_window;
    bool m_circuitOpen = false;
};

} // namespace wv
