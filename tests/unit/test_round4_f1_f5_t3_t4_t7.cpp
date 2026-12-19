#include "ai/ai_gateway.h"
#include "display/display_driver.h"
#include "engine/document_actions.h"
#include "engine/high_explorer.h"
#include "engine/run_session.h"
#include "engine/test_runner.h"
#include "parity/parity_comparator.h"
#include "plan/plan_compiler.h"
#include "probe/control_probe.h"
#include "report/archive_validator.h"
#include "report/report_writer.h"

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
#include <QtTest>

#include <unistd.h>

namespace {

QImage makeNonBlank(const QColor &accent = QColor(42, 110, 187)) {
    QImage img(520, 340, QImage::Format_RGB32);
    img.fill(QColor(238, 243, 249));
    QPainter p(&img);
    p.fillRect(QRect(20, 20, 480, 40), accent);
    p.fillRect(QRect(30, 90, 140, 36), QColor(34, 139, 34));
    p.fillRect(QRect(200, 90, 140, 36), QColor(200, 40, 40));
    return img;
}

QString buildR4MockDeb(QTemporaryDir &td, const QString &pkgName, const QString &category = QStringLiteral("Utility")) {
    const QString stage = td.filePath(QStringLiteral("stage-") + pkgName);
    const QString appRoot = stage + QStringLiteral("/opt/exeharbor-apps/") + pkgName;
    QDir().mkpath(stage + QStringLiteral("/DEBIAN"));
    QDir().mkpath(stage + QStringLiteral("/usr/share/applications"));
    QDir().mkpath(appRoot + QStringLiteral("/bin"));

    QFile ctrl(stage + QStringLiteral("/DEBIAN/control"));
    if (!ctrl.open(QIODevice::WriteOnly | QIODevice::Truncate)) return {};
    ctrl.write(QStringLiteral(
                   "Package: %1\nVersion: 1.0.0\nArchitecture: amd64\n"
                   "Maintainer: WineVerity QA <qa@wv.local>\n"
                   "Description: Round 4 review regression mock package\n")
                   .arg(pkgName).toUtf8());
    ctrl.close();

    const QString launcherRel = QStringLiteral("/opt/exeharbor-apps/%1/bin/%1").arg(pkgName);
    QFile sh(stage + launcherRel);
    if (!sh.open(QIODevice::WriteOnly | QIODevice::Truncate)) return {};
    sh.write(QStringLiteral(
                 "#!/bin/sh\n"
                 "PKG=\"%1\"\n"
                 "CKEY=\"mock1\"\n"
                 "APP_ROOT=\"/opt/exeharbor-apps/%1\"\n"
                 "TEMPLATE=\"/opt/exeharbor-apps/%1/template\"\n"
                 "exec python3 -c 'import os, signal, time, sys\n"
                 "stop = os.path.join(os.environ.get(\"WV_TASK_FILES_DIR\", \"/tmp\"), \"mock_exit\")\n"
                 "signal.signal(signal.SIGTERM, lambda s, f: sys.exit(0))\n"
                 "for _ in range(1200):\n"
                 "    if os.path.exists(stop): sys.exit(0)\n"
                 "    time.sleep(0.05)\n"
                 "'\n").arg(pkgName).toUtf8());
    sh.close();
    sh.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner
                      | QFileDevice::ReadGroup | QFileDevice::ExeGroup
                      | QFileDevice::ReadOther | QFileDevice::ExeOther);

    QFile desk(stage + QStringLiteral("/usr/share/applications/%1.desktop").arg(pkgName));
    if (!desk.open(QIODevice::WriteOnly | QIODevice::Truncate)) return {};
    desk.write(QStringLiteral(
                   "[Desktop Entry]\nType=Application\nName=%1\nExec=%2\nCategories=%3;\n")
                   .arg(pkgName, launcherRel, category).toUtf8());
    desk.close();

    const QString debPath = td.filePath(pkgName + QStringLiteral("_1.0.0_amd64.deb"));
    QProcess p;
    p.start(QStringLiteral("dpkg-deb"), {QStringLiteral("--build"), stage, debPath});
    if (!p.waitForStarted(3000) || !p.waitForFinished(15000) || p.exitCode() != 0) return {};
    return debPath;
}

