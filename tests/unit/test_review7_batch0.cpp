#include "engine/failure_attributor.h"
#include "engine/run_health_monitor.h"
#include "engine/state_keeper.h"
#include "model/types.h"
#include "parity/parity_comparator.h"
#include "plan/action_registry.h"
#include "regression/regression_pack.h"
#include "report/report_writer.h"
#include "report/result_aggregator.h"
#include "report/run_result_loader.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QtTest/QtTest>

namespace {

// Helper: builds a minimal valid published report archive dir for R1/R2/R5 tests
QString createPublishedRunArchive(const QString &baseDir,
                                  const QString &runId,
                                  const QString &verdict,
                                  const QJsonArray &casesArr,
                                  const QJsonObject &planPhases = QJsonObject(),
                                  bool runAnomaly = false,
                                  const QJsonObject &extraStressRecipe = QJsonObject(),
                                  const QJsonObject &extraStressResult = QJsonObject(),
                                  const QJsonArray &planCases = QJsonArray()) {
    QDir().mkpath(baseDir + QStringLiteral("/replay_bundle"));
    QDir().mkpath(baseDir + QStringLiteral("/assets"));

    QJsonObject planObj{
        {"schema_version", QStringLiteral("0.3")},
        {"app_profile", QStringLiteral("PROFILE_OFFICE")},
        {"template_version", QStringLiteral("1.0")},
        {"lifecycle", QStringLiteral("GUI")},
        {"intensity", QStringLiteral("LOW")},
        {"cases", planCases},
    };
    const QJsonObject telemetryObj{
        {"sample_count", 2},
        {"rss_peak_mb", 128.0},
    };

    QJsonObject resObj{
        {"schema_version", QStringLiteral("0.3")},
        {"run_id", runId},
        {"entry_id", QStringLiteral("excel")},
        {"app_name", QStringLiteral("Microsoft Excel 2024")},
        {"app_version", QStringLiteral("16.0.17928")},
        {"run_status", QStringLiteral("COMPLETED")},
        {"cleanup_status", QStringLiteral("OK")},
        {"verdict", verdict},
        {"trace_enabled", false},
        {"run_anomaly", runAnomaly},
        {"run_anomaly_reason", runAnomaly ? QStringLiteral("CONSECUTIVE_SAME_REASON") : QString()},
        {"manifest", QJsonObject{
            {"deb_package", QStringLiteral("microsoft-office-2024")},
            {"deb_version", QStringLiteral("16.0.17928")},
            {"input_type", QStringLiteral("deb")},
            {"input_path", QStringLiteral("/tmp/microsoft-office-2024.deb")},
            {"input_sha256", QStringLiteral("0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef")},
        }},
        {"plan", planObj},
        {"telemetry", telemetryObj},
        {"cases", casesArr},
        {"defects", QJsonArray{}},
        {"evidence_index", QJsonObject{}},
        {"summary", QJsonObject{
            {"verdict", verdict},
            {"total_unique_defects", 0},
        }},
    };
    if (!planPhases.isEmpty()) {
        resObj.insert(QStringLiteral("plan_phases"), planPhases);
    }

    auto writeJson = [](const QString &path, const QJsonObject &obj) -> bool {
        QFile f(path);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
        f.write(QJsonDocument(obj).toJson(QJsonDocument::Indented));
        f.close();
        return true;
    };

    if (!writeJson(baseDir + QStringLiteral("/result.json"), resObj)) return {};
    {
        QFile mf(baseDir + QStringLiteral("/report.md"));
        if (!mf.open(QIODevice::WriteOnly | QIODevice::Truncate)) return {};
        mf.write("# Mock Report\n");
    }
    {
        QFile ef(baseDir + QStringLiteral("/events.jsonl"));
        if (!ef.open(QIODevice::WriteOnly | QIODevice::Truncate)) return {};
        ef.write("{\"seq\":1,\"stage\":\"parse\",\"status\":\"START\"}\n");
    }
    writeJson(baseDir + QStringLiteral("/replay_bundle/replay_recipe.json"), QJsonObject{
        {"schema_version", QStringLiteral("0.3")},
        {"run_id", runId},
        {"entry_id", QStringLiteral("excel")},
        {"app_profile", QStringLiteral("PROFILE_OFFICE")},
        {"template_version", QStringLiteral("1.0")},
        {"cases", planCases},
    });
    writeJson(baseDir + QStringLiteral("/replay_bundle/payload_locator.json"), QJsonObject{
        {"source_type", QStringLiteral("deb")},
        {"source_path", QStringLiteral("/tmp/microsoft-office-2024.deb")},
        {"source_sha256", QStringLiteral("0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef")},
    });
    writeJson(baseDir + QStringLiteral("/replay_bundle/baseline_metrics.json"), QJsonObject{
        {"run_id", runId},
        {"telemetry", telemetryObj},
    });
    QJsonObject regManifest{
        {"schema_version", QStringLiteral("0.3")},
        {"app_id", QStringLiteral("microsoft-office-2024")},
        {"entry_id", QStringLiteral("excel")},
        {"app_build", QStringLiteral("16.0.17928")},
        {"run_id", runId},
        {"verdict", verdict},
        {"run_status", QStringLiteral("COMPLETED")},
        {"trace_enabled", false},
        {"baseline_status", QStringLiteral("candidate")},
    };
    if (!planPhases.isEmpty()) {
        regManifest.insert(QStringLiteral("static_plan_sha256"), planPhases.value(QLatin1String("static_plan_sha256")).toString());
        regManifest.insert(QStringLiteral("dynamic_plan_sha256"), planPhases.value(QLatin1String("dynamic_plan_sha256")).toString());
    }
    writeJson(baseDir + QStringLiteral("/replay_bundle/regression_manifest.json"), regManifest);

    if (!extraStressRecipe.isEmpty()) {
        writeJson(baseDir + QStringLiteral("/replay_bundle/stress_recipe.json"), extraStressRecipe);
    }
    if (!extraStressResult.isEmpty()) {
        writeJson(baseDir + QStringLiteral("/replay_bundle/stress_result.json"), extraStressResult);
    }

    QJsonObject marker{
        {"schema_version", QStringLiteral("0.3")},
        {"run_id", runId},
        {"verdict", verdict},
        {"complete", true},
        {"files", QJsonArray{
            QStringLiteral("result.json"),
            QStringLiteral("report.md"),
            QStringLiteral("events.jsonl"),
            QStringLiteral("replay_bundle/replay_recipe.json"),
            QStringLiteral("replay_bundle/payload_locator.json"),
            QStringLiteral("replay_bundle/baseline_metrics.json"),
        }},
    };
    writeJson(baseDir + QStringLiteral("/.published"), marker);
    return baseDir;
}

} // namespace

