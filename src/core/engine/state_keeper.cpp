#include "engine/state_keeper.h"

#include "engine/failure_attributor.h"

#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QThread>

#include <algorithm>

namespace wv {

namespace {

bool matchesRegexCi(const QString &text, const QString &pattern) {
    if (pattern.trimmed().isEmpty() || text.trimmed().isEmpty()) return false;
    const QRegularExpression rx(pattern, QRegularExpression::CaseInsensitiveOption);
    return rx.isValid() && rx.match(text).hasMatch();
}

bool anyLabelMatchesAny(const QStringList &labels, const QStringList &markers) {
    for (const QString &lbl : labels) {
        for (const QString &m : markers) {
            if (!m.isEmpty() && lbl.contains(m, Qt::CaseInsensitive)) {
                return true;
            }
        }
    }
    return false;
}

bool isLoginWindowTitle(const QString &title) {
    static const QStringList kLoginTitles = {
        QStringLiteral("sign in"), QStringLiteral("log in"), QStringLiteral("login"),
        QStringLiteral("登录"), QStringLiteral("身份验证"), QStringLiteral("扫码登录"),
    };
    for (const QString &kw : kLoginTitles) {
        if (title.contains(kw, Qt::CaseInsensitive)) return true;
    }
    return false;
}

} // namespace

QString toString(AppState s) {
    switch (s) {
    case AppState::Unknown:     return QStringLiteral("UNKNOWN");
    case AppState::Exited:      return QStringLiteral("EXITED");
    case AppState::Splash:      return QStringLiteral("SPLASH");
    case AppState::LoginGate:   return QStringLiteral("LOGIN_GATE");
    case AppState::StartScreen: return QStringLiteral("START_SCREEN");
    case AppState::Backstage:   return QStringLiteral("BACKSTAGE");
    case AppState::ModalDialog: return QStringLiteral("MODAL_DIALOG");
    case AppState::Document:    return QStringLiteral("DOCUMENT");
    }
    return QStringLiteral("UNKNOWN");
}

bool parseAppState(const QString &s, AppState *out) {
    if (!out) return false;
    *out = AppState::Unknown;
    const QString u = s.trimmed().toUpper();
    if (u == QLatin1String("EXITED"))       { *out = AppState::Exited;      return true; }
    if (u == QLatin1String("SPLASH"))       { *out = AppState::Splash;      return true; }
    if (u == QLatin1String("LOGIN_GATE"))   { *out = AppState::LoginGate;   return true; }
    if (u == QLatin1String("START_SCREEN")) { *out = AppState::StartScreen; return true; }
    if (u == QLatin1String("BACKSTAGE"))    { *out = AppState::Backstage;   return true; }
    if (u == QLatin1String("MODAL_DIALOG")) { *out = AppState::ModalDialog; return true; }
    if (u == QLatin1String("DOCUMENT"))     { *out = AppState::Document;    return true; }
    if (u == QLatin1String("UNKNOWN"))      { *out = AppState::Unknown;     return true; }
    return false;
}

StateObservation StateKeeper::detectState(const QList<WindowInfo> &windows,
                                          quint64 mainWindowId,
                                          quint64 activeWindowId,
                                          bool businessProcessAlive,
                                          bool frameNonBlank,
                                          const QStringList &visibleLabels,
                                          const StateSignatures &sigs,
                                          const QSize &screenSize) {
    StateObservation obs;
    obs.activeWindowId = activeWindowId;
    obs.businessProcessAlive = businessProcessAlive;
    obs.frameNonBlank = frameNonBlank;

    if (!businessProcessAlive || windows.isEmpty()) {
        obs.state = AppState::Exited;
        obs.detail = !businessProcessAlive
            ? QStringLiteral("No alive business process")
            : QStringLiteral("No mapped application windows");
        return obs;
    }

    const WindowInfo *mainWin = nullptr;
    const WindowInfo *activeWin = nullptr;
    for (const WindowInfo &w : windows) {
        if (mainWindowId != 0 && w.windowId == mainWindowId) mainWin = &w;
        if (activeWindowId != 0 && w.windowId == activeWindowId) activeWin = &w;
    }
    if (!mainWin) mainWin = activeWin ? activeWin : &windows.first();

    obs.windowTitle = mainWin->title;
    obs.geometry = mainWin->geometry;

    // 1. Check active modal/dialog window distinct from mainWindow
    if (activeWin && mainWin && activeWin->windowId != mainWin->windowId) {
        if (isLoginWindowTitle(activeWin->title)) {
            obs.state = AppState::LoginGate;
            obs.windowTitle = activeWin->title;
            obs.geometry = activeWin->geometry;
            obs.detail = QStringLiteral("Active login window: %1").arg(activeWin->title);
            return obs;
        }
        obs.state = AppState::ModalDialog;
        obs.windowTitle = activeWin->title;
        obs.geometry = activeWin->geometry;
        obs.dialog.present = true;
        obs.dialog.windowId = activeWin->windowId;
        obs.dialog.title = activeWin->title;
        obs.dialog.wmClass = activeWin->wmClass;
        obs.detail = QStringLiteral("Modal/secondary window active: %1").arg(activeWin->title);
        return obs;
    }

    // 2. Login gate on primary window
    if (isLoginWindowTitle(mainWin->title)) {
        obs.state = AppState::LoginGate;
        obs.detail = QStringLiteral("Main window title matches login gate: %1").arg(mainWin->title);
        return obs;
    }

    // 3. Splash screen check (title regex OR compact size well below minMainWidth/Height)
    const bool matchesSplashTitle = matchesRegexCi(mainWin->title, sigs.splashTitleRegex);
    const bool belowMinSize = mainWin->geometry.isValid()
        && ((sigs.minMainWidth > 0 && mainWin->geometry.width() < sigs.minMainWidth)
            || (sigs.minMainHeight > 0 && mainWin->geometry.height() < sigs.minMainHeight));
    const bool tinyFractionOfScreen = screenSize.isValid() && mainWin->geometry.isValid()
        && (static_cast<qint64>(mainWin->geometry.width()) * static_cast<qint64>(mainWin->geometry.height()) * 4LL
            < static_cast<qint64>(screenSize.width()) * static_cast<qint64>(screenSize.height()));
    if (matchesSplashTitle || (belowMinSize && tinyFractionOfScreen)) {
        obs.state = AppState::Splash;
        obs.detail = QStringLiteral("Splash/transient window detected (%1x%2, title='%3')")
                         .arg(mainWin->geometry.width()).arg(mainWin->geometry.height()).arg(mainWin->title);
        return obs;
    }

    if (!frameNonBlank) {
        obs.state = AppState::Unknown;
        obs.detail = QStringLiteral("Main window frame is blank or unreadable");
        return obs;
    }

    // 4. Backstage check (e.g. Office Save As / Info full-screen Backstage)
    if (anyLabelMatchesAny(visibleLabels, sigs.backstageMarkers)) {
        obs.state = AppState::Backstage;
        obs.detail = QStringLiteral("Backstage view markers detected on '%1'").arg(mainWin->title);
        return obs;
    }

    // 5. Start Screen check (e.g. Office "空白工作簿" / "Blank workbook" landing screen)
    if (anyLabelMatchesAny(visibleLabels, sigs.startScreenMarkers)
        || (matchesRegexCi(mainWin->title, sigs.startScreenTitleRegex)
            && !matchesRegexCi(mainWin->title, sigs.documentTitleRegex))) {
        obs.state = AppState::StartScreen;
        obs.detail = QStringLiteral("Start screen detected on '%1'").arg(mainWin->title);
        return obs;
    }

    // 6. Main interactive document workspace ready
    obs.state = AppState::Document;
    obs.detail = QStringLiteral("Document workspace ready (%1x%2, title='%3')")
                     .arg(mainWin->geometry.width()).arg(mainWin->geometry.height()).arg(mainWin->title);
    return obs;
}

DialogObservation StateKeeper::inspectDialogNonMasking(const WindowInfo &dialogWin,
                                                       const QString &visibleText,
                                                       const QString &screenshotRelPath,
                                                       const QString &lastAction,
                                                       qint64 msSinceLastAction,
                                                       const StateSignatures &sigs) {
    // Review-7 #4: ALWAYS record full dialog observation (title, text, class, screenshot) FIRST!
    DialogObservation obs;
    obs.present = true;
    obs.windowId = dialogWin.windowId;
    obs.title = dialogWin.title;
    obs.wmClass = dialogWin.wmClass;
    obs.visibleText = visibleText;
    obs.screenshotRelPath = screenshotRelPath;

    const QString combined = dialogWin.title + QLatin1Char('\n') + visibleText + QLatin1Char('\n') + dialogWin.wmClass;

    // 1. Check for known ENV dialog signals first (missing xattr / DLL)
    if (combined.contains(QLatin1String("WINEREPARSE"), Qt::CaseInsensitive)
        || combined.contains(QLatin1String("AppVIsvSubsystems"), Qt::CaseInsensitive)
        || combined.contains(QLatin1String("DLL not found"), Qt::CaseInsensitive)) {
        obs.expectedFromTestAction = false;
        obs.safeToAutoDismiss = false;
        obs.attribution = FailureAttribution::Env;
        obs.reasonCode = QStringLiteral("UNEXPECTED_ENV_DIALOG");
        obs.defectSummary = QStringLiteral("Unexpected environment error dialog '%1' (%2): %3")
                                .arg(dialogWin.title, dialogWin.wmClass, visibleText.left(200));
        return obs;
    }

    // 2. Check for unexpected crash / program error / Wine exception dialogs — NEVER mask silently!
    if (matchesRegexCi(combined, sigs.unexpectedDialogTitleRegex)
        || dialogWin.wmClass.contains(QLatin1String("winedbg"), Qt::CaseInsensitive)) {
        obs.expectedFromTestAction = false;
        obs.safeToAutoDismiss = false;
        obs.attribution = FailureAttribution::App;
        obs.reasonCode = QStringLiteral("UNEXPECTED_APP_ERROR_DIALOG");
        obs.defectSummary = QStringLiteral("Unexpected application error dialog '%1' (%2): %3")
                                .arg(dialogWin.title, dialogWin.wmClass, visibleText.left(200));
        return obs;
    }

    // 3. Expected test-triggered dialog (save prompt, Save As, Open, Print) traceable to a recent test action
    const bool matchesExpected = matchesRegexCi(dialogWin.title, sigs.expectedDialogTitleRegex)
        || matchesRegexCi(visibleText, sigs.expectedDialogTitleRegex);
    const bool recentInteractiveAction = !lastAction.trimmed().isEmpty()
        && (msSinceLastAction < 0 || msSinceLastAction <= 5000);
    if (matchesExpected && recentInteractiveAction) {
        obs.expectedFromTestAction = true;
        obs.safeToAutoDismiss = true;
        obs.attribution = FailureAttribution::None;
        obs.reasonCode = QStringLiteral("EXPECTED_TEST_DIALOG");
        return obs;
    }

    // 4. Unknown dialog not traceable to expected prompt: DO NOT silently mask; record as APP anomaly first
    obs.expectedFromTestAction = false;
    obs.safeToAutoDismiss = false;
    obs.attribution = FailureAttribution::App;
    obs.reasonCode = QStringLiteral("UNEXPECTED_MODAL_DIALOG");
    obs.defectSummary = QStringLiteral("Unrecognized modal dialog '%1' (%2): %3")
                            .arg(dialogWin.title, dialogWin.wmClass, visibleText.left(200));
    return obs;
}

bool StateKeeper::isWineCrashDialogWindow(const WindowInfo &w) {
    if (w.wmClass.contains(QLatin1String("winedbg"), Qt::CaseInsensitive)) {
        return true;
    }
    static const QRegularExpression kCrashRx(
        QStringLiteral(R"((程序错误|遇到严重的问题|遇到严重问题|已停止工作|Program Error|Wine Debugger|Application Error|Unhandled exception|Fatal Error))"),
        QRegularExpression::CaseInsensitiveOption);
    return kCrashRx.match(w.title).hasMatch();
}

bool StateKeeper::hasCompleteWineBacktrace(const QString &backtraceText) {
    if (backtraceText.isEmpty()) return false;
    return backtraceText.contains(QLatin1String("Backtrace:"))
        && (backtraceText.contains(QLatin1String("=>0 "))
            || backtraceText.contains(QLatin1String("  0 "))
            || backtraceText.contains(QLatin1String("Modules:")));
}

QString StateKeeper::extractWineBacktraceFromLog(const QString &wineLogPath, qint64 minLogOffset) {
    if (wineLogPath.isEmpty()) return {};

    auto extractFromSingleFile = [](const QString &path, bool allowRawContent, qint64 offsetFloor) -> QString {
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly)) return {};
        const qint64 fsz = f.size();
        const qint64 clampedFloor = std::max<qint64>(0, offsetFloor);
        if (clampedFloor >= fsz) return {};
        // Read up to tail 512 KiB (starting no earlier than offsetFloor) so huge trace logs don't exhaust memory
        constexpr qint64 kMaxRead = 512 * 1024;
        const qint64 startPos = std::max<qint64>(clampedFloor, std::max<qint64>(0, fsz - kMaxRead));
        if (startPos > 0) {
            f.seek(startPos);
        }
        const QString text = QString::fromUtf8(f.readAll());
        if (text.trimmed().isEmpty()) return {};

