#include "display/display_driver.h"
#include "engine/document_actions.h"
#include "engine/mock_http_server.h"
#include "engine/network_actions.h"
#include "engine/test_runner.h"
#include "plan/action_registry.h"
#include "plan/plan_compiler.h"
#include "sandbox/prepared_package.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QProcess>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QtTest>

#include <unistd.h>

namespace {

bool writeMinimalDocx(const QString &docxPath, const QString &utf8Paragraph) {
    QProcess py;
    const QString script = QStringLiteral(
        "import sys, zipfile\n"
        "xml = '<?xml version=\"1.0\" encoding=\"UTF-8\"?>'\n"
        "xml += '<w:document xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">'\n"
        "xml += '<w:body><w:p><w:r><w:t>' + sys.argv[2] + '</w:t></w:r></w:p></w:body></w:document>'\n"
        "with zipfile.ZipFile(sys.argv[1], 'w', zipfile.ZIP_DEFLATED) as zf:\n"
        "    zf.writestr('word/document.xml', xml.encode('utf-8'))\n");
    py.start(QStringLiteral("python3"), {QStringLiteral("-c"), script, docxPath, utf8Paragraph});
    return py.waitForStarted(3000) && py.waitForFinished(5000) && py.exitCode() == 0;
}

QImage makeChartImage(int legendOffsetX) {
    QImage img(480, 320, QImage::Format_RGB32);
    img.fill(QColor(246, 249, 252));
    QPainter p(&img);
    p.fillRect(QRect(40, 40, 300, 220), QColor(228, 236, 246));
    p.fillRect(QRect(70, 120, 45, 140), QColor(36, 108, 198));
    p.fillRect(QRect(140, 80, 45, 180), QColor(52, 168, 83));
    p.fillRect(QRect(210, 150, 45, 110), QColor(234, 153, 45));
    // Legend box
    p.fillRect(QRect(360 + legendOffsetX, 60, 90, 90), QColor(20, 40, 80));
    p.fillRect(QRect(370 + legendOffsetX, 75, 22, 18), QColor(234, 67, 53));
    return img;
}

QString buildMockScriptDeb(QTemporaryDir &td, const QString &pkgName, const QString &bodyScript,
                           bool terminal = false) {
    const QString stage = td.filePath(QStringLiteral("stage-") + pkgName);
    const QString appRoot = stage + QStringLiteral("/opt/exeharbor-apps/") + pkgName;
    QDir().mkpath(stage + QStringLiteral("/DEBIAN"));
    QDir().mkpath(stage + QStringLiteral("/usr/share/applications"));
    QDir().mkpath(appRoot + QStringLiteral("/bin"));

    QFile ctrl(stage + QStringLiteral("/DEBIAN/control"));
    if (!ctrl.open(QIODevice::WriteOnly | QIODevice::Truncate)) return {};
    ctrl.write(QStringLiteral(
                   "Package: %1\n"
                   "Version: 1.0.0\n"
                   "Architecture: amd64\n"
                   "Maintainer: WineVerity Test <test@example.com>\n"
                   "Description: Mock package for domain/lifecycle verification\n")
                   .arg(pkgName)
                   .toUtf8());
    ctrl.close();

    const QString launcherRel = QStringLiteral("/opt/exeharbor-apps/%1/bin/%1").arg(pkgName);
    QFile sh(stage + launcherRel);
    if (!sh.open(QIODevice::WriteOnly | QIODevice::Truncate)) return {};
    sh.write(bodyScript.toUtf8());
    sh.close();
    sh.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner
                      | QFileDevice::ReadGroup | QFileDevice::ExeGroup
                      | QFileDevice::ReadOther | QFileDevice::ExeOther);

    QFile desk(stage + QStringLiteral("/usr/share/applications/%1.desktop").arg(pkgName));
    if (!desk.open(QIODevice::WriteOnly | QIODevice::Truncate)) return {};
    desk.write(QStringLiteral(
                   "[Desktop Entry]\n"
                   "Type=Application\n"
                   "Name=%1\n"
                   "Exec=%2\n"
                   "Terminal=%3\n"
                   "Categories=Office;WordProcessor;\n")
                   .arg(pkgName, launcherRel, terminal ? QStringLiteral("true") : QStringLiteral("false"))
                   .toUtf8());
    desk.close();

    const QString debPath = td.filePath(pkgName + QStringLiteral("_1.0.0_amd64.deb"));
    QProcess p;
    p.start(QStringLiteral("dpkg-deb"), {QStringLiteral("--build"), stage, debPath});
    if (!p.waitForStarted(3000) || !p.waitForFinished(15000) || p.exitCode() != 0) return {};
    return debPath;
}

class InteractiveMockDriver : public wv::IDisplayDriver {
public:
    QImage frame;
    QRect geom{40, 40, 480, 320};
    bool allowResize = true;
    bool corruptSave = false;
    bool corruptPdf = false;
    QString taskDocsDirHint;
    QString windowTitle = QStringLiteral("Mock Office App");
    QString typedBuffer;
    QString savedBuffer;
    QString clipboard;
    QList<QPoint> clicks;
    bool running = false;

