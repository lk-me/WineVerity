#include "arch/arch_probe.h"
#include "plan/plan_compiler.h"
#include "report/report_writer.h"
#include "report/result_aggregator.h"

#include <QtTest/QtTest>
#include <QFile>
#include <QJsonDocument>
#include <QTemporaryDir>

class TestPlanAndReport : public QObject {
    Q_OBJECT

private slots:
    void testCompileProfilesAndHighWithoutAiGate();
    void testInvalidContractRejectionA09();
    void testAggregationExampleAndAllSkippedA07();
    void testCrossSeveritySingleDefect();
    void testArchivedReportAndSourceHashCheckA08();
    void testMarkdownToHtmlAndReportArchiveHtml();
};

void TestPlanAndReport::testCompileProfilesAndHighWithoutAiGate() {
    const QString profilesDir = QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles");
    wv::CandidateEntry entry;
    entry.entryId = QStringLiteral("wps-writer");
    entry.displayName = QStringLiteral("WPS Office");
    entry.categories = QStringList{QStringLiteral("Office")};
    entry.winEntryPath = QStringLiteral("C:\\Program Files\\WPS\\wps.exe");

    // HIGH without AI must be blocked
    {
        wv::TestPlan plan;
        QList<wv::ValidationError> errs;
        QString reasonCode, msg;
        const bool ok = wv::PlanCompiler::compile(
            entry, profilesDir, QString(), wv::Intensity::High, false, QStringLiteral("skip"),
            &plan, &errs, &reasonCode, &msg);
        QVERIFY(!ok);
        QCOMPARE(reasonCode, QStringLiteral("AI_MODEL_REQUIRED_FOR_HIGH"));
    }

    // LOW without AI succeeds, matches app-specific APP_WPS_WRITER inheriting PROFILE_OFFICE, and excludes HIGH stress cases
    {
        wv::TestPlan plan;
        QList<wv::ValidationError> errs;
        QString reasonCode, msg;
        const bool ok = wv::PlanCompiler::compile(
            entry, profilesDir, QString(), wv::Intensity::Low, false, QStringLiteral("skip"),
            &plan, &errs, &reasonCode, &msg);
        QVERIFY2(ok, qPrintable(msg));
        QCOMPARE(plan.appProfile, QStringLiteral("APP_WPS_WRITER"));
        QVERIFY(plan.cases.size() >= 10); // 6 L0 + 4 LOW office cases (TC-OFF-001 overridden by WPS Writer)
        bool foundWpsOverride = false;
        for (const auto &c : plan.cases) {
            QVERIFY(c.intensity == wv::Intensity::Low);
            QVERIFY(!c.hasStressProfile);
            if (c.caseId == QLatin1String("TC-OFF-001") && c.name.contains(QLatin1String("WPS"))) {
                foundWpsOverride = true;
            }
        }
        QVERIFY(foundWpsOverride);
    }

    // Generic Office application without dedicated child profile resolves to PROFILE_OFFICE
    {
        wv::CandidateEntry genericOffice;
        genericOffice.entryId = QStringLiteral("ms-word");
        genericOffice.displayName = QStringLiteral("Microsoft Word");
        genericOffice.categories = QStringList{QStringLiteral("Office")};
        genericOffice.winEntryPath = QStringLiteral("C:\\Program Files\\Microsoft Office\\WINWORD.EXE");
        wv::TestPlan plan;
        QList<wv::ValidationError> errs;
        QString reasonCode, msg;
        const bool ok = wv::PlanCompiler::compile(
            genericOffice, profilesDir, QString(), wv::Intensity::Low, false, QStringLiteral("skip"),
            &plan, &errs, &reasonCode, &msg);
        QVERIFY2(ok, qPrintable(msg));
        QCOMPARE(plan.appProfile, QStringLiteral("PROFILE_OFFICE"));
        QVERIFY(plan.cases.size() >= 10); // 6 L0 + 4 LOW office cases
    }
}

