#include "engine/telemetry_actions.h"

#include <QElapsedTimer>
#include <QThread>

#include <algorithm>

namespace wv {

void TelemetryActions::registerActions(StepExecutor &executor) {
    executor.registerHandler(QStringLiteral("snapshot_process_tree"), &TelemetryActions::snapshotProcessTree);
    executor.registerHandler(QStringLiteral("wait_idle"), &TelemetryActions::waitIdle);
    executor.registerHandler(QStringLiteral("assert_business_process_alive"), &TelemetryActions::assertBusinessProcessAlive);
    executor.registerHandler(QStringLiteral("sample_memory_window"), &TelemetryActions::sampleMemoryWindow);
    executor.registerHandler(QStringLiteral("assert_no_oom_crash"), &TelemetryActions::assertNoOomCrash);
    executor.registerHandler(QStringLiteral("sample_cpu_window"), &TelemetryActions::sampleCpuWindow);
}

StepResult TelemetryActions::snapshotProcessTree(const StepSpec &step,
                                                 StepExecutionContext &,
                                                 RunSession &session,
                                                 RunRecorder &) {
    StepResult sr;
    sr.stepId = step.id;
    sr.action = step.action;
    sr.expected = QStringLiteral("Snapshot task process tree");

    QElapsedTimer t;
    t.start();
    const auto smp = session.telemetry().sampleNow(session.elapsedMs());
    sr.durationMs = t.elapsed();
    sr.outcome = StepOutcome::Pass;
    sr.observed = QStringLiteral("business_procs=%1, wine_infra=%2, zombies=%3")
                      .arg(smp.businessProcCount)
                      .arg(smp.wineInfraProcCount)
                      .arg(smp.zombieCount);
    return sr;
}

StepResult TelemetryActions::waitIdle(const StepSpec &step,
                                      StepExecutionContext &,
                                      RunSession &session,
                                      RunRecorder &) {
    StepResult sr;
    sr.stepId = step.id;
    sr.action = step.action;
    const bool hasOverride = (session.options().steadySampleMsOverride > 0);
    const int planWaitMs = step.params.value(QLatin1String("timeout_ms")).toInt(1000);
    const int waitMs = hasOverride ? session.options().steadySampleMsOverride : std::max(0, planWaitMs);
    const QString durationSource = hasOverride ? QStringLiteral("override") : QStringLiteral("plan");
    sr.expected = QStringLiteral("Wait steady idle interval (%1 ms, source=%2)").arg(waitMs).arg(durationSource);

    QElapsedTimer t;
    t.start();
    const qint64 deadlineMs = session.elapsedMs() + waitMs;
    while (session.remainingBudgetMs(deadlineMs) > 0) {
        if (session.isCancelled()) {
            session.result().runStatus = RunStatus::Cancelled;
            sr.durationMs = t.elapsed();
            sr.outcome = StepOutcome::Cancelled;
            sr.reasonCode = QStringLiteral("CANCELLED");
            sr.observed = QStringLiteral("Cancelled during wait_idle");
            return sr;
        }
        QThread::msleep(static_cast<unsigned long>(std::min<qint64>(100, session.remainingBudgetMs(deadlineMs))));
    }
    sr.durationMs = t.elapsed();
    sr.outcome = StepOutcome::Pass;
    sr.extra = QJsonObject{
        {"duration_source", durationSource},
        {"effective_duration_ms", waitMs},
    };
    sr.observed = QStringLiteral("Waited %1 ms (source=%2)").arg(t.elapsed()).arg(durationSource);
    return sr;
}

StepResult TelemetryActions::assertBusinessProcessAlive(const StepSpec &step,
                                                        StepExecutionContext &,
                                                        RunSession &session,
                                                        RunRecorder &) {
    StepResult sr;
    sr.stepId = step.id;
    sr.action = step.action;
    sr.isAssertion = true;
    sr.expected = QStringLiteral("business_procs >= 1");

    QElapsedTimer t;
    t.start();
    const auto smp = session.telemetry().sampleNow(session.elapsedMs());
    sr.durationMs = t.elapsed();
    sr.assertionExecuted = true;

    if (smp.businessProcCount <= 0) {
        session.result().appCrashed = true;
        sr.outcome = StepOutcome::Fail;
        sr.reasonCode = QStringLiteral("BUSINESS_PROCESS_EXITED");
        sr.observed = QStringLiteral("business_procs = 0 (wrapperExitedEarly=%1)")
                          .arg(session.wrapperExitedEarly ? QStringLiteral("true") : QStringLiteral("false"));
        return sr;
    }

    sr.outcome = StepOutcome::Pass;
    sr.observed = QStringLiteral("Observed %1 alive business process(es) (wrapperExitedEarly=%2)")
                      .arg(smp.businessProcCount)
                      .arg(session.wrapperExitedEarly ? QStringLiteral("true") : QStringLiteral("false"));
    return sr;
}

StepResult TelemetryActions::sampleMemoryWindow(const StepSpec &step,
                                                StepExecutionContext &,
                                                RunSession &session,
                                                RunRecorder &recorder) {
    StepResult sr;
    sr.stepId = step.id;
    sr.action = step.action;

    const auto &th = session.result().plan.thresholds;
    const bool hasOverride = (session.options().steadySampleMsOverride > 0);
    const QString durationSource = hasOverride ? QStringLiteral("override") : QStringLiteral("plan");
    const int planDurationMs = step.params.value(QLatin1String("duration_ms")).toInt(11000);
    const int intervalMs = std::clamp(step.params.value(QLatin1String("interval_ms")).toInt(th.telemetryIntervalMs), 50, 5000);
    const int minSamples = std::max(2, th.memoryMinSamples);
    const int warmupMs = hasOverride ? 0 : std::max(0, th.memoryWarmupMs);
    // Honor frozen plan duration with NO silent truncation; ensure plan window covers warmup + minSamples (T8)
    const int sampleMs = hasOverride
        ? session.options().steadySampleMsOverride
        : std::max(planDurationMs, warmupMs + minSamples * intervalMs);

    sr.expected = QStringLiteral("Sample memory telemetry over %1 ms (interval %2 ms, warmup %3 ms, source=%4)")
                      .arg(sampleMs)
                      .arg(intervalMs)
                      .arg(warmupMs)
                      .arg(durationSource);

    QElapsedTimer t;
    t.start();
    const qint64 windowStartElapsedMs = session.elapsedMs();
    const qint64 deadlineMs = windowStartElapsedMs + sampleMs;
    int taken = 0;

    while (true) {
        if (session.isCancelled()) {
            session.result().runStatus = RunStatus::Cancelled;
            sr.durationMs = t.elapsed();
            sr.outcome = StepOutcome::Cancelled;
            sr.reasonCode = QStringLiteral("CANCELLED");
            sr.observed = QStringLiteral("Cancelled during memory sampling");
            return sr;
        }

        const auto smp = session.telemetry().sampleNow(session.elapsedMs());
        taken += 1;
        auto &tel = session.result().telemetry;
        if (smp.hasRss) {
            tel.hasRss = true;
            if (smp.totalRssMiB > tel.peakRssMiB) tel.peakRssMiB = smp.totalRssMiB;
        }
        if (smp.hasPss) {
            tel.hasPss = true;
            if (smp.totalPssMiB > tel.peakPssMiB) tel.peakPssMiB = smp.totalPssMiB;
        }

        const qint64 rem = session.remainingBudgetMs(deadlineMs);
        if (rem <= 0) break;
        QThread::msleep(static_cast<unsigned long>(std::min<qint64>(intervalMs, rem)));
    }

    auto &tel = session.result().telemetry;
    const qint64 warmupCutoffElapsedMs = windowStartElapsedMs + warmupMs;
    const auto trend = TelemetryMonitor::evaluateMemoryTrend(
        session.telemetry().samples(), warmupCutoffElapsedMs, minSamples, 32.0);
    const bool trendDeterminable = (trend.trend != QLatin1String("insufficient_samples"));
    tel.memoryTrend = trend.trend;
    tel.hasMemorySlope = trend.hasSlope;
    tel.memorySlopeMiBPerMin = trend.slopeMiBPerMin;
    // F13: Record post-ready steady_baseline phase separately from active_operation workload phase
    tel.steadyBaseline.phaseName = QStringLiteral("steady_baseline");
    tel.steadyBaseline.samplesCollected = std::max(tel.steadyBaseline.samplesCollected, taken);
    tel.steadyBaseline.hasRss = tel.hasRss;
    tel.steadyBaseline.peakRssMiB = std::max(tel.steadyBaseline.peakRssMiB, tel.peakRssMiB);
    tel.steadyBaseline.hasPss = tel.hasPss;
    tel.steadyBaseline.peakPssMiB = std::max(tel.steadyBaseline.peakPssMiB, tel.peakPssMiB);
    tel.steadyBaseline.memoryTrend = trend.trend;
    tel.steadyBaseline.hasMemorySlope = trend.hasSlope;
    tel.steadyBaseline.memorySlopeMiBPerMin = trend.slopeMiBPerMin;
    if (!tel.hasPss) {
        tel.pssUnavailableReason = QStringLiteral("smaps_rollup unavailable or insufficient permission");
    }
    if (trend.trend == QLatin1String("suspected_growth")) {
        recorder.recordWarning(QStringLiteral("Suspected memory growth: %1 MiB/min").arg(trend.slopeMiBPerMin, 0, 'f', 1));
    }

    sr.durationMs = t.elapsed();
    sr.outcome = StepOutcome::Pass;
    sr.extra = QJsonObject{
        {"duration_source", durationSource},
        {"effective_duration_ms", sampleMs},
        {"warmup_ms", warmupMs},
        {"interval_ms", intervalMs},
        {"samples_collected", taken},
        {"post_warmup_samples", trend.postWarmupSamples},
        {"min_samples_required", minSamples},
        {"metric_used", trend.metricUsed},
        {"trend", trend.trend},
        {"trend_determinable", trendDeterminable},
    };
    sr.observed = QStringLiteral("Collected %1 memory sample(s) (%2 post-warmup, source=%3); Peak RSS=%4 MiB, trend=%5 (determinable=%6)")
                      .arg(taken)
                      .arg(trend.postWarmupSamples)
                      .arg(durationSource)
                      .arg(tel.peakRssMiB, 0, 'f', 1)
                      .arg(tel.memoryTrend,
                           trendDeterminable ? QStringLiteral("true") : QStringLiteral("false"));
    return sr;
}

StepResult TelemetryActions::assertNoOomCrash(const StepSpec &step,
                                              StepExecutionContext &,
                                              RunSession &session,
                                              RunRecorder &) {
    StepResult sr;
    sr.stepId = step.id;
    sr.action = step.action;
    sr.isAssertion = true;
    sr.expected = QStringLiteral("No OOM crash; business process remains alive");

    QElapsedTimer t;
    t.start();
    const auto aliveNow = session.telemetry().sampleNow(session.elapsedMs());
    sr.durationMs = t.elapsed();
    sr.assertionExecuted = true;

    const auto &tel = session.result().telemetry;
    const bool processAlive = (aliveNow.businessProcCount > 0);
    const bool trendDeterminable = (tel.memoryTrend != QLatin1String("insufficient_samples")
                                    && !tel.memoryTrend.isEmpty());
    sr.extra = QJsonObject{
        {"process_alive", processAlive},
        {"business_proc_count", aliveNow.businessProcCount},
        {"memory_trend", tel.memoryTrend},
        {"trend_determinable", trendDeterminable},
    };

    if (!processAlive) {
        session.result().appCrashed = true;
        sr.outcome = StepOutcome::Fail;
        sr.reasonCode = QStringLiteral("PROCESS_CRASHED_DURING_MEM");
        sr.observed = QStringLiteral("Business process exited during memory observation (process_alive=false, trend=%1, trend_determinable=%2)")
                          .arg(tel.memoryTrend, trendDeterminable ? QStringLiteral("true") : QStringLiteral("false"));
        return sr;
    }

    sr.outcome = StepOutcome::Pass;
    sr.observed = QStringLiteral("process_alive=true, Peak RSS=%1 MiB, trend=%2, trend_determinable=%3")
                      .arg(tel.peakRssMiB, 0, 'f', 1)
                      .arg(tel.memoryTrend,
                           trendDeterminable ? QStringLiteral("true") : QStringLiteral("false"));
    return sr;
}

StepResult TelemetryActions::sampleCpuWindow(const StepSpec &step,
                                             StepExecutionContext &,
                                             RunSession &session,
                                             RunRecorder &recorder) {
    StepResult sr;
    sr.stepId = step.id;
    sr.action = step.action;

    const auto &th = session.result().plan.thresholds;
    const bool hasOverride = (session.options().steadySampleMsOverride > 0);
    const QString durationSource = hasOverride ? QStringLiteral("override") : QStringLiteral("plan");
    const int planDurationMs = step.params.value(QLatin1String("duration_ms")).toInt(16000);
    const int intervalMs = std::clamp(step.params.value(QLatin1String("interval_ms")).toInt(th.telemetryIntervalMs), 50, 5000);
    // Honor frozen plan duration with NO silent truncation (T8)
    const int sampleMs = hasOverride ? session.options().steadySampleMsOverride : std::max(intervalMs, planDurationMs);

    sr.expected = QStringLiteral("Sample CPU telemetry over %1 ms (interval %2 ms, sustained warn >=%3% for %4 ms, source=%5)")
                      .arg(sampleMs)
                      .arg(intervalMs)
                      .arg(th.idleCpuWarnPercent, 0, 'f', 1)
                      .arg(th.idleCpuWarnDurationMs)
                      .arg(durationSource);

    QElapsedTimer t;
    t.start();
    const qint64 windowStartElapsedMs = session.elapsedMs();
    const qint64 deadlineMs = windowStartElapsedMs + sampleMs;
    int taken = 0;

    while (true) {
        if (session.isCancelled()) {
            session.result().runStatus = RunStatus::Cancelled;
            sr.durationMs = t.elapsed();
            sr.outcome = StepOutcome::Cancelled;
            sr.reasonCode = QStringLiteral("CANCELLED");
            sr.observed = QStringLiteral("Cancelled during CPU sampling");
            return sr;
        }

        const auto smp = session.telemetry().sampleNow(session.elapsedMs());
        taken += 1;
        auto &tel = session.result().telemetry;
        if (smp.hasCpu) {
            tel.hasCpu = true;
            if (smp.totalCpuPercent > tel.peakCpuPercent) tel.peakCpuPercent = smp.totalCpuPercent;
        }

        const qint64 rem = session.remainingBudgetMs(deadlineMs);
        if (rem <= 0) break;
        QThread::msleep(static_cast<unsigned long>(std::min<qint64>(intervalMs, rem)));
    }

    // Evaluate sustained high-CPU window (NEVER trigger highCpuObserved on a single-sample spike — T8!)
    const auto cpuEval = TelemetryMonitor::evaluateSustainedHighCpu(
        session.telemetry().samples(),
        windowStartElapsedMs,
        th.idleCpuWarnPercent,
        th.idleCpuWarnDurationMs);

    auto &tel = session.result().telemetry;
    tel.steadyBaseline.phaseName = QStringLiteral("steady_baseline");
    tel.steadyBaseline.samplesCollected = std::max(tel.steadyBaseline.samplesCollected, taken);
    tel.steadyBaseline.hasCpu = tel.hasCpu;
    tel.steadyBaseline.peakCpuPercent = std::max(tel.steadyBaseline.peakCpuPercent, tel.peakCpuPercent);
    if (cpuEval.highCpuSustained) {
        tel.highCpuObserved = true;
        tel.steadyBaseline.highCpuObserved = true;
        recorder.recordWarning(
            QStringLiteral("Sustained high CPU observed (>=%1% for %2 ms, peak %3%)")
                .arg(th.idleCpuWarnPercent, 0, 'f', 1)
                .arg(cpuEval.maxSustainedHighMs)
                .arg(tel.peakCpuPercent, 0, 'f', 1));
    }

    sr.durationMs = t.elapsed();
    sr.outcome = StepOutcome::Pass;
    sr.extra = QJsonObject{
        {"duration_source", durationSource},
        {"effective_duration_ms", sampleMs},
        {"interval_ms", intervalMs},
        {"samples_collected", taken},
        {"warn_threshold_percent", th.idleCpuWarnPercent},
        {"warn_duration_ms", th.idleCpuWarnDurationMs},
        {"observed_window_ms", cpuEval.observedWindowMs},
        {"max_sustained_high_cpu_ms", cpuEval.maxSustainedHighMs},
        {"sustained_window_sufficient", cpuEval.windowSufficient},
        {"high_cpu_observed", cpuEval.highCpuSustained},
        {"peak_cpu_percent", tel.peakCpuPercent},
    };
    sr.observed = QStringLiteral("Collected %1 CPU sample(s) (source=%2, window=%3 ms); Peak CPU=%4%, max_sustained=%5 ms, window_sufficient=%6")
                      .arg(taken)
                      .arg(durationSource)
                      .arg(cpuEval.observedWindowMs)
                      .arg(tel.peakCpuPercent, 0, 'f', 1)
                      .arg(cpuEval.maxSustainedHighMs)
                      .arg(cpuEval.windowSufficient ? QStringLiteral("true") : QStringLiteral("false"));
    return sr;
}

} // namespace wv
