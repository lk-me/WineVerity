#include "analyzer/desktop_parser.h"

#include <QFile>
#include <QSet>

namespace wv {

namespace {

QString unescapeDesktopValue(const QString &raw) {
    QString out;
    out.reserve(raw.size());
    for (int i = 0; i < raw.size(); ++i) {
        if (raw[i] == QLatin1Char('\\') && i + 1 < raw.size()) {
            const QChar next = raw[++i];
            switch (next.unicode()) {
            case 's': out.append(QLatin1Char(' ')); break;
            case 'n': out.append(QLatin1Char('\n')); break;
            case 't': out.append(QLatin1Char('\t')); break;
            case 'r': out.append(QLatin1Char('\r')); break;
            case '\\': out.append(QLatin1Char('\\')); break;
            default:
                out.append(QLatin1Char('\\'));
                out.append(next);
                break;
            }
        } else {
            out.append(raw[i]);
        }
    }
    return out;
}

bool isKnownFieldCode(QChar ch) {
    static const QString kKnown = QStringLiteral("fFuUdDnNickvm%");
    return kKnown.contains(ch);
}

bool validateTokenFieldCodes(const QString &tok, QString *errorOut) {
    for (int i = 0; i < tok.size(); ++i) {
        if (tok[i] == QLatin1Char('%')) {
            if (i + 1 >= tok.size()) {
                if (errorOut) *errorOut = QStringLiteral("Trailing lone '%' in Exec field");
                return false;
            }
            const QChar code = tok[i + 1];
            if (!isKnownFieldCode(code)) {
                if (errorOut) *errorOut = QStringLiteral("Unknown Freedesktop Exec field code '%%1'").arg(code);
                return false;
            }
            ++i;
        }
    }
    return true;
}

} // namespace

bool DesktopParser::tokenizeExec(const QString &rawExec, QStringList *tokensOut, QString *errorOut) {
    if (tokensOut) tokensOut->clear();
    if (errorOut) errorOut->clear();

    const QString s = rawExec.trimmed();
    if (s.isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("Empty Exec field");
        return false;
    }

    QStringList tokens;
    QString cur;
    bool inQuote = false;
    bool hasToken = false;

    for (int i = 0; i < s.size(); ++i) {
        const QChar c = s[i];
        if (inQuote) {
            if (c == QLatin1Char('"')) {
                inQuote = false;
            } else if (c == QLatin1Char('\\')) {
                if (i + 1 >= s.size()) {
                    if (errorOut) *errorOut = QStringLiteral("Unterminated escape inside quoted Exec argument");
                    return false;
                }
                const QChar next = s[++i];
                if (next == QLatin1Char('"') || next == QLatin1Char('`')
                    || next == QLatin1Char('$') || next == QLatin1Char('\\')) {
                    cur.append(next);
                } else {
                    cur.append(QLatin1Char('\\'));
                    cur.append(next);
                }
            } else {
                cur.append(c);
            }
        } else {
            if (c.isSpace()) {
                if (hasToken) {
                    tokens.append(cur);
                    cur.clear();
                    hasToken = false;
                }
            } else if (c == QLatin1Char('"')) {
                inQuote = true;
                hasToken = true;
            } else if (c == QLatin1Char('\\')) {
                hasToken = true;
                if (i + 1 < s.size()) {
                    cur.append(s[++i]);
                } else {
                    cur.append(c);
                }
            } else {
                hasToken = true;
                cur.append(c);
            }
        }
    }

    if (inQuote) {
        if (errorOut) *errorOut = QStringLiteral("Unterminated double quote in Exec field");
        return false;
    }
    if (hasToken) {
        tokens.append(cur);
    }
    if (tokens.isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("No executable token parsed from Exec field");
        return false;
    }

    for (const QString &tok : tokens) {
        if (!validateTokenFieldCodes(tok, errorOut)) {
            return false;
        }
    }

    if (tokensOut) *tokensOut = tokens;
    return true;
}

bool DesktopParser::expandExecTokens(const QStringList &tokens,
                                     const QStringList &fileArgs,
                                     const QString &desktopName,
                                     const QString &desktopIcon,
                                     const QString &desktopLocation,
                                     QStringList *argvOut,
                                     QString *errorOut) {
    if (argvOut) argvOut->clear();
    if (errorOut) errorOut->clear();
    if (tokens.isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("Empty Exec token list");
        return false;
    }

    QStringList out;
    for (int idx = 0; idx < tokens.size(); ++idx) {
        const QString &tok = tokens[idx];
        if (!validateTokenFieldCodes(tok, errorOut)) {
            return false;
        }
        // Standalone multi-arg placeholders
        if (tok == QLatin1String("%F") || tok == QLatin1String("%U")) {
            for (const QString &fa : fileArgs) {
                out.append(fa);
            }
            continue;
        }
        if (tok == QLatin1String("%f") || tok == QLatin1String("%u")) {
            if (!fileArgs.isEmpty()) {
                out.append(fileArgs.first());
            }
            continue;
        }
        if (tok == QLatin1String("%i")) {
            if (!desktopIcon.isEmpty()) {
                out.append(QStringLiteral("--icon"));
                out.append(desktopIcon);
            }
            continue;
        }
        if (tok == QLatin1String("%c")) {
            out.append(desktopName);
            continue;
        }
        if (tok == QLatin1String("%k")) {
            out.append(desktopLocation);
            continue;
        }
        // Deprecated single-token codes removed per Freedesktop spec
        if (tok == QLatin1String("%d") || tok == QLatin1String("%D")
            || tok == QLatin1String("%n") || tok == QLatin1String("%N")
            || tok == QLatin1String("%v") || tok == QLatin1String("%m")) {
            continue;
        }

        // Inline substitution (e.g. %% or embedded %f/%c)
        QString expanded;
        expanded.reserve(tok.size());
        for (int i = 0; i < tok.size(); ++i) {
            if (tok[i] == QLatin1Char('%') && i + 1 < tok.size()) {
                const QChar code = tok[++i];
                if (code == QLatin1Char('%')) {
                    expanded.append(QLatin1Char('%'));
                } else if (code == QLatin1Char('f') || code == QLatin1Char('u')) {
                    if (!fileArgs.isEmpty()) expanded.append(fileArgs.first());
                } else if (code == QLatin1Char('c')) {
                    expanded.append(desktopName);
                } else if (code == QLatin1Char('k')) {
                    expanded.append(desktopLocation);
                } else if (code == QLatin1Char('F') || code == QLatin1Char('U')) {
                    if (errorOut) *errorOut = QStringLiteral("Multi-arg field code '%%1' cannot be embedded inside a token").arg(code);
                    return false;
                }
            } else {
                expanded.append(tok[i]);
            }
        }
        out.append(expanded);
    }

    if (out.isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("Expanded argv is empty");
        return false;
    }
    if (argvOut) *argvOut = out;
    return true;
}

DesktopEntryData DesktopParser::parseContent(const QString &content) {
    DesktopEntryData data;
    bool inMainGroup = false;
    bool foundMainGroup = false;
    QString typeVal;
    QString localizedName;

    const QStringList lines = content.split('\n');
    for (QString line : lines) {
        line = line.trimmed();
        if (line.isEmpty() || line.startsWith('#')) {
            continue;
        }
        if (line.startsWith('[') && line.endsWith(']')) {
            const QString grp = line.mid(1, line.size() - 2).trimmed();
            inMainGroup = (grp == QLatin1String("Desktop Entry"));
            if (inMainGroup) foundMainGroup = true;
            continue;
        }
        if (!inMainGroup) continue;

        const int eq = line.indexOf('=');
        if (eq <= 0) continue;
        const QString key = line.left(eq).trimmed();
        const QString val = unescapeDesktopValue(line.mid(eq + 1).trimmed());

        if (key == QLatin1String("Type")) typeVal = val;
        else if (key == QLatin1String("Name")) data.name = val;
        else if (key == QLatin1String("Name[zh_CN]")) localizedName = val;
        else if (key == QLatin1String("Exec")) data.rawExec = val;
        else if (key == QLatin1String("TryExec")) data.tryExec = val;
        else if (key == QLatin1String("Path")) data.workingDir = val;
        else if (key == QLatin1String("Icon")) data.icon = val;
        else if (key == QLatin1String("X-EXE-Manager-AppId")) data.appIdHint = val;
        else if (key == QLatin1String("Terminal")) data.terminal = (val.compare(QLatin1String("true"), Qt::CaseInsensitive) == 0);
        else if (key == QLatin1String("DBusActivatable")) data.dbusActivatable = (val.compare(QLatin1String("true"), Qt::CaseInsensitive) == 0);
        else if (key == QLatin1String("Categories")) {
            data.categories.clear();
            for (const QString &item : val.split(';')) {
                const QString t = item.trimmed();
                if (!t.isEmpty()) data.categories.append(t);
            }
        } else if (key == QLatin1String("MimeType")) {
            data.mimeTypes.clear();
            for (const QString &item : val.split(';')) {
                const QString t = item.trimmed();
                if (!t.isEmpty()) data.mimeTypes.append(t);
            }
        }
    }

    if (!foundMainGroup) {
        data.error = QStringLiteral("Missing [Desktop Entry] section");
        return data;
    }
    if (!typeVal.isEmpty() && typeVal != QLatin1String("Application")) {
        data.error = QStringLiteral("Unsupported Desktop Entry Type=%1").arg(typeVal);
        return data;
    }
    if (data.name.isEmpty() && !localizedName.isEmpty()) {
        data.name = localizedName;
    }

    QString tokErr;
    if (!tokenizeExec(data.rawExec, &data.execTokens, &tokErr)) {
        data.error = tokErr;
        return data;
    }

    data.valid = true;
    return data;
}

DesktopEntryData DesktopParser::parseFile(const QString &filePath) {
    DesktopEntryData data;
    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) {
        data.error = QStringLiteral("Unable to open desktop file: %1").arg(filePath);
        return data;
    }
    return parseContent(QString::fromUtf8(f.readAll()));
}

} // namespace wv