void TestPlanAndReport::testInvalidContractRejectionA09() {
    // 1. Missing severity & deprecated priority
    {
        const QJsonObject bad{
            {"case_id", "BAD-1"},
            {"name", "Missing severity"},
            {"category_id", "CAT_INTERACTION"},
            {"priority", "P1"},
            {"required", true},
            {"source", "FIXED"},
            {"platforms", QJsonArray{"WINE"}},
            {"steps", QJsonArray{QJsonObject{{"id", "s1"}, {"action", "assert_window_ready"}}}},
        };
        wv::TestCaseSpec spec;
        QList<wv::ValidationError> errs;
        QVERIFY(!wv::PlanCompiler::parseCaseJson(bad, &spec, &errs));
        bool sawPriority = false, sawSeverity = false;
        for (const auto &e : errs) {
            if (e.fieldPath == QLatin1String("priority")) sawPriority = true;
            if (e.fieldPath == QLatin1String("severity")) sawSeverity = true;
        }
        QVERIFY(sawPriority && sawSeverity);
    }

    // 2. Unknown severity & unbound target_ref
    {
        const QJsonObject bad{
            {"case_id", "BAD-2"},
            {"name", "Unknown sev and unbound ref"},
            {"category_id", "CAT_INTERACTION"},
            {"severity", "P9"},
            {"required", true},
            {"source", "FIXED"},
            {"platforms", QJsonArray{"WINE"}},
            {"steps", QJsonArray{
                QJsonObject{{"id", "s1"}, {"action", "click"}, {"target_ref", "ghost_btn"}},
                QJsonObject{{"id", "s2"}, {"action", "assert_visible"}}
            }},
        };
        wv::TestCaseSpec spec;
        QList<wv::ValidationError> errs;
        QVERIFY(!wv::PlanCompiler::parseCaseJson(bad, &spec, &errs));
        bool sawSev = false, sawUnbound = false;
        for (const auto &e : errs) {
            if (e.fieldPath == QLatin1String("severity")) sawSev = true;
            if (e.fieldPath == QLatin1String("steps.target_ref") && e.stepId == QLatin1String("s1")) sawUnbound = true;
        }
        QVERIFY(sawSev && sawUnbound);
    }

    // 3. Circular dependency detection
    {
        wv::TestCaseSpec a, b;
        a.caseId = QStringLiteral("C-A");
        a.dependsOn = QStringList{QStringLiteral("C-B")};
        b.caseId = QStringLiteral("C-B");
        b.dependsOn = QStringList{QStringLiteral("C-A")};
        QList<wv::ValidationError> errs;
        QVERIFY(!wv::PlanCompiler::validateCases({a, b}, &errs));
        QVERIFY(!errs.isEmpty());
        QCOMPARE(errs.first().fieldPath, QStringLiteral("depends_on"));
    }
}

