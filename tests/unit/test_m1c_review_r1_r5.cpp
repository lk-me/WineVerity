#include "display/display_driver.h"
#include "engine/run_finalizer.h"
#include "engine/run_recorder.h"
#include "engine/run_session.h"
#include "engine/step_executor.h"
#include "engine/test_runner.h"
#include "parity/parity_comparator.h"
#include "plan/action_registry.h"
#include "plan/plan_compiler.h"
#include "report/archive_validator.h"
#include "report/report_writer.h"
#include "report/result_aggregator.h"
#include "sandbox/l1_sandbox.h"

#include <QtTest/QtTest>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QProcess>
#include <QTemporaryDir>

#include <atomic>

namespace {

bool writeTextFile(const QString &path, const QByteArray &data, bool executable = false) {
    QFileInfo fi(path);
    QDir().mkpath(fi.absolutePath());
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    if (f.write(data) != data.size()) return false;
    f.close();
    if (executable) {
        QFile::setPermissions(path,
                              QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner
                                  | QFileDevice::ReadGroup | QFileDevice::ExeGroup
                                  | QFileDevice::ReadOther | QFileDevice::ExeOther);
    }
    return true;
}

QString buildMockToolDeb(const QTemporaryDir &td, const QString &fileName = QStringLiteral("mocktool.deb")) {
    const QString stage = td.filePath(QStringLiteral("pkg_") + fileName);
    const QString appRoot = stage + QStringLiteral("/opt/exeharbor-apps/wv-r1r5-tool");
    if (!writeTextFile(stage + QStringLiteral("/DEBIAN/control"),
                       "Package: wv-r1r5-tool\nVersion: 1.0.0\nArchitecture: amd64\n"
                       "Maintainer: WineVerity QA <qa@wv.local>\n"
                       "Description: Mock utility tool for M1c R1-R5 tests\n")) {
        return {};
    }
    if (!writeTextFile(appRoot + QStringLiteral("/launch.sh"),
                       "#!/bin/sh\n"
                       "PKG=\"wv-r1r5-tool\"\n"
                       "CKEY=\"r1r5\"\n"
                       "APP_ROOT=\"/opt/exeharbor-apps/wv-r1r5-tool\"\n"
                       "TEMPLATE=\"/opt/exeharbor-apps/wv-r1r5-tool/template\"\n"
                       "exec python3 -c \"import os, time, sys\n"
                       "flag = os.path.join(os.environ.get('HOME', '/tmp'), '.wv_close_flag')\n"
                       "for _ in range(400):\n"
                       "    if os.path.exists(flag): sys.exit(0)\n"
                       "    time.sleep(0.05)\n"
                       "\"\n",
                       true)) {
        return {};
    }
    if (!writeTextFile(stage + QStringLiteral("/usr/share/applications/wv-r1r5-tool.desktop"),
                       "[Desktop Entry]\nType=Application\nName=WV R1R5 Tool\n"
                       "Exec=/opt/exeharbor-apps/wv-r1r5-tool/launch.sh\nCategories=Utility;\n")) {
        return {};
    }
    const QString debPath = td.filePath(fileName);
    QProcess dpkg;
    dpkg.start(QStringLiteral("dpkg-deb"),
               {QStringLiteral("--root-owner-group"), QStringLiteral("--build"), stage, debPath});
    if (!dpkg.waitForFinished(30000) || dpkg.exitCode() != 0) {
        return {};
    }
    return debPath;
}

bool copyProfilesDir(const QString &srcDir, const QString &dstDir) {
    QDir().mkpath(dstDir);
    const QStringList entries = QDir(srcDir).entryList(QDir::Files | QDir::NoDotAndDotDot);
    for (const QString &f : entries) {
        if (!QFile::copy(srcDir + QLatin1Char('/') + f, dstDir + QLatin1Char('/') + f)) {
            return false;
        }
    }
    return true;
}

QJsonObject readJsonFile(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    return QJsonDocument::fromJson(f.readAll()).object();
}

bool writeJsonFile(const QString &path, const QJsonObject &obj) {
    return writeTextFile(path, QJsonDocument(obj).toJson(QJsonDocument::Indented));
}

QList<QJsonObject> readEventsJsonl(const QString &reportDir) {
    QList<QJsonObject> list;
    QFile f(reportDir + QStringLiteral("/events.jsonl"));
    if (!f.open(QIODevice::ReadOnly)) return list;
    for (const QByteArray &line : f.readAll().split('\n')) {
        if (line.trimmed().isEmpty()) continue;
        const QJsonDocument doc = QJsonDocument::fromJson(line);
        if (doc.isObject()) list.append(doc.object());
    }
    return list;
}

QHash<QString, wv::CaseResult> indexCases(const wv::RunResult &r) {
    QHash<QString, wv::CaseResult> m;
    for (const auto &c : r.cases) m.insert(c.caseId, c);
    return m;
}

class CountingReportStorage : public wv::IReportStorage {
public:
    bool ensureDir(const QString &dirPath, QString *errorOut) override {
        return base().ensureDir(dirPath, errorOut);
    }
    bool appendBytes(const QString &filePath, const QByteArray &bytes, QString *errorOut) override {
        return base().appendBytes(filePath, bytes, errorOut);
    }
    bool writeAtomic(const QString &filePath, const QByteArray &bytes, QString *errorOut) override {
        if (filePath.endsWith(QLatin1String("/.published"))) {
            publishedWrites += 1;
        }
        return base().writeAtomic(filePath, bytes, errorOut);
    }
    bool renameFile(const QString &srcPath, const QString &dstPath, QString *errorOut) override {
        return base().renameFile(srcPath, dstPath, errorOut);
    }
    bool verifyNonEmptyFile(const QString &filePath, QString *errorOut) override {
        return base().verifyNonEmptyFile(filePath, errorOut);
    }
    bool removeFile(const QString &filePath) override {
        return base().removeFile(filePath);
    }
    bool removeDirRecursive(const QString &dirPath) override {
        return base().removeDirRecursive(dirPath);
    }

    int publishedWrites = 0;

private:
    wv::IReportStorage &base() { return wv::ReportWriter::defaultStorage(); }
};

struct ReviewMockSpy {
    int startCalls = 0;
    int stopCalls = 0;
    int closeCalls = 0;
    bool runningAtEnd = false;
    QList<quint32> stuckKeysAtEnd;
};

struct ReviewMockConfig {
    QSize initialSize = QSize(432, 216);
    QSize grownSize = QSize(432, 216);
    int growAfterListCalls = 0;
    QString windowTitle = QStringLiteral("WineVerity Fixture");
    bool failStart = false;
    bool supportsPing = true;
    bool supportsPopupProbe = true;
    bool cornerGreenIndicatorOnly = false; // R2 false-positive reproduction (popups=0, bottom-right green rect)
    bool brokenMenuNoDiff = false;         // R2 broken menu
    bool rejectClose = false;              // R4 closeWindow returns false
    std::atomic<bool> *cancelOnClose = nullptr; // R4 cancel during close dispatch
    ReviewMockSpy *spy = nullptr;
};

class ReviewMockDriver : public wv::IDisplayDriver {
public:
    ReviewMockDriver(QString workDir, ReviewMockConfig cfg)
        : m_workDir(std::move(workDir)), m_cfg(cfg) {
        rebuildFrames(m_cfg.initialSize);
    }

    ~ReviewMockDriver() override {
        if (m_cfg.spy) {
            m_cfg.spy->runningAtEnd = m_running;
            m_cfg.spy->stuckKeysAtEnd = m_pressed;
        }
    }

