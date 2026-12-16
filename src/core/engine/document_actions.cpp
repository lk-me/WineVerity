#include "engine/document_actions.h"

#include "engine/gui_lifecycle.h"

#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>
#include <QThread>

#include <algorithm>

namespace wv {

namespace {

QStringList parseHotkeyParam(const QJsonObject &params, const QString &key, const QStringList &fallback) {
    if (!params.contains(key) || !params.value(key).isArray()) {
        return fallback;
    }
    QStringList out;
    for (const QJsonValue &v : params.value(key).toArray()) {
        if (v.isString() && !v.toString().trimmed().isEmpty()) {
            out.append(v.toString().trimmed());
        }
    }
    return out.isEmpty() ? fallback : out;
}

bool computeSha256(const QString &filePath, QString *shaOut, qint64 *sizeOut) {
    if (shaOut) shaOut->clear();
    if (sizeOut) *sizeOut = 0;
    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly)) return false;
    QCryptographicHash h(QCryptographicHash::Sha256);
    if (!h.addData(&f)) return false;
    if (shaOut) *shaOut = QString::fromLatin1(h.result().toHex());
    if (sizeOut) *sizeOut = f.size();
    return true;
}

QString decodeXmlEntities(QString text) {
    // Handle numeric entities first (&#xHHHH; and &#DDDD;)
    static const QRegularExpression hexRe(QStringLiteral("&#x([0-9A-Fa-f]+);"));
    QRegularExpressionMatchIterator itHex = hexRe.globalMatch(text);
    QList<QRegularExpressionMatch> hexMatches;
    while (itHex.hasNext()) hexMatches.append(itHex.next());
    for (int i = hexMatches.size() - 1; i >= 0; --i) {
        bool ok = false;
        const uint cp = hexMatches[i].captured(1).toUInt(&ok, 16);
        if (ok && cp > 0 && cp <= 0x10ffffu) {
            text.replace(hexMatches[i].capturedStart(), hexMatches[i].capturedLength(),
                         QString::fromUcs4(&cp, 1));
        }
    }

    static const QRegularExpression decRe(QStringLiteral("&#([0-9]+);"));
    QRegularExpressionMatchIterator itDec = decRe.globalMatch(text);
    QList<QRegularExpressionMatch> decMatches;
    while (itDec.hasNext()) decMatches.append(itDec.next());
    for (int i = decMatches.size() - 1; i >= 0; --i) {
        bool ok = false;
        const uint cp = decMatches[i].captured(1).toUInt(&ok, 10);
        if (ok && cp > 0 && cp <= 0x10ffffu) {
            text.replace(decMatches[i].capturedStart(), decMatches[i].capturedLength(),
                         QString::fromUcs4(&cp, 1));
        }
    }

    text.replace(QStringLiteral("&lt;"), QStringLiteral("<"));
    text.replace(QStringLiteral("&gt;"), QStringLiteral(">"));
    text.replace(QStringLiteral("&quot;"), QStringLiteral("\""));
    text.replace(QStringLiteral("&apos;"), QStringLiteral("'"));
    text.replace(QStringLiteral("&amp;"), QStringLiteral("&"));
    return text;
}

QString stripXmlTagsToText(const QByteArray &xmlBytes) {
    QString s = QString::fromUtf8(xmlBytes);
    // Insert newline at paragraph/row boundaries so adjacent runs keep readable separation
    s.replace(QRegularExpression(QStringLiteral("</(w:p|text:p|a:p|si|p|tr|div)>")), QStringLiteral("\n"));
    s.remove(QRegularExpression(QStringLiteral("<[^>]+>")));
    return decodeXmlEntities(s);
}

QString decodeRtfToText(const QByteArray &raw) {
    const QString s = QString::fromUtf8(raw);
    QString out;
    out.reserve(s.size());
    int i = 0;
    const int n = s.size();
    while (i < n) {
        const QChar c = s.at(i);
        if (c == QLatin1Char('{') || c == QLatin1Char('}')) {
            ++i;
            continue;
        }
        if (c == QLatin1Char('\\')) {
            if (i + 1 >= n) break;
            const QChar next = s.at(i + 1);
            if (next == QLatin1Char('\\') || next == QLatin1Char('{') || next == QLatin1Char('}')) {
                out.append(next);
                i += 2;
                continue;
            }
            if (next == QLatin1Char('u') && i + 2 < n && (s.at(i + 2).isDigit() || s.at(i + 2) == QLatin1Char('-'))) {
                int j = i + 2;
                if (s.at(j) == QLatin1Char('-')) ++j;
                while (j < n && s.at(j).isDigit()) ++j;
                bool ok = false;
                const int code = s.mid(i + 2, j - (i + 2)).toInt(&ok);
                if (ok) {
                    const quint16 u16 = static_cast<quint16>(code < 0 ? code + 65536 : code);
                    out.append(QChar(u16));
                }
                i = j;
                if (i < n && s.at(i) == QLatin1Char(' ')) ++i;
                if (i < n && s.at(i) == QLatin1Char('?')) ++i; // skip ANSI replacement char
                continue;
            }
            // Skip control word
            int j = i + 1;
            while (j < n && (s.at(j).isLetterOrNumber() || s.at(j) == QLatin1Char('-'))) ++j;
            if (j < n && s.at(j) == QLatin1Char(' ')) ++j;
            i = j;
            continue;
        }
        out.append(c);
        ++i;
    }
    return out;
}