bool createStoredDocx(const QString &path, const QString &text) {
    QTemporaryDir td;
    if (!td.isValid()) return false;
    QDir().mkpath(td.filePath(QStringLiteral("word")));
    QFile xml(td.filePath(QStringLiteral("word/document.xml")));
    if (!xml.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    xml.write(QStringLiteral(
                  "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
                  "<w:document xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">"
                  "<w:body><w:p><w:r><w:t>%1</w:t></w:r></w:p></w:body></w:document>")
                  .arg(text).toUtf8());
    xml.close();
    QProcess z;
    z.setWorkingDirectory(td.path());
    z.start(QStringLiteral("python3"), {
        QStringLiteral("-c"),
        QStringLiteral("import zipfile, sys; z=zipfile.ZipFile(sys.argv[1],'w'); z.write('word/document.xml'); z.close()"),
        path
    });
    return z.waitForStarted(3000) && z.waitForFinished(5000) && z.exitCode() == 0;
}

struct SpyCounters {
    int clicksSent = 0;
    int hotkeysSent = 0;
    int textsSent = 0;
    int pingsSent = 0;
    QStringList sentCombos;
};

class R4MockDisplay : public wv::IDisplayDriver {
public:
    QString windowTitle = QStringLiteral("WineVerity R4 Fixture");
    QString menuPopupLabel = QStringLiteral("File");
    QStringList menuPopupItems = {QStringLiteral("Status"), QStringLiteral("Exit")};
    bool loginMode = false;
    bool focusLostDuringStress = false;
    bool rejectFirstExploreClickThenBlank = false;
    bool officeMode = false;
    bool officeBrokenReopen = false;
    bool clipboardSupported = true;
    bool neverMapWindow = false;
    SpyCounters *spy = nullptr;

    explicit R4MockDisplay(QString workDir, SpyCounters *s = nullptr)
        : spy(s), m_workDir(std::move(workDir)) {}

    QString driverName() const override { return QStringLiteral("mock_r4"); }
    QStringList capabilities() const override {
        return {
            QStringLiteral("display_capture"), QStringLiteral("window_match"),
            QStringLiteral("window_control"), QStringLiteral("window_ping"),
            QStringLiteral("keyboard"), QStringLiteral("pointer"),
            QStringLiteral("visual_match"),
        };
    }
    QString displayName() const override { return QStringLiteral(":94"); }
    QString xauthFile() const override { return {}; }
    bool start(int, int, QString *) override { m_running = true; return true; }
    void stop() override { m_running = false; }
    bool isRunning() const override { return m_running; }

    QList<wv::WindowInfo> listWindows() override {
        if (!m_running || m_closed || neverMapWindow) return {};
        wv::WindowInfo w;
        w.windowId = loginMode ? 0x9410 : 0x9400;
        w.pid = ::getpid();
        w.title = loginMode ? QStringLiteral("WineVerity Sign In")
                            : (m_clickCount > 0
                                   ? QStringLiteral("%1 [clicks=%2]").arg(windowTitle).arg(m_clickCount)
                                   : windowTitle);
        w.wmClass = QStringLiteral("r4fixture.exe");
        w.geometry = QRect(40, 40, 520, 340);
        w.supportsPing = true;
        w.supportsDelete = true;
        return {w};
    }

    QImage captureWindow(quint64) override {
        if (m_blank) {
            QImage blank(520, 340, QImage::Format_RGB32);
            blank.fill(Qt::white);
            return blank;
        }
        QImage img = makeNonBlank(m_officeDocLoaded ? QColor(24, 128, 70) : QColor(42, 110, 187));
        if (officeMode && !m_editorText.isEmpty()) {
            // Paint distinct editor indicator reflecting current document text length & tail
            QPainter p(&img);
            const int barW = std::min(400, 40 + static_cast<int>(m_editorText.size()) * 6);
            p.fillRect(QRect(40, 160, 400, 60), QColor(245, 248, 255));
            p.fillRect(QRect(44, 206, barW, 10), QColor(20, 50, 120));
            p.setPen(QColor(20, 40, 90));
            p.drawText(QRect(46, 166, 388, 34), Qt::AlignVCenter | Qt::AlignLeft, m_editorText.right(36));
        }
        if (m_clickCount > 0) {
            QPainter p(&img);
            const int clickBarW = std::min(320, 30 + m_clickCount * 24);
            p.fillRect(QRect(30, 250, clickBarW, 24), QColor(30, 140, 90));
        }
        if (m_menuOpen) {
            QPainter p(&img);
            p.fillRect(QRect(10, 24, 150, 90), QColor(245, 245, 245));
            p.setPen(Qt::black);
            p.drawRect(QRect(10, 24, 149, 89));
        }
        return img;
    }

    QImage captureRegion(const QRect &rect) override {
        const QImage full = captureWindow(0x9400);
        // Translate screen-space region relative to window top-left (40,40)
        QImage out(std::max(1, rect.width()), std::max(1, rect.height()), QImage::Format_RGB32);
        out.fill(QColor(238, 243, 249));
        QPainter p(&out);
        p.drawImage(QPoint(40 - rect.x(), 40 - rect.y()), full);
        if (m_menuOpen) {
            // Paint high-contrast menu popup inside popup rect (48,66,150,90) in screen coords
            const QRect popLocal = QRect(48 - rect.x(), 66 - rect.y(), 150, 90);
            p.fillRect(popLocal, QColor(32, 92, 170));
            p.fillRect(popLocal.adjusted(6, 6, -6, -50), QColor(250, 250, 252));
            p.fillRect(popLocal.adjusted(6, 46, -6, -8), QColor(220, 232, 245));
        }
        return out;
    }

    QImage captureScreen() override { return captureWindow(0x9400); }

    bool supportsPopupObservation() const override { return true; }

    QList<wv::PopupWindowInfo> listOverrideRedirectPopups() override {
        if (!m_menuOpen) return {};
        wv::PopupWindowInfo p;
        p.windowId = 0x9499;
        p.pid = ::getpid();
        p.transientFor = loginMode ? 0x9410 : 0x9400;
        p.windowType = QStringLiteral("popup_menu");
        p.wmClass = QStringLiteral("r4fixture.exe");
        p.title = menuPopupLabel;
        p.menuLabel = menuPopupLabel;
        p.menuItems = menuPopupItems;
        p.geometry = QRect(48, 66, 150, 90);
        return {p};
    }

    bool activateWindow(quint64) override { return !m_closed; }

    quint64 activeWindow() override {
        if (focusLostDuringStress && m_stressActive) {
            return 0xdead;
        }
        return loginMode ? 0x9410 : 0x9400;
    }

    bool closeWindow(quint64) override {
        m_closed = true;
        const QString stopFile = QDir::cleanPath(m_workDir + QStringLiteral("/../task_files/mock_exit"));
        QFile f(stopFile);
        if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) f.write("exit");
        return true;
    }

    bool pingWindow(quint64, int, int *rttMsOut) override {
        if (spy) spy->pingsSent += 1;
        if (rttMsOut) *rttMsOut = 4;
        return !m_closed;
    }

    bool sendClick(int, int, int) override {
        if (rejectFirstExploreClickThenBlank && m_exploreStageActive) {
            m_exploreClickIdx += 1;
            if (m_exploreClickIdx == 1) {
                return false; // First exploration click rejected -> BLOCKED
            }
            m_blank = true; // Second exploration click triggers blank screen -> FAIL
        }
        m_clickCount += 1;
        if (spy) spy->clicksSent += 1;
        return true;
    }

    bool sendKeySym(quint32 keysym) override {
        if (keysym == 0xff1b) { // Escape
            m_menuOpen = false;
        }
        return true;
    }

    bool sendKeyDown(quint32 keysym) override {
        m_heldKeys.append(keysym);
        if (spy) spy->hotkeysSent += 1;
        // Detect key combos on non-modifier key down
        const bool ctrlHeld = m_heldKeys.contains(0xffe3); // Control_L
        const bool altHeld = m_heldKeys.contains(0xffe9);  // Alt_L
        if (altHeld && (keysym == 'f' || keysym == 'F')) {
            m_menuOpen = true;
        } else if (keysym == 0xff1b) { // Escape
            m_menuOpen = false;
        } else if (officeMode && ctrlHeld) {
            const QString docsDir = QDir::cleanPath(m_workDir + QStringLiteral("/../task_files/docs"));
            if (keysym == 'n' || keysym == 'N') {
                m_editorText.clear();
                m_officeDocLoaded = true;
            } else if (keysym == 's' || keysym == 'S') {
                QDir().mkpath(docsDir);
                m_savedDiskText = m_editorText;
                createStoredDocx(docsDir + QStringLiteral("/wv_roundtrip.docx"), m_savedDiskText);
            } else if (keysym == 'w' || keysym == 'W') {
                m_editorText.clear();
                m_officeDocLoaded = false;
                windowTitle = QStringLiteral("WineVerity Office [closed]");
            } else if (keysym == 'o' || keysym == 'O') {
                if (!officeBrokenReopen) {
                    m_editorText = m_savedDiskText;
                    m_officeDocLoaded = true;
                    windowTitle = QStringLiteral("WineVerity Office [reopened]");
                }
            } else if (keysym == 'c' || keysym == 'C') {
                if (!m_editorText.isEmpty()) {
                    m_clipboard = m_editorText;
                }
            } else if (keysym == 'e' || keysym == 'E') {
                QDir().mkpath(docsDir);
                QFile pf(docsDir + QStringLiteral("/wv_export.pdf"));
                if (pf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                    pf.write("%PDF-1.4\n" + QByteArray(160, '0') + "\n%%EOF\n");
                }
            }
        }
        return true;
    }

    bool sendKeyUp(quint32 keysym) override {
        m_heldKeys.removeAll(keysym);
        return true;
    }

    void releaseAllKeys() override {
        m_heldKeys.clear();
    }

    bool sendText(const QString &text, quint64, const std::atomic<bool> *) override {
        if (spy) spy->textsSent += 1;
        if (officeMode) {
            m_editorText += text;
        }
        return true;
    }

    bool supportsClipboard() const override { return clipboardSupported; }

    bool setClipboardText(const QString &text) override {
        if (!clipboardSupported) return false;
        m_clipboard = text;
        return true;
    }

    QString getClipboardText() override {
        if (!clipboardSupported) return {};
        return m_clipboard;
    }

    void setStressActive(bool v) { m_stressActive = v; }
    void setExploreStageActive(bool v) { m_exploreStageActive = v; }

private:
    QString m_workDir;
    bool m_running = false;
    bool m_closed = false;
    bool m_menuOpen = false;
    bool m_blank = false;
    bool m_stressActive = false;
    bool m_exploreStageActive = false;
    bool m_officeDocLoaded = false;
    int m_exploreClickIdx = 0;
    QString m_editorText;
    QString m_savedDiskText;
    QString m_clipboard;
    int m_clickCount = 0;
    QList<quint32> m_heldKeys;
};