void TestPlanAndReport::testAggregationExampleAndAllSkippedA07() {
    auto buildFrozenPlan10 = [](bool opt9, bool req10, bool includeNa11) -> wv::TestPlan {
        wv::TestPlan plan;
        plan.appProfile = QStringLiteral("PROFILE_UTILITY_TOOL");
        for (int i = 1; i <= 10; ++i) {
            wv::TestCaseSpec sp;
            sp.caseId = QStringLiteral("TC-%1").arg(i);
            sp.name = QStringLiteral("Planned Case %1").arg(i);
            sp.category = (i <= 4) ? wv::CategoryId::Lifecycle
                                   : ((i <= 9) ? wv::CategoryId::Interaction : wv::CategoryId::Service);
            sp.severity = (i <= 2) ? wv::Severity::P0
                                   : ((i <= 5) ? wv::Severity::P1 : ((i <= 7) ? wv::Severity::P2 : wv::Severity::P3));
            sp.required = (i == 9) ? !opt9 : ((i == 10) ? req10 : true);
            sp.source = (i == 7) ? wv::CaseSource::Manual
                                 : ((i == 8) ? wv::CaseSource::AiPlanned : wv::CaseSource::Fixed);
            sp.platforms = QStringList{QStringLiteral("WINE"), QStringLiteral("WINDOWS")};
            plan.cases.append(sp);
        }
        if (includeNa11) {
            wv::TestCaseSpec na;
            na.caseId = QStringLiteral("TC-11");
            na.name = QStringLiteral("Windows-Only Check");
            na.category = wv::CategoryId::Lifecycle;
            na.severity = wv::Severity::P2;
            na.required = false;
            na.source = wv::CaseSource::Fixed;
            na.platforms = QStringList{QStringLiteral("WINDOWS")};
            plan.cases.append(na);
        }
        return plan;
    };

    auto verifyCategorySeverityTotals = [](const wv::AggregatedSummary &s, int expectedTotalWithNa) {
        int catTotal = 0, sevTotal = 0;
        int catPass = 0, sevPass = 0;
        int catFail = 0, sevFail = 0;
        int catBlocked = 0, sevBlocked = 0;
        int catSkip = 0, sevSkip = 0;
        for (const auto &b : s.fixedByCategory) {
            catTotal += b.applicable + b.na;
            catPass += b.pass;
            catFail += b.fail;
            catBlocked += b.blocked;
            catSkip += b.skip;
        }
        for (const auto &b : s.fixedBySeverity) {
            sevTotal += b.applicable + b.na;
            sevPass += b.pass;
            sevFail += b.fail;
            sevBlocked += b.blocked;
            sevSkip += b.skip;
        }
        QCOMPARE(catTotal, expectedTotalWithNa);
        QCOMPARE(sevTotal, expectedTotalWithNa);
        QCOMPARE(catPass, s.fixedTotal.pass);
        QCOMPARE(sevPass, s.fixedTotal.pass);
        QCOMPARE(catFail, s.fixedTotal.fail);
        QCOMPARE(sevFail, s.fixedTotal.fail);
        QCOMPARE(catBlocked, s.fixedTotal.blocked);
        QCOMPARE(sevBlocked, s.fixedTotal.blocked);
        QCOMPARE(catSkip, s.fixedTotal.skip);
        QCOMPARE(sevSkip, s.fixedTotal.skip);
    };

    // Scenario 2 (Original v0.2 Section 7.2 A07 8/10 example with explicit frozen plan):
    // 10 applicable (+1 N/A): 8 PASS, 1 optional SKIP, 1 required BLOCKED
    {
        wv::RunResult run;
        run.runId = QStringLiteral("a07-demo");
        run.runStatus = wv::RunStatus::Completed;
        run.cleanupStatus = wv::CleanupStatus::Ok;
        run.plan = buildFrozenPlan10(true, true, true);

        for (int i = 1; i <= 8; ++i) {
            wv::CaseResult cr;
            cr.caseId = QStringLiteral("TC-%1").arg(i);
            cr.status = wv::CaseStatus::Pass;
            cr.dispatchStatus = wv::DispatchStatus::Dispatched;
            cr.verificationStatus = wv::VerificationStatus::Verified;
            cr.businessAssertionVerified = true;
            cr.assertionsPassed = 1;
            run.cases.append(cr);
        }
        wv::CaseResult optSkip;
        optSkip.caseId = QStringLiteral("TC-9");
        optSkip.status = wv::CaseStatus::Skip;
        optSkip.reasonCode = QStringLiteral("LOGIN_REQUIRED");
        run.cases.append(optSkip);

        wv::CaseResult reqBlocked;
        reqBlocked.caseId = QStringLiteral("TC-10");
        reqBlocked.status = wv::CaseStatus::Blocked;
        reqBlocked.reasonCode = QStringLiteral("CAPABILITY_MISSING");
        run.cases.append(reqBlocked);

        // TC-11 omitted from run.cases -> backfilled as N/A from frozen platforms=["WINDOWS"]
        wv::ResultAggregator::reconcileWithFrozenPlan(&run);
        QCOMPARE(run.cases.size(), 11);
        QCOMPARE(wv::toString(run.cases.last().status), QStringLiteral("N/A"));

        const wv::AggregatedSummary sum = wv::ResultAggregator::aggregate(run);
        QCOMPARE(sum.fixedTotal.applicable, 10);
        QCOMPARE(sum.fixedTotal.na, 1);
        QCOMPARE(sum.fixedExecPassRateText, QStringLiteral("8/8 (100.0%)"));
        QCOMPARE(sum.fixedCoverageRateText, QStringLiteral("8/10 (80.0%)"));
        QCOMPARE(wv::toString(sum.verdict), QStringLiteral("INCOMPLETE"));
        QCOMPARE(sum.totalUniqueDefects, 0);
        verifyCategorySeverityTotals(sum, 11);

        // Verify rendered Markdown matches frozen summary
        run.summary = sum;
        const QString md = wv::ReportWriter::renderMarkdown(run);
        QVERIFY(md.contains(QStringLiteral("8/8 (100.0%)")));
        QVERIFY(md.contains(QStringLiteral("8/10 (80.0%)")));
        QVERIFY(md.contains(QStringLiteral("INCOMPLETE")));
    }

    // G2 Table Row 1: 10 applicable required, 1 PASS then BLOCKED -> 1/1 (100.0%), 1/10 (10.0%), INCOMPLETE
    {
        wv::RunResult run;
        run.runId = QStringLiteral("g2-row1");
        run.runStatus = wv::RunStatus::Blocked;
        run.cleanupStatus = wv::CleanupStatus::Ok;
        run.plan = buildFrozenPlan10(false, true, false);

        wv::CaseResult first;
        first.caseId = QStringLiteral("TC-1");
        first.status = wv::CaseStatus::Pass;
        first.assertionsPassed = 1;
        run.cases.append(first);

        wv::ResultAggregator::reconcileWithFrozenPlan(&run);
        QCOMPARE(run.cases.size(), 10);
        for (int i = 1; i < 10; ++i) {
            QCOMPARE(wv::toString(run.cases[i].status), QStringLiteral("BLOCKED"));
            QCOMPARE(run.cases[i].reasonCode, QStringLiteral("RUN_ENDED_BEFORE_EXECUTION"));
        }

        const wv::AggregatedSummary sum = wv::ResultAggregator::aggregate(run);
        QCOMPARE(sum.fixedTotal.applicable, 10);
        QCOMPARE(sum.fixedTotal.pass, 1);
        QCOMPARE(sum.fixedTotal.blocked, 9);
        QCOMPARE(sum.fixedExecPassRateText, QStringLiteral("1/1 (100.0%)"));
        QCOMPARE(sum.fixedCoverageRateText, QStringLiteral("1/10 (10.0%)"));
        QCOMPARE(wv::toString(sum.verdict), QStringLiteral("INCOMPLETE"));
        verifyCategorySeverityTotals(sum, 10);

        run.summary = sum;
        const QString md = wv::ReportWriter::renderMarkdown(run);
        QVERIFY(md.contains(QStringLiteral("1/1 (100.0%)")));
        QVERIFY(md.contains(QStringLiteral("1/10 (10.0%)")));
    }

    // G2 Table Row 3: 10 applicable, 9 PASS + 1 optional SKIP, no other anomaly -> 9/9, 9/10, CONDITIONAL_PASS
    {
        wv::RunResult run;
        run.runId = QStringLiteral("g2-row3");
        run.runStatus = wv::RunStatus::Completed;
        run.cleanupStatus = wv::CleanupStatus::Ok;
        run.plan = buildFrozenPlan10(true, true, false);

        for (int i = 1; i <= 10; ++i) {
            if (i == 9) continue; // optional TC-9 skipped
            wv::CaseResult cr;
            cr.caseId = QStringLiteral("TC-%1").arg(i);
            cr.status = wv::CaseStatus::Pass;
            cr.dispatchStatus = wv::DispatchStatus::Dispatched;
            cr.verificationStatus = wv::VerificationStatus::Verified;
            cr.businessAssertionVerified = true;
            cr.assertionsPassed = 1;
            run.cases.append(cr);
        }
        wv::CaseResult optSkip;
        optSkip.caseId = QStringLiteral("TC-9");
        optSkip.status = wv::CaseStatus::Skip;
        optSkip.reasonCode = QStringLiteral("OPTIONAL_SKIPPED");
        run.cases.append(optSkip);

        const wv::AggregatedSummary sum = wv::ResultAggregator::aggregate(run);
        QCOMPARE(sum.fixedTotal.applicable, 10);
        QCOMPARE(sum.fixedTotal.pass, 9);
        QCOMPARE(sum.fixedTotal.skip, 1);
        QCOMPARE(sum.fixedExecPassRateText, QStringLiteral("9/9 (100.0%)"));
        QCOMPARE(sum.fixedCoverageRateText, QStringLiteral("9/10 (90.0%)"));
        QCOMPARE(wv::toString(sum.verdict), QStringLiteral("CONDITIONAL_PASS"));
        verifyCategorySeverityTotals(sum, 10);
    }

    // G2 Table Row 4: 10 applicable, 9 PASS + 1 P3 valid assertion FAIL -> 9/10, 10/10, FAIL
    {
        wv::RunResult run;
        run.runId = QStringLiteral("g2-row4");
        run.runStatus = wv::RunStatus::Completed;
        run.cleanupStatus = wv::CleanupStatus::Ok;
        run.plan = buildFrozenPlan10(true, true, false);

        for (int i = 1; i <= 10; ++i) {
            wv::CaseResult cr;
            cr.caseId = QStringLiteral("TC-%1").arg(i);
            cr.status = (i == 10) ? wv::CaseStatus::Fail : wv::CaseStatus::Pass;
            cr.dispatchStatus = wv::DispatchStatus::Dispatched;
            cr.verificationStatus = (i == 10) ? wv::VerificationStatus::Contradicted : wv::VerificationStatus::Verified;
            cr.businessAssertionVerified = (i != 10);
            cr.assertionsPassed = (i == 10) ? 0 : 1;
            cr.assertionsFailed = (i == 10) ? 1 : 0;
            run.cases.append(cr);
        }

        const wv::AggregatedSummary sum = wv::ResultAggregator::aggregate(run);
        QCOMPARE(sum.fixedTotal.applicable, 10);
        QCOMPARE(sum.fixedTotal.pass, 9);
        QCOMPARE(sum.fixedTotal.fail, 1);
        QCOMPARE(sum.fixedBySeverity[wv::Severity::P3].fail, 1);
        QCOMPARE(sum.fixedExecPassRateText, QStringLiteral("9/10 (90.0%)"));
        QCOMPARE(sum.fixedCoverageRateText, QStringLiteral("10/10 (100.0%)"));
        QCOMPARE(wv::toString(sum.verdict), QStringLiteral("FAIL"));
        verifyCategorySeverityTotals(sum, 10);
    }

    // G2 Table Row 5: Plan frozen (10 applicable), cancelled BEFORE first case runs -> N/A, 0/10 (0.0%), INCOMPLETE
    {
        wv::RunResult run;
        run.runId = QStringLiteral("g2-row5");
        run.runStatus = wv::RunStatus::Cancelled;
        run.cleanupStatus = wv::CleanupStatus::Ok;
        run.plan = buildFrozenPlan10(true, true, false);

        wv::ResultAggregator::reconcileWithFrozenPlan(&run);
        QCOMPARE(run.cases.size(), 10);
        for (const auto &cr : run.cases) {
            QCOMPARE(wv::toString(cr.status), QStringLiteral("SKIP"));
            QCOMPARE(cr.reasonCode, QStringLiteral("CANCELLED"));
        }

        const wv::AggregatedSummary sum = wv::ResultAggregator::aggregate(run);
        QCOMPARE(sum.fixedTotal.applicable, 10);
        QCOMPARE(sum.fixedTotal.skip, 10);
        QCOMPARE(sum.fixedExecPassRateText, QStringLiteral("N/A"));
        QCOMPARE(sum.fixedCoverageRateText, QStringLiteral("0/10 (0.0%)"));
        QCOMPARE(wv::toString(sum.verdict), QStringLiteral("INCOMPLETE"));
        verifyCategorySeverityTotals(sum, 10);
    }

    // G2 Extra 1: Plan compilation failed (no frozen plan) -> NO fake coverage (both rates N/A, INCOMPLETE)
    {
        wv::RunResult compileFailed;
        compileFailed.runId = QStringLiteral("g2-no-plan");
        compileFailed.runStatus = wv::RunStatus::Blocked;
        compileFailed.cleanupStatus = wv::CleanupStatus::NotNeeded;
        const wv::AggregatedSummary sum = wv::ResultAggregator::aggregate(compileFailed);
        QCOMPARE(sum.fixedTotal.applicable, 0);
        QCOMPARE(sum.fixedExecPassRateText, QStringLiteral("N/A"));
        QCOMPARE(sum.fixedCoverageRateText, QStringLiteral("N/A"));
        QVERIFY(!sum.hasFixedCoverageRate);
        QCOMPARE(wv::toString(sum.verdict), QStringLiteral("INCOMPLETE"));
    }

    // G2 Extra 2: Retries counted once & preserve confirmed FAIL; runtime dynamic cases counted separately
    {
        wv::RunResult run;
        run.runId = QStringLiteral("g2-retry-and-dynamic");
        run.runStatus = wv::RunStatus::Completed;
        run.cleanupStatus = wv::CleanupStatus::Ok;
        run.plan = buildFrozenPlan10(false, true, false);

        // Attempt 1 fails TC-1, Attempt 2 passes TC-1 -> confirmed FAIL must be preserved!
        wv::CaseResult failTry;
        failTry.caseId = QStringLiteral("TC-1");
        failTry.status = wv::CaseStatus::Fail;
        failTry.assertionsFailed = 1;
        run.cases.append(failTry);

        wv::CaseResult passRetry;
        passRetry.caseId = QStringLiteral("TC-1");
        passRetry.status = wv::CaseStatus::Pass;
        passRetry.assertionsPassed = 1;
        run.cases.append(passRetry);

        for (int i = 2; i <= 10; ++i) {
            wv::CaseResult cr;
            cr.caseId = QStringLiteral("TC-%1").arg(i);
            cr.status = wv::CaseStatus::Pass;
            cr.dispatchStatus = wv::DispatchStatus::Dispatched;
            cr.verificationStatus = wv::VerificationStatus::Verified;
            cr.businessAssertionVerified = true;
            cr.assertionsPassed = 1;
            run.cases.append(cr);
        }

        // Dynamic runtime-expanded case must NOT inflate fixed plan denominator 10
        wv::CaseResult dyn;
        dyn.caseId = QStringLiteral("AI-DYN-001");
        dyn.name = QStringLiteral("Runtime Explored Button");
        dyn.category = wv::CategoryId::Interaction;
        dyn.severity = wv::Severity::P2;
        dyn.required = false;
        dyn.source = wv::CaseSource::AiRuntimeExpanded;
        dyn.status = wv::CaseStatus::Pass;
        dyn.dispatchStatus = wv::DispatchStatus::Dispatched;
        dyn.verificationStatus = wv::VerificationStatus::Verified;
        dyn.businessAssertionVerified = true;
        dyn.assertionsPassed = 1;
        run.cases.append(dyn);

        const wv::AggregatedSummary sum = wv::ResultAggregator::aggregate(run);
        QCOMPARE(sum.fixedTotal.applicable, 10);
        QCOMPARE(sum.fixedTotal.fail, 1);
        QCOMPARE(sum.fixedTotal.pass, 9);
        QCOMPARE(sum.fixedExecPassRateText, QStringLiteral("9/10 (90.0%)"));
        QCOMPARE(sum.fixedCoverageRateText, QStringLiteral("10/10 (100.0%)"));
        QCOMPARE(sum.dynamicTotal.applicable, 1);
        QCOMPARE(sum.dynamicTotal.pass, 1);
        QCOMPARE(sum.dynamicExecPassRateText, QStringLiteral("1/1 (100.0%)"));
        QCOMPARE(wv::toString(sum.verdict), QStringLiteral("FAIL"));
    }
}