class TestReview7Batch0 : public QObject {
    Q_OBJECT

private slots:
    // 1. A2: Legacy Schema 0.2 replay on real evidence ae6e3c0b computes actual_execution_rate = (PASS+FAIL)/selected dynamically (= 8/179, 4.5%)
    void testA2_Legacy02EvidenceReplayComputesExactActualExecRate() {
        const QString evidenceDir = QStringLiteral(
            "/home/mecry/文档/问题记录/WineVerity-第七轮复核-20261218/evidence/"
            "microsoft-office-2024_16-0-17928_20261218T065957633Z_ae6e3c0b");

        QJsonObject rawObj;
        if (QFileInfo(evidenceDir + QStringLiteral("/result.json")).isFile()) {
            QFile f(evidenceDir + QStringLiteral("/result.json"));
            QVERIFY(f.open(QIODevice::ReadOnly));
            rawObj = QJsonDocument::fromJson(f.readAll()).object();
        } else {
            // Portable synthetic mirror matching exact structure of ae6e3c0b (8 PASS, 6 BLOCKED, 165 SKIP)
            QJsonArray arr;
            for (int i = 0; i < 8; ++i) {
                arr.append(QJsonObject{{"case_id", QStringLiteral("P-%1").arg(i)}, {"status", "PASS"}, {"required", true}, {"source", "FIXED"}, {"assertions_passed", 1}});
            }
            for (int i = 0; i < 6; ++i) {
                arr.append(QJsonObject{{"case_id", QStringLiteral("B-%1").arg(i)}, {"status", "BLOCKED"}, {"required", true}, {"source", "FIXED"}, {"reason_code", "PRECONDITION_NOT_MET"}});
            }
            for (int i = 0; i < 63; ++i) {
                arr.append(QJsonObject{{"case_id", QStringLiteral("S1-%1").arg(i)}, {"status", "SKIP"}, {"required", false}, {"source", "AI_PLANNED"}, {"reason_code", "CLICK_TARGET_NOT_FOUND"}});
            }
            for (int i = 0; i < 62; ++i) {
                arr.append(QJsonObject{{"case_id", QStringLiteral("S2-%1").arg(i)}, {"status", "SKIP"}, {"required", false}, {"source", "AI_PLANNED"}, {"reason_code", "WINDOW_ACTIVATE_FAILED"}});
            }
            for (int i = 0; i < 40; ++i) {
                arr.append(QJsonObject{{"case_id", QStringLiteral("S3-%1").arg(i)}, {"status", "SKIP"}, {"required", false}, {"source", "AI_PLANNED"}, {"reason_code", "DISPLAY_CAPTURE_FAILED"}});
            }
            rawObj = QJsonObject{
                {"schema_version", QStringLiteral("0.2")},
                {"run_id", QStringLiteral("ae6e3c0b_synthetic")},
                {"run_status", QStringLiteral("COMPLETED")},
                {"cleanup_status", QStringLiteral("OK")},
                {"verdict", QStringLiteral("INCOMPLETE")},
                {"cases", arr},
            };
        }

        // Compute ground-truth denominator & numerator dynamically from raw JSON (Review-7 #1: never hardcode 14/179!)
        int rawPass = 0, rawFail = 0, rawSelected = 0;
        for (const QJsonValue &cv : rawObj.value(QLatin1String("cases")).toArray()) {
            const QJsonObject co = cv.toObject();
            const QString st = co.value(QLatin1String("status")).toString();
            const QString rc = co.value(QLatin1String("reason_code")).toString();
            if (st == QLatin1String("N/A")) continue;
            if (st == QLatin1String("SKIP") && rc == QLatin1String("USER_FILTERED")) continue;
            rawSelected += 1;
            if (st == QLatin1String("PASS")) rawPass += 1;
            if (st == QLatin1String("FAIL")) rawFail += 1;
        }
        const int expectedExec = rawPass + rawFail;
        const double expectedPct = (100.0 * static_cast<double>(expectedExec)) / static_cast<double>(rawSelected);
        const QString expectedText = QStringLiteral("%1/%2 (%3%)").arg(expectedExec).arg(rawSelected).arg(expectedPct, 0, 'f', 1);

        wv::RunResult loaded;
        QString err;
        QVERIFY2(wv::RunResultLoader::loadFromJson(rawObj, &loaded, &err), qPrintable(err));
        QVERIFY(loaded.isLegacyReport);
        QCOMPARE(loaded.legacySchemaVersion, QStringLiteral("0.2"));
        QCOMPARE(loaded.summary.selectedCount, rawSelected);
        QCOMPARE(loaded.summary.actualExecutionCount, expectedExec);
        QCOMPARE(loaded.summary.actualExecutionRateText, expectedText);
        // For real ae6e3c0b: 8/179 (4.5%), strictly < 50% -> INCOMPLETE_LOW_COVERAGE!
        QCOMPARE(wv::toString(loaded.summary.verdict), QStringLiteral("INCOMPLETE_LOW_COVERAGE"));
        QVERIFY(!loaded.summary.topBlockReasons.isEmpty());
        QVERIFY(loaded.summary.topBlockReasons.size() <= 3);

        // Report Markdown header MUST put actual execution rate prominently ahead of exec pass rate
        const QString md = wv::ReportWriter::renderMarkdown(loaded);
        QVERIFY2(md.contains(expectedText), qPrintable(md.left(1200)));
        QVERIFY(md.contains(QStringLiteral("INCOMPLETE_LOW_COVERAGE")));
        QVERIFY(md.contains(QStringLiteral("0.2")));
    }

