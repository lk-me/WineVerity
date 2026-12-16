#include "arch/arch_probe.h"
#include "display/display_driver.h"
#include "engine/test_runner.h"
#include "monitor/telemetry_monitor.h"
#include "parity/parity_comparator.h"
#include "plan/plan_compiler.h"
#include "report/archive_validator.h"
#include "report/report_writer.h"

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

bool writeFileBytes(const QString &path, const QByteArray &data, bool executable = false) {
    QDir().mkpath(QFileInfo(path).absolutePath());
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

bool copyProfilesDir(const QString &srcDir, const QString &dstDir) {
    QDir().mkpath(dstDir);
    for (const QString &f : QDir(srcDir).entryList(QDir::Files | QDir::NoDotAndDotDot)) {
        if (!QFile::copy(srcDir + QLatin1Char('/') + f, dstDir + QLatin1Char('/') + f)) return false;
    }
    return true;
}

QJsonObject readJson(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    return QJsonDocument::fromJson(f.readAll()).object();
}

bool writeJson(const QString &path, const QJsonObject &obj) {
    return writeFileBytes(path, QJsonDocument(obj).toJson(QJsonDocument::Indented));
}

QList<QJsonObject> readEvents(const QString &reportDir) {
    QList<QJsonObject> list;
    QFile f(reportDir + QStringLiteral("/events.jsonl"));
    if (!f.open(QIODevice::ReadOnly)) return list;
    for (const QByteArray &line : f.readAll().split('\n')) {
        if (line.trimmed().isEmpty()) continue;
        const QJsonDocument d = QJsonDocument::fromJson(line);
        if (d.isObject()) list.append(d.object());
    }
    return list;
}

QHash<QString, wv::CaseResult> byCaseId(const wv::RunResult &r) {
    QHash<QString, wv::CaseResult> m;
    for (const auto &c : r.cases) m.insert(c.caseId, c);
    return m;
}

QString buildReusableDeb(const QTemporaryDir &td, bool failSecondLaunchWith42, const QString &name = QStringLiteral("reuse.deb")) {
    const QString stage = td.filePath(QStringLiteral("stage_") + name);
    const QString appRoot = stage + QStringLiteral("/opt/exeharbor-apps/wv-r3-tool");
    if (!writeFileBytes(stage + QStringLiteral("/DEBIAN/control"),
                        "Package: wv-r3-tool\nVersion: 1.0.0\nArchitecture: amd64\n"
                        "Maintainer: WineVerity QA <qa@wv.local>\n"
                        "Description: Round 3 regression mock tool\n")) {
        return {};
    }

    const QByteArray script = failSecondLaunchWith42
        ? QByteArray(
              "#!/bin/sh\n"
              "PKG=\"wv-r3-tool\"\n"
              "CKEY=\"r3\"\n"
              "APP_ROOT=\"/opt/exeharbor-apps/wv-r3-tool\"\n"
              "TEMPLATE=\"/opt/exeharbor-apps/wv-r3-tool/template\"\n"
              "MARKER=\"$HOME/.wv_launch_count\"\n"
              "if [ -f \"$MARKER\" ]; then\n"
              "  echo second_exit_42 > \"$HOME/.wv_second_receipt\"\n"
              "  exit 42\n"
              "fi\n"
              "echo first > \"$MARKER\"\n"
              "rm -f \"$HOME/.wv_close_flag\"\n"
              "exec python3 -c \"import os, time, sys\n"
              "flag = os.path.join(os.environ.get('HOME', '/tmp'), '.wv_close_flag')\n"
              "for _ in range(400):\n"
              "    if os.path.exists(flag): sys.exit(0)\n"
              "    time.sleep(0.05)\n"
              "\"\n")
        : QByteArray(
              "#!/bin/sh\n"
              "PKG=\"wv-r3-tool\"\n"
              "CKEY=\"r3\"\n"
              "APP_ROOT=\"/opt/exeharbor-apps/wv-r3-tool\"\n"
              "TEMPLATE=\"/opt/exeharbor-apps/wv-r3-tool/template\"\n"
              "rm -f \"$HOME/.wv_close_flag\"\n"
              "echo started >> \"$HOME/.wv_launch_receipt\"\n"
              "exec python3 -c \"import os, time, sys\n"
              "flag = os.path.join(os.environ.get('HOME', '/tmp'), '.wv_close_flag')\n"
              "for _ in range(400):\n"
              "    if os.path.exists(flag): sys.exit(0)\n"
              "    time.sleep(0.05)\n"
              "\"\n");

    if (!writeFileBytes(appRoot + QStringLiteral("/launch.sh"), script, true)) {
        return {};
    }
    if (!writeFileBytes(stage + QStringLiteral("/usr/share/applications/wv-r3-tool.desktop"),
                        "[Desktop Entry]\nType=Application\nName=WV R3 Tool\n"
                        "Exec=/opt/exeharbor-apps/wv-r3-tool/launch.sh\nCategories=Utility;\n")) {
        return {};
    }

    const QString debPath = td.filePath(name);
    QProcess dpkg;
    dpkg.start(QStringLiteral("dpkg-deb"),
               {QStringLiteral("--root-owner-group"), QStringLiteral("--build"), stage, debPath});
    if (!dpkg.waitForFinished(30000) || dpkg.exitCode() != 0) return {};
    return debPath;
}

enum class SecondLaunchMode {
    Normal,
    NoWindow,          // Never maps window on second launch (for exit-42 / timeout tests)
    BlankWhite,        // Second launch maps a pure white window
    SmallWindow,       // Second launch maps 432x216 when threshold is 800x600
    RejectClose,       // Second launch closeWindow returns false
    RefuseClose,       // Second launch closeWindow returns true but app refuses exit
    CancelDuringWait,  // Flips cancelFlag while waiting for second window
};

struct Round3MockConfig {
    QSize firstSize = QSize(432, 216);
    QSize secondSize = QSize(432, 216);
    SecondLaunchMode secondMode = SecondLaunchMode::Normal;
    bool brokenMenu = false;
    std::atomic<bool> *cancelFlag = nullptr;
};

class Round3MockDriver : public wv::IDisplayDriver {
public:
    Round3MockDriver(QString workDir, Round3MockConfig cfg)
        : m_workDir(std::move(workDir)), m_cfg(cfg) {
        buildFrames(m_cfg.firstSize, &m_base1, &m_menu1);
        buildFrames(m_cfg.secondSize, &m_base2, &m_menu2);
        m_blankFrame = QImage(m_cfg.secondSize, QImage::Format_RGB32);
        m_blankFrame.fill(Qt::white);
    }

    QString driverName() const override { return QStringLiteral("mock_round3"); }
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

    bool start(int, int, QString *) override {
        m_running = true;
        return true;
    }
    void stop() override { m_running = false; }
    bool isRunning() const override { return m_running; }
    QString displayName() const override { return QStringLiteral(":94"); }
    QString xauthFile() const override { return {}; }

    QList<wv::WindowInfo> listWindows() override {
        if (!m_running) return {};
        // Detect if second launch has started (first was closed and close flag removed by launch.sh)
        const QString homeDir = QFileInfo(m_workDir).dir().absolutePath() + QStringLiteral("/home");
        if (m_phase == 1 && m_closedFirst && !QFileInfo::exists(homeDir + QStringLiteral("/.wv_close_flag"))) {
            // Check whether second launch actually wrote receipt or exited 42
            if (QFileInfo::exists(homeDir + QStringLiteral("/.wv_second_receipt"))) {
                m_phase = 2;
                m_secondExited42 = true;
            } else {
                QFile rf(homeDir + QStringLiteral("/.wv_launch_receipt"));
                if (rf.open(QIODevice::ReadOnly)) {
                    int lines = 0;
                    for (const QByteArray &ln : rf.readAll().split('\n')) {
                        if (!ln.trimmed().isEmpty()) lines += 1;
                    }
                    if (lines >= 2) {
                        m_phase = 2;
                    }
                }
            }
        }

        if (m_phase == 1) {
            if (m_closedFirst) return {};
            wv::WindowInfo w;
            w.windowId = 0x510001;
            w.pid = 5101;
            w.title = QStringLiteral("WineVerity Fixture");
            w.wmClass = QStringLiteral("wv-fixture.exe");
            w.geometry = QRect(40, 40, m_cfg.firstSize.width(), m_cfg.firstSize.height());
            w.supportsPing = true;
            w.supportsDelete = true;
            return {w};
        }

        // Phase 2 (second launch)
        if (m_closedSecond || m_secondExited42) return {};
        if (m_cfg.secondMode == SecondLaunchMode::CancelDuringWait && m_cfg.cancelFlag) {
            m_cfg.cancelFlag->store(true);
            return {};
        }
        if (m_cfg.secondMode == SecondLaunchMode::NoWindow) return {};

        wv::WindowInfo w;
        w.windowId = 0x520002;
        w.pid = 5202;
        w.title = QStringLiteral("WineVerity Fixture");
        w.wmClass = QStringLiteral("wv-fixture.exe");
        w.geometry = QRect(40, 40, m_cfg.secondSize.width(), m_cfg.secondSize.height());
        w.supportsPing = true;
        w.supportsDelete = true;
        return {w};
    }

    bool supportsPopupObservation() const override { return true; }

    QList<wv::PopupWindowInfo> listOverrideRedirectPopups() override {
        if (!m_running || !m_menuOpen || m_cfg.brokenMenu) return {};
        wv::PopupWindowInfo pop;
        pop.windowId = 0x510099;
        pop.pid = (m_phase == 1) ? 5101 : 5202;
        pop.wmClass = QStringLiteral("#32768");
        pop.windowType = QStringLiteral("popup_menu");
        pop.menuLabel = QStringLiteral("File");
        pop.menuItems = QStringList{QStringLiteral("Status"), QStringLiteral("Exit")};
        pop.geometry = QRect(48, 66, 150, 88);
        return {pop};
    }

    quint64 activeWindow() override {
        if (!m_running) return 0;
        if (m_phase == 1 && !m_closedFirst) return 0x510001;
        if (m_phase == 2 && !m_closedSecond && !m_secondExited42) return 0x520002;
        return 0;
    }

    QImage captureScreen() override { return currentFrame(); }
    QImage captureWindow(quint64) override { return currentFrame(); }

    bool sendClick(int, int, int = 1) override { return m_running; }
    bool sendKeySym(quint32 ks) override { return sendKeyDown(ks) && sendKeyUp(ks); }

    bool sendKeyDown(quint32 ks) override {
        if (!m_running) return false;
        if (ks == 0xffe9) m_altDown = true;
        if ((ks == 'f' || ks == 'F') && m_altDown && !m_cfg.brokenMenu) m_menuOpen = true;
        if (ks == 0xff1b) m_menuOpen = false;
        if (ks == 0xff0d) {
            return triggerCloseCurrent();
        }
        return true;
    }
    bool sendKeyUp(quint32 ks) override {
        if (ks == 0xffe9) m_altDown = false;
        return true;
    }
    void releaseAllKeys() override { m_altDown = false; }

    bool activateWindow(quint64) override { return m_running; }
    bool closeWindow(quint64) override { return triggerCloseCurrent(); }

    bool pingWindow(quint64, int, int *elapsedMsOut = nullptr) override {
        if (elapsedMsOut) *elapsedMsOut = 6;
        return m_running;
    }

private:
    bool triggerCloseCurrent() {
        const QString homeDir = QFileInfo(m_workDir).dir().absolutePath() + QStringLiteral("/home");
        if (m_phase == 1) {
            m_closedFirst = true;
            QFile f(homeDir + QStringLiteral("/.wv_close_flag"));
            if (f.open(QIODevice::WriteOnly)) f.write("close1");
            return true;
        }
        if (m_cfg.secondMode == SecondLaunchMode::RejectClose) {
            return false;
        }
        if (m_cfg.secondMode == SecondLaunchMode::RefuseClose) {
            return true; // Accepted dispatch, app refuses to close!
        }
        m_closedSecond = true;
        QFile f(homeDir + QStringLiteral("/.wv_close_flag"));
        if (f.open(QIODevice::WriteOnly)) f.write("close2");
        return true;
    }

    static void buildFrames(const QSize &sz, QImage *base, QImage *menu) {
        *base = QImage(sz, QImage::Format_RGB32);
        base->fill(QColor(236, 242, 248));
        QPainter p(base);
        p.fillRect(0, 0, sz.width(), 24, QColor(220, 226, 232));
        p.fillRect(20, 44, qMax(60, sz.width() - 40), 40, QColor(42, 110, 187));

        *menu = *base;
        QPainter pm(menu);
        pm.fillRect(8, 26, 150, 88, QColor(255, 255, 255));
        pm.setPen(QPen(QColor(40, 40, 40), 2));
        pm.drawRect(8, 26, 150, 88);
        pm.fillRect(16, 36, 130, 20, QColor(42, 110, 187));
        pm.fillRect(16, 66, 130, 20, QColor(210, 215, 220));
    }

    QImage currentFrame() const {
        if (m_phase == 2) {
            if (m_cfg.secondMode == SecondLaunchMode::BlankWhite) return m_blankFrame;
            return m_menuOpen ? m_menu2 : m_base2;
        }
        return m_menuOpen ? m_menu1 : m_base1;
    }

    QString m_workDir;
    Round3MockConfig m_cfg;
    bool m_running = false;
    int m_phase = 1;
    bool m_closedFirst = false;
    bool m_closedSecond = false;
    bool m_secondExited42 = false;
    bool m_altDown = false;
    bool m_menuOpen = false;
    QImage m_base1, m_menu1, m_base2, m_menu2, m_blankFrame;
};

} // namespace