void TestPlanAndReport::testCrossSeveritySingleDefect() {
    // B06 rule: P3 visual case + P1 interaction case fail due to the same occlusion event -> 2 failed cases, 1 unique P1 defect
    wv::RunResult run;
    run.runStatus = wv::RunStatus::Completed;
    run.cleanupStatus = wv::CleanupStatus::Ok;

    wv::CaseResult c1, c2;
    c1.caseId = QStringLiteral("TC-REN-003");
    c1.category = wv::CategoryId::Render;
    c1.severity = wv::Severity::P3;
    c1.status = wv::CaseStatus::Fail;
    c2.caseId = QStringLiteral("TC-INT-004");
    c2.category = wv::CategoryId::Interaction;
    c2.severity = wv::Severity::P1;
    c2.status = wv::CaseStatus::Fail;
    run.cases = {c1, c2};

    wv::DefectRecord d;
    d.defectId = QStringLiteral("DEF-001");
    d.defectSeverity = wv::Severity::P1;
    d.caseIds = QStringList{c1.caseId, c2.caseId};
    d.impact = QStringLiteral("Legend overlaps toolbar button; menu workaround exists");
    run.defects = {d};

    const wv::AggregatedSummary sum = wv::ResultAggregator::aggregate(run);
    QCOMPARE(wv::toString(sum.verdict), QStringLiteral("FAIL"));
    QCOMPARE(sum.fixedBySeverity[wv::Severity::P3].fail, 1);
    QCOMPARE(sum.fixedBySeverity[wv::Severity::P1].fail, 1);
    QCOMPARE(sum.totalUniqueDefects, 1);
    QCOMPARE(sum.defectsBySeverity[wv::Severity::P1], 1);
    QCOMPARE(sum.defectsBySeverity[wv::Severity::P3], 0);
}