    // 2. A2: Three-tier denominator (planned -> applicable -> selected), CANCELLED stays in selected,
    //    PASS verdict requires ALL selected cases to PASS even when user filtered some cases out (#2).
    void testA2_ThreeTierDenominatorAndCancelledInSelected() {
        // Case A: 10 planned: 1 N/A, 2 user-filtered SKIP (USER_FILTERED), 7 verified PASS ->
        // planned=10, applicable=9, selected=7, userExcluded=2, actualExec=7/7 (100.0%), verdict=PASS!
        {
            wv::RunResult run;
            run.runId = QStringLiteral("tier3-pass");
            run.runStatus = wv::RunStatus::Completed;
            run.cleanupStatus = wv::CleanupStatus::Ok;
            for (int i = 1; i <= 7; ++i) {
                wv::CaseResult cr;
                cr.caseId = QStringLiteral("TC-%1").arg(i);
                cr.status = wv::CaseStatus::Pass;
                cr.dispatchStatus = wv::DispatchStatus::Dispatched;
                cr.verificationStatus = wv::VerificationStatus::Verified;
                cr.assertionsPassed = 1;
                cr.durationMs = 120;
                cr.evidencePaths = QStringList{QStringLiteral("assets/ev_%1.png").arg(i)};
                run.cases.append(cr);
            }
            for (int i = 8; i <= 9; ++i) {
                wv::CaseResult cr;
                cr.caseId = QStringLiteral("TC-%1").arg(i);
                cr.status = wv::CaseStatus::Skip;
                cr.userExcluded = true;
                cr.reasonCode = QStringLiteral("USER_FILTERED");
                run.cases.append(cr);
            }
            wv::CaseResult na;
            na.caseId = QStringLiteral("TC-10");
            na.status = wv::CaseStatus::NotApplicable;
            na.reasonCode = QStringLiteral("PLATFORM_NOT_APPLICABLE");
            run.cases.append(na);

            const wv::AggregatedSummary sum = wv::ResultAggregator::aggregate(run);
            QCOMPARE(sum.plannedCount, 10);
            QCOMPARE(sum.applicableCount, 9);
            QCOMPARE(sum.userExcludedCount, 2);
            QCOMPARE(sum.selectedCount, 7);
            QCOMPARE(sum.actualExecutionCount, 7);
            QCOMPARE(sum.actualExecutionRateText, QStringLiteral("7/7 (100.0%)"));
            QCOMPARE(sum.effectiveVerificationCount, 7);
            QCOMPARE(sum.effectiveVerificationRateText, QStringLiteral("7/7 (100.0%)"));
            QCOMPARE(wv::toString(sum.verdict), QStringLiteral("PASS"));
        }

        // Case B: CANCELLED MUST remain inside `selected` (never removed as userExcluded!)
        {
            wv::RunResult run;
            run.runId = QStringLiteral("tier3-cancel");
            run.runStatus = wv::RunStatus::Cancelled;
            run.cleanupStatus = wv::CleanupStatus::Ok;
            for (int i = 1; i <= 4; ++i) {
                wv::CaseResult cr;
                cr.caseId = QStringLiteral("TC-%1").arg(i);
                cr.status = wv::CaseStatus::Pass;
                cr.dispatchStatus = wv::DispatchStatus::Dispatched;
                cr.verificationStatus = wv::VerificationStatus::Verified;
                cr.assertionsPassed = 1;
                cr.durationMs = 100;
                cr.evidencePaths = QStringList{QStringLiteral("assets/ev_%1.png").arg(i)};
                run.cases.append(cr);
            }
            for (int i = 5; i <= 10; ++i) {
                wv::CaseResult cr;
                cr.caseId = QStringLiteral("TC-%1").arg(i);
                cr.status = wv::CaseStatus::Skip;
                cr.reasonCode = QStringLiteral("CANCELLED");
                run.cases.append(cr);
            }
            const wv::AggregatedSummary sum = wv::ResultAggregator::aggregate(run);
            QCOMPARE(sum.plannedCount, 10);
            QCOMPARE(sum.applicableCount, 10);
            QCOMPARE(sum.userExcludedCount, 0);
            QCOMPARE(sum.selectedCount, 10);
            QCOMPARE(sum.actualExecutionCount, 4);
            QCOMPARE(sum.actualExecutionRateText, QStringLiteral("4/10 (40.0%)"));
            QCOMPARE(wv::toString(sum.verdict), QStringLiteral("INCOMPLETE"));
        }
    }

    // 3. A2: 7 statuses, dispatch vs verification separation, 50ms no-evidence guard, by_source 3-way split, ENV_BLOCKED 0 app defects
    void testA2_SevenStates50msGuardSourceSplitAndEnvBlocked() {
        // 3a. Semantic anti-no-action-PASS guard (replaces 50ms threshold): unverified PASS demoted regardless of duration!
        wv::CaseResult fastFakePass;
        fastFakePass.caseId = QStringLiteral("TC-FAST-01");
        fastFakePass.status = wv::CaseStatus::Pass;
        fastFakePass.dispatchStatus = wv::DispatchStatus::Dispatched;
        fastFakePass.verificationStatus = wv::VerificationStatus::Unverified;
        fastFakePass.durationMs = 12;
        fastFakePass.assertionsPassed = 1;
        QVERIFY(wv::ResultAggregator::applyFastPassNoEvidenceGuard(&fastFakePass, true));
        QCOMPARE(wv::toString(fastFakePass.status), QStringLiteral("DISPATCHED_UNVERIFIED"));
        QCOMPARE(fastFakePass.reasonCode, QStringLiteral("NO_BUSINESS_ASSERTION"));

        // 3b. DISPATCHED_UNVERIFIED is NOT counted in PASS or actualExecutionCount; by_source splits FIXED/AI_PLANNED/DYNAMIC
        wv::RunResult run;
        run.runId = QStringLiteral("seven-states");
        run.runStatus = wv::RunStatus::Completed;
        run.cleanupStatus = wv::CleanupStatus::Ok;

        wv::CaseResult cFixedPass;
        cFixedPass.caseId = QStringLiteral("BASE-01");
        cFixedPass.source = wv::CaseSource::Fixed;
        cFixedPass.status = wv::CaseStatus::Pass;
        cFixedPass.dispatchStatus = wv::DispatchStatus::Dispatched;
        cFixedPass.verificationStatus = wv::VerificationStatus::Verified;
        cFixedPass.durationMs = 200;
        cFixedPass.assertionsPassed = 1;
        cFixedPass.evidencePaths = QStringList{QStringLiteral("assets/base01.png")};
        run.cases.append(cFixedPass);

        wv::CaseResult cFixedPass2 = cFixedPass;
        cFixedPass2.caseId = QStringLiteral("BASE-02");
        run.cases.append(cFixedPass2);

        wv::CaseResult cUnver;
        cUnver.caseId = QStringLiteral("TC-AI-001");
        cUnver.source = wv::CaseSource::AiPlanned;
        cUnver.required = false;
        cUnver.status = wv::CaseStatus::DispatchedUnverified;
        cUnver.dispatchStatus = wv::DispatchStatus::Dispatched;
        cUnver.verificationStatus = wv::VerificationStatus::Unverified;
        cUnver.reasonCode = QStringLiteral("NO_BUSINESS_ASSERTION");
        cUnver.durationMs = 110;
        run.cases.append(cUnver);

        wv::CaseResult cNotSup;
        cNotSup.caseId = QStringLiteral("TC-AI-002");
        cNotSup.source = wv::CaseSource::AiPlanned;
        cNotSup.required = false;
        cNotSup.status = wv::CaseStatus::NotSupported;
        cNotSup.reasonCode = QStringLiteral("CAPABILITY_MISSING");
        run.cases.append(cNotSup);

        wv::CaseResult cDynPass = cFixedPass;
        cDynPass.caseId = QStringLiteral("TC-DYN-001");
        cDynPass.source = wv::CaseSource::AiRuntimeExpanded;
        cDynPass.required = false;
        run.cases.append(cDynPass);

        const wv::AggregatedSummary sum = wv::ResultAggregator::aggregate(run);
        QCOMPARE(sum.selectedCount, 5);
        QCOMPARE(sum.actualExecutionCount, 3); // 2 FIXED PASS + 1 DYNAMIC PASS (NOT DISPATCHED_UNVERIFIED!)
        QCOMPARE(sum.effectiveVerificationCount, 3);
        QCOMPARE(sum.fixedTotal.pass, 2);
        QCOMPARE(sum.aiPlannedTotal.dispatchedUnverified, 1);
        QCOMPARE(sum.aiPlannedTotal.notSupported, 1);
        QCOMPARE(sum.dynamicTotal.pass, 1);
        QCOMPARE(wv::toString(sum.verdict), QStringLiteral("CONDITIONAL_PASS"));

        const QJsonObject sj = sum.toJson();
        QVERIFY(sj.contains(QLatin1String("by_source")));
        const QJsonObject bs = sj.value(QLatin1String("by_source")).toObject();
        QCOMPARE(bs.value(QLatin1String("FIXED")).toObject().value(QLatin1String("pass")).toInt(), 2);
        QCOMPARE(bs.value(QLatin1String("AI_PLANNED")).toObject().value(QLatin1String("not_supported")).toInt(), 1);
        QCOMPARE(bs.value(QLatin1String("AI_PLANNED")).toObject().value(QLatin1String("dispatched_unverified")).toInt(), 1);
        QCOMPARE(bs.value(QLatin1String("DYNAMIC")).toObject().value(QLatin1String("pass")).toInt(), 1);

        // 3c. Fatal ENV_BLOCKED produces Verdict::EnvBlocked and 0 APP defects
        wv::RunResult envRun;
        envRun.runId = QStringLiteral("env-blocked-xattr");
        envRun.runStatus = wv::RunStatus::Completed;
        envRun.cleanupStatus = wv::CleanupStatus::Ok;
        envRun.fatalEnvBlocked = true;
        envRun.fatalEnvReason = QStringLiteral("WINE_REPARSE_XATTR_MISSING");
        wv::CaseResult eb;
        eb.caseId = QStringLiteral("BASE-02");
        eb.status = wv::CaseStatus::EnvBlocked;
        eb.attribution = wv::FailureAttribution::Env;
        eb.reasonCode = QStringLiteral("WINE_REPARSE_XATTR_MISSING");
        envRun.cases.append(eb);
        const wv::AggregatedSummary envSum = wv::ResultAggregator::aggregate(envRun);
        QCOMPARE(wv::toString(envSum.verdict), QStringLiteral("ENV_BLOCKED"));
        QCOMPARE(envSum.totalUniqueDefects, 0);
        QCOMPARE(envSum.defectsByAttribution.value(wv::FailureAttribution::App, 0), 0);
    }

