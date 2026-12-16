#include "display/display_driver.h"
#include "i18n/i18n.h"
#include "main_window.h"
#include "report/report_writer.h"

#include <QtTest/QtTest>
#include <QFileInfo>
#include <QProcess>
#include <QTemporaryDir>
#include <QThread>

#include <atomic>

class TestGuiWorkbench : public QObject {
    Q_OBJECT

private slots:
    void testBilingualHotSwitching();
    void testAnalyzeAndSeverityTreeFilteringPreservesDenominators();
    void testHighIntensityAiGuard();
    void testParityCompareWidget();
    void testG2_GuiDisplaysFrozenEarlyStopCoverage();
    void testG3_GuiPublishFailureShowsWarningNeverSaved();
    void testBatch4_GenerationFilterRejectsStaleCallbacks();
    void testBatch4_CloseEventCancelsAndWaitsForBackgroundRun();
    void testT2_FirstImportEnablesStartButtonAndRealClickStartsRun();
    void testM2_AiConfigAndHighModeStartInWorkbench();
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

void TestGuiWorkbench::testG2_GuiDisplaysFrozenEarlyStopCoverage() {
    wv::I18n::instance().setLanguage(wv::UiLanguage::ZhCN);
    wv::MainWindow win(QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles"));

    wv::RunOutcome out;
    out.published = true;
    out.reportDir = QStringLiteral("/tmp/mock-g2-gui");
    out.result.runId = QStringLiteral("g2-gui-early");
    out.result.runStatus = wv::RunStatus::Blocked;
    out.result.cleanupStatus = wv::CleanupStatus::Ok;

    for (int i = 1; i <= 10; ++i) {
        wv::TestCaseSpec sp;
        sp.caseId = QStringLiteral("FP-%1").arg(i, 2, 10, QLatin1Char('0'));
        sp.name = QStringLiteral("Planned Case %1").arg(i);
        sp.category = (i <= 5) ? wv::CategoryId::Lifecycle : wv::CategoryId::Interaction;
        sp.severity = (i <= 2) ? wv::Severity::P0 : wv::Severity::P1;
        sp.required = true;
        sp.source = wv::CaseSource::Fixed;
        out.result.plan.cases.append(sp);
    }
    wv::CaseResult first;
    first.caseId = QStringLiteral("FP-01");
    first.status = wv::CaseStatus::Pass;
    first.assertionsPassed = 1;
    out.result.cases.append(first);
    wv::ResultAggregator::reconcileWithFrozenPlan(&out.result);
    out.result.summary = wv::ResultAggregator::aggregate(out.result);

    win.applyRunOutcome(out);
    QCOMPARE(win.caseTreeModel()->totalCaseCount(), 10);
    const QString banner = win.summaryBannerText();
    QVERIFY2(banner.contains(QStringLiteral("1/1 (100.0%)")), qPrintable(banner));
    QVERIFY2(banner.contains(QStringLiteral("1/10 (10.0%)")), qPrintable(banner));
    QVERIFY2(banner.contains(QStringLiteral("INCOMPLETE")) || banner.contains(QStringLiteral("未完成")), qPrintable(banner));
}

void TestGuiWorkbench::testG3_GuiPublishFailureShowsWarningNeverSaved() {
    const QString profilesDir = QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles");
    wv::RunOutcome failedPub;
    failedPub.published = false;
    failedPub.reportDir = QStringLiteral("/nonexistent/blocked_file/run_001");
    failedPub.publishError = QStringLiteral("Path exists and is not a directory: /nonexistent/blocked_file/run_001");
    failedPub.result.runId = QStringLiteral("run_001");
    failedPub.result.runStatus = wv::RunStatus::Error;
    failedPub.result.cleanupStatus = wv::CleanupStatus::NotNeeded;
    failedPub.result.missingRequiredEvidence = true;
    failedPub.result.summary = wv::ResultAggregator::aggregate(failedPub.result);

    // Chinese UI check
    wv::I18n::instance().setLanguage(wv::UiLanguage::ZhCN);
    wv::MainWindow win(profilesDir);
    win.applyRunOutcome(failedPub);
    const QString zhStatus = win.lastStatusMessage();
    QVERIFY2(zhStatus.contains(QStringLiteral("发布失败")), qPrintable(zhStatus));
    QVERIFY2(zhStatus.contains(failedPub.publishError), qPrintable(zhStatus));
    QVERIFY2(!zhStatus.contains(QStringLiteral("已留存")), qPrintable(zhStatus));
    QVERIFY2(!zhStatus.contains(QStringLiteral("已保存")), qPrintable(zhStatus));
    QVERIFY2(win.summaryBannerText().contains(QStringLiteral("发布失败")), qPrintable(win.summaryBannerText()));
    QVERIFY2(win.reportViewText().contains(QStringLiteral("发布失败")), qPrintable(win.reportViewText()));

    // English UI check
    wv::I18n::instance().setLanguage(wv::UiLanguage::EnUS);
    win.applyRunOutcome(failedPub);
    const QString enStatus = win.lastStatusMessage();
    QVERIFY2(enStatus.contains(QStringLiteral("Report publish failed")), qPrintable(enStatus));
    QVERIFY2(enStatus.contains(failedPub.publishError), qPrintable(enStatus));
    QVERIFY2(!enStatus.contains(QStringLiteral("Report saved")), qPrintable(enStatus));
    QVERIFY2(win.summaryBannerText().contains(QStringLiteral("UNPUBLISHED")), qPrintable(win.summaryBannerText()));
}

namespace {

class BlockingCloseTestDriver : public wv::IDisplayDriver {
public:
    BlockingCloseTestDriver(std::atomic<bool> *startedFlag, std::atomic<bool> *stoppedFlag)
        : m_startedFlag(startedFlag), m_stoppedFlag(stoppedFlag) {}

    QString driverName() const override { return QStringLiteral("mock_blocking_gui"); }
    QStringList capabilities() const override {
        return {QStringLiteral("display_capture"), QStringLiteral("window_match"),
                QStringLiteral("window_control"), QStringLiteral("window_ping"),
                QStringLiteral("keyboard")};
    }
    bool start(int, int, QString *) override {
        m_running = true;
        if (m_startedFlag) m_startedFlag->store(true);
        return true;
    }
    void stop() override {
        m_running = false;
        if (m_stoppedFlag) m_stoppedFlag->store(true);
    }
    bool isRunning() const override { return m_running; }
    QString displayName() const override { return QStringLiteral(":99"); }
    QString xauthFile() const override { return {}; }
    QList<wv::WindowInfo> listWindows() override {
        // Keep waiting until cancelFlag stops the runner
        QThread::msleep(20);
        return {};
    }
    QImage captureScreen() override { return QImage(400, 300, QImage::Format_RGB32); }
    QImage captureWindow(quint64) override { return QImage(400, 300, QImage::Format_RGB32); }
    bool sendClick(int, int, int = 1) override { return true; }
    bool sendKeySym(quint32) override { return true; }
    bool sendKeyDown(quint32) override { return true; }
    bool sendKeyUp(quint32) override { return true; }
    void releaseAllKeys() override {}
    bool activateWindow(quint64) override { return true; }
    bool closeWindow(quint64) override { return true; }
    bool pingWindow(quint64, int, int * = nullptr) override { return true; }

private:
    bool m_running = false;
    std::atomic<bool> *m_startedFlag = nullptr;
    std::atomic<bool> *m_stoppedFlag = nullptr;
};

} // namespace

void TestGuiWorkbench::testBatch4_GenerationFilterRejectsStaleCallbacks() {
    const QString profilesDir = QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles");
    wv::MainWindow win(profilesDir);

    wv::TestPlan plan;
    wv::TestCaseSpec sp;
    sp.caseId = QStringLiteral("BASE-01");
    sp.name = QStringLiteral("Install");
    sp.category = wv::CategoryId::Lifecycle;
    sp.severity = wv::Severity::P0;
    sp.required = true;
    plan.cases.append(sp);
    win.caseTreeModel()->loadPlan(plan);

    const quint64 curGen = win.activeRunGeneration();
    wv::CaseResult staleFail;
    staleFail.caseId = QStringLiteral("BASE-01");
    staleFail.status = wv::CaseStatus::Fail;
    staleFail.reasonCode = QStringLiteral("STALE_EVENT");

    // Stale generation (curGen + 99 or older) MUST be rejected
    QVERIFY(!win.applyCaseUpdateForGeneration(curGen + 99, staleFail));

    // Current generation is accepted
    wv::CaseResult currentPass;
    currentPass.caseId = QStringLiteral("BASE-01");
    currentPass.status = wv::CaseStatus::Pass;
    QVERIFY(win.applyCaseUpdateForGeneration(curGen, currentPass));
}

void TestGuiWorkbench::testBatch4_CloseEventCancelsAndWaitsForBackgroundRun() {
    const QString sourceDir = QStringLiteral(WV_SOURCE_DIR);
    const QString buildDir = QStringLiteral(WV_BUILD_DIR);
    const QString profilesDir = sourceDir + QStringLiteral("/profiles");
    const QString debsOut = buildDir + QStringLiteral("/gui-debs");
    const QString debPath = debsOut + QStringLiteral("/wv-fixture-gui_default_1.0.0_amd64.deb");
    QVERIFY2(QFileInfo(debPath).isFile(), qPrintable(debPath));

    QTemporaryDir td;
    QVERIFY(td.isValid());
    std::atomic<bool> displayStarted{false};
    std::atomic<bool> displayStopped{false};

    wv::MainWindow win(profilesDir);
    win.setReportBaseDirForTesting(td.filePath(QStringLiteral("reports")));
    win.setDisplayFactoryForTesting([&displayStarted, &displayStopped](const QString &) -> wv::IDisplayDriver * {
        return new BlockingCloseTestDriver(&displayStarted, &displayStopped);
    });

    QString err;
    QVERIFY2(win.analyzeInputPath(debPath, &err), qPrintable(err));
    win.show();
    win.triggerStartForTesting();
    QVERIFY(win.isRunningTask());

    // Wait until background runner actually starts the display driver
    QElapsedTimer waitT;
    waitT.start();
    while (!displayStarted.load() && waitT.elapsed() < 15000) {
        QCoreApplication::processEvents();
        QThread::msleep(20);
    }
    QVERIFY2(displayStarted.load(), "Background runner did not enter display start within 15s");

    // Close window mid-run: MUST cancel, wait cleanly without deadlock, and reclaim display
    win.close();
    QVERIFY(!win.isRunningTask());
    QVERIFY(displayStopped.load());

    // After close, even callbacks targeting previous generation are rejected
    wv::CaseResult late;
    late.caseId = QStringLiteral("BASE-01");
    late.status = wv::CaseStatus::Fail;
    QVERIFY(!win.applyCaseUpdateForGeneration(win.activeRunGeneration(), late));
}

void TestGuiWorkbench::testT2_FirstImportEnablesStartButtonAndRealClickStartsRun() {
    const QString sourceDir = QStringLiteral(WV_SOURCE_DIR);
    const QString buildDir = QStringLiteral(WV_BUILD_DIR);
    const QString profilesDir = sourceDir + QStringLiteral("/profiles");
    const QString debPath = buildDir + QStringLiteral("/gui-debs/wv-fixture-gui_default_1.0.0_amd64.deb");
    QVERIFY2(QFileInfo(debPath).isFile(), qPrintable(debPath));

    QTemporaryDir td;
    QVERIFY(td.isValid());
    std::atomic<int> startCount{0};
    std::atomic<bool> startedFlag{false};
    std::atomic<bool> stoppedFlag{false};

    wv::MainWindow win(profilesDir);
    win.setReportBaseDirForTesting(td.filePath(QStringLiteral("reports_t2")));
    win.setDisplayFactoryForTesting([&](const QString &) -> wv::IDisplayDriver * {
        startCount.fetch_add(1);
        return new BlockingCloseTestDriver(&startedFlag, &stoppedFlag);
    });
    win.show();

    // 1. Fresh workbench MUST start with Start button disabled
    QVERIFY(win.startButton() != nullptr);
    QVERIFY(!win.startButton()->isEnabled());

    // 2. First import via analyzeInputPath MUST immediately enable the REAL Start button (no AI toggle!)
    QString err;
    QVERIFY2(win.analyzeInputPath(debPath, &err), qPrintable(err));
    QCOMPARE(win.entryComboCount(), 1);
    QVERIFY(win.validateStartPreconditions());
    QVERIFY2(win.startButton()->isEnabled(), "Start button remained disabled after first valid import (T2)!");

    // 3. Editing input path to unanalyzed / invalid path MUST immediately disable Start button
    win.inputLineEdit()->setText(debPath + QStringLiteral(".edited"));
    QVERIFY2(!win.startButton()->isEnabled(), "Start button must disable when input path changes without analysis");

    // 4. Re-analyzing valid deb re-enables Start button; invalid deb disables it
    const QString badDeb = td.filePath(QStringLiteral("not_a_real_pkg.deb"));
    {
        QFile bf(badDeb);
        QVERIFY(bf.open(QIODevice::WriteOnly));
        bf.write("corrupt");
    }
    QVERIFY(!win.analyzeInputPath(badDeb, &err));
    QVERIFY2(!win.startButton()->isEnabled(), "Start button must disable after failed analysis");

    QVERIFY2(win.analyzeInputPath(debPath, &err), qPrintable(err));
    QVERIFY(win.startButton()->isEnabled());

    // 5. Real mouse click on actual Start button starts the run ONCE
    QTest::mouseClick(win.startButton(), Qt::LeftButton);
    QVERIFY2(win.isRunningTask(), "Clicking enabled Start button did not start task");
    QVERIFY(!win.startButton()->isEnabled()); // Disabled while running

    QElapsedTimer waitT;
    waitT.start();
    while (!startedFlag.load() && waitT.elapsed() < 15000) {
        QCoreApplication::processEvents();
        QThread::msleep(20);
    }
    QVERIFY(startedFlag.load());
    QCOMPARE(startCount.load(), 1);

    win.close();
    QVERIFY(!win.isRunningTask());
    QVERIFY(stoppedFlag.load());
}

class GuiMockOfflineAiTransport : public wv::IAiTransport {
public:
    bool checkHealth(const wv::AiConfig &, QString *detailOut, const std::atomic<bool> *) override {
        if (detailOut) *detailOut = QStringLiteral("GUI mock offline AI");
        return false;
    }
    wv::AiRawResponse chatCompletion(const wv::AiConfig &, const QString &, const QString &,
                                     const QString &, const QByteArray &, const std::atomic<bool> *) override {
        wv::AiRawResponse r;
        r.errorCode = QStringLiteral("AI_UNAVAILABLE");
        r.errorDetail = QStringLiteral("GUI mock offline AI");
        return r;
    }
};

void TestGuiWorkbench::testM2_AiConfigAndHighModeStartInWorkbench() {
    const QString sourceDir = QStringLiteral(WV_SOURCE_DIR);
    const QString buildDir = QStringLiteral(WV_BUILD_DIR);
    const QString profilesDir = sourceDir + QStringLiteral("/profiles");
    const QString debPath = buildDir + QStringLiteral("/gui-debs/wv-fixture-gui_default_1.0.0_amd64.deb");
    QVERIFY2(QFileInfo(debPath).isFile(), qPrintable(debPath));

    QTemporaryDir td;
    QVERIFY(td.isValid());
    wv::MainWindow win(profilesDir);
    win.setReportBaseDirForTesting(td.filePath(QStringLiteral("reports_m2_gui")));

    wv::AiConfig cfg;
    cfg.endpoint = QStringLiteral("http://127.0.0.1:11434/v1");
    cfg.model = QStringLiteral("qwen2.5:7b");
    cfg.maxVisionCalls = 25;
    cfg.maxExploreDepth = 3;
    win.setAiConfig(cfg);
    QCOMPARE(win.aiConfig().model, QStringLiteral("qwen2.5:7b"));
    QCOMPARE(win.aiConfig().maxVisionCalls, 25);

    win.setAiTransportFactoryForTesting([]() { return std::make_shared<GuiMockOfflineAiTransport>(); });
    QString err;
    QVERIFY2(win.analyzeInputPath(debPath, &err), qPrintable(err));
    win.setSelectedIntensity(wv::Intensity::High);
    win.setAiModeEnabled(true);
    QVERIFY(win.startButton()->isEnabled());

    // Start HIGH run with offline AI -> must block cleanly at preflight (AI_UNAVAILABLE) and render report
    QTest::mouseClick(win.startButton(), Qt::LeftButton);
    QElapsedTimer wt;
    wt.start();
    while (win.isRunningTask() && wt.elapsed() < 15000) {
        QCoreApplication::processEvents();
        QThread::msleep(20);
    }
    QVERIFY(!win.isRunningTask());
    QVERIFY(win.summaryBannerText().contains(QStringLiteral("INCOMPLETE"))
            || win.summaryBannerText().contains(QStringLiteral("不完整")));
    QVERIFY(win.reportViewText().contains(QStringLiteral("HIGH")));
}

QTEST_MAIN(TestGuiWorkbench)
#include "test_gui_workbench.moc"