        // Locate the LAST crash header ("Unhandled exception:" or "wine: Unhandled" or "Backtrace:")
        int startIdx = text.lastIndexOf(QLatin1String("Unhandled exception:"));
        if (startIdx < 0) startIdx = text.lastIndexOf(QLatin1String("wine: Unhandled"));
        if (startIdx < 0) startIdx = text.lastIndexOf(QLatin1String("Backtrace:"));
        if (startIdx < 0) {
            // Never mistake a winedbg CLI Usage: stub for a real crash backtrace!
            if (text.contains(QLatin1String("Usage:")) && text.contains(QLatin1String("winedbg"))) {
                return {};
            }
            if (!allowRawContent || text.trimmed().size() < 40) return {};
            startIdx = 0;
        }

        // Walk back to start of line
        const int lineStart = (startIdx > 0) ? text.lastIndexOf(QLatin1Char('\n'), startIdx) : -1;
        const QString slice = text.mid(lineStart >= 0 ? lineStart + 1 : startIdx);

        // Keep full Unhandled exception + Register dump + Stack dump + Backtrace + Modules (cap at 32 KiB)
        QStringList outLines;
        const QStringList lines = slice.split(QLatin1Char('\n'));
        int totalChars = 0;
        for (const QString &ln : lines) {
            if (outLines.size() >= 260 || totalChars >= 28672) break;
            outLines.append(ln);
            totalChars += ln.size() + 1;
        }
        return outLines.join(QLatin1Char('\n')).trimmed();
    };

    // Priority 1: Dedicated AeDebug redirected log (`winedbg_backtrace.log` next to `wine_stderr.log`),
    // rotated by tryControlledRelaunch() so always read from byte 0.
    const QString siblingBt = QFileInfo(wineLogPath).absolutePath() + QStringLiteral("/winedbg_backtrace.log");
    if (siblingBt != wineLogPath && QFileInfo(siblingBt).isFile() && QFileInfo(siblingBt).size() > 0) {
        const QString fromDedicated = extractFromSingleFile(siblingBt, true, 0);
        if (!fromDedicated.isEmpty()) {
            return fromDedicated;
        }
    }

    // Priority 2: Standard wine_stderr.log starting at minLogOffset (ignores pre-relaunch stale crash lines)
    return extractFromSingleFile(wineLogPath, false, minLogOffset);
}

