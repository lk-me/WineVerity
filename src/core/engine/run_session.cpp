#include "engine/run_session.h"

#include "arch/arch_probe.h"
#include "report/report_writer.h"

#include <QDateTime>
#include <QDir>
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

    if (m_options.controlProbeFactory) {
        m_controlProbe.reset(m_options.controlProbeFactory());
    } else {
        m_controlProbe = std::make_unique<Win32ControlProbe>();
    }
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
    // F10: Honor profile-level ready_timeout_ms (e.g. 120000 ms for Office) over L0 baseline step default (30000 ms).
    // For standalone direct_exe inputs running against a freshly created Wine prefix, allow at least 75000 ms
    // so first-time wineboot prefix initialization never triggers false READY_TIMEOUT_NO_WINDOW.
    const int directExeFloor = (selectedEntry.layoutType == QLatin1String("direct_exe")) ? 75000 : 0;
    const int profTimeout = std::max(m_outcome.result.plan.thresholds.readyTimeoutMs, directExeFloor);
    if (profTimeout > 0) {
        return std::max(stepTimeoutMs, profTimeout);
    }
    return (stepTimeoutMs > 0) ? stepTimeoutMs : 30000;
}

int RunSession::resolvedStableWindowMs() const {
    if (m_options.stableWindowMsOverride >= 0) {
        return m_options.stableWindowMsOverride;
    }
    return std::max(0, m_outcome.result.plan.thresholds.stableWindowMs);
}

int RunSession::resolvedMaxAutoRelaunch() const {
    if (m_options.maxAutoRelaunchOverride >= 0) {
        return m_options.maxAutoRelaunchOverride;
    }
    return std::max(0, m_outcome.result.plan.thresholds.maxAutoRelaunch);
}

int RunSession::resolvedExitTimeoutMs(int stepTimeoutMs) const {
    if (m_options.gracefulExitTimeoutMsOverride > 0) {
        return m_options.gracefulExitTimeoutMsOverride;
    }
    return (stepTimeoutMs > 0) ? stepTimeoutMs : m_outcome.result.plan.thresholds.gracefulExitTimeoutMs;
}

void RunSession::applyRuntimeOverridesToFrozenPlan() {
    TestPlan &plan = m_outcome.result.plan;
    QJsonObject ov;

    if (m_options.readyTimeoutMsOverride > 0) {
        plan.thresholds.readyTimeoutMs = m_options.readyTimeoutMsOverride;
        ov.insert(QStringLiteral("ready_timeout_ms_override"), m_options.readyTimeoutMsOverride);
    }
    if (m_options.stableWindowMsOverride >= 0) {
        plan.thresholds.stableWindowMs = m_options.stableWindowMsOverride;
        ov.insert(QStringLiteral("stable_window_ms_override"), m_options.stableWindowMsOverride);
    }
    if (m_options.maxAutoRelaunchOverride >= 0) {
        plan.thresholds.maxAutoRelaunch = m_options.maxAutoRelaunchOverride;
        ov.insert(QStringLiteral("max_auto_relaunch_override"), m_options.maxAutoRelaunchOverride);
    }
    if (m_options.gracefulExitTimeoutMsOverride > 0) {
        plan.thresholds.gracefulExitTimeoutMs = m_options.gracefulExitTimeoutMsOverride;
        ov.insert(QStringLiteral("graceful_exit_timeout_ms_override"), m_options.gracefulExitTimeoutMsOverride);
    }
    if (m_options.steadySampleMsOverride > 0) {
        ov.insert(QStringLiteral("steady_sample_ms_override"), m_options.steadySampleMsOverride);
    }
    if (!m_options.exitAction.isEmpty() && m_options.exitAction != QLatin1String("wm_close")) {
        ov.insert(QStringLiteral("exit_action"), m_options.exitAction);
    }

    // Materialize effective timeouts/durations into frozen steps so replay_recipe.json and
    // ParityComparator compare the exact executed contract (T3).
    for (TestCaseSpec &c : plan.cases) {
        for (StepSpec &s : c.steps) {
            if (m_options.readyTimeoutMsOverride > 0 && s.action == QLatin1String("wait_business_ready")) {
                s.params.insert(QStringLiteral("timeout_ms"), m_options.readyTimeoutMsOverride);
            }
            if (m_options.gracefulExitTimeoutMsOverride > 0
                && (s.action == QLatin1String("request_graceful_exit")
                    || s.action == QLatin1String("assert_clean_exit_and_zero_zombies"))) {
                s.params.insert(QStringLiteral("timeout_ms"), m_options.gracefulExitTimeoutMsOverride);
            }
            if (m_options.steadySampleMsOverride > 0
                && (s.action == QLatin1String("sample_memory_window")
                    || s.action == QLatin1String("sample_cpu_window")
                    || s.action == QLatin1String("wait_idle"))) {
                if (s.action == QLatin1String("wait_idle")) {
                    s.params.insert(QStringLiteral("timeout_ms"), m_options.steadySampleMsOverride);
                } else {
                    s.params.insert(QStringLiteral("duration_ms"), m_options.steadySampleMsOverride);
                }
            }
        }
    }

    plan.effectiveOverrides = ov;
    effectiveConfig = ov;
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
        availableCaps.insert(QStringLiteral("port_monitor"));
        availableCaps.insert(QStringLiteral("network_probe"));
    }
    availableCaps.insert(QStringLiteral("mock_http_server"));
    if (m_controlProbe && m_controlProbe->isAvailable()) {
        availableCaps.insert(QStringLiteral("control_probe"));
    }
    if (m_options.loginStrategy == QLatin1String("manual_takeover")
        || m_options.loginStrategy == QLatin1String("interactive")) {
        availableCaps.insert(QStringLiteral("login_session"));
    }
}

MockHttpServer *RunSession::ensureMockHttpServer(QString *errorOut) {
    if (errorOut) errorOut->clear();
    if (!m_mockHttp) {
        m_mockHttp = std::make_unique<MockHttpServer>();
    }
    if (!m_mockHttp->isRunning()) {
        if (!m_mockHttp->start(errorOut)) {
            return nullptr;
        }
        runtimeVars.insert(QStringLiteral("MOCK_HTTP_URL"), m_mockHttp->baseUrl());
    }
    return m_mockHttp.get();
}

QString RunSession::taskDocsDir() const {
    const QString docsDir = m_sandbox.paths().taskFilesDir + QStringLiteral("/docs");
    QDir().mkpath(docsDir);
    return docsDir;
}

QString RunSession::expandVariables(const QString &input) const {
    QString out = input;
    for (auto it = runtimeVars.constBegin(); it != runtimeVars.constEnd(); ++it) {
        out.replace(QStringLiteral("${%1}").arg(it.key()), it.value());
    }
    out.replace(QStringLiteral("${TASK_DIR}"), m_sandbox.paths().taskFilesDir);
    out.replace(QStringLiteral("${DOC_DIR}"), m_sandbox.paths().taskFilesDir + QStringLiteral("/docs"));
    return out;
}

CleanupStatus RunSession::reclaimResources() {
    if (resourcesReclaimed) {
        return m_outcome.result.cleanupStatus;
    }
    resourcesReclaimed = true;

    if (m_mockHttp) {
        m_mockHttp->stop();
        m_mockHttp.reset();
    }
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
