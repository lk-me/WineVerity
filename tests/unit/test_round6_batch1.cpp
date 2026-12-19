#include "display/display_driver.h"
#include "engine/test_runner.h"
#include "parity/parity_comparator.h"
#include "probe/control_probe.h"
#include "regression/regression_pack.h"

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

QImage makeFrame(const QColor &accent = QColor(42, 110, 187)) {
    QImage img(520, 340, QImage::Format_RGB32);
    img.fill(QColor(238, 242, 248));
    QPainter p(&img);
    p.fillRect(QRect(20, 20, 480, 40), accent);
    p.fillRect(QRect(40, 100, 120, 36), QColor(34, 139, 34));
    p.fillRect(QRect(200, 100, 120, 36), QColor(34, 100, 180));
    return img;
}

bool writeDocx(const QString &path, const QString &text) {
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

QString buildMockDeb(QTemporaryDir &td, const QString &pkgName,
                     const QString &version = QStringLiteral("1.0.0"),
                     const QString &category = QStringLiteral("Utility")) {
    const QString stage = td.filePath(QStringLiteral("stage-") + pkgName + QLatin1Char('-') + version);
    const QString appRoot = stage + QStringLiteral("/opt/exeharbor-apps/") + pkgName;
    QDir().mkpath(stage + QStringLiteral("/DEBIAN"));
    QDir().mkpath(stage + QStringLiteral("/usr/share/applications"));
    QDir().mkpath(appRoot + QStringLiteral("/bin"));

    QFile ctrl(stage + QStringLiteral("/DEBIAN/control"));
    if (!ctrl.open(QIODevice::WriteOnly)) return {};
    ctrl.write(QStringLiteral(
                   "Package: %1\nVersion: %2\nArchitecture: amd64\n"
                   "Maintainer: QA <qa@wv.local>\nDescription: Round 6 batch 1 fixture\n")
                   .arg(pkgName, version).toUtf8());
    ctrl.close();

    const QString binPath = appRoot + QStringLiteral("/bin/") + pkgName;
    QFile bin(binPath);
    if (!bin.open(QIODevice::WriteOnly)) return {};
    bin.write(QStringLiteral(
                  "#!/bin/sh\n"
                  "PKG=\"%1\"\n"
                  "CKEY=\"r6b1\"\n"
                  "APP_ROOT=\"/opt/exeharbor-apps/%1\"\n"
                  "TEMPLATE=\"/opt/exeharbor-apps/%1/template\"\n"
                  "exec python3 -c 'import os, signal, time, sys\n"
                  "stop = os.path.join(os.environ.get(\"WV_TASK_FILES_DIR\", \"/tmp\"), \"mock_exit\")\n"
                  "signal.signal(signal.SIGTERM, lambda s, f: sys.exit(0))\n"
                  "for _ in range(1200):\n"
                  "    if os.path.exists(stop): sys.exit(0)\n"
                  "    time.sleep(0.05)\n"
                  "'\n").arg(pkgName).toUtf8());
    bin.close();
    QFile::setPermissions(binPath, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner
                                       | QFileDevice::ReadGroup | QFileDevice::ExeGroup
                                       | QFileDevice::ReadOther | QFileDevice::ExeOther);

    QFile desk(stage + QStringLiteral("/usr/share/applications/") + pkgName + QStringLiteral(".desktop"));
    if (!desk.open(QIODevice::WriteOnly)) return {};
    desk.write(QStringLiteral(
                   "[Desktop Entry]\nType=Application\nName=%1\nExec=%2\nCategories=%3;\n")
                   .arg(pkgName, QStringLiteral("/opt/exeharbor-apps/") + pkgName + QStringLiteral("/bin/") + pkgName, category)
                   .toUtf8());
    desk.close();

    const QString debPath = td.filePath(pkgName + QLatin1Char('_') + version + QStringLiteral("_amd64.deb"));
    QProcess p;
    p.start(QStringLiteral("dpkg-deb"), {QStringLiteral("--build"), stage, debPath});
    if (!p.waitForStarted(3000) || !p.waitForFinished(15000) || p.exitCode() != 0) return {};
    return debPath;
}

class R6b1MockDisplay : public wv::IDisplayDriver {
public:
    QString windowTitle = QStringLiteral("R6b1 App");
    QString menuLabel = QStringLiteral("File");
    QStringList menuItems = QStringList{QStringLiteral("Status"), QStringLiteral("Exit")};
    bool officeMode = false;
    bool officeNoClose = false;
    bool officeNoReopen = false;
    bool officeDropFirstCopy = false;
    QList<QPoint> *clicksOut = nullptr;

    explicit R6b1MockDisplay(QString workDir, QList<QPoint> *clicks = nullptr)
        : clicksOut(clicks), m_workDir(std::move(workDir)) {}

    QString driverName() const override { return QStringLiteral("mock_r6b1"); }
    QStringList capabilities() const override {
        return {QStringLiteral("display_capture"), QStringLiteral("window_match"),
                QStringLiteral("window_control"), QStringLiteral("window_ping"),
                QStringLiteral("keyboard"), QStringLiteral("pointer"), QStringLiteral("visual_match")};
    }
    QString displayName() const override { return QStringLiteral(":97"); }
    QString xauthFile() const override { return {}; }
    bool start(int, int, QString *) override { m_running = true; return true; }
    void stop() override { m_running = false; }
    bool isRunning() const override { return m_running; }

    QList<wv::WindowInfo> listWindows() override {
        if (!m_running || m_closed) return {};
        wv::WindowInfo w;
        w.windowId = 0x9700;
        w.pid = ::getpid();
        w.title = windowTitle;
        w.wmClass = QStringLiteral("r6b1.exe");
        w.geometry = QRect(40, 40, 520, 340);
        w.supportsPing = true;
        w.supportsDelete = true;
        return {w};
    }

    QImage captureWindow(quint64) override {
        QImage img = makeFrame();
        if (officeMode && !m_editorText.isEmpty()) {
            QPainter p(&img);
            // Draw editor content bar; if selected via Ctrl+A, paint a blue selection highlight (~1.5% pixels)
            p.fillRect(QRect(40, 170, 220, 16), m_selected ? QColor(51, 153, 255) : QColor(30, 30, 30));
        }
        return img;
    }
    QImage captureScreen() override { return captureWindow(0x9700); }
    QImage captureRegion(const QRect &rect) override {
        QImage out(std::max(1, rect.width()), std::max(1, rect.height()), QImage::Format_RGB32);
        out.fill(QColor(238, 242, 248));
        QPainter p(&out);
        p.drawImage(QPoint(40 - rect.x(), 40 - rect.y()), captureWindow(0x9700));
        if (m_menuOpen) {
            const QRect pop = QRect(48 - rect.x(), 66 - rect.y(), 150, 90);
            p.fillRect(pop, QColor(32, 92, 170));
            p.fillRect(pop.adjusted(6, 6, -6, -45), QColor(248, 248, 250));
        }
        return out;
    }

    bool supportsPopupObservation() const override { return true; }
    QList<wv::PopupWindowInfo> listOverrideRedirectPopups() override {
        if (!m_menuOpen) return {};
        wv::PopupWindowInfo p;
        p.windowId = 0x9799;
        p.pid = ::getpid();
        p.transientFor = 0x9700;
        p.windowType = QStringLiteral("popup_menu");
        p.wmClass = QStringLiteral("r6b1.exe");
        p.title = menuLabel;
        p.menuLabel = menuLabel;
        p.menuItems = menuItems;
        p.geometry = QRect(48, 66, 150, 90);
        return {p};
    }

    bool activateWindow(quint64) override { return !m_closed; }
    quint64 activeWindow() override { return m_closed ? 0 : 0x9700; }
    bool closeWindow(quint64) override {
        m_closed = true;
        const QString stopFile = QDir::cleanPath(m_workDir + QStringLiteral("/../task_files/mock_exit"));
        QFile f(stopFile);
        if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) f.write("exit");
        return true;
    }
    bool pingWindow(quint64, int, int *rttMsOut) override {
        if (rttMsOut) *rttMsOut = 3;
        return !m_closed;
    }
    bool sendClick(int x, int y, int) override {
        if (clicksOut) clicksOut->append(QPoint(x, y));
        return true;
    }
    bool sendKeySym(quint32 ks) override {
        if (ks == 0xff1b) m_menuOpen = false;
        return true;
    }
    bool sendKeyDown(quint32 ks) override {
        m_held.append(ks);
        const bool ctrl = m_held.contains(0xffe3);
        const bool alt = m_held.contains(0xffe9);
        if (alt && (ks == 'f' || ks == 'F')) {
            m_menuOpen = true;
        } else if (ks == 0xff1b) {
            m_menuOpen = false;
        } else if (officeMode && ctrl) {
            const QString docsDir = QDir::cleanPath(m_workDir + QStringLiteral("/../task_files/docs"));
            if (ks == 'n' || ks == 'N') {
                m_editorText.clear();
                m_selected = false;
                windowTitle = QStringLiteral("WineVerity Office Fixture [new]");
            } else if (ks == 's' || ks == 'S') {
                QDir().mkpath(docsDir);
                m_savedDiskText = m_editorText;
                writeDocx(docsDir + QStringLiteral("/wv_roundtrip.docx"), m_savedDiskText);
                windowTitle = QStringLiteral("WineVerity Office Fixture [saved: wv_roundtrip.docx]");
            } else if (ks == 'w' || ks == 'W') {
                if (!officeNoClose) {
                    m_editorText.clear();
                    m_selected = false;
                    windowTitle = QStringLiteral("WineVerity Office Fixture [closed]");
                }
            } else if (ks == 'o' || ks == 'O') {
                if (!officeNoReopen) {
                    m_editorText = m_savedDiskText;
                    m_selected = false;
                    windowTitle = QStringLiteral("WineVerity Office Fixture [reopened: wv_roundtrip.docx]");
                }
            } else if (ks == 'a' || ks == 'A') {
                if (!m_editorText.isEmpty()) m_selected = true;
            } else if (ks == 'c' || ks == 'C') {
                m_copyCalls += 1;
                if (officeDropFirstCopy && m_copyCalls == 1) {
                    // Simulate dropped/ignored first Ctrl+C (leaves clipboard sentinel unchanged!)
                    return true;
                }
                if (!m_editorText.isEmpty()) {
                    m_clipboard = m_editorText;
                }
            } else if (ks == 'e' || ks == 'E') {
                QDir().mkpath(docsDir);
                QFile pf(docsDir + QStringLiteral("/wv_export.pdf"));
                if (pf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                    pf.write("%PDF-1.4\n" + QByteArray(140, '0') + "\n%%EOF\n");
                }
            }
        }
        return true;
    }
    bool sendKeyUp(quint32 ks) override { m_held.removeAll(ks); return true; }
    void releaseAllKeys() override { m_held.clear(); }
    bool sendText(const QString &text, quint64, const std::atomic<bool> *) override {
        if (officeMode) { m_editorText += text; m_selected = false; }
        return true;
    }
    bool supportsClipboard() const override { return true; }
    bool setClipboardText(const QString &t) override { m_clipboard = t; return true; }
    QString getClipboardText() override { return m_clipboard; }

private:
    QString m_workDir;
    bool m_running = false;
    bool m_closed = false;
    bool m_menuOpen = false;
    bool m_selected = false;
    int m_copyCalls = 0;
    QString m_editorText;
    QString m_savedDiskText;
    QString m_clipboard;
    QList<quint32> m_held;
};