bool extractZipXmlEntries(const QString &filePath,
                          const QStringList &entryPatterns,
                          QString *textOut,
                          QString *errorOut) {
    if (textOut) textOut->clear();
    if (errorOut) errorOut->clear();

    const QString unzipBin = QStandardPaths::findExecutable(QStringLiteral("unzip"));
    if (unzipBin.isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("unzip executable not found for OOXML/ODF text extraction");
        return false;
    }

    // List archive entries first so we don't blindly fail on optional parts
    QProcess listProc;
    listProc.start(unzipBin, {QStringLiteral("-Z1"), filePath});
    if (!listProc.waitForStarted(3000) || !listProc.waitForFinished(10000) || listProc.exitCode() != 0) {
        if (listProc.state() != QProcess::NotRunning) {
            listProc.kill();
            listProc.waitForFinished(1000);
        }
        if (errorOut) *errorOut = QStringLiteral("File is not a valid ZIP/OOXML container: %1").arg(filePath);
        return false;
    }
    const QStringList allEntries = QString::fromUtf8(listProc.readAllStandardOutput())
                                       .split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    QStringList matched;
    for (const QString &entry : allEntries) {
        const QString trimmed = entry.trimmed();
        for (const QString &pat : entryPatterns) {
            if (trimmed == pat || (pat.endsWith(QLatin1String("*")) && trimmed.startsWith(pat.left(pat.size() - 1)))) {
                matched.append(trimmed);
                break;
            }
        }
    }
    if (matched.isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("No readable XML document payload found inside %1").arg(filePath);
        return false;
    }

    QString combined;
    static constexpr qint64 kMaxExtractBytes = 16 * 1024 * 1024;
    qint64 totalBytes = 0;
    for (const QString &entry : matched) {
        QProcess p;
        p.start(unzipBin, {QStringLiteral("-p"), filePath, entry});
        if (!p.waitForStarted(3000) || !p.waitForFinished(10000) || p.exitCode() != 0) {
            if (p.state() != QProcess::NotRunning) {
                p.kill();
                p.waitForFinished(1000);
            }
            continue;
        }
        const QByteArray bytes = p.readAllStandardOutput();
        totalBytes += bytes.size();
        if (totalBytes > kMaxExtractBytes) {
            if (errorOut) *errorOut = QStringLiteral("Extracted XML exceeded safety limit (16 MiB)");
            return false;
        }
        combined += stripXmlTagsToText(bytes);
        combined += QLatin1Char('\n');
    }
    if (textOut) *textOut = combined;
    return true;
}

bool waitForStableFile(const QString &filePath,
                       int timeoutMs,
                       const RunSession &session,
                       qint64 *sizeOut) {
    if (sizeOut) *sizeOut = 0;
    QElapsedTimer timer;
    timer.start();
    qint64 lastSize = -1;
    int stableTicks = 0;
    while (timer.elapsed() < timeoutMs) {
        if (session.isCancelled()) return false;
        const QFileInfo fi(filePath);
        if (fi.exists() && fi.isFile() && fi.size() > 0) {
            const qint64 sz = fi.size();
            if (sz == lastSize) {
                stableTicks += 1;
                if (stableTicks >= 2) {
                    if (sizeOut) *sizeOut = sz;
                    return true;
                }
            } else {
                lastSize = sz;
                stableTicks = 0;
            }
        }
        QThread::msleep(100);
    }
    const QFileInfo fi(filePath);
    if (fi.exists() && fi.isFile() && fi.size() > 0) {
        if (sizeOut) *sizeOut = fi.size();
        return true;
    }
    return false;
}

quint64 findNewDialogWindow(IDisplayDriver *display, const QSet<quint64> &beforeIds, quint64 mainWinId) {
    if (!display) return 0;
    const QList<WindowInfo> wins = display->listWindows();
    for (const WindowInfo &w : wins) {
        if (w.windowId != 0 && w.windowId != mainWinId && !beforeIds.contains(w.windowId)) {
            return w.windowId;
        }
    }
    return 0;
}

QSet<quint64> snapshotWindowIds(IDisplayDriver *display) {
    QSet<quint64> ids;
    if (!display) return ids;
    for (const WindowInfo &w : display->listWindows()) {
        if (w.windowId != 0) ids.insert(w.windowId);
    }
    return ids;
}