void TestPlanAndReport::testArchivedReportAndSourceHashCheckA08() {
    QTemporaryDir td;
    QVERIFY(td.isValid());

    const QString srcDeb = td.filePath(QStringLiteral("sample_v1.deb"));
    {
        QFile f(srcDeb);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("original-deb-payload-v1");
    }

    wv::RunResult run;
    run.runId = wv::ReportWriter::generateRunId(QStringLiteral("a08"));
    run.entryId = QStringLiteral("sample-app");
    run.appName = QStringLiteral("Sample App");
    run.appVersion = QStringLiteral("1.0.0");
    run.startedAtIso = QStringLiteral("2026-12-16T09:00:00Z");
    run.finishedAtIso = QStringLiteral("2026-12-16T09:00:05Z");
    run.durationMs = 5000;
    run.manifest.inputPath = srcDeb;
    run.manifest.inputType = QStringLiteral("deb");
    run.manifest.inputSha256 = wv::ArchProbe::sha256File(srcDeb);
    run.runStatus = wv::RunStatus::Completed;
    run.cleanupStatus = wv::CleanupStatus::Ok;

    wv::CaseResult okCase;
    okCase.caseId = QStringLiteral("BASE-01");
    okCase.name = QStringLiteral("Init");
    okCase.severity = wv::Severity::P0;
    okCase.required = true;
    okCase.status = wv::CaseStatus::Pass;
    run.cases = {okCase};
    run.summary = wv::ResultAggregator::aggregate(run);

    const QString reportDir = td.filePath(QStringLiteral("reports/") + run.runId);
    QString err;
    QVERIFY2(wv::ReportWriter::publish(reportDir, run, &err), qPrintable(err));

    // 1. Original source matches
    const auto check1 = wv::ReportWriter::verifyArchivedReplay(reportDir);
    QVERIFY(check1.ok);

    // 2. Remove source deb -> report remains readable, replay detects SOURCE_PAYLOAD_MISSING
    QVERIFY(QFile::remove(srcDeb));
    QVERIFY(QFileInfo(reportDir + QStringLiteral("/result.json")).isFile());
    QVERIFY(QFileInfo(reportDir + QStringLiteral("/report.md")).isFile());
    const auto checkMissing = wv::ReportWriter::verifyArchivedReplay(reportDir);
    QVERIFY(!checkMissing.ok);
    QCOMPARE(checkMissing.reasonCode, QStringLiteral("SOURCE_PAYLOAD_MISSING"));

    // 3. Supply a different version file -> blocked with SOURCE_PAYLOAD_HASH_MISMATCH
    const QString otherDeb = td.filePath(QStringLiteral("sample_v2.deb"));
    {
        QFile f(otherDeb);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("different-deb-payload-v2");
    }
    const auto checkMismatch = wv::ReportWriter::verifyArchivedReplay(reportDir, otherDeb);
    QVERIFY(!checkMismatch.ok);
    QCOMPARE(checkMismatch.reasonCode, QStringLiteral("SOURCE_PAYLOAD_HASH_MISMATCH"));
}