    QString driverName() const override { return QStringLiteral("mock_review_r1r5"); }
    QStringList capabilities() const override {
        return {
            QStringLiteral("display_capture"),
            QStringLiteral("window_match"),
            QStringLiteral("visual_match"),
            QStringLiteral("window_control"),
            QStringLiteral("window_ping"),
            QStringLiteral("keyboard"),
        };
    }

    bool start(int, int, QString *errorOut) override {
        if (m_cfg.spy) m_cfg.spy->startCalls += 1;
        if (m_cfg.failStart) {
            if (errorOut) *errorOut = QStringLiteral("Simulated display startup failure");
            return false;
        }
        m_running = true;
        return true;
    }

    void stop() override {
        if (m_cfg.spy) m_cfg.spy->stopCalls += 1;
        m_running = false;
    }

    bool isRunning() const override { return m_running; }
    QString displayName() const override { return QStringLiteral(":96"); }
    QString xauthFile() const override { return {}; }

    QList<wv::WindowInfo> listWindows() override {
        if (!m_running || m_closed) return {};
        m_listCalls += 1;
        QSize curSize = m_cfg.initialSize;
        if (m_cfg.growAfterListCalls > 0 && m_listCalls >= m_cfg.growAfterListCalls) {
            curSize = m_cfg.grownSize;
        }
        if (curSize != m_baseFrame.size()) {
            rebuildFrames(curSize);
        }
        wv::WindowInfo w;
        w.windowId = 0x420001;
        w.pid = 4242;
        w.title = m_cfg.windowTitle;
        w.wmClass = QStringLiteral("wv-fixture-gui-x86.exe");
        w.geometry = QRect(40, 40, curSize.width(), curSize.height());
        w.supportsPing = m_cfg.supportsPing;
        w.supportsDelete = true;
        return {w};
    }

    bool supportsPopupObservation() const override { return m_cfg.supportsPopupProbe; }

    QList<wv::PopupWindowInfo> listOverrideRedirectPopups() override {
        if (!m_running || m_closed || !m_cfg.supportsPopupProbe) return {};
        if (!m_menuOpen || m_cfg.cornerGreenIndicatorOnly || m_cfg.brokenMenuNoDiff) return {};
        wv::PopupWindowInfo pop;
        pop.windowId = 0x420099;
        pop.pid = 4242;
        pop.wmClass = QStringLiteral("#32768");
        pop.windowType = QStringLiteral("popup_menu");
        pop.menuLabel = QStringLiteral("File");
        pop.menuItems = QStringList{QStringLiteral("Status"), QStringLiteral("Exit")};
        pop.geometry = QRect(48, 66, 150, 88);
        return {pop};
    }

    quint64 activeWindow() override {
        return (m_running && !m_closed) ? 0x420001 : 0;
    }

    QImage captureScreen() override { return currentFrame(); }
    QImage captureWindow(quint64) override { return currentFrame(); }

    bool sendClick(int, int, int = 1) override { return m_running; }
    bool sendKeySym(quint32 ks) override {
        if (!sendKeyDown(ks)) return false;
        return sendKeyUp(ks);
    }

    bool sendKeyDown(quint32 ks) override {
        if (!m_running) return false;
        m_pressed.append(ks);
        if (ks == 0xffe9) m_altDown = true;
        if ((ks == 'f' || ks == 'F') && m_altDown) {
            if (m_cfg.cornerGreenIndicatorOnly) {
                m_cornerLit = true;
            } else if (!m_cfg.brokenMenuNoDiff) {
                m_menuOpen = true;
            }
        }
        if (ks == 0xff1b) {
            m_menuOpen = false;
            m_cornerLit = false;
        }
        return true;
    }

    bool sendKeyUp(quint32 ks) override {
        m_pressed.removeAll(ks);
        if (ks == 0xffe9) m_altDown = false;
        return true;
    }

    void releaseAllKeys() override {
        m_pressed.clear();
        m_altDown = false;
    }

    bool activateWindow(quint64) override { return m_running && !m_closed; }

    bool closeWindow(quint64) override {
        if (m_cfg.spy) m_cfg.spy->closeCalls += 1;
        if (m_cfg.cancelOnClose) {
            m_cfg.cancelOnClose->store(true);
            return true;
        }
        if (m_cfg.rejectClose) {
            return false;
        }
        m_closed = true;
        const QString sandboxRoot = QFileInfo(m_workDir).dir().absolutePath();
        QFile f(sandboxRoot + QStringLiteral("/home/.wv_close_flag"));
        if (f.open(QIODevice::WriteOnly)) f.write("close");
        return true;
    }

    bool pingWindow(quint64, int, int *elapsedMsOut = nullptr) override {
        if (elapsedMsOut) *elapsedMsOut = 5;
        return m_running && !m_closed && m_cfg.supportsPing;
    }

private:
    void rebuildFrames(const QSize &sz) {
        m_baseFrame = QImage(sz, QImage::Format_RGB32);
        m_baseFrame.fill(QColor(236, 242, 248));
        QPainter p(&m_baseFrame);
        p.fillRect(0, 0, sz.width(), 24, QColor(220, 226, 232));
        p.fillRect(20, 44, qMax(60, sz.width() - 40), 40, QColor(42, 110, 187));

        m_menuFrame = m_baseFrame;
        QPainter pm(&m_menuFrame);
        pm.fillRect(8, 26, 150, 88, QColor(255, 255, 255));
        pm.setPen(QPen(QColor(40, 40, 40), 2));
        pm.drawRect(8, 26, 150, 88);
        pm.fillRect(16, 36, 130, 20, QColor(42, 110, 187));
        pm.fillRect(16, 66, 130, 20, QColor(210, 215, 220));

        // Exact reproduction of review evidence menu-false-positive.png (bottom-right green rect)
        m_cornerFrame = m_baseFrame;
        QPainter pc(&m_cornerFrame);
        const int rw = qMax(65, sz.width() / 6);
        const int rh = qMax(40, sz.height() / 5);
        pc.fillRect(sz.width() - rw - 16, sz.height() - rh - 16, rw, rh, QColor(34, 177, 76));
    }

    QImage currentFrame() const {
        if (m_menuOpen) return m_menuFrame;
        if (m_cornerLit) return m_cornerFrame;
        return m_baseFrame;
    }

    QString m_workDir;
    ReviewMockConfig m_cfg;
    bool m_running = false;
    bool m_closed = false;
    bool m_altDown = false;
    bool m_menuOpen = false;
    bool m_cornerLit = false;
    int m_listCalls = 0;
    QList<quint32> m_pressed;
    QImage m_baseFrame;
    QImage m_menuFrame;
    QImage m_cornerFrame;
};

} // namespace

class TestM1cReviewR1R5 : public QObject {
    Q_OBJECT

private slots:
    // Batch 1: RunSession, RunRecorder, RunFinalizer, partial init cleanup
    void testBatch1_PartialSandboxInitCleanedUp();
    void testBatch1_RepeatedFinishPublishesAtMostOnceAndDeduplicatesCallbacks();

    // Batch 2: ActionRegistry <-> StepExecutor handler completeness
    void testBatch2_AllImplementedActionsRegisteredInStepExecutor();

    // R1: Window size threshold, custom step id, exact match & delayed growth
    void testR1_WindowSizeThresholdCustomStepIdAndGrowth();

    // R2: Corner indicator rejected, login dialog blocked (0 defects), unsupported popup probe, cross-case isolation
    void testR2_CornerIndicatorRejectedLoginBlockedAndIsolation();

    // R3: Platform applicability pre-check, zero steps/screenshots, stable coverage denominator
    void testR3_PlatformApplicabilityAndCoverageDenominator();