    // 4. A5: Four-class attribution & session-loss destructive scope (#6: data edits are NOT destructive!)
    void testA5_FourClassAttributionAndDestructiveScope() {
        // PACKAGE attribution (ExeHarbor missing user.WINEREPARSE xattr) + ENV attribution (Xvfb unavailable)
        const auto dPkg = wv::FailureAttributor::classifyFailure(
            QStringLiteral("PROCESS_EXITED_BEFORE_READY"),
            QStringLiteral("Application exited with code 53"),
            QStringLiteral("WINE_REPARSE_XATTR_MISSING: AppVIsvSubsystems32.dll failed to load"));
        QCOMPARE(wv::toString(dPkg.attribution), QStringLiteral("PACKAGE"));
        QVERIFY(!dPkg.countAsAppDefect);
        QVERIFY(dPkg.isFatalEnvBlock);
        QVERIFY(!dPkg.fixSuggestion.isEmpty());

        const auto dEnv = wv::FailureAttributor::classifyFailure(
            QStringLiteral("XVFB_UNAVAILABLE"),
            QStringLiteral("Xvfb failed to start display :99"));
        QCOMPARE(wv::toString(dEnv.attribution), QStringLiteral("ENV"));
        QVERIFY(!dEnv.countAsAppDefect);
        QVERIFY(dEnv.isFatalEnvBlock);

        // APP attribution
        const auto dApp = wv::FailureAttributor::classifyFailure(
            QStringLiteral("ASSERTION_FAILED"),
            QStringLiteral("Saved document does not contain unique Chinese token"));
        QCOMPARE(wv::toString(dApp.attribution), QStringLiteral("APP"));
        QVERIFY(dApp.countAsAppDefect);

        // FRAMEWORK attribution
        const auto dFw = wv::FailureAttributor::classifyFailure(
            QStringLiteral("CONTROL_PROBE_CRASHED"),
            QStringLiteral("wv-win32-probe.exe timed out internally"));
        QCOMPARE(wv::toString(dFw.attribution), QStringLiteral("FRAMEWORK"));
        QVERIFY(!dFw.countAsAppDefect);

        // TEST_DESIGN attribution (session lost right after Alt+F4)
        const auto dTd = wv::FailureAttributor::classifyFailure(
            QStringLiteral("APP_SESSION_LOST"),
            QStringLiteral("Main window closed after Alt+F4"),
            QString(), true, 300);
        QCOMPARE(wv::toString(dTd.attribution), QStringLiteral("TEST_DESIGN"));
        QVERIFY(!dTd.countAsAppDefect);

        // Review-7 #6: Session-ending actions ARE destructive; data edits are NOT destructive!
        QVERIFY(wv::FailureAttributor::isSessionDestructiveAction(
            QStringLiteral("hotkey"), QJsonObject{{"keys", QJsonArray{"Alt", "F4"}}}));
        QVERIFY(wv::FailureAttributor::isSessionDestructiveAction(
            QStringLiteral("hotkey"), QJsonObject{{"keys", QJsonArray{"Ctrl", "Q"}}}));
        QVERIFY(wv::FailureAttributor::isSessionDestructiveAction(
            QStringLiteral("request_graceful_exit"), QJsonObject{}));
        QVERIFY(wv::FailureAttributor::isSessionDestructiveLabel(QStringLiteral("关闭窗口")));
        QVERIFY(wv::FailureAttributor::isSessionDestructiveLabel(QStringLiteral("退出")));
        QVERIFY(wv::FailureAttributor::isSessionDestructiveLabel(QStringLiteral("注销")));
        QVERIFY(wv::FailureAttributor::isSessionDestructiveLabel(QStringLiteral("切换账户")));
        QVERIFY(wv::FailureAttributor::isSessionDestructiveLabel(QStringLiteral("Sign out")));

        // Data operations MUST return FALSE!
        QVERIFY(!wv::FailureAttributor::isSessionDestructiveLabel(QStringLiteral("删除行")));
        QVERIFY(!wv::FailureAttributor::isSessionDestructiveLabel(QStringLiteral("删除列")));
        QVERIFY(!wv::FailureAttributor::isSessionDestructiveLabel(QStringLiteral("删除批注")));
        QVERIFY(!wv::FailureAttributor::isSessionDestructiveLabel(QStringLiteral("删除工作表行")));
        QVERIFY(!wv::FailureAttributor::isSessionDestructiveLabel(QStringLiteral("清除格式")));
        QVERIFY(!wv::FailureAttributor::isSessionDestructiveAction(
            QStringLiteral("click"), QJsonObject{{"target_name", QStringLiteral("删除批注")}}));
    }