class R6b1DualProbe : public wv::IControlProbe {
public:
    QRect btn1Rect{80, 120, 120, 36};
    QRect btn2Rect{220, 120, 120, 36};
    QString probeName() const override { return QStringLiteral("mock_r6b1_probe"); }
    bool isAvailable() const override { return true; }
    wv::ControlTreeSnapshot probe(const wv::RunSession &, int) override {
        wv::ControlTreeSnapshot snap;
        snap.valid = true;
        snap.probeName = probeName();
        wv::WindowControlTree wt;
        wt.hwndHex = QStringLiteral("0x9700");
        wt.title = QStringLiteral("R6b1 App");
        wt.rect = QRect(40, 40, 520, 340);

        wv::ControlNode b1;
        b1.controlId = QStringLiteral("c1");
        b1.role = QStringLiteral("push_button");
        b1.name = QStringLiteral("Ping Action");
        b1.className = QStringLiteral("Button");
        b1.rect = btn1Rect;
        b1.visible = true;
        b1.enabled = true;
        wt.controls.append(b1);

        wv::ControlNode b2;
        b2.controlId = QStringLiteral("c2");
        b2.role = QStringLiteral("push_button");
        b2.name = QStringLiteral("Second Action");
        b2.className = QStringLiteral("Button");
        b2.rect = btn2Rect;
        b2.visible = true;
        b2.enabled = true;
        wt.controls.append(b2);

        snap.windows.append(wt);
        return snap;
    }
};