QString StateKeeper::waitForCompleteWineBacktrace(const QString &wineLogPath,
                                                  const QString &initialBt,
                                                  bool expectDebugger,
                                                  int maxWaitMs,
                                                  std::atomic<bool> *cancelFlag,
                                                  qint64 minLogOffset) {
    if (wineLogPath.isEmpty()) return initialBt;
    QString best = initialBt;
    const QString latest = extractWineBacktraceFromLog(wineLogPath, minLogOffset);
    if (latest.size() > best.size() || (!hasCompleteWineBacktrace(best) && hasCompleteWineBacktrace(latest))) {
        best = latest;
    }

    const bool shouldWait = expectDebugger
        || best.contains(QLatin1String("starting debugger"), Qt::CaseInsensitive)
        || best.isEmpty();

    if (!hasCompleteWineBacktrace(best) && shouldWait && maxWaitMs > 0) {
        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed() < maxWaitMs && !(cancelFlag && cancelFlag->load())) {
            QThread::msleep(200);
            const QString cur = extractWineBacktraceFromLog(wineLogPath, minLogOffset);
            if (cur.size() > best.size() || (!hasCompleteWineBacktrace(best) && hasCompleteWineBacktrace(cur))) {
                best = cur;
            }
            if (hasCompleteWineBacktrace(best)) {
                break;
            }
        }
    }

    // Once Backtrace: appears, let winedbg finish flushing tail frames + Modules (up to 1500 ms until size stabilizes)
    if (hasCompleteWineBacktrace(best) && maxWaitMs > 0) {
        QElapsedTimer flushTimer;
        flushTimer.start();
        int stablePolls = 0;
        while (flushTimer.elapsed() < 1500 && !(cancelFlag && cancelFlag->load())) {
            QThread::msleep(250);
            const QString cur = extractWineBacktraceFromLog(wineLogPath, minLogOffset);
            if (cur.size() > best.size()) {
                best = cur;
                stablePolls = 0;
            } else {
                ++stablePolls;
                if (stablePolls >= 2) break;
            }
        }
    }
    return best;
}

