#include "engine/test_runner.h"

#include "analyzer/package_analyzer.h"
#include "arch/arch_probe.h"
#include "monitor/telemetry_monitor.h"
#include "plan/plan_compiler.h"
#include "report/report_writer.h"
#include "sandbox/l1_sandbox.h"

#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QSet>
#include <QStandardPaths>
#include <QThread>

#include <memory>

namespace wv {

namespace {

constexpr quint32 kKeySymReturn = 0xff0du;
constexpr quint32 kKeySymEscape = 0xff1bu;

bool isCancelled(const RunOptions &opts) {
    return opts.cancelFlag != nullptr && opts.cancelFlag->load();
}

bool isWineInfraWindow(const WindowInfo &w, const QSet<qint64> &wineInfraPids) {
    if (w.pid > 0 && wineInfraPids.contains(w.pid)) {
        return true;
    }
    const QString cls = w.wmClass.trimmed().toLower();
    static const QStringList kInfraClasses = {
        QStringLiteral("wineboot.exe"),
        QStringLiteral("rundll32.exe"),
        QStringLiteral("explorer.exe"),
        QStringLiteral("winemenubuilder.exe"),
        QStringLiteral("conhost.exe"),
        QStringLiteral("control.exe"),
    };
    for (const QString &ic : kInfraClasses) {
        if (cls.contains(ic)) return true;
    }
    const QString t = w.title.trimmed().toLower();
    return t == QLatin1String("wine") || t == QLatin1String("wine configuration");
}

bool isSplashWindow(const WindowInfo &w) {
    if (w.geometry.width() < 100 || w.geometry.height() < 80) {
        return true;
    }
    const QString t = w.title.trimmed().toLower();
    return t == QLatin1String("splash") || t.contains(QLatin1String("splash screen"));
}

bool isNonBusinessWindow(const WindowInfo &w, const QSet<qint64> &wineInfraPids) {
    return isWineInfraWindow(w, wineInfraPids) || isSplashWindow(w);
}

QString extractWineErrorExcerpt(const QString &logPath, bool *foundCrashOut) {
    if (foundCrashOut) *foundCrashOut = false;
    QFile f(logPath);
    if (!f.open(QIODevice::ReadOnly)) return {};
    const QString text = QString::fromUtf8(f.read(512 * 1024));
    QStringList kept;
    for (const QString &line : text.split('\n')) {
        const QString low = line.toLower();
        if (low.contains(QLatin1String("page fault"))
            || low.contains(QLatin1String("unhandled exception"))
            || low.contains(QLatin1String("access violation"))
            || low.contains(QLatin1String("segmentation fault"))) {
            if (foundCrashOut) *foundCrashOut = true;
            kept.append(line);
        } else if (low.contains(QLatin1String("err:")) || low.contains(QLatin1String("import_dll"))) {
            if (kept.size() < 200) kept.append(line);
        }
    }
    return kept.join('\n');
}

QString saveScreenshot(const QString &reportDir, const QString &name, const QImage &img) {
    if (img.isNull()) return {};
    const QString rel = QStringLiteral("assets/screenshots/%1.png").arg(name);
    if (img.save(reportDir + QLatin1Char('/') + rel, "PNG")) {
        return rel;
    }
    return {};
}

} // namespace

TestRunner::TestRunner(DisplayFactory displayFactory)
    : m_displayFactory(std::move(displayFactory)) {}

RunOutcome TestRunner::run(const RunOptions &opts) {
    RunOutcome outcome;
    RunResult &res = outcome.result;

    QElapsedTimer totalTimer;
    totalTimer.start();

    res.startedAtIso = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
    res.intensity = opts.intensity;
    res.aiEnabled = opts.aiEnabled;
    res.aiModel = opts.aiModel;
    res.loginStrategy = opts.loginStrategy;
    res.hostEnv = ArchProbe::probeHost();

    // Allocate run_id & report directory OUTSIDE sandbox before static analysis (v0.2 Section 7.1)
    const QString baseSlug = QFileInfo(opts.inputPath).completeBaseName();
    res.runId = ReportWriter::generateRunId(baseSlug);
    const QString reportRoot = opts.reportBaseDir.isEmpty()
        ? (QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + QStringLiteral("/WineVerity/reports"))
        : opts.reportBaseDir;
    outcome.reportDir = reportRoot + QLatin1Char('/') + res.runId;

    QString treeErr;
    (void)ReportWriter::ensureReportTree(outcome.reportDir, &treeErr);

    qint64 eventSeq = 0;
    auto emitEvent = [&](const QString &stage,
                         const QString &caseId,
                         const QString &stepId,
                         const QString &status,
                         const QString &reasonCode,
                         const QString &detail,
                         const QString &evidence = {}) {
        QJsonObject ev{
            {"seq", ++eventSeq},
            {"ts", QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},
            {"stage", stage},
            {"case_id", caseId},
            {"step_id", stepId},
            {"status", status},
            {"reason_code", reasonCode},
            {"detail", detail},
        };
        if (!evidence.isEmpty()) ev.insert(QStringLiteral("evidence"), evidence);
        QString ignored;
        (void)ReportWriter::appendEvent(outcome.reportDir, ev, &ignored);
        if (opts.callbacks.onStage) {
            opts.callbacks.onStage(stage, detail.isEmpty() ? status : detail);
        }
    };

    res.verificationScope = QJsonObject{
        {"unpack", QStringLiteral("not_run")},
        {"original_entry", QStringLiteral("not_run")},
        {"functional", QStringLiteral("not_run")},
        {"full_install", QStringLiteral("not_verified_in_l1")},
    };

    auto finalizeAndPublish = [&]() -> RunOutcome {
        res.finishedAtIso = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
        res.durationMs = totalTimer.elapsed();
        res.summary = ResultAggregator::aggregate(res);
        outcome.published = ReportWriter::publish(outcome.reportDir, res, &outcome.publishError);
        if (!outcome.published) {
            res.runStatus = RunStatus::Error;
            res.warnings.append(QStringLiteral("Report publish error: ") + outcome.publishError);
        }
        return outcome;
    };

    // ==================== 1. PARSE ====================
    emitEvent(QStringLiteral("parse"), {}, {}, QStringLiteral("START"), {}, opts.inputPath);
    QString parseErr;
    if (!PackageAnalyzer::analyze(opts.inputPath, &res.manifest, &parseErr)) {
        res.runStatus = RunStatus::Blocked;
        res.cleanupStatus = CleanupStatus::NotNeeded;
        res.warnings.append(parseErr);
        emitEvent(QStringLiteral("parse"), {}, {}, QStringLiteral("BLOCKED"), QStringLiteral("ANALYZE_FAILED"), parseErr);
        return finalizeAndPublish();
    }

    res.appName = !res.manifest.debPackage.isEmpty() ? res.manifest.debPackage : baseSlug;
    res.appVersion = res.manifest.debVersion;

    // Select entry
    const CandidateEntry *selected = nullptr;
    if (!opts.entryId.isEmpty()) {
        for (const auto &e : res.manifest.entries) {
            if (e.entryId == opts.entryId) {
                selected = &e;
                break;
            }
        }
        if (!selected) {
            res.runStatus = RunStatus::Blocked;
            res.cleanupStatus = CleanupStatus::NotNeeded;
            res.warnings.append(QStringLiteral("Requested entry_id '%1' not found").arg(opts.entryId));
            emitEvent(QStringLiteral("parse"), {}, {}, QStringLiteral("BLOCKED"),
                      QStringLiteral("ENTRY_NOT_FOUND"), res.warnings.last());
            return finalizeAndPublish();
        }
    } else if (res.manifest.entries.size() == 1) {
        selected = &res.manifest.entries.first();
    } else {
        res.runStatus = RunStatus::Blocked;
        res.cleanupStatus = CleanupStatus::NotNeeded;
        const QString msg = res.manifest.entries.isEmpty()
            ? QStringLiteral("No candidate entries discovered; explicit LaunchPlan required")
            : QStringLiteral("Multiple entries (%1) found; specify --entry <entry_id>").arg(res.manifest.entries.size());
        res.warnings.append(msg);
        emitEvent(QStringLiteral("parse"), {}, {}, QStringLiteral("BLOCKED"),
                  QStringLiteral("LAUNCH_PLAN_REQUIRED"), msg);
        return finalizeAndPublish();
    }

    res.entryId = selected->entryId;
    if (!selected->displayName.isEmpty()) res.appName = selected->displayName;
    if (!selected->pe.productVersion.isEmpty()) res.appVersion = selected->pe.productVersion;
    else if (!selected->registry.displayVersion.isEmpty()) res.appVersion = selected->registry.displayVersion;

    if (!selected->valid) {
        res.runStatus = RunStatus::Blocked;
        res.cleanupStatus = CleanupStatus::NotNeeded;
        const QString rc = selected->reasonCode.isEmpty() ? QStringLiteral("INVALID_ENTRY") : selected->reasonCode;
        res.warnings.append(selected->invalidReason);
        emitEvent(QStringLiteral("preflight"), {}, {}, QStringLiteral("BLOCKED"), rc, selected->invalidReason);
        return finalizeAndPublish();
    }

    // ==================== 2. PREFLIGHT & PLAN COMPILE ====================
    const QString profilesDir = opts.profilesDir.isEmpty()
        ? QStringLiteral("profiles")
        : opts.profilesDir;
    QList<ValidationError> planErrs;
    QString blockRc, blockMsg;
    if (!PlanCompiler::compile(*selected, profilesDir, opts.explicitProfileId,
                               opts.intensity, opts.aiEnabled, opts.loginStrategy,
                               &res.plan, &planErrs, &blockRc, &blockMsg)) {
        res.runStatus = RunStatus::Blocked;
        res.cleanupStatus = CleanupStatus::NotNeeded;
        res.warnings.append(blockMsg);
        emitEvent(QStringLiteral("preflight"), {}, {}, QStringLiteral("BLOCKED"), blockRc, blockMsg);
        return finalizeAndPublish();
    }

    QString isoRc, isoErr;
    if (opts.simulateIsolationUnavailable || !L1Sandbox::preflightIsolation(&isoRc, &isoErr)) {
        if (opts.simulateIsolationUnavailable) {
            isoRc = QStringLiteral("ISOLATION_UNAVAILABLE");
            isoErr = QStringLiteral("Simulated isolation preflight unavailability (A03)");
        }
        res.runStatus = RunStatus::Blocked;
        res.cleanupStatus = CleanupStatus::NotNeeded;
        res.warnings.append(isoErr);
        emitEvent(QStringLiteral("preflight"), {}, {}, QStringLiteral("BLOCKED"), isoRc, isoErr);
        return finalizeAndPublish();
    }

    // ==================== 3. PREPARE SANDBOX & DISPLAY ====================
    L1Sandbox sandbox(res.runId);
    outcome.sandboxRootPath = sandbox.paths().sandboxRoot;
    TelemetryMonitor telemetry(res.runId);

    QElapsedTimer base01Timer;
    base01Timer.start();

    QString prepRc, prepErr;
    const bool sandboxOk = sandbox.prepare(res.manifest, *selected, &prepRc, &prepErr);
    if (!sandboxOk) {
        res.verificationScope.insert(QStringLiteral("unpack"), QStringLiteral("fail"));
        res.runStatus = RunStatus::Blocked;
        res.cleanupStatus = sandbox.cleanup(opts.retainSandbox, &res.cleanupDetail);
        res.warnings.append(prepErr);
        emitEvent(QStringLiteral("prepare"), QStringLiteral("BASE-01"), QStringLiteral("s1"),
                  QStringLiteral("BLOCKED"), prepRc, prepErr);
        return finalizeAndPublish();
    }
    res.verificationScope.insert(QStringLiteral("unpack"), QStringLiteral("pass"));

    std::unique_ptr<IDisplayDriver> display(m_displayFactory(sandbox.paths().sandboxRoot + QStringLiteral("/display")));
    QString dispErr;
    if (!display || !display->start(1280, 800, &dispErr)) {
        res.runStatus = RunStatus::Blocked;
        res.cleanupStatus = sandbox.cleanup(opts.retainSandbox, &res.cleanupDetail);
        res.warnings.append(dispErr.isEmpty() ? QStringLiteral("Display driver failed to start") : dispErr);
        emitEvent(QStringLiteral("prepare"), QStringLiteral("BASE-01"), QStringLiteral("s2"),
                  QStringLiteral("BLOCKED"), QStringLiteral("DISPLAY_UNAVAILABLE"), res.warnings.last());
        return finalizeAndPublish();
    }
    res.displayMode = display->driverName();

    const QSet<QString> availableCaps = [&]() {
        QSet<QString> s;
        for (const QString &c : display->capabilities()) s.insert(c);
        s.insert(QStringLiteral("sandbox_l1"));
        s.insert(QStringLiteral("package_manifest"));
        if (!opts.disableProcessTelemetry) {
            s.insert(QStringLiteral("process_monitor"));
            s.insert(QStringLiteral("memory_telemetry"));
        }
        s.insert(QStringLiteral("task_filesystem"));
        return s;
    }();

    auto findSpec = [&](const QString &cid) -> const TestCaseSpec * {
        for (const auto &c : res.plan.cases) {
            if (c.caseId == cid) return &c;
        }
        return nullptr;
    };

    auto makeCaseResult = [&](const TestCaseSpec &spec, CaseStatus st, const QString &rc,
                              const QString &detail, qint64 durMs, const QStringList &ev = {}) {
        CaseResult cr;
        cr.caseId = spec.caseId;
        cr.name = spec.name;
        cr.category = spec.category;
        cr.severity = spec.severity;
        cr.required = spec.required;
        cr.source = spec.source;
        cr.status = st;
        cr.reasonCode = rc;
        cr.detail = detail;
        cr.durationMs = durMs;
        if (st == CaseStatus::Pass) cr.assertionsPassed = 1;
        else if (st == CaseStatus::Fail) cr.assertionsFailed = 1;
        cr.evidencePaths = ev;
        return cr;
    };

    QHash<QString, CaseStatus> statusById;
    auto recordCase = [&](const CaseResult &cr) {
        statusById.insert(cr.caseId, cr.status);
        res.cases.append(cr);
        if (opts.callbacks.onCaseUpdated) {
            opts.callbacks.onCaseUpdated(cr);
        }
        emitEvent(QStringLiteral("execute"), cr.caseId, {}, toString(cr.status),
                  cr.reasonCode, cr.detail, cr.evidencePaths.isEmpty() ? QString() : cr.evidencePaths.first());
    };

    int defectSeq = 0;
    auto addDefect = [&](Severity sev, const QString &caseId, const QString &stepId,
                         const QString &impact, const QString &expected, const QString &observed,
                         const QStringList &ev = {}) {
        DefectRecord d;
        d.defectId = QStringLiteral("DEF-%1").arg(++defectSeq, 3, 10, QLatin1Char('0'));
        d.defectSeverity = sev;
        d.caseIds = QStringList{caseId};
        d.stepId = stepId;
        d.impact = impact;
        d.severityReason = QStringLiteral("Derived from confirmed %1 failure").arg(caseId);
        d.expected = expected;
        d.observed = observed;
        d.evidencePaths = ev;
        res.defects.append(d);
    };

    // Record BASE-01 PASS
    if (const auto *s1 = findSpec(QStringLiteral("BASE-01"))) {
        recordCase(makeCaseResult(*s1, CaseStatus::Pass, {},
                                  QStringLiteral("L1 sandbox unpacked and display ready on %1").arg(display->displayName()),
                                  base01Timer.elapsed()));
    }

    // ==================== 4. LAUNCH & WAIT BUSINESS READY (BASE-02) ====================
    LaunchCommand launchCmd;
    QString cmdErr;
    if (!sandbox.buildLaunchCommand(res.manifest, *selected, opts.fileArgs,
                                    display->displayName(), display->xauthFile(),
                                    &launchCmd, &cmdErr)) {
        res.runStatus = RunStatus::Blocked;
        display->stop();
        res.cleanupStatus = sandbox.cleanup(opts.retainSandbox, &res.cleanupDetail);
        res.warnings.append(cmdErr);
        emitEvent(QStringLiteral("launch"), QStringLiteral("BASE-02"), QStringLiteral("s1"),
                  QStringLiteral("BLOCKED"), QStringLiteral("LAUNCH_COMMAND_BUILD_FAILED"), cmdErr);
        return finalizeAndPublish();
    }

    QProcess appProc;
    appProc.setProgram(launchCmd.program);
    appProc.setArguments(launchCmd.arguments);
    appProc.setWorkingDirectory(launchCmd.workingDirectory);
    appProc.setProcessEnvironment(launchCmd.environment);
    appProc.setStandardErrorFile(sandbox.paths().wineLogPath, QIODevice::Append);
    appProc.setStandardOutputFile(sandbox.paths().logsDir + QStringLiteral("/app_stdout.log"), QIODevice::Append);

    const int readyTimeoutMs = (opts.readyTimeoutMsOverride > 0)
        ? opts.readyTimeoutMsOverride
        : ((res.hostEnv.translator != QLatin1String("none"))
               ? res.plan.thresholds.crossArchReadyTimeoutMs
               : res.plan.thresholds.readyTimeoutMs);

    QElapsedTimer launchTimer;
    launchTimer.start();
    appProc.start();
    const bool procStarted = appProc.waitForStarted(5000);

    WindowInfo mainWindow;
    bool mainWindowReady = false;
    bool sawAnyMappedWindow = false;
    bool sawSplashWindow = false;
    bool sawOnlyBlankWindow = false;
    bool wrapperExitedEarly = false;
    QString readyFailReason;
    QString readyFailDetail;
    QStringList readyEvidence;

    const QString seededMarker = sandbox.resolveTaskPrefixPath(*selected) + QStringLiteral("/.exeharbor-seeded");
    bool sawBusinessProc = false;

    if (!procStarted) {
        readyFailReason = QStringLiteral("LAUNCH_FAILED");
        readyFailDetail = QStringLiteral("Failed to spawn bwrap/launcher process");
    } else {
        while (launchTimer.elapsed() < readyTimeoutMs) {
            if (isCancelled(opts)) {
                res.runStatus = RunStatus::Cancelled;
                break;
            }

            if (res.telemetry.templateSeedMs < 0 && QFileInfo::exists(seededMarker)) {
                res.telemetry.templateSeedMs = launchTimer.elapsed();
            }

            const auto procs = telemetry.scanTaskProcesses();
            int bizAlive = 0;
            QSet<qint64> infraPids;
            for (const auto &p : procs) {
                if (p.role == ProcessRole::WineInfra) {
                    infraPids.insert(p.pid);
                } else if (p.role == ProcessRole::Business && p.state != 'Z') {
                    bizAlive += 1;
                    sawBusinessProc = true;
                    if (!res.telemetry.observedBusinessProcesses.contains(p.comm)) {
                        res.telemetry.observedBusinessProcesses.append(p.comm);
                    }
                }
            }

            if (appProc.state() == QProcess::NotRunning || appProc.waitForFinished(1)) {
                wrapperExitedEarly = true;
            }

            const QList<WindowInfo> wins = display->listWindows();
            bool hadBlankOnlyThisTick = false;

            for (const auto &w : wins) {
                if (w.geometry.width() <= 0 || w.geometry.height() <= 0) continue;
                if (isWineInfraWindow(w, infraPids)) {
                    continue;
                }
                if (isSplashWindow(w)) {
                    sawSplashWindow = true;
                    continue;
                }
                if (!sawAnyMappedWindow) {
                    sawAnyMappedWindow = true;
                    res.telemetry.firstWindowMapMs = launchTimer.elapsed();
                }
                const QImage frame = display->captureWindow(w.windowId);
                const FrameBlankAnalysis blank = IDisplayDriver::analyzeBlankness(frame);
                if (blank.valid && !blank.isBlank) {
                    mainWindow = w;
                    mainWindowReady = true;
                    res.telemetry.firstReadyMs = launchTimer.elapsed();
                    const QString shot = saveScreenshot(outcome.reportDir, QStringLiteral("base02_first_ready"), frame);
                    if (!shot.isEmpty()) readyEvidence.append(shot);
                    if (opts.callbacks.onFrame) {
                        opts.callbacks.onFrame(frame, HudEvent{QStringLiteral("BASE-02"), w.title, w.geometry, false});
                    }
                    break;
                } else {
                    hadBlankOnlyThisTick = true;
                    mainWindow = w;
                }
            }

            if (mainWindowReady) break;
            if (hadBlankOnlyThisTick) {
                sawOnlyBlankWindow = true;
            }

            // Detect early exit (e.g., splash-then-exit or immediate crash) after wrapper & all business procs gone
            if (wrapperExitedEarly && bizAlive == 0 && wins.isEmpty() && launchTimer.elapsed() > 800) {
                if (sawSplashWindow || sawAnyMappedWindow) {
                    readyFailReason = QStringLiteral("SPLASH_EXITED_BEFORE_READY");
                    readyFailDetail = QStringLiteral("Window appeared transiently and process exited before business readiness");
                } else if (sawBusinessProc || appProc.exitCode() != 0) {
                    readyFailReason = QStringLiteral("PROCESS_EXITED_BEFORE_READY");
                    readyFailDetail = QStringLiteral("Application exited before mapping a ready window (launcher exit=%1)").arg(appProc.exitCode());
                } else {
                    readyFailReason = QStringLiteral("PROCESS_EXITED_BEFORE_READY");
                    readyFailDetail = QStringLiteral("Launcher exited before any window mapped (exit=%1)").arg(appProc.exitCode());
                }
                break;
            }

            QThread::msleep(200);
        }

        if (!mainWindowReady && res.runStatus != RunStatus::Cancelled && readyFailReason.isEmpty()) {
            const QImage shot = mainWindow.windowId != 0
                ? display->captureWindow(mainWindow.windowId)
                : display->captureScreen();
            const QString ev = saveScreenshot(outcome.reportDir, QStringLiteral("base02_not_ready"), shot);
            if (!ev.isEmpty()) readyEvidence.append(ev);

            if (sawOnlyBlankWindow) {
                readyFailReason = QStringLiteral("BLANK_WINDOW_NOT_READY");
                readyFailDetail = QStringLiteral("Window mapped but remained blank/solid-color until timeout (%1 ms)").arg(readyTimeoutMs);
            } else {
                readyFailReason = QStringLiteral("READY_TIMEOUT");
                readyFailDetail = QStringLiteral("Timed out waiting %1 ms for business-ready window").arg(readyTimeoutMs);
            }
        }
    }

    if (const auto *s2 = findSpec(QStringLiteral("BASE-02"))) {
        if (res.runStatus == RunStatus::Cancelled) {
            recordCase(makeCaseResult(*s2, CaseStatus::Skip, QStringLiteral("CANCELLED"),
                                      QStringLiteral("Run cancelled before readiness"), launchTimer.elapsed()));
        } else if (mainWindowReady) {
            res.verificationScope.insert(QStringLiteral("original_entry"), QStringLiteral("pass"));
            recordCase(makeCaseResult(*s2, CaseStatus::Pass, {},
                                      QStringLiteral("Window '%1' (%2x%3) ready in %4 ms")
                                          .arg(mainWindow.title)
                                          .arg(mainWindow.geometry.width())
                                          .arg(mainWindow.geometry.height())
                                          .arg(res.telemetry.firstReadyMs),
                                      res.telemetry.firstReadyMs, readyEvidence));
        } else {
            res.verificationScope.insert(QStringLiteral("original_entry"), QStringLiteral("fail"));
            recordCase(makeCaseResult(*s2, CaseStatus::Fail, readyFailReason, readyFailDetail,
                                      launchTimer.elapsed(), readyEvidence));
            addDefect(Severity::P0, s2->caseId, QStringLiteral("s2"),
                      readyFailDetail,
                      QStringLiteral("Non-blank business window ready within %1 ms").arg(readyTimeoutMs),
                      readyFailReason, readyEvidence);
        }
    }

    // Visual-only driver (B02): never fabricate zeroed process metrics when process_monitor is absent
    if (opts.disableProcessTelemetry) {
        res.telemetry.hasRss = false;
        res.telemetry.hasPss = false;
        res.telemetry.pssUnavailableReason = QStringLiteral("process_monitor_not_available_on_driver");
        res.telemetry.hasCpu = false;
    }

    // ==================== 5. EXECUTE REMAINING CASES (EXCEPT BASE-06) ====================
    auto depsSatisfied = [&](const TestCaseSpec &spec, QString *failedDepOut) -> bool {
        for (const QString &dep : spec.dependsOn) {
            const CaseStatus st = statusById.value(dep, CaseStatus::Blocked);
            if (st != CaseStatus::Pass) {
                if (failedDepOut) *failedDepOut = dep;
                return false;
            }
        }
        return true;
    };

    const TestCaseSpec *base06Spec = nullptr;
    int functionalExecuted = 0;
    int functionalFailed = 0;

    for (const auto &spec : res.plan.cases) {
        if (spec.caseId == QLatin1String("BASE-01") || spec.caseId == QLatin1String("BASE-02")) {
            continue;
        }
        if (spec.caseId == QLatin1String("BASE-06")) {
            base06Spec = &spec;
            continue;
        }

        if (isCancelled(opts)) {
            res.runStatus = RunStatus::Cancelled;
            recordCase(makeCaseResult(spec, CaseStatus::Skip, QStringLiteral("CANCELLED"),
                                      QStringLiteral("Skipped due to user cancellation"), 0));
            continue;
        }

        QString failedDep;
        if (!depsSatisfied(spec, &failedDep)) {
            recordCase(makeCaseResult(spec, CaseStatus::Blocked, QStringLiteral("UPSTREAM_FAILED"),
                                      QStringLiteral("Blocked because dependency '%1' did not pass").arg(failedDep), 0));
            continue;
        }

        // Login gate default skip (v0.2 Section 4.4)
        if (spec.requiresCaps.contains(QStringLiteral("login_session")) && opts.loginStrategy == QLatin1String("skip")) {
            const CaseStatus st = spec.required ? CaseStatus::Blocked : CaseStatus::Skip;
            recordCase(makeCaseResult(spec, st, QStringLiteral("LOGIN_REQUIRED"),
                                      QStringLiteral("Login tests skipped per login_strategy=skip"), 0));
            continue;
        }

        // Capability check
        QStringList missingCaps;
        for (const QString &cap : spec.requiresCaps) {
            if (!availableCaps.contains(cap)) missingCaps.append(cap);
        }
        if (!missingCaps.isEmpty()) {
            const CaseStatus st = spec.required ? CaseStatus::Blocked : CaseStatus::Skip;
            recordCase(makeCaseResult(spec, st, QStringLiteral("CAPABILITY_MISSING"),
                                      QStringLiteral("Missing required capabilities: %1").arg(missingCaps.join(QStringLiteral(", "))), 0));
            continue;
        }

        QElapsedTimer caseTimer;
        caseTimer.start();

        if (spec.caseId == QLatin1String("BASE-03")) {
            const auto sA = telemetry.sampleNow(totalTimer.elapsed());
            QThread::msleep(1000);
            const auto sB = telemetry.sampleNow(totalTimer.elapsed());
            if (sB.businessProcCount > 0) {
                recordCase(makeCaseResult(spec, CaseStatus::Pass, {},
                                          QStringLiteral("Observed %1 alive business process(es) (wrapperExitedEarly=%2)")
                                              .arg(sB.businessProcCount)
                                              .arg(wrapperExitedEarly ? QStringLiteral("true") : QStringLiteral("false")),
                                          caseTimer.elapsed()));
            } else {
                res.appCrashed = true;
                recordCase(makeCaseResult(spec, CaseStatus::Fail, QStringLiteral("BUSINESS_PROCESS_EXITED"),
                                          QStringLiteral("Business process disappeared (before=%1, after=%2)")
                                              .arg(sA.businessProcCount).arg(sB.businessProcCount),
                                          caseTimer.elapsed()));
                addDefect(Severity::P0, spec.caseId, QStringLiteral("s3"),
                          QStringLiteral("Business process exited unexpectedly during steady monitoring"),
                          QStringLiteral("Business process alive"),
                          QStringLiteral("0 business processes running"));
            }
        } else if (spec.caseId == QLatin1String("BASE-04")) {
            const int sampleMs = (opts.steadySampleMsOverride > 0) ? opts.steadySampleMsOverride : 3000;
            QElapsedTimer st;
            st.start();
            while (st.elapsed() < sampleMs && !isCancelled(opts)) {
                const auto smp = telemetry.sampleNow(totalTimer.elapsed());
                if (smp.hasRss) {
                    res.telemetry.hasRss = true;
                    if (smp.totalRssMiB > res.telemetry.peakRssMiB) res.telemetry.peakRssMiB = smp.totalRssMiB;
                }
                if (smp.hasPss) {
                    res.telemetry.hasPss = true;
                    if (smp.totalPssMiB > res.telemetry.peakPssMiB) res.telemetry.peakPssMiB = smp.totalPssMiB;
                }
                QThread::msleep(500);
            }
            const auto trend = TelemetryMonitor::evaluateMemoryTrend(
                telemetry.samples(), 0, res.plan.thresholds.memoryMinSamples, 32.0);
            res.telemetry.memoryTrend = trend.trend;
            res.telemetry.hasMemorySlope = trend.hasSlope;
            res.telemetry.memorySlopeMiBPerMin = trend.slopeMiBPerMin;
            if (!res.telemetry.hasPss) {
                res.telemetry.pssUnavailableReason = QStringLiteral("smaps_rollup unavailable or insufficient permission");
            }
            const auto aliveNow = telemetry.sampleNow(totalTimer.elapsed());
            if (aliveNow.businessProcCount <= 0) {
                res.appCrashed = true;
                recordCase(makeCaseResult(spec, CaseStatus::Fail, QStringLiteral("PROCESS_CRASHED_DURING_MEM"),
                                          QStringLiteral("Business process exited during memory observation"),
                                          caseTimer.elapsed()));
            } else {
                if (trend.trend == QLatin1String("suspected_growth")) {
                    res.warnings.append(QStringLiteral("Suspected memory growth: %1 MiB/min").arg(trend.slopeMiBPerMin, 0, 'f', 1));
                }
                recordCase(makeCaseResult(spec, CaseStatus::Pass, {},
                                          QStringLiteral("Peak RSS=%1 MiB, trend=%2").arg(res.telemetry.peakRssMiB, 0, 'f', 1).arg(trend.trend),
                                          caseTimer.elapsed()));
            }
        } else if (spec.caseId == QLatin1String("BASE-05")) {
            const int sampleMs = (opts.steadySampleMsOverride > 0) ? opts.steadySampleMsOverride : 2000;
            QElapsedTimer st;
            st.start();
            while (st.elapsed() < sampleMs && !isCancelled(opts)) {
                const auto smp = telemetry.sampleNow(totalTimer.elapsed());
                if (smp.hasCpu) {
                    res.telemetry.hasCpu = true;
                    if (smp.totalCpuPercent > res.telemetry.peakCpuPercent) res.telemetry.peakCpuPercent = smp.totalCpuPercent;
                    if (smp.totalCpuPercent >= res.plan.thresholds.idleCpuWarnPercent) {
                        res.telemetry.highCpuObserved = true;
                    }
                }
                QThread::msleep(500);
            }

            bool responsive = true;
            QString pingNote = QStringLiteral("window_ping_protocol_not_advertised");
            if (mainWindow.supportsPing) {
                int pingMs = -1;
                responsive = display->pingWindow(mainWindow.windowId, res.plan.thresholds.anrTimeoutMs, &pingMs);
                pingNote = responsive
                    ? QStringLiteral("EWMH _NET_WM_PING replied in %1 ms").arg(pingMs)
                    : QStringLiteral("EWMH _NET_WM_PING timed out after %1 ms").arg(res.plan.thresholds.anrTimeoutMs);
            }

            if (!responsive) {
                res.telemetry.anrDetected = true;
                recordCase(makeCaseResult(spec, CaseStatus::Fail, QStringLiteral("WINDOW_UNRESPONSIVE_ANR"),
                                          pingNote, caseTimer.elapsed()));
                addDefect(Severity::P0, spec.caseId, QStringLiteral("s2"),
                          QStringLiteral("Main window unresponsive to _NET_WM_PING"),
                          QStringLiteral("Reply within timeout"), pingNote);
            } else {
                if (res.telemetry.highCpuObserved) {
                    res.warnings.append(QStringLiteral("High CPU observed (peak %1%) while window remained responsive")
                                            .arg(res.telemetry.peakCpuPercent, 0, 'f', 1));
                }
                recordCase(makeCaseResult(spec, CaseStatus::Pass, {},
                                          QStringLiteral("Peak CPU=%1%, %2").arg(res.telemetry.peakCpuPercent, 0, 'f', 1).arg(pingNote),
                                          caseTimer.elapsed()));
            }
        } else {
            // Execute supported deterministic M1a steps for domain cases
            bool stepBlocked = false;
            bool stepFailed = false;
            QString failRc, failMsg;
            QStringList caseEv;

            for (const auto &st : spec.steps) {
                if (st.action == QLatin1String("capture_frame")) {
                    const QString tag = st.params.value(QLatin1String("tag")).toString(spec.caseId);
                    const QImage frame = display->captureWindow(mainWindow.windowId);
                    const QString ev = saveScreenshot(outcome.reportDir, tag, frame);
                    if (!ev.isEmpty()) caseEv.append(ev);
                    if (opts.callbacks.onFrame) {
                        opts.callbacks.onFrame(frame, HudEvent{spec.caseId, spec.name, mainWindow.geometry, false});
                    }
                } else if (st.action == QLatin1String("assert_frame_not_blank")) {
                    const QImage frame = display->captureWindow(mainWindow.windowId);
                    const auto b = IDisplayDriver::analyzeBlankness(frame);
                    if (!b.valid || b.isBlank) {
                        stepFailed = true;
                        failRc = QStringLiteral("FRAME_BLANK");
                        failMsg = QStringLiteral("Captured window frame is blank (dominantColorRatio=%1)").arg(b.dominantColorRatio, 0, 'f', 3);
                        break;
                    }
                } else if (st.action == QLatin1String("hotkey")) {
                    display->activateWindow(mainWindow.windowId);
                    const QJsonArray keys = st.params.value(QLatin1String("keys")).toArray();
                    if (keys.size() == 1 && keys[0].toString() == QLatin1String("Escape")) {
                        display->sendKeySym(kKeySymEscape);
                    } else if (keys.size() == 1 && keys[0].toString() == QLatin1String("Return")) {
                        display->sendKeySym(kKeySymReturn);
                    }
                    QThread::msleep(150);
                } else if (st.action == QLatin1String("assert_window_responsive")) {
                    const auto smp = telemetry.sampleNow(totalTimer.elapsed());
                    if (smp.businessProcCount <= 0) {
                        stepFailed = true;
                        failRc = QStringLiteral("BUSINESS_PROCESS_EXITED");
                        failMsg = QStringLiteral("Business process exited during %1").arg(spec.caseId);
                        break;
                    }
                    if (mainWindow.supportsPing && !display->pingWindow(mainWindow.windowId, 5000)) {
                        stepFailed = true;
                        failRc = QStringLiteral("WINDOW_UNRESPONSIVE_ANR");
                        failMsg = QStringLiteral("Window unresponsive during %1").arg(spec.caseId);
                        break;
                    }
                } else if (st.action == QLatin1String("snapshot_process_tree")
                           || st.action == QLatin1String("assert_business_process_alive")) {
                    const auto smp = telemetry.sampleNow(totalTimer.elapsed());
                    if (st.action == QLatin1String("assert_business_process_alive") && smp.businessProcCount <= 0) {
                        stepFailed = true;
                        failRc = QStringLiteral("BUSINESS_PROCESS_EXITED");
                        failMsg = QStringLiteral("Expected alive business process");
                        break;
                    }
                } else {
                    // Action reserved for M1b/M2 (e.g., WPS docx roundtrip, mock HTTP, stress)
                    stepBlocked = true;
                    failRc = QStringLiteral("ACTION_NOT_IMPLEMENTED_IN_M1A");
                    failMsg = QStringLiteral("Step action '%1' requires M1b/M2 capability").arg(st.action);
                    break;
                }
            }

            if (stepBlocked) {
                const CaseStatus st = spec.required ? CaseStatus::Blocked : CaseStatus::Skip;
                recordCase(makeCaseResult(spec, st, failRc, failMsg, caseTimer.elapsed(), caseEv));
            } else if (stepFailed) {
                functionalExecuted += 1;
                functionalFailed += 1;
                recordCase(makeCaseResult(spec, CaseStatus::Fail, failRc, failMsg, caseTimer.elapsed(), caseEv));
                addDefect(spec.severity, spec.caseId, {}, failMsg, spec.name, failRc, caseEv);
            } else {
                functionalExecuted += 1;
                recordCase(makeCaseResult(spec, CaseStatus::Pass, {}, QStringLiteral("All assertions satisfied"),
                                          caseTimer.elapsed(), caseEv));
            }
        }
    }

    if (functionalExecuted > 0) {
        res.verificationScope.insert(QStringLiteral("functional"),
                                     functionalFailed == 0 ? QStringLiteral("pass") : QStringLiteral("fail"));
    }

    // ==================== 6. GRACEFUL EXIT CHECK BEFORE CLEANUP (BASE-06) ====================
    if (base06Spec) {
        if (isCancelled(opts)) {
            res.runStatus = RunStatus::Cancelled;
            recordCase(makeCaseResult(*base06Spec, CaseStatus::Skip, QStringLiteral("CANCELLED"),
                                      QStringLiteral("Cancelled before graceful exit check"), 0));
        } else if (statusById.value(QStringLiteral("BASE-02"), CaseStatus::Blocked) != CaseStatus::Pass) {
            recordCase(makeCaseResult(*base06Spec, CaseStatus::Blocked, QStringLiteral("UPSTREAM_FAILED"),
                                      QStringLiteral("Blocked because BASE-02 did not pass"), 0));
        } else if (opts.disableProcessTelemetry) {
            recordCase(makeCaseResult(*base06Spec, CaseStatus::Blocked, QStringLiteral("CAPABILITY_MISSING"),
                                      QStringLiteral("Missing required capability: process_monitor"), 0));
        } else {
            const int exitTimeoutMs = (opts.gracefulExitTimeoutMsOverride > 0)
                ? opts.gracefulExitTimeoutMsOverride
                : res.plan.thresholds.gracefulExitTimeoutMs;

            QElapsedTimer exitTimer;
            exitTimer.start();

            if (mainWindow.windowId != 0) {
                display->activateWindow(mainWindow.windowId);
                QThread::msleep(100);
                if (opts.exitAction == QLatin1String("return_key")) {
                    display->sendKeySym(kKeySymReturn);
                } else {
                    display->closeWindow(mainWindow.windowId);
                }
            }

            bool exitedCleanly = false;
            while (exitTimer.elapsed() < exitTimeoutMs) {
                const auto procs = telemetry.scanTaskProcesses();
                int bizAlive = 0;
                for (const auto &p : procs) {
                    if (p.role == ProcessRole::Business && p.state != 'Z') bizAlive += 1;
                }
                if (bizAlive == 0 && display->listWindows().isEmpty()) {
                    exitedCleanly = true;
                    res.telemetry.gracefulExitMs = exitTimer.elapsed();
                    break;
                }
                QThread::msleep(150);
            }

            // Snapshot residual & zombie counts BEFORE framework forced cleanup (A05)
            const auto postExitProcs = telemetry.scanTaskProcesses();
            int residualBiz = 0;
            int zombies = 0;
            int wineserverCount = 0;
            for (const auto &p : postExitProcs) {
                if (p.state == 'Z') zombies += 1;
                else if (p.role == ProcessRole::Business) residualBiz += 1;
                else if (p.comm == QLatin1String("wineserver")) wineserverCount += 1;
            }
            res.telemetry.residualBusinessProcsBeforeCleanup = residualBiz;
            res.telemetry.zombieProcsBeforeCleanup = zombies;
            res.telemetry.wineserverExitNote = (wineserverCount > 0)
                ? QStringLiteral("wineserver linger active (%1 proc) before cleanup").arg(wineserverCount)
                : QStringLiteral("wineserver exited");

            if (exitedCleanly && residualBiz == 0 && zombies == 0) {
                recordCase(makeCaseResult(*base06Spec, CaseStatus::Pass, {},
                                          QStringLiteral("Exited cleanly in %1 ms with 0 residual business procs and 0 zombies")
                                              .arg(res.telemetry.gracefulExitMs),
                                          res.telemetry.gracefulExitMs));
            } else {
                QStringList exitEv;
                const QImage lastImg = display->captureScreen();
                const QString ev = saveScreenshot(outcome.reportDir, QStringLiteral("base06_exit_timeout"), lastImg);
                if (!ev.isEmpty()) exitEv.append(ev);
                const QString detail = QStringLiteral("Graceful exit failed after %1 ms (residual_business=%2, zombies=%3)")
                                           .arg(exitTimer.elapsed()).arg(residualBiz).arg(zombies);
                recordCase(makeCaseResult(*base06Spec, CaseStatus::Fail, QStringLiteral("GRACEFUL_EXIT_TIMEOUT"),
                                          detail, exitTimer.elapsed(), exitEv));
                addDefect(Severity::P1, base06Spec->caseId, QStringLiteral("s2"),
                          detail,
                          QStringLiteral("Application exits cleanly within %1 ms with 0 zombies").arg(exitTimeoutMs),
                          QStringLiteral("residual=%1, zombies=%2").arg(residualBiz).arg(zombies),
                          exitEv);
            }
        }
    }

    // ==================== 6b. OPTIONAL SECOND LAUNCH REUSING SAME TASK PREFIX (9.2 / A01) ====================
    if (opts.verifySecondLaunch
        && statusById.value(QStringLiteral("BASE-06"), CaseStatus::Blocked) == CaseStatus::Pass
        && !isCancelled(opts)) {
        QProcess secondProc;
        secondProc.setProgram(launchCmd.program);
        secondProc.setArguments(launchCmd.arguments);
        secondProc.setWorkingDirectory(launchCmd.workingDirectory);
        secondProc.setProcessEnvironment(launchCmd.environment);
        QElapsedTimer secondTimer;
        secondTimer.start();
        secondProc.start();
        if (secondProc.waitForStarted(5000)) {
            WindowInfo w2;
            bool ready2 = false;
            while (secondTimer.elapsed() < readyTimeoutMs) {
                QSet<qint64> infra2;
                for (const auto &p : telemetry.scanTaskProcesses()) {
                    if (p.role == ProcessRole::WineInfra) infra2.insert(p.pid);
                }
                for (const auto &w : display->listWindows()) {
                    if (isNonBusinessWindow(w, infra2)) continue;
                    const QImage f = display->captureWindow(w.windowId);
                    const auto b = IDisplayDriver::analyzeBlankness(f);
                    if (b.valid && !b.isBlank) {
                        w2 = w;
                        ready2 = true;
                        res.telemetry.secondReadyMs = secondTimer.elapsed();
                        break;
                    }
                }
                if (ready2) break;
                QThread::msleep(200);
            }
            if (ready2) {
                display->activateWindow(w2.windowId);
                QThread::msleep(100);
                if (opts.exitAction == QLatin1String("return_key")) display->sendKeySym(kKeySymReturn);
                else display->closeWindow(w2.windowId);
                secondProc.waitForFinished(10000);
            }
        }
    }

    // Verify template directory was never mutated by the run (A01)
    if (!sandbox.verifyTemplateUntouched(*selected)) {
        res.warnings.append(QStringLiteral("Template directory inside rootfs was unexpectedly modified"));
    }

    // ==================== 7. ARCHIVE EVIDENCE BEFORE CLEANUP ====================
    QString csvErr;
    if (telemetry.writeCsv(outcome.reportDir + QStringLiteral("/assets/telemetry.csv"), &csvErr)) {
        res.evidenceIndex.insert(QStringLiteral("telemetry_csv"), QStringLiteral("assets/telemetry.csv"));
    }

    bool wineCrashLog = false;
    const QString excerpt = extractWineErrorExcerpt(sandbox.paths().wineLogPath, &wineCrashLog);
    if (!excerpt.isEmpty()) {
        QFile ef(outcome.reportDir + QStringLiteral("/assets/wine_error_excerpt.log"));
        if (ef.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            ef.write(excerpt.toUtf8());
            res.evidenceIndex.insert(QStringLiteral("wine_error_excerpt"), QStringLiteral("assets/wine_error_excerpt.log"));
        }
    }

    // ==================== 8. RELEASE INPUT, RECLAIM SANDBOX & DISPLAY ====================
    display->releaseAllKeys();
    if (appProc.state() != QProcess::NotRunning) {
        appProc.terminate();
        if (!appProc.waitForFinished(2000)) {
            appProc.kill();
            appProc.waitForFinished(1000);
        }
    }
    res.cleanupStatus = sandbox.cleanup(opts.retainSandbox, &res.cleanupDetail);
    display->stop();

    emitEvent(QStringLiteral("cleanup"), {}, {}, toString(res.cleanupStatus), {}, res.cleanupDetail);

    // ==================== 9. PUBLISH FINAL RESULT ====================
    return finalizeAndPublish();
}

} // namespace wv