    // R4 & A06: rejectClose, cancelBeforeStart, cancelAfterPlanFreeze, cancelDuringClose, repeated isolation
    void testR4_RejectCloseAndCancelStagesAndA06();

    // R5: ArchiveValidator strict publish marker, corrupt marker never downgraded, legacy opt-in, CLI compare exit code
    void testR5_ArchiveValidatorAndStrictCompare();
};

void TestM1cReviewR1R5::testBatch1_PartialSandboxInitCleanedUp() {
    QTemporaryDir td;
    QVERIFY(td.isValid());

    const QString corruptDeb = td.filePath(QStringLiteral("corrupt.deb"));
    QVERIFY(writeTextFile(corruptDeb, "not-a-valid-deb-archive"));

    wv::AppManifest m;
    m.inputPath = corruptDeb;
    m.inputType = QStringLiteral("deb");
    wv::CandidateEntry e;
    e.entryId = QStringLiteral("corrupt");

    {
        wv::L1Sandbox sb(QStringLiteral("batch1_partial_clean_") + wv::ReportWriter::generateRunId(QStringLiteral("p1")));
        QString rc, err;
        QVERIFY(!sb.prepare(m, e, &rc, &err));
        QCOMPARE(rc, QStringLiteral("DEB_UNPACK_FAILED"));
        QVERIFY(sb.hasAllocatedResources());
        QVERIFY(QFileInfo::exists(sb.paths().sandboxRoot));

        QString detail;
        const wv::CleanupStatus cst = sb.cleanup(false, &detail);
        QCOMPARE(wv::toString(cst), QStringLiteral("OK"));
        QVERIFY(!QFileInfo::exists(sb.paths().sandboxRoot));
    }

    {
        wv::L1Sandbox sb(QStringLiteral("batch1_partial_retain_") + wv::ReportWriter::generateRunId(QStringLiteral("p2")));
        QString rc, err;
        QVERIFY(!sb.prepare(m, e, &rc, &err));
        QVERIFY(sb.hasAllocatedResources());

        QString detail;
        const wv::CleanupStatus cst = sb.cleanup(true, &detail);
        QCOMPARE(wv::toString(cst), QStringLiteral("RETAINED"));
        QVERIFY(QFileInfo::exists(sb.paths().sandboxRoot));
        QDir(sb.paths().sandboxRoot).removeRecursively();
    }
}

void TestM1cReviewR1R5::testBatch1_RepeatedFinishPublishesAtMostOnceAndDeduplicatesCallbacks() {
    QTemporaryDir td;
    QVERIFY(td.isValid());

    CountingReportStorage storage;
    int caseCallbackCount = 0;

    wv::RunOptions opts;
    opts.inputPath = td.filePath(QStringLiteral("dummy.deb"));
    opts.reportBaseDir = td.filePath(QStringLiteral("reports"));
    opts.reportStorage = &storage;
    opts.callbacks.onCaseUpdated = [&](const wv::CaseResult &) {
        caseCallbackCount += 1;
    };

    wv::RunSession session(opts, {});
    wv::RunRecorder recorder(session);
    wv::RunFinalizer finalizer(session, recorder);

    QVERIFY(recorder.ensureReportTree());

    wv::TestCaseSpec sp;
    sp.caseId = QStringLiteral("TC-B1-001");
    sp.name = QStringLiteral("Batch 1 Case");
    sp.category = wv::CategoryId::Lifecycle;
    sp.severity = wv::Severity::P0;
    sp.required = true;
    sp.source = wv::CaseSource::Fixed;
    session.result().plan.cases.append(sp);

    wv::CaseResult cr;
    cr.caseId = sp.caseId;
    cr.name = sp.name;
    cr.category = sp.category;
    cr.severity = sp.severity;
    cr.required = sp.required;
    cr.source = sp.source;
    cr.status = wv::CaseStatus::Pass;
    cr.assertionsPassed = 1;

    recorder.recordCaseResult(cr);
    recorder.recordCaseResult(cr);
    QCOMPARE(caseCallbackCount, 1);
    QCOMPARE(session.result().cases.size(), 1);

    const wv::RunOutcome out1 = finalizer.finish(true);
    const wv::RunOutcome out2 = finalizer.finish(true);
    QVERIFY(out1.published);
    QVERIFY(out2.published);
    QCOMPARE(finalizer.publishAttemptCount(), 1);
    QCOMPARE(storage.publishedWrites, 1);
    QCOMPARE(wv::toString(out2.result.summary.verdict), QStringLiteral("PASS"));
}