    explicit InteractiveMockDriver(QString workDir) : m_workDir(std::move(workDir)) {
        frame = makeChartImage(0);
    }

    QString driverName() const override { return QStringLiteral("mock_interactive"); }
    QStringList capabilities() const override {
        return {
            QStringLiteral("display_capture"),
            QStringLiteral("window_match"),
            QStringLiteral("window_control"),
            QStringLiteral("window_ping"),
            QStringLiteral("keyboard"),
            QStringLiteral("pointer"),
            QStringLiteral("visual_match"),
        };
    }
    QString displayName() const override { return QStringLiteral(":99"); }
    QString xauthFile() const override { return {}; }
    bool start(int, int, QString *) override { running = true; return true; }
    void stop() override { running = false; }
    bool isRunning() const override { return running; }

    QList<wv::WindowInfo> listWindows() override {
        if (!running || closed) return {};
        wv::WindowInfo w;
        w.windowId = 0x5555;
        w.pid = ::getpid();
        w.title = windowTitle;
        w.wmClass = QStringLiteral("wps.exe");
        w.geometry = geom;
        w.supportsPing = true;
        w.supportsDelete = true;
        return {w};
    }
    QImage captureWindow(quint64) override {
        if (typedBuffer.isEmpty()) return frame;
        QImage out = frame.copy();
        QPainter p(&out);
        const int barW = std::min(420, 40 + static_cast<int>(typedBuffer.size()) * 6);
        p.fillRect(QRect(24, 180, 440, 44), QColor(250, 252, 255));
        p.fillRect(QRect(28, 214, barW, 6), QColor(28, 96, 198));
        p.setPen(QColor(20, 40, 90));
        p.drawText(QRect(30, 182, 428, 28), Qt::AlignVCenter | Qt::AlignLeft, typedBuffer.right(40));
        return out;
    }
    QImage captureScreen() override { return captureWindow(0x5555); }
    bool pingWindow(quint64, int, int *elapsedMsOut) override {
        if (elapsedMsOut) *elapsedMsOut = 5;
        return running && !closed;
    }
    bool closeWindow(quint64) override {
        closed = true;
        // Signal the mock launcher script to exit cleanly like a real GUI app responding to WM_DELETE_WINDOW
        const QString stopFile = QDir::cleanPath(m_workDir + QStringLiteral("/../task_files/mock_exit"));
        QFile f(stopFile);
        if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            f.write("exit\n");
        }
        return true;
    }
    bool activateWindow(quint64) override { return running && !closed; }
    quint64 activeWindow() override { return (running && !closed) ? 0x5555 : 0; }
    bool resizeWindow(quint64, int width, int height) override {
        if (!allowResize) return false;
        geom.setWidth(width);
        geom.setHeight(height);
        return true;
    }
    bool sendKeySym(quint32) override { return true; }
    bool sendKeyDown(quint32 ks) override {
        m_down.append(ks);
        if ((ks == 'n' || ks == 'N') && m_down.contains(0xffe3u)) {
            typedBuffer.clear();
            windowTitle = QStringLiteral("Mock Office App [new]");
        } else if ((ks == 's' || ks == 'S') && m_down.contains(0xffe3u)) {
            // Ctrl+S -> write .docx into sandbox task_files/docs
            const QString docsDir = resolveTaskDocsDir();
            if (!docsDir.isEmpty()) {
                QDir().mkpath(docsDir);
                savedBuffer = corruptSave ? QStringLiteral("WRONG_CONTENT") : typedBuffer;
                (void)writeMinimalDocx(docsDir + QStringLiteral("/wv_roundtrip.docx"), savedBuffer);
                windowTitle = QStringLiteral("Mock Office App [saved: wv_roundtrip.docx]");
            }
        } else if ((ks == 'w' || ks == 'W') && m_down.contains(0xffe3u)) {
            typedBuffer.clear();
            windowTitle = QStringLiteral("Mock Office App [closed]");
        } else if ((ks == 'o' || ks == 'O') && m_down.contains(0xffe3u)) {
            typedBuffer = savedBuffer;
            windowTitle = QStringLiteral("Mock Office App [reopened: wv_roundtrip.docx]");
        } else if ((ks == 'e' || ks == 'E') && m_down.contains(0xffe3u)) {
            // Ctrl+E -> export PDF into sandbox task_files/docs
            const QString docsDir = resolveTaskDocsDir();
            if (!docsDir.isEmpty()) {
                QDir().mkpath(docsDir);
                QFile pf(docsDir + QStringLiteral("/wv_export.pdf"));
                if (pf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                    if (corruptPdf) {
                        pf.write("NOT_A_PDF_HEADER_AT_ALL_00000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000");
                    } else {
                        pf.write("%PDF-1.4\n1 0 obj << /Type /Catalog >> endobj\n%%EOF\n"
                                 "00000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000");
                    }
                }
            }
        } else if ((ks == 'c' || ks == 'C') && m_down.contains(0xffe3u)) {
            if (!typedBuffer.isEmpty()) {
                clipboard = typedBuffer;
            }
        }
        return true;
    }
    bool sendKeyUp(quint32 ks) override {
        m_down.removeAll(ks);
        return true;
    }
    bool sendText(const QString &text, quint64, const std::atomic<bool> *) override {
        typedBuffer += text;
        return true;
    }
    bool supportsClipboard() const override { return true; }
    bool setClipboardText(const QString &text) override { clipboard = text; return true; }
    QString getClipboardText() override { return clipboard; }
    bool sendClick(int x, int y, int) override { clicks.append(QPoint(x, y)); return true; }
    void releaseAllKeys() override { m_down.clear(); }

