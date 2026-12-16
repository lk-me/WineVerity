#pragma once

#include <QString>
#include <QStringList>

namespace wv {

struct DesktopEntryData {
    bool valid = false;
    QString error;
    QString name;
    QString rawExec;
    QString tryExec;
    QString workingDir;
    QString icon;
    QString appIdHint;
    QStringList categories;
    QStringList mimeTypes;
    bool terminal = false;
    bool dbusActivatable = false;
    QStringList execTokens;
};

class DesktopParser {
public:
    static DesktopEntryData parseFile(const QString &filePath);
    static DesktopEntryData parseContent(const QString &content);

    // Parses Freedesktop Exec= string according to specification (quotes, escapes, field codes).
    // Fails on malformed quotes or unknown field codes; never invokes a shell.
    static bool tokenizeExec(const QString &rawExec, QStringList *tokensOut, QString *errorOut);

    // Expands %f/%F/%u/%U/%% field codes into final argv preserving spaces and Unicode arguments.
    static bool expandExecTokens(const QStringList &tokens,
                                 const QStringList &fileArgs,
                                 const QString &desktopName,
                                 const QString &desktopIcon,
                                 const QString &desktopLocation,
                                 QStringList *argvOut,
                                 QString *errorOut);
};

} // namespace wv