StepResult executeSaveDocument(const StepSpec &step,
                               StepExecutionContext &ctx,
                               RunSession &session,
                               RunRecorder &recorder) {
    StepResult sr;
    const QString filename = step.params.value(QLatin1String("filename")).toString().trimmed();
    const int timeoutMs = step.params.value(QLatin1String("timeout_ms")).toInt(15000);
    const bool forceDialog = step.params.value(QLatin1String("use_save_dialog")).toBool(false);
    const QStringList saveHotkey = parseHotkeyParam(
        step.params, QStringLiteral("save_hotkey"), {QStringLiteral("Ctrl"), QStringLiteral("S")});
    sr.expected = QStringLiteral("Save non-empty document '%1' into isolated task docs directory").arg(filename);

    QString targetPath, pathErr;
    if (!DocumentActions::resolveSafeTaskFile(session.taskDocsDir(), filename, &targetPath, &pathErr)) {
        sr.outcome = StepOutcome::Fail;
        sr.reasonCode = QStringLiteral("INVALID_TASK_PATH");
        sr.observed = pathErr;
        return sr;
    }

    // Remove any stale file before triggering save so old artifacts can never fake a pass
    if (QFileInfo::exists(targetPath)) {
        QFile::remove(targetPath);
    }

    IDisplayDriver *display = session.display();
    if (!display || !session.mainWindowReady || session.mainWindow.windowId == 0) {
        sr.outcome = StepOutcome::Blocked;
        sr.reasonCode = QStringLiteral("TARGET_WINDOW_MISSING");
        sr.observed = QStringLiteral("Main window not ready for save_document_to_task_dir");
        return sr;
    }

    const QSet<quint64> beforeWins = snapshotWindowIds(display);
    const KeyComboResult combo = display->sendKeyCombo(
        saveHotkey, session.mainWindow.windowId, session.options().cancelFlag);
    if (!combo.ok) {
        if (combo.reasonCode == QLatin1String("CANCELLED")) {
            session.result().runStatus = RunStatus::Cancelled;
            sr.outcome = StepOutcome::Cancelled;
            sr.reasonCode = QStringLiteral("CANCELLED");
            sr.observed = combo.detail;
            return sr;
        }
        sr.outcome = StepOutcome::Blocked;
        sr.reasonCode = combo.reasonCode;
        sr.observed = combo.detail;
        return sr;
    }

    // Give direct-save apps a brief window to write directly to WV_TASK_DOCS_DIR/<filename>;
    // if a Save-As dialog opens (or use_save_dialog=true), type the full Windows path and press Return.
    QElapsedTimer waitTimer;
    waitTimer.start();
    bool dialogSubmitted = false;
    qint64 finalSize = 0;

    while (waitTimer.elapsed() < timeoutMs) {
        if (session.isCancelled()) {
            session.result().runStatus = RunStatus::Cancelled;
            sr.outcome = StepOutcome::Cancelled;
            sr.reasonCode = QStringLiteral("CANCELLED");
            sr.observed = QStringLiteral("Cancelled while waiting for document save");
            return sr;
        }
        if (waitForStableFile(targetPath, 250, session, &finalSize)) {
            break;
        }
        if (!dialogSubmitted && (forceDialog || waitTimer.elapsed() >= 600)) {
            const quint64 dlgId = findNewDialogWindow(display, beforeWins, session.mainWindow.windowId);
            if (dlgId != 0 || forceDialog) {
                const QString winPath = DocumentActions::toWineWindowsPath(targetPath);
                const quint64 targetId = (dlgId != 0) ? dlgId : display->activeWindow();
                (void)display->sendText(winPath, targetId, session.options().cancelFlag);
                QThread::msleep(80);
                (void)display->sendKeyCombo({QStringLiteral("Return")}, targetId, session.options().cancelFlag);
                dialogSubmitted = true;
            }
        }
    }

    if (finalSize <= 0) {
        const QImage failImg = display->captureWindow(session.mainWindow.windowId);
        const QString ev = recorder.saveScreenshot(
            QStringLiteral("%1_%2_save_failed.png").arg(ctx.caseId, step.id), failImg);
        if (!ev.isEmpty()) {
            sr.evidencePaths.append(ev);
            ctx.caseEvidence.append(ev);
        }
        sr.outcome = StepOutcome::Fail;
        sr.reasonCode = QStringLiteral("DOCUMENT_SAVE_FAILED");
        sr.observed = QStringLiteral("Document '%1' did not appear or remained empty within %2 ms")
                          .arg(filename)
                          .arg(timeoutMs);
        return sr;
    }

    QString sha;
    qint64 bytes = 0;
    (void)computeSha256(targetPath, &sha, &bytes);
    ctx.activeDocumentPath = targetPath;
    ctx.lastDocumentFilename = filename;
    session.satisfiedPreconditions.insert(QStringLiteral("NEW_DOC_OPENED"));

    sr.outcome = StepOutcome::Pass;
    sr.observed = QStringLiteral("Saved '%1' (%2 bytes, sha256=%3, dialog=%4)")
                      .arg(filename)
                      .arg(bytes)
                      .arg(sha.left(16), dialogSubmitted ? QStringLiteral("true") : QStringLiteral("false"));
    return sr;
}

