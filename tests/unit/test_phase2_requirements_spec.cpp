#include "plan/action_registry.h"
#include "plan/plan_compiler.h"
#include "spec/requirements_spec.h"

#include <QFile>
#include <QTemporaryDir>
#include <QtTest/QtTest>

class TestPhase2RequirementsSpec : public QObject {
    Q_OBJECT

private slots:
    void testExtractFromDocAndGenerateP0P3DraftCases();
    void testDocAndVersionChangeMarksOnlyAffectedPendingReview();
    void testPilotSpecsAndMissingSpecCoverage();
};

void TestPhase2RequirementsSpec::testExtractFromDocAndGenerateP0P3DraftCases() {
    QTemporaryDir td;
    QVERIFY(td.isValid());

    const QString docPath = td.filePath(QStringLiteral("wps_writer_guide.md"));
    {
        QFile f(docPath);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(
            "# WPS 文字产品使用说明\n"
            "版本: 12.1.0\n\n"
            "## 核心文档操作\n"
            "### [P0] 新建保存并重开文档回读\n"
            "- 前置: APP_BUSINESS_READY, OFFLINE_OR_LOGGED_IN\n"
            "- 操作: Ctrl+N 新建文档、输入中文唯一标记、Ctrl+S 保存 .docx、Ctrl+W 关闭、Ctrl+O 重开\n"
            "- 预期: 磁盘 .docx 与编辑器 UI 读回文本均包含完整唯一中文标记\n"
            "- 禁止: 禁止仅验证磁盘文件而跳过编辑器重开回读\n\n"
            "### [P1] File 菜单打开与关闭\n"
            "- 操作: Alt+F 打开文件菜单，Escape 关闭\n"
            "- 预期: File 菜单弹出并可正常关闭恢复响应\n\n"
            "### [P2] 导出 PDF 文档\n"
            "- 操作: 导出当前文档为 PDF\n"
            "- 预期: 输出文件非空且包含 %PDF- 头\n\n"
            "### [P3] 工具栏图标间距检查\n"
            "- 操作: 观察主工具栏外观\n"
        );
    }

    wv::ProductRequirementsSpec spec;
    QString err;
    QVERIFY2(wv::RequirementsSpecManager::extractFromProductDoc(
                 docPath, QStringLiteral("wps"), QStringLiteral("wps-writer"),
                 QStringLiteral("WPS 文字"), QStringLiteral("APP_WPS_WRITER"),
                 QStringLiteral("standard"), QStringLiteral("zh-CN"), QStringLiteral("i386"),
                 &spec, &err),
             qPrintable(err));

    QCOMPARE(spec.productVersion, QStringLiteral("12.1.0"));
    QCOMPARE(spec.sources.size(), 1);
    QVERIFY(!spec.sources.first().contentSha256.isEmpty());
    QCOMPARE(spec.requirements.size(), 4);

    // P0/P1/P2 have explicit expected states -> doc_specified; P3 lacked expected -> inferred_unconfirmed
    QCOMPARE(wv::toString(spec.requirements[0].severity), QStringLiteral("P0"));
    QCOMPARE(wv::toString(spec.requirements[0].verificationBasis), QStringLiteral("doc_specified"));
    QCOMPARE(wv::toString(spec.requirements[1].severity), QStringLiteral("P1"));
    QCOMPARE(wv::toString(spec.requirements[2].severity), QStringLiteral("P2"));
    QCOMPARE(wv::toString(spec.requirements[3].severity), QStringLiteral("P3"));
    QCOMPARE(wv::toString(spec.requirements[3].verificationBasis), QStringLiteral("inferred_unconfirmed"));
    QCOMPARE(wv::toString(spec.requirements[3].reviewStatus), QStringLiteral("pending_review"));

    // Validation MUST reject marking inferred_unconfirmed as confirmed
    wv::ProductRequirementsSpec badSpec = spec;
    badSpec.requirements[3].reviewStatus = wv::ReviewStatus::Confirmed;
    QStringList badErrs;
    QVERIFY(!wv::RequirementsSpecManager::validate(badSpec, &badErrs));
    QVERIFY(!badErrs.isEmpty());

    // Mark P0..P2 confirmed, keep P3 inferred_unconfirmed + pending_review
    spec.requirements[0].reviewStatus = wv::ReviewStatus::Confirmed;
    spec.requirements[1].reviewStatus = wv::ReviewStatus::Confirmed;
    spec.requirements[2].reviewStatus = wv::ReviewStatus::Confirmed;

    // Save & reload roundtrip
    const QString outJson = td.filePath(QStringLiteral("profiles/apps/wps/wps-writer/requirements.json"));
    QVERIFY2(wv::RequirementsSpecManager::saveToFile(outJson, spec, &err), qPrintable(err));
    wv::ProductRequirementsSpec reloaded;
    QVERIFY2(wv::RequirementsSpecManager::loadFromFile(outJson, &reloaded, &err), qPrintable(err));
    QCOMPARE(reloaded.requirements.size(), 4);

    // Generate P0-P3 draft cases & verify every case compiles cleanly against ActionRegistry
    QString regErr;
    const wv::ActionRegistry reg = wv::ActionRegistry::loadForProfilesDir(
        QStringLiteral(WV_SOURCE_DIR "/profiles"), &regErr);
    QVERIFY2(reg.isLoaded(), qPrintable(regErr));

    QStringList warns;
    const QList<wv::TestCaseSpec> drafts = wv::RequirementsSpecManager::generateDraftCases(reloaded, &reg, &warns);
    QCOMPARE(drafts.size(), 4);
    QCOMPARE(wv::toString(drafts[0].severity), QStringLiteral("P0"));
    QCOMPARE(wv::toString(drafts[1].severity), QStringLiteral("P1"));
    QCOMPARE(wv::toString(drafts[2].severity), QStringLiteral("P2"));
    QCOMPARE(wv::toString(drafts[3].severity), QStringLiteral("P3"));
    // Unconfirmed P3 draft MUST NOT be required
    QVERIFY(!drafts[3].required);
    QVERIFY(!warns.isEmpty());

    for (const wv::TestCaseSpec &tc : drafts) {
        QVERIFY(!tc.requirementIds.isEmpty());
        wv::TestCaseSpec parsed;
        QList<wv::ValidationError> verrs;
        QVERIFY2(wv::PlanCompiler::parseCaseJson(tc.toJson(), &parsed, &verrs, &reg),
                 qPrintable(verrs.isEmpty() ? QString() : verrs.first().format()));
        QCOMPARE(parsed.requirementIds, tc.requirementIds);
    }
}

