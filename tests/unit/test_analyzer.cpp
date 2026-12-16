#include "analyzer/desktop_parser.h"
#include "analyzer/package_analyzer.h"
#include "arch/arch_probe.h"

#include <QtTest/QtTest>
#include <QDir>
#include <QFileInfo>
#include <QProcess>

class TestAnalyzer : public QObject {
    Q_OBJECT

private slots:
    void testDesktopExecExpansionA02();
    void testDesktopExecRejectsUnknownFieldCode();
    void testAnalyzeExeHarborLayoutsA01A02A03();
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

void TestAnalyzer::testArchProbeHost() {
    const wv::HostEnvironment env = wv::ArchProbe::probeHost();
    QVERIFY(!env.hostArch.isEmpty());
    QVERIFY(!env.kernelRelease.isEmpty());
    QVERIFY(env.totalMemoryMiB > 0);
}

QTEST_MAIN(TestAnalyzer)
#include "test_analyzer.moc"