private:
    QString resolveTaskDocsDir() const {
        if (!taskDocsDirHint.isEmpty()) return taskDocsDirHint;
        // m_workDir is <sandboxRoot>/display -> sibling task_files/docs
        const QDir d(m_workDir);
        return d.filePath(QStringLiteral("../task_files/docs"));
    }
    QString m_workDir;
    QList<quint32> m_down;
    bool closed = false;
};

} // namespace

class TestM1bDomainActions : public QObject {
    Q_OBJECT

private slots:
    void testPreparedPackageCacheAndInvalidation();
    void testProfileInheritanceWpsWriter();
    void testDocumentExtractorAndPathSafety();
    void testOfficeB01RoundtripAndB04FailureIsolation();
    void testMockHttpServerAndListeningPortScan();
    void testP3VisualMatchPassFailAndMissingReference();
    void testResizeAndClickActions();
    void testCliAndServiceLifecycles();
};

void TestM1bDomainActions::testPreparedPackageCacheAndInvalidation() {
    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString cacheDir = td.filePath(QStringLiteral("pkg-cache"));
    const QString debPath = buildMockScriptDeb(td, QStringLiteral("wv-cache-pkg"),
                                               QStringLiteral("#!/usr/bin/env bash\nexit 0\n"));
    QVERIFY(!debPath.isEmpty());

    wv::PreparedPackage p1;
    QString err;
    QVERIFY2(wv::PreparedPackage::acquire(debPath, &p1, &err, cacheDir), qPrintable(err));
    QVERIFY(!p1.fromCache);
    QCOMPARE(p1.sha256.size(), 64);
    QVERIFY(QFileInfo(p1.readOnlyRootfsDir).isDir());

    // Second acquire on identical file hits cache
    wv::PreparedPackage p2;
    QVERIFY2(wv::PreparedPackage::acquire(debPath, &p2, &err, cacheDir), qPrintable(err));
    QVERIFY(p2.fromCache);
    QCOMPARE(p2.sha256, p1.sha256);
    QCOMPARE(p2.readOnlyRootfsDir, p1.readOnlyRootfsDir);

    // Rebuild deb with different script -> SHA changes and invalidates cache
    const QString deb2 = buildMockScriptDeb(td, QStringLiteral("wv-cache-pkg"),
                                            QStringLiteral("#!/usr/bin/env bash\necho v2\nexit 0\n"));
    QVERIFY(!deb2.isEmpty());
    wv::PreparedPackage p3;
    QVERIFY2(wv::PreparedPackage::acquire(deb2, &p3, &err, cacheDir), qPrintable(err));
    QVERIFY(!p3.fromCache);
    QVERIFY(p3.sha256 != p1.sha256);
    QVERIFY(p3.readOnlyRootfsDir != p1.readOnlyRootfsDir);
}

void TestM1bDomainActions::testProfileInheritanceWpsWriter() {
    wv::CandidateEntry entry;
    entry.entryId = QStringLiteral("wps_writer");
    entry.displayName = QStringLiteral("WPS Writer");
    entry.winEntryPath = QStringLiteral("C:\\Kingsoft\\WPS Office\\office6\\wps.exe");
    entry.categories = QStringList{QStringLiteral("Office"), QStringLiteral("WordProcessor")};

    const QString profilesDir = QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles");
    const wv::ProfileMatchResult match = wv::PlanCompiler::classifyEntry(entry, profilesDir);
    QCOMPARE(match.profileId, QStringLiteral("APP_WPS_WRITER"));

    wv::TestPlan plan;
    QList<wv::ValidationError> errs;
    QString brc, bmsg;
    QVERIFY2(wv::PlanCompiler::compile(entry, profilesDir, QStringLiteral("APP_WPS_WRITER"),
                                       wv::Intensity::Low, false, QStringLiteral("skip"),
                                       &plan, &errs, &brc, &bmsg),
             qPrintable(bmsg));
    QCOMPARE(plan.thresholds.readyTimeoutMs, 45000);

    bool foundOff1 = false;
    bool foundOff2 = false;
    bool foundOff3 = false;
    for (const auto &c : plan.cases) {
        if (c.caseId == QLatin1String("TC-OFF-001")) {
            foundOff1 = true;
            // Overridden step uses wv_wps_roundtrip.docx
            QCOMPARE(c.steps[2].params.value(QLatin1String("filename")).toString(),
                     QStringLiteral("wv_wps_roundtrip.docx"));
        } else if (c.caseId == QLatin1String("TC-OFF-002")) {
            foundOff2 = true; // inherited from PROFILE_OFFICE
        } else if (c.caseId == QLatin1String("TC-OFF-003")) {
            foundOff3 = true; // inherited from PROFILE_OFFICE
        }
    }
    QVERIFY(foundOff1);
    QVERIFY(foundOff2);
    QVERIFY(foundOff3);
}