    // 5. A5: Circuit breaker triggers on 5 consecutive same reason or >=80% fast-fail storm,
    //    AND MUST EXCLUDE upstream dependency cascades (1 upstream fail -> 10 blocks != trip), NOT_SUPPORTED, SKIP/CANCELLED (#5)!
    void testA5_CircuitBreakerTriggersAndExcludesDependencyCascade() {
        // 5a. Mandatory #5 test: 1 upstream FAIL + 10 UPSTREAM_FAILED / dependency PRECONDITION_NOT_MET + NOT_SUPPORTED + SKIP/CANCELLED -> NEVER trips!
        {
            wv::RunHealthMonitor mon;
            qint64 t = 1000;
            wv::CaseResult upstreamFail;
            upstreamFail.caseId = QStringLiteral("TC-OFF-001");
            upstreamFail.status = wv::CaseStatus::Fail;
            upstreamFail.reasonCode = QStringLiteral("DOCUMENT_SAVE_FAILED");
            upstreamFail.durationMs = 5000;
            QVERIFY(!mon.recordCaseOutcome(upstreamFail, t).circuitOpen);

            for (int i = 1; i <= 10; ++i) {
                t += 10;
                wv::CaseResult depBlock;
                depBlock.caseId = QStringLiteral("TC-DEP-%1").arg(i);
                depBlock.status = wv::CaseStatus::Blocked;
                depBlock.reasonCode = (i <= 7) ? QStringLiteral("UPSTREAM_FAILED") : QStringLiteral("PRECONDITION_NOT_MET");
                depBlock.detail = QStringLiteral("Blocked because dependency TC-OFF-001 / NEW_DOC_OPENED did not pass");
                depBlock.durationMs = 2;
                const auto hc = mon.recordCaseOutcome(depBlock, t, true);
                QVERIFY2(!hc.circuitOpen, "Upstream dependency cascade MUST NOT trip circuit breaker!");
            }
            for (int i = 1; i <= 8; ++i) {
                t += 5;
                wv::CaseResult ns;
                ns.caseId = QStringLiteral("TC-NS-%1").arg(i);
                ns.status = wv::CaseStatus::NotSupported;
                ns.reasonCode = QStringLiteral("CAPABILITY_MISSING");
                ns.durationMs = 0;
                QVERIFY(!mon.recordCaseOutcome(ns, t).circuitOpen);
            }
            for (int i = 1; i <= 8; ++i) {
                t += 5;
                wv::CaseResult sk;
                sk.caseId = QStringLiteral("TC-SK-%1").arg(i);
                sk.status = wv::CaseStatus::Skip;
                sk.reasonCode = (i <= 4) ? QStringLiteral("USER_FILTERED") : QStringLiteral("CANCELLED");
                sk.durationMs = 0;
                QVERIFY(!mon.recordCaseOutcome(sk, t).circuitOpen);
            }
            QVERIFY(!mon.isCircuitOpen());
        }

        // 5b. 5 consecutive real runtime same-reason failures MUST trip CONSECUTIVE_SAME_REASON
        {
            wv::RunHealthMonitor mon;
            wv::HealthCheckResult last;
            for (int i = 1; i <= 5; ++i) {
                wv::CaseResult cr;
                cr.caseId = QStringLiteral("TC-ACT-%1").arg(i);
                cr.status = wv::CaseStatus::Blocked;
                cr.reasonCode = QStringLiteral("WINDOW_ACTIVATE_FAILED");
                cr.durationMs = 120;
                last = mon.recordCaseOutcome(cr, 1000 + i * 200);
            }
            QVERIFY(last.circuitOpen);
            QCOMPARE(last.triggerCode, QStringLiteral("CONSECUTIVE_SAME_REASON"));
            QCOMPARE(last.consecutiveCount, 5);
        }

        // 5c. >= 80% <50ms failures across >= 6 real samples in 60s (even with varying reason codes) MUST trip FAST_FAIL_STORM
        {
            wv::RunHealthMonitor mon;
            const QStringList rcs = {
                QStringLiteral("WINDOW_ACTIVATE_FAILED"),
                QStringLiteral("DISPLAY_CAPTURE_FAILED"),
                QStringLiteral("CLICK_TARGET_NOT_FOUND"),
                QStringLiteral("WINDOW_ACTIVATE_FAILED"),
                QStringLiteral("DISPLAY_CAPTURE_FAILED"),
                QStringLiteral("CLICK_TARGET_NOT_FOUND"),
            };
            wv::HealthCheckResult last;
            for (int i = 0; i < rcs.size(); ++i) {
                wv::CaseResult cr;
                cr.caseId = QStringLiteral("TC-FF-%1").arg(i);
                cr.status = wv::CaseStatus::Blocked;
                cr.reasonCode = rcs[i];
                cr.durationMs = 10;
                last = mon.recordCaseOutcome(cr, 5000 + i * 50);
            }
            QVERIFY(last.circuitOpen);
            QCOMPARE(last.triggerCode, QStringLiteral("FAST_FAIL_STORM"));
            QVERIFY(last.fastFailRatioObserved >= 0.80);
        }
    }