StepResult executeCloseAndReopen(const StepSpec &step,
                                 StepExecutionContext &ctx,
                                 RunSession &session,
                                 RunRecorder &recorder) {
    StepResult sr;
    const QString filename = step.params.value(QLatin1String("filename")).toString().trimmed();
    const int timeoutMs = step.params.value(QLatin1String("timeout_ms")).toInt(15000);
    const QString reopenMode = step.params.value(QLatin1String("reopen_mode")).toString(QStringLiteral("hotkey"));
    const QStringList closeHotkey = parseHotkeyParam(
        step.params, QStringLiteral("close_hotkey"), {QStringLiteral("Ctrl"), QStringLiteral("W")});
    const QStringList openHotkey = parseHotkeyParam(
        step.params, QStringLiteral("open_hotkey"), {QStringLiteral("Ctrl"), QStringLiteral("O")});
    sr.expected = QStringLiteral("Close and reopen saved document '%1'").arg(filename);

    QString targetPath, pathErr;
    if (!DocumentActions::resolveSafeTaskFile(session.taskDocsDir(), filename, &targetPath, &pathErr)) {
        sr.outcome = StepOutcome::Fail;
        sr.reasonCode = QStringLiteral("INVALID_TASK_PATH");
        sr.observed = pathErr;
        return sr;
    }
    if (!QFileInfo(targetPath).isFile() || QFileInfo(targetPath).size() <= 0) {
        sr.outcome = StepOutcome::Fail;
        sr.reasonCode = QStringLiteral("DOCUMENT_FILE_MISSING");
        sr.observed = QStringLiteral("Cannot reopen missing or empty document '%1'").arg(filename);
        return sr;
    }

    IDisplayDriver *display = session.display();
    if (!display || !session.mainWindowReady || session.mainWindow.windowId == 0) {
        sr.outcome = StepOutcome::Blocked;
        sr.reasonCode = QStringLiteral("TARGET_WINDOW_MISSING");
        sr.observed = QStringLiteral("Main window not ready for close_and_reopen_document");
        return sr;
    }

    const QSet<quint64> beforeWins = snapshotWindowIds(display);

    if (reopenMode == QLatin1String("relaunch")) {
        (void)display->closeWindow(session.mainWindow.windowId);
        QElapsedTimer closeTimer;
        closeTimer.start();
        while (closeTimer.elapsed() < std::min(timeoutMs / 2, 5000)) {
            if (session.appProcess().state() == QProcess::NotRunning) break;
            QThread::msleep(100);
        }
        LaunchCommand reopenCmd;
        QString cmdErr;
        if (!session.sandbox().buildLaunchCommand(session.result().manifest,
                                                  session.selectedEntry,
                                                  {targetPath},
                                                  display->displayName(),
                                                  display->xauthFile(),
                                                  &reopenCmd,
                                                  &cmdErr)) {
            sr.outcome = StepOutcome::Blocked;
            sr.reasonCode = QStringLiteral("RELAUNCH_BUILD_FAILED");
            sr.observed = cmdErr;
            return sr;
        }
        QProcess &proc = session.appProcess();
        if (proc.state() != QProcess::NotRunning) {
            proc.terminate();
            if (!proc.waitForFinished(2000)) {
                proc.kill();
                proc.waitForFinished(1000);
            }
        }
        proc.setProgram(reopenCmd.program);
        proc.setArguments(reopenCmd.arguments);
        proc.setWorkingDirectory(reopenCmd.workingDirectory);
        proc.setProcessEnvironment(reopenCmd.environment);
        proc.start();
        if (!proc.waitForStarted(5000)) {
            sr.outcome = StepOutcome::Fail;
            sr.reasonCode = QStringLiteral("REOPEN_LAUNCH_FAILED");
            sr.observed = QStringLiteral("Failed to relaunch application with document '%1'").arg(filename);
            return sr;
        }
        QElapsedTimer readyTimer;
        readyTimer.start();
        bool foundWin = false;
        while (readyTimer.elapsed() < timeoutMs) {
            if (session.isCancelled()) {
                session.result().runStatus = RunStatus::Cancelled;
                sr.outcome = StepOutcome::Cancelled;
                sr.reasonCode = QStringLiteral("CANCELLED");
                sr.observed = QStringLiteral("Cancelled while waiting for relaunched document window");
                return sr;
            }
            const QList<WindowInfo> wins = display->listWindows();
            for (const WindowInfo &w : wins) {
                if (w.geometry.width() >= 100 && w.geometry.height() >= 80) {
                    const QImage frame = display->captureWindow(w.windowId);
                    if (!IDisplayDriver::analyzeBlankness(frame).isBlank) {
                        session.mainWindow = w;
                        session.mainWindowReady = true;
                        foundWin = true;
                        break;
                    }
                }
            }
            if (foundWin) break;
            QThread::msleep(150);
        }
        if (!foundWin) {
            sr.outcome = StepOutcome::Fail;
            sr.reasonCode = QStringLiteral("REOPEN_WINDOW_TIMEOUT");
            sr.observed = QStringLiteral("Relaunched document window did not become ready within %1 ms").arg(timeoutMs);
            return sr;
        }
    } else {
        // Default hotkey close + open flow
        const KeyComboResult closeRes = display->sendKeyCombo(
            closeHotkey, session.mainWindow.windowId, session.options().cancelFlag);
        if (!closeRes.ok) {
            if (closeRes.reasonCode == QLatin1String("CANCELLED")) {
                session.result().runStatus = RunStatus::Cancelled;
                sr.outcome = StepOutcome::Cancelled;
                sr.reasonCode = QStringLiteral("CANCELLED");
                sr.observed = closeRes.detail;
                return sr;
            }
            sr.outcome = StepOutcome::Blocked;
            sr.reasonCode = closeRes.reasonCode;
            sr.observed = closeRes.detail;
            return sr;
        }
        QThread::msleep(250);

        const KeyComboResult openRes = display->sendKeyCombo(
            openHotkey, session.mainWindow.windowId, session.options().cancelFlag);
        if (!openRes.ok) {
            if (openRes.reasonCode == QLatin1String("CANCELLED")) {
                session.result().runStatus = RunStatus::Cancelled;
                sr.outcome = StepOutcome::Cancelled;
                sr.reasonCode = QStringLiteral("CANCELLED");
                sr.observed = openRes.detail;
                return sr;
            }
            sr.outcome = StepOutcome::Blocked;
            sr.reasonCode = openRes.reasonCode;
            sr.observed = openRes.detail;
            return sr;
        }
        QThread::msleep(350);

        // If an Open dialog appeared, feed the saved Windows path and confirm Return
        const quint64 dlgId = findNewDialogWindow(display, beforeWins, session.mainWindow.windowId);
        if (dlgId != 0) {
            const QString winPath = DocumentActions::toWineWindowsPath(targetPath);
            (void)display->sendText(winPath, dlgId, session.options().cancelFlag);
            QThread::msleep(80);
            (void)display->sendKeyCombo({QStringLiteral("Return")}, dlgId, session.options().cancelFlag);
            QThread::msleep(300);
        }
    }

    const QImage frame = display->captureWindow(session.mainWindow.windowId);
    const FrameBlankAnalysis blank = IDisplayDriver::analyzeBlankness(frame);
    const QString ev = recorder.saveScreenshot(
        QStringLiteral("%1_%2_reopened.png").arg(ctx.caseId, step.id), frame);
    if (!ev.isEmpty()) {
        sr.evidencePaths.append(ev);
        ctx.caseEvidence.append(ev);
    }

    if (!blank.valid || blank.isBlank) {
        sr.outcome = StepOutcome::Fail;
        sr.reasonCode = QStringLiteral("REOPEN_FRAME_BLANK");
        sr.observed = QStringLiteral("Window frame was blank after reopening '%1'").arg(filename);
        return sr;
    }

    ctx.activeDocumentPath = targetPath;
    ctx.lastDocumentFilename = filename;
    session.satisfiedPreconditions.insert(QStringLiteral("NEW_DOC_OPENED"));

    sr.outcome = StepOutcome::Pass;
    sr.observed = QStringLiteral("Closed and reopened '%1' (mode=%2, frame=%3x%4)")
                      .arg(filename, reopenMode)
                      .arg(frame.width())
                      .arg(frame.height());
    return sr;
}