class TestM1cReviewRound3 : public QObject {
    Q_OBJECT

private slots:
    // Batch 1
    void testT1_SecondLaunchFailuresNeverSilentPass();
    void testT3_RuleThresholdChangeExcludedFromRegressionWhileRealFailDetected();

    // Batch 2
    void testT4_MenuIdentityRejectsFormatAndTooltipAndBlocksMissingIdentity();
    void testT5_GrowthScreenshotMatchesReadyFrameAndSkipsSmallToolWindow();
    void testT6_TopologicalDependencyOrderAndCrossStageRejection();
    void testT7_CrossFileArchiveMismatchAndMissingReplayHashRejected();

    // Batch 3
    void testT8_TelemetryNoTruncationWarmupAndSustainedCpu();
};

void TestM1cReviewRound3::testT1_SecondLaunchFailuresNeverSilentPass() {
    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString debExit42 = buildReusableDeb(td, true, QStringLiteral("exit42.deb"));
    const QString debNormal = buildReusableDeb(td, false, QStringLiteral("normal.deb"));
    QVERIFY(!debExit42.isEmpty() && !debNormal.isEmpty());
    const QString srcProfiles = QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles");

    auto runSecond = [&](const QString &tag,
                         const QString &deb,
                         Round3MockConfig cfg,
                         bool verifySecond,
                         const QString &profDir = QString(),
                         std::atomic<bool> *cancelFlag = nullptr) {
        cfg.cancelFlag = cancelFlag;
        wv::TestRunner runner([cfg](const QString &w) -> wv::IDisplayDriver * {
            return new Round3MockDriver(w, cfg);
        });
        wv::RunOptions opts;
        opts.inputPath = deb;
        opts.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL");
        opts.profilesDir = profDir.isEmpty() ? srcProfiles : profDir;
        opts.reportBaseDir = td.filePath(QStringLiteral("rep_") + tag);
        opts.verifySecondLaunch = verifySecond;
        opts.steadySampleMsOverride = 100;
        opts.readyTimeoutMsOverride = 1800;
        opts.gracefulExitTimeoutMsOverride = 1200;
        opts.cancelFlag = cancelFlag;
        return runner.run(opts);
    };

    // 1a. Reproducer of evidence["second"]: 2nd launch exits with code 42 without window -> MUST FAIL (never PASS!)
    {
        Round3MockConfig cfg;
        cfg.secondMode = SecondLaunchMode::NoWindow;
        const wv::RunOutcome out = runSecond(QStringLiteral("t1_exit42"), debExit42, cfg, true);
        QVERIFY2(out.published, qPrintable(out.publishError));
        QCOMPARE(wv::toString(out.result.summary.verdict), QStringLiteral("FAIL"));
        QCOMPARE(wv::toString(out.result.cleanupStatus), QStringLiteral("OK"));
        QVERIFY(out.result.telemetry.secondReadyMs < 0);
        const auto cmap = byCaseId(out.result);
        QVERIFY(cmap.contains(QStringLiteral("BASE-02-REUSE")));
        QCOMPARE(wv::toString(cmap[QStringLiteral("BASE-02-REUSE")].status), QStringLiteral("FAIL"));
        QCOMPARE(wv::toString(cmap[QStringLiteral("BASE-02")].status), QStringLiteral("PASS"));
        // Verify BASE-02 was NOT counted twice
        int base02Count = 0;
        for (const auto &c : out.result.cases) {
            if (c.caseId == QLatin1String("BASE-02")) base02Count += 1;
        }
        QCOMPARE(base02Count, 1);
    }

    // 1b. Second launch shows pure blank white screen -> FAIL / BLANK_WINDOW_NOT_READY
    {
        Round3MockConfig cfg;
        cfg.secondMode = SecondLaunchMode::BlankWhite;
        const wv::RunOutcome out = runSecond(QStringLiteral("t1_blank"), debNormal, cfg, true);
        QVERIFY2(out.published, qPrintable(out.publishError));
        QCOMPARE(wv::toString(out.result.summary.verdict), QStringLiteral("FAIL"));
        const auto cmap = byCaseId(out.result);
        QCOMPARE(wv::toString(cmap[QStringLiteral("BASE-02-REUSE")].status), QStringLiteral("FAIL"));
        QCOMPARE(cmap[QStringLiteral("BASE-02-REUSE")].reasonCode, QStringLiteral("BLANK_WINDOW_NOT_READY"));
    }

    // 1c. Second launch window below frozen 800x600 threshold -> FAIL / WINDOW_SIZE_BELOW_THRESHOLD
    {
        const QString prof800 = td.filePath(QStringLiteral("prof_t1_800"));
        QVERIFY(copyProfilesDir(srcProfiles, prof800));
        QJsonObject l0 = readJson(prof800 + QStringLiteral("/baseline_l0.json"));
        QJsonArray cases = l0.value(QLatin1String("cases")).toArray();
        for (int i = 0; i < cases.size(); ++i) {
            QJsonObject c = cases[i].toObject();
            if (c.value(QLatin1String("case_id")).toString() != QLatin1String("BASE-02")) continue;
            QJsonArray steps = c.value(QLatin1String("steps")).toArray();
            for (int s = 0; s < steps.size(); ++s) {
                QJsonObject st = steps[s].toObject();
                if (st.value(QLatin1String("action")).toString() == QLatin1String("assert_window_ready")) {
                    st.insert(QStringLiteral("min_width"), 800);
                    st.insert(QStringLiteral("min_height"), 600);
                    st.insert(QStringLiteral("timeout_ms"), 600);
                    steps[s] = st;
                }
            }
            c.insert(QStringLiteral("steps"), steps);
            cases[i] = c;
        }
        l0.insert(QStringLiteral("cases"), cases);
        QVERIFY(writeJson(prof800 + QStringLiteral("/baseline_l0.json"), l0));

        Round3MockConfig cfg;
        cfg.firstSize = QSize(800, 600);
        cfg.secondSize = QSize(432, 216);
        cfg.secondMode = SecondLaunchMode::SmallWindow;
        const wv::RunOutcome out = runSecond(QStringLiteral("t1_small"), debNormal, cfg, true, prof800);
        QVERIFY2(out.published, qPrintable(out.publishError));
        QCOMPARE(wv::toString(out.result.summary.verdict), QStringLiteral("FAIL"));
        const auto cmap = byCaseId(out.result);
        QCOMPARE(wv::toString(cmap[QStringLiteral("BASE-02")].status), QStringLiteral("PASS"));
        QCOMPARE(wv::toString(cmap[QStringLiteral("BASE-02-REUSE")].status), QStringLiteral("FAIL"));
        QCOMPARE(cmap[QStringLiteral("BASE-02-REUSE")].reasonCode, QStringLiteral("WINDOW_SIZE_BELOW_THRESHOLD"));
    }

    // 1d. Second launch closeWindow returns false -> BLOCKED / WINDOW_CLOSE_DISPATCH_FAILED, verdict INCOMPLETE, 0 defects
    {
        Round3MockConfig cfg;
        cfg.secondMode = SecondLaunchMode::RejectClose;
        const wv::RunOutcome out = runSecond(QStringLiteral("t1_reject_close"), debNormal, cfg, true);
        QVERIFY2(out.published, qPrintable(out.publishError));
        QCOMPARE(wv::toString(out.result.summary.verdict), QStringLiteral("INCOMPLETE"));
        QCOMPARE(out.result.summary.totalUniqueDefects, 0);
        const auto cmap = byCaseId(out.result);
        QCOMPARE(wv::toString(cmap[QStringLiteral("BASE-02-REUSE")].status), QStringLiteral("BLOCKED"));
        QCOMPARE(cmap[QStringLiteral("BASE-02-REUSE")].reasonCode, QStringLiteral("WINDOW_CLOSE_DISPATCH_FAILED"));
    }

    // 1e. Second launch refuses close -> FAIL / GRACEFUL_EXIT_TIMEOUT, cleanup OK
    {
        Round3MockConfig cfg;
        cfg.secondMode = SecondLaunchMode::RefuseClose;
        const wv::RunOutcome out = runSecond(QStringLiteral("t1_refuse_close"), debNormal, cfg, true);
        QVERIFY2(out.published, qPrintable(out.publishError));
        QCOMPARE(wv::toString(out.result.summary.verdict), QStringLiteral("FAIL"));
        QCOMPARE(wv::toString(out.result.cleanupStatus), QStringLiteral("OK"));
        const auto cmap = byCaseId(out.result);
        QCOMPARE(wv::toString(cmap[QStringLiteral("BASE-02-REUSE")].status), QStringLiteral("FAIL"));
        QCOMPARE(cmap[QStringLiteral("BASE-02-REUSE")].reasonCode, QStringLiteral("GRACEFUL_EXIT_TIMEOUT"));
    }

    // 1f. Second launch cancelled mid-wait -> SKIP / CANCELLED, runStatus CANCELLED, verdict INCOMPLETE
    {
        std::atomic<bool> cancelFlag{false};
        Round3MockConfig cfg;
        cfg.secondMode = SecondLaunchMode::CancelDuringWait;
        const wv::RunOutcome out = runSecond(QStringLiteral("t1_cancel"), debNormal, cfg, true, {}, &cancelFlag);
        QVERIFY2(out.published, qPrintable(out.publishError));
        QCOMPARE(wv::toString(out.result.runStatus), QStringLiteral("CANCELLED"));
        QCOMPARE(wv::toString(out.result.summary.verdict), QStringLiteral("INCOMPLETE"));
        QCOMPARE(wv::toString(out.result.cleanupStatus), QStringLiteral("OK"));
        const auto cmap = byCaseId(out.result);
        QCOMPARE(wv::toString(cmap[QStringLiteral("BASE-02-REUSE")].status), QStringLiteral("SKIP"));
        QCOMPARE(cmap[QStringLiteral("BASE-02-REUSE")].reasonCode, QStringLiteral("CANCELLED"));
    }

    // 1g. Normal second launch passes with attempt=1 & attempt=2 events recorded and secondReadyMs >= 0
    {
        Round3MockConfig cfg;
        cfg.secondMode = SecondLaunchMode::Normal;
        const wv::RunOutcome out = runSecond(QStringLiteral("t1_ok"), debNormal, cfg, true);
        QVERIFY2(out.published, qPrintable(out.publishError));
        QCOMPARE(wv::toString(out.result.summary.verdict), QStringLiteral("PASS"));
        QVERIFY(out.result.telemetry.secondReadyMs >= 0);
        const auto cmap = byCaseId(out.result);
        QCOMPARE(wv::toString(cmap[QStringLiteral("BASE-02-REUSE")].status), QStringLiteral("PASS"));
        bool sawAttempt1 = false, sawAttempt2 = false;
        for (const auto &ev : readEvents(out.reportDir)) {
            if (ev.value(QLatin1String("attempt")).toInt() == 1) sawAttempt1 = true;
            if (ev.value(QLatin1String("attempt")).toInt() == 2) sawAttempt2 = true;
        }
        QVERIFY(sawAttempt1);
        QVERIFY(sawAttempt2);
    }

    // 1h. When verifySecondLaunch is false, BASE-02-REUSE is absent and secondReadyMs remains unset
    {
        Round3MockConfig cfg;
        const wv::RunOutcome out = runSecond(QStringLiteral("t1_disabled"), debNormal, cfg, false);
        QVERIFY2(out.published, qPrintable(out.publishError));
        QCOMPARE(wv::toString(out.result.summary.verdict), QStringLiteral("PASS"));
        QVERIFY(out.result.telemetry.secondReadyMs < 0);
        QVERIFY(!byCaseId(out.result).contains(QStringLiteral("BASE-02-REUSE")));
    }
}

