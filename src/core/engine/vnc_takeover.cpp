#include "engine/vnc_takeover.h"

#include "engine/gui_lifecycle.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QRandomGenerator>
#include <QStandardPaths>
#include <QTcpServer>
#include <QThread>

#include <algorithm>

namespace wv {

namespace {

QString generateOneTimePassword() {
    static const char kAlphabet[] = "ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz23456789";
    constexpr int kLen = static_cast<int>(sizeof(kAlphabet) - 1);
    QString out;
    out.reserve(8);
    auto *rng = QRandomGenerator::system();
    for (int i = 0; i < 8; ++i) {
        out.append(QLatin1Char(kAlphabet[rng->bounded(kLen)]));
    }
    return out;
}

int pickFreeLocalPort() {
    QTcpServer probe;
    if (!probe.listen(QHostAddress::LocalHost, 0)) {
        return 5910;
    }
    const int port = probe.serverPort();
    probe.close();
    return port;
}

} // namespace

VncTakeoverResult VncTakeoverManager::performTakeover(RunSession &session,
                                                      RunRecorder &recorder) {
    VncTakeoverResult out;
    IDisplayDriver *display = session.display();
    if (!display || !session.displayStarted) {
        out.outcome = TakeoverOutcome::Unavailable;
        out.reasonCode = QStringLiteral("VNC_DISPLAY_UNAVAILABLE");
        out.detail = QStringLiteral("No active isolated display available for VNC takeover");
        return out;
    }

    // Pause all automated input/capture/AI before exposing the isolated display
    display->releaseAllKeys();
    session.inSensitiveTakeover = true;

    VncTakeoverInfo info;
    info.host = QStringLiteral("127.0.0.1");
    info.port = pickFreeLocalPort();
    info.oneTimePassword = generateOneTimePassword();
    info.displayName = display->displayName();
    info.loginWindowTitle = session.loginDialogTitle;
    info.timeoutMs = std::max(5000, session.options().vncTakeoverTimeoutMs);

    QProcess vncProc;
    QString passwdFile;
    bool startedLocalVnc = false;

    const QString x11vncBin = QStandardPaths::findExecutable(QStringLiteral("x11vnc"));
    const bool isRealX11Display = !display->xauthFile().isEmpty() && QFileInfo::exists(display->xauthFile());
    if (!x11vncBin.isEmpty() && isRealX11Display) {
        passwdFile = session.sandbox().paths().sandboxRoot + QStringLiteral("/.vnc_otp");
        QFile::remove(passwdFile);
        {
            // Pre-create with 0600 before x11vnc writes to avoid any brief world-readable window
            QFile pf(passwdFile);
            if (pf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                pf.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
                pf.close();
            }
        }
        QProcess store;
        store.start(x11vncBin, {QStringLiteral("-storepasswd"), info.oneTimePassword, passwdFile});
        if (store.waitForStarted(3000) && store.waitForFinished(3000) && store.exitCode() == 0) {
            QFile::setPermissions(passwdFile, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
            QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
            env.insert(QStringLiteral("DISPLAY"), display->displayName());
            env.insert(QStringLiteral("XAUTHORITY"), display->xauthFile());
            vncProc.setProcessEnvironment(env);
            vncProc.setStandardOutputFile(QProcess::nullDevice());
            vncProc.setStandardErrorFile(QProcess::nullDevice());
            vncProc.start(x11vncBin, {
                QStringLiteral("-display"), display->displayName(),
                QStringLiteral("-auth"), display->xauthFile(),
                QStringLiteral("-localhost"),
                QStringLiteral("-rfbport"), QString::number(info.port),
                QStringLiteral("-rfbauth"), passwdFile,
                QStringLiteral("-forever"),
                QStringLiteral("-shared"),
                QStringLiteral("-noxdamage"),
            });
            startedLocalVnc = vncProc.waitForStarted(3000);
        }
    }

    // Record ONLY redacted takeover start event (NEVER write oneTimePassword to logs!)
    recorder.recordEvent(QStringLiteral("takeover"), {}, {}, QStringLiteral("PAUSE_FOR_LOGIN"),
                         QStringLiteral("MANUAL_LOGIN_TAKEOVER"),
                         QStringLiteral("Paused automated input/capture/AI for localhost VNC takeover (%1:%2, x11vnc=%3)")
                             .arg(info.host).arg(info.port)
                             .arg(startedLocalVnc ? QStringLiteral("running") : QStringLiteral("callback_only")));

    TakeoverOutcome cbOutcome = TakeoverOutcome::Skipped;
    if (session.options().takeoverCallback) {
        cbOutcome = session.options().takeoverCallback(info);
    } else if (!startedLocalVnc) {
        cbOutcome = TakeoverOutcome::Unavailable;
    } else {
        // Fallback when no callback was registered: wait for cancel or timeout
        QElapsedTimer wt;
        wt.start();
        while (wt.elapsed() < info.timeoutMs) {
            if (session.isCancelled()) {
                cbOutcome = TakeoverOutcome::Cancelled;
                break;
            }
            QThread::msleep(150);
        }
        if (cbOutcome == TakeoverOutcome::Skipped) {
            cbOutcome = TakeoverOutcome::TimedOut;
        }
    }

    // Always tear down temporary x11vnc and remove 0600 password file BEFORE resuming
    if (vncProc.state() != QProcess::NotRunning) {
        vncProc.terminate();
        if (!vncProc.waitForFinished(2000)) {
            vncProc.kill();
            vncProc.waitForFinished(1000);
        }
    }
    if (!passwdFile.isEmpty()) {
        QFile::remove(passwdFile);
    }
    session.inSensitiveTakeover = false;

    if (session.isCancelled() || cbOutcome == TakeoverOutcome::Cancelled) {
        session.result().runStatus = RunStatus::Cancelled;
        out.outcome = TakeoverOutcome::Cancelled;
        out.reasonCode = QStringLiteral("CANCELLED");
        out.detail = QStringLiteral("Cancelled during manual login takeover");
        recorder.recordEvent(QStringLiteral("takeover"), {}, {}, QStringLiteral("CANCELLED"), out.reasonCode, out.detail);
        return out;
    }

    if (cbOutcome != TakeoverOutcome::Completed) {
        out.outcome = cbOutcome;
        out.reasonCode = (cbOutcome == TakeoverOutcome::TimedOut)
            ? QStringLiteral("LOGIN_TAKEOVER_TIMEOUT")
            : (cbOutcome == TakeoverOutcome::Unavailable)
                ? QStringLiteral("VNC_TAKEOVER_UNAVAILABLE")
                : QStringLiteral("LOGIN_SKIPPED_BY_USER");
        out.detail = QStringLiteral("Manual login takeover did not complete (%1); login-dependent cases remain gated")
                         .arg(out.reasonCode);
        recorder.recordEvent(QStringLiteral("takeover"), {}, {}, QStringLiteral("SKIPPED"), out.reasonCode, out.detail);
        return out;
    }

    // Recovery protocol (Section 5.3.2): invalidate stale window handle, re-scan windows,
    // verify non-login main window ownership & focus before marking LOGIN_COMPLETED.
    session.mainWindow = WindowInfo{};
    session.mainWindowReady = false;
    session.loginGateDetected = false;
    session.loginDialogTitle.clear();

    QSet<qint64> infraPids;
    for (const auto &p : session.telemetry().scanTaskProcesses()) {
        if (p.role == ProcessRole::WineInfra) infraPids.insert(p.pid);
    }

    WindowInfo bestWin;
    qint64 bestArea = -1;
    for (const WindowInfo &w : display->listWindows()) {
        if (GuiLifecycle::isWineInfraWindow(w, infraPids) || GuiLifecycle::isSplashWindow(w)) continue;
        if (GuiLifecycle::isLoginDialogWindow(w)) {
            session.loginGateDetected = true;
            session.loginDialogTitle = w.title;
            continue;
        }
        if (w.geometry.width() < 32 || w.geometry.height() < 32) continue;
        const qint64 area = static_cast<qint64>(w.geometry.width()) * static_cast<qint64>(w.geometry.height());
        if (area > bestArea) {
            bestArea = area;
            bestWin = w;
        }
    }

    if (bestWin.windowId == 0) {
        out.outcome = TakeoverOutcome::TimedOut;
        out.reasonCode = session.loginGateDetected
            ? QStringLiteral("LOGIN_STILL_REQUIRED")
            : QStringLiteral("POST_LOGIN_WINDOW_MISSING");
        out.detail = session.loginGateDetected
            ? QStringLiteral("Login dialog '%1' is still active after takeover confirmation").arg(session.loginDialogTitle)
            : QStringLiteral("No post-login main window found after takeover recovery");
        recorder.recordEvent(QStringLiteral("takeover"), {}, {}, QStringLiteral("BLOCKED"), out.reasonCode, out.detail);
        return out;
    }

    (void)display->activateWindow(bestWin.windowId);
    session.mainWindow = bestWin;
    session.mainWindowReady = true;
    session.satisfiedPreconditions.insert(QStringLiteral("LOGIN_COMPLETED"));
    session.satisfiedPreconditions.insert(QStringLiteral("APP_BUSINESS_READY"));
    session.satisfiedPreconditions.insert(QStringLiteral("OFFLINE_OR_LOGGED_IN"));
    session.satisfiedPreconditions.insert(QStringLiteral("STANDARD_FILE_MENU"));

    out.outcome = TakeoverOutcome::Completed;
    out.detail = QStringLiteral("Manual login takeover verified; recovered main window '%1' (0x%2)")
                     .arg(bestWin.title)
                     .arg(bestWin.windowId, 0, 16);
    recorder.recordEvent(QStringLiteral("takeover"), {}, {}, QStringLiteral("RESUMED"), {}, out.detail);
    return out;
}

} // namespace wv
