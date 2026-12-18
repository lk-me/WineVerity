#include "analyzer/desktop_parser.h"
#include "analyzer/package_analyzer.h"
#include "arch/arch_probe.h"
#include "sandbox/prepared_package.h"

#include <QtTest/QtTest>
#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include <QTemporaryDir>

#include <atomic>

class TestAnalyzer : public QObject {
    Q_OBJECT

private slots:
    void testDesktopExecExpansionA02();
    void testDesktopExecRejectsUnknownFieldCode();
    void testAnalyzeExeHarborLayoutsA01A02A03();
    void testStreamingProgressCancelAndPreparedCache();
    void testArchProbeHost();
};

void TestAnalyzer::testDesktopExecExpansionA02() {
    QStringList tokens;
    QString err;
    QVERIFY(wv::DesktopParser::tokenizeExec(QStringLiteral("/usr/bin/wv-fixture-gui %F"), &tokens, &err));
    QCOMPARE(tokens, (QStringList{QStringLiteral("/usr/bin/wv-fixture-gui"), QStringLiteral("%F")}));

    // A02: %F with two Chinese filenames containing spaces must produce two distinct argv elements
    QStringList argv;
    const QStringList files = {
        QStringLiteral("/tmp/测试 文档 一.docx"),
        QStringLiteral("/tmp/表格 报告 二.xlsx")
    };
    QVERIFY(wv::DesktopParser::expandExecTokens(tokens, files, QStringLiteral("WPS"), QString(), QString(), &argv, &err));
    QCOMPARE(argv.size(), 3);
    QCOMPARE(argv[0], QStringLiteral("/usr/bin/wv-fixture-gui"));
    QCOMPARE(argv[1], QStringLiteral("/tmp/测试 文档 一.docx"));
    QCOMPARE(argv[2], QStringLiteral("/tmp/表格 报告 二.xlsx"));

    // Empty file args removes %F cleanly
    QVERIFY(wv::DesktopParser::expandExecTokens(tokens, {}, QStringLiteral("WPS"), QString(), QString(), &argv, &err));
    QCOMPARE(argv, (QStringList{QStringLiteral("/usr/bin/wv-fixture-gui")}));
}

void TestAnalyzer::testDesktopExecRejectsUnknownFieldCode() {
    QStringList tokens;
    QString err;
    QVERIFY(!wv::DesktopParser::tokenizeExec(QStringLiteral("/usr/bin/app %Z"), &tokens, &err));
    QVERIFY(err.contains(QStringLiteral("%Z")));

    QVERIFY(!wv::DesktopParser::tokenizeExec(QStringLiteral("/usr/bin/app \"unterminated"), &tokens, &err));
    QVERIFY(err.contains(QStringLiteral("Unterminated")));
}

