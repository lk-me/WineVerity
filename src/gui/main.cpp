#include "main_window.h"

#include "i18n/i18n.h"

#include <QApplication>
#include <QStringList>

#include <cstdio>

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("WineVerity"));
    app.setApplicationVersion(QStringLiteral("0.2.0"));

    const QStringList args = app.arguments();
    if (args.contains(QStringLiteral("--version"))) {
        std::printf("WineVerity %s\n", qPrintable(app.applicationVersion()));
        return 0;
    }

    QString langArg;
    QString inputArg;
    for (int i = 1; i < args.size(); ++i) {
        if (args[i] == QLatin1String("--lang") && i + 1 < args.size()) {
            langArg = args[++i];
        } else if (!args[i].startsWith('-')) {
            inputArg = args[i];
        }
    }
    if (!langArg.isEmpty()) {
        wv::I18n::instance().setLanguageByCode(langArg);
    }

    wv::MainWindow win;
    if (!inputArg.isEmpty()) {
        (void)win.analyzeInputPath(inputArg);
    }
    win.show();
    return app.exec();
}
