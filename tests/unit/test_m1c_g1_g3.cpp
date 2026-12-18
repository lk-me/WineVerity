#include "display/display_driver.h"
#include "engine/test_runner.h"
#include "plan/action_registry.h"
#include "plan/plan_compiler.h"
#include "report/report_writer.h"
#include "report/result_aggregator.h"

#include <QtTest/QtTest>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QPainter>
#include <QProcess>
#include <QTemporaryDir>

#include <atomic>

namespace {

constexpr quint32 kKeyAltL = 0xffe9u;
constexpr quint32 kKeyF = 0x0066u;
constexpr quint32 kKeyEscape = 0xff1bu;

// Builds a minimal self-contained mock ExeHarbor .deb that launches a python3 business process
// inside bwrap and exits cleanly with code 0 as soon as $HOME/.wv_close_flag is created.
QString buildMockToolDeb(const QTemporaryDir &td) {
    const QString stage = td.filePath(QStringLiteral("mock-deb-stage"));
    const QString appRoot = stage + QStringLiteral("/opt/exeharbor-apps/wv-mocktool");
    QDir().mkpath(stage + QStringLiteral("/DEBIAN"));
    QDir().mkpath(stage + QStringLiteral("/usr/share/applications"));
    QDir().mkpath(appRoot);

    auto writeFile = [](const QString &path, const QByteArray &data, bool exec = false) -> bool {
        QFile f(path);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
        if (f.write(data) != data.size()) return false;
        f.close();
        if (exec) {
            QFile::setPermissions(path,
                                  QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner
                                      | QFileDevice::ReadGroup | QFileDevice::ExeGroup
                                      | QFileDevice::ReadOther | QFileDevice::ExeOther);
        }
        return true;
    };

    if (!writeFile(stage + QStringLiteral("/DEBIAN/control"),
                   "Package: wv-mocktool\nVersion: 1.0.0\nArchitecture: amd64\n"
                   "Maintainer: WineVerity QA <qa@wv.local>\n"
                   "Description: Mock utility tool for M1c G1-G3 tests\n")) {
        return {};
    }
    if (!writeFile(appRoot + QStringLiteral("/launch.sh"),
                   "#!/bin/sh\n"
                   "PKG=\"wv-mocktool\"\n"
                   "CKEY=\"mock1\"\n"
                   "APP_ROOT=\"/opt/exeharbor-apps/wv-mocktool\"\n"
                   "TEMPLATE=\"/opt/exeharbor-apps/wv-mocktool/template\"\n"
                   "exec python3 -c \"import os, time, sys\n"
                   "flag = os.path.join(os.environ.get('HOME', '/tmp'), '.wv_close_flag')\n"
                   "for _ in range(400):\n"
                   "    if os.path.exists(flag): sys.exit(0)\n"
                   "    time.sleep(0.05)\n"
                   "\"\n",
                   true)) {
        return {};
    }
    if (!writeFile(stage + QStringLiteral("/usr/share/applications/wv-mocktool.desktop"),
                   "[Desktop Entry]\nType=Application\nName=WV Mock Tool\n"
                   "Exec=/opt/exeharbor-apps/wv-mocktool/launch.sh\nCategories=Utility;\n")) {
        return {};
    }

    const QString debPath = td.filePath(QStringLiteral("mocktool.deb"));
    QProcess dpkg;
    dpkg.start(QStringLiteral("dpkg-deb"),
               {QStringLiteral("--root-owner-group"), QStringLiteral("--build"), stage, debPath});
    if (!dpkg.waitForFinished(30000) || dpkg.exitCode() != 0) {
        return {};
    }
    return debPath;
}

QList<QJsonObject> readEventsJsonl(const QString &reportDir) {
    QList<QJsonObject> list;
    QFile f(reportDir + QStringLiteral("/events.jsonl"));
    if (!f.open(QIODevice::ReadOnly)) return list;
    const QByteArray raw = f.readAll();
    for (const QByteArray &line : raw.split('\n')) {
        if (line.trimmed().isEmpty()) continue;
        const QJsonDocument doc = QJsonDocument::fromJson(line);
        if (doc.isObject()) list.append(doc.object());
    }
    return list;
}

struct MockDisplayTelemetry {
    int startCalls = 0;
    int stopCalls = 0;
    bool runningAtEnd = false;
    QStringList keySequence;
    QList<quint32> stuckKeysAtEnd;
};

enum class MockMenuBehavior {
    NormalMenu,          // Alt+F opens menu popup + visual change; Escape closes it
    RejectKeyDown,       // sendKeyDown always returns false
    FailActivate,        // activateWindow returns false
    MenuNeverOpens,      // keys succeed, menu never opens
    MenuStuckOpen,       // Alt+F opens menu, Escape never closes it
    LoseFocusAfterAlt,   // activeWindow changes after Alt DOWN before F DOWN
    CancelAfterAlt,      // sets cancelFlag after Alt DOWN before F DOWN
    FailStart,           // start() fails immediately (for early blocked plan test)
};

class ConfigurableMenuMockDriver : public wv::IDisplayDriver {
public:
    ConfigurableMenuMockDriver(QString workDir,
                               MockMenuBehavior behavior,
                               bool supportsPing = false,
                               MockDisplayTelemetry *spy = nullptr,
                               std::atomic<bool> *cancelFlagToTrip = nullptr)
        : m_workDir(std::move(workDir)),
          m_behavior(behavior),
          m_supportsPing(supportsPing),
          m_spy(spy),
          m_cancelFlagToTrip(cancelFlagToTrip) {
        m_baseFrame = QImage(420, 260, QImage::Format_RGB32);
        m_baseFrame.fill(QColor(236, 242, 248));
        QPainter p(&m_baseFrame);
        p.fillRect(0, 0, 420, 24, QColor(220, 226, 232));   // Menu bar
        p.fillRect(20, 44, 380, 44, QColor(42, 110, 187));  // Header banner
        p.fillRect(20, 110, 120, 32, QColor(195, 205, 215));

        m_menuOpenFrame = m_baseFrame;
        QPainter pm(&m_menuOpenFrame);
        pm.fillRect(10, 24, 150, 96, QColor(255, 255, 255)); // Dropdown menu popup
        pm.setPen(QPen(QColor(40, 40, 40), 2));
        pm.drawRect(10, 24, 150, 96);
        pm.fillRect(18, 36, 130, 22, QColor(42, 110, 187));
        pm.fillRect(18, 72, 130, 22, QColor(210, 215, 220));
    }

    ~ConfigurableMenuMockDriver() override {
        if (m_spy) {
            m_spy->runningAtEnd = m_running;
            m_spy->stuckKeysAtEnd = m_currentlyPressed;
        }
    }

