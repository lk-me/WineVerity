#include "display/display_driver.h"
#include "i18n/i18n.h"
#include "main_window.h"
#include "report/report_writer.h"
#include "theme/app_icon.h"
#include "theme/apple_theme.h"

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
    void testAppleThemeIconAndRegressionSpecPanel();
    void testDeepSeekApiKeyConfigAndButtonSummary();
    void testAsyncAnalyzeProgressBarAndNonBlockingCancel();
    void testHtmlAndMarkdownToPdfExport();
    void testAiCaseStudioAnd3000PlusTreeScale();
    void testReview7Batch0SevenStatesAndPrimaryMetrics();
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

void TestGuiWorkbench::testAppleThemeIconAndRegressionSpecPanel() {
    // 1. Auto-generated Apple squircle icon must have transparent corners & crisp opaque glass body
    const QImage icon256 = wv::AppIcon::renderImage(256);
    QCOMPARE(icon256.width(), 256);
    QCOMPARE(icon256.height(), 256);
    QCOMPARE(qAlpha(icon256.pixel(0, 0)), 0);
    QCOMPARE(qAlpha(icon256.pixel(255, 255)), 0);
    QCOMPARE(qAlpha(icon256.pixel(128, 128)), 255);
    QVERIFY(!wv::AppIcon::applicationIcon().isNull());

    // 2. Apple Light / Dark live appearance switch & sidebar navigation across all 5 pages
    const QString profilesDir = QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles");
    wv::AppleTheme::instance().setAppearance(wv::AppleAppearance::Light);
    wv::MainWindow win(profilesDir);
    QVERIFY(!win.styleSheet().isEmpty());
    QVERIFY(win.styleSheet().contains(QStringLiteral("#F5F5F7")));

    wv::AppleTheme::instance().setAppearance(wv::AppleAppearance::Dark);
    QVERIFY(win.styleSheet().contains(QStringLiteral("#1C1C1E")));
    wv::AppleTheme::instance().setAppearance(wv::AppleAppearance::Light);

    for (int page = 0; page < 5; ++page) {
        win.selectWorkspacePage(page, false);
        QCOMPARE(win.activeWorkspacePage(), page);
    }

    // 3. Regression & Wine-Trace panel executes select-regression cleanly and renders structured JSON
    QTemporaryDir td;
    QVERIFY(td.isValid());
    QVERIFY(win.regressionSpecWidget() != nullptr);
    win.regressionSpecWidget()->setRegressionRepoDir(td.path());
    win.regressionSpecWidget()->setChangedFilesText(QStringLiteral("dlls/user32/menu.c"));
    QString err;
    QVERIFY2(win.regressionSpecWidget()->runChangeSelectionNow(&err), qPrintable(err));
    QVERIFY(win.regressionSpecWidget()->outputLogText().contains(QStringLiteral("user32")));
    QVERIFY(win.regressionSpecWidget()->outputLogText().contains(QStringLiteral("escalation_required")));
}