class R4MockProbe : public wv::IControlProbe {
public:
    bool available = true;
    R4MockDisplay **displayHookRef = nullptr;
    int probeCalls = 0;
    bool sawStressProbe = false;
    QString probeName() const override { return QStringLiteral("mock_r4_probe"); }
    bool isAvailable() const override { return available; }
    wv::ControlTreeSnapshot probe(const wv::RunSession &session, int) override {
        probeCalls += 1;
        if (displayHookRef && *displayHookRef) {
            // Distinguish Stage-2d CapabilityProbe (BASE-02) from TC-UTL-004 stress and post-stress explore
            if (session.lastExecutedCaseId == QLatin1String("TC-UTL-004")) {
                sawStressProbe = true;
                (*displayHookRef)->setStressActive(true);
                (*displayHookRef)->setExploreStageActive(false);
            } else if (sawStressProbe) {
                (*displayHookRef)->setStressActive(false);
                (*displayHookRef)->setExploreStageActive(true);
            }
        }
        wv::ControlTreeSnapshot snap;
        snap.valid = true;
        snap.probeName = QStringLiteral("mock_r4_probe");
        wv::WindowControlTree wt;
        wt.hwndHex = QStringLiteral("0x9400");
        wt.title = QStringLiteral("WineVerity R4 Fixture");
        wt.rect = QRect(40, 40, 520, 340);

        wv::ControlNode safe;
        safe.controlId = QStringLiteral("w0_c0");
        safe.role = QStringLiteral("push_button");
        safe.name = QStringLiteral("Ping Action");
        safe.className = QStringLiteral("Button");
        safe.rect = QRect(80, 120, 120, 36);
        safe.visible = true;
        safe.enabled = true;
        wt.controls.append(safe);

        wv::ControlNode destr;
        destr.controlId = QStringLiteral("w0_c1");
        destr.role = QStringLiteral("push_button");
        destr.name = QStringLiteral("Close");
        destr.className = QStringLiteral("Button");
        destr.rect = QRect(220, 120, 120, 36);
        destr.visible = true;
        destr.enabled = true;
        destr.destructive = true;
        wt.controls.append(destr);

        snap.windows.append(wt);
        return snap;
    }
};