void TestAnalyzer::testAnalyzeExeHarborLayoutsA01A02A03() {
    const QString sourceDir = QStringLiteral(WV_SOURCE_DIR);
    const QString buildDir = QStringLiteral(WV_BUILD_DIR);
    const QString fixturesOut = buildDir + QStringLiteral("/unit-fixtures");
    const QString debsOut = buildDir + QStringLiteral("/unit-debs");

    // Ensure fixture binaries exist
    const QString exeX86 = fixturesOut + QStringLiteral("/wv-fixture-gui-x86.exe");
    if (!QFileInfo(exeX86).isFile()) {
        QProcess p;
        p.start(sourceDir + QStringLiteral("/tests/fixtures/win32_gui/build_fixtures.sh"), {fixturesOut});
        QVERIFY(p.waitForFinished(60000));
        QCOMPARE(p.exitCode(), 0);
    }
    QVERIFY(QFileInfo(exeX86).isFile());

    auto buildLayoutDeb = [&](const QString &layout) -> QString {
        QProcess p;
        p.start(QStringLiteral("python3"), {
            sourceDir + QStringLiteral("/tests/fixtures/build_test_deb.py"),
            QStringLiteral("--exe"), exeX86,
            QStringLiteral("--output-dir"), debsOut,
            QStringLiteral("--layout"), layout,
        });
        const bool finished = p.waitForFinished(60000);
        if (!finished || p.exitCode() != 0) {
            return {};
        }
        return debsOut + QStringLiteral("/wv-fixture-gui_%1_1.0.0_amd64.deb").arg(layout);
    };

    // 1. Default layout
    {
        wv::AppManifest m;
        QString err;
        QVERIFY2(wv::PackageAnalyzer::analyze(buildLayoutDeb(QStringLiteral("default")), &m, &err), qPrintable(err));
        QCOMPARE(m.debPackage, QStringLiteral("wv-fixture-gui"));
        QCOMPARE(m.entries.size(), 1);
        const auto &e = m.entries.first();
        QVERIFY(e.valid);
        QCOMPARE(e.layoutType, QStringLiteral("exeharbor"));
        QCOMPARE(e.releaseMode, QStringLiteral("default_abs"));
        QCOMPARE(e.appRoot, QStringLiteral("/opt/exeharbor-apps/wv-fixture-gui"));
        QCOMPARE(e.containerKey, QStringLiteral("c1-win10-win64"));
        QVERIFY(e.pe.valid);
        QCOMPARE(e.pe.machine, QStringLiteral("i386"));
        QCOMPARE(e.pe.subsystem, QStringLiteral("gui"));
        QCOMPARE(e.pe.productName, QStringLiteral("WineVerity Regression Fixture"));
        QCOMPARE(e.pe.productVersion, QStringLiteral("1.0.0"));
        QVERIFY(e.pe.importedDlls.contains(QStringLiteral("user32.dll")));
        QVERIFY(e.registry.found);
        QCOMPARE(e.registry.displayName, QStringLiteral("WineVerity Regression Fixture"));
    }

    // 2. Custom absolute install root
    {
        wv::AppManifest m;
        QString err;
        QVERIFY2(wv::PackageAnalyzer::analyze(buildLayoutDeb(QStringLiteral("custom-abs")), &m, &err), qPrintable(err));
        QCOMPARE(m.entries.size(), 1);
        QCOMPARE(m.entries.first().releaseMode, QStringLiteral("custom_abs"));
        QCOMPARE(m.entries.first().appRoot, QStringLiteral("/data/wv-apps/wv-fixture-gui"));
    }

    // 3. Home/XDG release dir
    {
        wv::AppManifest m;
        QString err;
        QVERIFY2(wv::PackageAnalyzer::analyze(buildLayoutDeb(QStringLiteral("home-release")), &m, &err), qPrintable(err));
        QCOMPARE(m.entries.size(), 1);
        QCOMPARE(m.entries.first().releaseMode, QStringLiteral("home_xdg"));
    }

    // 4. Multi-entry deb (A02)
    {
        wv::AppManifest m;
        QString err;
        QVERIFY2(wv::PackageAnalyzer::analyze(buildLayoutDeb(QStringLiteral("multi-entry")), &m, &err), qPrintable(err));
        QCOMPARE(m.entries.size(), 2);
        QVERIFY(m.entries[0].valid && m.entries[1].valid);
        QVERIFY(m.entries[0].entryId != m.entries[1].entryId);
    }

    // 5. Symlink loop inside deb must be rejected without host fallback (A03)
    {
        wv::AppManifest m;
        QString err;
        QVERIFY2(wv::PackageAnalyzer::analyze(buildLayoutDeb(QStringLiteral("symlink-loop")), &m, &err), qPrintable(err));
        QCOMPARE(m.entries.size(), 1);
        QVERIFY(!m.entries.first().valid);
        QCOMPARE(m.entries.first().reasonCode, QStringLiteral("INVALID_ENTRY_SYMLINK_LOOP"));
    }
}