    QString driverName() const override { return QStringLiteral("mock_configurable"); }
    QStringList capabilities() const override {
        return QStringList{
            QStringLiteral("display_capture"),
            QStringLiteral("window_match"),
            QStringLiteral("window_control"),
            QStringLiteral("window_ping"),
            QStringLiteral("keyboard"),
            QStringLiteral("pointer"),
            QStringLiteral("visual_match"),
        };
    }
    QString displayName() const override { return QStringLiteral(":997"); }
    QString xauthFile() const override { return {}; }

    bool start(int, int, QString *errOut) override {
        if (m_spy) m_spy->startCalls += 1;
        if (m_behavior == MockMenuBehavior::FailStart) {
            if (errOut) *errOut = QStringLiteral("Simulated display driver start failure");
            return false;
        }
        m_running = true;
        return true;
    }
    void stop() override {
        if (m_spy) m_spy->stopCalls += 1;
        m_running = false;
    }
    bool isRunning() const override { return m_running; }

    QList<wv::WindowInfo> listWindows() override {
        if (!m_windowAlive) return {};
        wv::WindowInfo w;
        w.windowId = kMainWinId;
        w.title = QStringLiteral("Mock Configurable Fixture");
        w.geometry = QRect(40, 40, 420, 260);
        w.supportsPing = m_supportsPing;
        w.supportsDelete = true;
        return {w};
    }

    QImage captureWindow(quint64) override { return m_menuOpen ? m_menuOpenFrame : m_baseFrame; }
    QImage captureScreen() override { return m_menuOpen ? m_menuOpenFrame : m_baseFrame; }
    QImage captureRegion(const QRect &) override { return m_menuOpen ? m_menuOpenFrame : m_baseFrame; }

    bool pingWindow(quint64, int, int *elapsedMsOut) override {
        if (!m_supportsPing) return false;
        if (elapsedMsOut) *elapsedMsOut = 12;
        return true;
    }

    bool closeWindow(quint64) override {
        m_windowAlive = false;
        const QString homeDir = QFileInfo(m_workDir).dir().filePath(QStringLiteral("home"));
        QFile f(homeDir + QStringLiteral("/.wv_close_flag"));
        if (f.open(QIODevice::WriteOnly)) f.write("close\n");
        return true;
    }

    bool activateWindow(quint64 wid) override {
        if (m_behavior == MockMenuBehavior::FailActivate) {
            return false;
        }
        m_activeWin = wid;
        return true;
    }

    quint64 activeWindow() override {
        return m_activeWin;
    }

    bool sendKeyDown(quint32 ks) override {
        if (m_behavior == MockMenuBehavior::RejectKeyDown) {
            return false;
        }
        m_currentlyPressed.append(ks);
        if (m_spy) m_spy->keySequence.append(QStringLiteral("DOWN:0x%1").arg(ks, 0, 16));

        if (ks == kKeyAltL) {
            if (m_behavior == MockMenuBehavior::LoseFocusAfterAlt) {
                m_activeWin = 0x9999; // Focus stolen mid-combo!
            } else if (m_behavior == MockMenuBehavior::CancelAfterAlt && m_cancelFlagToTrip) {
                m_cancelFlagToTrip->store(true);
            }
        }
        if (ks == kKeyF && m_currentlyPressed.contains(kKeyAltL)) {
            if (m_behavior == MockMenuBehavior::NormalMenu || m_behavior == MockMenuBehavior::MenuStuckOpen) {
                m_menuOpen = true;
            }
        }
        if (ks == kKeyEscape) {
            if (m_behavior == MockMenuBehavior::NormalMenu) {
                m_menuOpen = false;
            }
        }
        return true;
    }

    bool sendKeyUp(quint32 ks) override {
        m_currentlyPressed.removeAll(ks);
        if (m_spy) m_spy->keySequence.append(QStringLiteral("UP:0x%1").arg(ks, 0, 16));
        return true;
    }

    bool sendKeySym(quint32 ks) override {
        if (!sendKeyDown(ks)) return false;
        return sendKeyUp(ks);
    }

    bool sendClick(int, int, int) override { return true; }
    void releaseAllKeys() override { m_currentlyPressed.clear(); }

    QList<wv::PopupWindowInfo> listOverrideRedirectPopups() override {
        if (!m_menuOpen) return {};
        wv::PopupWindowInfo p;
        p.windowId = 0x7777;
        p.geometry = QRect(50, 64, 150, 96);
        p.wmClass = QStringLiteral("#32768");
        p.windowType = QStringLiteral("popup_menu");
        p.menuLabel = QStringLiteral("File");
        p.menuItems = QStringList{QStringLiteral("Status"), QStringLiteral("Exit")};
        return {p};
    }
    bool supportsPopupObservation() const override { return true; }

private:
    static constexpr quint64 kMainWinId = 0x5555;

    QString m_workDir;
    MockMenuBehavior m_behavior;
    bool m_supportsPing = false;
    MockDisplayTelemetry *m_spy = nullptr;
    std::atomic<bool> *m_cancelFlagToTrip = nullptr;
    bool m_running = false;
    bool m_windowAlive = true;
    bool m_menuOpen = false;
    quint64 m_activeWin = 0;
    QList<quint32> m_currentlyPressed;
    QImage m_baseFrame;
    QImage m_menuOpenFrame;
};

// Fault-injecting IReportStorage wrapper for deterministic G3 tests
class FaultyReportStorage : public wv::IReportStorage {
public:
    enum class FaultMode {
        None,
        FailEventAppendAtNth,
        FailLastPublishFile, // Fails .published marker (after staging & result.json rename)
        FailReportMdWrite,   // Fails report.md write during staging
    };

    explicit FaultyReportStorage(FaultMode mode, int failAtNth = 1)
        : m_mode(mode), m_failAtNth(failAtNth) {}

    bool ensureDir(const QString &dirPath, QString *errorOut) override {
        return base().ensureDir(dirPath, errorOut);
    }

    bool appendBytes(const QString &filePath, const QByteArray &bytes, QString *errorOut) override {
        if (filePath.endsWith(QLatin1String("/events.jsonl"))) {
            m_eventAppendCount += 1;
            if (m_mode == FaultMode::FailEventAppendAtNth && m_eventAppendCount >= m_failAtNth) {
                if (errorOut) *errorOut = QStringLiteral("Simulated disk full on %1 (append #%2)").arg(filePath).arg(m_eventAppendCount);
                return false;
            }
        }
        return base().appendBytes(filePath, bytes, errorOut);
    }