void TestM1cReviewRound3::testT3_RuleThresholdChangeExcludedFromRegressionWhileRealFailDetected() {
    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString deb = buildReusableDeb(td, false, QStringLiteral("t3.deb"));
    QVERIFY(!deb.isEmpty());
    const QString srcProfiles = QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles");

    // Prepare modified profile where ONLY BASE-02 s3 min_width/min_height changes to 800x600
    const QString profSize = td.filePath(QStringLiteral("prof_t3_size"));
    QVERIFY(copyProfilesDir(srcProfiles, profSize));
    {
        QJsonObject l0 = readJson(profSize + QStringLiteral("/baseline_l0.json"));
        QJsonArray cases = l0.value(QLatin1String("cases")).toArray();
        for (int i = 0; i < cases.size(); ++i) {
            QJsonObject c = cases[i].toObject();
            if (c.value(QLatin1String("case_id")).toString() != QLatin1String("BASE-02")) continue;
            QJsonArray steps = c.value(QLatin1String("steps")).toArray();
            for (int s = 0; s < steps.size(); ++s) {
                QJsonObject st = steps[s].toObject();
                if (st.value(QLatin1String("action")).toString() == QLatin1String("assert_window_ready")) {
                    st.insert(QStringLiteral("min_width"), 800);
                    st.insert(QStringLiteral("min_height"), 600);
                    st.insert(QStringLiteral("timeout_ms"), 400);
                    steps[s] = st;
                }
            }
            c.insert(QStringLiteral("steps"), steps);
            cases[i] = c;
        }
        l0.insert(QStringLiteral("cases"), cases);
        QVERIFY(writeJson(profSize + QStringLiteral("/baseline_l0.json"), l0));
    }

    auto executeOne = [&](const QString &tag, const QString &profDir, bool brokenMenu) {
        Round3MockConfig cfg;
        cfg.brokenMenu = brokenMenu;
        wv::TestRunner runner([cfg](const QString &w) -> wv::IDisplayDriver * {
            return new Round3MockDriver(w, cfg);
        });
        wv::RunOptions opts;
        opts.inputPath = deb;
        opts.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL");
        opts.profilesDir = profDir;
        opts.reportBaseDir = td.filePath(QStringLiteral("rep_") + tag);
        opts.steadySampleMsOverride = 100;
        opts.gracefulExitTimeoutMsOverride = 1200;
        return runner.run(opts);
    };

    const wv::RunOutcome plainRun = executeOne(QStringLiteral("plain"), srcProfiles, false);
    const wv::RunOutcome sizeRun = executeOne(QStringLiteral("size"), profSize, false);
    const wv::RunOutcome realFailRun = executeOne(QStringLiteral("realfail"), srcProfiles, true);
    QVERIFY(plainRun.published && sizeRun.published && realFailRun.published);
    QCOMPARE(wv::toString(plainRun.result.summary.verdict), QStringLiteral("PASS"));
    QCOMPARE(wv::toString(sizeRun.result.summary.verdict), QStringLiteral("FAIL"));
    QCOMPARE(wv::toString(realFailRun.result.summary.verdict), QStringLiteral("FAIL"));

    // 3a. Reproducer of evidence["comparison"]: threshold-only change MUST mark BASE-02 NON_COMPARABLE & NOT first divergence!
    {
        wv::ComparisonReport rep;
        QString err;
        QVERIFY2(wv::ParityComparator::compareRuns(plainRun.reportDir, sizeRun.reportDir,
                                                   td.filePath(QStringLiteral("cmp_plain_size")), &rep, &err),
                 qPrintable(err));
        QVERIFY(!rep.functionalComparable);
        QVERIFY2(rep.firstDivergenceCaseId.isEmpty(), qPrintable(rep.firstDivergenceCaseId));

        QHash<QString, wv::CaseComparisonItem> cmpMap;
        for (const auto &item : rep.cases) cmpMap.insert(item.caseId, item);
        QVERIFY(cmpMap.contains(QStringLiteral("BASE-02")));
        QCOMPARE(cmpMap[QStringLiteral("BASE-02")].classification, QStringLiteral("NON_COMPARABLE"));
        QVERIFY(!cmpMap[QStringLiteral("BASE-02")].ruleComparable);
        const QString joinedDiffs = cmpMap[QStringLiteral("BASE-02")].ruleDiffs.join(QStringLiteral("; "));
        QVERIFY2(joinedDiffs.contains(QStringLiteral("min_width")), qPrintable(joinedDiffs));
        QVERIFY2(joinedDiffs.contains(QStringLiteral("min_height")), qPrintable(joinedDiffs));

        // Unchanged BASE-01 retains comparability!
        QVERIFY(cmpMap[QStringLiteral("BASE-01")].ruleComparable);
        QCOMPARE(cmpMap[QStringLiteral("BASE-01")].classification, QStringLiteral("MATCH_PASS"));
    }

    // 3b. Positive control: identical contract with real product failure (PASS -> FAIL) IS detected!
    {
        wv::ComparisonReport rep;
        QString err;
        QVERIFY2(wv::ParityComparator::compareRuns(plainRun.reportDir, realFailRun.reportDir,
                                                   td.filePath(QStringLiteral("cmp_plain_realfail")), &rep, &err),
                 qPrintable(err));
        QVERIFY(rep.functionalComparable);
        QCOMPARE(rep.firstDivergenceCaseId, QStringLiteral("TC-UTL-002"));
        QHash<QString, wv::CaseComparisonItem> cmpMap;
        for (const auto &item : rep.cases) cmpMap.insert(item.caseId, item);
        QVERIFY(cmpMap[QStringLiteral("TC-UTL-002")].ruleComparable);
        QCOMPARE(cmpMap[QStringLiteral("TC-UTL-002")].classification, QStringLiteral("DIVERGED_B_FAIL"));
    }
}