StepResult executeAssertDocumentContainsToken(const StepSpec &step,
                                              StepExecutionContext &ctx,
                                              RunSession &session,
                                              RunRecorder &recorder) {
    StepResult sr;
    const QString tokenRef = step.params.value(QLatin1String("token_ref")).toString().trimmed();
    const QString explicitFilename = step.params.value(QLatin1String("filename")).toString().trimmed();
    const bool verifyUiReadback = step.params.value(QLatin1String("verify_ui_readback")).toBool(false);

    if (!ctx.boundStrings.contains(tokenRef) || ctx.boundStrings.value(tokenRef).isEmpty()) {
        sr.outcome = StepOutcome::Blocked;
        sr.reasonCode = QStringLiteral("UNBOUND_TOKEN_REF");
        sr.expected = QStringLiteral("Bound token reference '%1'").arg(tokenRef);
        sr.observed = QStringLiteral("Token reference '%1' was not bound by an earlier step").arg(tokenRef);
        return sr;
    }

    const QString expectedToken = ctx.boundStrings.value(tokenRef);
    sr.expected = QStringLiteral("Saved and reopened document contains unique token '%1'").arg(expectedToken);

    QString targetPath = ctx.activeDocumentPath;
    if (!explicitFilename.isEmpty()) {
        QString err;
        if (!DocumentActions::resolveSafeTaskFile(session.taskDocsDir(), explicitFilename, &targetPath, &err)) {
            sr.outcome = StepOutcome::Fail;
            sr.reasonCode = QStringLiteral("INVALID_TASK_PATH");
            sr.observed = err;
            return sr;
        }
    }
    if (targetPath.isEmpty() || !QFileInfo(targetPath).isFile()) {
        sr.assertionExecuted = true;
        sr.outcome = StepOutcome::Fail;
        sr.reasonCode = QStringLiteral("DOCUMENT_FILE_MISSING");
        sr.observed = QStringLiteral("No saved document file found to verify token '%1'").arg(expectedToken);
        return sr;
    }

    QString extractedText, rc, err;
    if (!DocumentActions::extractDocumentText(targetPath, &extractedText, &rc, &err)) {
        sr.outcome = StepOutcome::Blocked;
        sr.reasonCode = rc.isEmpty() ? QStringLiteral("DOCUMENT_READBACK_UNSUPPORTED") : rc;
        sr.observed = err;
        return sr;
    }

    QString sha;
    qint64 bytes = 0;
    (void)computeSha256(targetPath, &sha, &bytes);

    sr.assertionExecuted = true;
    if (!extractedText.contains(expectedToken)) {
        if (session.display() && session.mainWindow.windowId != 0) {
            const QString ev = recorder.saveScreenshot(
                QStringLiteral("%1_%2_token_mismatch.png").arg(ctx.caseId, step.id),
                session.display()->captureWindow(session.mainWindow.windowId));
            if (!ev.isEmpty()) {
                sr.evidencePaths.append(ev);
                ctx.caseEvidence.append(ev);
            }
        }
        sr.outcome = StepOutcome::Fail;
        sr.reasonCode = QStringLiteral("DOCUMENT_TOKEN_MISMATCH");
        sr.observed = QStringLiteral("Document '%1' (%2 bytes, sha256=%3) does not contain expected token '%4' (extracted_len=%5)")
                          .arg(QFileInfo(targetPath).fileName())
                          .arg(bytes)
                          .arg(sha.left(16), expectedToken)
                          .arg(extractedText.size());
        return sr;
    }

    QString uiReadbackNote = QStringLiteral("not_requested");
    if (verifyUiReadback) {
        IDisplayDriver *display = session.display();
        if (!display || !session.mainWindowReady || session.mainWindow.windowId == 0) {
            sr.outcome = StepOutcome::Blocked;
            sr.reasonCode = QStringLiteral("UI_READBACK_UNAVAILABLE");
            sr.observed = QStringLiteral("UI readback requested but main window is unavailable");
            return sr;
        }
        (void)display->setClipboardText(QString());
        const KeyComboResult selAll = display->sendKeyCombo(
            {QStringLiteral("Ctrl"), QStringLiteral("A")}, session.mainWindow.windowId, session.options().cancelFlag);
        QThread::msleep(60);
        const KeyComboResult copyRes = selAll.ok
            ? display->sendKeyCombo({QStringLiteral("Ctrl"), QStringLiteral("C")},
                                    session.mainWindow.windowId, session.options().cancelFlag)
            : KeyComboResult{};
        QThread::msleep(100);
        const QString clip = copyRes.ok ? display->getClipboardText() : QString();
        if (clip.isEmpty()) {
            sr.outcome = StepOutcome::Blocked;
            sr.reasonCode = QStringLiteral("UI_READBACK_UNAVAILABLE");
            sr.observed = QStringLiteral("File readback passed, but reopened UI clipboard readback returned empty text");
            return sr;
        }
        if (!clip.contains(expectedToken)) {
            sr.outcome = StepOutcome::Fail;
            sr.reasonCode = QStringLiteral("UI_READBACK_TOKEN_MISMATCH");
            sr.observed = QStringLiteral("File contained token, but reopened UI buffer did not contain '%1'").arg(expectedToken);
            return sr;
        }
        uiReadbackNote = QStringLiteral("verified");
    }

    sr.outcome = StepOutcome::Pass;
    sr.observed = QStringLiteral("Verified token '%1' in '%2' (%3 bytes, sha256=%4, ui_readback=%5)")
                      .arg(expectedToken, QFileInfo(targetPath).fileName())
                      .arg(bytes)
                      .arg(sha.left(16), uiReadbackNote);
    return sr;
}