void TestM1bDomainActions::testDocumentExtractorAndPathSafety() {
    QTemporaryDir td;
    QVERIFY(td.isValid());

    QString resolved, err;
    QVERIFY(!wv::DocumentActions::resolveSafeTaskFile(td.path(), QStringLiteral("../escape.docx"), &resolved, &err));
    QVERIFY(!wv::DocumentActions::resolveSafeTaskFile(td.path(), QStringLiteral("/etc/passwd"), &resolved, &err));
    QVERIFY(wv::DocumentActions::resolveSafeTaskFile(td.path(), QStringLiteral("ok.docx"), &resolved, &err));
    QVERIFY(resolved.endsWith(QStringLiteral("/ok.docx")));

    const QString docxPath = td.filePath(QStringLiteral("sample.docx"));
    QVERIFY(writeMinimalDocx(docxPath, QStringLiteral("WineVerity中文验证-TOKEN-42")));
    QString text, rc;
    QVERIFY2(wv::DocumentActions::extractDocumentText(docxPath, &text, &rc, &err), qPrintable(err));
    QVERIFY(text.contains(QStringLiteral("WineVerity中文验证-TOKEN-42")));

    // RTF unicode escape decode
    const QString rtfPath = td.filePath(QStringLiteral("sample.rtf"));
    {
        QFile f(rtfPath);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("{\\rtf1\\ansi Hello \\u20013?\\u25991? Token99}");
    }
    QVERIFY2(wv::DocumentActions::extractDocumentText(rtfPath, &text, &rc, &err), qPrintable(err));
    QVERIFY(text.contains(QStringLiteral("中文")));
    QVERIFY(text.contains(QStringLiteral("Token99")));

    // Unsupported binary format must return DOCUMENT_READBACK_UNSUPPORTED
    const QString binPath = td.filePath(QStringLiteral("opaque.bin"));
    {
        QFile f(binPath);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("\x00\x01\x02\x03", 4);
    }
    QVERIFY(!wv::DocumentActions::extractDocumentText(binPath, &text, &rc, &err));
    QCOMPARE(rc, QStringLiteral("DOCUMENT_READBACK_UNSUPPORTED"));
}

static QString mockGuiDaemonScript(const QString &pkgName) {
    return QStringLiteral(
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
        "'\n").arg(pkgName);
}