void TestGuiWorkbench::testDeepSeekApiKeyConfigAndButtonSummary() {
    const QString profilesDir = QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles");
    qputenv("WINEVERITY_IGNORE_SAVED_AI_CONFIG", "1");
    wv::I18n::instance().setLanguage(wv::UiLanguage::ZhCN);
    wv::MainWindow win(profilesDir);

    // Default unconfigured GUI preset is DeepSeek (deepseek-flash) without a key
    QCOMPARE(win.aiConfig().providerId, QStringLiteral("deepseek"));
    QCOMPARE(win.aiConfig().endpoint, QStringLiteral("https://api.deepseek.com/v1"));
    QCOMPARE(win.aiConfig().model, QStringLiteral("deepseek-flash"));
    QVERIFY(win.aiConfig().shouldSendVisionImage());
    QVERIFY2(win.aiConfigButtonText().contains(QStringLiteral("DeepSeek")), qPrintable(win.aiConfigButtonText()));
    QVERIFY2(win.aiConfigButtonText().contains(QStringLiteral("未填 Key")), qPrintable(win.aiConfigButtonText()));

    // Configure DeepSeek API key -> button immediately shows Key Ready and never exposes raw key!
    wv::AiConfig ds = wv::AiConfig::fromProviderPreset(QStringLiteral("deepseek"));
    ds.apiKey = QStringLiteral("sk-gui-deepseek-secret-1234567890abcd");
    win.setAiConfig(ds);
    QVERIFY2(win.aiConfigButtonText().contains(QStringLiteral("已配 Key")), qPrintable(win.aiConfigButtonText()));
    QVERIFY(!win.aiConfigButtonText().contains(ds.apiKey));

    // Live bilingual switch updates button badge cleanly
    wv::I18n::instance().setLanguage(wv::UiLanguage::EnUS);
    QVERIFY2(win.aiConfigButtonText().contains(QStringLiteral("DeepSeek")), qPrintable(win.aiConfigButtonText()));
    QVERIFY2(win.aiConfigButtonText().contains(QStringLiteral("Key Ready")), qPrintable(win.aiConfigButtonText()));
    wv::I18n::instance().setLanguage(wv::UiLanguage::ZhCN);
    qunsetenv("WINEVERITY_IGNORE_SAVED_AI_CONFIG");
}

void TestGuiWorkbench::testAsyncAnalyzeProgressBarAndNonBlockingCancel() {
    const QString sourceDir = QStringLiteral(WV_SOURCE_DIR);
    const QString buildDir = QStringLiteral(WV_BUILD_DIR);
    const QString profilesDir = sourceDir + QStringLiteral("/profiles");
    const QString debPath = buildDir + QStringLiteral("/gui-debs/wv-fixture-gui_default_1.0.0_amd64.deb");
    QVERIFY2(QFileInfo(debPath).isFile(), qPrintable(debPath));

    qputenv("WINEVERITY_IGNORE_SAVED_AI_CONFIG", "1");
    wv::I18n::instance().setLanguage(wv::UiLanguage::ZhCN);
    wv::MainWindow win(profilesDir);

    // 1. startAnalyzeAsync returns immediately without blocking the UI thread and displays live progress
    QElapsedTimer startTimer;
    startTimer.start();
    win.startAnalyzeAsync(debPath);
    QVERIFY2(startTimer.elapsed() < 500, "startAnalyzeAsync must not block the GUI thread");
    QVERIFY(win.isAnalyzingTask());
    QVERIFY(win.isProgressStripVisible());
    QVERIFY(!win.progressStatusText().isEmpty());

    QElapsedTimer waitTimer;
    waitTimer.start();
    while (win.isAnalyzingTask() && waitTimer.elapsed() < 15000) {
        QCoreApplication::processEvents();
        QThread::msleep(15);
    }
    QVERIFY(!win.isAnalyzingTask());
    QVERIFY(!win.isProgressStripVisible());
    QCOMPARE(win.entryComboCount(), 1);
    QVERIFY(win.startButton()->isEnabled());

    // 2. Cancelling an async analysis cleans up smoothly without hanging
    win.startAnalyzeAsync(debPath);
    win.cancelAnalyzeForTesting();
    waitTimer.restart();
    while (win.isAnalyzingTask() && waitTimer.elapsed() < 15000) {
        QCoreApplication::processEvents();
        QThread::msleep(15);
    }
    QVERIFY(!win.isAnalyzingTask());
    QVERIFY(!win.isProgressStripVisible());
    qunsetenv("WINEVERITY_IGNORE_SAVED_AI_CONFIG");
}