void TestPhase2RequirementsSpec::testDocAndVersionChangeMarksOnlyAffectedPendingReview() {
    QTemporaryDir td;
    QVERIFY(td.isValid());

    const QString docV1 = td.filePath(QStringLiteral("doc_v1.md"));
    {
        QFile f(docV1);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(
            "# Demo Office\n"
            "Version: 12.1.0\n\n"
            "### [P0] Document Roundtrip\n"
            "- ApplicableVersions: 12.1.*\n"
            "- Operation: Create, save, close, reopen\n"
            "- Expected: Chinese token matches in disk and UI\n\n"
            "### [P1] File Menu\n"
            "- ApplicableVersions: *\n"
            "- Operation: Alt+F opens File menu\n"
            "- Expected: Anchored File menu opens and closes cleanly\n"
        );
    }

    wv::ProductRequirementsSpec spec;
    QString err;
    QVERIFY(wv::RequirementsSpecManager::extractFromProductDoc(
        docV1, QStringLiteral("demo"), QStringLiteral("writer"),
        QStringLiteral("Demo"), QStringLiteral("PROFILE_OFFICE"),
        {}, {}, {}, &spec, &err));
    QCOMPARE(spec.requirements.size(), 2);
    spec.requirements[0].reviewStatus = wv::ReviewStatus::Confirmed;
    spec.requirements[1].reviewStatus = wv::ReviewStatus::Confirmed;

    // Update doc: ONLY section 2 ("File Menu") changes; section 1 unchanged
    const QString docV2 = td.filePath(QStringLiteral("doc_v2.md"));
    {
        QFile f(docV2);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(
            "# Demo Office\n"
            "Version: 12.1.5\n\n"
            "### [P0] Document Roundtrip\n"
            "- ApplicableVersions: 12.1.*\n"
            "- Operation: Create, save, close, reopen\n"
            "- Expected: Chinese token matches in disk and UI\n\n"
            "### [P1] File Menu\n"
            "- ApplicableVersions: *\n"
            "- Operation: Click ribbon Menu button\n"
            "- Expected: Ribbon backstage opens\n"
        );
    }

    wv::ProductRequirementsSpec updated;
    QStringList affected;
    QVERIFY2(wv::RequirementsSpecManager::detectDocOrVersionChanges(
                 spec, docV2, QStringLiteral("12.1.5"), &updated, &affected, &err),
             qPrintable(err));

    // Only REQ-DEMO-002 (File Menu) changed; REQ-DEMO-001 stays confirmed!
    QCOMPARE(affected.size(), 1);
    QCOMPARE(affected.first(), updated.requirements[1].reqId);
    QCOMPARE(wv::toString(updated.requirements[0].reviewStatus), QStringLiteral("confirmed"));
    QCOMPARE(wv::toString(updated.requirements[1].reviewStatus), QStringLiteral("pending_review"));

    // Now bump major version to 13.0.0 -> REQ-DEMO-001 (12.1.*) is now outside applicable_versions
    wv::ProductRequirementsSpec updatedV13;
    QStringList affectedV13;
    QVERIFY(wv::RequirementsSpecManager::detectDocOrVersionChanges(
        spec, QString(), QStringLiteral("13.0.0"), &updatedV13, &affectedV13, &err));
    QCOMPARE(affectedV13.size(), 1);
    QCOMPARE(affectedV13.first(), updatedV13.requirements[0].reqId);
    QCOMPARE(wv::toString(updatedV13.requirements[0].reviewStatus), QStringLiteral("pending_review"));
    QCOMPARE(wv::toString(updatedV13.requirements[1].reviewStatus), QStringLiteral("confirmed"));
}