void TestPlanAndReport::testMarkdownToHtmlAndReportArchiveHtml() {
    const QString md = QStringLiteral(
        "# WineVerity 测试报告\n\n"
        "> 注意：检测到 `<script>alert(1)</script>` 需安全转义\n\n"
        "| 用例 | 状态 | 备注 |\n"
        "|---|---|---|\n"
        "| BASE-01 | PASS | **就绪** |\n"
        "| BASE-02 | FAIL | [bad](javascript:alert(1)) & [ok](https://example.com) |\n\n"
        "- 项目一\n"
        "- 项目二\n\n"
        "```bash\nwineverity-cli md2pdf report.md report.pdf\n```\n");

    const QString html = wv::ReportWriter::markdownToHtml(md, QStringLiteral("自定义标题"));
    QVERIFY(html.contains(QStringLiteral("<!DOCTYPE html>")));
    QVERIFY(html.contains(QStringLiteral("<title>自定义标题</title>")));
    QVERIFY(html.contains(QStringLiteral("<h1>WineVerity 测试报告</h1>")));
    QVERIFY(html.contains(QStringLiteral("<table")));
    QVERIFY(html.contains(QStringLiteral("#15803D"))); // PASS green badge
    QVERIFY(html.contains(QStringLiteral("#B91C1C"))); // FAIL red badge
    QVERIFY(html.contains(QStringLiteral("<blockquote>")));
    QVERIFY(html.contains(QStringLiteral("<pre><code>")));
    QVERIFY(html.contains(QStringLiteral("&lt;script&gt;alert(1)&lt;/script&gt;")));
    QVERIFY(!html.contains(QStringLiteral("<script>alert(1)</script>")));
    QVERIFY(!html.contains(QStringLiteral("href=\"javascript:")));
    QVERIFY(html.contains(QStringLiteral("href=\"https://example.com\"")));

    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString outHtml = td.filePath(QStringLiteral("exported/report.html"));
    QString err;
    QVERIFY2(wv::ReportWriter::exportHtml(md, outHtml, QStringLiteral("导出测试"), &err), qPrintable(err));
    QVERIFY(QFileInfo(outHtml).size() > 500);

    // Also verify ReportWriter::publish embeds startup error log & failed case detail into report.md, report.html, result.json
    wv::RunResult run;
    run.runId = QStringLiteral("html-pub-01");
    run.appName = QStringLiteral("OfficeTest");
    run.entryId = QStringLiteral("word");
    wv::CaseResult failCase;
    failCase.caseId = QStringLiteral("BASE-02");
    failCase.name = QStringLiteral("启动就绪");
    failCase.severity = wv::Severity::P0;
    failCase.status = wv::CaseStatus::Fail;
    failCase.reasonCode = QStringLiteral("PROCESS_EXITED_BEFORE_READY");
    failCase.detail = QStringLiteral("Application exited before mapping a ready window (launcher exit=53)");
    run.cases.append(failCase);
    run.evidenceIndex.insert(QStringLiteral("wine_error_excerpt"), QStringLiteral("assets/wine_error_excerpt.log"));
    run.startupErrorLogExcerpt = QStringLiteral(
        "021c:err:file:resolve_reparse_point failed to read: 没有可用的数据\n"
        "021c:err:module:import_dll Loading library AppVIsvSubsystems32.dll failed (error c0000001).\n"
        "021c:err:module:loader_init Importing dlls for WINWORD.EXE failed, status c0000135");
    run.appStdoutExcerpt = QStringLiteral("Wrapper launching WINWORD.EXE...");
    run.summary = wv::ResultAggregator::aggregate(run);
    const QString repDir = td.filePath(QStringLiteral("pub"));
    QVERIFY2(wv::ReportWriter::publish(repDir, run, &err), qPrintable(err));
    QVERIFY(QFileInfo(repDir + QStringLiteral("/report.md")).isFile());
    QVERIFY(QFileInfo(repDir + QStringLiteral("/report.html")).isFile());

    QFile mdF(repDir + QStringLiteral("/report.md"));
    QVERIFY(mdF.open(QIODevice::ReadOnly));
    const QString mdOut = QString::fromUtf8(mdF.readAll());
    QVERIFY(mdOut.contains(QStringLiteral("启动与运行报错日志摘录")));
    QVERIFY(mdOut.contains(QStringLiteral("resolve_reparse_point")));
    QVERIFY(mdOut.contains(QStringLiteral("AppVIsvSubsystems32.dll")));
    QVERIFY(mdOut.contains(QStringLiteral("status c0000135")));
    QVERIFY(mdOut.contains(QStringLiteral("Wrapper launching WINWORD.EXE...")));
    QVERIFY(mdOut.contains(QStringLiteral("launcher exit=53")));

    QFile htmlF(repDir + QStringLiteral("/report.html"));
    QVERIFY(htmlF.open(QIODevice::ReadOnly));
    const QString htmlOut = QString::fromUtf8(htmlF.readAll());
    QVERIFY(htmlOut.contains(QStringLiteral("AppVIsvSubsystems32.dll")));
    QVERIFY(htmlOut.contains(QStringLiteral("<pre><code>")));

    QFile jsonF(repDir + QStringLiteral("/result.json"));
    QVERIFY(jsonF.open(QIODevice::ReadOnly));
    const QJsonObject resObj = QJsonDocument::fromJson(jsonF.readAll()).object();
    QVERIFY(resObj.value(QLatin1String("startup_error_log_excerpt")).toString().contains(QStringLiteral("status c0000135")));
    QVERIFY(resObj.value(QLatin1String("app_stdout_excerpt")).toString().contains(QStringLiteral("WINWORD.EXE")));
}

QTEST_MAIN(TestPlanAndReport)
#include "test_plan_and_report.moc"