void TestGuiWorkbench::testHtmlAndMarkdownToPdfExport() {
    const QString profilesDir = QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles");
    const QString buildDir = QStringLiteral(WV_BUILD_DIR);
    qputenv("WINEVERITY_IGNORE_SAVED_AI_CONFIG", "1");
    wv::I18n::instance().setLanguage(wv::UiLanguage::ZhCN);
    wv::MainWindow win(profilesDir);

    QTemporaryDir td;
    QVERIFY(td.isValid());

    wv::RunOutcome out;
    out.published = true;
    out.reportDir = td.filePath(QStringLiteral("rep"));
    out.result.runId = QStringLiteral("pdf-export-demo");
    out.result.appName = QStringLiteral("Microsoft Office 2024 测试");
    out.result.appVersion = QStringLiteral("16.0.17928");
    out.result.entryId = QStringLiteral("word");
    out.result.runStatus = wv::RunStatus::Completed;
    out.result.cleanupStatus = wv::CleanupStatus::Ok;
    wv::CaseResult cr;
    cr.caseId = QStringLiteral("BASE-01");
    cr.name = QStringLiteral("沙箱准备与入口校验");
    cr.severity = wv::Severity::P0;
    cr.status = wv::CaseStatus::Pass;
    cr.durationMs = 210;
    out.result.cases.append(cr);
    out.result.summary = wv::ResultAggregator::aggregate(out.result);

    win.applyRunOutcome(out);

    // 1. Export HTML
    const QString htmlPath = td.filePath(QStringLiteral("report.html"));
    QString err;
    QVERIFY2(win.exportLastReportToHtml(htmlPath, &err), qPrintable(err));
    QFile hf(htmlPath);
    QVERIFY(hf.open(QIODevice::ReadOnly));
    const QString htmlText = QString::fromUtf8(hf.readAll());
    QVERIFY(htmlText.contains(QStringLiteral("<!DOCTYPE html>")));
    QVERIFY(htmlText.contains(QStringLiteral("Microsoft Office 2024 测试")));
    QVERIFY(htmlText.contains(QStringLiteral("BASE-01")));

    // 2. Export PDF directly from last outcome
    const QString pdfPath = td.filePath(QStringLiteral("report.pdf"));
    QVERIFY2(win.exportLastReportToPdf(pdfPath, &err), qPrintable(err));
    QFile pf(pdfPath);
    QVERIFY(pf.open(QIODevice::ReadOnly));
    QVERIFY(pf.size() > 1024);
    QCOMPARE(pf.read(5), QByteArray("%PDF-"));
    pf.close();

    // 3. Convert arbitrary Markdown file to PDF via GUI hook
    const QString mdSrc = td.filePath(QStringLiteral("custom_notes.md"));
    {
        QFile mf(mdSrc);
        QVERIFY(mf.open(QIODevice::WriteOnly));
        mf.write("# 自定义 Markdown 转 PDF 验证\n\n| 列A | 列B |\n|---|---|\n| 1 | PASS |\n\n> 支持中文表格与代码块\n");
    }
    const QString pdfFromMd = td.filePath(QStringLiteral("custom_notes.pdf"));
    QVERIFY2(win.convertMarkdownFileToPdf(mdSrc, pdfFromMd, &err), qPrintable(err));
    QFile pf2(pdfFromMd);
    QVERIFY(pf2.open(QIODevice::ReadOnly));
    QVERIFY(pf2.size() > 1024);
    QCOMPARE(pf2.read(5), QByteArray("%PDF-"));
    pf2.close();

    // 4. Verify headless CLI `md2pdf` works even with DISPLAY cleared
    const QString cliBin = buildDir + QStringLiteral("/src/cli/wineverity-cli");
    if (QFileInfo(cliBin).isExecutable()) {
        const QString cliPdf = td.filePath(QStringLiteral("cli_headless.pdf"));
        QProcess proc;
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.remove(QStringLiteral("DISPLAY"));
        env.remove(QStringLiteral("QT_QPA_PLATFORM"));
        proc.setProcessEnvironment(env);
        proc.start(cliBin, {QStringLiteral("md2pdf"), mdSrc, cliPdf, QStringLiteral("--json")});
        QVERIFY(proc.waitForFinished(20000));
        QCOMPARE(proc.exitCode(), 0);
        QFile pf3(cliPdf);
        QVERIFY(pf3.open(QIODevice::ReadOnly));
        QVERIFY(pf3.size() > 1024);
        QCOMPARE(pf3.read(5), QByteArray("%PDF-"));
    }

    qunsetenv("WINEVERITY_IGNORE_SAVED_AI_CONFIG");
}