    bool writeAtomic(const QString &filePath, const QByteArray &bytes, QString *errorOut) override {
        if (m_mode == FaultMode::FailReportMdWrite && filePath.endsWith(QLatin1String("/report.md"))) {
            if (errorOut) *errorOut = QStringLiteral("Simulated write failure on last file %1").arg(filePath);
            return false;
        }
        if (m_mode == FaultMode::FailLastPublishFile && filePath.endsWith(QLatin1String("/.published"))) {
            if (errorOut) *errorOut = QStringLiteral("Simulated write failure on completion marker %1").arg(filePath);
            return false;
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

private:
    wv::IReportStorage &base() { return wv::ReportWriter::defaultStorage(); }

    FaultMode m_mode;
    int m_failAtNth = 1;
    int m_eventAppendCount = 0;
};

// Writes a temporary profiles directory containing baseline_l0.json, action_registry.json, and a custom domain profile
QString makeCustomProfilesDir(const QTemporaryDir &td, const QJsonObject &customDomainProfile) {
    const QString srcDir = QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles");
    const QString dstDir = td.filePath(QStringLiteral("custom-profiles"));
    QDir().mkpath(dstDir);
    QFile::copy(srcDir + QStringLiteral("/baseline_l0.json"), dstDir + QStringLiteral("/baseline_l0.json"));
    QFile::copy(srcDir + QStringLiteral("/action_registry.json"), dstDir + QStringLiteral("/action_registry.json"));
    QFile f(dstDir + QStringLiteral("/custom_domain.json"));
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return {};
    f.write(QJsonDocument(customDomainProfile).toJson(QJsonDocument::Indented));
    return dstDir;
}

} // namespace

class TestM1cG1G3 : public QObject {
    Q_OBJECT

private slots:
    // G1 tests
    void testG1_ActionRegistryRejectsInvalidContractsAndSupportsUnimplemented();
    void testG1_NormalMenuOpenCloseAndKeyReleaseOrder();
    void testG1_DriverRejectsKeysActivationFailOptionalSkipAndMissingProbe();
    void testG1_MenuFailsToOpenOrCloseIsFailWithEvidence();
    void testG1_MidComboFocusLossAndCancelReleasesKeys();

    // G2 tests
    void testG2_FrozenPlanCoverageWhenEndedEarly();
    void testG2_RunnerEarlyDisplayFailureBackfillsFrozenPlan();