StepResult executeExportSecondaryFormat(const StepSpec &step,
                                        StepExecutionContext &ctx,
                                        RunSession &session,
                                        RunRecorder &recorder) {
    StepResult sr;
    const QString fmt = step.params.value(QLatin1String("format")).toString().trimmed().toLower();
    const QString outName = step.params.value(QLatin1String("output_name")).toString().trimmed();
    const int timeoutMs = step.params.value(QLatin1String("timeout_ms")).toInt(20000);
    const QStringList exportHotkey = parseHotkeyParam(
        step.params, QStringLiteral("export_hotkey"), {QStringLiteral("Ctrl"), QStringLiteral("E")});
    sr.expected = QStringLiteral("Export secondary format '%1' to '%2'").arg(fmt, outName);

    QString targetPath, pathErr;
    if (!DocumentActions::resolveSafeTaskFile(session.taskDocsDir(), outName, &targetPath, &pathErr)) {
        sr.outcome = StepOutcome::Fail;
        sr.reasonCode = QStringLiteral("INVALID_TASK_PATH");
        sr.observed = pathErr;
        return sr;
    }
    if (QFileInfo::exists(targetPath)) {
        QFile::remove(targetPath);
    }

    IDisplayDriver *display = session.display();
    if (!display || !session.mainWindowReady || session.mainWindow.windowId == 0) {
        sr.outcome = StepOutcome::Blocked;
        sr.reasonCode = QStringLiteral("TARGET_WINDOW_MISSING");
        sr.observed = QStringLiteral("Main window not ready for export_secondary_format");
        return sr;
    }

    const QSet<quint64> beforeWins = snapshotWindowIds(display);
    const KeyComboResult combo = display->sendKeyCombo(
        exportHotkey, session.mainWindow.windowId, session.options().cancelFlag);
    if (!combo.ok) {
        if (combo.reasonCode == QLatin1String("CANCELLED")) {
            session.result().runStatus = RunStatus::Cancelled;
            sr.outcome = StepOutcome::Cancelled;
            sr.reasonCode = QStringLiteral("CANCELLED");
            sr.observed = combo.detail;
            return sr;
        }
        sr.outcome = StepOutcome::Blocked;
        sr.reasonCode = combo.reasonCode;
        sr.observed = combo.detail;
        return sr;
    }

    QElapsedTimer waitTimer;
    waitTimer.start();
    bool dialogSubmitted = false;
    qint64 finalSize = 0;
    while (waitTimer.elapsed() < timeoutMs) {
        if (session.isCancelled()) {
            session.result().runStatus = RunStatus::Cancelled;
            sr.outcome = StepOutcome::Cancelled;
            sr.reasonCode = QStringLiteral("CANCELLED");
            sr.observed = QStringLiteral("Cancelled during export_secondary_format");
            return sr;
        }
        if (waitForStableFile(targetPath, 250, session, &finalSize)) {
            break;
        }
        if (!dialogSubmitted && waitTimer.elapsed() >= 600) {
            const quint64 dlgId = findNewDialogWindow(display, beforeWins, session.mainWindow.windowId);
            if (dlgId != 0) {
                const QString winPath = DocumentActions::toWineWindowsPath(targetPath);
                (void)display->sendText(winPath, dlgId, session.options().cancelFlag);
                QThread::msleep(80);
                (void)display->sendKeyCombo({QStringLiteral("Return")}, dlgId, session.options().cancelFlag);
                dialogSubmitted = true;
            }
        }
    }

    if (finalSize <= 0) {
        const QString ev = recorder.saveScreenshot(
            QStringLiteral("%1_%2_export_failed.png").arg(ctx.caseId, step.id),
            display->captureWindow(session.mainWindow.windowId));
        if (!ev.isEmpty()) {
            sr.evidencePaths.append(ev);
            ctx.caseEvidence.append(ev);
        }
        sr.outcome = StepOutcome::Fail;
        sr.reasonCode = QStringLiteral("EXPORT_FAILED");
        sr.observed = QStringLiteral("Exported %1 file '%2' was not created within %3 ms")
                          .arg(fmt, outName)
                          .arg(timeoutMs);
        return sr;
    }

    QString sha;
    qint64 bytes = 0;
    (void)computeSha256(targetPath, &sha, &bytes);
    sr.outcome = StepOutcome::Pass;
    sr.observed = QStringLiteral("Exported %1 '%2' (%3 bytes, sha256=%4)")
                      .arg(fmt, outName)
                      .arg(bytes)
                      .arg(sha.left(16));
    return sr;
}