void TestGuiWorkbench::testAiCaseStudioAnd3000PlusTreeScale() {
    qputenv("WINEVERITY_IGNORE_SAVED_AI_CONFIG", "1");
    const QString profilesDir = QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles");
    wv::MainWindow win(profilesDir);

    // Verify new page 5 (AI Doc & Case Studio) is reachable alongside pages 0..4
    QVERIFY(win.aiCaseStudioWidget() != nullptr);
    win.selectWorkspacePage(5, false);
    QCOMPARE(win.activeWorkspacePage(), 5);
    win.selectWorkspacePage(0, false);

    // Load 3,200 post-login discovered cases into CaseTreeModel & verify fast search for "插入列"
    QList<wv::TestCaseSpec> bigCatalog;
    bigCatalog.reserve(3200);
    for (int i = 0; i < 3200; ++i) {
        wv::TestCaseSpec tc;
        tc.caseId = QStringLiteral("TC-UI-SCALE-%1").arg(i + 1, 4, 10, QLatin1Char('0'));
        tc.name = (i % 40 == 0)
            ? QStringLiteral("[插入] 控件直达交互验证：插入 > 表格 > 插入列 #%1").arg(i)
            : QStringLiteral("[开始] 功能区控件交互验证：按钮 #%1").arg(i);
        tc.category = (i % 3 == 0) ? wv::CategoryId::Render : wv::CategoryId::Interaction;
        tc.severity = (i % 5 == 0) ? wv::Severity::P1 : wv::Severity::P2;
        tc.required = false;
        tc.intensity = wv::Intensity::Low;
        tc.source = wv::CaseSource::AiRuntimeExpanded;
        bigCatalog.append(tc);
    }

    QElapsedTimer t;
    t.start();
    win.caseTreeModel()->appendCatalogCases(bigCatalog);
    const qint64 loadMs = t.elapsed();
    QCOMPARE(win.caseTreeModel()->totalCaseCount(), 3200);
    QCOMPARE(win.caseTreeModel()->catalogedOnlyCount(), 3200);
    QVERIFY2(loadMs < 1500, qPrintable(QStringLiteral("3200-case model load took too long: %1 ms").arg(loadMs)));

    // Verify filter finds "插入列" accurately across 3,200 rows
    win.filterProxy()->setSearchText(QStringLiteral("插入列"));
    int matchedRows = 0;
    for (int catRow = 0; catRow < win.filterProxy()->rowCount(); ++catRow) {
        matchedRows += win.filterProxy()->rowCount(win.filterProxy()->index(catRow, 0));
    }
    QCOMPARE(matchedRows, 80); // 3200 / 40 = 80
    win.filterProxy()->setSearchText(QString());

    qunsetenv("WINEVERITY_IGNORE_SAVED_AI_CONFIG");
}

