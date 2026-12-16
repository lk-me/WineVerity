#include "i18n/i18n.h"
#include "main_window.h"
#include "report/report_writer.h"

#include <QtTest/QtTest>
#include <QFileInfo>
#include <QProcess>
#include <QTemporaryDir>

class TestGuiWorkbench : public QObject {
    Q_OBJECT

private slots:
    void testBilingualHotSwitching();
    void testAnalyzeAndSeverityTreeFilteringPreservesDenominators();
    void testHighIntensityAiGuard();
    void testParityCompareWidget();
};

void TestGuiWorkbench::testBilingualHotSwitching() {
    const QString profilesDir = QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles");
    wv::I18n::instance().setLanguage(wv::UiLanguage::ZhCN);
    wv::MainWindow win(profilesDir);

    QVERIFY(win.windowTitle().contains(QStringLiteral("自动化验证工作台")));
    QCOMPARE(win.startButtonText(), QStringLiteral("开始测试"));
    QCOMPARE(win.analyzeButtonText(), QStringLiteral("静态分析"));
    QCOMPARE(win.caseTreeModel()->headerData(wv::CaseTreeModel::ColSeverity, Qt::Horizontal).toString(),
             QStringLiteral("严重程度"));

    // Switch live to English without restart
    wv::I18n::instance().setLanguage(wv::UiLanguage::EnUS);
    QVERIFY(win.windowTitle().contains(QStringLiteral("Verification Workbench")));
    QCOMPARE(win.startButtonText(), QStringLiteral("Start Test"));
    QCOMPARE(win.analyzeButtonText(), QStringLiteral("Analyze"));
    QCOMPARE(win.caseTreeModel()->headerData(wv::CaseTreeModel::ColSeverity, Qt::Horizontal).toString(),
             QStringLiteral("Severity"));
    QCOMPARE(wv::I18n::instance().severityName(wv::Severity::P0), QStringLiteral("P0 Blocker"));
    QCOMPARE(wv::I18n::instance().categoryName(wv::CategoryId::Lifecycle), QStringLiteral("Lifecycle & Stability"));

    // Switch back to Chinese
    wv::I18n::instance().setLanguage(wv::UiLanguage::ZhCN);
    QCOMPARE(win.startButtonText(), QStringLiteral("开始测试"));
    QCOMPARE(wv::I18n::instance().severityName(wv::Severity::P0), QStringLiteral("P0 严重阻塞"));
}

void TestGuiWorkbench::testAnalyzeAndSeverityTreeFilteringPreservesDenominators() {
    const QString sourceDir = QStringLiteral(WV_SOURCE_DIR);
    const QString buildDir = QStringLiteral(WV_BUILD_DIR);
    const QString profilesDir = sourceDir + QStringLiteral("/profiles");

    // Ensure a valid ExeHarbor test deb exists
    const QString fixturesOut = buildDir + QStringLiteral("/gui-fixtures");
    const QString exeX86 = fixturesOut + QStringLiteral("/wv-fixture-gui-x86.exe");
    if (!QFileInfo(exeX86).isFile()) {
        QProcess p;
        p.start(sourceDir + QStringLiteral("/tests/fixtures/win32_gui/build_fixtures.sh"), {fixturesOut});
        QVERIFY(p.waitForFinished(60000));
        QCOMPARE(p.exitCode(), 0);
    }
    const QString debsOut = buildDir + QStringLiteral("/gui-debs");
    const QString debPath = debsOut + QStringLiteral("/wv-fixture-gui_default_1.0.0_amd64.deb");
    if (!QFileInfo(debPath).isFile()) {
        QProcess p;
        p.start(QStringLiteral("python3"), {
            sourceDir + QStringLiteral("/tests/fixtures/build_test_deb.py"),
            QStringLiteral("--exe"), exeX86,
            QStringLiteral("--output-dir"), debsOut,
            QStringLiteral("--layout"), QStringLiteral("default"),
        });
        QVERIFY(p.waitForFinished(60000));
        QCOMPARE(p.exitCode(), 0);
    }

    wv::I18n::instance().setLanguage(wv::UiLanguage::ZhCN);
    wv::MainWindow win(profilesDir);
    QString err;
    QVERIFY2(win.analyzeInputPath(debPath, &err), qPrintable(err));
    QCOMPARE(win.entryComboCount(), 1);

    const int fullCases = win.caseTreeModel()->totalCaseCount();
    QCOMPARE(fullCases, 9); // 6 L0 + 3 LOW Utility cases
    const QString summaryBefore = win.summaryBannerText();
    QVERIFY(summaryBefore.contains(QStringLiteral("9")));

    // Count visible leaf cases through proxy before filtering
    auto countVisibleLeaves = [&]() {
        int cnt = 0;
        auto *proxy = win.filterProxy();
        for (int r = 0; r < proxy->rowCount(); ++r) {
            cnt += proxy->rowCount(proxy->index(r, 0));
        }
        return cnt;
    };
    QCOMPARE(countVisibleLeaves(), 9);

    // Filter to P0 only -> visible rows shrink to 4, but model total & summary banner remain 9!
    win.filterProxy()->setSeverityFilter(static_cast<int>(wv::Severity::P0));
    QCOMPARE(countVisibleLeaves(), 4);
    QCOMPARE(win.caseTreeModel()->totalCaseCount(), 9);
    QCOMPARE(win.summaryBannerText(), summaryBefore);

    // Filter to P3 only -> 1 case (TC-UTL-003)
    win.filterProxy()->setSeverityFilter(static_cast<int>(wv::Severity::P3));
    QCOMPARE(countVisibleLeaves(), 1);
    // Required Only + P3 -> 0 (TC-UTL-003 is optional)
    win.filterProxy()->setRequiredOnly(true);
    QCOMPARE(countVisibleLeaves(), 0);

    // Reset filters -> all 9 restored
    win.filterProxy()->setSeverityFilter(-1);
    win.filterProxy()->setRequiredOnly(false);
    QCOMPARE(countVisibleLeaves(), 9);
}