class R4MockAiTransport : public wv::IAiTransport {
public:
    QStringList ip2Replies;
    int ip2Idx = 0;
    bool checkHealth(const wv::AiConfig &, QString *d, const std::atomic<bool> *) override {
        if (d) *d = QStringLiteral("Mock AI healthy");
        return true;
    }
    wv::AiRawResponse chatCompletion(const wv::AiConfig &, const QString &,
                                     const QString &sys, const QString &,
                                     const QByteArray &pngBytes, const std::atomic<bool> *) override {
        wv::AiRawResponse r;
        r.ok = true;
        r.httpStatus = 200;
        if (sys.contains(QLatin1String("vision capability probe")) && !pngBytes.isEmpty()) {
            QImage probeImg;
            probeImg.loadFromData(pngBytes, "PNG");
            const QString code = probeImg.text(QStringLiteral("wv_probe_code"));
            r.content = QStringLiteral("{\"digits\":\"%1\"}").arg(code);
        } else if (sys.contains(QLatin1String("IP-1"))) {
            r.content = QStringLiteral("{\"suggested_profile_id\":\"PROFILE_UTILITY_TOOL\",\"suggested_login_gate\":\"NONE\",\"candidate_cases\":[]}");
        } else if (sys.contains(QLatin1String("IP-2"))) {
            if (ip2Idx < ip2Replies.size()) {
                r.content = ip2Replies[ip2Idx++];
            } else {
                r.content = QStringLiteral("{\"done\":true}");
            }
        } else if (sys.contains(QLatin1String("IP-4"))) {
            r.content = QStringLiteral("{\"findings\":[]}");
        } else {
            r.content = QStringLiteral("{\"summary\":\"ok\",\"probable_causes\":[],\"troubleshooting_steps\":[],\"cited_evidence\":[]}");
        }
        return r;
    }
};

QHash<QString, wv::CaseResult> indexCases(const wv::RunResult &r) {
    QHash<QString, wv::CaseResult> m;
    for (const auto &c : r.cases) m.insert(c.caseId, c);
    return m;
}

} // namespace

class TestRound4Fixes : public QObject {
    Q_OBJECT

private slots:
    void testF1_ZeroLoadStressNeverPasses();
    void testF2_DynamicExplorationUniqueIdsPreserveFailure();
    void testF3_AiAssertionFaithfulAndDynamicExportRecompilesLow();
    void testF4_DocumentNotReopenedInUiFails();
    void testF5_UnknownProfileInheritanceCycleAndLoginPrecondition();
    void testT3_RuntimeTimeoutOverrideMarksNonComparable();
    void testT4_MenuWordBoundaryRejectsProfileAndRenew();
    void testT7_ArchiveValidatorRejectsDeletedDeclaredEvidence();
};

void TestRound4Fixes::testF1_ZeroLoadStressNeverPasses() {
    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString deb = buildR4MockDeb(td, QStringLiteral("wv-r4-f1"));
    QVERIFY(!deb.isEmpty());

    SpyCounters spy;
    R4MockDisplay *dispPtr = nullptr;

    wv::RunOptions opts;
    opts.inputPath = deb;
    opts.profilesDir = QStringLiteral(WV_SOURCE_DIR "/profiles");
    opts.reportBaseDir = td.filePath(QStringLiteral("reports"));
    opts.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL");
    opts.intensity = wv::Intensity::High;
    opts.aiEnabled = true;
    opts.aiConfig.enabled = true;
    opts.aiConfig.endpoint = QStringLiteral("http://mock.local/v1");
    opts.aiConfig.model = QStringLiteral("mock-vlm");
    opts.aiConfig.maxExploreDepth = 1;
    opts.steadySampleMsOverride = 300;
    opts.aiTransportFactory = []() { return std::make_shared<R4MockAiTransport>(); };
    opts.controlProbeFactory = [&dispPtr]() -> wv::IControlProbe * {
        auto *p = new R4MockProbe();
        p->displayHookRef = &dispPtr;
        return p;
    };

    wv::TestRunner runner([&](const QString &wdir) -> wv::IDisplayDriver * {
        auto *d = new R4MockDisplay(wdir, &spy);
        d->focusLostDuringStress = true; // Focus lost BEFORE first click -> 0 clicks!
        dispPtr = d;
        return d;
    });

    const wv::RunOutcome out = runner.run(opts);
    const auto cm = indexCases(out.result);
    QVERIFY(cm.contains(QStringLiteral("TC-UTL-004")));
    // F1: 0 dispatched clicks MUST NEVER pass!
    QVERIFY2(cm[QStringLiteral("TC-UTL-004")].status != wv::CaseStatus::Pass,
             qPrintable(QStringLiteral("Zero-load stress falsely passed: %1")
                            .arg(cm[QStringLiteral("TC-UTL-004")].detail)));
    QCOMPARE(wv::toString(cm[QStringLiteral("TC-UTL-004")].status), QStringLiteral("BLOCKED")); // F1: runtime block is BLOCKED (not SKIP)
    QVERIFY(cm[QStringLiteral("TC-UTL-004")].reasonCode == QLatin1String("STRESS_ZERO_LOAD")
            || cm[QStringLiteral("TC-UTL-004")].reasonCode == QLatin1String("STRESS_LOAD_INSUFFICIENT"));
}