void TestGuiWorkbench::testReview7Batch0SevenStatesAndPrimaryMetrics() {
    qputenv("WINEVERITY_IGNORE_SAVED_AI_CONFIG", "1");
    wv::I18n::instance().setLanguage(wv::UiLanguage::ZhCN);
    const QString profilesDir = QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles");
    wv::MainWindow win(profilesDir);

    // 1. Status filter dropdown MUST expose all 7 statuses + N/A
    QComboBox *statusCombo = win.statusFilterCombo();
    QVERIFY(statusCombo != nullptr);
    QSet<int> filterValues;
    for (int i = 0; i < statusCombo->count(); ++i) {
        filterValues.insert(statusCombo->itemData(i).toInt());
    }
    QVERIFY(filterValues.contains(static_cast<int>(wv::CaseStatus::Pass)));
    QVERIFY(filterValues.contains(static_cast<int>(wv::CaseStatus::Fail)));
    QVERIFY(filterValues.contains(static_cast<int>(wv::CaseStatus::DispatchedUnverified)));
    QVERIFY(filterValues.contains(static_cast<int>(wv::CaseStatus::Blocked)));
    QVERIFY(filterValues.contains(static_cast<int>(wv::CaseStatus::NotSupported)));
    QVERIFY(filterValues.contains(static_cast<int>(wv::CaseStatus::EnvBlocked)));
    QVERIFY(filterValues.contains(static_cast<int>(wv::CaseStatus::Skip)));
    QVERIFY(filterValues.contains(static_cast<int>(wv::CaseStatus::NotApplicable)));

    // 2. Apply a Schema 0.3 RunOutcome containing all 7 statuses and verify CaseTreeModel filtering & line-1 primary metrics
    wv::RunOutcome out;
    out.published = true;
    out.reportDir = QStringLiteral("/tmp/mock_r7_gui");
    out.result.runId = QStringLiteral("gui_r7_7states");
    out.result.runStatus = wv::RunStatus::Completed;
    out.result.cleanupStatus = wv::CleanupStatus::Ok;

    const QList<QPair<QString, wv::CaseStatus>> rows = {
        {QStringLiteral("TC-1"), wv::CaseStatus::Pass},
        {QStringLiteral("TC-2"), wv::CaseStatus::Fail},
        {QStringLiteral("TC-3"), wv::CaseStatus::DispatchedUnverified},
        {QStringLiteral("TC-4"), wv::CaseStatus::Blocked},
        {QStringLiteral("TC-5"), wv::CaseStatus::NotSupported},
        {QStringLiteral("TC-6"), wv::CaseStatus::EnvBlocked},
        {QStringLiteral("TC-7"), wv::CaseStatus::Skip},
    };
    for (const auto &p : rows) {
        wv::CaseResult cr;
        cr.caseId = p.first;
        cr.name = QStringLiteral("Case ") + p.first;
        cr.category = wv::CategoryId::Interaction;
        cr.severity = wv::Severity::P1;
        cr.status = p.second;
        if (p.second == wv::CaseStatus::Pass) {
            cr.dispatchStatus = wv::DispatchStatus::Dispatched;
            cr.verificationStatus = wv::VerificationStatus::Verified;
            cr.assertionsPassed = 1;
            cr.durationMs = 120;
            cr.evidencePaths = QStringList{QStringLiteral("assets/ev.png")};
        } else if (p.second == wv::CaseStatus::Fail) {
            cr.assertionsFailed = 1;
        } else {
            cr.reasonCode = QStringLiteral("REASON_") + wv::toString(p.second);
        }
        out.result.cases.append(cr);
    }
    out.result.summary = wv::ResultAggregator::aggregate(out.result);
    win.applyRunOutcome(out);

    // Verify filtering for each new status returns exactly 1 matching row
    for (wv::CaseStatus st : {wv::CaseStatus::DispatchedUnverified, wv::CaseStatus::NotSupported, wv::CaseStatus::EnvBlocked}) {
        win.filterProxy()->setStatusFilter(static_cast<int>(st));
        int visible = 0;
        for (int r = 0; r < win.filterProxy()->rowCount(); ++r) {
            visible += win.filterProxy()->rowCount(win.filterProxy()->index(r, 0));
        }
        QCOMPARE(visible, 1);
    }
    win.filterProxy()->setStatusFilter(-1);

    // 3. Summary banner MUST prominently display primary metrics: 实际执行率 & 有效验证率
    const QString bannerZh = win.summaryBannerText();
    QVERIFY2(bannerZh.contains(QStringLiteral("实际执行")), qPrintable(bannerZh));
    QVERIFY2(bannerZh.contains(QStringLiteral("有效验证")), qPrintable(bannerZh));
    QVERIFY2(bannerZh.contains(QStringLiteral("2/7")), qPrintable(bannerZh));

    wv::I18n::instance().setLanguage(wv::UiLanguage::EnUS);
    const QString bannerEn = win.summaryBannerText();
    QVERIFY2(bannerEn.contains(QStringLiteral("Actual Exec")), qPrintable(bannerEn));
    QVERIFY2(bannerEn.contains(QStringLiteral("Verified")), qPrintable(bannerEn));
    wv::I18n::instance().setLanguage(wv::UiLanguage::ZhCN);

    qunsetenv("WINEVERITY_IGNORE_SAVED_AI_CONFIG");
}

QTEST_MAIN(TestGuiWorkbench)
#include "test_gui_workbench.moc"