void TestM1bDomainActions::testOfficeB01RoundtripAndB04FailureIsolation() {
    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString debPath = buildMockScriptDeb(
        td, QStringLiteral("wv-mock-office"), mockGuiDaemonScript(QStringLiteral("wv-mock-office")));
    QVERIFY(!debPath.isEmpty());

    // 1. Positive B01 + B04 (all Office LOW cases pass)
    {
        wv::TestRunner runner([](const QString &wd) -> wv::IDisplayDriver * {
            return new InteractiveMockDriver(wd);
        });
        wv::RunOptions opts;
        opts.inputPath = debPath;
        opts.explicitProfileId = QStringLiteral("PROFILE_OFFICE");
        opts.profilesDir = QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles");
        opts.reportBaseDir = td.filePath(QStringLiteral("rep-office-pass"));
        opts.steadySampleMsOverride = 1200;
        opts.gracefulExitTimeoutMsOverride = 4000;
        const wv::RunOutcome out = runner.run(opts);
        QStringList defMsgs;
        for (const auto &d : out.result.defects) defMsgs.append(d.caseIds.join(',') + ":" + d.impact + " | " + d.observed);
        // Item #2 (F6): Without a visual baseline needle, optional TC-OFF-004 MUST be BLOCKED -> CONDITIONAL_PASS (0 defects)!
        QVERIFY2(out.result.summary.verdict == wv::Verdict::ConditionalPass
                     && out.result.summary.totalUniqueDefects == 0,
                 qPrintable(wv::toString(out.result.summary.verdict) + " | " + defMsgs.join(QStringLiteral("\n"))));
        QHash<QString, wv::CaseStatus> byId;
        for (const auto &c : out.result.cases) byId.insert(c.caseId, c.status);
        QCOMPARE(wv::toString(byId.value(QStringLiteral("TC-OFF-001"))), QStringLiteral("PASS"));
        QCOMPARE(wv::toString(byId.value(QStringLiteral("TC-OFF-002"))), QStringLiteral("PASS"));
        QCOMPARE(wv::toString(byId.value(QStringLiteral("TC-OFF-003"))), QStringLiteral("PASS"));
        QCOMPARE(wv::toString(byId.value(QStringLiteral("TC-OFF-004"))), QStringLiteral("BLOCKED"));
    }

    // 2. Anti-fake B01: file saved on disk but missing unique token -> FAIL / DOCUMENT_TOKEN_MISMATCH
    {
        wv::TestRunner runner([](const QString &wd) -> wv::IDisplayDriver * {
            auto *d = new InteractiveMockDriver(wd);
            d->corruptSave = true;
            return d;
        });
        wv::RunOptions opts;
        opts.inputPath = debPath;
        opts.explicitProfileId = QStringLiteral("PROFILE_OFFICE");
        opts.profilesDir = QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles");
        opts.reportBaseDir = td.filePath(QStringLiteral("rep-office-b01-fail"));
        opts.steadySampleMsOverride = 1200;
        opts.gracefulExitTimeoutMsOverride = 4000;
        const wv::RunOutcome out = runner.run(opts);
        QCOMPARE(wv::toString(out.result.summary.verdict), QStringLiteral("FAIL"));
        QHash<QString, wv::CaseResult> byId;
        for (const auto &c : out.result.cases) byId.insert(c.caseId, c);
        QCOMPARE(wv::toString(byId.value(QStringLiteral("TC-OFF-001")).status), QStringLiteral("FAIL"));
        QCOMPARE(byId.value(QStringLiteral("TC-OFF-001")).reasonCode, QStringLiteral("DOCUMENT_TOKEN_MISMATCH"));
    }

    // 3. B04: P2 PDF export corrupt header -> TC-OFF-003 FAIL (P2), TC-OFF-001 & TC-OFF-002 still PASS
    {
        wv::TestRunner runner([](const QString &wd) -> wv::IDisplayDriver * {
            auto *d = new InteractiveMockDriver(wd);
            d->corruptPdf = true;
            return d;
        });
        wv::RunOptions opts;
        opts.inputPath = debPath;
        opts.explicitProfileId = QStringLiteral("PROFILE_OFFICE");
        opts.profilesDir = QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles");
        opts.reportBaseDir = td.filePath(QStringLiteral("rep-office-b04-p2"));
        opts.steadySampleMsOverride = 1200;
        opts.gracefulExitTimeoutMsOverride = 4000;
        const wv::RunOutcome out = runner.run(opts);
        QCOMPARE(wv::toString(out.result.summary.verdict), QStringLiteral("FAIL"));
        QHash<QString, wv::CaseResult> byId;
        for (const auto &c : out.result.cases) byId.insert(c.caseId, c);
        QCOMPARE(wv::toString(byId.value(QStringLiteral("TC-OFF-001")).status), QStringLiteral("PASS"));
        QCOMPARE(wv::toString(byId.value(QStringLiteral("TC-OFF-002")).status), QStringLiteral("PASS"));
        QCOMPARE(wv::toString(byId.value(QStringLiteral("TC-OFF-003")).status), QStringLiteral("FAIL"));
        QCOMPARE(byId.value(QStringLiteral("TC-OFF-003")).reasonCode, QStringLiteral("INVALID_PDF_HEADER"));
        QCOMPARE(wv::toString(byId.value(QStringLiteral("TC-OFF-003")).severity), QStringLiteral("P2"));
    }
}

void TestM1bDomainActions::testMockHttpServerAndListeningPortScan() {
    wv::MockHttpServer srv;
    QString err;
    QVERIFY2(srv.start(&err), qPrintable(err));
    QVERIFY(srv.port() > 0);
    srv.registerRoute(QStringLiteral("/wv-health"), QByteArray("<h1>WineVerity OK</h1>"));
    QCOMPARE(srv.hitCount(QStringLiteral("/wv-health")), 0);

    // Fetch via loopback TCP socket
    QTcpSocket sock;
    sock.connectToHost(QStringLiteral("127.0.0.1"), srv.port());
    QVERIFY(sock.waitForConnected(2000));
    sock.write("GET /wv-health HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n");
    QVERIFY(sock.waitForBytesWritten(2000));
    QVERIFY(sock.waitForReadyRead(2000));
    const QByteArray resp = sock.readAll();
    QVERIFY(resp.contains("200 OK"));
    QVERIFY(resp.contains("WineVerity OK"));
    QCOMPARE(srv.hitCount(QStringLiteral("/wv-health")), 1);

    // Real /proc listening port scan on current process
    wv::ProcessSnapshot self;
    self.pid = ::getpid();
    self.comm = QStringLiteral("test_m1b");
    const auto eps = wv::NetworkActions::scanListeningEndpointsForPids({self});
    bool foundMockPort = false;
    for (const auto &ep : eps) {
        if (ep.protocol == QLatin1String("tcp") && ep.port == srv.port()) {
            foundMockPort = true;
            break;
        }
    }
    QVERIFY2(foundMockPort, "scanListeningEndpointsForPids must detect our loopback listening socket");
    srv.stop();
}