StepResult executeAssertFileNonempty(const StepSpec &step,
                                     StepExecutionContext &ctx,
                                     RunSession &session,
                                     RunRecorder &recorder) {
    Q_UNUSED(ctx);
    Q_UNUSED(recorder);
    StepResult sr;
    const QString filename = step.params.value(QLatin1String("filename")).toString().trimmed();
    const qint64 minBytes = step.params.value(QLatin1String("min_bytes")).toInt(1);
    sr.expected = QStringLiteral("Task file '%1' exists, size >= %2 bytes, and matches format signature")
                      .arg(filename)
                      .arg(minBytes);

    QString targetPath, pathErr;
    if (!DocumentActions::resolveSafeTaskFile(session.taskDocsDir(), filename, &targetPath, &pathErr)) {
        sr.outcome = StepOutcome::Fail;
        sr.reasonCode = QStringLiteral("INVALID_TASK_PATH");
        sr.observed = pathErr;
        return sr;
    }

    const QFileInfo fi(targetPath);
    sr.assertionExecuted = true;
    if (!fi.exists() || !fi.isFile()) {
        sr.outcome = StepOutcome::Fail;
        sr.reasonCode = QStringLiteral("EXPORT_FILE_MISSING");
        sr.observed = QStringLiteral("Expected file '%1' does not exist in task docs dir").arg(filename);
        return sr;
    }

    if (fi.size() < minBytes) {
        sr.outcome = StepOutcome::Fail;
        sr.reasonCode = QStringLiteral("EXPORT_FILE_TOO_SMALL");
        sr.observed = QStringLiteral("File '%1' size=%2 bytes < min_bytes=%3")
                          .arg(filename)
                          .arg(fi.size())
                          .arg(minBytes);
        return sr;
    }

    QFile f(targetPath);
    if (!f.open(QIODevice::ReadOnly)) {
        sr.outcome = StepOutcome::Fail;
        sr.reasonCode = QStringLiteral("EXPORT_FILE_UNREADABLE");
        sr.observed = QStringLiteral("Cannot open file '%1' for integrity verification").arg(filename);
        return sr;
    }
    const QByteArray header = f.read(16);
    f.close();

    const QString lowerName = filename.toLower();
    if (lowerName.endsWith(QLatin1String(".pdf")) && !header.startsWith("%PDF-")) {
        sr.outcome = StepOutcome::Fail;
        sr.reasonCode = QStringLiteral("INVALID_PDF_HEADER");
        sr.observed = QStringLiteral("File '%1' does not begin with %%PDF- header").arg(filename);
        return sr;
    }
    if ((lowerName.endsWith(QLatin1String(".docx")) || lowerName.endsWith(QLatin1String(".xlsx"))
         || lowerName.endsWith(QLatin1String(".pptx")) || lowerName.endsWith(QLatin1String(".odt")))
        && !header.startsWith("PK\x03\x04")) {
        sr.outcome = StepOutcome::Fail;
        sr.reasonCode = QStringLiteral("INVALID_OOXML_HEADER");
        sr.observed = QStringLiteral("File '%1' does not begin with ZIP/OOXML PK header").arg(filename);
        return sr;
    }

    QString sha;
    qint64 bytes = 0;
    (void)computeSha256(targetPath, &sha, &bytes);
    sr.outcome = StepOutcome::Pass;
    sr.observed = QStringLiteral("Verified file '%1' (%2 bytes, sha256=%3)")
                      .arg(filename)
                      .arg(bytes)
                      .arg(sha.left(16));
    return sr;
}

} // namespace

bool DocumentActions::resolveSafeTaskFile(const QString &baseDir,
                                          const QString &filename,
                                          QString *resolvedOut,
                                          QString *errorOut) {
    if (resolvedOut) resolvedOut->clear();
    if (errorOut) errorOut->clear();

    if (filename.isEmpty() || filename.contains(QChar(0))
        || filename.contains(QLatin1Char('/')) || filename.contains(QLatin1Char('\\'))
        || filename == QLatin1String(".") || filename == QLatin1String("..")) {
        if (errorOut) {
            *errorOut = QStringLiteral("Unsafe task filename '%1' (must be a plain relative filename without path separators)")
                            .arg(filename);
        }
        return false;
    }
    QDir dir(baseDir);
    if (!dir.exists() && !QDir().mkpath(baseDir)) {
        if (errorOut) *errorOut = QStringLiteral("Cannot create task directory: %1").arg(baseDir);
        return false;
    }
    const QString canonicalBase = QFileInfo(baseDir).canonicalFilePath();
    if (canonicalBase.isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("Cannot resolve canonical task directory: %1").arg(baseDir);
        return false;
    }
    const QString full = QDir(canonicalBase).filePath(filename);
    if (!full.startsWith(canonicalBase + QLatin1Char('/'))) {
        if (errorOut) *errorOut = QStringLiteral("Resolved task path escapes base directory: %1").arg(full);
        return false;
    }
    if (resolvedOut) *resolvedOut = full;
    return true;
}

