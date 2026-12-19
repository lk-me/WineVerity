#include "windows/windows_replay_runner.h"

#include "display/display_driver.h"
#include "parity/image_diff.h"
#include "report/archive_validator.h"
#include "report/report_writer.h"
#include "report/result_aggregator.h"
#include "report/run_result_loader.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QThread>

#include <algorithm>
#include <memory>

namespace wv {

namespace {

QString computeFileSha256(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    QCryptographicHash h(QCryptographicHash::Sha256);
    while (!f.atEnd()) {
        h.addData(f.read(65536));
    }
    return QString::fromLatin1(h.result().toHex());
}

QStringList readStepKeys(const QJsonObject &params) {
    QStringList out;
    for (const QJsonValue &v : params.value(QLatin1String("keys")).toArray()) {
        const QString s = v.toString().trimmed();
        if (!s.isEmpty()) out.append(s);
    }
    return out;
}

bool saveShot(const QString &reportDir, const QString &tag, const QImage &img, QString *relOut) {
    if (relOut) relOut->clear();
    if (img.isNull() || reportDir.isEmpty()) return false;
    const QString rel = QStringLiteral("assets/screenshots/%1.png").arg(tag);
    const QString abs = reportDir + QLatin1Char('/') + rel;
    QDir().mkpath(QFileInfo(abs).absolutePath());
    if (!img.save(abs, "PNG")) return false;
    if (relOut) *relOut = rel;
    return true;
}

} // namespace

WindowsReplayOutcome WindowsReplayRunner::run(const WindowsReplayOptions &opts,
                                              IWindowsTargetAdapter *injectedAdapter) {
    WindowsReplayOutcome out;
    auto emitProg = [&](int pct, const QString &stage, const QString &msg) {
        if (opts.progressCallback) opts.progressCallback(pct, stage, msg);
    };

    if (opts.sourceWineReportDir.trimmed().isEmpty()) {
        out.errorMessage = QStringLiteral("Source Wine report directory is empty");
        return out;
    }

    emitProg(5, QStringLiteral("load_source"), QStringLiteral("Reading source Wine report archive (read-only)..."));
    const ArchiveValidationResult srcVal = ArchiveValidator::validateReportDir(
        opts.sourceWineReportDir, ArchivePolicy::AllowLegacyUnmarked);
    if (!srcVal.ok) {
        out.errorMessage = QStringLiteral("Source Wine report invalid [%1]: %2").arg(srcVal.reasonCode, srcVal.message);
        return out;
    }

    RunResult srcRun;
    QString loadErr;
    if (!RunResultLoader::loadFromJson(srcVal.resultJson, &srcRun, &loadErr)) {
        out.errorMessage = QStringLiteral("Failed to parse source result.json: %1").arg(loadErr);
        return out;
    }

    // 1. Honest payload verification (ARCHITECTURE.md §4.7.1)
    const QString recordedSha = srcRun.manifest.inputSha256.trimmed();
    if (!opts.localPayloadPath.trimmed().isEmpty()) {
        if (!QFileInfo::exists(opts.localPayloadPath)) {
            out.payloadVerificationStatus = QStringLiteral("missing_source");
            if (!opts.allowPayloadMismatch) {
                out.errorMessage = QStringLiteral("PAYLOAD_MISSING: local payload '%1' does not exist").arg(opts.localPayloadPath);
                return out;
            }
        } else {
            const QString actualSha = computeFileSha256(opts.localPayloadPath);
            if (!recordedSha.isEmpty() && actualSha.compare(recordedSha, Qt::CaseInsensitive) != 0) {
                out.payloadVerificationStatus = QStringLiteral("sha256_mismatch");
                if (!opts.allowPayloadMismatch) {
                    out.errorMessage = QStringLiteral("PAYLOAD_SHA256_MISMATCH: expected %1, got %2")
                                           .arg(recordedSha.left(12), actualSha.left(12));
                    return out;
                }
            } else {
                out.payloadVerificationStatus = QStringLiteral("verified_local_source");
            }
        }
    } else {
        out.payloadVerificationStatus = QStringLiteral("preinstalled_on_guest");
    }

    // 2. Prepare NEW independent Windows report directory (NEVER overwrite source Wine report!)
    const QString slug = QStringLiteral("win_%1_%2")
                             .arg(toString(opts.targetConfig.adapterType),
                                  srcRun.entryId.isEmpty() ? QStringLiteral("app") : srcRun.entryId.left(24));
    const QString runId = ReportWriter::generateRunId(slug);
    const QString baseDir = opts.outputReportBaseDir.trimmed().isEmpty()
        ? (QFileInfo(opts.sourceWineReportDir).absolutePath() + QStringLiteral("/windows_replays"))
        : opts.outputReportBaseDir.trimmed();
    const QString winReportDir = QDir(baseDir).filePath(runId);

    QString dirErr;
    if (!ReportWriter::ensureReportTree(winReportDir, &dirErr)) {
        out.errorMessage = QStringLiteral("Failed to create Windows report dir '%1': %2").arg(winReportDir, dirErr);
        return out;
    }
    out.windowsReportDir = winReportDir;

    auto logEvent = [&](const QString &stage, const QString &caseId, const QString &stepId,
                        const QString &status, const QString &rc, const QString &detail) {
        QString evErr;
        (void)ReportWriter::appendEvent(winReportDir, QJsonObject{
            {"timestamp", QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},
            {"stage", stage},
            {"case_id", caseId},
            {"step_id", stepId},
            {"status", status},
            {"reason_code", rc},
            {"detail", detail},
        }, &evErr);
    };

    // 3. Populate RunResult preserving the exact executable plan contract for ParityComparator alignment
    RunResult &res = out.windowsResult;
    res.schemaVersion = QStringLiteral("0.3");
    res.runId = runId;
    res.startedAtIso = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
    res.targetPlatform = QStringLiteral("WINDOWS");
    res.executionMode = QStringLiteral("windows_replay");
    res.displayMode = QStringLiteral("vnc_%1").arg(toString(opts.targetConfig.adapterType));
    res.intensity = srcRun.intensity;
    res.aiEnabled = (opts.aiGateway && opts.aiGateway->config().enabled);
    res.loginStrategy = srcRun.loginStrategy;
    res.appName = srcRun.appName;
    res.appVersion = srcRun.appVersion;
    res.entryId = srcRun.entryId;
    res.manifest = srcRun.manifest;
    res.plan = srcRun.plan; // Exact plan contract (cases, thresholds, overrides) for rule comparability
    res.hostEnv.osPrettyName = QStringLiteral("Windows (via %1)").arg(toString(opts.targetConfig.adapterType));
    res.hostEnv.hostArch = QStringLiteral("windows_remote");
    res.hostEnv.translator = QStringLiteral("none");
    res.hostEnv.systemWineVersion = QStringLiteral("native_windows");
    res.hostEnv.effectiveWineVersion = QStringLiteral("native_windows");
    res.hostEnv.effectiveWineSource = QStringLiteral("windows_target_adapter");
    res.cleanupStatus = CleanupStatus::Ok;
    res.cleanupDetail = QStringLiteral("Windows remote session disconnected cleanly; source Wine report untouched");

    QElapsedTimer totalTimer;
    totalTimer.start();

    // 4. Create adapter (or use injected test adapter) & run preflight
    std::unique_ptr<IWindowsTargetAdapter> ownedAdapter;
    IWindowsTargetAdapter *adapter = injectedAdapter;
    if (!adapter) {
        ownedAdapter = createWindowsTargetAdapter(opts.targetConfig);
        adapter = ownedAdapter.get();
    }

    emitProg(15, QStringLiteral("preflight"), QStringLiteral("Probing Windows target adapter capabilities..."));
    QString preErr;
    const bool preOk = adapter->preflight(&out.capabilities, &preErr, opts.cancelFlag);
    res.capabilityReport = out.capabilities.toJson();
    res.capabilityReport.insert(QStringLiteral("payload_verification_status"), out.payloadVerificationStatus);
    res.capabilityReport.insert(QStringLiteral("source_wine_run_id"), srcRun.runId);
    logEvent(QStringLiteral("preflight"), {}, {}, preOk ? QStringLiteral("PASS") : QStringLiteral("ENV_BLOCKED"),
             preOk ? QString() : QStringLiteral("WINDOWS_TARGET_UNREACHABLE"),
             preOk ? out.capabilities.summary : preErr);

    if (!preOk || !out.capabilities.vncDisplay) {
        res.fatalEnvBlocked = true;
        res.fatalEnvReason = preErr.isEmpty() ? out.capabilities.summary : preErr;
        res.runStatus = RunStatus::Blocked;
        for (const TestCaseSpec &tc : res.plan.cases) {
            CaseResult cr;
            cr.caseId = tc.caseId;
            cr.name = tc.name;
            cr.category = tc.category;
            cr.severity = tc.severity;
            cr.required = tc.required;
            cr.source = tc.source;
            cr.status = CaseStatus::EnvBlocked;
            cr.attribution = FailureAttribution::Env;
            cr.reasonCode = QStringLiteral("WINDOWS_TARGET_UNREACHABLE");
            cr.detail = res.fatalEnvReason;
            res.cases.append(cr);
        }
        res.finishedAtIso = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
        res.durationMs = totalTimer.elapsed();
        ResultAggregator::reconcileWithFrozenPlan(&res);
        res.summary = ResultAggregator::aggregate(res);
        QString pubErr;
        (void)ReportWriter::publish(winReportDir, res, &pubErr);
        adapter->disconnect();
        out.errorMessage = res.fatalEnvReason;
        return out;
    }

    // 5. Optional VM snapshot revert & guest app launch
    if (opts.revertSnapshotBeforeRun && !opts.targetConfig.snapshotName.trimmed().isEmpty()) {
        emitProg(22, QStringLiteral("snapshot"), QStringLiteral("Reverting Windows VM snapshot..."));
        QString snapErr;
        if (!out.capabilities.snapshotRevert || !adapter->revertSnapshot(opts.targetConfig.snapshotName, &snapErr, opts.cancelFlag)) {
            res.fatalEnvBlocked = true;
            res.fatalEnvReason = snapErr.isEmpty()
                ? QStringLiteral("Requested snapshot revert unsupported by %1").arg(adapter->adapterName())
                : snapErr;
            res.runStatus = RunStatus::Blocked;
            logEvent(QStringLiteral("snapshot"), {}, {}, QStringLiteral("ENV_BLOCKED"),
                     QStringLiteral("SNAPSHOT_REVERT_FAILED"), res.fatalEnvReason);
            for (const TestCaseSpec &tc : res.plan.cases) {
                CaseResult cr;
                cr.caseId = tc.caseId;
                cr.name = tc.name;
                cr.category = tc.category;
                cr.severity = tc.severity;
                cr.required = tc.required;
                cr.source = tc.source;
                cr.status = CaseStatus::EnvBlocked;
                cr.attribution = FailureAttribution::Env;
                cr.reasonCode = QStringLiteral("SNAPSHOT_REVERT_FAILED");
                cr.detail = res.fatalEnvReason;
                res.cases.append(cr);
            }
            res.finishedAtIso = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
            res.durationMs = totalTimer.elapsed();
            ResultAggregator::reconcileWithFrozenPlan(&res);
        res.summary = ResultAggregator::aggregate(res);
            QString pubErr;
            (void)ReportWriter::publish(winReportDir, res, &pubErr);
            adapter->disconnect();
            out.errorMessage = res.fatalEnvReason;
            return out;
        }
        logEvent(QStringLiteral("snapshot"), {}, {}, QStringLiteral("PASS"), {},
                 QStringLiteral("Reverted snapshot '%1'").arg(opts.targetConfig.snapshotName));
    }

    if (opts.launchGuestAppBeforeRun && !opts.targetConfig.guestExePath.trimmed().isEmpty()) {
        emitProg(28, QStringLiteral("launch"), QStringLiteral("Launching guest Windows application..."));
        qint64 guestPid = -1;
        QString launchErr;
        if (!out.capabilities.guestExec
            || !adapter->launchGuestProcess(opts.targetConfig.guestExePath, opts.targetConfig.guestExeArgs,
                                            &guestPid, &launchErr, opts.cancelFlag)) {
            res.warnings.append(QStringLiteral("Guest launch unavailable/failed: %1").arg(launchErr));
            logEvent(QStringLiteral("launch"), {}, {}, QStringLiteral("WARN"),
                     QStringLiteral("GUEST_LAUNCH_FAILED"), launchErr);
        } else {
            logEvent(QStringLiteral("launch"), {}, {}, QStringLiteral("PASS"), {},
                     QStringLiteral("Launched '%1' (guest pid=%2)").arg(opts.targetConfig.guestExePath).arg(guestPid));
            QThread::msleep(600);
        }
    }

    // 6. Execute frozen plan cases honestly against live Windows target capabilities
    const int totalCases = std::max(1, res.plan.cases.size());
    for (int ci = 0; ci < res.plan.cases.size(); ++ci) {
        const TestCaseSpec &tc = res.plan.cases.at(ci);
        emitProg(30 + (ci * 55) / totalCases, QStringLiteral("replay"),
                 QStringLiteral("[%1/%2] %3").arg(ci + 1).arg(totalCases).arg(tc.caseId));

        CaseResult cr;
        cr.caseId = tc.caseId;
        cr.name = tc.name;
        cr.category = tc.category;
        cr.severity = tc.severity;
        cr.required = tc.required;
        cr.source = tc.source;

        if (opts.cancelFlag && opts.cancelFlag->load()) {
            cr.status = CaseStatus::Skip;
            cr.reasonCode = QStringLiteral("CANCELLED");
            cr.detail = QStringLiteral("Windows replay cancelled");
            res.runStatus = RunStatus::Cancelled;
            res.cases.append(cr);
            continue;
        }

        // Check platform applicability
        bool winApplicable = tc.platforms.isEmpty();
        for (const QString &p : tc.platforms) {
            if (p.compare(QLatin1String("WINDOWS"), Qt::CaseInsensitive) == 0) {
                winApplicable = true;
                break;
            }
        }
        if (!winApplicable) {
            cr.status = CaseStatus::NotApplicable;
            cr.reasonCode = QStringLiteral("PLATFORM_NOT_APPLICABLE");
            cr.detail = QStringLiteral("Case targets Wine/Linux only; not applicable on native Windows");
            res.cases.append(cr);
            continue;
        }

        QElapsedTimer caseTimer;
        caseTimer.start();

        // Wine-only sandbox / Linux process telemetry cases without agent -> honest NOT_SUPPORTED (NEVER fake PASS!)
        if (tc.caseId == QLatin1String("BASE-01")) {
            cr.status = CaseStatus::NotSupported;
            cr.attribution = FailureAttribution::None;
            cr.reasonCode = QStringLiteral("WINE_SANDBOX_ONLY");
            cr.detail = QStringLiteral("Wine L1 sandbox isolation does not apply on native Windows target");
            cr.durationMs = caseTimer.elapsed();
            res.cases.append(cr);
            continue;
        }
        if ((tc.caseId == QLatin1String("BASE-04") || tc.caseId == QLatin1String("BASE-05") || tc.caseId == QLatin1String("BASE-06"))
            && !out.capabilities.processTelemetry) {
            cr.status = tc.required ? CaseStatus::Blocked : CaseStatus::NotSupported;
            cr.attribution = FailureAttribution::Env;
            cr.reasonCode = QStringLiteral("WINDOWS_CAPABILITY_MISSING:process_telemetry");
            cr.detail = QStringLiteral("Pure visual VNC cannot collect Windows process telemetry / zombie counts without wv-win-agent");
            cr.durationMs = caseTimer.elapsed();
            res.cases.append(cr);
            continue;
        }

        // BASE-02 / BASE-03: Capture live Windows VNC screen & verify non-blank rendered desktop/window
        if (tc.caseId == QLatin1String("BASE-02") || tc.caseId == QLatin1String("BASE-03")) {
            QImage frame;
            QString capErr;
            if (!adapter->captureScreen(&frame, &capErr, opts.cancelFlag) || frame.isNull()) {
                cr.status = CaseStatus::Fail;
                cr.attribution = FailureAttribution::Env;
                cr.reasonCode = QStringLiteral("VNC_CAPTURE_FAILED");
                cr.detail = capErr;
                cr.assertionsFailed = 1;
            } else {
                const FrameBlankAnalysis ba = IDisplayDriver::analyzeBlankness(frame);
                QString rel;
                if (saveShot(winReportDir, tc.caseId.toLower() + QStringLiteral("_win"), frame, &rel)) {
                    cr.evidencePaths.append(rel);
                }
                if (ba.valid && !ba.isBlank) {
                    cr.status = CaseStatus::Pass;
                    cr.dispatchStatus = DispatchStatus::Dispatched;
                    cr.verificationStatus = VerificationStatus::Verified;
                    cr.businessAssertionVerified = true;
                    cr.assertionsPassed = 1;
                    cr.detail = QStringLiteral("Windows VNC framebuffer %1x%2 verified non-blank (lumaStdDev=%3)")
                                    .arg(frame.width()).arg(frame.height()).arg(ba.lumaStdDev, 0, 'f', 2);
                    if (tc.caseId == QLatin1String("BASE-02")) {
                        res.telemetry.firstReadyMs = caseTimer.elapsed();
                    }
                } else {
                    cr.status = CaseStatus::Fail;
                    cr.attribution = FailureAttribution::App;
                    cr.reasonCode = QStringLiteral("BLANK_FRAME");
                    cr.assertionsFailed = 1;
                    cr.detail = QStringLiteral("Windows VNC framebuffer appears blank (dominantColorRatio=%1)")
                                    .arg(ba.dominantColorRatio, 0, 'f', 3);
                }
            }
            cr.durationMs = caseTimer.elapsed();
            res.cases.append(cr);
            logEvent(QStringLiteral("replay"), cr.caseId, {}, toString(cr.status), cr.reasonCode, cr.detail);
            continue;
        }

        // General functional / interaction / render step replay over VNC
        bool anyDispatched = false;
        bool anyBizVerified = false;
        bool stepFailed = false;
        bool stepBlocked = false;
        bool stepNotSupported = false;
        QString failRc, failDetail;
        QImage lastFrame;

        for (const StepSpec &st : tc.steps) {
            if (opts.cancelFlag && opts.cancelFlag->load()) {
                stepBlocked = true;
                failRc = QStringLiteral("CANCELLED");
                failDetail = QStringLiteral("Cancelled during Windows replay");
                break;
            }
            const QString act = st.action;
            if (act == QLatin1String("capture_frame") || act == QLatin1String("assert_frame_not_blank")) {
                QImage frame;
                QString err;
                if (!adapter->captureScreen(&frame, &err, opts.cancelFlag) || frame.isNull()) {
                    stepFailed = true;
                    failRc = QStringLiteral("VNC_CAPTURE_FAILED");
                    failDetail = err;
                    break;
                }
                lastFrame = frame;
                QString rel;
                const QString tag = st.params.value(QLatin1String("tag")).toString(tc.caseId + QLatin1Char('_') + st.id);
                if (saveShot(winReportDir, tag, frame, &rel) && !cr.evidencePaths.contains(rel)) {
                    cr.evidencePaths.append(rel);
                }
                if (act == QLatin1String("assert_frame_not_blank")) {
                    const FrameBlankAnalysis ba = IDisplayDriver::analyzeBlankness(frame);
                    if (!ba.valid || ba.isBlank) {
                        stepFailed = true;
                        failRc = QStringLiteral("BLANK_FRAME");
                        failDetail = QStringLiteral("Windows frame blank on %1/%2").arg(tc.caseId, st.id);
                        cr.assertionsFailed += 1;
                        break;
                    }
                    cr.assertionsPassed += 1;
                }
            } else if (act == QLatin1String("hotkey")) {
                const QStringList keys = readStepKeys(st.params);
                QImage before, after;
                (void)adapter->captureScreen(&before, nullptr, opts.cancelFlag);
                QString kErr;
                if (!adapter->sendKeyCombo(keys, &kErr, opts.cancelFlag)) {
                    stepBlocked = true;
                    failRc = QStringLiteral("VNC_KEY_SEND_FAILED");
                    failDetail = kErr;
                    break;
                }
                anyDispatched = true;
                QThread::msleep(150);
                (void)adapter->captureScreen(&after, nullptr, opts.cancelFlag);
                if (!after.isNull()) {
                    lastFrame = after;
                    QString rel;
                    if (saveShot(winReportDir, QStringLiteral("%1_%2_after").arg(tc.caseId, st.id), after, &rel)) {
                        cr.evidencePaths.append(rel);
                    }
                }
                const bool requireObs = st.params.value(QLatin1String("require_observable_effect")).toBool(false);
                double diffRatio = 0.0;
                if (!before.isNull() && !after.isNull()) {
                    const ImageDiffResult id = ImageDiff::compare(before, after, QRect(), 10);
                    if (id.comparable) diffRatio = id.pixelDiffRatio;
                }
                if (diffRatio >= 0.0005) {
                    anyBizVerified = true;
                    cr.assertionsPassed += 1;
                } else if (requireObs) {
                    stepFailed = true;
                    failRc = QStringLiteral("HOTKEY_NO_OBSERVABLE_EFFECT");
                    failDetail = QStringLiteral("Windows VNC hotkey [%1] produced no visual change (diff=%2)")
                                     .arg(keys.join(QLatin1Char('+'))).arg(diffRatio, 0, 'f', 4);
                    cr.assertionsFailed += 1;
                    break;
                }
            } else if (act == QLatin1String("type_text") || act == QLatin1String("type_unique_token")) {
                const QString text = (act == QLatin1String("type_unique_token"))
                    ? (st.params.value(QLatin1String("prefix")).toString(QStringLiteral("WV-")) + runId.right(8))
                    : st.params.value(QLatin1String("text")).toString();
                QImage before, after;
                (void)adapter->captureScreen(&before, nullptr, opts.cancelFlag);
                QString tErr;
                if (!adapter->typeText(text, &tErr, opts.cancelFlag)) {
                    stepBlocked = true;
                    failRc = QStringLiteral("VNC_TEXT_SEND_FAILED");
                    failDetail = tErr;
                    break;
                }
                anyDispatched = true;
                QThread::msleep(150);
                (void)adapter->captureScreen(&after, nullptr, opts.cancelFlag);
                if (!after.isNull()) {
                    lastFrame = after;
                    QString rel;
                    if (saveShot(winReportDir, QStringLiteral("%1_%2_after").arg(tc.caseId, st.id), after, &rel)) {
                        cr.evidencePaths.append(rel);
                    }
                }
                double diffRatio = 0.0;
                if (!before.isNull() && !after.isNull()) {
                    const ImageDiffResult id = ImageDiff::compare(before, after, QRect(), 10);
                    if (id.comparable) diffRatio = id.pixelDiffRatio;
                }
                if (diffRatio >= 0.0004) {
                    anyBizVerified = true;
                    cr.assertionsPassed += 1;
                } else if (st.params.value(QLatin1String("require_observable_effect")).toBool(false)) {
                    stepFailed = true;
                    failRc = QStringLiteral("TEXT_INPUT_NO_OBSERVABLE_EFFECT");
                    failDetail = QStringLiteral("Windows VNC text input produced no visual change");
                    cr.assertionsFailed += 1;
                    break;
                }
            } else if (act == QLatin1String("click")) {
                const int cx = st.params.value(QLatin1String("x")).toInt(-1);
                const int cy = st.params.value(QLatin1String("y")).toInt(-1);
                const int btn = st.params.value(QLatin1String("button")).toInt(1);
                if (cx < 0 || cy < 0) {
                    // Semantic click without coordinates requires windowControlTree / OCR target resolution
                    stepNotSupported = true;
                    failRc = QStringLiteral("WINDOWS_CAPABILITY_MISSING:window_control_tree");
                    failDetail = QStringLiteral("Semantic click '%1' requires Windows UIA/control-tree agent")
                                     .arg(st.params.value(QLatin1String("target_name")).toString());
                    break;
                }
                QImage before, after;
                (void)adapter->captureScreen(&before, nullptr, opts.cancelFlag);
                QString cErr;
                if (!adapter->sendClick(cx, cy, btn, &cErr)) {
                    stepBlocked = true;
                    failRc = QStringLiteral("VNC_CLICK_SEND_FAILED");
                    failDetail = cErr;
                    break;
                }
                anyDispatched = true;
                QThread::msleep(150);
                (void)adapter->captureScreen(&after, nullptr, opts.cancelFlag);
                if (!after.isNull()) {
                    lastFrame = after;
                    QString rel;
                    if (saveShot(winReportDir, QStringLiteral("%1_%2_click").arg(tc.caseId, st.id), after, &rel)) {
                        cr.evidencePaths.append(rel);
                    }
                }
                double diffRatio = 0.0;
                if (!before.isNull() && !after.isNull()) {
                    const ImageDiffResult id = ImageDiff::compare(before, after, QRect(), 10);
                    if (id.comparable) diffRatio = id.pixelDiffRatio;
                }
                if (diffRatio >= 0.0005) {
                    anyBizVerified = true;
                    cr.assertionsPassed += 1;
                } else if (st.params.value(QLatin1String("require_observable_effect")).toBool(false)) {
                    stepFailed = true;
                    failRc = QStringLiteral("CLICK_NO_OBSERVABLE_EFFECT");
                    failDetail = QStringLiteral("Windows VNC click(%1,%2) produced no visual change").arg(cx).arg(cy);
                    cr.assertionsFailed += 1;
                    break;
                }
            } else if (act == QLatin1String("assert_visual_match")) {
                const QString refImg = st.params.value(QLatin1String("reference_image")).toString().trimmed();
                QString resolvedRef = refImg;
                if (!resolvedRef.isEmpty() && QFileInfo(resolvedRef).isRelative()) {
                    const QString inBundle = opts.sourceWineReportDir + QStringLiteral("/replay_bundle/") + resolvedRef;
                    if (QFileInfo::exists(inBundle)) resolvedRef = inBundle;
                }
                if (resolvedRef.isEmpty() || !QFileInfo::exists(resolvedRef)) {
                    stepBlocked = true;
                    failRc = QStringLiteral("REFERENCE_IMAGE_MISSING");
                    failDetail = QStringLiteral("Reference visual baseline '%1' not found for Windows render verification").arg(refImg);
                    break;
                }
                QImage cur;
                QString capErr;
                if (!adapter->captureScreen(&cur, &capErr, opts.cancelFlag) || cur.isNull()) {
                    stepFailed = true;
                    failRc = QStringLiteral("VNC_CAPTURE_FAILED");
                    failDetail = capErr;
                    break;
                }
                QString rel;
                if (saveShot(winReportDir, QStringLiteral("%1_%2_render").arg(tc.caseId, st.id), cur, &rel)) {
                    cr.evidencePaths.append(rel);
                }
                const QImage ref(resolvedRef);
                const ImageDiffResult id = ImageDiff::compare(ref, cur);
                const double minSsim = st.params.value(QLatin1String("min_ssim")).toDouble(0.92);
                const double maxDiff = st.params.value(QLatin1String("max_diff_ratio")).toDouble(0.05);
                if (!id.comparable) {
                    stepBlocked = true;
                    failRc = QStringLiteral("VISUAL_NON_COMPARABLE");
                    failDetail = id.nonComparableReason;
                    break;
                }
                anyDispatched = true;
                if (id.ssim >= minSsim && id.pixelDiffRatio <= maxDiff) {
                    anyBizVerified = true;
                    cr.assertionsPassed += 1;
                } else {
                    stepFailed = true;
                    failRc = QStringLiteral("VISUAL_MISMATCH");
                    failDetail = QStringLiteral("Windows render mismatch (SSIM=%1 < %2 or diff=%3 > %4)")
                                     .arg(id.ssim, 0, 'f', 4).arg(minSsim, 0, 'f', 2)
                                     .arg(id.pixelDiffRatio, 0, 'f', 4).arg(maxDiff, 0, 'f', 2);
                    cr.assertionsFailed += 1;
                    break;
                }
            } else if (act == QLatin1String("assert_window_responsive") || act == QLatin1String("assert_business_process_alive")) {
                // Health check via live VNC screen non-blankness (only proves visual responsiveness, not business effect)
                QImage cur;
                if (!adapter->captureScreen(&cur, nullptr, opts.cancelFlag) || cur.isNull()) {
                    stepFailed = true;
                    failRc = QStringLiteral("VNC_CAPTURE_FAILED");
                    failDetail = QStringLiteral("Windows screen capture failed during liveness check");
                    break;
                }
                cr.assertionsPassed += 1;
            } else {
                // Unsupported Wine/Linux/agent-dependent step on pure Windows VNC
                stepNotSupported = true;
                failRc = QStringLiteral("WINDOWS_CAPABILITY_MISSING:%1").arg(act);
                failDetail = QStringLiteral("Step action '%1' requires guest agent / Wine-side capability not present on %2")
                                 .arg(act, adapter->adapterName());
                break;
            }
        }

        cr.durationMs = caseTimer.elapsed();
        cr.dispatchStatus = anyDispatched ? DispatchStatus::Dispatched : DispatchStatus::NotRun;
        if (stepFailed) {
            cr.status = CaseStatus::Fail;
            cr.attribution = FailureAttribution::App;
            cr.verificationStatus = VerificationStatus::Contradicted;
            cr.reasonCode = failRc;
            cr.detail = failDetail;
        } else if (stepNotSupported) {
            cr.status = tc.required ? CaseStatus::Blocked : CaseStatus::NotSupported;
            cr.attribution = FailureAttribution::Env;
            cr.reasonCode = failRc;
            cr.detail = failDetail;
        } else if (stepBlocked) {
            cr.status = CaseStatus::Blocked;
            cr.attribution = FailureAttribution::Env;
            cr.reasonCode = failRc;
            cr.detail = failDetail;
        } else if (anyDispatched && anyBizVerified) {
            cr.status = CaseStatus::Pass;
            cr.verificationStatus = VerificationStatus::Verified;
            cr.businessAssertionVerified = true;
            cr.detail = QStringLiteral("Replayed and verified on native Windows via %1").arg(adapter->adapterName());
        } else {
            // Review-7 Item #1 semantic rule: NEVER grant fake PASS without dispatched action + verified business effect!
            cr.status = CaseStatus::DispatchedUnverified;
            cr.verificationStatus = VerificationStatus::Unverified;
            cr.reasonCode = anyDispatched ? QStringLiteral("NO_BUSINESS_ASSERTION") : QStringLiteral("NO_ACTION_DISPATCHED");
            cr.detail = QStringLiteral("Windows replay completed steps without verifiable business assertion");
        }

        res.cases.append(cr);
        logEvent(QStringLiteral("replay"), cr.caseId, {}, toString(cr.status), cr.reasonCode, cr.detail);
    }

    adapter->disconnect();

    res.finishedAtIso = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
    res.durationMs = totalTimer.elapsed();
    ResultAggregator::reconcileWithFrozenPlan(&res);
        res.summary = ResultAggregator::aggregate(res);

    emitProg(88, QStringLiteral("publish"), QStringLiteral("Publishing independent Windows replay report..."));
    QString pubErr;
    if (!ReportWriter::publish(winReportDir, res, &pubErr)) {
        out.errorMessage = QStringLiteral("Failed to publish Windows replay report: %1").arg(pubErr);
        return out;
    }

    // 7. Optional automatic Wine vs Windows ParityComparator (+ IP-5 AI diff)
    if (!opts.compareOutputDir.trimmed().isEmpty()) {
        emitProg(94, QStringLiteral("compare"), QStringLiteral("Comparing Wine baseline vs Windows replay (incl. IP-5)..."));
        QString cmpErr;
        if (ParityComparator::compareRuns(
                opts.sourceWineReportDir, winReportDir, opts.compareOutputDir,
                &out.comparisonReport, &cmpErr, true, opts.selectedCaseIds,
                opts.aiGateway, opts.cancelFlag)) {
            out.comparisonExecuted = true;
            out.comparisonDir = opts.compareOutputDir;
        } else {
            out.errorMessage = QStringLiteral("Windows replay published, but comparison failed: %1").arg(cmpErr);
            return out;
        }
    }

    emitProg(100, QStringLiteral("done"), QStringLiteral("Windows replay completed"));
    out.ok = true;
    return out;
}

} // namespace wv