void TestM1bDomainActions::testP3VisualMatchPassFailAndMissingReference() {
    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString debPath = buildMockScriptDeb(
        td, QStringLiteral("wv-visual-pkg"), mockGuiDaemonScript(QStringLiteral("wv-visual-pkg")));
    QVERIFY(!debPath.isEmpty());

    // Build custom profiles dir containing baseline_l0, action_registry, and a visual-match profile
    const QString profDir = td.filePath(QStringLiteral("profiles"));
    QDir().mkpath(profDir);
    const QString srcProf = QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles");
    QVERIFY(QFile::copy(srcProf + QStringLiteral("/baseline_l0.json"), profDir + QStringLiteral("/baseline_l0.json")));
    QVERIFY(QFile::copy(srcProf + QStringLiteral("/action_registry.json"), profDir + QStringLiteral("/action_registry.json")));

    const QString refPath = profDir + QStringLiteral("/ref_chart.png");
    QVERIFY(makeChartImage(0).save(refPath, "PNG"));

    const QJsonObject visualProf{
        {"schema_version", "0.2"},
        {"profile_id", "PROFILE_VISUAL_TEST"},
        {"display_name", "Visual Regression Test"},
        {"default_lifecycle", "GUI"},
        {"cases", QJsonArray{
            QJsonObject{
                {"case_id", "TC-VIS-001"},
                {"name", "Exact visual reference match"},
                {"category_id", "CAT_RENDER"},
                {"severity", "P3"},
                {"required", false},
                {"intensity", "LOW"},
                {"source", "FIXED"},
                {"depends_on", QJsonArray{"BASE-02"}},
                {"platforms", QJsonArray{"WINE"}},
                {"requires", QJsonArray{"display_capture", "visual_match"}},
                {"preconditions", QJsonArray{"APP_BUSINESS_READY"}},
                {"steps", QJsonArray{
                    QJsonObject{
                        {"id", "s1"},
                        {"action", "assert_visual_match"},
                        {"reference_image", "ref_chart.png"},
                        {"min_ssim", 0.98},
                        {"max_diff_ratio", 0.01},
                        {"expected_dpi", 96},
                    },
                }},
            },
            QJsonObject{
                {"case_id", "TC-VIS-002"},
                {"name", "Optional missing reference image skips cleanly"},
                {"category_id", "CAT_RENDER"},
                {"severity", "P3"},
                {"required", false},
                {"intensity", "LOW"},
                {"source", "FIXED"},
                {"depends_on", QJsonArray{"BASE-02"}},
                {"platforms", QJsonArray{"WINE"}},
                {"requires", QJsonArray{"display_capture", "visual_match"}},
                {"preconditions", QJsonArray{"APP_BUSINESS_READY"}},
                {"steps", QJsonArray{
                    QJsonObject{
                        {"id", "s1"},
                        {"action", "assert_visual_match"},
                        {"reference_image", "does_not_exist.png"},
                    },
                }},
            },
        }},
    };
    {
        QFile pf(profDir + QStringLiteral("/visual_test.json"));
        QVERIFY(pf.open(QIODevice::WriteOnly | QIODevice::Truncate));
        pf.write(QJsonDocument(visualProf).toJson());
    }

    // 1. Exact match -> TC-VIS-001 PASS, TC-VIS-002 SKIP / REFERENCE_IMAGE_MISSING (0 defects)
    {
        wv::TestRunner runner([](const QString &wd) -> wv::IDisplayDriver * {
            auto *d = new InteractiveMockDriver(wd);
            d->frame = makeChartImage(0);
            return d;
        });
        wv::RunOptions opts;
        opts.inputPath = debPath;
        opts.explicitProfileId = QStringLiteral("PROFILE_VISUAL_TEST");
        opts.profilesDir = profDir;
        opts.reportBaseDir = td.filePath(QStringLiteral("rep-vis-pass"));
        opts.steadySampleMsOverride = 1000;
        opts.gracefulExitTimeoutMsOverride = 4000;
        const wv::RunOutcome out = runner.run(opts);
        QHash<QString, wv::CaseResult> byId;
        for (const auto &c : out.result.cases) byId.insert(c.caseId, c);
        QCOMPARE(wv::toString(byId.value(QStringLiteral("TC-VIS-001")).status), QStringLiteral("PASS"));
        QCOMPARE(wv::toString(byId.value(QStringLiteral("TC-VIS-002")).status), QStringLiteral("BLOCKED"));
        QCOMPARE(byId.value(QStringLiteral("TC-VIS-002")).reasonCode, QStringLiteral("REFERENCE_IMAGE_MISSING"));
        QStringList defMsgs;
        for (const auto &d : out.result.defects) defMsgs.append(d.caseIds.join(',') + ":" + d.impact + " | " + d.observed);
        QVERIFY2(out.result.defects.isEmpty(), qPrintable(defMsgs.join(QStringLiteral("\n"))));
    }

    // 2. Shifted legend (B05) -> TC-VIS-001 FAIL / VISUAL_DIFF_EXCEEDED with P3 defect + diff heatmap PNG
    {
        wv::TestRunner runner([](const QString &wd) -> wv::IDisplayDriver * {
            auto *d = new InteractiveMockDriver(wd);
            d->frame = makeChartImage(-65); // shifted legend
            return d;
        });
        wv::RunOptions opts;
        opts.inputPath = debPath;
        opts.explicitProfileId = QStringLiteral("PROFILE_VISUAL_TEST");
        opts.profilesDir = profDir;
        opts.reportBaseDir = td.filePath(QStringLiteral("rep-vis-fail"));
        opts.steadySampleMsOverride = 1000;
        opts.gracefulExitTimeoutMsOverride = 4000;
        const wv::RunOutcome out = runner.run(opts);
        QCOMPARE(wv::toString(out.result.summary.verdict), QStringLiteral("FAIL"));
        QHash<QString, wv::CaseResult> byId;
        for (const auto &c : out.result.cases) byId.insert(c.caseId, c);
        QCOMPARE(wv::toString(byId.value(QStringLiteral("TC-VIS-001")).status), QStringLiteral("FAIL"));
        QCOMPARE(byId.value(QStringLiteral("TC-VIS-001")).reasonCode, QStringLiteral("VISUAL_DIFF_EXCEEDED"));
        QCOMPARE(wv::toString(byId.value(QStringLiteral("TC-VIS-001")).severity), QStringLiteral("P3"));
        bool hasDiffHeatmap = false;
        for (const QString &ev : byId.value(QStringLiteral("TC-VIS-001")).evidencePaths) {
            if (ev.contains(QLatin1String("_diff"))) hasDiffHeatmap = true;
        }
        QVERIFY(hasDiffHeatmap);
    }
}