void TestGuiWorkbench::testHighIntensityAiGuard() {
    const QString profilesDir = QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles");
    wv::MainWindow win(profilesDir);
    win.setAiModeEnabled(false);
    win.setSelectedIntensity(wv::Intensity::High);

    QString reason;
    QVERIFY(!win.validateStartPreconditions(&reason));
    QVERIFY(!reason.isEmpty());

    // Enabling AI satisfies the intensity-AI constraint (still requires input path)
    win.setAiModeEnabled(true);
    QVERIFY(!win.validateStartPreconditions(&reason));
    QVERIFY(!reason.contains(QStringLiteral("AI")));
}

void TestGuiWorkbench::testParityCompareWidget() {
    QTemporaryDir td;
    QVERIFY(td.isValid());

    auto writeRun = [&](const QString &name, wv::CaseStatus st) -> QString {
        const QString dir = td.filePath(name);
        wv::RunResult r;
        r.runId = name;
        r.entryId = QStringLiteral("app");
        r.manifest.inputSha256 = QStringLiteral("deadbeef1234");
        r.plan.appProfile = QStringLiteral("PROFILE_UTILITY_TOOL");
        r.plan.templateVersion = QStringLiteral("0.2");
        r.telemetry.firstReadyMs = 1000;
        wv::CaseResult cr;
        cr.caseId = QStringLiteral("BASE-02");
        cr.name = QStringLiteral("Ready");
        cr.severity = wv::Severity::P0;
        cr.status = st;
        r.cases = {cr};
        r.summary = wv::ResultAggregator::aggregate(r);
        QString err;
        if (!wv::ReportWriter::publish(dir, r, &err)) return {};
        return dir;
    };

    const QString dirA = writeRun(QStringLiteral("gui-cmp-a"), wv::CaseStatus::Fail);
    const QString dirB = writeRun(QStringLiteral("gui-cmp-b"), wv::CaseStatus::Pass);
    QVERIFY(!dirA.isEmpty() && !dirB.isEmpty());

    wv::MainWindow win(QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles"));
    win.parityWidget()->setRunDirs(dirA, dirB);
    QString err;
    QVERIFY2(win.parityWidget()->runComparisonNow(&err), qPrintable(err));
    QVERIFY(win.parityWidget()->lastReport().functionalComparable);
    QCOMPARE(win.parityWidget()->lastReport().firstDivergenceCaseId, QStringLiteral("BASE-02"));
}

QTEST_MAIN(TestGuiWorkbench)
#include "test_gui_workbench.moc"
