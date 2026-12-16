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

    // LOW without AI succeeds and excludes HIGH stress cases
    {
        wv::TestPlan plan;
        QList<wv::ValidationError> errs;
        QString reasonCode, msg;
        const bool ok = wv::PlanCompiler::compile(
            entry, profilesDir, QString(), wv::Intensity::Low, false, QStringLiteral("skip"),
            &plan, &errs, &reasonCode, &msg);
        QVERIFY2(ok, qPrintable(msg));
        QCOMPARE(plan.appProfile, QStringLiteral("PROFILE_OFFICE"));
        QVERIFY(plan.cases.size() >= 10); // 6 L0 + 4 LOW office cases
        for (const auto &c : plan.cases) {
            QVERIFY(c.intensity == wv::Intensity::Low);
            QVERIFY(!c.hasStressProfile);
        }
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
    // v0.2 Section 7.2 numerical example:
    // 10 fixed applicable: 8 PASS, 1 optional SKIP (login), 1 required BLOCKED (missing probe)
    // => exec pass rate = 8/8 (100.0%), coverage = 8/10 (80.0%), verdict = INCOMPLETE, defects = 0
    wv::RunResult run;
    run.runId = QStringLiteral("a07-demo");
    run.runStatus = wv::RunStatus::Completed;
    run.cleanupStatus = wv::CleanupStatus::Ok;

    for (int i = 1; i <= 8; ++i) {
        wv::CaseResult cr;
        cr.caseId = QStringLiteral("TC-%1").arg(i);
        cr.name = QStringLiteral("Pass %1").arg(i);
        cr.category = (i <= 4) ? wv::CategoryId::Lifecycle : wv::CategoryId::Interaction;
        cr.severity = (i <= 2) ? wv::Severity::P0 : (i <= 5 ? wv::Severity::P1 : (i <= 7 ? wv::Severity::P2 : wv::Severity::P3));
        cr.required = true;
        cr.source = wv::CaseSource::Fixed;
        cr.status = wv::CaseStatus::Pass;
        run.cases.append(cr);
    }
    {
        wv::CaseResult optSkip;
        optSkip.caseId = QStringLiteral("TC-9");
        optSkip.category = wv::CategoryId::Interaction;
        optSkip.severity = wv::Severity::P1;
        optSkip.required = false;
        optSkip.source = wv::CaseSource::Fixed;
        optSkip.status = wv::CaseStatus::Skip;
        optSkip.reasonCode = QStringLiteral("LOGIN_REQUIRED");
        run.cases.append(optSkip);
    }
    {
        wv::CaseResult reqBlocked;
        reqBlocked.caseId = QStringLiteral("TC-10");
        reqBlocked.category = wv::CategoryId::Service;
        reqBlocked.severity = wv::Severity::P1;
        reqBlocked.required = true;
        reqBlocked.source = wv::CaseSource::Fixed;
        reqBlocked.status = wv::CaseStatus::Blocked;
        reqBlocked.reasonCode = QStringLiteral("CAPABILITY_MISSING");
        run.cases.append(reqBlocked);
    }
    {
        // N/A item must not enter applicable denominator
        wv::CaseResult naItem;
        naItem.caseId = QStringLiteral("TC-11");
        naItem.category = wv::CategoryId::Lifecycle;
        naItem.severity = wv::Severity::P2;
        naItem.required = false;
        naItem.source = wv::CaseSource::Fixed;
        naItem.status = wv::CaseStatus::NotApplicable;
        naItem.reasonCode = QStringLiteral("PLATFORM_NOT_APPLICABLE");
        run.cases.append(naItem);
    }

    const wv::AggregatedSummary sum = wv::ResultAggregator::aggregate(run);
    QCOMPARE(sum.fixedTotal.applicable, 10);
    QCOMPARE(sum.fixedTotal.na, 1);
    QCOMPARE(sum.fixedExecPassRateText, QStringLiteral("8/8 (100.0%)"));
    QCOMPARE(sum.fixedCoverageRateText, QStringLiteral("8/10 (80.0%)"));
    QCOMPARE(wv::toString(sum.verdict), QStringLiteral("INCOMPLETE"));
    QCOMPARE(sum.totalUniqueDefects, 0);

    // Cross-view total equality check: sum(byCategory) == sum(bySeverity)
    int catSum = 0, sevSum = 0;
    for (const auto &b : sum.fixedByCategory) catSum += b.applicable + b.na;
    for (const auto &b : sum.fixedBySeverity) sevSum += b.applicable + b.na;
    QCOMPARE(catSum, sevSum);
    QCOMPARE(catSum, 11);

    // All-skipped plan must show exec pass rate N/A and must NOT be PASS
    wv::RunResult allSkip;
    allSkip.runStatus = wv::RunStatus::Completed;
    allSkip.cleanupStatus = wv::CleanupStatus::Ok;
    wv::CaseResult s1;
    s1.caseId = QStringLiteral("S-1");
    s1.required = false;
    s1.status = wv::CaseStatus::Skip;
    s1.reasonCode = QStringLiteral("LOGIN_REQUIRED");
    allSkip.cases.append(s1);
    const wv::AggregatedSummary skipSum = wv::ResultAggregator::aggregate(allSkip);
    QCOMPARE(skipSum.fixedExecPassRateText, QStringLiteral("N/A"));
    QCOMPARE(wv::toString(skipSum.verdict), QStringLiteral("INCOMPLETE"));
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

QTEST_MAIN(TestPlanAndReport)
#include "test_plan_and_report.moc"