void TestRound4Fixes::testF2_DynamicExplorationUniqueIdsPreserveFailure() {
    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString deb = buildR4MockDeb(td, QStringLiteral("wv-r4-f2"));
    QVERIFY(!deb.isEmpty());

    auto transport = std::make_shared<R4MockAiTransport>();
    transport->ip2Replies = QStringList{
        QStringLiteral("{\"done\":false,\"case_name\":\"first click\",\"action\":\"click\",\"mark_id\":1,\"severity\":\"P1\"}"),
        QStringLiteral("{\"done\":false,\"case_name\":\"second click blank\",\"action\":\"click\",\"mark_id\":1,\"severity\":\"P1\"}"),
    };

    wv::RunOptions opts;
    opts.inputPath = deb;
    opts.profilesDir = QStringLiteral(WV_SOURCE_DIR "/profiles");
    opts.reportBaseDir = td.filePath(QStringLiteral("reports"));
    opts.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL");
    opts.intensity = wv::Intensity::High;
    opts.aiEnabled = true;
    opts.aiConfig.enabled = true;
    opts.aiConfig.endpoint = QStringLiteral("http://mock.local/v1");
    opts.aiConfig.model = QStringLiteral("mock-vlm");
    opts.aiConfig.maxExploreDepth = 2;
    opts.steadySampleMsOverride = 300;
    R4MockDisplay *dispPtr = nullptr;
    opts.aiTransportFactory = [transport]() { return transport; };
    opts.controlProbeFactory = [&dispPtr]() -> wv::IControlProbe * {
        auto *p = new R4MockProbe();
        p->displayHookRef = &dispPtr;
        return p;
    };

    wv::TestRunner runner([&](const QString &wdir) -> wv::IDisplayDriver * {
        auto *d = new R4MockDisplay(wdir);
        d->rejectFirstExploreClickThenBlank = true;
        dispPtr = d;
        return d;
    });

    const wv::RunOutcome out = runner.run(opts);
    // F2 + R9: Must produce TWO distinct semantic dynamic cases (first SKIP, second FAIL with -2 suffix), and verdict MUST be FAIL!
    QList<wv::CaseResult> dynCases;
    QSet<QString> dynIds;
    for (const auto &c : out.result.cases) {
        if (c.source == wv::CaseSource::AiRuntimeExpanded) {
            dynCases.append(c);
            dynIds.insert(c.caseId);
        }
    }
    QCOMPARE(dynCases.size(), 2);
    QCOMPARE(dynIds.size(), 2);
    QVERIFY(dynCases[0].caseId.startsWith(QLatin1String("TC-AI-CLK-")));
    QCOMPARE(dynCases[1].caseId, dynCases[0].caseId + QStringLiteral("-2"));
    QCOMPARE(wv::toString(dynCases[0].status), QStringLiteral("BLOCKED"));
    QCOMPARE(wv::toString(dynCases[1].status), QStringLiteral("FAIL"));
    QCOMPARE(wv::toString(out.result.summary.verdict), QStringLiteral("FAIL"));
}

void TestRound4Fixes::testF3_AiAssertionFaithfulAndDynamicExportRecompilesLow() {
    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString deb = buildR4MockDeb(td, QStringLiteral("wv-r4-f3"));
    QVERIFY(!deb.isEmpty());

    // Part A: AI proposes assert_window_responsive -> MUST call pingWindow, NOT substitute assert_frame_not_blank
    {
        SpyCounters spy;
        auto transport = std::make_shared<R4MockAiTransport>();
        transport->ip2Replies = QStringList{
            QStringLiteral("{\"done\":false,\"case_name\":\"Verify responsiveness\",\"action\":\"assert_window_responsive\",\"severity\":\"P1\"}"),
            QStringLiteral("{\"done\":false,\"case_name\":\"Click Ping Action\",\"action\":\"click\",\"mark_id\":1,\"severity\":\"P2\"}"),
        };

        const QString exportedProfile = td.filePath(QStringLiteral("profiles_low/apps/r4/exported.json"));
        wv::RunOptions opts;
        opts.inputPath = deb;
        opts.profilesDir = QStringLiteral(WV_SOURCE_DIR "/profiles");
        opts.reportBaseDir = td.filePath(QStringLiteral("reports-high"));
        opts.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL");
        opts.intensity = wv::Intensity::High;
        opts.aiEnabled = true;
        opts.aiConfig.enabled = true;
        opts.aiConfig.endpoint = QStringLiteral("http://mock.local/v1");
        opts.aiConfig.model = QStringLiteral("mock-vlm");
        opts.aiConfig.maxExploreDepth = 2;
        opts.exportDynamicProfilePath = exportedProfile;
        opts.steadySampleMsOverride = 300;
        opts.aiTransportFactory = [transport]() { return transport; };
        opts.controlProbeFactory = []() -> wv::IControlProbe * { return new R4MockProbe(); };

        wv::TestRunner runner([&](const QString &wdir) -> wv::IDisplayDriver * {
            return new R4MockDisplay(wdir, &spy);
        });
        const wv::RunOutcome out = runner.run(opts);
        // Item #1: Standalone ping-only dynamic case TC-AI-RESP-* is honestly DISPATCHED_UNVERIFIED (zero interaction),
        // while interactive TC-AI-CLK-* PASSes -> CONDITIONAL_PASS (0 defects)!
        QCOMPARE(wv::toString(out.result.summary.verdict), QStringLiteral("CONDITIONAL_PASS"));
        QCOMPARE(out.result.summary.totalUniqueDefects, 0);

        QString respDynId, clkDynId;
        for (const auto &c : out.result.cases) {
            if (c.source == wv::CaseSource::AiRuntimeExpanded) {
                if (c.caseId.startsWith(QLatin1String("TC-AI-RESP-"))) respDynId = c.caseId;
                if (c.caseId.startsWith(QLatin1String("TC-AI-CLK-"))) clkDynId = c.caseId;
            }
        }
        QVERIFY2(!respDynId.isEmpty(), "Missing semantic responsive dynamic case");
        QVERIFY2(!clkDynId.isEmpty(), "Missing semantic click dynamic case");

        // Verify events.jsonl actually executed assert_window_responsive (NOT assert_frame_not_blank)
        QFile evf(out.reportDir + QStringLiteral("/events.jsonl"));
        QVERIFY(evf.open(QIODevice::ReadOnly));
        bool sawResponsive = false;
        for (const QByteArray &ln : evf.readAll().split('\n')) {
            if (ln.trimmed().isEmpty()) continue;
            const QJsonObject ev = QJsonDocument::fromJson(ln).object();
            if (ev.value(QLatin1String("case_id")).toString() == respDynId
                && ev.value(QLatin1String("action")).toString() == QLatin1String("assert_window_responsive")) {
                sawResponsive = true;
            }
        }
        QVERIFY2(sawResponsive, "Dynamic responsive case silently replaced assert_window_responsive instead of executing it!");

        // Part B: Reload exported profile with AI OFF and execute in LOW mode (with live probe for R9 semantic relocation)!
        QVERIFY(QFileInfo(exportedProfile).isFile());
        // Copy base profiles into profiles_low alongside exported profile
        const QString profLowDir = td.filePath(QStringLiteral("profiles_low"));
        const QDir srcProf(QStringLiteral(WV_SOURCE_DIR "/profiles"));
        for (const QFileInfo &fi : srcProf.entryInfoList({QStringLiteral("*.json")}, QDir::Files)) {
            QFile::copy(fi.absoluteFilePath(), profLowDir + QLatin1Char('/') + fi.fileName());
        }

        SpyCounters lowSpy;
        wv::RunOptions lowOpts;
        lowOpts.inputPath = deb;
        lowOpts.profilesDir = profLowDir;
        lowOpts.reportBaseDir = td.filePath(QStringLiteral("reports-low"));
        lowOpts.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL_DYNAMIC_EXPORT");
        lowOpts.intensity = wv::Intensity::Low;
        lowOpts.aiEnabled = false;
        lowOpts.steadySampleMsOverride = 300;
        lowOpts.controlProbeFactory = []() -> wv::IControlProbe * { return new R4MockProbe(); };

        wv::TestRunner lowRunner([&](const QString &wdir) -> wv::IDisplayDriver * {
            return new R4MockDisplay(wdir, &lowSpy);
        });
        const wv::RunOutcome lowOut = lowRunner.run(lowOpts);
        QVERIFY2(lowOut.result.runStatus == wv::RunStatus::Completed,
                 qPrintable(QStringLiteral("LOW replay of exported dynamic profile failed: status=%1 warnings=%2")
                                .arg(wv::toString(lowOut.result.runStatus),
                                     lowOut.result.warnings.join(QStringLiteral("; ")))));
        QCOMPARE(wv::toString(lowOut.result.summary.verdict), QStringLiteral("PASS"));
        const auto lowCm = indexCases(lowOut.result);
        QVERIFY(lowCm.contains(clkDynId));
        QCOMPARE(wv::toString(lowCm[clkDynId].status), QStringLiteral("PASS"));
        QVERIFY2(lowSpy.clicksSent >= 1, "LOW replay did not execute exported click target!");
    }
}