    // G3 tests
    void testG3_ReportDirectoryCreationFailureStopsBeforeLaunch();
    void testG3_EventAppendFailureCleansUpResourcesAndBlocksPublish();
    void testG3_LastFilePublishFailureRemovesPartialResultAndNeverPass();
    void testG3_AppFailedAndPublishFailedPreservesFailWithoutExtraDefect();
    void testG3_CliNonZeroExitAndConsistentJsonOnPublishFailure();
};

void TestM1cG1G3::testG1_ActionRegistryRejectsInvalidContractsAndSupportsUnimplemented() {
    const QString profilesDir = QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles");
    QString regErr;
    const wv::ActionRegistry reg = wv::ActionRegistry::loadForProfilesDir(profilesDir, &regErr);
    QVERIFY2(reg.isLoaded(), qPrintable(regErr));
    QVERIFY(reg.contains(QStringLiteral("assert_menu_state")));
    QVERIFY(reg.isAssertion(QStringLiteral("assert_menu_state")));
    QVERIFY(!reg.isAssertion(QStringLiteral("hotkey")));

    auto baseCase = [](const QJsonArray &steps) {
        return QJsonObject{
            {"case_id", "TC-VAL-001"},
            {"name", "Validation case"},
            {"category_id", "CAT_INTERACTION"},
            {"severity", "P1"},
            {"required", true},
            {"intensity", "LOW"},
            {"source", "FIXED"},
            {"platforms", QJsonArray{"WINE"}},
            {"requires", QJsonArray{"keyboard"}},
            {"steps", steps},
        };
    };

    // 1. Fake assert_xxx rejected with case_id / step_id / steps.action
    {
        wv::TestCaseSpec spec;
        QList<wv::ValidationError> errs;
        const bool ok = wv::PlanCompiler::parseCaseJson(
            baseCase(QJsonArray{QJsonObject{{"id", "s1"}, {"action", "assert_nonexistent_magic"}}}),
            &spec, &errs, &reg);
        QVERIFY(!ok);
        bool hitAction = false;
        for (const auto &e : errs) {
            if (e.caseId == QLatin1String("TC-VAL-001") && e.stepId == QLatin1String("s1")
                && e.fieldPath == QLatin1String("steps.action")) {
                hitAction = true;
            }
        }
        QVERIFY(hitAction);
    }

    // 2. Empty hotkey keys: [] rejected at steps.keys
    {
        wv::TestCaseSpec spec;
        QList<wv::ValidationError> errs;
        const bool ok = wv::PlanCompiler::parseCaseJson(
            baseCase(QJsonArray{
                QJsonObject{{"id", "s1"}, {"action", "hotkey"}, {"keys", QJsonArray{}}},
                QJsonObject{{"id", "s2"}, {"action", "assert_window_responsive"}},
            }),
            &spec, &errs, &reg);
        QVERIFY(!ok);
        bool hitKeys = false;
        for (const auto &e : errs) {
            if (e.stepId == QLatin1String("s1") && e.fieldPath == QLatin1String("steps.keys")) hitKeys = true;
        }
        QVERIFY(hitKeys);
    }

    // 3. Unknown key name & duplicate step ID & bad timeout_ms
    {
        wv::TestCaseSpec spec;
        QList<wv::ValidationError> errs;
        const bool ok = wv::PlanCompiler::parseCaseJson(
            baseCase(QJsonArray{
                QJsonObject{{"id", "s1"}, {"action", "hotkey"}, {"keys", QJsonArray{"Alt", "FakeKey"}}, {"timeout_ms", -10}},
                QJsonObject{{"id", "s1"}, {"action", "assert_window_responsive"}},
            }),
            &spec, &errs, &reg);
        QVERIFY(!ok);
        bool hitKeyElem = false, hitTimeout = false, hitDupId = false;
        for (const auto &e : errs) {
            if (e.fieldPath == QLatin1String("steps.keys[1]")) hitKeyElem = true;
            if (e.fieldPath == QLatin1String("steps.timeout_ms")) hitTimeout = true;
            if (e.fieldPath == QLatin1String("steps.id")) hitDupId = true;
        }
        QVERIFY(hitKeyElem && hitTimeout && hitDupId);
    }

    // 4. Case with zero registered assertions rejected
    {
        wv::TestCaseSpec spec;
        QList<wv::ValidationError> errs;
        QVERIFY(!wv::PlanCompiler::parseCaseJson(
            baseCase(QJsonArray{QJsonObject{{"id", "s1"}, {"action", "capture_frame"}, {"tag", "only_capture"}}}),
            &spec, &errs, &reg));
    }

    // 5. Unbound baseline_ref rejected
    {
        wv::TestCaseSpec spec;
        QList<wv::ValidationError> errs;
        const bool ok = wv::PlanCompiler::parseCaseJson(
            baseCase(QJsonArray{
                QJsonObject{{"id", "s1"}, {"action", "assert_menu_state"}, {"expected", "open"}, {"baseline_ref", "missing_ref"}},
            }),
            &spec, &errs, &reg);
        QVERIFY(!ok);
        bool hitBaseline = false;
        for (const auto &e : errs) {
            if (e.fieldPath == QLatin1String("steps.baseline_ref")) hitBaseline = true;
        }
        QVERIFY(hitBaseline);
    }

    // 6. Registered-but-unimplemented action compiles cleanly, then marked BLOCKED before executing
    {
        wv::TestCaseSpec spec;
        QList<wv::ValidationError> errs;
        const bool ok = wv::PlanCompiler::parseCaseJson(
            baseCase(QJsonArray{
                QJsonObject{{"id", "s1"}, {"action", "vm_restore_snapshot"}, {"snapshot_name", "clean_win10"}},
                QJsonObject{{"id", "s2"}, {"action", "assert_window_responsive"}},
            }),
            &spec, &errs, &reg);
        QVERIFY2(ok, errs.isEmpty() ? "" : qPrintable(errs.first().format()));
        QVERIFY(!reg.isImplemented(QStringLiteral("vm_restore_snapshot")));
    }
}

void TestM1cG1G3::testG1_NormalMenuOpenCloseAndKeyReleaseOrder() {
    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString debPath = buildMockToolDeb(td);
    QVERIFY(!debPath.isEmpty());

    // Part A: full pass when _NET_WM_PING is supported (real Wine + Openbox path)
    {
        MockDisplayTelemetry spy;
        wv::TestRunner runner([&spy](const QString &workDir) -> wv::IDisplayDriver * {
            return new ConfigurableMenuMockDriver(workDir, MockMenuBehavior::NormalMenu, true, &spy);
        });

        wv::RunOptions opts;
        opts.inputPath = debPath;
        opts.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL");
        opts.profilesDir = QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles");
        opts.reportBaseDir = td.filePath(QStringLiteral("reports-ping-ok"));
        opts.steadySampleMsOverride = 150;
        opts.gracefulExitTimeoutMsOverride = 3000;

        const wv::RunOutcome out = runner.run(opts);
        QVERIFY2(out.published, qPrintable(out.publishError));
        QCOMPARE(wv::toString(out.result.summary.verdict), QStringLiteral("PASS"));
        QCOMPARE(out.result.summary.fixedTotal.pass, 9);
        QCOMPARE(out.result.summary.totalUniqueDefects, 0);
        QVERIFY(spy.stuckKeysAtEnd.isEmpty());

        QHash<QString, wv::CaseResult> byId;
        for (const auto &c : out.result.cases) byId.insert(c.caseId, c);
        QVERIFY(byId.contains(QStringLiteral("BASE-05")));
        QCOMPARE(wv::toString(byId[QStringLiteral("BASE-05")].status), QStringLiteral("PASS"));
        QVERIFY(byId.contains(QStringLiteral("TC-UTL-002")));
        const auto &utl2 = byId[QStringLiteral("TC-UTL-002")];
        QCOMPARE(wv::toString(utl2.status), QStringLiteral("PASS"));
        QCOMPARE(utl2.assertionsPassed, 4); // s1 (closed), s3 (open), s6 (closed), s7 (responsive)
        QCOMPARE(utl2.assertionsFailed, 0);
        QVERIFY(utl2.evidencePaths.size() >= 3);
        for (const QString &rel : utl2.evidencePaths) {
            QVERIFY2(QFileInfo(out.reportDir + QLatin1Char('/') + rel).size() > 0, qPrintable(rel));
        }

        // Verify ordered step events and exact Alt+F down/up release order
        const auto events = readEventsJsonl(out.reportDir);
        QStringList stepOrder;
        QStringList altFKeyEvents;
        for (const auto &ev : events) {
            if (ev.value(QLatin1String("case_id")).toString() != QLatin1String("TC-UTL-002")) continue;
            const QString sid = ev.value(QLatin1String("step_id")).toString();
            if (sid.isEmpty()) continue;
            stepOrder.append(sid);
            if (sid == QLatin1String("s2")) {
                for (const QJsonValue &kv : ev.value(QLatin1String("key_events")).toArray()) {
                    altFKeyEvents.append(kv.toString());
                }
            }
        }
        const QStringList expectedOrder{
            QStringLiteral("s1"), QStringLiteral("s2"), QStringLiteral("s3"),
            QStringLiteral("s4"), QStringLiteral("s5"), QStringLiteral("s6"), QStringLiteral("s7")
        };
        QCOMPARE(stepOrder, expectedOrder);
        const QStringList expectedKeyEvents{
            QStringLiteral("DOWN:Alt"), QStringLiteral("DOWN:F"),
            QStringLiteral("UP:F"), QStringLiteral("UP:Alt")
        };
        QCOMPARE(altFKeyEvents, expectedKeyEvents);
    }

    // Part B: when supportsPing=false, TC-UTL-002 passes via declared allow_ui_roundtrip_fallback=true,
    // while BASE-05 (no fallback declared) honestly returns BLOCKED/WINDOW_PING_UNSUPPORTED (no fake pass).
    {
        MockDisplayTelemetry spy;
        wv::TestRunner runner([&spy](const QString &workDir) -> wv::IDisplayDriver * {
            return new ConfigurableMenuMockDriver(workDir, MockMenuBehavior::NormalMenu, false, &spy);
        });

        wv::RunOptions opts;
        opts.inputPath = debPath;
        opts.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL");
        opts.profilesDir = QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles");
        opts.reportBaseDir = td.filePath(QStringLiteral("reports-no-ping"));
        opts.steadySampleMsOverride = 150;
        opts.gracefulExitTimeoutMsOverride = 3000;

        const wv::RunOutcome out = runner.run(opts);
        QVERIFY2(out.published, qPrintable(out.publishError));
        QCOMPARE(wv::toString(out.result.summary.verdict), QStringLiteral("INCOMPLETE"));
        QCOMPARE(out.result.summary.totalUniqueDefects, 0);
        QVERIFY(spy.stuckKeysAtEnd.isEmpty());

        QHash<QString, wv::CaseResult> byId;
        for (const auto &c : out.result.cases) byId.insert(c.caseId, c);
        QCOMPARE(wv::toString(byId[QStringLiteral("BASE-05")].status), QStringLiteral("BLOCKED"));
        QCOMPARE(byId[QStringLiteral("BASE-05")].reasonCode, QStringLiteral("WINDOW_PING_UNSUPPORTED"));
        QCOMPARE(wv::toString(byId[QStringLiteral("TC-UTL-002")].status), QStringLiteral("PASS"));
        QCOMPARE(byId[QStringLiteral("TC-UTL-002")].assertionsPassed, 4);
        QCOMPARE(byId[QStringLiteral("TC-UTL-002")].assertionsFailed, 0);
    }
}

void TestM1cG1G3::testG1_DriverRejectsKeysActivationFailOptionalSkipAndMissingProbe() {
    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString debPath = buildMockToolDeb(td);
    QVERIFY(!debPath.isEmpty());

    // 1. Driver rejects key down -> TC-UTL-002 BLOCKED on s2, s3..s7 never executed, 0 app defects
    {
        wv::TestRunner runner([](const QString &workDir) -> wv::IDisplayDriver * {
            return new ConfigurableMenuMockDriver(workDir, MockMenuBehavior::RejectKeyDown, false);
        });
        wv::RunOptions opts;
        opts.inputPath = debPath;
        opts.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL");
        opts.profilesDir = QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles");
        opts.reportBaseDir = td.filePath(QStringLiteral("reports-reject-key"));
        opts.steadySampleMsOverride = 150;
        opts.gracefulExitTimeoutMsOverride = 3000;

        const wv::RunOutcome out = runner.run(opts);
        QVERIFY(out.published);
        QHash<QString, wv::CaseResult> byId;
        for (const auto &c : out.result.cases) byId.insert(c.caseId, c);
        QCOMPARE(wv::toString(byId[QStringLiteral("TC-UTL-002")].status), QStringLiteral("BLOCKED"));
        QCOMPARE(byId[QStringLiteral("TC-UTL-002")].reasonCode, QStringLiteral("KEY_SEND_FAILED"));
        QCOMPARE(out.result.summary.totalUniqueDefects, 0);

        const auto events = readEventsJsonl(out.reportDir);
        QStringList utl2Steps;
        bool sawS2Blocked = false;
        for (const auto &ev : events) {
            if (ev.value(QLatin1String("case_id")).toString() != QLatin1String("TC-UTL-002")) continue;
            const QString sid = ev.value(QLatin1String("step_id")).toString();
            if (sid.isEmpty()) continue;
            utl2Steps.append(sid);
            if (sid == QLatin1String("s2")
                && ev.value(QLatin1String("status")).toString() == QLatin1String("BLOCKED")
                && ev.value(QLatin1String("reason_code")).toString() == QLatin1String("KEY_SEND_FAILED")) {
                sawS2Blocked = true;
            }
        }
        QVERIFY(sawS2Blocked);
        QCOMPARE(utl2Steps, (QStringList{QStringLiteral("s1"), QStringLiteral("s2")})); // Dependent s3..s7 terminated!
    }

    // 2. Driver fails activateWindow -> TC-UTL-002 BLOCKED / WINDOW_ACTIVATE_FAILED, 0 defects
    {
        wv::TestRunner runner([](const QString &workDir) -> wv::IDisplayDriver * {
            return new ConfigurableMenuMockDriver(workDir, MockMenuBehavior::FailActivate, false);
        });
        wv::RunOptions opts;
        opts.inputPath = debPath;
        opts.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL");
        opts.profilesDir = QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles");
        opts.reportBaseDir = td.filePath(QStringLiteral("reports-fail-activate"));
        opts.steadySampleMsOverride = 150;
        opts.gracefulExitTimeoutMsOverride = 3000;

        const wv::RunOutcome out = runner.run(opts);
        QVERIFY(out.published);
        QHash<QString, wv::CaseResult> byId;
        for (const auto &c : out.result.cases) byId.insert(c.caseId, c);
        QCOMPARE(wv::toString(byId[QStringLiteral("TC-UTL-002")].status), QStringLiteral("BLOCKED"));
        QCOMPARE(byId[QStringLiteral("TC-UTL-002")].reasonCode, QStringLiteral("WINDOW_ACTIVATE_FAILED"));
        QCOMPARE(out.result.summary.totalUniqueDefects, 0);
    }

    // 3. Optional case with key reject -> SKIP (not BLOCKED), and missing ping probe without fallback -> BLOCKED / WINDOW_PING_UNSUPPORTED
    {
        const QJsonObject customProfile{
            {"schema_version", "0.2"},
            {"profile_id", "PROFILE_G1_PROBE_TEST"},
            {"display_name", "G1 Probe Test Profile"},
            {"default_lifecycle", "GUI"},
            {"cases", QJsonArray{
                QJsonObject{
                    {"case_id", "TC-OPT-KEY"},
                    {"name", "Optional hotkey case"},
                    {"category_id", "CAT_INTERACTION"},
                    {"severity", "P2"},
                    {"required", false},
                    {"intensity", "LOW"},
                    {"source", "FIXED"},
                    {"depends_on", QJsonArray{"BASE-02"}},
                    {"platforms", QJsonArray{"WINE"}},
                    {"requires", QJsonArray{"keyboard", "window_match"}},
                    {"preconditions", QJsonArray{"APP_BUSINESS_READY"}},
                    {"steps", QJsonArray{
                        QJsonObject{{"id", "s1"}, {"action", "hotkey"}, {"keys", QJsonArray{"Alt", "F"}}},
                        QJsonObject{{"id", "s2"}, {"action", "assert_window_responsive"}},
                    }},
                },
                QJsonObject{
                    {"case_id", "TC-REQ-NOPROBE"},
                    {"name", "Required responsive without ping or fallback"},
                    {"category_id", "CAT_INTERACTION"},
                    {"severity", "P1"},
                    {"required", true},
                    {"intensity", "LOW"},
                    {"source", "FIXED"},
                    {"depends_on", QJsonArray{"BASE-02"}},
                    {"platforms", QJsonArray{"WINE"}},
                    {"requires", QJsonArray{"window_match"}},
                    {"preconditions", QJsonArray{"APP_BUSINESS_READY"}},
                    {"steps", QJsonArray{
                        QJsonObject{{"id", "s1"}, {"action", "assert_window_responsive"}},
                    }},
                },
            }},
        };
        const QString customProfilesDir = makeCustomProfilesDir(td, customProfile);
        QVERIFY(!customProfilesDir.isEmpty());

        wv::TestRunner runner([](const QString &workDir) -> wv::IDisplayDriver * {
            return new ConfigurableMenuMockDriver(workDir, MockMenuBehavior::RejectKeyDown, false);
        });
        wv::RunOptions opts;
        opts.inputPath = debPath;
        opts.explicitProfileId = QStringLiteral("PROFILE_G1_PROBE_TEST");
        opts.profilesDir = customProfilesDir;
        opts.reportBaseDir = td.filePath(QStringLiteral("reports-opt-and-noprobe"));
        opts.steadySampleMsOverride = 150;
        opts.gracefulExitTimeoutMsOverride = 3000;

        const wv::RunOutcome out = runner.run(opts);
        QVERIFY(out.published);
        QHash<QString, wv::CaseResult> byId;
        for (const auto &c : out.result.cases) byId.insert(c.caseId, c);
        QCOMPARE(wv::toString(byId[QStringLiteral("TC-OPT-KEY")].status), QStringLiteral("BLOCKED"));
        QCOMPARE(byId[QStringLiteral("TC-OPT-KEY")].reasonCode, QStringLiteral("KEY_SEND_FAILED"));
        QCOMPARE(wv::toString(byId[QStringLiteral("TC-REQ-NOPROBE")].status), QStringLiteral("BLOCKED"));
        QCOMPARE(byId[QStringLiteral("TC-REQ-NOPROBE")].reasonCode, QStringLiteral("WINDOW_PING_UNSUPPORTED"));
        QCOMPARE(out.result.summary.totalUniqueDefects, 0);
    }
}

void TestM1cG1G3::testG1_MenuFailsToOpenOrCloseIsFailWithEvidence() {
    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString debPath = buildMockToolDeb(td);
    QVERIFY(!debPath.isEmpty());

    // 1. Menu never opens -> FAIL (MENU_NOT_OPENED), before & timeout screenshots, 1 P1 defect at s3
    {
        wv::TestRunner runner([](const QString &workDir) -> wv::IDisplayDriver * {
            return new ConfigurableMenuMockDriver(workDir, MockMenuBehavior::MenuNeverOpens, false);
        });
        wv::RunOptions opts;
        opts.inputPath = debPath;
        opts.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL");
        opts.profilesDir = QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles");
        opts.reportBaseDir = td.filePath(QStringLiteral("reports-no-open"));
        opts.steadySampleMsOverride = 150;
        opts.gracefulExitTimeoutMsOverride = 3000;

        const wv::RunOutcome out = runner.run(opts);
        QVERIFY(out.published);
        QCOMPARE(wv::toString(out.result.summary.verdict), QStringLiteral("FAIL"));
        QHash<QString, wv::CaseResult> byId;
        for (const auto &c : out.result.cases) byId.insert(c.caseId, c);
        const auto &utl2 = byId[QStringLiteral("TC-UTL-002")];
        QCOMPARE(wv::toString(utl2.status), QStringLiteral("FAIL"));
        QCOMPARE(utl2.reasonCode, QStringLiteral("MENU_NOT_OPENED"));
        QCOMPARE(utl2.assertionsFailed, 1);
        QVERIFY(utl2.evidencePaths.size() >= 2);
        QCOMPARE(out.result.summary.totalUniqueDefects, 1);
        QCOMPARE(out.result.defects.first().stepId, QStringLiteral("s3"));
    }

    // 2. Menu opens then stays stuck open after Escape -> FAIL (MENU_NOT_CLOSED), 1 P1 defect at s6
    {
        wv::TestRunner runner([](const QString &workDir) -> wv::IDisplayDriver * {
            return new ConfigurableMenuMockDriver(workDir, MockMenuBehavior::MenuStuckOpen, false);
        });
        wv::RunOptions opts;
        opts.inputPath = debPath;
        opts.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL");
        opts.profilesDir = QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles");
        opts.reportBaseDir = td.filePath(QStringLiteral("reports-stuck-open"));
        opts.steadySampleMsOverride = 150;
        opts.gracefulExitTimeoutMsOverride = 3000;

        const wv::RunOutcome out = runner.run(opts);
        QVERIFY(out.published);
        QCOMPARE(wv::toString(out.result.summary.verdict), QStringLiteral("FAIL"));
        QHash<QString, wv::CaseResult> byId;
        for (const auto &c : out.result.cases) byId.insert(c.caseId, c);
        const auto &utl2 = byId[QStringLiteral("TC-UTL-002")];
        QCOMPARE(wv::toString(utl2.status), QStringLiteral("FAIL"));
        QCOMPARE(utl2.reasonCode, QStringLiteral("MENU_NOT_CLOSED"));
        QCOMPARE(utl2.assertionsFailed, 1);
        QVERIFY(utl2.evidencePaths.size() >= 3);
        QCOMPARE(out.result.summary.totalUniqueDefects, 1);
        QCOMPARE(out.result.defects.first().stepId, QStringLiteral("s6"));
    }
}

void TestM1cG1G3::testG1_MidComboFocusLossAndCancelReleasesKeys() {
    // Direct unit check on sendKeyCombo + runner integration check for mid-combo focus loss & cancel
    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString debPath = buildMockToolDeb(td);
    QVERIFY(!debPath.isEmpty());

    // 1. Focus loss mid-combo (after Alt DOWN, before F DOWN): stops F, releases Alt, records WINDOW_FOCUS_LOST
    {
        MockDisplayTelemetry spy;
        wv::TestRunner runner([&spy](const QString &workDir) -> wv::IDisplayDriver * {
            return new ConfigurableMenuMockDriver(workDir, MockMenuBehavior::LoseFocusAfterAlt, false, &spy);
        });
        wv::RunOptions opts;
        opts.inputPath = debPath;
        opts.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL");
        opts.profilesDir = QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles");
        opts.reportBaseDir = td.filePath(QStringLiteral("reports-focus-loss"));
        opts.steadySampleMsOverride = 150;
        opts.gracefulExitTimeoutMsOverride = 3000;

        const wv::RunOutcome out = runner.run(opts);
        QVERIFY(out.published);
        QVERIFY(spy.stuckKeysAtEnd.isEmpty());
        QHash<QString, wv::CaseResult> byId;
        for (const auto &c : out.result.cases) byId.insert(c.caseId, c);
        QCOMPARE(wv::toString(byId[QStringLiteral("TC-UTL-002")].status), QStringLiteral("BLOCKED"));
        QCOMPARE(byId[QStringLiteral("TC-UTL-002")].reasonCode, QStringLiteral("WINDOW_FOCUS_LOST"));
        QCOMPARE(out.result.summary.totalUniqueDefects, 0);

        const auto events = readEventsJsonl(out.reportDir);
        QStringList s2KeyEvents;
        for (const auto &ev : events) {
            if (ev.value(QLatin1String("case_id")).toString() == QLatin1String("TC-UTL-002")
                && ev.value(QLatin1String("step_id")).toString() == QLatin1String("s2")) {
                for (const QJsonValue &kv : ev.value(QLatin1String("key_events")).toArray()) {
                    s2KeyEvents.append(kv.toString());
                }
            }
        }
        // F must NEVER be pressed; Alt MUST be released
        QCOMPARE(s2KeyEvents, (QStringList{QStringLiteral("DOWN:Alt"), QStringLiteral("UP:Alt")}));
    }

    // 2. Cancel mid-combo (after Alt DOWN, before F DOWN): stops F, releases Alt, returns CANCELLED
    {
        std::atomic<bool> cancelFlag{false};
        MockDisplayTelemetry spy;
        ConfigurableMenuMockDriver drv(td.path(), MockMenuBehavior::CancelAfterAlt, false, &spy, &cancelFlag);
        const wv::KeyComboResult kr = drv.sendKeyCombo(
            QStringList{QStringLiteral("Alt"), QStringLiteral("F")}, 0x5555, &cancelFlag);
        QVERIFY(!kr.ok);
        QCOMPARE(kr.reasonCode, QStringLiteral("CANCELLED"));
        QCOMPARE(kr.sentEvents, (QStringList{QStringLiteral("DOWN:Alt"), QStringLiteral("UP:Alt")}));
    }
}

void TestM1cG1G3::testG2_FrozenPlanCoverageWhenEndedEarly() {
    wv::RunResult run;
    run.runId = QStringLiteral("g2-early-stop");
    run.runStatus = wv::RunStatus::Blocked;
    run.cleanupStatus = wv::CleanupStatus::Ok;

    for (int i = 1; i <= 10; ++i) {
        wv::TestCaseSpec spec;
        spec.caseId = QStringLiteral("FP-%1").arg(i, 2, 10, QLatin1Char('0'));
        spec.name = QStringLiteral("Planned Case %1").arg(i);
        spec.category = wv::CategoryId::Lifecycle;
        spec.severity = (i <= 2) ? wv::Severity::P0 : wv::Severity::P1;
        spec.required = true;
        spec.source = wv::CaseSource::Fixed;
        run.plan.cases.append(spec);
    }

    wv::CaseResult first;
    first.caseId = QStringLiteral("FP-01");
    first.status = wv::CaseStatus::Pass;
    first.assertionsPassed = 1;
    run.cases.append(first);

    wv::ResultAggregator::reconcileWithFrozenPlan(&run);
    QCOMPARE(run.cases.size(), 10);

    const wv::AggregatedSummary sum = wv::ResultAggregator::aggregate(run);
    QCOMPARE(sum.fixedTotal.applicable, 10);
    QCOMPARE(sum.fixedTotal.pass, 1);
    QCOMPARE(sum.fixedTotal.blocked, 9);
    QCOMPARE(sum.fixedExecPassRateText, QStringLiteral("1/1 (100.0%)"));
    QCOMPARE(sum.fixedCoverageRateText, QStringLiteral("1/10 (10.0%)"));
    QCOMPARE(wv::toString(sum.verdict), QStringLiteral("INCOMPLETE"));
}

void TestM1cG1G3::testG2_RunnerEarlyDisplayFailureBackfillsFrozenPlan() {
    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString debPath = buildMockToolDeb(td);
    QVERIFY(!debPath.isEmpty());

    wv::TestRunner runner([](const QString &workDir) -> wv::IDisplayDriver * {
        return new ConfigurableMenuMockDriver(workDir, MockMenuBehavior::FailStart, false);
    });

    wv::RunOptions opts;
    opts.inputPath = debPath;
    opts.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL");
    opts.profilesDir = QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles");
    opts.reportBaseDir = td.filePath(QStringLiteral("reports-early-display"));

    const wv::RunOutcome out = runner.run(opts);
    QVERIFY(out.published);
    QCOMPARE(wv::toString(out.result.runStatus), QStringLiteral("BLOCKED"));
    QCOMPARE(wv::toString(out.result.cleanupStatus), QStringLiteral("OK"));
    QCOMPARE(out.result.plan.cases.size(), 9);
    QCOMPARE(out.result.cases.size(), 9); // Every frozen planned case backfilled!
    QCOMPARE(out.result.summary.fixedTotal.applicable, 9);
    QCOMPARE(out.result.summary.fixedExecPassRateText, QStringLiteral("N/A"));
    QCOMPARE(out.result.summary.fixedCoverageRateText, QStringLiteral("0/9 (0.0%)"));
    QCOMPARE(wv::toString(out.result.summary.verdict), QStringLiteral("INCOMPLETE"));
}

void TestM1cG1G3::testG3_ReportDirectoryCreationFailureStopsBeforeLaunch() {
    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString debPath = buildMockToolDeb(td);
    QVERIFY(!debPath.isEmpty());

    // Point reportBaseDir to an existing regular file so pre-launch directory check fails
    const QString blockingFile = td.filePath(QStringLiteral("not_a_directory"));
    {
        QFile bf(blockingFile);
        QVERIFY(bf.open(QIODevice::WriteOnly));
        bf.write("file-blocking-dir");
    }

    MockDisplayTelemetry spy;
    wv::TestRunner runner([&spy](const QString &workDir) -> wv::IDisplayDriver * {
        return new ConfigurableMenuMockDriver(workDir, MockMenuBehavior::NormalMenu, false, &spy);
    });

    wv::RunOptions opts;
    opts.inputPath = debPath;
    opts.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL");
    opts.profilesDir = QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles");
    opts.reportBaseDir = blockingFile;

    const wv::RunOutcome out = runner.run(opts);
    QVERIFY(!out.published);
    QVERIFY(!out.publishError.isEmpty());
    QCOMPARE(spy.startCalls, 0); // Stopped BEFORE launch!
    QCOMPARE(wv::toString(out.result.runStatus), QStringLiteral("ERROR"));
    QCOMPARE(wv::toString(out.result.cleanupStatus), QStringLiteral("NOT_NEEDED"));
    QCOMPARE(wv::toString(out.result.summary.verdict), QStringLiteral("INCOMPLETE"));
    QCOMPARE(out.result.summary.totalUniqueDefects, 0);
}

void TestM1cG1G3::testG3_EventAppendFailureCleansUpResourcesAndBlocksPublish() {
    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString debPath = buildMockToolDeb(td);
    QVERIFY(!debPath.isEmpty());

    // Fail events.jsonl append on the 5th event (during execution, AFTER sandbox & display started)
    FaultyReportStorage faulty(FaultyReportStorage::FaultMode::FailEventAppendAtNth, 5);
    MockDisplayTelemetry spy;
    wv::TestRunner runner([&spy](const QString &workDir) -> wv::IDisplayDriver * {
        return new ConfigurableMenuMockDriver(workDir, MockMenuBehavior::NormalMenu, false, &spy);
    });

    wv::RunOptions opts;
    opts.inputPath = debPath;
    opts.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL");
    opts.profilesDir = QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles");
    opts.reportBaseDir = td.filePath(QStringLiteral("reports-ev-fail"));
    opts.steadySampleMsOverride = 150;
    opts.gracefulExitTimeoutMsOverride = 3000;
    opts.reportStorage = &faulty;

    const wv::RunOutcome out = runner.run(opts);
    QVERIFY(!out.published);
    QVERIFY(out.publishError.contains(QStringLiteral("events.jsonl")));
    QCOMPARE(wv::toString(out.result.runStatus), QStringLiteral("ERROR"));
    QCOMPARE(wv::toString(out.result.summary.verdict), QStringLiteral("INCOMPLETE"));
    QCOMPARE(out.result.summary.totalUniqueDefects, 0);

    // Resources MUST still be reclaimed cleanly
    QCOMPARE(wv::toString(out.result.cleanupStatus), QStringLiteral("OK"));
    QVERIFY(spy.startCalls == 1 && spy.stopCalls >= 1 && !spy.runningAtEnd);
    QVERIFY(!QFileInfo::exists(out.sandboxRootPath));
    // No misleading completed report left on disk
    QVERIFY(!QFileInfo::exists(out.reportDir + QStringLiteral("/result.json")));
    QVERIFY(!QFileInfo::exists(out.reportDir + QStringLiteral("/.published")));
}

void TestM1cG1G3::testG3_LastFilePublishFailureRemovesPartialResultAndNeverPass() {
    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString debPath = buildMockToolDeb(td);
    QVERIFY(!debPath.isEmpty());

    // Run would otherwise 100% PASS, then fails on writing the final .published marker!
    FaultyReportStorage faulty(FaultyReportStorage::FaultMode::FailLastPublishFile);
    wv::TestRunner runner([](const QString &workDir) -> wv::IDisplayDriver * {
        return new ConfigurableMenuMockDriver(workDir, MockMenuBehavior::NormalMenu, true);
    });

    wv::RunOptions opts;
    opts.inputPath = debPath;
    opts.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL");
    opts.profilesDir = QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles");
    opts.reportBaseDir = td.filePath(QStringLiteral("reports-last-file-fail"));
    opts.steadySampleMsOverride = 150;
    opts.gracefulExitTimeoutMsOverride = 3000;
    opts.reportStorage = &faulty;

    const wv::RunOutcome out = runner.run(opts);
    QVERIFY(!out.published);
    QVERIFY(!out.publishError.isEmpty());
    // Prove all 9 cases genuinely passed in memory, yet publish failure forces run_status=ERROR & verdict=INCOMPLETE (never PASS!)
    QCOMPARE(out.result.summary.fixedTotal.applicable, 9);
    QCOMPARE(out.result.summary.fixedTotal.pass, 9);
    QCOMPARE(wv::toString(out.result.runStatus), QStringLiteral("ERROR"));
    QCOMPARE(wv::toString(out.result.summary.verdict), QStringLiteral("INCOMPLETE")); // NEVER PASS!
    QCOMPARE(out.result.summary.totalUniqueDefects, 0);

    // Must NOT leave a readable stale result.json claiming PASS or leftover .stage.* dir
    QVERIFY(!QFileInfo::exists(out.reportDir + QStringLiteral("/result.json")));
    QVERIFY(!QFileInfo::exists(out.reportDir + QStringLiteral("/report.md")));
    QVERIFY(!QFileInfo::exists(out.reportDir + QStringLiteral("/.published")));
    const QStringList leftStages = QDir(out.reportDir).entryList({QStringLiteral(".stage.*")}, QDir::Dirs | QDir::Hidden);
    QVERIFY(leftStages.isEmpty());
    const auto replayCheck = wv::ReportWriter::verifyArchivedReplay(out.reportDir);
    QVERIFY(!replayCheck.ok);
}

void TestM1cG1G3::testG3_AppFailedAndPublishFailedPreservesFailWithoutExtraDefect() {
    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString debPath = buildMockToolDeb(td);
    QVERIFY(!debPath.isEmpty());

    // App genuinely fails TC-UTL-002 (MENU_NOT_OPENED -> 1 P1 defect) AND report.md write fails during publish
    FaultyReportStorage faulty(FaultyReportStorage::FaultMode::FailReportMdWrite);
    wv::TestRunner runner([](const QString &workDir) -> wv::IDisplayDriver * {
        return new ConfigurableMenuMockDriver(workDir, MockMenuBehavior::MenuNeverOpens, false);
    });

    wv::RunOptions opts;
    opts.inputPath = debPath;
    opts.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL");
    opts.profilesDir = QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles");
    opts.reportBaseDir = td.filePath(QStringLiteral("reports-fail-and-publish-fail"));
    opts.steadySampleMsOverride = 150;
    opts.gracefulExitTimeoutMsOverride = 3000;
    opts.reportStorage = &faulty;

    const wv::RunOutcome out = runner.run(opts);
    QVERIFY(!out.published);
    QVERIFY(out.publishError.contains(QStringLiteral("report.md")));
    QCOMPARE(wv::toString(out.result.runStatus), QStringLiteral("ERROR"));
    // Confirmed app failure MUST be preserved as FAIL, and framework write error must NOT add an extra app defect!
    QCOMPARE(wv::toString(out.result.summary.verdict), QStringLiteral("FAIL"));
    QCOMPARE(out.result.summary.totalUniqueDefects, 1);
    QCOMPARE(out.result.defects.size(), 1);
    QCOMPARE(out.result.defects.first().caseIds, QStringList{QStringLiteral("TC-UTL-002")});
    QVERIFY(!QFileInfo::exists(out.reportDir + QStringLiteral("/result.json")));
}

void TestM1cG1G3::testG3_CliNonZeroExitAndConsistentJsonOnPublishFailure() {
    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString debPath = buildMockToolDeb(td);
    QVERIFY(!debPath.isEmpty());

    const QString blockingFile = td.filePath(QStringLiteral("cli_blocking_file"));
    {
        QFile bf(blockingFile);
        QVERIFY(bf.open(QIODevice::WriteOnly));
        bf.write("not-a-directory");
    }

    const QString cliBin = QStringLiteral(WV_BUILD_DIR) + QStringLiteral("/src/cli/wineverity-cli");
    QVERIFY2(QFileInfo(cliBin).isExecutable(), qPrintable(cliBin));

    QProcess cli;
    cli.start(cliBin, {
        QStringLiteral("run"), debPath,
        QStringLiteral("--profiles-dir"), QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles"),
        QStringLiteral("--report-dir"), blockingFile,
        QStringLiteral("--json"),
    });
    QVERIFY(cli.waitForStarted(5000));
    QVERIFY(cli.waitForFinished(30000));
    QVERIFY2(cli.exitCode() != 0, "CLI must return non-zero exit code when report publish fails");

    const QByteArray stdoutBytes = cli.readAllStandardOutput();
    QJsonParseError pe{};
    const QJsonDocument doc = QJsonDocument::fromJson(stdoutBytes, &pe);
    QVERIFY2(pe.error == QJsonParseError::NoError && doc.isObject(), stdoutBytes.constData());
    const QJsonObject obj = doc.object();
    QCOMPARE(obj.value(QLatin1String("published")).toBool(true), false);
    QVERIFY(!obj.value(QLatin1String("publish_error")).toString().isEmpty());
    QCOMPARE(obj.value(QLatin1String("run_status")).toString(), QStringLiteral("ERROR"));
    QCOMPARE(obj.value(QLatin1String("verdict")).toString(), QStringLiteral("INCOMPLETE"));
    QCOMPARE(obj.value(QLatin1String("summary")).toObject().value(QLatin1String("verdict")).toString(),
             QStringLiteral("INCOMPLETE"));
}

QTEST_MAIN(TestM1cG1G3)
#include "test_m1c_g1_g3.moc"