WineCrashObservation StateKeeper::detectWineCrash(const QList<WindowInfo> &windows,
                                                  const QList<ProcessSnapshot> &procs,
                                                  const QString &wineLogPath,
                                                  qint64 minLogOffset) {
    WineCrashObservation obs;
    for (const WindowInfo &w : windows) {
        if (isWineCrashDialogWindow(w)) {
            obs.detected = true;
            obs.hasWineDbgWindow = true;
            obs.crashWindowId = w.windowId;
            obs.crashWindowTitle = w.title;
            obs.crashWindowClass = w.wmClass;
            break;
        }
    }
    for (const ProcessSnapshot &p : procs) {
        if (p.state == 'Z') continue;
        if (p.comm.contains(QLatin1String("winedbg"), Qt::CaseInsensitive)
            || p.cmdline.contains(QLatin1String("winedbg"), Qt::CaseInsensitive)) {
            obs.detected = true;
            obs.hasWineDbgProcess = true;
            break;
        }
    }
    const QString bt = extractWineBacktraceFromLog(wineLogPath, minLogOffset);
    if (!bt.isEmpty()) {
        obs.detected = true;
        obs.hasBacktraceLog = true;
        obs.backtraceText = bt;
    }
    if (obs.detected) {
        QStringList parts;
        if (obs.hasWineDbgWindow) {
            parts.append(QStringLiteral("winedbg window '%1' (%2)").arg(obs.crashWindowTitle, obs.crashWindowClass));
        }
        if (obs.hasWineDbgProcess) {
            parts.append(QStringLiteral("winedbg process active"));
        }
        if (obs.hasBacktraceLog) {
            const QString firstLine = obs.backtraceText.section(QLatin1Char('\n'), 0, 0).trimmed();
            parts.append(QStringLiteral("backtrace captured (%1)").arg(firstLine.left(120)));
        }
        obs.summary = QStringLiteral("Application crashed: ") + parts.join(QStringLiteral("; "));
    }
    return obs;
}