void TestRound4Fixes::testF4_DocumentNotReopenedInUiFails() {
    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString deb = buildR4MockDeb(td, QStringLiteral("wv-r4-f4"), QStringLiteral("Office"));
    QVERIFY(!deb.isEmpty());

    // Counter-example: save OK on disk, Ctrl+W clears editor, Ctrl+O deliberately does NOT reopen!
    wv::RunOptions opts;
    opts.inputPath = deb;
    opts.profilesDir = QStringLiteral(WV_SOURCE_DIR "/profiles");
    opts.reportBaseDir = td.filePath(QStringLiteral("reports-noopen"));
    opts.explicitProfileId = QStringLiteral("PROFILE_OFFICE");
    opts.intensity = wv::Intensity::Low;
    opts.aiEnabled = false;
    opts.steadySampleMsOverride = 300;

    wv::TestRunner runner([](const QString &wdir) -> wv::IDisplayDriver * {
        auto *d = new R4MockDisplay(wdir);
        d->officeMode = true;
        d->officeBrokenReopen = true; // Ctrl+O no-op!
        return d;
    });
    const wv::RunOutcome out = runner.run(opts);
    const auto cm = indexCases(out.result);
    QVERIFY(cm.contains(QStringLiteral("TC-OFF-001")));
    QVERIFY2(cm[QStringLiteral("TC-OFF-001")].status == wv::CaseStatus::Fail,
             qPrintable(QStringLiteral("Broken reopen falsely passed! status=%1 detail=%2")
                            .arg(wv::toString(cm[QStringLiteral("TC-OFF-001")].status),
                                 cm[QStringLiteral("TC-OFF-001")].detail)));
    QCOMPARE(wv::toString(out.result.summary.verdict), QStringLiteral("FAIL"));

    // Positive control: genuine close + reopen + UI readback passes!
    wv::RunOptions okOpts = opts;
    okOpts.reportBaseDir = td.filePath(QStringLiteral("reports-ok"));
    wv::TestRunner okRunner([](const QString &wdir) -> wv::IDisplayDriver * {
        auto *d = new R4MockDisplay(wdir);
        d->officeMode = true;
        d->officeBrokenReopen = false;
        return d;
    });
    const wv::RunOutcome okOut = okRunner.run(okOpts);
    const auto okCm = indexCases(okOut.result);
    QCOMPARE(wv::toString(okCm[QStringLiteral("TC-OFF-001")].status), QStringLiteral("PASS"));
    QCOMPARE(wv::toString(okCm[QStringLiteral("TC-OFF-004")].status), QStringLiteral("BLOCKED"));
    QCOMPARE(wv::toString(okOut.result.summary.verdict), QStringLiteral("CONDITIONAL_PASS"));
    QCOMPARE(okOut.result.summary.totalUniqueDefects, 0);
}