void TestAnalyzer::testStreamingProgressCancelAndPreparedCache() {
    const QString buildDir = QStringLiteral(WV_BUILD_DIR);
    const QString debPath = buildDir + QStringLiteral("/unit-debs/wv-fixture-gui_default_1.0.0_amd64.deb");
    QVERIFY2(QFileInfo(debPath).isFile(), qPrintable(debPath));

    // 1. Streaming analysis emits hashing -> control -> scanning -> parsing -> done (100%)
    QStringList seenStages;
    int lastPercent = -1;
    int maxFilesScanned = 0;
    wv::AppManifest manifest;
    QString err;
    std::atomic<bool> cancelFlag{false};
    QVERIFY2(wv::PackageAnalyzer::analyze(
                 debPath, &manifest, &err,
                 [&](const wv::AnalyzeProgress &ap) {
                     if (seenStages.isEmpty() || seenStages.last() != ap.stage) {
                         seenStages.append(ap.stage);
                     }
                     if (ap.percent >= 0) lastPercent = ap.percent;
                     if (ap.filesScanned > maxFilesScanned) maxFilesScanned = ap.filesScanned;
                 },
                 &cancelFlag),
             qPrintable(err));
    QVERIFY(seenStages.contains(QStringLiteral("hashing")));
    QVERIFY(seenStages.contains(QStringLiteral("control")));
    QVERIFY(seenStages.contains(QStringLiteral("scanning")));
    QVERIFY(seenStages.contains(QStringLiteral("done")));
    QCOMPARE(lastPercent, 100);
    QVERIFY(maxFilesScanned > 0);
    QCOMPARE(manifest.entries.size(), 1);

    // 2. Cancellation during streaming analysis aborts cleanly and clears output manifest
    std::atomic<bool> abortFlag{false};
    wv::AppManifest abortedManifest = manifest;
    QString abortErr;
    QVERIFY(!wv::PackageAnalyzer::analyze(
        debPath, &abortedManifest, &abortErr,
        [&](const wv::AnalyzeProgress &ap) {
            if (ap.stage == QLatin1String("control") || ap.stage == QLatin1String("scanning")) {
                abortFlag.store(true);
            }
        },
        &abortFlag));
    QVERIFY(abortedManifest.entries.isEmpty());
    QVERIFY2(abortErr.contains(QStringLiteral("cancel"), Qt::CaseInsensitive), qPrintable(abortErr));

    // 3. PreparedPackage reuses precomputedManifest, reports unpack progress, and hits cache on second acquire
    QTemporaryDir cacheTd;
    QVERIFY(cacheTd.isValid());
    QStringList prep1Stages;
    wv::PreparedPackage pkg1;
    QVERIFY2(wv::PreparedPackage::acquire(
                 debPath, &pkg1, &err, cacheTd.path(),
                 [&](const wv::AnalyzeProgress &ap) { prep1Stages.append(ap.stage); },
                 nullptr, &manifest),
             qPrintable(err));
    QVERIFY(!pkg1.fromCache);
    QVERIFY(QFileInfo(pkg1.readOnlyRootfsDir).isDir());
    QVERIFY(prep1Stages.contains(QStringLiteral("parse_cached")));
    QVERIFY(prep1Stages.contains(QStringLiteral("unpacking")));

    QStringList prep2Stages;
    wv::PreparedPackage pkg2;
    QVERIFY2(wv::PreparedPackage::acquire(
                 debPath, &pkg2, &err, cacheTd.path(),
                 [&](const wv::AnalyzeProgress &ap) { prep2Stages.append(ap.stage); },
                 nullptr, &manifest),
             qPrintable(err));
    QVERIFY(pkg2.fromCache);
    QCOMPARE(pkg2.readOnlyRootfsDir, pkg1.readOnlyRootfsDir);
    QVERIFY(prep2Stages.contains(QStringLiteral("unpack_cache")));

    // 4. Detect Wine NTFS reparse-point placeholders stripped of user.WINEREPARSE xattr by dpkg-deb
    QTemporaryDir reparseTd;
    QVERIFY(reparseTd.isValid());
    const QString stage = reparseTd.filePath(QStringLiteral("stage"));
    QDir().mkpath(stage + QStringLiteral("/DEBIAN"));
    QDir().mkpath(stage + QStringLiteral("/usr/share/applications"));
    QDir().mkpath(stage + QStringLiteral("/opt/exeharbor-apps/reparse-demo/bin"));
    QDir().mkpath(stage + QStringLiteral("/opt/exeharbor-apps/reparse-demo/template/c1/drive_c/Program Files/Office"));
    {
        QFile ctrl(stage + QStringLiteral("/DEBIAN/control"));
        QVERIFY(ctrl.open(QIODevice::WriteOnly));
        ctrl.write("Package: reparse-demo\nVersion: 1.0\nArchitecture: amd64\nMaintainer: qa@local\nDescription: test\n");
    }
    {
        QFile sh(stage + QStringLiteral("/opt/exeharbor-apps/reparse-demo/bin/run"));
        QVERIFY(sh.open(QIODevice::WriteOnly));
        sh.write("#!/bin/sh\necho ok\n");
        sh.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
    }
    {
        QFile desk(stage + QStringLiteral("/usr/share/applications/reparse-demo.desktop"));
        QVERIFY(desk.open(QIODevice::WriteOnly));
        desk.write("[Desktop Entry]\nType=Application\nName=ReparseDemo\nExec=/opt/exeharbor-apps/reparse-demo/bin/run\n");
    }
    {
        // Zero-byte Wine NTFS reparse placeholder without user.WINEREPARSE xattr
        QFile rp(stage + QStringLiteral("/opt/exeharbor-apps/reparse-demo/template/c1/drive_c/Program Files/Office/AppvIsvSubsystems32.dll?"));
        QVERIFY(rp.open(QIODevice::WriteOnly));
    }
    const QString rpDeb = reparseTd.filePath(QStringLiteral("reparse_demo.deb"));
    QProcess dp;
    dp.start(QStringLiteral("dpkg-deb"), {QStringLiteral("--build"), stage, rpDeb});
    QVERIFY(dp.waitForFinished(15000) && dp.exitCode() == 0);

    wv::AppManifest rpManifest;
    QVERIFY2(wv::PackageAnalyzer::analyze(rpDeb, &rpManifest, &err), qPrintable(err));
    const QString joinedWarn = rpManifest.warnings.join(QLatin1Char('\n'));
    QVERIFY2(joinedWarn.contains(QStringLiteral("WINE_REPARSE_XATTR_MISSING")), qPrintable(joinedWarn));
    QVERIFY2(joinedWarn.contains(QStringLiteral("AppvIsvSubsystems32.dll?")), qPrintable(joinedWarn));
}

void TestAnalyzer::testArchProbeHost() {
    const wv::HostEnvironment env = wv::ArchProbe::probeHost();
    QVERIFY(!env.hostArch.isEmpty());
    QVERIFY(!env.kernelRelease.isEmpty());
    QVERIFY(env.totalMemoryMiB > 0);
}

QTEST_MAIN(TestAnalyzer)
#include "test_analyzer.moc"