bool StateKeeper::isSaveChangesDialogWindow(const WindowInfo &w, const QString &visibleText) {
    const QString combined = w.title + QLatin1Char('\n') + visibleText;
    static const QRegularExpression kSavePromptRx(
        QStringLiteral(R"((是否保存|保存更改|要保存对|保存对.+的更改|不保存|是否存储|存储更改|要存储对|存储对.+的更改|退出之前.{0,12}(保存|存储|存)|退出之前.+更改|的更改吗|Save changes|Do you want to save|Want to save your changes|Save changes to .+ before closing|Don't Save))"),
        QRegularExpression::CaseInsensitiveOption);
    return kSavePromptRx.match(combined).hasMatch();
}

SessionHealthDecision StateKeeper::evaluateSessionHealth(bool businessProcessAlive,
                                                         bool mainWindowExistsAndMapped,
                                                         bool frameNonBlank,
                                                         const QString &lastCaseId,
                                                         const QString &lastStepId,
                                                         const QString &lastAction,
                                                         const QJsonObject &lastStepParams,
                                                         qint64 msSinceLastAction,
                                                         int exitCode,
                                                         const QString &wineLogExcerpt,
                                                         int relaunchUsed,
                                                         int maxAutoRelaunch,
                                                         bool hasWineDbgWindow) {
    SessionHealthDecision dec;
    if (businessProcessAlive && mainWindowExistsAndMapped && frameNonBlank && !hasWineDbgWindow) {
        dec.healthy = true;
        dec.needsRecovery = false;
        return dec;
    }

    dec.healthy = false;
    dec.needsRecovery = true;
    dec.reasonCode = QStringLiteral("APP_SESSION_LOST");
    dec.rootCauseCase = lastCaseId;
    dec.rootCauseStep = lastStepId;
    dec.shouldRelaunch = (maxAutoRelaunch > 0 && relaunchUsed < maxAutoRelaunch);

    const bool destructiveTrigger = FailureAttributor::isSessionDestructiveAction(lastAction, lastStepParams);
    // Avoid false positives from benign Wine OLE RPC warnings like `err:ole:validate_size buffer overflow`!
    const bool hasCrashLog = wineLogExcerpt.contains(QLatin1String("page fault"), Qt::CaseInsensitive)
        || wineLogExcerpt.contains(QLatin1String("Unhandled exception"), Qt::CaseInsensitive)
        || wineLogExcerpt.contains(QLatin1String("Backtrace:"), Qt::CaseInsensitive)
        || wineLogExcerpt.contains(QLatin1String("segfault"), Qt::CaseInsensitive)
        || wineLogExcerpt.contains(QLatin1String("Access violation"), Qt::CaseInsensitive)
        || wineLogExcerpt.contains(QLatin1String("*** buffer overflow detected ***"), Qt::CaseInsensitive)
        || wineLogExcerpt.contains(QLatin1String("stack smashing detected"), Qt::CaseInsensitive);
    const bool hasEnvXattrErr = wineLogExcerpt.contains(QLatin1String("WINEREPARSE"), Qt::CaseInsensitive)
        || wineLogExcerpt.contains(QLatin1String("resolve_reparse_point"), Qt::CaseInsensitive)
        || (wineLogExcerpt.contains(QLatin1String("AppVIsvSubsystems"), Qt::CaseInsensitive)
            && (wineLogExcerpt.contains(QLatin1String("import_dll"), Qt::CaseInsensitive)
                || wineLogExcerpt.contains(QLatin1String("Loading library"), Qt::CaseInsensitive)
                || wineLogExcerpt.contains(QLatin1String("not found"), Qt::CaseInsensitive)));

    if (hasEnvXattrErr && !hasCrashLog && !hasWineDbgWindow) {
        dec.attribution = FailureAttribution::Package;
        dec.recordAppCrashDefect = false;
        dec.reasonCode = QStringLiteral("WINE_REPARSE_XATTR_MISSING");
        dec.detail = QStringLiteral("Application exited due to ExeHarbor package missing user.WINEREPARSE xattr (exit=%1)").arg(exitCode);
        return dec;
    }

    if (hasWineDbgWindow || hasCrashLog) {
        dec.reasonCode = QStringLiteral("APP_CRASH");
        dec.attribution = FailureAttribution::App;
        dec.recordAppCrashDefect = true;
        dec.detail = QStringLiteral("Confirmed application crash (winedbg=%1, crashLog=%2, exit=%3, last=%4/%5)")
                         .arg(hasWineDbgWindow ? QStringLiteral("true") : QStringLiteral("false"),
                              hasCrashLog ? QStringLiteral("true") : QStringLiteral("false"))
                         .arg(exitCode)
                         .arg(lastCaseId, lastStepId);
        return dec;
    }

    // Traceable session-destructive test action (e.g. Alt+F4 within 2s) with clean exit -> TEST_DESIGN
    // Check BEFORE SESSION_UNOBSERVABLE so explicit Alt+F4 closing a window is still attributed to the test action!
    if (destructiveTrigger
        && !hasCrashLog
        && (exitCode == 0 || exitCode == -1)
        && (msSinceLastAction < 0 || msSinceLastAction <= 2000)) {
        dec.attribution = FailureAttribution::TestDesign;
        dec.recordAppCrashDefect = false;
        dec.detail = QStringLiteral("Session lost after session-destructive test action '%1' in %2/%3 (%4 ms ago)")
                         .arg(lastAction, lastCaseId, lastStepId).arg(msSinceLastAction);
        return dec;
    }

    // Item #4: Non-destructive session loss where process is STILL alive with NO winedbg and NO exit code
    // -> SESSION_UNOBSERVABLE (preserve scene, NEVER APP P0!)
    if (businessProcessAlive && exitCode == -1 && !hasWineDbgWindow && !hasCrashLog) {
        dec.reasonCode = QStringLiteral("SESSION_UNOBSERVABLE");
        dec.attribution = FailureAttribution::Framework;
        dec.recordAppCrashDefect = false;
        dec.shouldRelaunch = false;
        dec.preserveScene = true;
        dec.detail = QStringLiteral("Business process still alive without winedbg or exit code, but main window/frame is unobservable (mapped=%1, nonBlank=%2, last=%3/%4); preserving scene")
                         .arg(mainWindowExistsAndMapped ? QStringLiteral("true") : QStringLiteral("false"),
                              frameNonBlank ? QStringLiteral("true") : QStringLiteral("false"),
                              lastCaseId, lastStepId);
        return dec;
    }

    // Anti-masking iron law (Review-7 F2): spontaneous exit/crash/non-zero exit -> ALWAYS record APP defect BEFORE relaunch!
    dec.attribution = FailureAttribution::App;
    dec.recordAppCrashDefect = true;
    dec.detail = QStringLiteral("Spontaneous application session loss/crash (alive=%1, mapped=%2, nonBlank=%3, exit=%4, last=%5/%6)")
                     .arg(businessProcessAlive ? QStringLiteral("true") : QStringLiteral("false"),
                          mainWindowExistsAndMapped ? QStringLiteral("true") : QStringLiteral("false"),
                          frameNonBlank ? QStringLiteral("true") : QStringLiteral("false"))
                     .arg(exitCode)
                     .arg(lastCaseId, lastStepId);
    return dec;
}

} // namespace wv