void TestM1cReviewR1R5::testBatch2_AllImplementedActionsRegisteredInStepExecutor() {
    QString err;
    const wv::ActionRegistry reg = wv::ActionRegistry::loadForProfilesDir(
        QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles"), &err);
    QVERIFY2(reg.isLoaded(), qPrintable(err));

    const wv::StepExecutor exec = wv::StepExecutor::createDefault();
    int implementedCount = 0;
    for (const QString &name : reg.actionNames()) {
        if (reg.isImplemented(name)) {
            implementedCount += 1;
            QVERIFY2(exec.hasHandler(name), qPrintable(QStringLiteral("Missing StepExecutor handler for ") + name));
        }
    }
    QVERIFY(implementedCount >= 19);
}

void TestM1cReviewR1R5::testR1_WindowSizeThresholdCustomStepIdAndGrowth() {
    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString debPath = buildMockToolDeb(td);
    QVERIFY(!debPath.isEmpty());

    const QString profDir = td.filePath(QStringLiteral("profiles_r1"));
    QVERIFY(copyProfilesDir(QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles"), profDir));

    // Mutate BASE-02 s3 -> s3_custom with min_width=800, min_height=600, timeout_ms=700
    const QString l0Path = profDir + QStringLiteral("/baseline_l0.json");
    QJsonObject l0 = readJsonFile(l0Path);
    QJsonArray cases = l0.value(QLatin1String("cases")).toArray();
    bool patched = false;
    for (int i = 0; i < cases.size(); ++i) {
        QJsonObject c = cases[i].toObject();
        if (c.value(QLatin1String("case_id")).toString() != QLatin1String("BASE-02")) continue;
        QJsonArray steps = c.value(QLatin1String("steps")).toArray();
        for (int s = 0; s < steps.size(); ++s) {
            QJsonObject st = steps[s].toObject();
            if (st.value(QLatin1String("action")).toString() == QLatin1String("assert_window_ready")) {
                st.insert(QStringLiteral("id"), QStringLiteral("s3_custom"));
                st.insert(QStringLiteral("min_width"), 800);
                st.insert(QStringLiteral("min_height"), 600);
                st.insert(QStringLiteral("timeout_ms"), 700);
                steps[s] = st;
                patched = true;
            }
        }
        c.insert(QStringLiteral("steps"), steps);
        cases[i] = c;
    }
    QVERIFY(patched);
    l0.insert(QStringLiteral("cases"), cases);
    QVERIFY(writeJsonFile(l0Path, l0));

    auto runWithSize = [&](const QString &tag, QSize initSz, QSize grownSz, int growAt) {
        ReviewMockConfig cfg;
        cfg.initialSize = initSz;
        cfg.grownSize = grownSz;
        cfg.growAfterListCalls = growAt;
        wv::TestRunner runner([cfg](const QString &w) -> wv::IDisplayDriver * {
            return new ReviewMockDriver(w, cfg);
        });
        wv::RunOptions opts;
        opts.inputPath = debPath;
        opts.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL");
        opts.profilesDir = profDir;
        opts.reportBaseDir = td.filePath(QStringLiteral("reports_") + tag);
        opts.steadySampleMsOverride = 120;
        opts.gracefulExitTimeoutMsOverride = 2000;
        return runner.run(opts);
    };

    // 1a. Persistent 432x216 window MUST FAIL BASE-02 with WINDOW_SIZE_BELOW_THRESHOLD and custom step_id s3_custom
    {
        const wv::RunOutcome out = runWithSize(QStringLiteral("small"), QSize(432, 216), QSize(432, 216), 0);
        QVERIFY2(out.published, qPrintable(out.publishError));
        QCOMPARE(wv::toString(out.result.summary.verdict), QStringLiteral("FAIL"));
        const auto byId = indexCases(out.result);
        QCOMPARE(wv::toString(byId[QStringLiteral("BASE-02")].status), QStringLiteral("FAIL"));
        QCOMPARE(byId[QStringLiteral("BASE-02")].reasonCode, QStringLiteral("WINDOW_SIZE_BELOW_THRESHOLD"));
        QVERIFY(!out.result.defects.isEmpty());
        QCOMPARE(out.result.defects.first().stepId, QStringLiteral("s3_custom"));

        bool sawCustomEvent = false;
        for (const auto &ev : readEventsJsonl(out.reportDir)) {
            if (ev.value(QLatin1String("case_id")).toString() == QLatin1String("BASE-02")
                && ev.value(QLatin1String("step_id")).toString() == QLatin1String("s3_custom")
                && ev.value(QLatin1String("reason_code")).toString() == QLatin1String("WINDOW_SIZE_BELOW_THRESHOLD")) {
                sawCustomEvent = true;
                QVERIFY(ev.value(QLatin1String("detail")).toString().contains(QStringLiteral("432x216")));
                QVERIFY(ev.value(QLatin1String("detail")).toString().contains(QStringLiteral("800x600")));
            }
        }
        QVERIFY(sawCustomEvent);

        // replay_recipe.json preserves exact frozen s3_custom & 800x600 parameters
        const QJsonObject recipe = readJsonFile(out.reportDir + QStringLiteral("/replay_bundle/replay_recipe.json"));
        bool recipeHasCustom = false;
        for (const QJsonValue &cv : recipe.value(QLatin1String("cases")).toArray()) {
            const QJsonObject c = cv.toObject();
            if (c.value(QLatin1String("case_id")).toString() != QLatin1String("BASE-02")) continue;
            for (const QJsonValue &sv : c.value(QLatin1String("steps")).toArray()) {
                const QJsonObject s = sv.toObject();
                if (s.value(QLatin1String("id")).toString() == QLatin1String("s3_custom")
                    && s.value(QLatin1String("min_width")).toInt() == 800
                    && s.value(QLatin1String("min_height")).toInt() == 600) {
                    recipeHasCustom = true;
                }
            }
        }
        QVERIFY(recipeHasCustom);
    }

    // 1b. Exact threshold 800x600 PASSES
    {
        const wv::RunOutcome out = runWithSize(QStringLiteral("exact"), QSize(800, 600), QSize(800, 600), 0);
        QVERIFY2(out.published, qPrintable(out.publishError));
        QCOMPARE(wv::toString(out.result.summary.verdict), QStringLiteral("PASS"));
        QCOMPARE(wv::toString(indexCases(out.result)[QStringLiteral("BASE-02")].status), QStringLiteral("PASS"));
    }

    // 1c. Starts small (432x216) then grows to 800x600 within timeout_ms -> PASSES
    {
        const wv::RunOutcome out = runWithSize(QStringLiteral("grows"), QSize(432, 216), QSize(800, 600), 3);
        QVERIFY2(out.published, qPrintable(out.publishError));
        QCOMPARE(wv::toString(out.result.summary.verdict), QStringLiteral("PASS"));
        QCOMPARE(wv::toString(indexCases(out.result)[QStringLiteral("BASE-02")].status), QStringLiteral("PASS"));
    }
}

void TestM1cReviewR1R5::testR2_CornerIndicatorRejectedLoginBlockedAndIsolation() {
    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString debPath = buildMockToolDeb(td);
    QVERIFY(!debPath.isEmpty());
    const QString srcProfiles = QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles");

    auto runCfg = [&](const QString &tag, ReviewMockConfig cfg, const QString &profDir = QString()) {
        wv::TestRunner runner([cfg](const QString &w) -> wv::IDisplayDriver * {
            return new ReviewMockDriver(w, cfg);
        });
        wv::RunOptions opts;
        opts.inputPath = debPath;
        opts.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL");
        opts.profilesDir = profDir.isEmpty() ? srcProfiles : profDir;
        opts.reportBaseDir = td.filePath(QStringLiteral("reports_") + tag);
        opts.steadySampleMsOverride = 120;
        opts.gracefulExitTimeoutMsOverride = 2000;
        return runner.run(opts);
    };

    // 2a. Bottom-right green corner indicator (popups=0, pixel_diff>0.01) MUST FAIL (not false PASS!)
    {
        ReviewMockConfig cfg;
        cfg.cornerGreenIndicatorOnly = true;
        const wv::RunOutcome out = runCfg(QStringLiteral("corner"), cfg);
        QVERIFY2(out.published, qPrintable(out.publishError));
        QCOMPARE(wv::toString(out.result.summary.verdict), QStringLiteral("FAIL"));
        const auto byId = indexCases(out.result);
        QCOMPARE(wv::toString(byId[QStringLiteral("TC-UTL-002")].status), QStringLiteral("FAIL"));
        QCOMPARE(byId[QStringLiteral("TC-UTL-002")].reasonCode, QStringLiteral("MENU_NOT_OPENED"));
        QCOMPARE(out.result.summary.totalUniqueDefects, 1);
        QCOMPARE(out.result.defects.first().stepId, QStringLiteral("s3"));
    }

    // 2b. Broken menu (no popup, no diff) MUST still FAIL independently
    {
        ReviewMockConfig cfg;
        cfg.brokenMenuNoDiff = true;
        const wv::RunOutcome out = runCfg(QStringLiteral("broken"), cfg);
        QVERIFY2(out.published, qPrintable(out.publishError));
        QCOMPARE(wv::toString(out.result.summary.verdict), QStringLiteral("FAIL"));
        const auto byId = indexCases(out.result);
        QCOMPARE(wv::toString(byId[QStringLiteral("TC-UTL-002")].status), QStringLiteral("FAIL"));
        QCOMPARE(byId[QStringLiteral("TC-UTL-002")].reasonCode, QStringLiteral("MENU_NOT_OPENED"));
    }

    // 2c. Login dialog under login_strategy=skip -> TC-UTL-002 BLOCKED / LOGIN_REQUIRED, 0 defects, verdict INCOMPLETE!
    {
        ReviewMockConfig cfg;
        cfg.windowTitle = QStringLiteral("WineVerity Sign In");
        const wv::RunOutcome out = runCfg(QStringLiteral("login_required"), cfg);
        QVERIFY2(out.published, qPrintable(out.publishError));
        QCOMPARE(wv::toString(out.result.summary.verdict), QStringLiteral("INCOMPLETE"));
        QCOMPARE(out.result.summary.totalUniqueDefects, 0);
        const auto byId = indexCases(out.result);
        QCOMPARE(wv::toString(byId[QStringLiteral("BASE-02")].status), QStringLiteral("PASS"));
        QCOMPARE(wv::toString(byId[QStringLiteral("TC-UTL-002")].status), QStringLiteral("BLOCKED"));
        QCOMPARE(byId[QStringLiteral("TC-UTL-002")].reasonCode, QStringLiteral("LOGIN_REQUIRED"));
    }

    // 2d. Optional case requiring STANDARD_FILE_MENU under login dialog -> SKIP / LOGIN_REQUIRED, 0 defects
    {
        const QString optProfDir = td.filePath(QStringLiteral("profiles_opt_login"));
        QVERIFY(copyProfilesDir(srcProfiles, optProfDir));
        const QString utlPath = optProfDir + QStringLiteral("/utility_tool.json");
        QJsonObject utl = readJsonFile(utlPath);
        QJsonArray cases = utl.value(QLatin1String("cases")).toArray();
        for (int i = 0; i < cases.size(); ++i) {
            QJsonObject c = cases[i].toObject();
            if (c.value(QLatin1String("case_id")).toString() == QLatin1String("TC-UTL-002")) {
                c.insert(QStringLiteral("required"), false);
                cases[i] = c;
            }
        }
        utl.insert(QStringLiteral("cases"), cases);
        QVERIFY(writeJsonFile(utlPath, utl));

        ReviewMockConfig cfg;
        cfg.windowTitle = QStringLiteral("WineVerity Sign In");
        const wv::RunOutcome out = runCfg(QStringLiteral("login_optional"), cfg, optProfDir);
        QVERIFY2(out.published, qPrintable(out.publishError));
        QCOMPARE(out.result.summary.totalUniqueDefects, 0);
        const auto byId = indexCases(out.result);
        QCOMPARE(wv::toString(byId[QStringLiteral("TC-UTL-002")].status), QStringLiteral("SKIP"));
        QCOMPARE(byId[QStringLiteral("TC-UTL-002")].reasonCode, QStringLiteral("LOGIN_REQUIRED"));
    }

    // 2e. Backend lacking popup observation -> BLOCKED / MENU_OBSERVATION_UNSUPPORTED, 0 defects
    {
        ReviewMockConfig cfg;
        cfg.supportsPopupProbe = false;
        const wv::RunOutcome out = runCfg(QStringLiteral("no_popup_probe"), cfg);
        QVERIFY2(out.published, qPrintable(out.publishError));
        QCOMPARE(out.result.summary.totalUniqueDefects, 0);
        QCOMPARE(wv::toString(out.result.summary.verdict), QStringLiteral("INCOMPLETE"));
        const auto byId = indexCases(out.result);
        QCOMPARE(wv::toString(byId[QStringLiteral("TC-UTL-002")].status), QStringLiteral("BLOCKED"));
        QCOMPARE(byId[QStringLiteral("TC-UTL-002")].reasonCode, QStringLiteral("MENU_OBSERVATION_UNSUPPORTED"));
    }

    // 2f. Cross-case frame_ref isolation: Case 1's bound frame cannot leak into Case 2's StepExecutionContext
    {
        wv::RunOptions opts;
        opts.inputPath = debPath;
        opts.reportBaseDir = td.filePath(QStringLiteral("reports_iso_ctx"));
        wv::RunSession session(opts, [](const QString &w) -> wv::IDisplayDriver * {
            return new ReviewMockDriver(w, ReviewMockConfig{});
        });
        QString regErr;
        session.actionRegistry() = wv::ActionRegistry::loadForProfilesDir(srcProfiles, &regErr);
        QVERIFY2(session.actionRegistry().isLoaded(), qPrintable(regErr));
        QString derr;
        QVERIFY(session.createDisplayDriver(&derr));
        session.mainWindowReady = true;
        session.mainWindow = session.display()->listWindows().first();
        wv::RunRecorder recorder(session);
        QVERIFY(recorder.ensureReportTree());

        const wv::StepExecutor exec = wv::StepExecutor::createDefault();

        wv::StepExecutionContext ctxCase1;
        ctxCase1.caseId = QStringLiteral("CASE-1");
        wv::StepSpec capStep;
        capStep.id = QStringLiteral("s1");
        capStep.action = QStringLiteral("capture_frame");
        capStep.params = QJsonObject{{"bind", "shared_ref"}, {"tag", "case1_shot"}};
        const wv::StepResult r1 = exec.execute(capStep, ctxCase1, session, recorder);
        QCOMPARE(wv::toString(r1.outcome), QStringLiteral("PASS"));
        QVERIFY(ctxCase1.boundFrames.contains(QStringLiteral("shared_ref")));

        wv::StepExecutionContext ctxCase2;
        ctxCase2.caseId = QStringLiteral("CASE-2");
        wv::StepSpec assertStep;
        assertStep.id = QStringLiteral("s1");
        assertStep.action = QStringLiteral("assert_menu_state");
        assertStep.params = QJsonObject{{"expected", "open"}, {"baseline_ref", "shared_ref"}};
        const wv::StepResult r2 = exec.execute(assertStep, ctxCase2, session, recorder);
        QCOMPARE(wv::toString(r2.outcome), QStringLiteral("BLOCKED"));
        QCOMPARE(r2.reasonCode, QStringLiteral("BASELINE_EVIDENCE_MISSING"));
    }
}

void TestM1cReviewR1R5::testR3_PlatformApplicabilityAndCoverageDenominator() {
    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString debPath = buildMockToolDeb(td);
    QVERIFY(!debPath.isEmpty());

    const QString profDir = td.filePath(QStringLiteral("profiles_r3"));
    QVERIFY(copyProfilesDir(QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles"), profDir));

    // Set TC-UTL-003 platforms to ["WINDOWS"] only
    const QString utlPath = profDir + QStringLiteral("/utility_tool.json");
    QJsonObject utl = readJsonFile(utlPath);
    QJsonArray cases = utl.value(QLatin1String("cases")).toArray();
    bool patched = false;
    for (int i = 0; i < cases.size(); ++i) {
        QJsonObject c = cases[i].toObject();
        if (c.value(QLatin1String("case_id")).toString() == QLatin1String("TC-UTL-003")) {
            c.insert(QStringLiteral("platforms"), QJsonArray{QStringLiteral("WINDOWS")});
            cases[i] = c;
            patched = true;
        }
    }
    QVERIFY(patched);
    utl.insert(QStringLiteral("cases"), cases);
    QVERIFY(writeJsonFile(utlPath, utl));

    // 3a. Normal Wine run: TC-UTL-003 is N/A with 0 steps/screenshots; coverage = 8/8 (100.0%)
    {
        wv::TestRunner runner([](const QString &w) -> wv::IDisplayDriver * {
            return new ReviewMockDriver(w, ReviewMockConfig{});
        });
        wv::RunOptions opts;
        opts.inputPath = debPath;
        opts.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL");
        opts.profilesDir = profDir;
        opts.reportBaseDir = td.filePath(QStringLiteral("reports_r3_normal"));
        opts.steadySampleMsOverride = 120;
        opts.gracefulExitTimeoutMsOverride = 2000;

        const wv::RunOutcome out = runner.run(opts);
        QVERIFY2(out.published, qPrintable(out.publishError));
        QCOMPARE(wv::toString(out.result.summary.verdict), QStringLiteral("PASS"));
        QCOMPARE(out.result.summary.fixedTotal.applicable, 8);
        QCOMPARE(out.result.summary.fixedTotal.na, 1);
        QCOMPARE(out.result.summary.fixedCoverageRateText, QStringLiteral("8/8 (100.0%)"));

        const auto byId = indexCases(out.result);
        QCOMPARE(wv::toString(byId[QStringLiteral("TC-UTL-003")].status), QStringLiteral("N/A"));
        QCOMPARE(byId[QStringLiteral("TC-UTL-003")].reasonCode, QStringLiteral("PLATFORM_NOT_APPLICABLE"));
        QVERIFY(byId[QStringLiteral("TC-UTL-003")].evidencePaths.isEmpty());

        for (const auto &ev : readEventsJsonl(out.reportDir)) {
            if (ev.value(QLatin1String("case_id")).toString() == QLatin1String("TC-UTL-003")) {
                QVERIFY2(ev.value(QLatin1String("step_id")).toString().isEmpty(),
                         "Non-applicable WINDOWS-only case must execute zero steps in Wine!");
            }
        }
        const QStringList shots = QDir(out.reportDir + QStringLiteral("/assets/screenshots"))
                                      .entryList({QStringLiteral("*TC-UTL-003*")}, QDir::Files);
        QVERIFY(shots.isEmpty());
    }

    // 3b. Early display failure: coverage denominator remains 8 (0/8 (0.0%)), TC-UTL-003 stays N/A!
    {
        ReviewMockConfig failCfg;
        failCfg.failStart = true;
        wv::TestRunner runner([failCfg](const QString &w) -> wv::IDisplayDriver * {
            return new ReviewMockDriver(w, failCfg);
        });
        wv::RunOptions opts;
        opts.inputPath = debPath;
        opts.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL");
        opts.profilesDir = profDir;
        opts.reportBaseDir = td.filePath(QStringLiteral("reports_r3_early_block"));

        const wv::RunOutcome out = runner.run(opts);
        QVERIFY2(out.published, qPrintable(out.publishError));
        QCOMPARE(wv::toString(out.result.summary.verdict), QStringLiteral("INCOMPLETE"));
        QCOMPARE(out.result.summary.fixedTotal.applicable, 8);
        QCOMPARE(out.result.summary.fixedTotal.na, 1);
        QCOMPARE(out.result.summary.fixedCoverageRateText, QStringLiteral("0/8 (0.0%)"));
        QCOMPARE(wv::toString(indexCases(out.result)[QStringLiteral("TC-UTL-003")].status), QStringLiteral("N/A"));
    }
}

void TestM1cReviewR1R5::testR4_RejectCloseAndCancelStagesAndA06() {
    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString debPath = buildMockToolDeb(td);
    QVERIFY(!debPath.isEmpty());
    const QString profilesDir = QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles");

    // 4a. closeWindow returns false -> BASE-06 s1 BLOCKED / WINDOW_CLOSE_DISPATCH_FAILED, s2 not run, 0 defects, cleanup OK
    {
        ReviewMockSpy spy;
        ReviewMockConfig cfg;
        cfg.rejectClose = true;
        cfg.spy = &spy;
        wv::TestRunner runner([cfg](const QString &w) -> wv::IDisplayDriver * {
            return new ReviewMockDriver(w, cfg);
        });
        wv::RunOptions opts;
        opts.inputPath = debPath;
        opts.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL");
        opts.profilesDir = profilesDir;
        opts.reportBaseDir = td.filePath(QStringLiteral("reports_r4_reject_close"));
        opts.steadySampleMsOverride = 120;
        opts.gracefulExitTimeoutMsOverride = 1500;

        const wv::RunOutcome out = runner.run(opts);
        QVERIFY2(out.published, qPrintable(out.publishError));
        QCOMPARE(wv::toString(out.result.summary.verdict), QStringLiteral("INCOMPLETE"));
        QCOMPARE(out.result.summary.totalUniqueDefects, 0);
        QCOMPARE(wv::toString(out.result.cleanupStatus), QStringLiteral("OK"));
        QVERIFY(!QFileInfo::exists(out.sandboxRootPath));
        QVERIFY(!spy.runningAtEnd);

        const auto byId = indexCases(out.result);
        QCOMPARE(wv::toString(byId[QStringLiteral("BASE-06")].status), QStringLiteral("BLOCKED"));
        QCOMPARE(byId[QStringLiteral("BASE-06")].reasonCode, QStringLiteral("WINDOW_CLOSE_DISPATCH_FAILED"));

        bool sawS1Blocked = false;
        bool sawS2 = false;
        for (const auto &ev : readEventsJsonl(out.reportDir)) {
            if (ev.value(QLatin1String("case_id")).toString() != QLatin1String("BASE-06")) continue;
            const QString sid = ev.value(QLatin1String("step_id")).toString();
            if (sid == QLatin1String("s1")
                && ev.value(QLatin1String("reason_code")).toString() == QLatin1String("WINDOW_CLOSE_DISPATCH_FAILED")) {
                sawS1Blocked = true;
            }
            if (sid == QLatin1String("s2")) sawS2 = true;
        }
        QVERIFY(sawS1Blocked);
        QVERIFY(!sawS2);
    }

    // 4b. cancelFlag=true BEFORE run() -> 0 display starts, CANCELLED, NOT_NEEDED, coverage N/A, INCOMPLETE
    {
        ReviewMockSpy spy;
        std::atomic<bool> cancelFlag{true};
        wv::TestRunner runner([&spy](const QString &w) -> wv::IDisplayDriver * {
            ReviewMockConfig cfg;
            cfg.spy = &spy;
            return new ReviewMockDriver(w, cfg);
        });
        wv::RunOptions opts;
        opts.inputPath = debPath;
        opts.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL");
        opts.profilesDir = profilesDir;
        opts.reportBaseDir = td.filePath(QStringLiteral("reports_r4_cancel_pre"));
        opts.cancelFlag = &cancelFlag;

        const wv::RunOutcome out = runner.run(opts);
        QVERIFY2(out.published, qPrintable(out.publishError));
        QCOMPARE(spy.startCalls, 0);
        QCOMPARE(wv::toString(out.result.runStatus), QStringLiteral("CANCELLED"));
        QCOMPARE(wv::toString(out.result.cleanupStatus), QStringLiteral("NOT_NEEDED"));
        QCOMPARE(wv::toString(out.result.summary.verdict), QStringLiteral("INCOMPLETE"));
        QCOMPARE(out.result.summary.fixedCoverageRateText, QStringLiteral("N/A"));
    }

    // 4c. cancelFlag flipped right after plan freeze (stage == "plan") -> 0 display starts, coverage 0/9 (0.0%)
    {
        ReviewMockSpy spy;
        std::atomic<bool> cancelFlag{false};
        wv::TestRunner runner([&spy](const QString &w) -> wv::IDisplayDriver * {
            ReviewMockConfig cfg;
            cfg.spy = &spy;
            return new ReviewMockDriver(w, cfg);
        });
        wv::RunOptions opts;
        opts.inputPath = debPath;
        opts.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL");
        opts.profilesDir = profilesDir;
        opts.reportBaseDir = td.filePath(QStringLiteral("reports_r4_cancel_post_plan"));
        opts.cancelFlag = &cancelFlag;
        opts.callbacks.onStage = [&cancelFlag](const QString &stage, const QString &) {
            if (stage == QLatin1String("plan")) {
                cancelFlag.store(true);
            }
        };

        const wv::RunOutcome out = runner.run(opts);
        QVERIFY2(out.published, qPrintable(out.publishError));
        QCOMPARE(spy.startCalls, 0);
        QCOMPARE(wv::toString(out.result.runStatus), QStringLiteral("CANCELLED"));
        QCOMPARE(wv::toString(out.result.cleanupStatus), QStringLiteral("NOT_NEEDED"));
        QCOMPARE(wv::toString(out.result.summary.verdict), QStringLiteral("INCOMPLETE"));
        QCOMPARE(out.result.summary.fixedCoverageRateText, QStringLiteral("0/9 (0.0%)"));
    }

    // 4d. cancelFlag flipped inside closeWindow() during BASE-06 -> earlier 8 PASS kept, BASE-06 SKIP/CANCELLED, single publish
    {
        ReviewMockSpy spy;
        CountingReportStorage storage;
        std::atomic<bool> cancelFlag{false};
        wv::TestRunner runner([&spy, &cancelFlag](const QString &w) -> wv::IDisplayDriver * {
            ReviewMockConfig cfg;
            cfg.spy = &spy;
            cfg.cancelOnClose = &cancelFlag;
            return new ReviewMockDriver(w, cfg);
        });
        wv::RunOptions opts;
        opts.inputPath = debPath;
        opts.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL");
        opts.profilesDir = profilesDir;
        opts.reportBaseDir = td.filePath(QStringLiteral("reports_r4_cancel_close"));
        opts.steadySampleMsOverride = 120;
        opts.gracefulExitTimeoutMsOverride = 1500;
        opts.cancelFlag = &cancelFlag;
        opts.reportStorage = &storage;

        const wv::RunOutcome out = runner.run(opts);
        QVERIFY2(out.published, qPrintable(out.publishError));
        QCOMPARE(storage.publishedWrites, 1);
        QCOMPARE(wv::toString(out.result.runStatus), QStringLiteral("CANCELLED"));
        QCOMPARE(wv::toString(out.result.cleanupStatus), QStringLiteral("OK"));
        QCOMPARE(wv::toString(out.result.summary.verdict), QStringLiteral("INCOMPLETE"));
        QCOMPARE(out.result.summary.fixedTotal.pass, 8);
        QCOMPARE(wv::toString(indexCases(out.result)[QStringLiteral("BASE-06")].status), QStringLiteral("SKIP"));
        QCOMPARE(indexCases(out.result)[QStringLiteral("BASE-06")].reasonCode, QStringLiteral("CANCELLED"));
        QVERIFY(!QFileInfo::exists(out.sandboxRootPath));
        QVERIFY(!spy.runningAtEnd);
    }

    // 4e. A06 fast restart & isolation: cancelled run followed immediately by full run on same deb & reportBaseDir
    {
        const QString sharedReports = td.filePath(QStringLiteral("reports_a06_shared"));
        std::atomic<bool> cancel1{false};
        wv::TestRunner r1([&cancel1](const QString &w) -> wv::IDisplayDriver * {
            ReviewMockConfig cfg;
            cfg.cancelOnClose = &cancel1;
            return new ReviewMockDriver(w, cfg);
        });
        wv::RunOptions o1;
        o1.inputPath = debPath;
        o1.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL");
        o1.profilesDir = profilesDir;
        o1.reportBaseDir = sharedReports;
        o1.steadySampleMsOverride = 100;
        o1.cancelFlag = &cancel1;
        const wv::RunOutcome out1 = r1.run(o1);

        wv::TestRunner r2([](const QString &w) -> wv::IDisplayDriver * {
            return new ReviewMockDriver(w, ReviewMockConfig{});
        });
        wv::RunOptions o2;
        o2.inputPath = debPath;
        o2.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL");
        o2.profilesDir = profilesDir;
        o2.reportBaseDir = sharedReports;
        o2.steadySampleMsOverride = 100;
        const wv::RunOutcome out2 = r2.run(o2);

        QVERIFY(out1.published && out2.published);
        QVERIFY(out1.result.runId != out2.result.runId);
        QVERIFY(out1.reportDir != out2.reportDir);
        QCOMPARE(wv::toString(out1.result.runStatus), QStringLiteral("CANCELLED"));
        QCOMPARE(wv::toString(out2.result.summary.verdict), QStringLiteral("PASS"));
        QVERIFY(!QFileInfo::exists(out1.sandboxRootPath));
        QVERIFY(!QFileInfo::exists(out2.sandboxRootPath));
    }
}

void TestM1cReviewR1R5::testR5_ArchiveValidatorAndStrictCompare() {
    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString srcInstaller = td.filePath(QStringLiteral("sample_installer.deb"));
    QVERIFY(writeTextFile(srcInstaller, "dummy-payload-bytes-for-r5"));

    auto makePublishedRun = [&](const QString &name, wv::CaseStatus status) -> QString {
        const QString dir = td.filePath(name);
        wv::RunResult r;
        r.runId = name;
        r.entryId = QStringLiteral("r5-app");
        r.appName = QStringLiteral("R5 App");
        r.manifest.inputPath = srcInstaller;
        r.manifest.inputType = QStringLiteral("deb");
        r.manifest.inputSha256 = QStringLiteral("0123456789abcdef");
        r.plan.appProfile = QStringLiteral("PROFILE_UTILITY_TOOL");
        r.plan.templateVersion = QStringLiteral("0.2");
        r.telemetry.firstReadyMs = 500;
        r.runStatus = wv::RunStatus::Completed;
        r.cleanupStatus = wv::CleanupStatus::Ok;

        wv::CaseResult cr;
        cr.caseId = QStringLiteral("BASE-02");
        cr.name = QStringLiteral("Ready");
        cr.severity = wv::Severity::P0;
        cr.status = status;
        cr.assertionsPassed = (status == wv::CaseStatus::Pass) ? 1 : 0;
        cr.assertionsFailed = (status == wv::CaseStatus::Fail) ? 1 : 0;
        r.cases = {cr};
        r.summary = wv::ResultAggregator::aggregate(r);
        QString err;
        if (!wv::ReportWriter::publish(dir, r, &err)) return {};
        return dir;
    };

    const QString pubA = makePublishedRun(QStringLiteral("pub-run-a"), wv::CaseStatus::Pass);
    const QString pubB = makePublishedRun(QStringLiteral("pub-run-b"), wv::CaseStatus::Fail);
    QVERIFY(!pubA.isEmpty() && !pubB.isEmpty());

    // 5a. Bare result.json-only directories (exact reproduction of review evidence.json["comparison"]) MUST fail!
    const QString bareA = td.filePath(QStringLiteral("bare-a"));
    const QString bareB = td.filePath(QStringLiteral("bare-b"));
    QDir().mkpath(bareA);
    QDir().mkpath(bareB);
    QVERIFY(QFile::copy(pubA + QStringLiteral("/result.json"), bareA + QStringLiteral("/result.json")));
    QVERIFY(QFile::copy(pubB + QStringLiteral("/result.json"), bareB + QStringLiteral("/result.json")));
    {
        wv::ComparisonReport rep;
        QString err;
        QVERIFY(!wv::ParityComparator::compareRuns(bareA, bareB, {}, &rep, &err));
        QVERIFY2(err.contains(QStringLiteral("PUBLISH_MARKER_MISSING")), qPrintable(err));

        // Even with allowLegacyUnmarked=true, a bare result.json missing report.md/replay_bundle is rejected!
        QVERIFY(!wv::ParityComparator::compareRuns(bareA, bareB, {}, &rep, &err, true));
        QVERIFY2(err.contains(QStringLiteral("REPORT_ARCHIVE_INCOMPLETE")), qPrintable(err));

        // CLI compare on bare directories MUST exit non-zero and output ok=false JSON
        const QString cliBin = QStringLiteral(WV_BUILD_DIR) + QStringLiteral("/src/cli/wineverity-cli");
        QVERIFY2(QFileInfo(cliBin).isExecutable(), qPrintable(cliBin));
        QProcess proc;
        proc.start(cliBin, {QStringLiteral("compare"), bareA, bareB, QStringLiteral("--json")});
        QVERIFY(proc.waitForFinished(15000));
        QCOMPARE(proc.exitCode(), 1);
        const QJsonObject outObj = QJsonDocument::fromJson(proc.readAllStandardOutput()).object();
        QCOMPARE(outObj.value(QLatin1String("ok")).toBool(true), false);
    }

    // 5b. Invalid .published markers (empty, corrupt JSON, path traversal, run_id mismatch, verdict mismatch, missing report.md)
    auto copyDirSimple = [](const QString &src, const QString &dst) {
        QDir().mkpath(dst + QStringLiteral("/replay_bundle"));
        const QStringList rels = {
            QStringLiteral(".published"),
            QStringLiteral("result.json"),
            QStringLiteral("report.md"),
            QStringLiteral("replay_bundle/replay_recipe.json"),
            QStringLiteral("replay_bundle/payload_locator.json"),
            QStringLiteral("replay_bundle/baseline_metrics.json"),
        };
        for (const QString &r : rels) {
            if (!QFile::copy(src + QLatin1Char('/') + r, dst + QLatin1Char('/') + r)) return false;
        }
        return true;
    };

    // Empty .published (rejected in BOTH strict and allowLegacyUnmarked — never silently downgraded!)
    {
        const QString d = td.filePath(QStringLiteral("empty_marker"));
        QVERIFY(copyDirSimple(pubA, d));
        QVERIFY(writeTextFile(d + QStringLiteral("/.published"), ""));
        const auto vStrict = wv::ArchiveValidator::validateReportDir(d, wv::ArchivePolicy::StrictPublished);
        QVERIFY(!vStrict.ok);
        QCOMPARE(vStrict.reasonCode, QStringLiteral("PUBLISH_MARKER_INVALID"));
        const auto vLegacy = wv::ArchiveValidator::validateReportDir(d, wv::ArchivePolicy::AllowLegacyUnmarked);
        QVERIFY(!vLegacy.ok);
        QCOMPARE(vLegacy.reasonCode, QStringLiteral("PUBLISH_MARKER_INVALID"));
    }

    // Corrupt JSON .published
    {
        const QString d = td.filePath(QStringLiteral("corrupt_marker"));
        QVERIFY(copyDirSimple(pubA, d));
        QVERIFY(writeTextFile(d + QStringLiteral("/.published"), "{not-valid-json"));
        const auto v = wv::ArchiveValidator::validateReportDir(d, wv::ArchivePolicy::AllowLegacyUnmarked);
        QVERIFY(!v.ok);
        QCOMPARE(v.reasonCode, QStringLiteral("PUBLISH_MARKER_INVALID"));
    }

    // Path traversal inside .published.files
    {
        const QString d = td.filePath(QStringLiteral("traversal_marker"));
        QVERIFY(copyDirSimple(pubA, d));
        QJsonObject mk = readJsonFile(d + QStringLiteral("/.published"));
        QJsonArray files = mk.value(QLatin1String("files")).toArray();
        files.append(QStringLiteral("../pub-run-b/result.json"));
        mk.insert(QStringLiteral("files"), files);
        QVERIFY(writeJsonFile(d + QStringLiteral("/.published"), mk));
        const auto v = wv::ArchiveValidator::validateReportDir(d, wv::ArchivePolicy::StrictPublished);
        QVERIFY(!v.ok);
        QCOMPARE(v.reasonCode, QStringLiteral("PUBLISH_MARKER_INVALID"));
    }

    // run_id mismatch between .published and result.json
    {
        const QString d = td.filePath(QStringLiteral("runid_mismatch"));
        QVERIFY(copyDirSimple(pubA, d));
        QJsonObject mk = readJsonFile(d + QStringLiteral("/.published"));
        mk.insert(QStringLiteral("run_id"), QStringLiteral("forged-other-run"));
        QVERIFY(writeJsonFile(d + QStringLiteral("/.published"), mk));
        const auto v = wv::ArchiveValidator::validateReportDir(d, wv::ArchivePolicy::StrictPublished);
        QVERIFY(!v.ok);
        QCOMPARE(v.reasonCode, QStringLiteral("ARCHIVE_RUN_ID_MISMATCH"));
        const auto replayChk = wv::ReportWriter::verifyArchivedReplay(d);
        QVERIFY(!replayChk.ok);
        QCOMPARE(replayChk.reasonCode, QStringLiteral("ARCHIVE_RUN_ID_MISMATCH"));
    }

    // verdict mismatch between .published and result.json
    {
        const QString d = td.filePath(QStringLiteral("verdict_mismatch"));
        QVERIFY(copyDirSimple(pubA, d));
        QJsonObject mk = readJsonFile(d + QStringLiteral("/.published"));
        mk.insert(QStringLiteral("verdict"), QStringLiteral("FAIL"));
        QVERIFY(writeJsonFile(d + QStringLiteral("/.published"), mk));
        const auto v = wv::ArchiveValidator::validateReportDir(d, wv::ArchivePolicy::StrictPublished);
        QVERIFY(!v.ok);
        QCOMPARE(v.reasonCode, QStringLiteral("ARCHIVE_VERDICT_MISMATCH"));
    }

    // Missing report.md
    {
        const QString d = td.filePath(QStringLiteral("missing_md"));
        QVERIFY(copyDirSimple(pubA, d));
        QVERIFY(QFile::remove(d + QStringLiteral("/report.md")));
        const auto v = wv::ArchiveValidator::validateReportDir(d, wv::ArchivePolicy::StrictPublished);
        QVERIFY(!v.ok);
        QCOMPARE(v.reasonCode, QStringLiteral("REPORT_ARCHIVE_INCOMPLETE"));
    }

    // 5c. Explicit legacy unmarked archive (no .published, full core files) -> rejected by default, allowed via opt-in
    {
        const QString legA = td.filePath(QStringLiteral("legacy_a"));
        QVERIFY(copyDirSimple(pubA, legA));
        QVERIFY(QFile::remove(legA + QStringLiteral("/.published")));

        wv::ComparisonReport rep;
        QString err;
        QVERIFY(!wv::ParityComparator::compareRuns(legA, pubB, {}, &rep, &err, false));
        QVERIFY2(err.contains(QStringLiteral("PUBLISH_MARKER_MISSING")), qPrintable(err));

        QVERIFY2(wv::ParityComparator::compareRuns(legA, pubB, {}, &rep, &err, true), qPrintable(err));
        QVERIFY(rep.functionalComparable);
        QCOMPARE(rep.firstDivergenceCaseId, QStringLiteral("BASE-02"));
        QVERIFY(rep.attributionNote.contains(QStringLiteral("Legacy unmarked"), Qt::CaseInsensitive));

        // CLI --allow-legacy-unmarked works cleanly
        const QString cliBin = QStringLiteral(WV_BUILD_DIR) + QStringLiteral("/src/cli/wineverity-cli");
        QProcess proc;
        proc.start(cliBin, {QStringLiteral("compare"), legA, pubB, QStringLiteral("--allow-legacy-unmarked"), QStringLiteral("--json")});
        QVERIFY(proc.waitForFinished(15000));
        QCOMPARE(proc.exitCode(), 0);
        const QJsonObject outObj = QJsonDocument::fromJson(proc.readAllStandardOutput()).object();
        QCOMPARE(outObj.value(QLatin1String("ok")).toBool(false), true);
    }

    // 5d. Original installer deleted -> compareRuns STILL SUCCEEDS, while verifyArchivedReplay reports SOURCE_PAYLOAD_MISSING
    {
        QVERIFY(QFile::remove(srcInstaller));
        wv::ComparisonReport rep;
        QString err;
        QVERIFY2(wv::ParityComparator::compareRuns(pubA, pubB, td.filePath(QStringLiteral("cmp_deleted_src")), &rep, &err),
                 qPrintable(err));
        QVERIFY(rep.functionalComparable);
        QCOMPARE(rep.firstDivergenceCaseId, QStringLiteral("BASE-02"));

        const auto replayChk = wv::ReportWriter::verifyArchivedReplay(pubA);
        QVERIFY(!replayChk.ok);
        QCOMPARE(replayChk.reasonCode, QStringLiteral("SOURCE_PAYLOAD_MISSING"));
    }
}

QTEST_MAIN(TestM1cReviewR1R5)
#include "test_m1c_review_r1_r5.moc"
