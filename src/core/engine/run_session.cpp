#include "engine/run_session.h"

#include "arch/arch_probe.h"
#include "report/report_writer.h"

#include <QDateTime>
#include <QFileInfo>
#include <QStandardPaths>

#include <algorithm>

namespace wv {

namespace {

QString allocateRunId(const RunOptions &opts) {
    const QString baseSlug = QFileInfo(opts.inputPath).completeBaseName();
    return ReportWriter::generateRunId(baseSlug);
}

void stopQProcess(QProcess &proc) {
    if (proc.state() == QProcess::NotRunning) return;
    proc.terminate();
    if (!proc.waitForFinished(2000)) {
        proc.kill();
        proc.waitForFinished(1000);
    }
}

} // namespace

RunSession::RunSession(RunOptions opts, TestRunner::DisplayFactory displayFactory)
    : m_options(std::move(opts)),
      m_displayFactory(std::move(displayFactory)),
      m_sandbox(allocateRunId(m_options)),
      m_telemetry(m_sandbox.runId()) {
    m_totalTimer.start();

    RunResult &res = m_outcome.result;
    res.runId = m_sandbox.runId();
    res.startedAtIso = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
    res.intensity = m_options.intensity;
    res.aiEnabled = m_options.aiEnabled;
    res.aiModel = m_options.aiModel;
    res.loginStrategy = m_options.loginStrategy;
    res.hostEnv = ArchProbe::probeHost();
    res.verificationScope = QJsonObject{
        {"unpack", QStringLiteral("not_run")},
        {"original_entry", QStringLiteral("not_run")},
        {"functional", QStringLiteral("not_run")},
        {"full_install", QStringLiteral("not_verified_in_l1")},
    };

    const QString reportRoot = m_options.reportBaseDir.isEmpty()
        ? (QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + QStringLiteral("/WineVerity/reports"))
        : m_options.reportBaseDir;
    m_outcome.reportDir = reportRoot + QLatin1Char('/') + res.runId;
    m_outcome.sandboxRootPath = m_sandbox.paths().sandboxRoot;

    profilesDir = m_options.profilesDir.isEmpty()
        ? QStringLiteral("profiles")
        : m_options.profilesDir;
}

RunSession::~RunSession() {
    if (!resourcesReclaimed) {
        (void)reclaimResources();
    }
}

bool RunSession::isCancelled() const {
    return m_options.cancelFlag != nullptr && m_options.cancelFlag->load();
}

qint64 RunSession::elapsedMs() const {
    return m_totalTimer.elapsed();
}

qint64 RunSession::remainingBudgetMs(qint64 deadlineElapsedMs) const {
    return std::max<qint64>(0, deadlineElapsedMs - m_totalTimer.elapsed());
}

int RunSession::resolvedReadyTimeoutMs(int stepTimeoutMs) const {
    if (m_options.readyTimeoutMsOverride > 0) {
        return m_options.readyTimeoutMsOverride;
    }
    const bool crossArch = (m_outcome.result.hostEnv.translator != QLatin1String("none"));
    if (crossArch) {
        return std::max(stepTimeoutMs, m_outcome.result.plan.thresholds.crossArchReadyTimeoutMs);
    }
    return (stepTimeoutMs > 0) ? stepTimeoutMs : m_outcome.result.plan.thresholds.readyTimeoutMs;
}

int RunSession::resolvedExitTimeoutMs(int stepTimeoutMs) const {
    if (m_options.gracefulExitTimeoutMsOverride > 0) {
        return m_options.gracefulExitTimeoutMsOverride;
    }
    return (stepTimeoutMs > 0) ? stepTimeoutMs : m_outcome.result.plan.thresholds.gracefulExitTimeoutMs;
}

bool RunSession::createDisplayDriver(QString *errorOut) {
    if (errorOut) errorOut->clear();
    if (!m_displayFactory) {
        if (errorOut) *errorOut = QStringLiteral("No display factory configured");
        return false;
    }
    m_display.reset(m_displayFactory(m_sandbox.paths().sandboxRoot + QStringLiteral("/display")));
    if (!m_display) {
        if (errorOut) *errorOut = QStringLiteral("Display factory returned null driver");
        return false;
    }
    QString err;
    if (!m_display->start(1280, 800, &err)) {
        if (errorOut) {
            *errorOut = err.isEmpty() ? QStringLiteral("Display driver failed to start") : err;
        }
        return false;
    }
    displayStarted = true;
    m_outcome.result.displayMode = m_display->driverName();
    refreshAvailableCapabilities();
    return true;
}

void RunSession::refreshAvailableCapabilities() {
    availableCaps.clear();
    if (m_display && displayStarted) {
        for (const QString &c : m_display->capabilities()) {
            availableCaps.insert(c);
        }
    }
    if (isolationPreflightPassed || sandboxPrepared) {
        availableCaps.insert(QStringLiteral("sandbox_l1"));
    }
    if (sandboxPrepared) {
        availableCaps.insert(QStringLiteral("task_filesystem"));
    }
    availableCaps.insert(QStringLiteral("package_manifest"));
    if (!m_options.disableProcessTelemetry) {
        availableCaps.insert(QStringLiteral("process_monitor"));
        availableCaps.insert(QStringLiteral("memory_telemetry"));
    }
}

CleanupStatus RunSession::reclaimResources() {
    if (resourcesReclaimed) {
        return m_outcome.result.cleanupStatus;
    }
    resourcesReclaimed = true;

    if (m_display) {
        m_display->releaseAllKeys();
    }
    stopQProcess(m_secondProc);
    stopQProcess(m_appProc);

    if (m_sandbox.hasAllocatedResources()) {
        m_outcome.result.cleanupStatus = m_sandbox.cleanup(m_options.retainSandbox,
                                                           &m_outcome.result.cleanupDetail);
    } else if (m_outcome.result.cleanupStatus == CleanupStatus::NotNeeded) {
        m_outcome.result.cleanupDetail.clear();
    }

    if (m_display) {
        m_display->stop();
    }
    displayStarted = false;
    return m_outcome.result.cleanupStatus;
}

} // namespace wv
