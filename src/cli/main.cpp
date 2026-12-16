#include "analyzer/package_analyzer.h"
#include "arch/arch_probe.h"

#include <QCoreApplication>
#include <QJsonDocument>
#include <QJsonObject>

#include <cstdio>

namespace {

void printUsage() {
    std::fputs(
        "WineVerity CLI v0.2.0\n"
        "Usage:\n"
        "  wineverity-cli --version\n"
        "  wineverity-cli probe-host\n"
        "  wineverity-cli analyze <path-to-deb|desktop|sh|exe>\n",
        stdout);
}

void printJson(const QJsonObject &obj) {
    const QByteArray bytes = QJsonDocument(obj).toJson(QJsonDocument::Indented);
    std::fwrite(bytes.constData(), 1, static_cast<size_t>(bytes.size()), stdout);
}

} // namespace

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("WineVerity"));
    app.setApplicationVersion(QStringLiteral("0.2.0"));

    const QStringList args = app.arguments();
    if (args.size() < 2 || args[1] == QLatin1String("-h") || args[1] == QLatin1String("--help")) {
        printUsage();
        return 0;
    }

    if (args[1] == QLatin1String("--version")) {
        std::printf("WineVerity %s\n", qPrintable(app.applicationVersion()));
        return 0;
    }

    if (args[1] == QLatin1String("probe-host")) {
        const wv::HostEnvironment env = wv::ArchProbe::probeHost();
        printJson(env.toJson());
        return 0;
    }

    if (args[1] == QLatin1String("analyze")) {
        if (args.size() < 3) {
            std::fputs("ERROR: analyze requires an input path\n", stderr);
            return 2;
        }
        wv::AppManifest manifest;
        QString err;
        if (!wv::PackageAnalyzer::analyze(args[2], &manifest, &err)) {
            printJson(QJsonObject{{"ok", false}, {"error", err}});
            return 1;
        }
        QJsonObject out = manifest.toJson();
        out.insert(QStringLiteral("ok"), true);
        printJson(out);
        return 0;
    }

    std::fprintf(stderr, "ERROR: unknown subcommand '%s'\n", qPrintable(args[1]));
    printUsage();
    return 2;
}