void TestM1bDomainActions::testResizeAndClickActions() {
    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString debPath = buildMockScriptDeb(
        td, QStringLiteral("wv-media-pkg"), mockGuiDaemonScript(QStringLiteral("wv-media-pkg")));
    QVERIFY(!debPath.isEmpty());

    wv::TestRunner runner([](const QString &wd) -> wv::IDisplayDriver * {
        return new InteractiveMockDriver(wd);
    });
    wv::RunOptions opts;
    opts.inputPath = debPath;
    opts.explicitProfileId = QStringLiteral("PROFILE_MEDIA_GRAPHICS");
    opts.profilesDir = QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles");
    opts.reportBaseDir = td.filePath(QStringLiteral("rep-media-resize"));
    opts.steadySampleMsOverride = 1000;
    opts.gracefulExitTimeoutMsOverride = 4000;
    const wv::RunOutcome out = runner.run(opts);
    QStringList defMsgs;
    for (const auto &d : out.result.defects) defMsgs.append(d.caseIds.join(',') + ":" + d.impact + " | " + d.observed);
    QVERIFY2(out.result.summary.verdict == wv::Verdict::Pass, qPrintable(defMsgs.join(QStringLiteral("\n"))));
    QHash<QString, wv::CaseStatus> byId;
    for (const auto &c : out.result.cases) byId.insert(c.caseId, c.status);
    QCOMPARE(wv::toString(byId.value(QStringLiteral("TC-MED-002"))), QStringLiteral("PASS"));
}