namespace {

enum class T4PopupMode {
    ValidFileMenu,
    WrongFormatMenu,
    TooltipAtMenuCoords,
    UnidentifiableNoTextMenu,
};

class T4T5MockDriver : public wv::IDisplayDriver {
public:
    T4T5MockDriver(QString workDir,
                   T4PopupMode popupMode,
                   bool growWindow = false,
                   bool smallToolBeforeMain = false)
        : m_workDir(std::move(workDir)),
          m_popupMode(popupMode),
          m_growWindow(growWindow),
          m_smallToolBeforeMain(smallToolBeforeMain) {
        m_smallImg = makeWindowImg(QSize(432, 216), false);
        m_largeImg = makeWindowImg(QSize(912, 676), false);
        m_toolImg = makeWindowImg(QSize(260, 140), false);
        m_main1024Img = makeWindowImg(QSize(1024, 768), false);
        m_menuImg = makeWindowImg(QSize(432, 216), true);
    }

    QString driverName() const override { return QStringLiteral("mock_t4t5"); }
    QStringList capabilities() const override {
        return {QStringLiteral("display_capture"), QStringLiteral("window_match"),
                QStringLiteral("visual_match"), QStringLiteral("window_control"),
                QStringLiteral("window_ping"), QStringLiteral("keyboard")};
    }
    bool start(int, int, QString *) override { m_running = true; return true; }
    void stop() override { m_running = false; }
    bool isRunning() const override { return m_running; }
    QString displayName() const override { return QStringLiteral(":93"); }
    QString xauthFile() const override { return {}; }
    bool supportsPopupObservation() const override { return true; }

    QList<wv::WindowInfo> listWindows() override {
        if (!m_running || m_closed) return {};
        m_listTicks += 1;

        if (m_smallToolBeforeMain) {
            QList<wv::WindowInfo> out;
            wv::WindowInfo tool;
            tool.windowId = 0x600001;
            tool.pid = 6001;
            tool.title = QStringLiteral("Tool Palette");
            tool.wmClass = QStringLiteral("tool_palette");
            tool.geometry = QRect(10, 10, 260, 140);
            tool.supportsPing = true;
            tool.supportsDelete = true;
            out.append(tool);

            if (m_listTicks >= 3) {
                wv::WindowInfo mainW;
                mainW.windowId = 0x600002;
                mainW.pid = 6001;
                mainW.title = QStringLiteral("WineVerity Main App");
                mainW.wmClass = QStringLiteral("wv-fixture.exe");
                mainW.geometry = QRect(40, 40, 1024, 768);
                mainW.supportsPing = true;
                mainW.supportsDelete = true;
                out.append(mainW);
            }
            return out;
        }

        const QSize sz = (m_growWindow && m_listTicks >= 4) ? QSize(912, 676) : QSize(432, 216);
        wv::WindowInfo w;
        w.windowId = 0x610001;
        w.pid = 6101;
        w.title = QStringLiteral("WineVerity Fixture");
        w.wmClass = QStringLiteral("wv-fixture.exe");
        w.geometry = QRect(40, 40, sz.width(), sz.height());
        w.supportsPing = true;
        w.supportsDelete = true;
        return {w};
    }