    // 6. A1: State detection + Dialog non-masking principle (#4)
    void testA1_StateDetectionAndDialogNonMasking() {
        wv::StateSignatures sigs;
        sigs.minMainWidth = 800;
        sigs.minMainHeight = 500;

        // Splash detection (400x248 "正在打开 - Excel")
        wv::WindowInfo splashWin;
        splashWin.windowId = 0x101;
        splashWin.title = QStringLiteral("正在打开 - Excel");
        splashWin.geometry = QRect(440, 276, 400, 248);
        const auto sSplash = wv::StateKeeper::detectState({splashWin}, 0x101, 0x101, true, true, {}, sigs);
        QCOMPARE(wv::toString(sSplash.state), QStringLiteral("SPLASH"));

        // Start screen detection (1280x800 "Excel" with "空白工作簿" card)
        wv::WindowInfo startWin;
        startWin.windowId = 0x102;
        startWin.title = QStringLiteral("Excel");
        startWin.geometry = QRect(0, 0, 1280, 800);
        const auto sStart = wv::StateKeeper::detectState({startWin}, 0x102, 0x102, true, true,
                                                         {QStringLiteral("下午好"), QStringLiteral("空白工作簿")}, sigs);
        QCOMPARE(wv::toString(sStart.state), QStringLiteral("START_SCREEN"));

        // Document detection (1280x800 "工作簿1 - Excel")
        wv::WindowInfo docWin = startWin;
        docWin.title = QStringLiteral("工作簿1 - Excel");
        const auto sDoc = wv::StateKeeper::detectState({docWin}, 0x102, 0x102, true, true,
                                                       {QStringLiteral("开始"), QStringLiteral("插入")}, sigs);
        QCOMPARE(wv::toString(sDoc.state), QStringLiteral("DOCUMENT"));

        // Backstage detection ("另存为" + "其他位置")
        const auto sBack = wv::StateKeeper::detectState({docWin}, 0x102, 0x102, true, true,
                                                        {QStringLiteral("另存为"), QStringLiteral("其他位置")}, sigs);
        QCOMPARE(wv::toString(sBack.state), QStringLiteral("BACKSTAGE"));

        // Mandatory #4: Unexpected error dialog MUST be recorded (title/text/class/screenshot) & attributed APP, NEVER auto-dismissed silently!
        wv::WindowInfo crashDlg;
        crashDlg.windowId = 0x201;
        crashDlg.title = QStringLiteral("程序错误");
        crashDlg.wmClass = QStringLiteral("winedbg.exe");
        crashDlg.geometry = QRect(300, 250, 420, 180);
        const auto obsUnexpected = wv::StateKeeper::inspectDialogNonMasking(
            crashDlg,
            QStringLiteral("程序 EXCEL.EXE 遇到严重问题，需要关闭。"),
            QStringLiteral("assets/screenshots/dialog_unexpected_0x201.png"),
            QStringLiteral("click"), 400, sigs);
        QVERIFY(obsUnexpected.present);
        QCOMPARE(obsUnexpected.title, crashDlg.title);
        QCOMPARE(obsUnexpected.wmClass, crashDlg.wmClass);
        QVERIFY(!obsUnexpected.screenshotRelPath.isEmpty());
        QVERIFY(!obsUnexpected.expectedFromTestAction);
        QVERIFY(!obsUnexpected.safeToAutoDismiss);
        QCOMPARE(wv::toString(obsUnexpected.attribution), QStringLiteral("APP"));

        // Expected test-triggered dialog ("保存更改？" right after save/close action) -> recorded AND safeToAutoDismiss=true
        wv::WindowInfo saveDlg;
        saveDlg.windowId = 0x202;
        saveDlg.title = QStringLiteral("Microsoft Excel - 保存更改？");
        saveDlg.wmClass = QStringLiteral("#32770");
        saveDlg.geometry = QRect(340, 280, 360, 160);
        const auto obsExpected = wv::StateKeeper::inspectDialogNonMasking(
            saveDlg,
            QStringLiteral("是否保存对“工作簿1”的更改？"),
            QStringLiteral("assets/screenshots/dialog_expected_0x202.png"),
            QStringLiteral("hotkey:Ctrl+S"), 500, sigs);
        QVERIFY(obsExpected.present);
        QVERIFY(!obsExpected.screenshotRelPath.isEmpty());
        QVERIFY(obsExpected.expectedFromTestAction);
        QVERIFY(obsExpected.safeToAutoDismiss);
        QCOMPARE(wv::toString(obsExpected.attribution), QStringLiteral("NONE"));
    }

    // 7. A1: AppSessionGuard anti-masking crash vs test-caused session loss & relaunch budget
    void testA1_AppSessionGuardAntiMaskingCrashVsTestAction() {
        // 7a. Spontaneous app crash (exitCode=-11 / page fault after harmless click) -> MUST record APP crash defect BEFORE relaunch!
        const auto crashDec = wv::StateKeeper::evaluateSessionHealth(
            false, false, false,
            QStringLiteral("TC-OFF-001"), QStringLiteral("s3"),
            QStringLiteral("save_document_to_task_dir"), QJsonObject{},
            400, 139, QStringLiteral("wine: Unhandled page fault on read access"),
            0, 2);
        QVERIFY(!crashDec.healthy);
        QVERIFY(crashDec.recordAppCrashDefect);
        QCOMPARE(wv::toString(crashDec.attribution), QStringLiteral("APP"));
        QVERIFY(crashDec.shouldRelaunch); // Office budget = 2 -> relaunch allowed AFTER recording APP defect!

        // 7b. Traceable session-destructive action (Alt+F4 300ms ago) -> TEST_DESIGN, NOT app crash defect!
        const auto testDec = wv::StateKeeper::evaluateSessionHealth(
            false, false, false,
            QStringLiteral("TC-LIFE-012"), QStringLiteral("s1"),
            QStringLiteral("hotkey"), QJsonObject{{"keys", QJsonArray{"Alt", "F4"}}},
            300, 0, QString(),
            1, 1); // budget exhausted
        QVERIFY(!testDec.healthy);
        QVERIFY(!testDec.recordAppCrashDefect);
        QCOMPARE(wv::toString(testDec.attribution), QStringLiteral("TEST_DESIGN"));
        QCOMPARE(testDec.rootCauseCase, QStringLiteral("TC-LIFE-012"));
        QCOMPARE(testDec.rootCauseStep, QStringLiteral("s1"));
        QCOMPARE(testDec.reasonCode, QStringLiteral("APP_SESSION_LOST"));
        QVERIFY(!testDec.shouldRelaunch);
    }

