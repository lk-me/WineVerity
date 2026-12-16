#pragma once

#include "report/result_aggregator.h"

#include <QHash>
#include <QList>
#include <QString>

namespace wv {

enum class ProcessRole {
    Business,
    WineInfra,
    Wrapper
};

struct ProcessSnapshot {
    qint64 pid = 0;
    qint64 ppid = 0;
    quint64 startTimeTicks = 0;
    QString comm;
    QString cmdline;
    char state = '?';
    ProcessRole role = ProcessRole::Business;
    quint64 cpuTicks = 0;
    bool hasRss = false;
    double rssMiB = 0.0;
    bool hasPss = false;
    double pssMiB = 0.0;
};

struct TelemetrySample {
    qint64 elapsedMs = 0;
    int businessProcCount = 0;
    int wineInfraProcCount = 0;
    int zombieCount = 0;
    bool hasRss = false;
    double totalRssMiB = 0.0;
    bool hasPss = false;
    double totalPssMiB = 0.0;
    bool hasCpu = false;
    double totalCpuPercent = 0.0; // 100% == 1 full CPU core
};

struct MemoryTrendEvaluation {
    QString trend; // "insufficient_samples", "stable", "suspected_growth"
    bool hasSlope = false;
    double slopeMiBPerMin = 0.0;
    QString metricUsed; // "pss", "rss", "none"
    int postWarmupSamples = 0;
};

struct SustainedCpuEvaluation {
    bool highCpuSustained = false;
    bool windowSufficient = false;
    qint64 observedWindowMs = 0;
    qint64 maxSustainedHighMs = 0;
    double peakCpuPercent = 0.0;
    int cpuSamples = 0;
};

class TelemetryMonitor {
public:
    explicit TelemetryMonitor(QString runId);

    // Scans /proc for processes tagged with WV_TASK_RUN_ID=<runId>.
    QList<ProcessSnapshot> scanTaskProcesses() const;

    // Captures a sample point, computes per-core CPU% delta vs previous sample.
    TelemetrySample sampleNow(qint64 elapsedMs);

    const QList<TelemetrySample> &samples() const { return m_samples; }

    // Writes assets/telemetry.csv
    bool writeCsv(const QString &csvPath, QString *errorOut) const;

    // Evaluates memory growth trend over post-warmup samples (A10 / T8).
    static MemoryTrendEvaluation evaluateMemoryTrend(const QList<TelemetrySample> &samples,
                                                     qint64 warmupMs,
                                                     int minSamples,
                                                     double slopeThresholdMiBPerMin = 32.0);

    // Evaluates sustained high-CPU duration over a sampling window (ignores single-sample spikes — T8).
    static SustainedCpuEvaluation evaluateSustainedHighCpu(const QList<TelemetrySample> &samples,
                                                           qint64 windowStartElapsedMs,
                                                           double thresholdPercent,
                                                           qint64 requiredDurationMs);

    // Terminates only processes owned by runId (SIGTERM -> wait -> SIGKILL).
    static int terminateTaskProcesses(const QString &runId, int graceMs = 3000);

private:
    QString m_runId;
    QHash<qint64, quint64> m_prevCpuTicks;
    qint64 m_prevSampleMs = -1;
    QList<TelemetrySample> m_samples;
};

} // namespace wv