    QList<wv::PopupWindowInfo> listOverrideRedirectPopups() override {
        if (!m_running || m_closed || !m_menuOpen) return {};
        wv::PopupWindowInfo pop;
        pop.windowId = 0x610099;
        pop.pid = m_smallToolBeforeMain ? 6001 : 6101;
        pop.geometry = QRect(48, 66, 150, 88);
        if (m_popupMode == T4PopupMode::TooltipAtMenuCoords) {
            pop.wmClass = QStringLiteral("tooltips_class32");
            pop.windowType = QStringLiteral("tooltip");
            pop.title = QStringLiteral("Hint Tooltip");
        } else if (m_popupMode == T4PopupMode::WrongFormatMenu) {
            pop.wmClass = QStringLiteral("#32768");
            pop.windowType = QStringLiteral("popup_menu");
            pop.menuLabel = QStringLiteral("Format");
            pop.menuItems = QStringList{QStringLiteral("Font..."), QStringLiteral("Paragraph...")};
        } else if (m_popupMode == T4PopupMode::UnidentifiableNoTextMenu) {
            pop.wmClass = QStringLiteral("#32768");
            pop.windowType = QStringLiteral("popup_menu");
            // Deliberately no menuLabel / menuItems and only colored rectangles (no text)
        } else {
            pop.wmClass = QStringLiteral("#32768");
            pop.windowType = QStringLiteral("popup_menu");
            pop.menuLabel = QStringLiteral("File");
            pop.menuItems = QStringList{QStringLiteral("Status"), QStringLiteral("Exit")};
        }
        return {pop};
    }

    quint64 activeWindow() override {
        if (!m_running || m_closed) return 0;
        if (m_smallToolBeforeMain) return (m_listTicks >= 3) ? 0x600002 : 0x600001;
        return 0x610001;
    }

    QImage captureScreen() override { return captureWindow(activeWindow()); }
    QImage captureWindow(quint64 winId) override {
        if (m_smallToolBeforeMain) {
            if (winId == 0x600001) return m_toolImg;
            return m_menuOpen ? makeWindowImg(QSize(1024, 768), true) : m_main1024Img;
        }
        if (m_growWindow && m_listTicks >= 4) {
            return m_menuOpen ? makeWindowImg(QSize(912, 676), true) : m_largeImg;
        }
        return m_menuOpen ? m_menuImg : m_smallImg;
    }

    bool sendClick(int, int, int = 1) override { return m_running; }
    bool sendKeySym(quint32 ks) override { return sendKeyDown(ks) && sendKeyUp(ks); }
    bool sendKeyDown(quint32 ks) override {
        if (!m_running) return false;
        if (ks == 0xffe9) m_altDown = true;
        if ((ks == 'f' || ks == 'F') && m_altDown) m_menuOpen = true;
        if (ks == 0xff1b) m_menuOpen = false;
        return true;
    }
    bool sendKeyUp(quint32 ks) override {
        if (ks == 0xffe9) m_altDown = false;
        return true;
    }
    void releaseAllKeys() override { m_altDown = false; }
    bool activateWindow(quint64) override { return m_running && !m_closed; }
    bool closeWindow(quint64) override {
        m_closed = true;
        const QString homeDir = QFileInfo(m_workDir).dir().absolutePath() + QStringLiteral("/home");
        QFile f(homeDir + QStringLiteral("/.wv_close_flag"));
        if (f.open(QIODevice::WriteOnly)) f.write("close");
        return true;
    }
    bool pingWindow(quint64, int, int *elapsedMsOut = nullptr) override {
        if (elapsedMsOut) *elapsedMsOut = 5;
        return m_running && !m_closed;
    }

private:
    static QImage makeWindowImg(const QSize &sz, bool withMenu) {
        QImage img(sz, QImage::Format_RGB32);
        img.fill(QColor(236, 242, 248));
        QPainter p(&img);
        p.fillRect(0, 0, sz.width(), 24, QColor(220, 226, 232));
        p.fillRect(20, 44, qMax(60, sz.width() - 40), 40, QColor(42, 110, 187));
        if (withMenu) {
            p.fillRect(8, 26, 150, 88, QColor(255, 255, 255));
            p.setPen(QPen(QColor(40, 40, 40), 2));
            p.drawRect(8, 26, 150, 88);
            p.fillRect(16, 36, 130, 20, QColor(42, 110, 187));
            p.fillRect(16, 66, 130, 20, QColor(210, 215, 220));
        }
        return img;
    }

    QString m_workDir;
    T4PopupMode m_popupMode;
    bool m_growWindow = false;
    bool m_smallToolBeforeMain = false;
    bool m_running = false;
    bool m_closed = false;
    bool m_altDown = false;
    bool m_menuOpen = false;
    int m_listTicks = 0;
    QImage m_smallImg, m_largeImg, m_toolImg, m_main1024Img, m_menuImg;
};

} // namespace

void TestM1cReviewRound3::testT4_MenuIdentityRejectsFormatAndTooltipAndBlocksMissingIdentity() {
    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString deb = buildReusableDeb(td, false, QStringLiteral("t4.deb"));
    QVERIFY(!deb.isEmpty());
    const QString profilesDir = QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles");

    auto runT4 = [&](const QString &tag, T4PopupMode mode) {
        wv::TestRunner runner([mode](const QString &w) -> wv::IDisplayDriver * {
            return new T4T5MockDriver(w, mode);
        });
        wv::RunOptions opts;
        opts.inputPath = deb;
        opts.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL");
        opts.profilesDir = profilesDir;
        opts.reportBaseDir = td.filePath(QStringLiteral("rep_") + tag);
        opts.steadySampleMsOverride = 100;
        opts.gracefulExitTimeoutMsOverride = 1200;
        return runner.run(opts);
    };

    // 4a. Tooltip positioned right at File menu coords MUST be rejected (not pass!)
    {
        const wv::RunOutcome out = runT4(QStringLiteral("t4_tooltip"), T4PopupMode::TooltipAtMenuCoords);
        QVERIFY2(out.published, qPrintable(out.publishError));
        QCOMPARE(wv::toString(out.result.summary.verdict), QStringLiteral("FAIL"));
        const auto cmap = byCaseId(out.result);
        QCOMPARE(wv::toString(cmap[QStringLiteral("TC-UTL-002")].status), QStringLiteral("FAIL"));
        QCOMPARE(cmap[QStringLiteral("TC-UTL-002")].reasonCode, QStringLiteral("MENU_NOT_OPENED"));
    }

    // 4b. Format menu (Font..., Paragraph...) opened on Alt+F MUST FAIL as WRONG_MENU_OPENED
    {
        const wv::RunOutcome out = runT4(QStringLiteral("t4_format"), T4PopupMode::WrongFormatMenu);
        QVERIFY2(out.published, qPrintable(out.publishError));
        QCOMPARE(wv::toString(out.result.summary.verdict), QStringLiteral("FAIL"));
        const auto cmap = byCaseId(out.result);
        QCOMPARE(wv::toString(cmap[QStringLiteral("TC-UTL-002")].status), QStringLiteral("FAIL"));
        QCOMPARE(cmap[QStringLiteral("TC-UTL-002")].reasonCode, QStringLiteral("WRONG_MENU_OPENED"));
        QCOMPARE(out.result.summary.totalUniqueDefects, 1);
    }

    // 4c. Popup without readable identity signal MUST be BLOCKED / MENU_IDENTITY_UNVERIFIABLE with 0 defects
    {
        const wv::RunOutcome out = runT4(QStringLiteral("t4_unverifiable"), T4PopupMode::UnidentifiableNoTextMenu);
        QVERIFY2(out.published, qPrintable(out.publishError));
        QCOMPARE(wv::toString(out.result.summary.verdict), QStringLiteral("INCOMPLETE"));
        QCOMPARE(out.result.summary.totalUniqueDefects, 0);
        const auto cmap = byCaseId(out.result);
        QCOMPARE(wv::toString(cmap[QStringLiteral("TC-UTL-002")].status), QStringLiteral("BLOCKED"));
        QCOMPARE(cmap[QStringLiteral("TC-UTL-002")].reasonCode, QStringLiteral("MENU_IDENTITY_UNVERIFIABLE"));
    }

    // 4d. Valid File menu (Status, Exit) PASSES
    {
        const wv::RunOutcome out = runT4(QStringLiteral("t4_valid_file"), T4PopupMode::ValidFileMenu);
        QVERIFY2(out.published, qPrintable(out.publishError));
        QCOMPARE(wv::toString(out.result.summary.verdict), QStringLiteral("PASS"));
        QCOMPARE(wv::toString(byCaseId(out.result)[QStringLiteral("TC-UTL-002")].status), QStringLiteral("PASS"));
    }
}