class R6b1MockAi : public wv::IAiTransport {
public:
    bool checkHealth(const wv::AiConfig &, QString *d, const std::atomic<bool> *) override {
        if (d) *d = QStringLiteral("ok");
        return true;
    }
    wv::AiRawResponse chatCompletion(const wv::AiConfig &, const QString &,
                                     const QString &sys, const QString &,
                                     const QByteArray &, const std::atomic<bool> *) override {
        wv::AiRawResponse r;
        r.ok = true;
        r.httpStatus = 200;
        if (sys.contains(QLatin1String("IP-1"))) {
            r.content = QStringLiteral("{\"suggested_profile_id\":\"PROFILE_UTILITY_TOOL\",\"suggested_login_gate\":\"NONE\",\"candidate_cases\":[]}");
        } else if (sys.contains(QLatin1String("IP-2"))) {
            r.content = QStringLiteral("{\"done\":true}");
        } else {
            r.content = QStringLiteral("{\"findings\":[]}");
        }
        return r;
    }
};

void copyProfiles(const QString &dstDir) {
    QDir().mkpath(dstDir);
    const QDir src(QStringLiteral(WV_SOURCE_DIR "/profiles"));
    for (const QFileInfo &fi : src.entryInfoList({QStringLiteral("*.json")}, QDir::Files)) {
        QFile::copy(fi.absoluteFilePath(), dstDir + QLatin1Char('/') + fi.fileName());
    }
}

void copyDirRecursive(const QString &src, const QString &dst) {
    QDir().mkpath(dst);
    const QDir s(src);
    for (const QFileInfo &fi : s.entryInfoList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot)) {
        const QString sp = fi.absoluteFilePath();
        const QString dp = dst + QLatin1Char('/') + fi.fileName();
        if (fi.isDir()) copyDirRecursive(sp, dp);
        else QFile::copy(sp, dp);
    }
}

} // namespace

class TestRound6Batch1 : public QObject {
    Q_OBJECT
private slots:
    void testR1_ApprovalCrossValidatesRecipeBudgetTargetsAndIndex();
    void testR2_CommonFailBlocksGateAndPreservesFilterParams();
    void testR4_DroppedFirstCopyStaleBufferMustNotPass();
    void testR5_MissingIdentityDigestBuildAndUnderBudgetTargets();
};