void TestRound4Fixes::testF5_UnknownProfileInheritanceCycleAndLoginPrecondition() {
    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString profBase = QStringLiteral(WV_SOURCE_DIR "/profiles");

    // 5a. Explicit typo profile PROFILE_OFFCIE MUST be rejected (never silently run 6/6 L0!)
    {
        wv::CandidateEntry e;
        e.entryId = QStringLiteral("tool");
        e.displayName = QStringLiteral("Tool");
        wv::TestPlan plan;
        QList<wv::ValidationError> errs;
        QString rc, msg;
        const bool ok = wv::PlanCompiler::compile(
            e, profBase, QStringLiteral("PROFILE_OFFCIE"), wv::Intensity::Low, false, QStringLiteral("skip"),
            &plan, &errs, &rc, &msg);
        QVERIFY2(!ok, "Typo profile PROFILE_OFFCIE must NOT compile!");
        QCOMPARE(rc, QStringLiteral("UNKNOWN_PROFILE"));
    }

    // 5b. Missing parent profile and inheritance cycle MUST be rejected
    {
        const QString pdir = td.filePath(QStringLiteral("bad_profiles"));
        QDir().mkpath(pdir + QStringLiteral("/apps/bad"));
        const QDir srcProf(profBase);
        for (const QFileInfo &fi : srcProf.entryInfoList({QStringLiteral("*.json")}, QDir::Files)) {
            QFile::copy(fi.absoluteFilePath(), pdir + QLatin1Char('/') + fi.fileName());
        }
        // Missing parent
        {
            QFile f(pdir + QStringLiteral("/apps/bad/orphan.json"));
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("{\"schema_version\":\"0.2\",\"profile_id\":\"APP_ORPHAN\",\"extends\":\"NO_SUCH_PARENT\",\"display_name\":\"Orphan\",\"cases\":[]}");
        }
        // Cycle A -> B -> A
        {
            QFile fa(pdir + QStringLiteral("/apps/bad/cyc_a.json"));
            QVERIFY(fa.open(QIODevice::WriteOnly));
            fa.write("{\"schema_version\":\"0.2\",\"profile_id\":\"APP_CYC_A\",\"extends\":\"APP_CYC_B\",\"display_name\":\"A\",\"cases\":[]}");
            QFile fb(pdir + QStringLiteral("/apps/bad/cyc_b.json"));
            QVERIFY(fb.open(QIODevice::WriteOnly));
            fb.write("{\"schema_version\":\"0.2\",\"profile_id\":\"APP_CYC_B\",\"extends\":\"APP_CYC_A\",\"display_name\":\"B\",\"cases\":[]}");
        }

        wv::CandidateEntry e;
        e.entryId = QStringLiteral("bad");
        wv::TestPlan plan;
        QList<wv::ValidationError> errs;
        QString rc, msg;
        QVERIFY(!wv::PlanCompiler::compile(e, pdir, QStringLiteral("APP_ORPHAN"),
                                           wv::Intensity::Low, false, QStringLiteral("skip"),
                                           &plan, &errs, &rc, &msg));
        QCOMPARE(rc, QStringLiteral("MISSING_PARENT_PROFILE"));

        QVERIFY(!wv::PlanCompiler::compile(e, pdir, QStringLiteral("APP_CYC_A"),
                                           wv::Intensity::Low, false, QStringLiteral("skip"),
                                           &plan, &errs, &rc, &msg));
        QCOMPARE(rc, QStringLiteral("PROFILE_INHERITANCE_CYCLE"));
    }

    // 5c. Sign-in dialog detected + login_strategy=skip on PROFILE_OFFICE -> 0 business inputs, 0 defects, LOGIN_REQUIRED
    {
        const QString deb = buildR4MockDeb(td, QStringLiteral("wv-r4-f5"), QStringLiteral("Office"));
        QVERIFY(!deb.isEmpty());
        SpyCounters spy;

        wv::RunOptions opts;
        opts.inputPath = deb;
        opts.profilesDir = profBase;
        opts.reportBaseDir = td.filePath(QStringLiteral("reports-signin"));
        opts.explicitProfileId = QStringLiteral("PROFILE_OFFICE");
        opts.intensity = wv::Intensity::Low;
        opts.aiEnabled = false;
        opts.loginStrategy = QStringLiteral("skip");
        opts.steadySampleMsOverride = 300;

        wv::TestRunner runner([&](const QString &wdir) -> wv::IDisplayDriver * {
            auto *d = new R4MockDisplay(wdir, &spy);
            d->loginMode = true;
            return d;
        });
        const wv::RunOutcome out = runner.run(opts);
        const auto cm = indexCases(out.result);
        QCOMPARE(wv::toString(cm[QStringLiteral("TC-OFF-001")].status), QStringLiteral("BLOCKED"));
        QCOMPARE(cm[QStringLiteral("TC-OFF-001")].reasonCode, QStringLiteral("LOGIN_REQUIRED"));
        QCOMPARE(wv::toString(cm[QStringLiteral("TC-OFF-002")].status), QStringLiteral("BLOCKED"));
        QCOMPARE(out.result.summary.totalUniqueDefects, 0);
        QCOMPARE(wv::toString(out.result.summary.verdict), QStringLiteral("INCOMPLETE"));
        QCOMPARE(spy.hotkeysSent, 0);
        QCOMPARE(spy.textsSent, 0);
    }
}