QString DocumentActions::toWineWindowsPath(const QString &posixPath) {
    QString p = QDir::cleanPath(posixPath);
    p.replace(QLatin1Char('/'), QLatin1Char('\\'));
    if (!p.startsWith(QLatin1Char('\\'))) {
        p.prepend(QLatin1Char('\\'));
    }
    return QStringLiteral("Z:") + p;
}

bool DocumentActions::extractDocumentText(const QString &filePath,
                                          QString *textOut,
                                          QString *reasonCodeOut,
                                          QString *errorOut) {
    if (textOut) textOut->clear();
    if (reasonCodeOut) reasonCodeOut->clear();
    if (errorOut) errorOut->clear();

    const QFileInfo fi(filePath);
    if (!fi.exists() || !fi.isFile()) {
        if (reasonCodeOut) *reasonCodeOut = QStringLiteral("DOCUMENT_FILE_MISSING");
        if (errorOut) *errorOut = QStringLiteral("Document does not exist: %1").arg(filePath);
        return false;
    }

    const QString ext = fi.suffix().toLower();
    if (ext == QLatin1String("docx")) {
        QString err;
        if (!extractZipXmlEntries(filePath, {QStringLiteral("word/document.xml"), QStringLiteral("word/header*"), QStringLiteral("word/footer*")}, textOut, &err)) {
            if (reasonCodeOut) *reasonCodeOut = QStringLiteral("DOCUMENT_PARSE_FAILED");
            if (errorOut) *errorOut = err;
            return false;
        }
        return true;
    }
    if (ext == QLatin1String("xlsx")) {
        QString err;
        if (!extractZipXmlEntries(filePath, {QStringLiteral("xl/sharedStrings.xml"), QStringLiteral("xl/worksheets/sheet*")}, textOut, &err)) {
            if (reasonCodeOut) *reasonCodeOut = QStringLiteral("DOCUMENT_PARSE_FAILED");
            if (errorOut) *errorOut = err;
            return false;
        }
        return true;
    }
    if (ext == QLatin1String("pptx")) {
        QString err;
        if (!extractZipXmlEntries(filePath, {QStringLiteral("ppt/slides/slide*")}, textOut, &err)) {
            if (reasonCodeOut) *reasonCodeOut = QStringLiteral("DOCUMENT_PARSE_FAILED");
            if (errorOut) *errorOut = err;
            return false;
        }
        return true;
    }
    if (ext == QLatin1String("odt") || ext == QLatin1String("ods") || ext == QLatin1String("odp")) {
        QString err;
        if (!extractZipXmlEntries(filePath, {QStringLiteral("content.xml")}, textOut, &err)) {
            if (reasonCodeOut) *reasonCodeOut = QStringLiteral("DOCUMENT_PARSE_FAILED");
            if (errorOut) *errorOut = err;
            return false;
        }
        return true;
    }
    if (ext == QLatin1String("rtf")) {
        QFile f(filePath);
        if (!f.open(QIODevice::ReadOnly)) {
            if (reasonCodeOut) *reasonCodeOut = QStringLiteral("DOCUMENT_PARSE_FAILED");
            if (errorOut) *errorOut = QStringLiteral("Cannot open RTF file: %1").arg(filePath);
            return false;
        }
        if (textOut) *textOut = decodeRtfToText(f.read(16 * 1024 * 1024));
        return true;
    }
    if (ext == QLatin1String("txt") || ext == QLatin1String("md") || ext == QLatin1String("csv")
        || ext == QLatin1String("html") || ext == QLatin1String("htm") || ext == QLatin1String("xml")) {
        QFile f(filePath);
        if (!f.open(QIODevice::ReadOnly)) {
            if (reasonCodeOut) *reasonCodeOut = QStringLiteral("DOCUMENT_PARSE_FAILED");
            if (errorOut) *errorOut = QStringLiteral("Cannot open text document: %1").arg(filePath);
            return false;
        }
        const QByteArray raw = f.read(16 * 1024 * 1024);
        if (raw.size() >= 2 && static_cast<unsigned char>(raw[0]) == 0xff && static_cast<unsigned char>(raw[1]) == 0xfe) {
            const int charCount = (raw.size() - 2) / 2;
            QString s;
            s.resize(charCount);
            for (int i = 0; i < charCount; ++i) {
                const ushort lo = static_cast<unsigned char>(raw[2 + i * 2]);
                const ushort hi = static_cast<unsigned char>(raw[2 + i * 2 + 1]);
                s[i] = QChar(static_cast<ushort>(lo | (hi << 8)));
            }
            if (textOut) *textOut = s;
            return true;
        }
        if (textOut) *textOut = QString::fromUtf8(raw);
        return true;
    }

    if (reasonCodeOut) *reasonCodeOut = QStringLiteral("DOCUMENT_READBACK_UNSUPPORTED");
    if (errorOut) *errorOut = QStringLiteral("Unsupported document format '.%1' for deterministic text readback").arg(ext);
    return false;
}

void DocumentActions::registerActions(StepExecutor &executor) {
    executor.registerHandler(QStringLiteral("save_document_to_task_dir"), executeSaveDocument);
    executor.registerHandler(QStringLiteral("close_and_reopen_document"), executeCloseAndReopen);
    executor.registerHandler(QStringLiteral("assert_document_contains_token"), executeAssertDocumentContainsToken);
    executor.registerHandler(QStringLiteral("export_secondary_format"), executeExportSecondaryFormat);
    executor.registerHandler(QStringLiteral("assert_file_nonempty"), executeAssertFileNonempty);
}

} // namespace wv
