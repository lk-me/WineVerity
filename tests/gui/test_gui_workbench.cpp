#include "display/display_driver.h"
#include "i18n/i18n.h"
#include "main_window.h"
#include "report/report_writer.h"
#include "theme/app_icon.h"
#include "theme/apple_theme.h"

#include <QtTest/QtTest>
#include <QDir>
#include <QFileInfo>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMenu>
#include <QPainter>
#include <QPixmap>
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
    void testReview7Batch3_LayoutAndQssRegressionMatrix();
    void testReview7Batch3_RunDocumentAndHistoricalReportLoading();
    void testM3_SideBySideDiffAndWindowsReplayPanel();
    void testHybridTutorialDocVideoControlsAndStudio();
    void testPersistentResultsPreservedUntilClearOrNextRun();
    void testRetestCountControlsAndFull3500Toggle();
    void testManualAnalyzeTriggerLiveProgressAndWakePersistence();
    void testProminentPhase2ReplayBannerAndCompactTriggers();
};

void TestGuiWorkbench::testBilingualHotSwitching() {
    const QString profilesDir = QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles");
    wv::I18n::instance().setLanguage(wv::UiLanguage::ZhCN);
    wv::MainWindow win(profilesDir);

    QVERIFY(win.windowTitle().contains(QStringLiteral("自动化验证工作台")));
    QCOMPARE(win.startButtonText(), QStringLiteral("开始测试"));
    QCOMPARE(win.analyzeButtonText(), QStringLiteral("开始分析"));
    QCOMPARE(win.caseTreeModel()->headerData(wv::CaseTreeModel::ColSeverity, Qt::Horizontal).toString(),
             QStringLiteral("严重程度"));

    // Switch live to English without restart
    wv::I18n::instance().setLanguage(wv::UiLanguage::EnUS);
    QVERIFY(win.windowTitle().contains(QStringLiteral("Verification Workbench")));
    QCOMPARE(win.startButtonText(), QStringLiteral("Start Test"));
    QCOMPARE(win.analyzeButtonText(), QStringLiteral("Start Analysis"));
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
    QVERIFY2(win.summaryBannerText().contains(QStringLiteral("PREFLIGHT_BLOCKED"))
                 || win.summaryBannerText().contains(QStringLiteral("预检阻断")),
             qPrintable(win.summaryBannerText()));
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

void TestGuiWorkbench::testReview7Batch3_LayoutAndQssRegressionMatrix() {
    qputenv("WINEVERITY_IGNORE_SAVED_AI_CONFIG", "1");
    const QString profilesDir = QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles");

    // U3 & U4: QSS must use embedded crisp PNG/SVG icon assets instead of CSS border triangles / decimal 1.5px borders
    for (wv::AppleAppearance app : {wv::AppleAppearance::Light, wv::AppleAppearance::Dark}) {
        const QString qss = wv::AppleTheme::buildStyleSheet(app);
        QVERIFY2(!qss.contains(QStringLiteral("border-left: 4px solid transparent")),
                 "U3: QSS still uses broken CSS border triangle for QComboBox::down-arrow!");
        QVERIFY2(!qss.contains(QStringLiteral("1.5px")),
                 "U4: QSS still contains unsupported decimal 1.5px border width!");
        QVERIFY2(qss.contains(QStringLiteral("chevron-down")),
                 "U3: QSS missing chevron-down icon for QComboBox::down-arrow!");
        QVERIFY2(qss.contains(QStringLiteral("check-white")),
                 "U4: QSS missing check-white icon for QCheckBox::indicator:checked!");
    }
    // Verify embedded RCC icon resources actually decode into non-null pixmaps (static lib Q_INIT_RESOURCE check)
    QVERIFY2(!QPixmap(QStringLiteral(":/icons/chevron-down-light.png")).isNull(), "U3: chevron-down-light.png failed to load from RCC!");
    QVERIFY2(!QPixmap(QStringLiteral(":/icons/chevron-down-dark.png")).isNull(), "U3: chevron-down-dark.png failed to load from RCC!");
    QVERIFY2(!QPixmap(QStringLiteral(":/icons/chevron-up-light.png")).isNull(), "chevron-up-light.png failed to load from RCC!");
    QVERIFY2(!QPixmap(QStringLiteral(":/icons/chevron-up-dark.png")).isNull(), "chevron-up-dark.png failed to load from RCC!");
    QVERIFY2(!QPixmap(QStringLiteral(":/icons/check-white.png")).isNull(), "U4: check-white.png failed to load from RCC!");

    // U1: Minimum window size must fit comfortably on 1280x800 and 1366x768 (<= 960x640)
    wv::I18n::instance().setLanguage(wv::UiLanguage::ZhCN);
    wv::MainWindow win(profilesDir);
    QVERIFY2(win.minimumWidth() <= 960 && win.minimumHeight() <= 640,
             qPrintable(QStringLiteral("U1: minimumSize %1x%2 exceeds 960x640!")
                            .arg(win.minimumWidth()).arg(win.minimumHeight())));

    // U8: TreeView column sizing (ColName Interactive, ColReasonEvidence Stretch)
    QCOMPARE(win.caseTreeView()->header()->sectionResizeMode(wv::CaseTreeModel::ColName), QHeaderView::Interactive);
    QCOMPARE(win.caseTreeView()->header()->sectionResizeMode(wv::CaseTreeModel::ColReasonEvidence), QHeaderView::Stretch);

    // U10: No duplicate export dropdown menu attached to main window config bar
    QVERIFY2(win.findChildren<QMenu *>().isEmpty(), "U10: Unexpected duplicate QMenu found in MainWindow!");

    // U2: Config panel is expanded on Page 0 and automatically collapses on Pages 1..5 to maximize workspace height
    win.resize(1280, 800);
    win.show();
    QApplication::processEvents();
    win.selectWorkspacePage(0, false);
    QApplication::processEvents();
    QVERIFY2(win.isConfigExpanded(), "U2: Config card should be expanded on Page 0!");
    for (int page = 1; page <= 5; ++page) {
        win.selectWorkspacePage(page, false);
        QApplication::processEvents();
        QVERIFY2(!win.isConfigExpanded(),
                 qPrintable(QStringLiteral("U2: Config card did not auto-collapse on Page %1!").arg(page)));
        QVERIFY2(win.workspaceStack()->height() >= 420,
                 qPrintable(QStringLiteral("U2: Workspace height %1px too cramped on Page %2 at 1280x800!")
                                .arg(win.workspaceStack()->height()).arg(page)));
    }
    win.selectWorkspacePage(0, false);
    QApplication::processEvents();

    // U5 & U12: Verify zero window overflow and zero truncated visible buttons across
    // 3 resolutions x 2 themes x 2 languages (and optionally export 12 screenshots if WV_GUI_SCREENSHOT_DIR is set)
    const QString shotDir = qEnvironmentVariable("WV_GUI_SCREENSHOT_DIR").trimmed();
    if (!shotDir.isEmpty()) {
        QDir().mkpath(shotDir);
    }
    const QList<QSize> resolutions = {QSize(1280, 800), QSize(1366, 768), QSize(1920, 1080)};
    for (const QSize &sz : resolutions) {
        for (wv::AppleAppearance app : {wv::AppleAppearance::Light, wv::AppleAppearance::Dark}) {
            wv::AppleTheme::instance().setAppearance(app);
            for (wv::UiLanguage lang : {wv::UiLanguage::ZhCN, wv::UiLanguage::EnUS}) {
                wv::I18n::instance().setLanguage(lang);
                win.selectWorkspacePage(0, false);
                win.resize(sz);
                win.show();
                QApplication::processEvents();
                QVERIFY2(win.width() <= sz.width() && win.height() <= sz.height(),
                         qPrintable(QStringLiteral("U1: window %1x%2 overflowed %3x%4")
                                        .arg(win.width()).arg(win.height()).arg(sz.width()).arg(sz.height())));

                // Review-7 Follow-up Item #11: At 1280px width, status dropdown MUST NOT crowd the search box into "搜···"!
                if (win.statusFilterCombo()) {
                    QVERIFY2(win.statusFilterCombo()->width() <= 185,
                             qPrintable(QStringLiteral("Item 11: status dropdown too wide (%1 px) at %2x%3 (%4)")
                                            .arg(win.statusFilterCombo()->width()).arg(sz.width()).arg(sz.height())
                                            .arg(lang == wv::UiLanguage::ZhCN ? QStringLiteral("zh") : QStringLiteral("en"))));
                    QLineEdit *searchEdit = nullptr;
                    for (QLineEdit *le : win.statusFilterCombo()->parentWidget()->findChildren<QLineEdit *>()) {
                        if (le->isVisible()) { searchEdit = le; break; }
                    }
                    QVERIFY2(searchEdit != nullptr && searchEdit->width() >= 170,
                             qPrintable(QStringLiteral("Item 11: search box clipped (width=%1 px) at %2x%3 (%4)")
                                            .arg(searchEdit ? searchEdit->width() : -1).arg(sz.width()).arg(sz.height())
                                            .arg(lang == wv::UiLanguage::ZhCN ? QStringLiteral("zh") : QStringLiteral("en"))));
                }

                // Check all 6 workspace pages for visible button text truncation AND viewport bounds
                // (guarantees no button — including Start Test & AI Config — is ever clipped or pushed off-screen!)
                for (int page = 0; page <= 5; ++page) {
                    win.selectWorkspacePage(page, false);
                    QApplication::processEvents();
                    QPushButton *expectedStartBtn = (page == 0) ? win.startButton() : win.compactStartButton();
                    QVERIFY2(expectedStartBtn != nullptr && expectedStartBtn->isVisible(),
                             qPrintable(QStringLiteral("Page %1: Start Test button missing/invisible at %2x%3 (%4)!")
                                            .arg(page).arg(sz.width()).arg(sz.height())
                                            .arg(lang == wv::UiLanguage::ZhCN ? QStringLiteral("zh") : QStringLiteral("en"))));
                    const QList<QPushButton *> buttons = win.findChildren<QPushButton *>();
                    for (QPushButton *btn : buttons) {
                        if (!btn->isVisible() || btn->text().isEmpty()) continue;
                        const int textW = btn->fontMetrics().horizontalAdvance(btn->text());
                        const int availW = btn->width() - 8;
                        QVERIFY2(textW <= availW,
                                 qPrintable(QStringLiteral("U5/U12: Page %1 button '%2' truncated at %3x%4 (%5): textW=%6 > availW=%7")
                                                .arg(page).arg(btn->text()).arg(sz.width()).arg(sz.height())
                                                .arg(lang == wv::UiLanguage::ZhCN ? QStringLiteral("zh") : QStringLiteral("en"))
                                                .arg(textW).arg(availW)));
                        const QPoint topLeft = btn->mapTo(&win, QPoint(0, 0));
                        const QPoint bottomRight = btn->mapTo(&win, QPoint(btn->width(), btn->height()));
                        QVERIFY2(topLeft.x() >= 0 && bottomRight.x() <= win.width()
                                     && topLeft.y() >= 0 && bottomRight.y() <= win.height(),
                                 qPrintable(QStringLiteral("Page %1 button '%2' clipped/off-screen at %3x%4 (%5): rect=(%6,%7)-(%8,%9) win=%3x%4")
                                                .arg(page).arg(btn->text()).arg(sz.width()).arg(sz.height())
                                                .arg(lang == wv::UiLanguage::ZhCN ? QStringLiteral("zh") : QStringLiteral("en"))
                                                .arg(topLeft.x()).arg(topLeft.y())
                                                .arg(bottomRight.x()).arg(bottomRight.y())));
                    }
                    // Also guarantee Row 2 display/intensity comboboxes show their full text without clipping
                    if (page == 0) {
                        for (QComboBox *cb : win.findChildren<QComboBox *>()) {
                            if (!cb->isVisible()) continue;
                            const QString txt = cb->currentText();
                            if (txt.contains(QLatin1String("Xvfb")) || txt.contains(QLatin1String("LOW"))
                                || txt.contains(QLatin1String("HIGH"))) {
                                const int textW = cb->fontMetrics().horizontalAdvance(txt);
                                const int availW = cb->width() - 34; // left/right padding + drop-down arrow
                                QVERIFY2(textW <= availW,
                                         qPrintable(QStringLiteral("Page 0 combo '%1' text clipped at %2x%3 (%4): textW=%5 > availW=%6")
                                                        .arg(txt).arg(sz.width()).arg(sz.height())
                                                        .arg(lang == wv::UiLanguage::ZhCN ? QStringLiteral("zh") : QStringLiteral("en"))
                                                        .arg(textW).arg(availW)));
                            }
                        }
                    }
                }

                if (!shotDir.isEmpty()) {
                    win.selectWorkspacePage(0, false);
                    QApplication::processEvents();
                    const QString fname = QStringLiteral("gui_%1x%2_%3_%4.png")
                                              .arg(sz.width()).arg(sz.height())
                                              .arg(app == wv::AppleAppearance::Dark ? QStringLiteral("dark") : QStringLiteral("light"))
                                              .arg(lang == wv::UiLanguage::ZhCN ? QStringLiteral("zh") : QStringLiteral("en"));
                    QVERIFY(win.grab().save(shotDir + QLatin1Char('/') + fname));
                }
            }
        }
    }

    // Regression: Long 64-char historical RunID loaded on compact bar (Pages 1..5) MUST NEVER push Start Test off-screen!
    {
        QTemporaryDir longRunTmp;
        QVERIFY(longRunTmp.isValid());
        const QString longDir = longRunTmp.filePath(QStringLiteral("adobe-photoshop-cs6_6_amd64_20261224T051439769Z_39936aa9"));
        QVERIFY(QDir().mkpath(longDir));
        wv::RunResult longRes;
        longRes.schemaVersion = QStringLiteral("0.3");
        longRes.runId = QStringLiteral("adobe-photoshop-cs6_6_amd64_20261224T051439769Z_39936aa9");
        longRes.appName = QStringLiteral("Adobe Photoshop CS6");
        longRes.entryId = QStringLiteral("adobe-photoshop-cs6");
        longRes.plan.appProfile = QStringLiteral("PROFILE_MEDIA_GRAPHICS");
        longRes.runStatus = wv::RunStatus::Completed;
        longRes.cleanupStatus = wv::CleanupStatus::Ok;
        longRes.summary = wv::ResultAggregator::aggregate(longRes);
        QString pubErr;
        QVERIFY2(wv::ReportWriter::publish(longDir, longRes, &pubErr), qPrintable(pubErr));
        QString openErr;
        QVERIFY2(win.openReportDirectory(longDir, &openErr), qPrintable(openErr));

        wv::I18n::instance().setLanguage(wv::UiLanguage::ZhCN);
        for (wv::AppleAppearance app : {wv::AppleAppearance::Light, wv::AppleAppearance::Dark}) {
            wv::AppleTheme::instance().setAppearance(app);
            win.resize(1280, 800);
            win.show();
            // Check Page 1 (HUD compact bar) & Page 2 (Report compact bar) & Page 5 (AI Studio compact bar)
            for (int page : {1, 2, 5}) {
                win.selectWorkspacePage(page, false);
                QApplication::processEvents();
                QVERIFY(win.compactStartButton() && win.compactStartButton()->isVisible());
                const QPoint br = win.compactStartButton()->mapTo(&win, QPoint(win.compactStartButton()->width(), win.compactStartButton()->height()));
                QVERIFY2(br.x() <= win.width() && br.y() <= win.height(),
                         qPrintable(QStringLiteral("Compact Start button pushed off-screen on page %1 with long RunID: br=(%2,%3) win=%4x%5")
                                        .arg(page).arg(br.x()).arg(br.y()).arg(win.width()).arg(win.height())));
                for (QPushButton *btn : win.findChildren<QPushButton *>()) {
                    if (!btn->isVisible() || btn->text().isEmpty()) continue;
                    const QPoint bbr = btn->mapTo(&win, QPoint(btn->width(), btn->height()));
                    QVERIFY2(bbr.x() <= win.width() && bbr.y() <= win.height(),
                             qPrintable(QStringLiteral("Long RunID page %1 button '%2' off-screen: br=(%3,%4) win=%5x%6")
                                            .arg(page).arg(btn->text()).arg(bbr.x()).arg(bbr.y()).arg(win.width()).arg(win.height())));
                }
            }
            if (!shotDir.isEmpty()) {
                win.selectWorkspacePage(2, false);
                QApplication::processEvents();
                QVERIFY(win.grab().save(shotDir + QStringLiteral("/gui_1280x800_%1_zh_compact_longrun.png")
                                                      .arg(app == wv::AppleAppearance::Dark ? QStringLiteral("dark") : QStringLiteral("light"))));
                win.selectWorkspacePage(0, false);
                win.setAiModeEnabled(true);
                win.setSelectedIntensity(wv::Intensity::High);
                QApplication::processEvents();
                QVERIFY(win.grab().save(shotDir + QStringLiteral("/gui_1280x800_%1_zh_ai_high.png")
                                                      .arg(app == wv::AppleAppearance::Dark ? QStringLiteral("dark") : QStringLiteral("light"))));
                win.setAiModeEnabled(false);
                win.setSelectedIntensity(wv::Intensity::Low);
            }
        }
    }
    wv::I18n::instance().setLanguage(wv::UiLanguage::ZhCN);
    wv::AppleTheme::instance().setAppearance(wv::AppleAppearance::Light);
    qunsetenv("WINEVERITY_IGNORE_SAVED_AI_CONFIG");
}

void TestGuiWorkbench::testReview7Batch3_RunDocumentAndHistoricalReportLoading() {
    qputenv("WINEVERITY_IGNORE_SAVED_AI_CONFIG", "1");
    const QString profilesDir = QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles");

    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString reportsRoot = tmp.filePath(QStringLiteral("reports"));
    QDir().mkpath(reportsRoot);

    // 1. Build a Legacy Schema 0.2 report fixture mirroring real Excel ae6e3c0b (8 PASS + 171 SKIP = 179 total)
    const QString legacyDir = reportsRoot + QStringLiteral("/run_legacy_ae6e3c0b");
    QDir().mkpath(legacyDir);
    QJsonObject legacyRoot;
    legacyRoot[QStringLiteral("schema_version")] = QStringLiteral("0.2");
    legacyRoot[QStringLiteral("run_id")] = QStringLiteral("run-20261218-ae6e3c0b");
    legacyRoot[QStringLiteral("app_name")] = QStringLiteral("Microsoft Excel 2024");
    legacyRoot[QStringLiteral("entry_id")] = QStringLiteral("excel");
    legacyRoot[QStringLiteral("app_profile")] = QStringLiteral("PROFILE_OFFICE");
    legacyRoot[QStringLiteral("run_status")] = QStringLiteral("COMPLETED");
    legacyRoot[QStringLiteral("cleanup_status")] = QStringLiteral("OK");
    QJsonArray legacyCases;
    for (int i = 0; i < 8; ++i) {
        QJsonObject c;
        c[QStringLiteral("case_id")] = QStringLiteral("BASE-0%1").arg(i + 1);
        c[QStringLiteral("name")] = QStringLiteral("Core check %1").arg(i + 1);
        c[QStringLiteral("category")] = QStringLiteral("LIFECYCLE");
        c[QStringLiteral("severity")] = QStringLiteral("P0");
        c[QStringLiteral("required")] = true;
        c[QStringLiteral("source")] = QStringLiteral("FIXED");
        c[QStringLiteral("status")] = QStringLiteral("PASS");
        c[QStringLiteral("duration_ms")] = 1500;
        c[QStringLiteral("assertions_passed")] = 1;
        c[QStringLiteral("evidence_paths")] = QJsonArray{QStringLiteral("assets/base_%1.png").arg(i + 1)};
        legacyCases.append(c);
    }
    for (int i = 0; i < 171; ++i) {
        QJsonObject c;
        c[QStringLiteral("case_id")] = QStringLiteral("TC-OFF-%1").arg(i + 1, 3, 10, QLatin1Char('0'));
        c[QStringLiteral("name")] = QStringLiteral("Office op %1").arg(i + 1);
        c[QStringLiteral("category")] = QStringLiteral("INTERACTION");
        c[QStringLiteral("severity")] = QStringLiteral("P1");
        c[QStringLiteral("required")] = false;
        c[QStringLiteral("source")] = QStringLiteral("AI_PLANNED");
        c[QStringLiteral("status")] = QStringLiteral("SKIP");
        c[QStringLiteral("reason_code")] = QStringLiteral("TARGET_NOT_FOUND");
        c[QStringLiteral("duration_ms")] = 12;
        legacyCases.append(c);
    }
    legacyRoot[QStringLiteral("cases")] = legacyCases;
    {
        QFile f(legacyDir + QStringLiteral("/result.json"));
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(QJsonDocument(legacyRoot).toJson(QJsonDocument::Indented));
    }
    const QByteArray legacyBeforeBytes = [&]() {
        QFile f(legacyDir + QStringLiteral("/result.json"));
        f.open(QIODevice::ReadOnly);
        return f.readAll();
    }();

    // 2. Build a Schema 0.3 report fixture with locator/attribution/evidence for U8 detail inspection
    const QString v03Dir = reportsRoot + QStringLiteral("/run_v03_modern");
    QDir().mkpath(v03Dir);
    wv::RunResult modernRes;
    modernRes.schemaVersion = QStringLiteral("0.3");
    modernRes.runId = QStringLiteral("run-20261218-modern03");
    modernRes.appName = QStringLiteral("Microsoft Word 2024");
    modernRes.entryId = QStringLiteral("winword");
    modernRes.plan.appProfile = QStringLiteral("PROFILE_OFFICE");
    modernRes.runStatus = wv::RunStatus::Completed;
    modernRes.cleanupStatus = wv::CleanupStatus::Ok;
    wv::CaseResult mc;
    mc.caseId = QStringLiteral("TC-OFF-001");
    mc.name = QStringLiteral("输入中文标题并回读");
    mc.category = wv::CategoryId::Interaction;
    mc.severity = wv::Severity::P1;
    mc.source = wv::CaseSource::Fixed;
    mc.status = wv::CaseStatus::Pass;
    mc.dispatchStatus = wv::DispatchStatus::Dispatched;
    mc.verificationStatus = wv::VerificationStatus::Verified;
    mc.attribution = wv::FailureAttribution::None;
    mc.locatorUsed = QStringLiteral("keytips_accelerator");
    mc.locatorConfidence = 0.85;
    mc.durationMs = 420;
    mc.assertionsPassed = 2;
    mc.detail = QStringLiteral("Readback matched Chinese token");
    mc.evidencePaths = QStringList{QStringLiteral("assets/tc_off_001.png")};
    modernRes.cases.append(mc);
    modernRes.summary = wv::ResultAggregator::aggregate(modernRes);
    {
        QFile f(v03Dir + QStringLiteral("/result.json"));
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(QJsonDocument(modernRes.toJson()).toJson(QJsonDocument::Indented));
    }

    wv::I18n::instance().setLanguage(wv::UiLanguage::ZhCN);
    wv::MainWindow win(profilesDir);
    win.setReportBaseDirForTesting(reportsRoot);

    // U9: Empty-state placeholder must be non-empty before any report is loaded
    QVERIFY(!win.reportViewText().trimmed().isEmpty());
    QVERIFY(!win.caseDetailText().trimmed().isEmpty());

    // U9: Recent Runs combobox must discover both historical directories (+ placeholder header item)
    QVERIFY2(win.recentRunsCombo()->count() >= 3,
             qPrintable(QStringLiteral("Expected >=3 items in recentRunsCombo, got %1").arg(win.recentRunsCombo()->count())));

    // U9: Open Legacy 0.2 report -> read-only recalculated under Schema 0.3 as 8/179 (4.5%)
    QString err;
    QVERIFY2(win.openReportDirectory(legacyDir, &err), qPrintable(err));
    QVERIFY(win.runDocument().hasDocument);
    QVERIFY(win.runDocument().isHistorical);
    QVERIFY(win.runDocument().outcome.result.isLegacyReport);
    QCOMPARE(win.caseTreeModel()->totalCaseCount(), 179);
    // Regression: switching UI language while viewing a historical report MUST NOT wipe the case tree!
    wv::I18n::instance().setLanguage(wv::UiLanguage::EnUS);
    QCOMPARE(win.caseTreeModel()->totalCaseCount(), 179);
    QVERIFY2(win.summaryBannerText().contains(QStringLiteral("Legacy 0.2 Recalculated")), qPrintable(win.summaryBannerText()));
    wv::I18n::instance().setLanguage(wv::UiLanguage::ZhCN);
    QCOMPARE(win.caseTreeModel()->totalCaseCount(), 179);
    const QString legacyBanner = win.summaryBannerText();
    QVERIFY2(legacyBanner.contains(QStringLiteral("8/179")), qPrintable(legacyBanner));
    QVERIFY2(legacyBanner.contains(QStringLiteral("4.5%")), qPrintable(legacyBanner));
    QVERIFY2(legacyBanner.contains(QStringLiteral("历史 0.2 重算")), qPrintable(legacyBanner));
    QVERIFY2(win.reportViewText().contains(QStringLiteral("8/179")), qPrintable(win.reportViewText().left(600)));

    // Verify legacy file on disk was NOT modified (strict read-only!)
    {
        QFile f(legacyDir + QStringLiteral("/result.json"));
        QVERIFY(f.open(QIODevice::ReadOnly));
        QCOMPARE(f.readAll(), legacyBeforeBytes);
    }

    // U8 & U9: Open Schema 0.3 report and select TC-OFF-001 row -> verify detail pane shows locator, confidence, evidence
    QVERIFY2(win.openReportDirectory(v03Dir, &err), qPrintable(err));
    QVERIFY(!win.runDocument().outcome.result.isLegacyReport);
    QVERIFY(win.filterProxy()->rowCount() >= 1);
    const QModelIndex catIdx = win.filterProxy()->index(0, 0);
    QVERIFY(win.filterProxy()->rowCount(catIdx) >= 1);
    const QModelIndex leafIdx = win.filterProxy()->index(0, 0, catIdx);
    win.caseTreeView()->setCurrentIndex(leafIdx);
    QApplication::processEvents();

    const QString detailTxt = win.caseDetailText();
    QVERIFY2(detailTxt.contains(QStringLiteral("TC-OFF-001")), qPrintable(detailTxt));
    QVERIFY2(detailTxt.contains(QStringLiteral("keytips_accelerator")), qPrintable(detailTxt));
    QVERIFY2(detailTxt.contains(QStringLiteral("0.85")), qPrintable(detailTxt));
    QVERIFY2(detailTxt.contains(QStringLiteral("assets/tc_off_001.png")), qPrintable(detailTxt));

    qunsetenv("WINEVERITY_IGNORE_SAVED_AI_CONFIG");
}

void TestGuiWorkbench::testM3_SideBySideDiffAndWindowsReplayPanel() {
    QTemporaryDir td;
    QVERIFY(td.isValid());

    auto writeVisualRun = [&](const QString &name, const QString &platform, const QColor &boxColor) -> QString {
        const QString dir = td.filePath(name);
        QString err;
        if (!wv::ReportWriter::ensureReportTree(dir, &err)) return {};
        QImage img(320, 200, QImage::Format_RGB32);
        img.fill(QColor(245, 247, 250));
        {
            QPainter p(&img);
            p.fillRect(0, 0, 320, 30, QColor(36, 90, 175));
            p.fillRect(30, 60, 140, 60, boxColor);
        }
        const QString shotRel = QStringLiteral("assets/screenshots/base02.png");
        img.save(dir + QLatin1Char('/') + shotRel, "PNG");

        wv::RunResult r;
        r.schemaVersion = QStringLiteral("0.3");
        r.runId = name;
        r.entryId = QStringLiteral("m3-demo-app");
        r.targetPlatform = platform;
        r.executionMode = (platform == QLatin1String("WINDOWS")) ? QStringLiteral("windows_replay") : QStringLiteral("standard_low");
        r.manifest.inputSha256 = QStringLiteral("aabbccddeeff0011");
        r.plan.appProfile = QStringLiteral("PROFILE_UTILITY_TOOL");
        r.plan.templateVersion = QStringLiteral("0.2");
        r.telemetry.firstReadyMs = 900;

        wv::TestCaseSpec spec;
        spec.caseId = QStringLiteral("BASE-02");
        spec.name = QStringLiteral("Ready");
        spec.severity = wv::Severity::P0;
        spec.platforms = QStringList{QStringLiteral("WINE"), QStringLiteral("WINDOWS")};
        r.plan.cases = {spec};

        wv::CaseResult cr;
        cr.caseId = QStringLiteral("BASE-02");
        cr.name = QStringLiteral("Ready");
        cr.severity = wv::Severity::P0;
        cr.status = wv::CaseStatus::Pass;
        cr.dispatchStatus = wv::DispatchStatus::Dispatched;
        cr.verificationStatus = wv::VerificationStatus::Verified;
        cr.businessAssertionVerified = true;
        cr.assertionsPassed = 1;
        cr.evidencePaths = QStringList{shotRel};
        r.cases = {cr};
        r.summary = wv::ResultAggregator::aggregate(r);
        if (!wv::ReportWriter::publish(dir, r, &err)) return {};
        return dir;
    };

    const QString dirWine = writeVisualRun(QStringLiteral("m3-wine"), QStringLiteral("WINE"), QColor(45, 160, 85));
    const QString dirWin = writeVisualRun(QStringLiteral("m3-win"), QStringLiteral("WINDOWS"), QColor(215, 75, 65));
    QVERIFY(!dirWine.isEmpty() && !dirWin.isEmpty());

    class GuiMockIp5Transport final : public wv::IAiTransport {
    public:
        bool checkHealth(const wv::AiConfig &, QString *, const std::atomic<bool> *) override { return true; }
        bool listModels(const wv::AiConfig &, QStringList *, QString *, const std::atomic<bool> *) override { return true; }
        wv::AiRawResponse chatCompletion(const wv::AiConfig &, const QString &, const QString &, const QString &,
                                         const QByteArray &, const std::atomic<bool> *) override {
            wv::AiRawResponse r;
            r.ok = true;
            r.content = QStringLiteral(
                "{\"summary\":\"Detected green vs red panel color difference between Wine and Windows.\","
                "\"environment_differences\":[\"WINE vs WINDOWS\"],"
                "\"layout_differences\":[\"Box color delta at (30,60)\"],"
                "\"suspected_compat_gaps\":[],\"recommended_checks\":[\"Verify theme palette\"]}");
            return r;
        }
    };

    wv::AiConfig aiCfg;
    aiCfg.enabled = true;
    aiCfg.endpoint = QStringLiteral("https://mock.local/v1");
    aiCfg.model = QStringLiteral("deepseek-flash");
    wv::AiGateway gw(aiCfg, std::make_shared<GuiMockIp5Transport>());

    wv::MainWindow win(QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles"));
    win.resize(1280, 800);
    win.show();
    win.selectWorkspacePage(3, false);
    win.parityWidget()->setRunDirs(dirWine, dirWin);

    QString err;
    QVERIFY2(win.parityWidget()->runComparisonNow(&err, &gw), qPrintable(err));
    const wv::ComparisonReport &rep = win.parityWidget()->lastReport();
    QVERIFY(rep.crossPlatformMode);
    QCOMPARE(rep.platformA, QStringLiteral("WINE"));
    QCOMPARE(rep.platformB, QStringLiteral("WINDOWS"));
    QVERIFY(rep.visualComparable);
    QVERIFY(rep.aiDiffAnalysis.value(QLatin1String("ok")).toBool());

    // Verify 3-panel Side-by-Side + IP-5 box are populated and adapter config defaults cleanly
    const auto winCfg = win.parityWidget()->currentWindowsConfig();
    QCOMPARE(wv::toString(winCfg.adapterType), QStringLiteral("direct_vnc"));
    QCOMPARE(winCfg.vncPort, quint16(5900));

    bool sawIp5Box = false;
    for (QPlainTextEdit *ed : win.parityWidget()->findChildren<QPlainTextEdit *>()) {
        if (ed->isVisible() && ed->toPlainText().contains(QStringLiteral("green vs red"))) {
            sawIp5Box = true;
        }
    }
    QVERIFY2(sawIp5Box, "IP-5 advisory box was not shown/populated in ParityCompareWidget");
}

void TestGuiWorkbench::testHybridTutorialDocVideoControlsAndStudio() {
    qputenv("WINEVERITY_IGNORE_SAVED_AI_CONFIG", "1");
    QTemporaryDir td;
    QVERIFY(td.isValid());

    const QString docPath = td.filePath(QStringLiteral("quickstart.md"));
    {
        QFile f(docPath);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("# UnknownTool 入门\n1. 点击 视图 > 标尺\n2. 按 Ctrl+B 切换加粗\n");
    }
    const QString vidPath = td.filePath(QStringLiteral("demo.mp4"));
    const QString srtPath = td.filePath(QStringLiteral("demo.srt"));
    {
        QFile f(vidPath); QVERIFY(f.open(QIODevice::WriteOnly)); f.write("stub");
        QFile s(srtPath); QVERIFY(s.open(QIODevice::WriteOnly));
        s.write("1\n00:00:01,000 --> 00:00:03,000\n按 Ctrl+I 切换斜体\n");
    }

    wv::MainWindow win(QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles"));
    win.resize(1280, 800);
    win.show();
    win.selectWorkspacePage(5, false); // AI Case Studio page
    QApplication::processEvents();

    auto *studio = win.aiCaseStudioWidget();
    QVERIFY(studio != nullptr);
    QVERIFY(studio->webTutorialSearchEnabled());
    studio->addTutorialFiles({docPath});
    studio->addTutorialVideos({vidPath});
    studio->addTutorialUrl(QStringLiteral("https://docs.example.com/guide"));
    studio->addTutorialUrl(QStringLiteral("file:///etc/passwd")); // Must be rejected by SSRF guard!
    QCOMPARE(studio->tutorialFiles().size(), 1);
    QCOMPARE(studio->tutorialVideos().size(), 1);
    QCOMPARE(studio->tutorialUrls().size(), 1);

    studio->setWebTutorialSearchEnabled(false);
    QVERIFY(!studio->webTutorialSearchEnabled());

    // Run Studio authoring offline with uploaded doc + video subtitles
    wv::AppManifest man;
    man.debPackage = QStringLiteral("unknowntool");
    man.debVersion = QStringLiteral("1.0");
    wv::CandidateEntry e;
    e.entryId = QStringLiteral("unknowntool");
    e.displayName = QStringLiteral("UnknownTool");
    e.winEntryPath = QStringLiteral("C:/UnknownTool/app.exe");
    e.valid = true;
    wv::TestPlan basePlan;
    basePlan.appProfile = QStringLiteral("PROFILE_UTILITY_TOOL");
    basePlan.intensity = wv::Intensity::Low;
    studio->setTargetContext(man, e, basePlan, QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles"));
    studio->setAiSettings(false, wv::AiConfig{});
    studio->setWebTutorialSearchEnabled(false);

    studio->startGenerateAsync();
    QTRY_VERIFY_WITH_TIMEOUT(!studio->isBusy(), 15000);
    QVERIFY(studio->hasAuthoredCasesForCurrentTarget());
    QCOMPARE(studio->lastResult().productDoc.sourceMode, QStringLiteral("tutorial_doc_only"));
    QVERIFY(studio->lastResult().tutorialBundle.hasUsableContent());
    QVERIFY(studio->lastResult().tutorialBundle.shortcuts.contains(QStringLiteral("Ctrl+B")));
    QVERIFY(studio->lastResult().tutorialBundle.shortcuts.contains(QStringLiteral("Ctrl+I")));

    studio->clearTutorialSources();
    QVERIFY(studio->tutorialFiles().isEmpty());
    QVERIFY(studio->tutorialVideos().isEmpty());
    QVERIFY(studio->tutorialUrls().isEmpty());

    // Also test uploading an entire video+doc tutorial folder via addTutorialFolder
    const QString courseDir = td.filePath(QStringLiteral("course_folder"));
    QVERIFY(QDir().mkpath(courseDir + QStringLiteral("/part2")));
    {
        QFile f1(courseDir + QStringLiteral("/1_intro.mp4")); QVERIFY(f1.open(QIODevice::WriteOnly)); f1.write("v1");
        QFile s1(courseDir + QStringLiteral("/1_intro.srt")); QVERIFY(s1.open(QIODevice::WriteOnly)); s1.write("1\n00:00:01,000 --> 00:00:02,000\n按 Ctrl+U\n");
        QFile f2(courseDir + QStringLiteral("/part2/2_adv.mp4")); QVERIFY(f2.open(QIODevice::WriteOnly)); f2.write("v2");
        QFile d1(courseDir + QStringLiteral("/notes.md")); QVERIFY(d1.open(QIODevice::WriteOnly)); d1.write("# Notes\n");
    }
    studio->addTutorialFolder(courseDir);
    QCOMPARE(studio->tutorialVideos().size(), 2);
    QCOMPARE(studio->tutorialFiles().size(), 1); // paired 1_intro.srt deduplicated!
    studio->clearTutorialSources();
    qunsetenv("WINEVERITY_IGNORE_SAVED_AI_CONFIG");
}

void TestGuiWorkbench::testPersistentResultsPreservedUntilClearOrNextRun() {
    qputenv("WINEVERITY_IGNORE_SAVED_AI_CONFIG", "1");
    const QString sourceDir = QStringLiteral(WV_SOURCE_DIR);
    const QString buildDir = QStringLiteral(WV_BUILD_DIR);
    const QString profilesDir = sourceDir + QStringLiteral("/profiles");

    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString uiStateIni = td.filePath(QStringLiteral("ui_state.ini"));
    const QString reportsRoot = td.filePath(QStringLiteral("reports"));
    const QString repDir = reportsRoot + QStringLiteral("/photoshop_run_001");
    QVERIFY(QDir().mkpath(repDir));

    // Publish a real Schema 0.3 report on disk
    wv::RunResult r;
    r.schemaVersion = QStringLiteral("0.3");
    r.runId = QStringLiteral("photoshop_run_001");
    r.appName = QStringLiteral("Adobe Photoshop CS6");
    r.appVersion = QStringLiteral("CS6");
    r.entryId = QStringLiteral("photoshop");
    r.intensity = wv::Intensity::High;
    r.plan.appProfile = QStringLiteral("PROFILE_MEDIA_GRAPHICS");
    r.plan.lifecycle = wv::LifecycleType::Gui;
    for (int i = 1; i <= 5; ++i) {
        wv::TestCaseSpec sp;
        sp.caseId = QStringLiteral("TC-PS-%1").arg(i);
        sp.name = QStringLiteral("Photoshop 用例 %1").arg(i);
        sp.category = wv::CategoryId::Interaction;
        sp.severity = wv::Severity::P1;
        r.plan.cases.append(sp);

        wv::CaseResult cr;
        cr.caseId = sp.caseId;
        cr.name = sp.name;
        cr.category = sp.category;
        cr.severity = sp.severity;
        cr.status = wv::CaseStatus::Pass;
        cr.dispatchStatus = wv::DispatchStatus::Dispatched;
        cr.verificationStatus = wv::VerificationStatus::Verified;
        cr.assertionsPassed = 1;
        cr.businessAssertionVerified = true;
        r.cases.append(cr);
    }
    r.summary = wv::ResultAggregator::aggregate(r);
    QString pubErr;
    QVERIFY2(wv::ReportWriter::publish(repDir, r, &pubErr), qPrintable(pubErr));

    // 1. Apply outcome in Window 1 -> displayed, Clear button enabled, persisted to INI
    wv::MainWindow win1(profilesDir);
    win1.setReportBaseDirForTesting(reportsRoot);
    win1.setUiStateFileForTesting(uiStateIni);
    wv::RunOutcome out;
    out.reportDir = repDir;
    out.published = true;
    out.result = r;
    win1.applyRunOutcome(out);
    QVERIFY(win1.hasActiveOutcome());
    QVERIFY(win1.clearResultsButton() && win1.clearResultsButton()->isEnabled());
    QCOMPARE(win1.caseTreeModel()->totalCaseCount(), 5);
    QVERIFY(win1.reportViewText().contains(QStringLiteral("Adobe Photoshop CS6")));

    // 2. Switching intensity/AI or statically analyzing a next deb WITHOUT clearing or starting
    // 2. Switching intensity/AI on the same session preserves displayed results,
    //    while selecting OR analyzing a NEW .deb MUST immediately clear old test cases & report!
    win1.setSelectedIntensity(wv::Intensity::Low);
    win1.setAiModeEnabled(false);
    QVERIFY(win1.hasActiveOutcome());
    QCOMPARE(win1.caseTreeModel()->totalCaseCount(), 5);

    const QString debPath = buildDir + QStringLiteral("/gui-debs/wv-fixture-gui_default_1.0.0_amd64.deb");
    if (QFileInfo(debPath).isFile()) {
        // Selecting a new .deb clears old Photoshop cases immediately!
        win1.selectInputPathWithoutAnalyzing(debPath);
        QVERIFY(!win1.hasActiveOutcome());
        QCOMPARE(win1.caseTreeModel()->totalCaseCount(), 0);
        QVERIFY(!win1.reportViewText().contains(QStringLiteral("Adobe Photoshop CS6")));

        // Analyzing the new .deb loads ONLY the new .deb's planned cases!
        QString aErr;
        QVERIFY2(win1.analyzeInputPath(debPath, &aErr), qPrintable(aErr));
        QVERIFY(!win1.hasActiveOutcome());
        QVERIFY(win1.caseTreeModel()->totalCaseCount() > 0);
        QVERIFY(!win1.reportViewText().contains(QStringLiteral("Adobe Photoshop CS6")));
        QVERIFY(win1.startButton()->isEnabled());
    }

    // 3. Fresh app reopen MUST start clean (previous report NOT auto-loaded; user can still open via Recent Runs)!
    wv::MainWindow win2(profilesDir);
    win2.setReportBaseDirForTesting(reportsRoot);
    win2.setUiStateFileForTesting(uiStateIni);
    QVERIFY(!win2.hasActiveOutcome());
    QCOMPARE(win2.caseTreeModel()->totalCaseCount(), 0);

    // Explicitly opening historical report works cleanly, and clicking "清空结果" still requires confirmation!
    QString openErr;
    QVERIFY2(win2.openReportDirectory(repDir, &openErr), qPrintable(openErr));
    QVERIFY(win2.hasActiveOutcome());
    QCOMPARE(win2.runDocument().sourceDir, repDir);
    QCOMPARE(win2.caseTreeModel()->totalCaseCount(), 5);
    QVERIFY(win2.reportViewText().contains(QStringLiteral("Adobe Photoshop CS6")));
    QVERIFY(win2.clearResultsButton()->isEnabled());

    // 4a. Clicking "清空结果" and cancelling the confirmation popup MUST keep all results intact!
    int confirmPrompts = 0;
    win2.setConfirmClearCallbackForTesting([&]() {
        ++confirmPrompts;
        return false;
    });
    win2.clearResultsButton()->click();
    QCOMPARE(confirmPrompts, 1);
    QVERIFY(win2.hasActiveOutcome());
    QVERIFY(win2.clearResultsButton()->isEnabled());
    QCOMPARE(win2.caseTreeModel()->totalCaseCount(), 5);

    // 4b. Clicking "清空结果" and confirming the popup clears results immediately!
    win2.setConfirmClearCallbackForTesting([&]() {
        ++confirmPrompts;
        return true;
    });
    win2.clearResultsButton()->click();
    QCOMPARE(confirmPrompts, 2);
    QVERIFY(!win2.hasActiveOutcome());
    QVERIFY(!win2.clearResultsButton()->isEnabled());
    QCOMPARE(win2.caseTreeModel()->totalCaseCount(), 0);

    // 5. Phase-1 generated catalog enables the dedicated Phase-2 "再测生成用例" button!
    if (QFileInfo(debPath).isFile()) {
        wv::RunOutcome p1Out;
        p1Out.published = true;
        p1Out.reportDir = repDir;
        p1Out.result = r;
        p1Out.result.manifest.inputPath = debPath;
        for (int k = 1; k <= 4; ++k) {
            wv::TestCaseSpec genTc;
            genTc.caseId = QStringLiteral("TC-UI-GEN-%1").arg(k);
            genTc.name = QStringLiteral("[文件] 打开子菜单项 #%1").arg(k);
            genTc.category = wv::CategoryId::Interaction;
            genTc.severity = wv::Severity::P1;
            genTc.source = wv::CaseSource::AiRuntimeExpanded;
            p1Out.result.authoredUiCatalog.append(genTc);
        }
        win2.applyRunOutcome(p1Out);
        QCOMPARE(win2.generatedCatalogCount(), 4);
        QVERIFY(win2.retestGeneratedButton() != nullptr);
        QVERIFY2(win2.retestGeneratedButton()->text().contains(QStringLiteral("4")),
                 qPrintable(win2.retestGeneratedButton()->text()));
        // Disabled while AI is OFF; enabled as soon as AI is ON!
        win2.setAiModeEnabled(false);
        QVERIFY(!win2.retestGeneratedButton()->isEnabled());
        win2.setAiModeEnabled(true);
        QVERIFY(win2.retestGeneratedButton()->isEnabled());
    }

    qunsetenv("WINEVERITY_IGNORE_SAVED_AI_CONFIG");
}

void TestGuiWorkbench::testRetestCountControlsAndFull3500Toggle() {
    qputenv("WINEVERITY_IGNORE_SAVED_AI_CONFIG", "1");
    const QString profilesDir = QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles");
    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString aiCfgPath = td.filePath(QStringLiteral("ai_config.json"));

    wv::MainWindow win(profilesDir);
    win.setAiConfigFilePathForTesting(aiCfgPath);
    QVERIFY(win.retestCountSpinBox() != nullptr);
    QVERIFY(win.full3500RetestCheckBox() != nullptr);
    QVERIFY(win.retestHintLabel() != nullptr);

    // 0. Prerequisite guard: AI OFF + LOW -> BOTH dynamic retest controls MUST be DISABLED!
    QVERIFY(!win.retestCountSpinBox()->isEnabled());
    QVERIFY(!win.full3500RetestCheckBox()->isEnabled());
    QVERIFY2(win.retestHintLabel()->text().contains(QStringLiteral("启用 AI 网关"))
                 && win.retestHintLabel()->text().contains(QStringLiteral("再测生成用例"))
                 && win.retestHintLabel()->text().contains(QStringLiteral("发版前")),
             qPrintable(win.retestHintLabel()->text()));
    int prompts = 0;
    win.setConfirmFull3500CallbackForTesting([&]() {
        ++prompts;
        return true;
    });
    // Programmatic changes while AI is OFF must be blocked without altering config or popping confirm dialog
    win.retestCountSpinBox()->setValue(250);
    win.full3500RetestCheckBox()->setChecked(true);
    QCOMPARE(prompts, 0);
    QCOMPARE(win.retestCountSpinBox()->value(), 30);
    QCOMPARE(win.aiConfig().maxExecDynamicCases, 30);
    QVERIFY(!win.full3500RetestCheckBox()->isChecked());

    // 0b. AI ON + LOW -> STILL DISABLED until intensity is switched to HIGH!
    win.setAiModeEnabled(true);
    win.setSelectedIntensity(wv::Intensity::Low);
    QVERIFY(!win.retestCountSpinBox()->isEnabled());
    QVERIFY(!win.full3500RetestCheckBox()->isEnabled());
    QVERIFY2(win.retestHintLabel()->text().contains(QStringLiteral("高强度 (HIGH)")),
             qPrintable(win.retestHintLabel()->text()));

    // 0c. AI OFF + HIGH -> STILL DISABLED!
    win.setAiModeEnabled(false);
    win.setSelectedIntensity(wv::Intensity::High);
    QVERIFY(!win.retestCountSpinBox()->isEnabled());
    QVERIFY(!win.full3500RetestCheckBox()->isEnabled());

    // 1. AI ON + HIGH -> BOTH dynamic retest controls are ENABLED!
    win.setAiModeEnabled(true);
    win.setSelectedIntensity(wv::Intensity::High);
    QVERIFY(win.retestCountSpinBox()->isEnabled());
    QVERIFY(win.full3500RetestCheckBox()->isEnabled());
    QCOMPARE(win.retestCountSpinBox()->value(), 30);
    QCOMPARE(win.aiConfig().maxExecDynamicCases, 30);
    QVERIFY(!win.full3500RetestCheckBox()->isChecked());
    QVERIFY2(win.retestHintLabel()->text().contains(QStringLiteral("日常快速验收"))
                 && win.retestHintLabel()->text().contains(QStringLiteral("发版前"))
                 && win.retestHintLabel()->text().contains(QStringLiteral("再测生成用例")),
             qPrintable(win.retestHintLabel()->text()));

    // 2. Editing the spinbox directly updates live retest count and persists to ai_config.json
    win.retestCountSpinBox()->setValue(130);
    QCOMPARE(win.retestCountSpinBox()->value(), 130);
    QCOMPARE(win.aiConfig().maxExecDynamicCases, 130);
    QVERIFY(!win.full3500RetestCheckBox()->isChecked());
    {
        wv::AiConfig reloaded;
        QVERIFY(wv::AiConfig::loadFromFile(aiCfgPath, &reloaded));
        QCOMPARE(reloaded.maxExecDynamicCases, 130);
    }

    // 3. Toggling "全量 3500 回测" ON then cancelling confirmation keeps previous 130
    win.setConfirmFull3500CallbackForTesting([&]() {
        ++prompts;
        return false;
    });
    win.full3500RetestCheckBox()->setChecked(true);
    QCOMPARE(prompts, 1);
    QVERIFY(!win.full3500RetestCheckBox()->isChecked());
    QCOMPARE(win.retestCountSpinBox()->value(), 130);
    QCOMPARE(win.aiConfig().maxExecDynamicCases, 130);

    // 4. Confirming "全量 3500 回测" switches live retest & authoring caps to 3500 and saves
    win.setConfirmFull3500CallbackForTesting([&]() {
        ++prompts;
        return true;
    });
    win.full3500RetestCheckBox()->setChecked(true);
    QCOMPARE(prompts, 2);
    QVERIFY(win.full3500RetestCheckBox()->isChecked());
    QCOMPARE(win.retestCountSpinBox()->value(), 3500);
    QCOMPARE(win.aiConfig().maxExecDynamicCases, 3500);
    QVERIFY(win.aiConfig().maxAuthoredUiCases >= 3500);
    QVERIFY(win.aiConfig().deepUiCrawl);
    {
        wv::AiConfig reloaded;
        QVERIFY(wv::AiConfig::loadFromFile(aiCfgPath, &reloaded));
        QCOMPARE(reloaded.maxExecDynamicCases, 3500);
    }

    // 5. Turning AI OFF disables both controls and clears visual 3500 check cleanly; turning AI back ON restores it!
    win.setAiModeEnabled(false);
    QVERIFY(!win.retestCountSpinBox()->isEnabled());
    QVERIFY(!win.full3500RetestCheckBox()->isEnabled());
    QVERIFY(!win.full3500RetestCheckBox()->isChecked());
    win.setAiModeEnabled(true);
    QVERIFY(win.retestCountSpinBox()->isEnabled());
    QVERIFY(win.full3500RetestCheckBox()->isEnabled());
    QVERIFY(win.full3500RetestCheckBox()->isChecked());

    // 6. Unchecking "全量 3500 回测" restores previous non-full sample count (130)
    win.full3500RetestCheckBox()->setChecked(false);
    QVERIFY(!win.full3500RetestCheckBox()->isChecked());
    QCOMPARE(win.retestCountSpinBox()->value(), 130);
    QCOMPARE(win.aiConfig().maxExecDynamicCases, 130);

    // 7. Startup safety: even if saved ai_config.json had max_exec_dynamic_cases=3500,
    //    a fresh MainWindow launch MUST default Full 3500 Retest to UNCHECKED (30 cases)!
    {
        wv::AiConfig saved3500 = wv::AiConfig::fromProviderPreset(QStringLiteral("deepseek"));
        saved3500.maxExecDynamicCases = 3500;
        QVERIFY(wv::AiConfig::saveToFile(aiCfgPath, saved3500));

        wv::MainWindow freshWin(profilesDir);
        freshWin.loadStartupAiConfigForTesting(aiCfgPath);
        freshWin.setAiModeEnabled(true);
        freshWin.setSelectedIntensity(wv::Intensity::High);
        QVERIFY(!freshWin.full3500RetestCheckBox()->isChecked());
        QCOMPARE(freshWin.retestCountSpinBox()->value(), 30);
        QCOMPARE(freshWin.aiConfig().maxExecDynamicCases, 30);
    }

    qunsetenv("WINEVERITY_IGNORE_SAVED_AI_CONFIG");
}

void TestGuiWorkbench::testManualAnalyzeTriggerLiveProgressAndWakePersistence() {
    qputenv("WINEVERITY_IGNORE_SAVED_AI_CONFIG", "1");
    const QString sourceDir = QStringLiteral(WV_SOURCE_DIR);
    const QString buildDir = QStringLiteral(WV_BUILD_DIR);
    const QString profilesDir = sourceDir + QStringLiteral("/profiles");
    const QString debPath = buildDir + QStringLiteral("/gui-debs/wv-fixture-gui_default_1.0.0_amd64.deb");
    QVERIFY2(QFileInfo(debPath).isFile(), qPrintable(debPath));

    wv::I18n::instance().setLanguage(wv::UiLanguage::ZhCN);
    wv::MainWindow win(profilesDir);
    win.resize(1280, 800);
    win.show();
    QApplication::processEvents();

    // 1. Selecting a file path MUST NOT auto-analyze; user must click "开始分析" first!
    win.selectInputPathWithoutAnalyzing(debPath);
    QCOMPARE(win.inputLineEdit()->text(), debPath);
    QVERIFY2(!win.isAnalyzingTask(), "Selecting a file must NOT auto-start static analysis!");
    QVERIFY2(!win.startButton()->isEnabled(), "Start Test must remain disabled until user clicks Start Analysis!");
    QCOMPARE(win.entryComboCount(), 0);

    // Clicking "开始分析" triggers async analysis and enables Start Test once finished
    QTest::mouseClick(win.analyzeButton(), Qt::LeftButton);
    QVERIFY(win.isAnalyzingTask());
    QTRY_VERIFY_WITH_TIMEOUT(!win.isAnalyzingTask(), 15000);
    QCOMPARE(win.entryComboCount(), 1);
    QVERIFY(win.startButton()->isEnabled());

    // 2. Live progress tracking: Stage-2 plan update + case start ("执行中...") + case finish
    //    must update CaseTreeModel, scroll/select active row, and update summary banner & detail pane!
    const quint64 gen = win.activeRunGeneration();
    wv::TestCaseSpec dynCase;
    dynCase.caseId = QStringLiteral("TC-LIVE-001");
    dynCase.name = QStringLiteral("实时进度验证用例");
    dynCase.category = wv::CategoryId::Interaction;
    dynCase.severity = wv::Severity::P1;
    dynCase.source = wv::CaseSource::AiPlanned;

    QVERIFY(win.applyPlanUpdateForGeneration(gen, {dynCase}));
    QVERIFY(win.caseTreeModel()->indexForCaseId(dynCase.caseId).isValid());

    QVERIFY(win.applyCaseStartForGeneration(gen, dynCase));
    const QModelIndex runIdx = win.caseTreeModel()->indexForCaseId(dynCase.caseId);
    QVERIFY(runIdx.isValid());
    QVERIFY(runIdx.data(wv::CaseTreeModel::RoleRunning).toBool());
    QCOMPARE(runIdx.sibling(runIdx.row(), wv::CaseTreeModel::ColStatus).data().toString(),
             QStringLiteral("执行中..."));

    wv::CaseResult doneCr;
    doneCr.caseId = dynCase.caseId;
    doneCr.name = dynCase.name;
    doneCr.category = dynCase.category;
    doneCr.severity = dynCase.severity;
    doneCr.source = dynCase.source;
    doneCr.status = wv::CaseStatus::Pass;
    doneCr.durationMs = 345;
    doneCr.assertionsPassed = 1;
    doneCr.detail = QStringLiteral("Live verified!");
    QVERIFY(win.applyCaseUpdateForGeneration(gen, doneCr));
    const QModelIndex finIdx = win.caseTreeModel()->indexForCaseId(dynCase.caseId);
    QVERIFY(!finIdx.data(wv::CaseTreeModel::RoleRunning).toBool());
    QVERIFY(finIdx.data(wv::CaseTreeModel::RoleExecuted).toBool());

    // 3. VM wake / display layout resilience:
    //    No AppleCard may attach QGraphicsDropShadowEffect (causes Qt5 X11/VMware blanking on wake!),
    //    and simulated WindowActivate / Resize / forceRefreshAfterWakeOrLayout preserves all rows & details!
    for (wv::AppleCard *card : win.findChildren<wv::AppleCard *>()) {
        QVERIFY2(card->graphicsEffect() == nullptr,
                 "AppleCard must not attach QGraphicsDropShadowEffect (blanks QTreeView on VMware/X11 wake)!");
    }
    wv::RunOutcome out;
    out.published = true;
    out.reportDir = QStringLiteral("/tmp/mock_wake_report");
    out.result.runId = QStringLiteral("wake-test-001");
    out.result.appName = QStringLiteral("Adobe Photoshop CS6");
    out.result.cases = {doneCr};
    out.result.summary = wv::ResultAggregator::aggregate(out.result);
    win.applyRunOutcome(out);
    QCOMPARE(win.caseTreeModel()->totalCaseCount(), 1);
    QVERIFY2(win.caseDetailText().contains(QStringLiteral("TC-LIVE-001")), qPrintable(win.caseDetailText()));

    // Simulate VM wake layout changes + activation events
    win.resize(1366, 768);
    QEvent actEv(QEvent::ActivationChange);
    QApplication::sendEvent(&win, &actEv);
    win.forceRefreshAfterWakeOrLayout();
    QApplication::processEvents();
    QCOMPARE(win.caseTreeModel()->totalCaseCount(), 1);
    QVERIFY(win.hasActiveOutcome());
    QVERIFY(win.caseTreeView()->isVisible());
    QVERIFY2(win.caseDetailText().contains(QStringLiteral("TC-LIVE-001")), qPrintable(win.caseDetailText()));

    qunsetenv("WINEVERITY_IGNORE_SAVED_AI_CONFIG");
}

void TestGuiWorkbench::testProminentPhase2ReplayBannerAndCompactTriggers() {
    qputenv("WINEVERITY_IGNORE_SAVED_AI_CONFIG", "1");
    const QString sourceDir = QStringLiteral(WV_SOURCE_DIR);
    const QString buildDir = QStringLiteral(WV_BUILD_DIR);
    const QString profilesDir = sourceDir + QStringLiteral("/profiles");
    const QString debPath = buildDir + QStringLiteral("/gui-debs/wv-fixture-gui_default_1.0.0_amd64.deb");
    QVERIFY2(QFileInfo(debPath).isFile(), qPrintable(debPath));

    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString aiCfgPath = td.filePath(QStringLiteral("ai_config.json"));

    wv::I18n::instance().setLanguage(wv::UiLanguage::ZhCN);
    wv::MainWindow win(profilesDir);
    win.setAiConfigFilePathForTesting(aiCfgPath);
    win.setConfirmFull3500CallbackForTesting([]() { return true; });
    win.resize(1280, 800);
    win.show();
    QApplication::processEvents();

    // 1. Fresh clean launch: Phase-2 banner & compact retest button MUST be hidden!
    QVERIFY(win.phase2BannerWidget() != nullptr);
    QVERIFY(win.bannerRetestButton() != nullptr);
    QVERIFY(win.compactRetestButton() != nullptr);
    QVERIFY(!win.phase2BannerWidget()->isVisible());
    QVERIFY(!win.compactRetestButton()->isVisible());

    // 2. Simulate Phase-1 completion with 3,500 generated dynamic UI cases (even with LOW default intensity!)
    wv::RunOutcome out;
    out.published = true;
    out.reportDir = td.filePath(QStringLiteral("phase1_report"));
    out.result.runId = QStringLiteral("adobe-photoshop-cs6_6_amd64_20261225T024530889Z_b8fa7ac3");
    out.result.appName = QStringLiteral("Adobe Photoshop CS6");
    out.result.manifest.inputPath = debPath;
    out.result.entryId = QStringLiteral("entry-0");
    out.result.aiExploration.insert(QStringLiteral("controls_discovered"), 187);
    out.result.aiExploration.insert(QStringLiteral("subitems_discovered"), 182);
    out.result.aiExploration.insert(QStringLiteral("authored_ui_cases_count"), 3500);
    out.result.aiExploration.insert(QStringLiteral("sample_ui_paths"), QJsonArray{QStringLiteral("文件 > 新建"), QStringLiteral("图层 > 合并")});

    wv::CaseResult cr;
    cr.caseId = QStringLiteral("BASE-01");
    cr.name = QStringLiteral("环境初始化与原入口可用性检查");
    cr.category = wv::CategoryId::Lifecycle;
    cr.severity = wv::Severity::P0;
    cr.source = wv::CaseSource::Fixed;
    cr.status = wv::CaseStatus::Pass;
    cr.durationMs = 120;
    cr.assertionsPassed = 1;
    out.result.cases = {cr};
    out.result.summary = wv::ResultAggregator::aggregate(out.result);

    for (int i = 0; i < 3500; ++i) {
        wv::TestCaseSpec tc;
        tc.caseId = QStringLiteral("TC-UI-%1").arg(i + 1, 4, 10, QLatin1Char('0'));
        tc.name = QStringLiteral("菜单项交互 %1").arg(i + 1);
        tc.category = wv::CategoryId::Interaction;
        tc.severity = (i < 200) ? wv::Severity::P1 : wv::Severity::P2;
        tc.source = wv::CaseSource::AiRuntimeExpanded;
        out.result.authoredUiCatalog.append(tc);
    }

    win.setAiModeEnabled(true);
    // Intentionally leave intensity at LOW (reproducing reopening historical report right after startup!)
    win.setSelectedIntensity(wv::Intensity::Low);
    win.applyRunOutcome(out);
    // Collapse config card (exact state during/after Phase-1 run on VM!)
    win.setConfigExpanded(false);
    QApplication::processEvents();

    // 3. Prominent Phase-2 Banner AND Compact Bar Replay button MUST BOTH be visible, enabled & unclipped!
    QVERIFY2(win.phase2BannerWidget()->isVisible(), "Phase-2 banner MUST be visible after Phase-1 finishes!");
    QVERIFY2(win.phase2BannerTitleLabel()->text().contains(QStringLiteral("3500")),
             qPrintable(win.phase2BannerTitleLabel()->text()));
    QVERIFY(win.bannerRetestButton()->isVisible());
    QVERIFY(win.bannerRetestButton()->isEnabled());
    QVERIFY2(win.bannerRetestButton()->text().contains(QStringLiteral("30/3500")),
             qPrintable(win.bannerRetestButton()->text()));
    QVERIFY(win.bannerRetestCountSpinBox()->isEnabled());
    QVERIFY(win.bannerFull3500CheckBox()->isEnabled());
    QVERIFY(win.compactRetestButton()->isVisible());
    QVERIFY(win.compactRetestButton()->isEnabled());

    // Toggle "全量 3500" directly from the banner (without expanding config!) -> updates all buttons & spinboxes!
    win.bannerFull3500CheckBox()->setChecked(true);
    QApplication::processEvents();
    QCOMPARE(win.bannerRetestCountSpinBox()->value(), 3500);
    QCOMPARE(win.retestCountSpinBox()->value(), 3500);
    QVERIFY(win.full3500RetestCheckBox()->isChecked());
    QVERIFY2(win.bannerRetestButton()->text().contains(QStringLiteral("全量回放 (3500)")),
             qPrintable(win.bannerRetestButton()->text()));
    QVERIFY2(win.compactRetestButton()->text().contains(QStringLiteral("全量回放 (3500)")),
             qPrintable(win.compactRetestButton()->text()));

    // Verify ZERO viewport clipping at 1280x800 across both Collapsed & Expanded config + AI Studio page!
    auto checkInsideViewport = [&](QWidget *w, const char *label) {
        QVERIFY2(w && w->isVisible(), label);
        const QPoint tl = w->mapTo(&win, QPoint(0, 0));
        const QRect r(tl, w->size());
        QVERIFY2(r.left() >= 0 && r.right() <= win.width() + 1 && r.bottom() <= win.height() + 1,
                 qPrintable(QStringLiteral("%1 out of bounds: (%2,%3 %4x%5) vs win %6x%7")
                                .arg(QLatin1String(label))
                                .arg(r.left()).arg(r.top()).arg(r.width()).arg(r.height())
                                .arg(win.width()).arg(win.height())));
    };
    checkInsideViewport(win.bannerRetestButton(), "bannerRetestButton(collapsed)");
    checkInsideViewport(win.compactRetestButton(), "compactRetestButton(collapsed)");
    checkInsideViewport(win.compactStartButton(), "compactStartButton(collapsed)");

    // Optional screenshot dump for visual audit
    const QString shotDir = qEnvironmentVariable("WV_PHASE2_SHOT_DIR");
    if (!shotDir.isEmpty()) {
        QDir().mkpath(shotDir);
        win.grab().save(shotDir + QStringLiteral("/phase2_banner_1280x800_light_zh.png"));
        wv::AppleTheme::instance().setAppearance(wv::AppleAppearance::Dark);
        QApplication::processEvents();
        win.grab().save(shotDir + QStringLiteral("/phase2_banner_1280x800_dark_zh.png"));
        wv::I18n::instance().setLanguage(wv::UiLanguage::EnUS);
        QApplication::processEvents();
        checkInsideViewport(win.bannerRetestButton(), "bannerRetestButton(en)");
        checkInsideViewport(win.compactRetestButton(), "compactRetestButton(en)");
        win.grab().save(shotDir + QStringLiteral("/phase2_banner_1280x800_dark_en.png"));
        wv::AppleTheme::instance().setAppearance(wv::AppleAppearance::Light);
        wv::I18n::instance().setLanguage(wv::UiLanguage::ZhCN);
        QApplication::processEvents();
    }

    // Check AI Case Studio Page 5 ALSO displays the prominent replay button!
    win.selectWorkspacePage(5, false);
    QApplication::processEvents();
    QVERIFY(win.aiCaseStudioWidget()->startPostLoginReplayButton() != nullptr);
    QVERIFY(win.aiCaseStudioWidget()->startPostLoginReplayButton()->isVisible());
    QVERIFY(win.aiCaseStudioWidget()->startPostLoginReplayButton()->isEnabled());
    checkInsideViewport(win.aiCaseStudioWidget()->startPostLoginReplayButton(), "aiStudioReplayButton");

    // 4. Clearing results hides Phase-2 banner, compact retest button & AI Studio banner cleanly!
    win.clearCurrentResults();
    QApplication::processEvents();
    QVERIFY(!win.phase2BannerWidget()->isVisible());
    QVERIFY(!win.compactRetestButton()->isVisible());
    QVERIFY(!win.aiCaseStudioWidget()->startPostLoginReplayButton()->isVisible());

    qunsetenv("WINEVERITY_IGNORE_SAVED_AI_CONFIG");
}

QTEST_MAIN(TestGuiWorkbench)
#include "test_gui_workbench.moc"