void TestM1bDomainActions::testCliAndServiceLifecycles() {
    QTemporaryDir td;
    QVERIFY(td.isValid());

    // 1. SERVICE lifecycle (headless daemon without X11 display driver)
    const QString svcDeb = buildMockScriptDeb(
        td, QStringLiteral("wv-svc-daemon"), mockGuiDaemonScript(QStringLiteral("wv-svc-daemon")));
    QVERIFY(!svcDeb.isEmpty());

    const QString profDir = td.filePath(QStringLiteral("svc-profiles"));
    QDir().mkpath(profDir);
    const QString srcProf = QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles");
    QVERIFY(QFile::copy(srcProf + QStringLiteral("/baseline_l0.json"), profDir + QStringLiteral("/baseline_l0.json")));
    QVERIFY(QFile::copy(srcProf + QStringLiteral("/action_registry.json"), profDir + QStringLiteral("/action_registry.json")));

    const QJsonObject svcProf{
        {"schema_version", "0.2"},
        {"profile_id", "PROFILE_PURE_SERVICE"},
        {"display_name", "Headless Service Daemon"},
        {"default_lifecycle", "SERVICE"},
        {"cases", QJsonArray{
            QJsonObject{
                {"case_id", "TC-SVC-HEADLESS-01"},
                {"name", "Headless service alive and port scan"},
                {"category_id", "CAT_SERVICE"},
                {"severity", "P0"},
                {"required", true},
                {"intensity", "LOW"},
                {"source", "FIXED"},
                {"depends_on", QJsonArray{"BASE-02"}},
                {"platforms", QJsonArray{"WINE"}},
                {"requires", QJsonArray{"process_monitor", "port_monitor"}},
                {"preconditions", QJsonArray{"APP_BUSINESS_READY"}},
                {"steps", QJsonArray{
                    QJsonObject{{"id", "s1"}, {"action", "scan_task_listening_ports"}, {"min_ports", 0}},
                    QJsonObject{{"id", "s2"}, {"action", "assert_business_process_alive"}},
                }},
            },
        }},
    };
    {
        QFile pf(profDir + QStringLiteral("/pure_service.json"));
        QVERIFY(pf.open(QIODevice::WriteOnly | QIODevice::Truncate));
        pf.write(QJsonDocument(svcProf).toJson());
    }

    {
        // Null display factory proves SERVICE runs with zero X11 display dependency
        wv::TestRunner runner([](const QString &) -> wv::IDisplayDriver * { return nullptr; });
        wv::RunOptions opts;
        opts.inputPath = svcDeb;
        opts.explicitProfileId = QStringLiteral("PROFILE_PURE_SERVICE");
        opts.profilesDir = profDir;
        opts.reportBaseDir = td.filePath(QStringLiteral("rep-svc"));
        opts.steadySampleMsOverride = 1000;
        opts.gracefulExitTimeoutMsOverride = 4000;
        const wv::RunOutcome out = runner.run(opts);
        QStringList defMsgs;
    for (const auto &d : out.result.defects) defMsgs.append(d.caseIds.join(',') + ":" + d.impact + " | " + d.observed);
    QVERIFY2(out.result.summary.verdict == wv::Verdict::Pass, qPrintable(defMsgs.join(QStringLiteral("\n"))));
        QHash<QString, wv::CaseStatus> byId;
        for (const auto &c : out.result.cases) byId.insert(c.caseId, c.status);
        QCOMPARE(wv::toString(byId.value(QStringLiteral("BASE-02"))), QStringLiteral("PASS"));
        QCOMPARE(wv::toString(byId.value(QStringLiteral("TC-SVC-HEADLESS-01"))), QStringLiteral("PASS"));
        QCOMPARE(wv::toString(byId.value(QStringLiteral("BASE-06"))), QStringLiteral("PASS"));
    }

    // 2. CLI lifecycle: exit 0 PASS + non-zero exit FAIL
    const QString cliOkDeb = buildMockScriptDeb(
        td, QStringLiteral("wv-cli-ok"),
        QStringLiteral("#!/bin/sh\nPKG=\"wv-cli-ok\"\nCKEY=\"mock1\"\nAPP_ROOT=\"/opt/exeharbor-apps/wv-cli-ok\"\nTEMPLATE=\"/opt/exeharbor-apps/wv-cli-ok/template\"\necho 'CLI_OK_OUTPUT'\nexit 0\n"), true);
    const QString cliFailDeb = buildMockScriptDeb(
        td, QStringLiteral("wv-cli-fail"),
        QStringLiteral("#!/bin/sh\nPKG=\"wv-cli-fail\"\nCKEY=\"mock1\"\nAPP_ROOT=\"/opt/exeharbor-apps/wv-cli-fail\"\nTEMPLATE=\"/opt/exeharbor-apps/wv-cli-fail/template\"\necho 'CLI_ERR' >&2\nexit 7\n"), true);
    QVERIFY(!cliOkDeb.isEmpty() && !cliFailDeb.isEmpty());

    {
        wv::TestRunner runner([](const QString &) -> wv::IDisplayDriver * { return nullptr; });
        wv::RunOptions opts;
        opts.inputPath = cliOkDeb;
        opts.explicitProfileId = QStringLiteral("PROFILE_PURE_SERVICE");
        opts.profilesDir = profDir;
        opts.reportBaseDir = td.filePath(QStringLiteral("rep-cli-ok"));
        opts.steadySampleMsOverride = 500;
        const wv::RunOutcome out = runner.run(opts);
        QCOMPARE(wv::toString(out.result.plan.lifecycle), QStringLiteral("CLI"));
        QHash<QString, wv::CaseStatus> byId;
        for (const auto &c : out.result.cases) byId.insert(c.caseId, c.status);
        QCOMPARE(wv::toString(byId.value(QStringLiteral("BASE-02"))), QStringLiteral("PASS"));
        QVERIFY(QFileInfo(out.reportDir + QStringLiteral("/assets/cli_stdout.log")).isFile());
    }
    {
        wv::TestRunner runner([](const QString &) -> wv::IDisplayDriver * { return nullptr; });
        wv::RunOptions opts;
        opts.inputPath = cliFailDeb;
        opts.explicitProfileId = QStringLiteral("PROFILE_PURE_SERVICE");
        opts.profilesDir = profDir;
        opts.reportBaseDir = td.filePath(QStringLiteral("rep-cli-fail"));
        const wv::RunOutcome out = runner.run(opts);
        QCOMPARE(wv::toString(out.result.summary.verdict), QStringLiteral("FAIL"));
        QHash<QString, wv::CaseResult> byId;
        for (const auto &c : out.result.cases) byId.insert(c.caseId, c);
        QCOMPARE(wv::toString(byId.value(QStringLiteral("BASE-02")).status), QStringLiteral("FAIL"));
        QCOMPARE(byId.value(QStringLiteral("BASE-02")).reasonCode, QStringLiteral("CLI_NONZERO_EXIT"));
    }
}

QTEST_MAIN(TestM1bDomainActions)
#include "test_m1b_domain_actions.moc"