void TestRound6Batch1::testR1_ApprovalCrossValidatesRecipeBudgetTargetsAndIndex() {
    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString deb = buildMockDeb(td, QStringLiteral("wv-r6-r1"));
    QVERIFY(!deb.isEmpty());

    // Run 1: healthy 36-click dual-button HIGH run
    wv::RunOptions opts;
    opts.inputPath = deb;
    opts.profilesDir = QStringLiteral(WV_SOURCE_DIR "/profiles");
    opts.reportBaseDir = td.filePath(QStringLiteral("rep-good"));
    opts.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL");
    opts.intensity = wv::Intensity::High;
    opts.aiEnabled = true;
    opts.aiConfig.enabled = true;
    opts.aiConfig.endpoint = QStringLiteral("http://mock.local/v1");
    opts.aiConfig.model = QStringLiteral("mock-vlm");
    opts.aiConfig.maxExploreDepth = 1;
    opts.steadySampleMsOverride = 300;
    opts.aiTransportFactory = []() { return std::make_shared<R6b1MockAi>(); };
    opts.controlProbeFactory = []() -> wv::IControlProbe * { return new R6b1DualProbe(); };

    wv::TestRunner runner([](const QString &wd) -> wv::IDisplayDriver * { return new R6b1MockDisplay(wd); });
    const wv::RunOutcome goodOut = runner.run(opts);
    QCOMPARE(wv::toString(goodOut.result.summary.verdict), QStringLiteral("PASS"));

    // Run 2: second healthy run (different run_id) to swap recipes from
    wv::RunOptions opts2 = opts;
    opts2.reportBaseDir = td.filePath(QStringLiteral("rep-other"));
    const wv::RunOutcome otherOut = runner.run(opts2);
    QCOMPARE(wv::toString(otherOut.result.summary.verdict), QStringLiteral("PASS"));

    // Baseline clean repo with Run 1 archived (not yet approved)
    auto setupFreshRepo = [&](const QString &name, QString *archDirOut) -> QString {
        const QString repo = td.filePath(name);
        wv::RegressionArchiveInfo ai;
        QString err;
        const bool ok = wv::RegressionPack::archiveRun(goodOut.reportDir, repo, {}, &ai, &err);
        if (!ok) {
            qWarning("archiveRun failed: %s", qPrintable(err));
            return {};
        }
        *archDirOut = ai.archivedRunDir;
        return repo;
    };

    // Positive control: untouched valid run approves cleanly!
    {
        QString archDir;
        const QString repo = setupFreshRepo(QStringLiteral("repo-clean"), &archDir);
        QVERIFY(!repo.isEmpty());
        QString err;
        QVERIFY2(wv::RegressionPack::approveBaseline(repo, archDir, QStringLiteral("clean"), &err), qPrintable(err));
    }

    // 1a. Swapped stress_recipe.json from a DIFFERENT run -> MUST reject!
    {
        QString archDir;
        const QString repo = setupFreshRepo(QStringLiteral("repo-swap"), &archDir);
        const QString dstRec = archDir + QStringLiteral("/replay_bundle/stress_recipe.json");
        QFile::setPermissions(dstRec, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        QVERIFY(QFile::remove(dstRec));
        QVERIFY(QFile::copy(otherOut.reportDir + QStringLiteral("/replay_bundle/stress_recipe.json"), dstRec));
        QString err;
        QVERIFY2(!wv::RegressionPack::approveBaseline(repo, archDir, QStringLiteral("swap"), &err),
                 "R1 BUG: Swapped recipe from another run was approved!");
    }

    // 1b. Lowered self-reported min_required_count & dispatched_count in stress_result.json (2 vs plan 36/18) -> MUST reject!
    {
        QString archDir;
        const QString repo = setupFreshRepo(QStringLiteral("repo-lowthresh"), &archDir);
        const QString srPath = archDir + QStringLiteral("/replay_bundle/stress_result.json");
        QFile f(srPath);
        QVERIFY(f.open(QIODevice::ReadOnly));
        QJsonObject srObj = QJsonDocument::fromJson(f.readAll()).object();
        f.close();
        QJsonArray steps = srObj.value(QLatin1String("steps")).toArray();
        QJsonObject s0 = steps[0].toObject();
        s0.insert(QStringLiteral("min_required_count"), 2);
        s0.insert(QStringLiteral("dispatched_count"), 2);
        QJsonArray pts = s0.value(QLatin1String("per_target_counts")).toArray();
        for (int i = 0; i < pts.size(); ++i) {
            QJsonObject t = pts[i].toObject();
            t.insert(QStringLiteral("min_required_count"), 1);
            t.insert(QStringLiteral("dispatched_count"), 1);
            pts[i] = t;
        }
        s0.insert(QStringLiteral("per_target_counts"), pts);
        steps[0] = s0;
        srObj.insert(QStringLiteral("steps"), steps);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(QJsonDocument(srObj).toJson());
        f.close();

        QString err;
        QVERIFY2(!wv::RegressionPack::approveBaseline(repo, archDir, QStringLiteral("low"), &err),
                 "R1 BUG: Self-lowered min_required_count=2 in stress_result.json was approved against plan 36/18!");
    }

    // 1c. Omitted per_target_counts in stress_result.json -> MUST reject!
    {
        QString archDir;
        const QString repo = setupFreshRepo(QStringLiteral("repo-notargets"), &archDir);
        const QString srPath = archDir + QStringLiteral("/replay_bundle/stress_result.json");
        QFile f(srPath);
        QVERIFY(f.open(QIODevice::ReadOnly));
        QJsonObject srObj = QJsonDocument::fromJson(f.readAll()).object();
        f.close();
        QJsonArray steps = srObj.value(QLatin1String("steps")).toArray();
        QJsonObject s0 = steps[0].toObject();
        s0.remove(QStringLiteral("per_target_counts"));
        steps[0] = s0;
        srObj.insert(QStringLiteral("steps"), steps);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(QJsonDocument(srObj).toJson());
        f.close();

        QString err;
        QVERIFY2(!wv::RegressionPack::approveBaseline(repo, archDir, QStringLiteral("notargets"), &err),
                 "R1 BUG: stress_result.json with omitted per_target_counts was approved!");
    }

    // 1d. Tampered semantic_targets in stress_recipe.json without digest recalculation -> MUST reject!
    {
        QString archDir;
        const QString repo = setupFreshRepo(QStringLiteral("repo-tamper"), &archDir);
        const QString recPath = archDir + QStringLiteral("/replay_bundle/stress_recipe.json");
        QFile f(recPath);
        QVERIFY(f.open(QIODevice::ReadOnly));
        QByteArray raw = f.readAll();
        f.close();
        raw.replace("Ping Action", "Different Button");
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(raw);
        f.close();

        QString err;
        QVERIFY2(!wv::RegressionPack::approveBaseline(repo, archDir, QStringLiteral("tamper"), &err),
                 "R1 BUG: Tampered recipe target without valid digest was approved!");
    }

    // 1e. Truncated regression_index.json -> MUST reject AND leave approved_baseline.json absent!
    {
        QString archDir;
        const QString repo = setupFreshRepo(QStringLiteral("repo-badidx"), &archDir);
        const QString idxPath = repo + QStringLiteral("/regression_index.json");
        QFile f(idxPath);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write("{\"runs\":[");
        f.close();

        QString err;
        QVERIFY2(!wv::RegressionPack::approveBaseline(repo, archDir, QStringLiteral("badidx"), &err),
                 "R1 BUG: Approval succeeded with truncated regression_index.json!");
        const QString ptrPath = QFileInfo(archDir).absolutePath() + QStringLiteral("/approved_baseline.json");
        QVERIFY2(!QFileInfo::exists(ptrPath), "R1 BUG: approved_baseline.json written despite corrupt index!");
    }
}

void TestRound6Batch1::testR2_CommonFailBlocksGateAndPreservesFilterParams() {
    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString deb = buildMockDeb(td, QStringLiteral("wv-r6-r2"));
    QVERIFY(!deb.isEmpty());

    // Part A: Two runs BOTH failing TC-UTL-002 (wrong menu) while passing BASE-02
    wv::RunOptions failOpts;
    failOpts.inputPath = deb;
    failOpts.profilesDir = QStringLiteral(WV_SOURCE_DIR "/profiles");
    failOpts.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL");
    failOpts.intensity = wv::Intensity::Low;
    failOpts.steadySampleMsOverride = 300;
    wv::TestRunner failRunner([](const QString &wd) -> wv::IDisplayDriver * {
        auto *d = new R6b1MockDisplay(wd);
        d->menuLabel = QStringLiteral("Profile");
        d->menuItems = QStringList{QStringLiteral("Renew membership")};
        return d;
    });

    failOpts.reportBaseDir = td.filePath(QStringLiteral("rep-f1"));
    const wv::RunOutcome f1 = failRunner.run(failOpts);
    QCOMPARE(wv::toString(f1.result.summary.verdict), QStringLiteral("FAIL"));

    failOpts.reportBaseDir = td.filePath(QStringLiteral("rep-f2"));
    const wv::RunOutcome f2 = failRunner.run(failOpts);
    QCOMPARE(wv::toString(f2.result.summary.verdict), QStringLiteral("FAIL"));

    // Selecting BOTH BASE-02 (MATCH_PASS) and TC-UTL-002 (MATCH_FAIL) MUST BLOCK the release gate!
    wv::ComparisonReport cmp;
    QString err;
    QVERIFY2(wv::ParityComparator::compareRuns(
                 f1.reportDir, f2.reportDir, {}, &cmp, &err, false,
                 QStringList{QStringLiteral("BASE-02"), QStringLiteral("TC-UTL-002")}),
             qPrintable(err));
    QVERIFY2(!cmp.regressionGatePassed,
             qPrintable(QStringLiteral("R2 BUG: MATCH_PASS + MATCH_FAIL passed gate! reason=%1")
                            .arg(cmp.regressionGateReason)));
    QVERIFY(cmp.commonFailCaseIds.contains(QStringLiteral("TC-UTL-002")));

    // Part B: Named target filter (`target_name="Ping Action"`) in source profile MUST stay rule_comparable in replay!
    const QString profNamed = td.filePath(QStringLiteral("profiles_named"));
    copyProfiles(profNamed);
    {
        QFile uf(profNamed + QStringLiteral("/utility_tool.json"));
        QVERIFY(uf.open(QIODevice::ReadOnly));
        QJsonObject uo = QJsonDocument::fromJson(uf.readAll()).object();
        uf.close();
        QJsonArray cases = uo.value(QLatin1String("cases")).toArray();
        for (int i = 0; i < cases.size(); ++i) {
            QJsonObject c = cases[i].toObject();
            if (c.value(QLatin1String("case_id")).toString() == QLatin1String("TC-UTL-004")) {
                QJsonArray steps = c.value(QLatin1String("steps")).toArray();
                QJsonObject s0 = steps[0].toObject();
                s0.insert(QStringLiteral("target_name"), QStringLiteral("Ping Action"));
                steps[0] = s0;
                c.insert(QStringLiteral("steps"), steps);
                cases[i] = c;
            }
        }
        uo.insert(QStringLiteral("cases"), cases);
        QVERIFY(uf.open(QIODevice::WriteOnly | QIODevice::Truncate));
        uf.write(QJsonDocument(uo).toJson());
    }

    wv::RunOptions hOpts;
    hOpts.inputPath = deb;
    hOpts.profilesDir = profNamed;
    hOpts.reportBaseDir = td.filePath(QStringLiteral("rep-named-orig"));
    hOpts.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL");
    hOpts.intensity = wv::Intensity::High;
    hOpts.aiEnabled = true;
    hOpts.aiConfig.enabled = true;
    hOpts.aiConfig.endpoint = QStringLiteral("http://mock.local/v1");
    hOpts.aiConfig.model = QStringLiteral("mock-vlm");
    hOpts.aiConfig.maxExploreDepth = 1;
    hOpts.steadySampleMsOverride = 300;
    hOpts.aiTransportFactory = []() { return std::make_shared<R6b1MockAi>(); };
    hOpts.controlProbeFactory = []() -> wv::IControlProbe * { return new R6b1DualProbe(); };

    wv::TestRunner okRunner([](const QString &wd) -> wv::IDisplayDriver * { return new R6b1MockDisplay(wd); });
    const wv::RunOutcome hOut = okRunner.run(hOpts);
    QCOMPARE(wv::toString(hOut.result.summary.verdict), QStringLiteral("PASS"));

    const QString repo = td.filePath(QStringLiteral("repo-named"));
    wv::RegressionArchiveInfo arch;
    QVERIFY2(wv::RegressionPack::archiveRun(hOut.reportDir, repo, {}, &arch, &err), qPrintable(err));
    QVERIFY2(wv::RegressionPack::approveBaseline(repo, arch.archivedRunDir, QStringLiteral("named"), &err), qPrintable(err));

    wv::RunOptions repOpts;
    repOpts.inputPath = deb;
    repOpts.profilesDir = profNamed;
    repOpts.reportBaseDir = td.filePath(QStringLiteral("rep-named-replay"));
    repOpts.fixedStressReplay = true;
    repOpts.stressRecipePath = arch.stressRecipePath;
    repOpts.steadySampleMsOverride = 300;
    repOpts.controlProbeFactory = []() -> wv::IControlProbe * { return new R6b1DualProbe(); };
    const wv::RunOutcome repOut = okRunner.run(repOpts);
    QCOMPARE(wv::toString(repOut.result.summary.verdict), QStringLiteral("PASS"));

    wv::ComparisonReport cmpNamed;
    QVERIFY2(wv::ParityComparator::compareRuns(
                 arch.archivedRunDir, repOut.reportDir, {}, &cmpNamed, &err, false,
                 QStringList{QStringLiteral("TC-UTL-004")}),
             qPrintable(err));
    QVERIFY2(cmpNamed.regressionGatePassed,
             qPrintable(QStringLiteral("R2 BUG: Named target_name replay became NON_COMPARABLE: %1")
                            .arg(cmpNamed.regressionGateReason)));
}

void TestRound6Batch1::testR4_DroppedFirstCopyStaleBufferMustNotPass() {
    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString deb = buildMockDeb(td, QStringLiteral("wv-r6-r4"), QStringLiteral("1.0.0"), QStringLiteral("Office"));
    QVERIFY(!deb.isEmpty());

    // Counter-example: --no-close + --no-reopen + dropped first Ctrl+C (leaves close sentinel unchanged + Ctrl+A selection diff!)
    wv::RunOptions opts;
    opts.inputPath = deb;
    opts.profilesDir = QStringLiteral(WV_SOURCE_DIR "/profiles");
    opts.reportBaseDir = td.filePath(QStringLiteral("rep-r4-copygap"));
    opts.explicitProfileId = QStringLiteral("PROFILE_OFFICE");
    opts.intensity = wv::Intensity::Low;
    opts.steadySampleMsOverride = 300;

    wv::TestRunner badRunner([](const QString &wd) -> wv::IDisplayDriver * {
        auto *d = new R6b1MockDisplay(wd);
        d->officeMode = true;
        d->officeNoClose = true;
        d->officeNoReopen = true;
        d->officeDropFirstCopy = true;
        return d;
    });
    const wv::RunOutcome badOut = badRunner.run(opts);
    QString off1Status, off1Reason;
    for (const auto &c : badOut.result.cases) {
        if (c.caseId == QLatin1String("TC-OFF-001")) {
            off1Status = wv::toString(c.status);
            off1Reason = c.reasonCode;
        }
    }
    QVERIFY2(off1Status != QLatin1String("PASS"),
             qPrintable(QStringLiteral("R4 BUG: Dropped first Ctrl+C on stale buffer falsely passed TC-OFF-001! status=%1 reason=%2")
                            .arg(off1Status, off1Reason)));
    QVERIFY2(badOut.result.summary.verdict != wv::Verdict::Pass, "R4 BUG: Overall verdict falsely PASS!");

    // Positive control: genuine close + reopen (empty editor leaves sentinel on close probe, BUT title & visual cleared!)
    opts.reportBaseDir = td.filePath(QStringLiteral("rep-r4-ok"));
    wv::TestRunner okRunner([](const QString &wd) -> wv::IDisplayDriver * {
        auto *d = new R6b1MockDisplay(wd);
        d->officeMode = true;
        return d;
    });
    const wv::RunOutcome okOut = okRunner.run(opts);
    // Item #2 (F6): TC-OFF-001..003 PASS while optional TC-OFF-004 without visual baseline is BLOCKED -> CONDITIONAL_PASS
    QCOMPARE(wv::toString(okOut.result.summary.verdict), QStringLiteral("CONDITIONAL_PASS"));
    QCOMPARE(okOut.result.summary.totalUniqueDefects, 0);
    for (const auto &c : okOut.result.cases) {
        if (c.caseId == QLatin1String("TC-OFF-001")) QCOMPARE(wv::toString(c.status), QStringLiteral("PASS"));
        if (c.caseId == QLatin1String("TC-OFF-004")) QCOMPARE(wv::toString(c.status), QStringLiteral("BLOCKED"));
    }
}

void TestRound6Batch1::testR5_MissingIdentityDigestBuildAndUnderBudgetTargets() {
    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString debA = buildMockDeb(td, QStringLiteral("wv-r6-r5"), QStringLiteral("1.0.0"));
    const QString debA2 = buildMockDeb(td, QStringLiteral("wv-r6-r5"), QStringLiteral("2.0.0"));
    const QString debOther = buildMockDeb(td, QStringLiteral("acme-calculator"), QStringLiteral("1.0.0"));

    // Create a valid approved dual-button recipe for wv-r6-r5 1.0.0
    wv::RunOptions hOpts;
    hOpts.inputPath = debA;
    hOpts.profilesDir = QStringLiteral(WV_SOURCE_DIR "/profiles");
    hOpts.reportBaseDir = td.filePath(QStringLiteral("rep-r5-orig"));
    hOpts.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL");
    hOpts.intensity = wv::Intensity::High;
    hOpts.aiEnabled = true;
    hOpts.aiConfig.enabled = true;
    hOpts.aiConfig.endpoint = QStringLiteral("http://mock.local/v1");
    hOpts.aiConfig.model = QStringLiteral("mock-vlm");
    hOpts.aiConfig.maxExploreDepth = 1;
    hOpts.steadySampleMsOverride = 300;
    hOpts.aiTransportFactory = []() { return std::make_shared<R6b1MockAi>(); };
    hOpts.controlProbeFactory = []() -> wv::IControlProbe * { return new R6b1DualProbe(); };

    wv::TestRunner baseRunner([](const QString &wd) -> wv::IDisplayDriver * { return new R6b1MockDisplay(wd); });
    const wv::RunOutcome hOut = baseRunner.run(hOpts);
    QCOMPARE(wv::toString(hOut.result.summary.verdict), QStringLiteral("PASS"));

    const QString repo = td.filePath(QStringLiteral("repo-r5"));
    wv::RegressionArchiveInfo arch;
    QString err;
    QVERIFY2(wv::RegressionPack::archiveRun(hOut.reportDir, repo, {}, &arch, &err), qPrintable(err));
    QVERIFY2(wv::RegressionPack::approveBaseline(repo, arch.archivedRunDir, QStringLiteral("r5"), &err), qPrintable(err));

    // 5a. Remove app_id, entry_id, recipe_sha256 from approved recipe and run on acme-calculator -> MUST BLOCK with 0 clicks!
    const QString strippedRec = td.filePath(QStringLiteral("stripped_recipe.json"));
    {
        QFile f(arch.stressRecipePath);
        QVERIFY(f.open(QIODevice::ReadOnly));
        QJsonObject ro = QJsonDocument::fromJson(f.readAll()).object();
        ro.remove(QStringLiteral("app_id"));
        ro.remove(QStringLiteral("entry_id"));
        ro.remove(QStringLiteral("recipe_sha256"));
        QFile out(strippedRec);
        QVERIFY(out.open(QIODevice::WriteOnly | QIODevice::Truncate));
        out.write(QJsonDocument(ro).toJson());
    }
    {
        QList<QPoint> clicks;
        wv::TestRunner r([&clicks](const QString &wd) -> wv::IDisplayDriver * { return new R6b1MockDisplay(wd, &clicks); });
        wv::RunOptions ro;
        ro.inputPath = debOther;
        ro.profilesDir = QStringLiteral(WV_SOURCE_DIR "/profiles");
        ro.reportBaseDir = td.filePath(QStringLiteral("rep-r5-stripped"));
        ro.fixedStressReplay = true;
        ro.stressRecipePath = strippedRec;
        ro.steadySampleMsOverride = 300;
        ro.controlProbeFactory = []() -> wv::IControlProbe * { return new R6b1DualProbe(); };
        const wv::RunOutcome out = r.run(ro);
        QCOMPARE(clicks.size(), 0);
        QVERIFY2(out.result.runStatus == wv::RunStatus::Blocked,
                 qPrintable(QStringLiteral("R5 BUG: Stripped recipe without app_id/entry_id/sha256 ran! status=%1")
                                .arg(wv::toString(out.result.runStatus))));
    }

    // 5b. Missing recipe_sha256 ONLY -> MUST fail loadAndAuditStressRecipe!
    const QString noDigestRec = td.filePath(QStringLiteral("nodigest_recipe.json"));
    {
        QFile f(arch.stressRecipePath);
        QVERIFY(f.open(QIODevice::ReadOnly));
        QJsonObject ro = QJsonDocument::fromJson(f.readAll()).object();
        ro.remove(QStringLiteral("recipe_sha256"));
        QFile out(noDigestRec);
        QVERIFY(out.open(QIODevice::WriteOnly | QIODevice::Truncate));
        out.write(QJsonDocument(ro).toJson());
    }
    {
        wv::StressRecipe parsed;
        QString rc, aerr;
        wv::StressReplayAuditOptions aopts;
        aopts.targetAppId = QStringLiteral("wv-r6-r5");
        aopts.targetEntryId = QStringLiteral("wv-r6-r5");
        aopts.targetAppBuild = QStringLiteral("1.0.0");
        QVERIFY2(!wv::RegressionPack::loadAndAuditStressRecipe(noDigestRec, nullptr, &parsed, &rc, &aerr, aopts),
                 "R5 BUG: Recipe missing recipe_sha256 passed audit!");
    }

    // 5c. Same app & entry, DIFFERENT app_build (1.0.0 vs 2.0.0) without allowTargetOverride -> MUST BLOCK with 0 clicks!
    {
        QList<QPoint> clicks;
        wv::TestRunner r([&clicks](const QString &wd) -> wv::IDisplayDriver * { return new R6b1MockDisplay(wd, &clicks); });
        wv::RunOptions ro;
        ro.inputPath = debA2;
        ro.profilesDir = QStringLiteral(WV_SOURCE_DIR "/profiles");
        ro.reportBaseDir = td.filePath(QStringLiteral("rep-r5-buildmismatch"));
        ro.fixedStressReplay = true;
        ro.stressRecipePath = arch.stressRecipePath;
        ro.steadySampleMsOverride = 300;
        ro.controlProbeFactory = []() -> wv::IControlProbe * { return new R6b1DualProbe(); };
        const wv::RunOutcome out = r.run(ro);
        QCOMPARE(clicks.size(), 0);
        QVERIFY2(out.result.runStatus == wv::RunStatus::Blocked,
                 "R5 BUG: Version mismatch (1.0.0 vs 2.0.0) ran without --allow-target-override!");
    }

    // 5d. Dual-button fixture with total budget = 1 (1 Hz x 1000 ms < 2 targets) -> MUST NOT pass or be approvable!
    const QString prof1Hz = td.filePath(QStringLiteral("profiles_1hz"));
    copyProfiles(prof1Hz);
    {
        QFile uf(prof1Hz + QStringLiteral("/utility_tool.json"));
        QVERIFY(uf.open(QIODevice::ReadOnly));
        QJsonObject uo = QJsonDocument::fromJson(uf.readAll()).object();
        uf.close();
        QJsonArray cases = uo.value(QLatin1String("cases")).toArray();
        for (int i = 0; i < cases.size(); ++i) {
            QJsonObject c = cases[i].toObject();
            if (c.value(QLatin1String("case_id")).toString() == QLatin1String("TC-UTL-004")) {
                QJsonObject sp = c.value(QLatin1String("stress_profile")).toObject();
                sp.insert(QStringLiteral("rate_hz"), 1);
                sp.insert(QStringLiteral("duration_ms"), 1000);
                c.insert(QStringLiteral("stress_profile"), sp);
                cases[i] = c;
            }
        }
        uo.insert(QStringLiteral("cases"), cases);
        QVERIFY(uf.open(QIODevice::WriteOnly | QIODevice::Truncate));
        uf.write(QJsonDocument(uo).toJson());
    }
    {
        QList<QPoint> clicks;
        wv::TestRunner r([&clicks](const QString &wd) -> wv::IDisplayDriver * { return new R6b1MockDisplay(wd, &clicks); });
        wv::RunOptions ro = hOpts;
        ro.profilesDir = prof1Hz;
        ro.reportBaseDir = td.filePath(QStringLiteral("rep-r5-underbudget"));
        const wv::RunOutcome out = r.run(ro);
        QString st4, rc4;
        for (const auto &c : out.result.cases) {
            if (c.caseId == QLatin1String("TC-UTL-004")) {
                st4 = wv::toString(c.status);
                rc4 = c.reasonCode;
            }
        }
        QVERIFY2(st4 != QLatin1String("PASS"),
                 qPrintable(QStringLiteral("R5 BUG: 2 buttons with planned_count=1 passed TC-UTL-004! status=%1 reason=%2")
                                .arg(st4, rc4)));
        QCOMPARE(clicks.size(), 0);
    }
}

QTEST_MAIN(TestRound6Batch1)
#include "test_round6_batch1.moc"
