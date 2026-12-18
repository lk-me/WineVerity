#include "main_window.h"

#include "i18n/i18n.h"
#include "theme/app_icon.h"
#include "theme/apple_theme.h"

#include <QApplication>
#include <QDir>
#include <QFileInfo>
#include <QStringList>

#include <cstdio>

int main(int argc, char **argv) {
    QCoreApplication::setAttribute(Qt::AA_EnableHighDpiScaling);
    QCoreApplication::setAttribute(Qt::AA_UseHighDpiPixmaps);

    QApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("WineVerity"));
    app.setApplicationDisplayName(QStringLiteral("WineVerity"));
    app.setApplicationVersion(QStringLiteral("0.2.0"));
    app.setOrganizationName(QStringLiteral("WineVerity"));
    app.setDesktopFileName(QStringLiteral("wineverity"));
    app.setFont(wv::AppleTheme::preferredFont(10));
    app.setWindowIcon(wv::AppIcon::applicationIcon());

    const QStringList args = app.arguments();
    if (args.contains(QStringLiteral("--version"))) {
        std::printf("WineVerity %s\n", qPrintable(app.applicationVersion()));
        return 0;
    }

    // Headless icon generator mode: wineverity --export-icon <size> <output.png>
    const int exportIdx = args.indexOf(QStringLiteral("--export-icon"));
    if (exportIdx >= 0) {
        if (exportIdx + 2 >= args.size()) {
            std::fputs("Usage: wineverity --export-icon <size_px> <output.png>\n", stderr);
            return 2;
        }
        bool ok = false;
        const int sz = args[exportIdx + 1].toInt(&ok);
        const QString outPath = args[exportIdx + 2];
        if (!ok || sz < 16 || sz > 1024 || outPath.isEmpty()) {
            std::fputs("Invalid --export-icon arguments (size must be 16..1024)\n", stderr);
            return 2;
        }
        QDir().mkpath(QFileInfo(outPath).absolutePath());
        const QImage img = wv::AppIcon::renderImage(sz);
        if (!img.save(outPath, "PNG")) {
            std::fprintf(stderr, "Failed to save icon PNG to %s\n", qPrintable(outPath));
            return 1;
        }
        return 0;
    }

    QString langArg;
    QString themeArg;
    QString inputArg;
    for (int i = 1; i < args.size(); ++i) {
        if (args[i] == QLatin1String("--lang") && i + 1 < args.size()) {
            langArg = args[++i];
        } else if (args[i] == QLatin1String("--theme") && i + 1 < args.size()) {
            themeArg = args[++i].trimmed().toLower();
        } else if (!args[i].startsWith('-')) {
            inputArg = args[i];
        }
    }
    if (!langArg.isEmpty()) {
        wv::I18n::instance().setLanguageByCode(langArg);
    }
    if (themeArg == QLatin1String("dark")) {
        wv::AppleTheme::instance().setAppearance(wv::AppleAppearance::Dark);
    } else if (themeArg == QLatin1String("light")) {
        wv::AppleTheme::instance().setAppearance(wv::AppleAppearance::Light);
    }

    wv::MainWindow win;
    if (!inputArg.isEmpty()) {
        (void)win.analyzeInputPath(inputArg);
    }
    win.show();
    return app.exec();
}