    // 8. R1 & R2 (#7): Reject DISPATCHED_UNVERIFIED / ENV_BLOCKED / INCOMPLETE_LOW_COVERAGE / run_anomaly;
    //    Partial-scope baseline allowed ONLY with acceptPartialScope=true, and ParityComparator restricts MATCH_PASS to approved scope!
    void testR1R2_StrictRejectionsAndPartialScopeBaseline() {
        QTemporaryDir td;
        QVERIFY(td.isValid());
        const QString repo = td.filePath(QStringLiteral("repo"));

        // 8a. Reject DISPATCHED_UNVERIFIED even if verdict was tampered to PASS
        {
            const QString dir = createPublishedRunArchive(
                td.filePath(QStringLiteral("run_unver")), QStringLiteral("r_unver"), QStringLiteral("PASS"),
                QJsonArray{
                    QJsonObject{{"case_id", "BASE-01"}, {"status", "PASS"}},
                    QJsonObject{{"case_id", "TC-01"}, {"status", "DISPATCHED_UNVERIFIED"}, {"reason_code", "NO_BUSINESS_ASSERTION"}},
                });
            QString err;
            wv::BaselineApprovalOptions opt;
            opt.acceptPartialScope = true; // Even with partial scope, DISPATCHED_UNVERIFIED MUST BE REJECTED!
            QVERIFY(!wv::RegressionPack::approveBaseline(repo, dir, QStringLiteral("note"), &err, opt));
            QVERIFY2(err.contains(QStringLiteral("DISPATCHED_UNVERIFIED")), qPrintable(err));
        }

        // 8b. Reject ENV_BLOCKED, INCOMPLETE_LOW_COVERAGE, and run_anomaly=true
        for (const QString &badVerdict : {QStringLiteral("ENV_BLOCKED"), QStringLiteral("INCOMPLETE_LOW_COVERAGE")}) {
            const QString dir = createPublishedRunArchive(
                td.filePath(QStringLiteral("run_") + badVerdict), QStringLiteral("r_") + badVerdict, badVerdict,
                QJsonArray{QJsonObject{{"case_id", "BASE-01"}, {"status", "PASS"}}});
            QString err;
            wv::BaselineApprovalOptions opt;
            opt.acceptPartialScope = true;
            QVERIFY(!wv::RegressionPack::approveBaseline(repo, dir, QStringLiteral("note"), &err, opt));
        }
        {
            const QString dir = createPublishedRunArchive(
                td.filePath(QStringLiteral("run_anom")), QStringLiteral("r_anom"), QStringLiteral("PASS"),
                QJsonArray{QJsonObject{{"case_id", "BASE-01"}, {"status", "PASS"}}},
                QJsonObject(), true /* runAnomaly */);
            QString err;
            wv::BaselineApprovalOptions opt;
            opt.acceptPartialScope = true;
            QVERIFY(!wv::RegressionPack::approveBaseline(repo, dir, QStringLiteral("note"), &err, opt));
            QVERIFY2(err.contains(QStringLiteral("run_anomaly"), Qt::CaseInsensitive), qPrintable(err));
        }

        // 8c. Partial-scope baseline with NOT_SUPPORTED:
        //     - REJECTED by default (acceptPartialScope=false)
        //     - APPROVED when acceptPartialScope=true, recording approved_scope_case_ids & excluded_not_supported_cases
        const QString partialDir = createPublishedRunArchive(
            td.filePath(QStringLiteral("run_partial")), QStringLiteral("r_partial"), QStringLiteral("CONDITIONAL_PASS"),
            QJsonArray{
                QJsonObject{{"case_id", "BASE-01"}, {"status", "PASS"}, {"severity", "P0"}, {"source", "FIXED"}},
                QJsonObject{{"case_id", "TC-OFF-001"}, {"status", "PASS"}, {"severity", "P0"}, {"source", "FIXED"}},
                QJsonObject{{"case_id", "TC-AI-CLICK-1"}, {"status", "NOT_SUPPORTED"}, {"severity", "P2"}, {"source", "AI_PLANNED"}, {"reason_code", "CAPABILITY_MISSING"}},
            });
        QString err;
        QVERIFY2(!wv::RegressionPack::approveBaseline(repo, partialDir, QStringLiteral("default"), &err),
                 "Without acceptPartialScope, NOT_SUPPORTED run MUST be rejected!");

        wv::BaselineApprovalOptions partialOpt;
        partialOpt.acceptPartialScope = true;
        QVERIFY2(wv::RegressionPack::approveBaseline(repo, partialDir, QStringLiteral("deepseek partial"), &err, partialOpt),
                 qPrintable(err));

        // Verify approved_baseline.json recorded baseline_scope, approved_scope_case_ids, excluded_not_supported_cases
        const QString ptrPath = repo + QStringLiteral("/microsoft-office-2024/excel/16.0.17928/approved_baseline.json");
        QFile pf(ptrPath);
        QVERIFY(pf.open(QIODevice::ReadOnly));
        const QJsonObject ptr = QJsonDocument::fromJson(pf.readAll()).object();
        QCOMPARE(ptr.value(QLatin1String("baseline_scope")).toString(), QStringLiteral("partial_scope"));
        QCOMPARE(ptr.value(QLatin1String("approved_scope_case_ids")).toArray().size(), 2);
        QCOMPARE(ptr.value(QLatin1String("excluded_not_supported_cases")).toArray().size(), 1);

        // 8d. R2 ParityComparator against partial-scope baseline:
        //     - Targeting in-scope case TC-OFF-001 (both PASS) -> MATCH_PASS & gate PASS
        //     - Targeting out-of-scope case TC-AI-CLICK-1 -> listed in outOfApprovedScopeCaseIds & gate BLOCKED!
        const QString runBDir = createPublishedRunArchive(
            td.filePath(QStringLiteral("run_b")), QStringLiteral("r_b"), QStringLiteral("CONDITIONAL_PASS"),
            QJsonArray{
                QJsonObject{{"case_id", "BASE-01"}, {"status", "PASS"}, {"severity", "P0"}, {"source", "FIXED"}},
                QJsonObject{{"case_id", "TC-OFF-001"}, {"status", "PASS"}, {"severity", "P0"}, {"source", "FIXED"}},
                QJsonObject{{"case_id", "TC-AI-CLICK-1"}, {"status", "PASS"}, {"severity", "P2"}, {"source", "AI_PLANNED"}},
            });
        wv::ComparisonReport repInScope;
        QVERIFY2(wv::ParityComparator::compareRuns(partialDir, runBDir, QString(), &repInScope, &err, false,
                                                   {QStringLiteral("TC-OFF-001")}), qPrintable(err));
        QVERIFY(repInScope.regressionGatePassed);

        wv::ComparisonReport repOutScope;
        QVERIFY2(wv::ParityComparator::compareRuns(partialDir, runBDir, QString(), &repOutScope, &err, false,
                                                   {QStringLiteral("TC-AI-CLICK-1")}), qPrintable(err));
        QVERIFY(!repOutScope.regressionGatePassed);
        QVERIFY(repOutScope.outOfApprovedScopeCaseIds.contains(QStringLiteral("TC-AI-CLICK-1")));
    }