void TestPhase2RequirementsSpec::testPilotSpecsAndMissingSpecCoverage() {
    const QString profilesDir = QStringLiteral(WV_SOURCE_DIR "/profiles");

    // 1. Pilot requirements.json files load & validate cleanly
    wv::ProductRequirementsSpec utilSpec, wpsSpec;
    QString err;
    QVERIFY2(wv::RequirementsSpecManager::loadFromFile(
                 profilesDir + QStringLiteral("/apps/utility_fixture/main/requirements.json"),
                 &utilSpec, &err),
             qPrintable(err));
    QVERIFY2(wv::RequirementsSpecManager::loadFromFile(
                 profilesDir + QStringLiteral("/apps/wps/writer/requirements.json"),
                 &wpsSpec, &err),
             qPrintable(err));
    QCOMPARE(wpsSpec.entryId, QStringLiteral("wps-writer"));

    // 2. Compile APP_WPS_WRITER in LOW mode: requirements.json MUST NOT interfere with Profile discovery
    wv::AppManifest manifest;
    manifest.debPackage = QStringLiteral("wps-office");
    manifest.debVersion = QStringLiteral("12.1.0");
    wv::CandidateEntry entry;
    entry.entryId = QStringLiteral("wps-writer");
    entry.displayName = QStringLiteral("WPS 文字");
    entry.pe.productName = QStringLiteral("WPS 文字");
    entry.pe.productVersion = QStringLiteral("12.1.0");
    entry.pe.machine = QStringLiteral("i386");

    wv::TestPlan plan;
    QList<wv::ValidationError> errs;
    QString brc, bmsg;
    QVERIFY2(wv::PlanCompiler::compile(entry, profilesDir, QStringLiteral("APP_WPS_WRITER"),
                                       wv::Intensity::Low, false, QStringLiteral("skip"),
                                       &plan, &errs, &brc, &bmsg),
             qPrintable(bmsg));

    const QString discovered = wv::RequirementsSpecManager::discoverForEntry(
        profilesDir, manifest, entry, plan.appProfile);
    QVERIFY2(discovered.endsWith(QStringLiteral("profiles/apps/wps/writer/requirements.json")),
             qPrintable(discovered));

    const wv::RequirementCoverageSummary cov =
        wv::RequirementsSpecManager::evaluatePlanCoverage(&wpsSpec, plan, manifest, entry);
    QVERIFY(cov.specLoaded);
    QVERIFY(cov.confirmedCoveredIds.contains(QStringLiteral("REQ-WPS-WRITER-001")));
    QVERIFY(cov.confirmedCoveredIds.contains(QStringLiteral("REQ-WPS-WRITER-002")));
    QVERIFY(cov.confirmedCoveredIds.contains(QStringLiteral("REQ-WPS-WRITER-003")));
    // REQ-WPS-WRITER-004 is HIGH stress -> explicitly reported in uncovered_business_scope under LOW!
    QVERIFY(cov.confirmedUncoveredIds.contains(QStringLiteral("REQ-WPS-WRITER-004")));
    QVERIFY(!cov.uncoveredBusinessScope.isEmpty());

    // 3. Missing requirements.json -> generic baseline still runs, uncovered_business_scope explicitly reported
    const wv::RequirementCoverageSummary noSpecCov =
        wv::RequirementsSpecManager::evaluatePlanCoverage(nullptr, plan, manifest, entry);
    QVERIFY(!noSpecCov.specLoaded);
    QVERIFY(!noSpecCov.uncoveredBusinessScope.isEmpty());
}

QTEST_MAIN(TestPhase2RequirementsSpec)
#include "test_phase2_requirements_spec.moc"
