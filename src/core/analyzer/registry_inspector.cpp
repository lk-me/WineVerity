#include "analyzer/registry_inspector.h"

#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>

namespace wv {

namespace {

QString unescapeWineReg(const QString &raw) {
    QString out;
    out.reserve(raw.size());
    for (int i = 0; i < raw.size(); ++i) {
        if (raw[i] == QLatin1Char('\\') && i + 1 < raw.size()) {
            const QChar next = raw[++i];
            if (next == QLatin1Char('n')) out.append(QLatin1Char('\n'));
            else if (next == QLatin1Char('r')) out.append(QLatin1Char('\r'));
            else if (next == QLatin1Char('t')) out.append(QLatin1Char('\t'));
            else out.append(next);
        } else {
            out.append(raw[i]);
        }
    }
    return out;
}

QString normWinPath(QString p) {
    p = p.trimmed();
    if (p.size() >= 2 && p.startsWith('"') && p.endsWith('"')) {
        p = p.mid(1, p.size() - 2);
    }
    p.replace('\\', '/');
    while (p.endsWith('/')) p.chop(1);
    return p.toLower();
}

} // namespace

RegistryUninstallInfo RegistryInspector::extractUninstallInfo(const QString &prefixDir,
                                                              const QString &winEntryPath,
                                                              const QString &workRel,
                                                              const QString &hintName) {
    RegistryUninstallInfo best;
    int bestScore = 0;

    const QString winEntry = normWinPath(winEntryPath);
    const QString winInstall = workRel.isEmpty()
        ? QString{}
        : normWinPath(QStringLiteral("c:/") + workRel);
    const QString exeFile = QFileInfo(winEntry).fileName().toLower();
    const QString wantedName = hintName.trimmed().toLower();

    static const QRegularExpression keyHeader(
        QStringLiteral(R"(^\[Software\\\\(?:Wow6432Node\\\\)?Microsoft\\\\Windows\\\\CurrentVersion\\\\Uninstall\\\\([^\]]+)\])"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression strVal(QStringLiteral(R"rx(^"([^"]+)"="(.*)"\s*$)rx"));

    for (const QString &relReg : {QStringLiteral("system.reg"), QStringLiteral("user.reg")}) {
        const QString fullPath = prefixDir + QLatin1Char('/') + relReg;
        QFile f(fullPath);
        if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) {
            continue;
        }
        bool inUninstall = false;
        RegistryUninstallInfo cur;
        cur.sourceFile = relReg;

        auto finish = [&] {
            if (!inUninstall || cur.displayName.isEmpty()) return;
            int score = 0;
            const QString loc = normWinPath(cur.installLocation);
            const QString icon = normWinPath(cur.displayIcon.section(',', 0, 0));
            if (!winEntry.isEmpty() && !icon.isEmpty() && icon == winEntry) score += 100;
            if (!winInstall.isEmpty() && !loc.isEmpty()) {
                if (loc == winInstall) score += 90;
                else if ((!winEntry.isEmpty() && winEntry.startsWith(loc + '/')) || loc.startsWith(winInstall + '/')) score += 65;
            }
            if (!exeFile.isEmpty() && icon.endsWith('/' + exeFile)) score += 40;
            if (!wantedName.isEmpty()) {
                const QString dn = cur.displayName.toLower();
                if (dn == wantedName) score += 50;
                else if (dn.contains(wantedName) || wantedName.contains(dn)) score += 25;
            }
            if (score > bestScore && score >= 40) {
                bestScore = score;
                best = cur;
                best.found = true;
            }
        };

        while (!f.atEnd()) {
            const QString line = QString::fromUtf8(f.readLine()).trimmed();
            if (line.startsWith('[')) {
                finish();
                cur = RegistryUninstallInfo{};
                cur.sourceFile = relReg;
                inUninstall = keyHeader.match(line).hasMatch();
                continue;
            }
            if (!inUninstall) continue;
            const auto m = strVal.match(line);
            if (!m.hasMatch()) continue;
            const QString k = m.captured(1);
            const QString v = unescapeWineReg(m.captured(2)).trimmed();
            if (k.compare(QLatin1String("DisplayName"), Qt::CaseInsensitive) == 0) cur.displayName = v;
            else if (k.compare(QLatin1String("DisplayVersion"), Qt::CaseInsensitive) == 0) cur.displayVersion = v;
            else if (k.compare(QLatin1String("Publisher"), Qt::CaseInsensitive) == 0) cur.publisher = v;
            else if (k.compare(QLatin1String("InstallLocation"), Qt::CaseInsensitive) == 0) cur.installLocation = v;
            else if (k.compare(QLatin1String("DisplayIcon"), Qt::CaseInsensitive) == 0) cur.displayIcon = v;
            else if (k.compare(QLatin1String("URLInfoAbout"), Qt::CaseInsensitive) == 0) cur.urlInfoAbout = v;
            else if (k.compare(QLatin1String("HelpLink"), Qt::CaseInsensitive) == 0 && cur.urlInfoAbout.isEmpty()) cur.urlInfoAbout = v;
        }
        finish();
    }
    return best;
}

} // namespace wv