    // 9. R1 & R5 (#9): Dual-plan SHA-256 (static_plan_sha256 + dynamic_plan_sha256) & source_run_id verification
    void testR1R5_DualPlanSha256AndSourceRunIdVerification() {
        QTemporaryDir td;
        QVERIFY(td.isValid());
        const QString profilesDir = QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles");
        const wv::ActionRegistry reg = wv::ActionRegistry::loadForProfilesDir(profilesDir);
        QVERIFY(reg.isLoaded());

        const QString staticSha = QStringLiteral("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");
        const QString dynamicSha = QStringLiteral("bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb");
        const QString tamperedSha = QStringLiteral("cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc");

        // Build a valid audited recipe with dual plan hashes
        wv::StressRecipe rec;
        rec.schemaVersion = QStringLiteral("0.3");
        rec.recipeId = QStringLiteral("rec_dual_1");
        rec.appId = QStringLiteral("microsoft-office-2024");
        rec.entryId = QStringLiteral("excel");
        rec.appBuild = QStringLiteral("16.0.17928");
        rec.appProfile = QStringLiteral("PROFILE_OFFICE");
        rec.sourceRunId = QStringLiteral("run_dual_ok");
        rec.staticPlanSha256 = staticSha;
        rec.dynamicPlanSha256 = dynamicSha;
        rec.auditStatus = QStringLiteral("approved_fixed_recipe");
        rec.allowOfflineReplay = true;
        wv::StressRecipeStep st;
        st.caseId = QStringLiteral("TC-OFF-005");
        st.stepId = QStringLiteral("s1");
        st.action = QStringLiteral("stress_hotkey_burst");
        st.hotkeyCombos = {{QStringLiteral("Ctrl"), QStringLiteral("B")}};
        st.rateHz = 10;
        st.durationMs = 1000;
        st.plannedCount = 10;
        st.minRequiredCount = 5;
        wv::StepSpec post;
        post.id = QStringLiteral("s2");
        post.action = QStringLiteral("assert_window_responsive");
        post.params = QJsonObject{{"id", "s2"}, {"action", "assert_window_responsive"}};
        st.postStressSteps.append(post);
        rec.steps.append(st);
        rec.recipeSha256 = rec.computeCanonicalSha256();

        const QString recPath = td.filePath(QStringLiteral("dual_recipe.json"));
        {
            QFile rf(recPath);
            QVERIFY(rf.open(QIODevice::WriteOnly | QIODevice::Truncate));
            rf.write(QJsonDocument(rec.toJson(true)).toJson(QJsonDocument::Indented));
        }

        // 9a. R5 audit passes with matching source_run_id + static_plan_sha256 + dynamic_plan_sha256
        wv::StressReplayAuditOptions okOpts;
        okOpts.targetAppId = rec.appId;
        okOpts.targetEntryId = rec.entryId;
        okOpts.targetAppBuild = rec.appBuild;
        okOpts.expectedSourceRunId = rec.sourceRunId;
        okOpts.expectedStaticPlanSha256 = staticSha;
        okOpts.expectedDynamicPlanSha256 = dynamicSha;
        wv::StressRecipe parsed;
        QString rc, err;
        QVERIFY2(wv::RegressionPack::loadAndAuditStressRecipe(recPath, &reg, &parsed, &rc, &err, okOpts), qPrintable(err));

        // 9b. R5 audit MUST REJECT tampered dynamic_plan_sha256!
        wv::StressReplayAuditOptions badDynOpts = okOpts;
        badDynOpts.expectedDynamicPlanSha256 = tamperedSha;
        QVERIFY(!wv::RegressionPack::loadAndAuditStressRecipe(recPath, &reg, &parsed, &rc, &err, badDynOpts));
        QCOMPARE(rc, QStringLiteral("STRESS_RECIPE_PLAN_HASH_MISMATCH"));

        // 9c. R5 audit MUST REJECT mismatched source_run_id!
        wv::StressReplayAuditOptions badRunOpts = okOpts;
        badRunOpts.expectedSourceRunId = QStringLiteral("other_run_id");
        QVERIFY(!wv::RegressionPack::loadAndAuditStressRecipe(recPath, &reg, &parsed, &rc, &err, badRunOpts));
        QCOMPARE(rc, QStringLiteral("STRESS_RECIPE_SOURCE_RUN_MISMATCH"));

        // 9d. R1 approveBaseline MUST REJECT when stress_recipe.json static_plan_sha256/dynamic_plan_sha256
        //     disagrees with result.json plan_phases!
        const QJsonObject planPhases{
            {"static_plan_sha256", staticSha},
            {"static_case_count", 2},
            {"dynamic_plan_sha256", tamperedSha}, // Mismatch vs rec.dynamicPlanSha256!
            {"dynamic_added_count", 0},
        };
        const QJsonArray planCases{
            QJsonObject{
                {"case_id", "TC-OFF-005"},
                {"stress_profile", QJsonObject{{"rate_hz", 10}, {"duration_ms", 1000}, {"min_load_ratio", 0.5}}},
                {"steps", QJsonArray{QJsonObject{{"id", "s1"}, {"action", "stress_hotkey_burst"}}}},
            }
        };
        const QJsonObject stressRes{
            {"schema_version", "0.3"},
            {"run_id", "run_dual_ok"},
            {"steps", QJsonArray{
                QJsonObject{
                    {"case_id", "TC-OFF-005"}, {"step_id", "s1"}, {"action", "stress_hotkey_burst"},
                    {"planned_count", 10}, {"min_required_count", 5}, {"dispatched_count", 10},
                    {"recovered", true}, {"business_status", "PASS"}
                }
            }}
        };
        const QString badArchDir = createPublishedRunArchive(
            td.filePath(QStringLiteral("arch_bad_dual")), QStringLiteral("run_dual_ok"), QStringLiteral("PASS"),
            QJsonArray{QJsonObject{{"case_id", "TC-OFF-005"}, {"status", "PASS"}}},
            planPhases, false, rec.toJson(true), stressRes, planCases);
        QVERIFY2(!wv::RegressionPack::approveBaseline(td.filePath(QStringLiteral("repo2")), badArchDir, QStringLiteral("note"), &err),
                 "R1 approveBaseline MUST reject mismatched dynamic_plan_sha256!");
        QVERIFY2(err.contains(QStringLiteral("dynamic_plan_sha256"), Qt::CaseInsensitive)
                     || err.contains(QStringLiteral("plan_sha256"), Qt::CaseInsensitive),
                 qPrintable(err));
    }
};

QTEST_MAIN(TestReview7Batch0)
#include "test_review7_batch0.moc"