void TestRound4Fixes::testT3_RuntimeTimeoutOverrideMarksNonComparable() {
    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString deb = buildR4MockDeb(td, QStringLiteral("wv-r4-t3"));
    QVERIFY(!deb.isEmpty());

    wv::RunOptions optsA;
    optsA.inputPath = deb;
    optsA.profilesDir = QStringLiteral(WV_SOURCE_DIR "/profiles");
    optsA.reportBaseDir = td.filePath(QStringLiteral("repA"));
    optsA.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL");
    optsA.readyTimeoutMsOverride = 15000;
    optsA.steadySampleMsOverride = 300;

    wv::TestRunner runnerA([](const QString &wdir) -> wv::IDisplayDriver * {
        return new R4MockDisplay(wdir);
    });
    const wv::RunOutcome outA = runnerA.run(optsA);
    QCOMPARE(wv::toString(outA.result.summary.verdict), QStringLiteral("PASS"));

    wv::RunOptions optsB = optsA;
    optsB.reportBaseDir = td.filePath(QStringLiteral("repB"));
    optsB.readyTimeoutMsOverride = 150;
    wv::TestRunner runnerB([](const QString &wdir) -> wv::IDisplayDriver * {
        auto *d = new R4MockDisplay(wdir);
        d->neverMapWindow = true; // Fails READY_TIMEOUT under 150ms
        return d;
    });
    const wv::RunOutcome outB = runnerB.run(optsB);
    QCOMPARE(wv::toString(outB.result.summary.verdict), QStringLiteral("FAIL"));

    wv::ComparisonReport cmp;
    QString err;
    QVERIFY2(wv::ParityComparator::compareRuns(outA.reportDir, outB.reportDir,
                                               td.filePath(QStringLiteral("cmp")), &cmp, &err),
             qPrintable(err));
    bool foundBase02 = false;
    for (const auto &c : cmp.cases) {
        if (c.caseId == QLatin1String("BASE-02")) {
            foundBase02 = true;
            QVERIFY2(!c.ruleComparable, "BASE-02 with different --ready-timeout-ms (15000 vs 150) must be NON_COMPARABLE!");
            QCOMPARE(c.classification, QStringLiteral("NON_COMPARABLE"));
            QVERIFY(!c.ruleDiffs.isEmpty());
        }
    }
    QVERIFY(foundBase02);
    QVERIFY2(cmp.firstDivergenceCaseId != QLatin1String("BASE-02"),
             "NON_COMPARABLE BASE-02 must NOT be blamed as first_divergence_case_id!");
}

void TestRound4Fixes::testT4_MenuWordBoundaryRejectsProfileAndRenew() {
    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString deb = buildR4MockDeb(td, QStringLiteral("wv-r4-t4"));
    QVERIFY(!deb.isEmpty());

    wv::RunOptions opts;
    opts.inputPath = deb;
    opts.profilesDir = QStringLiteral(WV_SOURCE_DIR "/profiles");
    opts.reportBaseDir = td.filePath(QStringLiteral("reports"));
    opts.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL");
    opts.steadySampleMsOverride = 300;

    wv::TestRunner runner([](const QString &wdir) -> wv::IDisplayDriver * {
        auto *d = new R4MockDisplay(wdir);
        // Substring traps: Pro[file] and Re[new] membership
        d->menuPopupLabel = QStringLiteral("Profile");
        d->menuPopupItems = QStringList{QStringLiteral("Renew membership"), QStringLiteral("Settings")};
        return d;
    });
    const wv::RunOutcome out = runner.run(opts);
    const auto cm = indexCases(out.result);
    QVERIFY(cm.contains(QStringLiteral("TC-UTL-002")));
    QCOMPARE(wv::toString(cm[QStringLiteral("TC-UTL-002")].status), QStringLiteral("FAIL"));
    QCOMPARE(cm[QStringLiteral("TC-UTL-002")].reasonCode, QStringLiteral("WRONG_MENU_OPENED"));
}

void TestRound4Fixes::testT7_ArchiveValidatorRejectsDeletedDeclaredEvidence() {
    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString deb = buildR4MockDeb(td, QStringLiteral("wv-r4-t7"));
    QVERIFY(!deb.isEmpty());

    wv::RunOptions opts;
    opts.inputPath = deb;
    opts.profilesDir = QStringLiteral(WV_SOURCE_DIR "/profiles");
    opts.reportBaseDir = td.filePath(QStringLiteral("reports"));
    opts.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL");
    opts.steadySampleMsOverride = 300;

    wv::TestRunner runner([](const QString &wdir) -> wv::IDisplayDriver * {
        return new R4MockDisplay(wdir);
    });
    const wv::RunOutcome out = runner.run(opts);
    QVERIFY(out.published);
    QVERIFY(wv::ReportWriter::verifyArchivedReplay(out.reportDir).ok);

    // Delete events.jsonl, telemetry.csv, and all screenshots from archive
    QFile::remove(out.reportDir + QStringLiteral("/events.jsonl"));
    QFile::remove(out.reportDir + QStringLiteral("/assets/telemetry.csv"));
    QDir shotDir(out.reportDir + QStringLiteral("/assets/screenshots"));
    for (const QFileInfo &fi : shotDir.entryInfoList(QDir::Files)) {
        QFile::remove(fi.absoluteFilePath());
    }

    const auto val = wv::ArchiveValidator::validateReportDir(out.reportDir, wv::ArchivePolicy::StrictPublished);
    QVERIFY2(!val.ok, "Archive with deleted events/telemetry/screenshots must NOT validate as OK!");
    QVERIFY2(val.reportReadable, "Core report files remain intact so reportReadable should be true");
    QVERIFY2(!val.evidenceComplete, "Deleted evidence files must set evidenceComplete=false");
    QVERIFY2(!val.comparable, "Missing declared evidence must set comparable=false");
    QCOMPARE(val.reasonCode, QStringLiteral("ARCHIVE_EVIDENCE_MISSING"));
    QVERIFY(val.missingEvidenceFiles.size() >= 3);

    const auto replay = wv::ReportWriter::verifyArchivedReplay(out.reportDir);
    QVERIFY2(!replay.ok, "verifyArchivedReplay with deleted events/telemetry/screenshots must NOT return OK!");
    QCOMPARE(replay.reasonCode, QStringLiteral("ARCHIVE_EVIDENCE_MISSING"));
}

QTEST_MAIN(TestRound4Fixes)
#include "test_round4_f1_f5_t3_t4_t7.moc"