void TestM1cReviewRound3::testT5_GrowthScreenshotMatchesReadyFrameAndSkipsSmallToolWindow() {
    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString deb = buildReusableDeb(td, false, QStringLiteral("t5.deb"));
    QVERIFY(!deb.isEmpty());

    const QString prof800 = td.filePath(QStringLiteral("prof_t5_800"));
    QVERIFY(copyProfilesDir(QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles"), prof800));
    {
        QJsonObject l0 = readJson(prof800 + QStringLiteral("/baseline_l0.json"));
        QJsonArray cases = l0.value(QLatin1String("cases")).toArray();
        for (int i = 0; i < cases.size(); ++i) {
            QJsonObject c = cases[i].toObject();
            if (c.value(QLatin1String("case_id")).toString() != QLatin1String("BASE-02")) continue;
            QJsonArray steps = c.value(QLatin1String("steps")).toArray();
            for (int s = 0; s < steps.size(); ++s) {
                QJsonObject st = steps[s].toObject();
                if (st.value(QLatin1String("action")).toString() == QLatin1String("assert_window_ready")) {
                    st.insert(QStringLiteral("min_width"), 800);
                    st.insert(QStringLiteral("min_height"), 600);
                    st.insert(QStringLiteral("timeout_ms"), 2500);
                    steps[s] = st;
                }
            }
            c.insert(QStringLiteral("steps"), steps);
            cases[i] = c;
        }
        l0.insert(QStringLiteral("cases"), cases);
        QVERIFY(writeJson(prof800 + QStringLiteral("/baseline_l0.json"), l0));
    }

    // 5a. Window starts 432x216 then grows to 912x676 -> s3 screenshot MUST be 912x676 (NOT stale 432x216!)
    {
        wv::TestRunner runner([](const QString &w) -> wv::IDisplayDriver * {
            return new T4T5MockDriver(w, T4PopupMode::ValidFileMenu, true, false);
        });
        wv::RunOptions opts;
        opts.inputPath = deb;
        opts.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL");
        opts.profilesDir = prof800;
        opts.reportBaseDir = td.filePath(QStringLiteral("rep_t5_grow"));
        opts.steadySampleMsOverride = 100;
        opts.gracefulExitTimeoutMsOverride = 1200;

        const wv::RunOutcome out = runner.run(opts);
        QVERIFY2(out.published, qPrintable(out.publishError));
        QCOMPARE(wv::toString(out.result.summary.verdict), QStringLiteral("PASS"));
        QVERIFY(out.result.telemetry.firstWindowMapMs >= 0);
        QVERIFY(out.result.telemetry.firstReadyMs >= out.result.telemetry.firstWindowMapMs);

        QString s3Ev;
        for (const auto &ev : readEvents(out.reportDir)) {
            if (ev.value(QLatin1String("case_id")).toString() == QLatin1String("BASE-02")
                && ev.value(QLatin1String("step_id")).toString() == QLatin1String("s3")) {
                s3Ev = ev.value(QLatin1String("evidence")).toString();
            }
        }
        QVERIFY2(!s3Ev.isEmpty(), "s3 must record evidence screenshot path");
        const QImage s3Img(out.reportDir + QLatin1Char('/') + s3Ev);
        QVERIFY(!s3Img.isNull());
        QCOMPARE(s3Img.size(), QSize(912, 676));
    }

    // 5b. Small tool window (260x140) enumerated BEFORE 1024x768 main window -> MUST select main window & PASS!
    {
        wv::TestRunner runner([](const QString &w) -> wv::IDisplayDriver * {
            return new T4T5MockDriver(w, T4PopupMode::ValidFileMenu, false, true);
        });
        wv::RunOptions opts;
        opts.inputPath = deb;
        opts.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL");
        opts.profilesDir = prof800;
        opts.reportBaseDir = td.filePath(QStringLiteral("rep_t5_multiwin"));
        opts.steadySampleMsOverride = 100;
        opts.gracefulExitTimeoutMsOverride = 1200;

        const wv::RunOutcome out = runner.run(opts);
        QVERIFY2(out.published, qPrintable(out.publishError));
        QCOMPARE(wv::toString(out.result.summary.verdict), QStringLiteral("PASS"));
        QCOMPARE(wv::toString(byCaseId(out.result)[QStringLiteral("BASE-02")].status), QStringLiteral("PASS"));
    }
}

void TestM1cReviewRound3::testT6_TopologicalDependencyOrderAndCrossStageRejection() {
    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString deb = buildReusableDeb(td, false, QStringLiteral("t6.deb"));
    QVERIFY(!deb.isEmpty());
    const QString srcProfiles = QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles");

    // 6a. Reproducer of evidence["dep"]: TC-UTL-001 (listed first) depends on TC-UTL-002 (listed second)
    const QString profDep = td.filePath(QStringLiteral("prof_t6_dep"));
    QVERIFY(copyProfilesDir(srcProfiles, profDep));
    {
        QJsonObject utl = readJson(profDep + QStringLiteral("/utility_tool.json"));
        QJsonArray cases = utl.value(QLatin1String("cases")).toArray();
        for (int i = 0; i < cases.size(); ++i) {
            QJsonObject c = cases[i].toObject();
            if (c.value(QLatin1String("case_id")).toString() == QLatin1String("TC-UTL-001")) {
                c.insert(QStringLiteral("depends_on"), QJsonArray{QStringLiteral("BASE-02"), QStringLiteral("TC-UTL-002")});
                cases[i] = c;
            }
        }
        utl.insert(QStringLiteral("cases"), cases);
        QVERIFY(writeJson(profDep + QStringLiteral("/utility_tool.json"), utl));
    }

    {
        wv::TestRunner runner([](const QString &w) -> wv::IDisplayDriver * {
            return new T4T5MockDriver(w, T4PopupMode::ValidFileMenu);
        });
        wv::RunOptions opts;
        opts.inputPath = deb;
        opts.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL");
        opts.profilesDir = profDep;
        opts.reportBaseDir = td.filePath(QStringLiteral("rep_t6_dep_ok"));
        opts.steadySampleMsOverride = 100;
        opts.gracefulExitTimeoutMsOverride = 1200;

        const wv::RunOutcome out = runner.run(opts);
        QVERIFY2(out.published, qPrintable(out.publishError));
        QCOMPARE(wv::toString(out.result.summary.verdict), QStringLiteral("PASS"));
        QCOMPARE(out.result.summary.fixedCoverageRateText, QStringLiteral("9/9 (100.0%)"));
        const auto cmap = byCaseId(out.result);
        QCOMPARE(wv::toString(cmap[QStringLiteral("TC-UTL-002")].status), QStringLiteral("PASS"));
        QCOMPARE(wv::toString(cmap[QStringLiteral("TC-UTL-001")].status), QStringLiteral("PASS"));

        // Verify TC-UTL-002 finished before TC-UTL-001 started in events.jsonl
        int seqUtl2 = -1, seqUtl1 = -1;
        for (const auto &ev : readEvents(out.reportDir)) {
            if (ev.value(QLatin1String("case_id")).toString() == QLatin1String("TC-UTL-002") && seqUtl2 < 0) {
                seqUtl2 = ev.value(QLatin1String("seq")).toInt();
            }
            if (ev.value(QLatin1String("case_id")).toString() == QLatin1String("TC-UTL-001") && seqUtl1 < 0) {
                seqUtl1 = ev.value(QLatin1String("seq")).toInt();
            }
        }
        QVERIFY(seqUtl2 > 0 && seqUtl1 > seqUtl2);
    }

    // 6b. Real upstream failure: when TC-UTL-002 fails (Format menu), TC-UTL-001 is cleanly BLOCKED/UPSTREAM_FAILED
    {
        wv::TestRunner runner([](const QString &w) -> wv::IDisplayDriver * {
            return new T4T5MockDriver(w, T4PopupMode::WrongFormatMenu);
        });
        wv::RunOptions opts;
        opts.inputPath = deb;
        opts.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL");
        opts.profilesDir = profDep;
        opts.reportBaseDir = td.filePath(QStringLiteral("rep_t6_dep_fail"));
        opts.steadySampleMsOverride = 100;
        opts.gracefulExitTimeoutMsOverride = 1200;

        const wv::RunOutcome out = runner.run(opts);
        QVERIFY2(out.published, qPrintable(out.publishError));
        const auto cmap = byCaseId(out.result);
        QCOMPARE(wv::toString(cmap[QStringLiteral("TC-UTL-002")].status), QStringLiteral("FAIL"));
        QCOMPARE(wv::toString(cmap[QStringLiteral("TC-UTL-001")].status), QStringLiteral("BLOCKED"));
        QCOMPARE(cmap[QStringLiteral("TC-UTL-001")].reasonCode, QStringLiteral("UPSTREAM_FAILED"));
    }

    // 6c. Cross-stage reverse dependency (TC-UTL-001 depends on BASE-06) MUST be rejected at PlanCompiler::compile!
    {
        const QString profRev = td.filePath(QStringLiteral("prof_t6_rev"));
        QVERIFY(copyProfilesDir(srcProfiles, profRev));
        QJsonObject utl = readJson(profRev + QStringLiteral("/utility_tool.json"));
        QJsonArray cases = utl.value(QLatin1String("cases")).toArray();
        for (int i = 0; i < cases.size(); ++i) {
            QJsonObject c = cases[i].toObject();
            if (c.value(QLatin1String("case_id")).toString() == QLatin1String("TC-UTL-001")) {
                c.insert(QStringLiteral("depends_on"), QJsonArray{QStringLiteral("BASE-06")});
                cases[i] = c;
            }
        }
        utl.insert(QStringLiteral("cases"), cases);
        QVERIFY(writeJson(profRev + QStringLiteral("/utility_tool.json"), utl));

        wv::CandidateEntry entry;
        entry.entryId = QStringLiteral("wv-r3-tool");
        entry.valid = true;
        entry.categories = QStringList{QStringLiteral("Utility")};
        wv::TestPlan plan;
        QList<wv::ValidationError> errs;
        QString bCode, bMsg;
        const bool ok = wv::PlanCompiler::compile(entry, profRev, QStringLiteral("PROFILE_UTILITY_TOOL"),
                                                  wv::Intensity::Low, false, QStringLiteral("skip"),
                                                  &plan, &errs, &bCode, &bMsg);
        QVERIFY2(!ok, "Cross-stage reverse dependency TC-UTL-001 -> BASE-06 must be rejected at compile time!");
        QVERIFY(!errs.isEmpty());
    }
}

void TestM1cReviewRound3::testT7_CrossFileArchiveMismatchAndMissingReplayHashRejected() {
    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString srcDebA = td.filePath(QStringLiteral("pkgA.deb"));
    const QString srcDebB = td.filePath(QStringLiteral("pkgB.deb"));
    QVERIFY(writeFileBytes(srcDebA, "payload-A-contents"));
    QVERIFY(writeFileBytes(srcDebB, "payload-B-different-contents"));

    auto publishRun = [&](const QString &name, const QString &srcPath, const QString &sha) -> QString {
        const QString dir = td.filePath(name);
        wv::RunResult r;
        r.runId = name;
        r.entryId = QStringLiteral("app-t7");
        r.manifest.inputPath = srcPath;
        r.manifest.inputType = QStringLiteral("deb");
        r.manifest.inputSha256 = sha;
        r.plan.appProfile = QStringLiteral("PROFILE_UTILITY_TOOL");
        r.plan.templateVersion = QStringLiteral("0.2");
        r.telemetry.firstReadyMs = 500;
        r.runStatus = wv::RunStatus::Completed;
        r.cleanupStatus = wv::CleanupStatus::Ok;
        wv::CaseResult c;
        c.caseId = QStringLiteral("BASE-01");
        c.name = QStringLiteral("Init");
        c.severity = wv::Severity::P0;
        c.status = wv::CaseStatus::Pass;
        c.assertionsPassed = 1;
        r.cases = {c};
        r.summary = wv::ResultAggregator::aggregate(r);
        QString err;
        if (!wv::ReportWriter::publish(dir, r, &err)) return {};
        return dir;
    };

    const QString shaA = wv::ArchProbe::sha256File(srcDebA);
    const QString runA = publishRun(QStringLiteral("t7-run-a"), srcDebA, shaA);
    const QString runB = publishRun(QStringLiteral("t7-run-b"), srcDebA, shaA);
    QVERIFY(!runA.isEmpty() && !runB.isEmpty());

    // 7a. Reproducer of evidence["mixed"]: replace A's replay_recipe.json & baseline_metrics.json with B's -> MUST REJECT!
    {
        QVERIFY(QFile::remove(runA + QStringLiteral("/replay_bundle/replay_recipe.json")));
        QVERIFY(QFile::copy(runB + QStringLiteral("/replay_bundle/replay_recipe.json"),
                            runA + QStringLiteral("/replay_bundle/replay_recipe.json")));
        QVERIFY(QFile::remove(runA + QStringLiteral("/replay_bundle/baseline_metrics.json")));
        QVERIFY(QFile::copy(runB + QStringLiteral("/replay_bundle/baseline_metrics.json"),
                            runA + QStringLiteral("/replay_bundle/baseline_metrics.json")));

        const auto v = wv::ArchiveValidator::validateReportDir(runA, wv::ArchivePolicy::StrictPublished);
        QVERIFY2(!v.ok, "Mixed-run replay_recipe/baseline_metrics must be rejected by ArchiveValidator!");
        QCOMPARE(v.reasonCode, QStringLiteral("ARCHIVE_CROSS_FILE_MISMATCH"));

        wv::ComparisonReport cmp;
        QString err;
        QVERIFY(!wv::ParityComparator::compareRuns(runA, runB, {}, &cmp, &err));
        QVERIFY2(err.contains(QStringLiteral("ARCHIVE_CROSS_FILE_MISMATCH")), qPrintable(err));

        const auto repChk = wv::ReportWriter::verifyArchivedReplay(runA);
        QVERIFY(!repChk.ok);
        QCOMPARE(repChk.reasonCode, QStringLiteral("ARCHIVE_CROSS_FILE_MISMATCH"));
    }

    // 7b. Reproducer of evidence["replay"]["missing_hash"]: missing source_sha256 MUST NOT return OK!
    {
        const QString runNoHash = publishRun(QStringLiteral("t7-run-nohash"), srcDebA, QString());
        QVERIFY(!runNoHash.isEmpty());
        const auto chk = wv::ReportWriter::verifyArchivedReplay(runNoHash, srcDebB);
        QVERIFY2(!chk.ok, "verifyArchivedReplay with missing source_sha256 must NOT return OK!");
        QCOMPARE(chk.reasonCode, QStringLiteral("SOURCE_PAYLOAD_HASH_MISSING"));
    }
}

void TestM1cReviewRound3::testT8_TelemetryNoTruncationWarmupAndSustainedCpu() {
    // 8a. Default baseline_l0.json must allocate enough sampling duration for post-warmup memory trend & 15s CPU warn window
    {
        const QJsonObject l0 = readJson(QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles/baseline_l0.json"));
        const QJsonObject th = l0.value(QLatin1String("thresholds")).toObject();
        const int warmupMs = th.value(QLatin1String("memory_warmup_ms")).toInt();
        const int minSamples = th.value(QLatin1String("memory_min_samples")).toInt();
        const int cpuWarnDur = th.value(QLatin1String("idle_cpu_warn_duration_ms")).toInt();

        int memDur = 0, memInt = 0, cpuDur = 0;
        for (const QJsonValue &cv : l0.value(QLatin1String("cases")).toArray()) {
            const QJsonObject c = cv.toObject();
            const QString cid = c.value(QLatin1String("case_id")).toString();
            for (const QJsonValue &sv : c.value(QLatin1String("steps")).toArray()) {
                const QJsonObject s = sv.toObject();
                if (cid == QLatin1String("BASE-04") && s.value(QLatin1String("action")).toString() == QLatin1String("sample_memory_window")) {
                    memDur = s.value(QLatin1String("duration_ms")).toInt();
                    memInt = s.value(QLatin1String("interval_ms")).toInt();
                }
                if (cid == QLatin1String("BASE-05") && s.value(QLatin1String("action")).toString() == QLatin1String("sample_cpu_window")) {
                    cpuDur = s.value(QLatin1String("duration_ms")).toInt();
                }
            }
        }
        QVERIFY2(memInt > 0 && memDur >= warmupMs + minSamples * memInt,
                 qPrintable(QStringLiteral("BASE-04 duration %1ms insufficient for warmup %2ms + %3*%4ms")
                                .arg(memDur).arg(warmupMs).arg(minSamples).arg(memInt)));
        QVERIFY2(cpuDur >= cpuWarnDur,
                 qPrintable(QStringLiteral("BASE-05 CPU duration %1ms < idle_cpu_warn_duration_ms %2ms")
                                .arg(cpuDur).arg(cpuWarnDur)));
    }

    // 8b. Honor plan duration without silent truncation, apply real warmup, mark duration_source=plan vs override
    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString deb = buildReusableDeb(td, false, QStringLiteral("t8.deb"));
    QVERIFY(!deb.isEmpty());

    const QString profT8 = td.filePath(QStringLiteral("prof_t8"));
    QVERIFY(copyProfilesDir(QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles"), profT8));
    {
        QJsonObject l0 = readJson(profT8 + QStringLiteral("/baseline_l0.json"));
        QJsonObject th = l0.value(QLatin1String("thresholds")).toObject();
        th.insert(QStringLiteral("memory_warmup_ms"), 400);
        th.insert(QStringLiteral("memory_min_samples"), 4);
        th.insert(QStringLiteral("idle_cpu_warn_duration_ms"), 1200);
        l0.insert(QStringLiteral("thresholds"), th);
        QJsonArray cases = l0.value(QLatin1String("cases")).toArray();
        for (int i = 0; i < cases.size(); ++i) {
            QJsonObject c = cases[i].toObject();
            const QString cid = c.value(QLatin1String("case_id")).toString();
            QJsonArray steps = c.value(QLatin1String("steps")).toArray();
            for (int s = 0; s < steps.size(); ++s) {
                QJsonObject st = steps[s].toObject();
                if (cid == QLatin1String("BASE-03") && st.value(QLatin1String("action")).toString() == QLatin1String("wait_idle")) {
                    st.insert(QStringLiteral("timeout_ms"), 200);
                } else if (cid == QLatin1String("BASE-04") && st.value(QLatin1String("action")).toString() == QLatin1String("sample_memory_window")) {
                    st.insert(QStringLiteral("duration_ms"), 3600); // > old 3000ms silent truncation!
                    st.insert(QStringLiteral("interval_ms"), 250);
                } else if (cid == QLatin1String("BASE-05") && st.value(QLatin1String("action")).toString() == QLatin1String("sample_cpu_window")) {
                    st.insert(QStringLiteral("duration_ms"), 2600); // > old 2000ms silent truncation!
                    st.insert(QStringLiteral("interval_ms"), 250);
                }
                steps[s] = st;
            }
            c.insert(QStringLiteral("steps"), steps);
            cases[i] = c;
        }
        l0.insert(QStringLiteral("cases"), cases);
        QVERIFY(writeJson(profT8 + QStringLiteral("/baseline_l0.json"), l0));
    }

    // Run WITHOUT steadySampleMsOverride -> must NOT silently truncate 3600ms to 3000ms or 2600ms to 2000ms!
    {
        wv::TestRunner runner([](const QString &w) -> wv::IDisplayDriver * {
            return new T4T5MockDriver(w, T4PopupMode::ValidFileMenu);
        });
        wv::RunOptions opts;
        opts.inputPath = deb;
        opts.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL");
        opts.profilesDir = profT8;
        opts.reportBaseDir = td.filePath(QStringLiteral("rep_t8_plan"));
        opts.gracefulExitTimeoutMsOverride = 1200;
        // steadySampleMsOverride deliberately 0 (plan mode)

        const wv::RunOutcome out = runner.run(opts);
        QVERIFY2(out.published, qPrintable(out.publishError));
        QCOMPARE(wv::toString(out.result.summary.verdict), QStringLiteral("PASS"));
        QCOMPARE(out.result.telemetry.memoryTrend, QStringLiteral("stable"));

        bool sawMemPlan = false, sawOomSeparated = false, sawCpuPlan = false;
        for (const auto &ev : readEvents(out.reportDir)) {
            const QString cid = ev.value(QLatin1String("case_id")).toString();
            const QString act = ev.value(QLatin1String("action")).toString();
            if (cid == QLatin1String("BASE-04") && act == QLatin1String("sample_memory_window")) {
                QVERIFY2(ev.value(QLatin1String("duration_ms")).toInt() >= 3400,
                         qPrintable(QStringLiteral("Memory window was silently truncated to %1ms")
                                        .arg(ev.value(QLatin1String("duration_ms")).toInt())));
                QCOMPARE(ev.value(QLatin1String("duration_source")).toString(), QStringLiteral("plan"));
                QCOMPARE(ev.value(QLatin1String("warmup_ms")).toInt(), 400);
                QVERIFY(ev.value(QLatin1String("post_warmup_samples")).toInt() >= 4);
                QCOMPARE(ev.value(QLatin1String("trend_determinable")).toBool(), true);
                sawMemPlan = true;
            }
            if (cid == QLatin1String("BASE-04") && act == QLatin1String("assert_no_oom_crash")) {
                QCOMPARE(ev.value(QLatin1String("process_alive")).toBool(), true);
                QCOMPARE(ev.value(QLatin1String("trend_determinable")).toBool(), true);
                sawOomSeparated = true;
            }
            if (cid == QLatin1String("BASE-05") && act == QLatin1String("sample_cpu_window")) {
                QVERIFY2(ev.value(QLatin1String("duration_ms")).toInt() >= 2400,
                         qPrintable(QStringLiteral("CPU window was silently truncated to %1ms")
                                        .arg(ev.value(QLatin1String("duration_ms")).toInt())));
                QCOMPARE(ev.value(QLatin1String("duration_source")).toString(), QStringLiteral("plan"));
                QCOMPARE(ev.value(QLatin1String("sustained_window_sufficient")).toBool(), true);
                sawCpuPlan = true;
            }
        }
        QVERIFY(sawMemPlan && sawOomSeparated && sawCpuPlan);
    }

    // Run WITH steadySampleMsOverride -> must explicitly tag duration_source=override!
    {
        wv::TestRunner runner([](const QString &w) -> wv::IDisplayDriver * {
            return new T4T5MockDriver(w, T4PopupMode::ValidFileMenu);
        });
        wv::RunOptions opts;
        opts.inputPath = deb;
        opts.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL");
        opts.profilesDir = profT8;
        opts.reportBaseDir = td.filePath(QStringLiteral("rep_t8_override"));
        opts.steadySampleMsOverride = 150;
        opts.gracefulExitTimeoutMsOverride = 1200;

        const wv::RunOutcome out = runner.run(opts);
        QVERIFY2(out.published, qPrintable(out.publishError));
        bool sawOverrideTag = false;
        for (const auto &ev : readEvents(out.reportDir)) {
            if (ev.value(QLatin1String("action")).toString() == QLatin1String("sample_memory_window")
                && ev.value(QLatin1String("duration_source")).toString() == QLatin1String("override")) {
                sawOverrideTag = true;
            }
        }
        QVERIFY(sawOverrideTag);
    }

    // 8c. Sustained CPU evaluation: single spike MUST NOT warn; 15s sustained >=90% MUST warn!
    {
        QList<wv::TelemetrySample> spikeSamples;
        for (int i = 0; i <= 16; ++i) {
            wv::TelemetrySample s;
            s.elapsedMs = i * 1000;
            s.hasCpu = true;
            s.totalCpuPercent = (i == 5) ? 99.0 : 8.0; // Single 1-sample spike!
            spikeSamples.append(s);
        }
        const auto evSpike = wv::TelemetryMonitor::evaluateSustainedHighCpu(spikeSamples, 0, 90.0, 15000);
        QVERIFY(evSpike.windowSufficient);
        QVERIFY(!evSpike.highCpuSustained);
        QCOMPARE(evSpike.maxSustainedHighMs, qint64(0));

        QList<wv::TelemetrySample> burstSamples;
        for (int i = 0; i <= 16; ++i) {
            wv::TelemetrySample s;
            s.elapsedMs = i * 1000;
            s.hasCpu = true;
            s.totalCpuPercent = (i >= 2 && i <= 6) ? 95.0 : 8.0; // Only 4s burst < 15s
            burstSamples.append(s);
        }
        const auto evBurst = wv::TelemetryMonitor::evaluateSustainedHighCpu(burstSamples, 0, 90.0, 15000);
        QVERIFY(evBurst.windowSufficient);
        QVERIFY(!evBurst.highCpuSustained);
        QCOMPARE(evBurst.maxSustainedHighMs, qint64(4000));

        QList<wv::TelemetrySample> sustainedSamples;
        for (int i = 0; i <= 16; ++i) {
            wv::TelemetrySample s;
            s.elapsedMs = i * 1000;
            s.hasCpu = true;
            s.totalCpuPercent = (i >= 1) ? 95.0 : 10.0; // 15s sustained (1000..16000)
            sustainedSamples.append(s);
        }
        const auto evSust = wv::TelemetryMonitor::evaluateSustainedHighCpu(sustainedSamples, 0, 90.0, 15000);
        QVERIFY(evSust.windowSufficient);
        QVERIFY(evSust.highCpuSustained);
        QCOMPARE(evSust.maxSustainedHighMs, qint64(15000));
    }
}

QTEST_MAIN(TestM1cReviewRound3)
#include "test_m1c_review_round3.moc"
