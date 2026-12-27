#include "engine/ui_actions.h"

#include "engine/gui_lifecycle.h"
#include "engine/lifecycle_strategy.h"
#include "engine/state_keeper.h"
#include "parity/image_diff.h"
#include "probe/control_probe.h"
#include "probe/locator_chain.h"
#include "util/qt_compat.h"

#include <QColor>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QJsonArray>
#include <QPainter>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTemporaryFile>
#include <QThread>

#include <algorithm>
#include <cmath>

namespace wv {

namespace {

QJsonArray toJsonStringArray(const QStringList &list) {
    QJsonArray arr;
    for (const QString &s : list) arr.append(s);
    return arr;
}

QStringList readStringArrayParam(const QJsonObject &params, const QString &key) {
    QStringList out;
    const QJsonArray arr = params.value(key).toArray();
    for (const QJsonValue &v : arr) {
        const QString s = v.toString().trimmed();
        if (!s.isEmpty()) out.append(s);
    }
    return out;
}

// Fast-path (~0.1 ms when mainWindow is active): dismiss an asynchronously spawned foreign
// external browser window (e.g. Help > Documentation launching Firefox/Chromium mid-case)
// without touching same-app dialogs, Wine crash dialogs, or browser apps under test.
bool dismissForeignExternalBrowserIfOccluding(IDisplayDriver *display, const RunSession &session) {
    if (!display || session.mainWindow.windowId == 0) return false;
    if (session.result().plan.appProfile == QLatin1String("PROFILE_BROWSER_NET")) return false;
    const quint64 actId = display->activeWindow();
    if (actId == 0 || actId == session.mainWindow.windowId) return false;
    for (const WindowInfo &w : display->listWindows()) {
        if (w.windowId != actId) continue;
        if (StateKeeper::isWineCrashDialogWindow(w)) return false;
        const bool sameClass = !session.mainWindow.wmClass.isEmpty()
            && w.wmClass.compare(session.mainWindow.wmClass, Qt::CaseInsensitive) == 0;
        const bool samePid = (session.mainWindow.pid > 0 && w.pid > 0 && w.pid == session.mainWindow.pid);
        if (sameClass || samePid) return false;
        const QString hay = (w.wmClass + QLatin1Char(' ') + w.title).toLower();
        static const QStringList kExtHelpers = {
            QStringLiteral("firefox"), QStringLiteral("mozilla"), QStringLiteral("navigator"),
            QStringLiteral("chromium"), QStringLiteral("google-chrome"), QStringLiteral("chrome"),
            QStringLiteral("winebrowser"), QStringLiteral("iexplore"), QStringLiteral("msedge"),
            QStringLiteral("epiphany"), QStringLiteral("evince"), QStringLiteral("okular"),
        };
        for (const QString &tok : kExtHelpers) {
            if (hay.contains(tok)) {
                (void)display->closeWindow(actId);
                QThread::msleep(240);
                (void)display->activateWindow(session.mainWindow.windowId);
                QThread::msleep(120);
                return true;
            }
        }
        return false;
    }
    return false;
}

QRect menuObserveRectFor(const WindowInfo &win) {
    const int x = std::max(0, win.geometry.x());
    const int y = std::max(0, win.geometry.y());
    const int w = std::max(1, win.geometry.width() + 120);
    const int h = std::max(1, win.geometry.height() + 200);
    return QRect(x, y, w, h);
}

bool isRejectedPopupRole(const PopupWindowInfo &p) {
    const QString wt = p.windowType.toLower();
    if (wt == QLatin1String("tooltip")
        || wt == QLatin1String("notification")
        || wt == QLatin1String("splash")
        || wt == QLatin1String("dnd")
        || wt == QLatin1String("desktop")
        || wt == QLatin1String("dock")) {
        return true;
    }
    const QString cls = p.wmClass.toLower();
    if (cls.contains(QStringLiteral("tooltip"))) {
        return true;
    }
    return false;
}

// Filters X11 override_redirect popups to those anchored to the target window's
// top-left menu bar zone, owned by the target process/window, and excluding tooltips (R2 / T4).
QList<PopupWindowInfo> matchingAnchoredMenuPopups(IDisplayDriver *display, const WindowInfo &win) {
    QList<PopupWindowInfo> hits;
    if (!display) return hits;

    const int anchorLeftMin = win.geometry.left() - 16;
    const int anchorLeftMax = win.geometry.left() + std::max(win.geometry.width() / 2, 220);
    const int anchorTopMin = win.geometry.top() - 8;
    const int anchorTopMax = win.geometry.top() + 90;
    const QRect nearWin = win.geometry.adjusted(-24, -24, 160, 220);

    for (const auto &p : display->listOverrideRedirectPopups()) {
        if (isRejectedPopupRole(p)) continue;
        if (p.pid > 0 && win.pid > 0 && p.pid != win.pid) continue;
        if (p.transientFor != 0 && win.windowId != 0 && p.transientFor != win.windowId) continue;
        if (!p.geometry.intersects(nearWin)) continue;
        if (p.geometry.width() < 40 || p.geometry.height() < 20) continue;
        if (p.geometry.left() < anchorLeftMin || p.geometry.left() > anchorLeftMax) continue;
        if (p.geometry.top() < anchorTopMin || p.geometry.top() > anchorTopMax) continue;
        hits.append(p);
    }
    return hits;
}

QImage preprocessMenuCropForOcr(const QImage &src) {
    if (src.isNull() || src.width() < 8 || src.height() < 8) return {};
    const QImage rgb = src.convertToFormat(QImage::Format_RGB32);
    QImage gray(rgb.size(), QImage::Format_Grayscale8);
    for (int y = 0; y < rgb.height(); ++y) {
        const QRgb *line = reinterpret_cast<const QRgb *>(rgb.constScanLine(y));
        int minHx = rgb.width();
        int maxHx = -1;
        int hCount = 0;
        for (int x = 0; x < rgb.width(); ++x) {
            const int r = qRed(line[x]);
            const int b = qBlue(line[x]);
            if (b - r > 35 && b > 140) {
                if (x < minHx) minHx = x;
                if (x > maxHx) maxHx = x;
                hCount += 1;
            }
        }
        const bool hasHighlight = (hCount >= 8);
        uchar *out = gray.scanLine(y);
        for (int x = 0; x < rgb.width(); ++x) {
            const int r = qRed(line[x]);
            const int g = qGreen(line[x]);
            const int b = qBlue(line[x]);
            const int l = static_cast<int>(0.299 * r + 0.587 * g + 0.114 * b);
            if (hasHighlight && x >= minHx && x <= maxHx) {
                out[x] = static_cast<uchar>((l > 175) ? 0 : 255);
            } else {
                out[x] = static_cast<uchar>((l < 110) ? 0 : 255);
            }
        }
    }
    const QImage scaled = gray.scaled(gray.width() * 4, gray.height() * 4,
                                      Qt::IgnoreAspectRatio, Qt::FastTransformation);
    QImage padded(scaled.width() + 24, scaled.height() + 24, QImage::Format_Grayscale8);
    padded.fill(255);
    QPainter p(&padded);
    p.drawImage(12, 12, scaled);
    return padded;
}

QString runMenuCropOcr(const QImage &crop) {
    static const QString tesseractBin = QStandardPaths::findExecutable(QStringLiteral("tesseract"));
    if (tesseractBin.isEmpty() || crop.isNull()) return {};

    const QImage prep = preprocessMenuCropForOcr(crop);
    if (prep.isNull()) return {};

    QTemporaryFile tf(QStringLiteral("wv_menu_ocr_XXXXXX.png"));
    if (!tf.open()) return {};
    const QString path = tf.fileName();
    tf.close();
    if (!prep.save(path, "PNG")) return {};

    static QString cachedMenuOcrLang;
    if (cachedMenuOcrLang.isEmpty()) {
        cachedMenuOcrLang = QStringLiteral("eng");
        QProcess lp;
        lp.start(tesseractBin, {QStringLiteral("--list-langs")});
        if (lp.waitForStarted(1500) && lp.waitForFinished(2500)) {
            const QString out = QString::fromUtf8(lp.readAllStandardOutput() + lp.readAllStandardError());
            if (out.contains(QLatin1String("chi_sim"), Qt::CaseInsensitive)) {
                cachedMenuOcrLang = QStringLiteral("chi_sim+eng");
            }
        }
    }

    QProcess p;
    p.start(tesseractBin, {path, QStringLiteral("stdout"), QStringLiteral("-l"), cachedMenuOcrLang,
                           QStringLiteral("--psm"), QStringLiteral("6")});
    if (!p.waitForFinished(3000) || p.exitCode() != 0) {
        return {};
    }
    return QString::fromUtf8(p.readAllStandardOutput()).trimmed();
}

QString normalizeMenuText(const QString &raw) {
    QString out;
    out.reserve(raw.size());
    for (const QChar ch : raw) {
        if (ch == QLatin1Char('&')) continue;
        if (ch.isLetterOrNumber() || (ch.unicode() >= 0x4E00 && ch.unicode() <= 0x9FFF)) {
            out.append(ch.toLower());
        } else if (ch.isSpace() || ch == QLatin1Char('-') || ch == QLatin1Char('_')) {
            if (!out.isEmpty() && out.back() != QLatin1Char(' ')) out.append(QLatin1Char(' '));
        }
    }
    return out.trimmed();
}

bool hasReadableIdentityText(const QString &text) {
    int meaningful = 0;
    for (const QChar ch : text) {
        if (ch.isLetter() || (ch.unicode() >= 0x4E00 && ch.unicode() <= 0x9FFF)) {
            meaningful += 1;
        }
    }
    return meaningful >= 2;
}

bool isCjkChar(QChar ch) {
    return ch.unicode() >= 0x4E00 && ch.unicode() <= 0x9FFF;
}

bool matchesAnyExpectedToken(const QString &observed, const QStringList &expectedList) {
    const QString normObs = normalizeMenuText(observed);
    if (normObs.isEmpty()) return false;
    const QStringList obsWords = normObs.split(QLatin1Char(' '), wv::kSkipEmptyParts);
    for (const QString &expRaw : expectedList) {
        const QString normExp = normalizeMenuText(expRaw);
        if (normExp.isEmpty()) continue;

        const bool hasCjk = std::any_of(normExp.cbegin(), normExp.cend(), isCjkChar);
        if (!hasCjk) {
            // T4: Strict whole-word or whole-phrase matching for English/Latin tokens
            // so "File" never matches "Profile" and "New" never matches "Renew membership".
            const QStringList expWords = normExp.split(QLatin1Char(' '), wv::kSkipEmptyParts);
            if (expWords.isEmpty()) continue;
            if (expWords.size() == 1) {
                if (obsWords.contains(expWords.first())) {
                    return true;
                }
            } else if (obsWords.size() >= expWords.size()) {
                for (int i = 0; i + expWords.size() <= obsWords.size(); ++i) {
                    bool phraseMatch = true;
                    for (int j = 0; j < expWords.size(); ++j) {
                        if (obsWords[i + j] != expWords[j]) {
                            phraseMatch = false;
                            break;
                        }
                    }
                    if (phraseMatch) return true;
                }
            }
        } else {
            // Explicit Chinese menu alias matching: exact match or bounded CJK token
            // (avoid matching compound nouns like "配置文件" when expecting top-level "文件").
            if (normObs == normExp || obsWords.contains(normExp)) {
                return true;
            }
            int pos = 0;
            while ((pos = normObs.indexOf(normExp, pos)) >= 0) {
                const bool leftIsCjk = (pos > 0 && isCjkChar(normObs.at(pos - 1)));
                const int endPos = pos + normExp.size();
                const bool rightIsCjk = (endPos < normObs.size() && isCjkChar(normObs.at(endPos)));
                if (!leftIsCjk && !rightIsCjk) {
                    return true;
                }
                pos += 1;
            }
        }
    }
    return false;
}

// Routes interactive input (hotkey / type_text) to an active harmless same-app modal dialog
// (e.g. "保护工作表", "插入函数", "Excel 选项") when the modal disables mainWindow in Win32.
// NEVER targets Wine crash dialogs or UNEXPECTED_APP_ERROR/ENV dialogs!
quint64 resolveActiveSameAppModal(IDisplayDriver *display,
                                  const WindowInfo &mainWindow,
                                  const QString &lastAction) {
    if (!display || mainWindow.windowId == 0) return mainWindow.windowId;
    const quint64 actId = display->activeWindow();
    if (actId == 0 || actId == mainWindow.windowId) return mainWindow.windowId;
    for (const WindowInfo &w : display->listWindows()) {
        if (w.windowId != actId) continue;
        if (StateKeeper::isWineCrashDialogWindow(w)) {
            return mainWindow.windowId;
        }
        const bool sameClass = !mainWindow.wmClass.isEmpty()
            && w.wmClass.compare(mainWindow.wmClass, Qt::CaseInsensitive) == 0;
        const bool samePid = (mainWindow.pid > 0 && w.pid == mainWindow.pid);
        if (!sameClass && !samePid) {
            return mainWindow.windowId;
        }
        const DialogObservation dob = StateKeeper::inspectDialogNonMasking(
            w, QString(), QString(), lastAction, 1000, StateSignatures{});
        if (dob.reasonCode == QLatin1String("UNEXPECTED_APP_ERROR_DIALOG")
            || dob.reasonCode == QLatin1String("UNEXPECTED_ENV_DIALOG")) {
            return mainWindow.windowId;
        }
        return actId;
    }
    return mainWindow.windowId;
}

} // namespace

void UiActions::registerActions(StepExecutor &executor) {
    executor.registerHandler(QStringLiteral("capture_frame"), &UiActions::captureFrame);
    executor.registerHandler(QStringLiteral("assert_frame_not_blank"), &UiActions::assertFrameNotBlank);
    executor.registerHandler(QStringLiteral("hotkey"), &UiActions::hotkey);
    executor.registerHandler(QStringLiteral("assert_menu_state"), &UiActions::assertMenuState);
    executor.registerHandler(QStringLiteral("assert_window_responsive"), &LifecycleStrategy::assertResponsive);
    executor.registerHandler(QStringLiteral("click"), &UiActions::click);
    executor.registerHandler(QStringLiteral("assert_visible"), &UiActions::assertVisible);
    executor.registerHandler(QStringLiteral("assert_visual_match"), &UiActions::assertVisualMatch);
    executor.registerHandler(QStringLiteral("type_text"), &UiActions::typeText);
    executor.registerHandler(QStringLiteral("type_unique_token"), &UiActions::typeUniqueToken);
    executor.registerHandler(QStringLiteral("resize_window"), &UiActions::resizeWindow);
}

StepResult UiActions::captureFrame(const StepSpec &step,
                                   StepExecutionContext &ctx,
                                   RunSession &session,
                                   RunRecorder &recorder) {
    StepResult sr;
    sr.stepId = step.id;
    sr.action = step.action;
    sr.expected = QStringLiteral("Captured non-null window frame");

    QElapsedTimer t;
    t.start();

    IDisplayDriver *display = session.display();
    (void)GuiLifecycle::ensureLiveMainWindow(session, &recorder);
    if (!display || session.mainWindow.windowId == 0) {
        sr.durationMs = t.elapsed();
        sr.outcome = StepOutcome::Blocked;
        sr.reasonCode = QStringLiteral("NO_TARGET_WINDOW");
        sr.observed = QStringLiteral("No active target window available for capture_frame");
        return sr;
    }

    const QImage frame = display->captureWindow(session.mainWindow.windowId);
    const QImage rootEv = recorder.captureRootEvidenceFrame(session.mainWindow.windowId);
    if (frame.isNull() && rootEv.isNull()) {
        sr.durationMs = t.elapsed();
        sr.outcome = StepOutcome::Blocked;
        sr.reasonCode = QStringLiteral("DISPLAY_CAPTURE_FAILED");
        sr.observed = QStringLiteral("Step %1 (capture_frame) blocked: display driver returned null image").arg(step.id);
        return sr;
    }

    const QString tag = step.params.value(QLatin1String("tag")).toString(ctx.caseId + QLatin1Char('_') + step.id);
    // Item #3: Save fullscreen root screenshot for step evidence so overlaid dialogs never appear as black boxes!
    const QString ev = recorder.saveScreenshot(tag, !rootEv.isNull() ? rootEv : frame);
    if (!ev.isEmpty()) {
        sr.evidencePaths.append(ev);
        ctx.caseEvidence.append(ev);
    }

    const QString bindKey = step.params.value(QLatin1String("bind")).toString().trimmed();
    if (!bindKey.isEmpty()) {
        ctx.boundFrames.insert(bindKey, !frame.isNull() ? frame : rootEv);
    }

    recorder.emitFrame(!rootEv.isNull() ? rootEv : frame, HudEvent{ctx.caseId, tag, session.mainWindow.geometry, false});
    sr.durationMs = t.elapsed();
    sr.outcome = StepOutcome::Pass;
    const QImage &szImg = !rootEv.isNull() ? rootEv : frame;
    sr.observed = QStringLiteral("Captured %1x%2 frame").arg(szImg.width()).arg(szImg.height());
    return sr;
}

StepResult UiActions::assertFrameNotBlank(const StepSpec &step,
                                          StepExecutionContext &ctx,
                                          RunSession &session,
                                          RunRecorder &recorder) {
    StepResult sr;
    sr.stepId = step.id;
    sr.action = step.action;
    sr.isAssertion = true;
    sr.expected = QStringLiteral("Non-blank rendered window frame");

    QElapsedTimer t;
    t.start();

    IDisplayDriver *display = session.display();
    (void)GuiLifecycle::ensureLiveMainWindow(session, &recorder);
    if (!display || session.mainWindow.windowId == 0) {
        sr.durationMs = t.elapsed();
        sr.outcome = StepOutcome::Blocked;
        sr.reasonCode = QStringLiteral("NO_TARGET_WINDOW");
        sr.observed = QStringLiteral("No target window available for assert_frame_not_blank");
        return sr;
    }

    const QImage frame = display->captureWindow(session.mainWindow.windowId);
    if (frame.isNull()) {
        sr.durationMs = t.elapsed();
        sr.outcome = StepOutcome::Blocked;
        sr.reasonCode = QStringLiteral("DISPLAY_CAPTURE_FAILED");
        sr.observed = QStringLiteral("Step %1 (assert_frame_not_blank) blocked: display returned null image").arg(step.id);
        return sr;
    }

    const FrameBlankAnalysis b = IDisplayDriver::analyzeBlankness(frame);
    sr.durationMs = t.elapsed();
    sr.assertionExecuted = true;
    if (!b.valid || b.isBlank) {
        const QString ev = recorder.saveScreenshot(
            QStringLiteral("%1_%2_blank").arg(ctx.caseId, step.id),
            recorder.captureRootEvidenceFrame(session.mainWindow.windowId));
        if (!ev.isEmpty()) {
            sr.evidencePaths.append(ev);
            ctx.caseEvidence.append(ev);
        }
        sr.outcome = StepOutcome::Fail;
        sr.reasonCode = QStringLiteral("FRAME_BLANK");
        sr.observed = QStringLiteral("Blank frame (dominantColorRatio=%1, lumaStdDev=%2)")
                          .arg(b.dominantColorRatio, 0, 'f', 3)
                          .arg(b.lumaStdDev, 0, 'f', 2);
        return sr;
    }

    sr.outcome = StepOutcome::Pass;
    sr.observed = QStringLiteral("Non-blank (dominantColorRatio=%1, lumaStdDev=%2)")
                      .arg(b.dominantColorRatio, 0, 'f', 3)
                      .arg(b.lumaStdDev, 0, 'f', 2);
    return sr;
}

StepResult UiActions::hotkey(const StepSpec &step,
                             StepExecutionContext &ctx,
                             RunSession &session,
                             RunRecorder &recorder) {
    StepResult sr;
    sr.stepId = step.id;
    sr.action = step.action;

    const QJsonArray keyArr = step.params.value(QLatin1String("keys")).toArray();
    QStringList keys;
    for (const QJsonValue &kv : keyArr) {
        keys.append(kv.toString());
    }

    // Safety guard: forbid non-exit AI/dynamic cases from killing the application mid-run via Alt+F4 / Ctrl+Q / Ctrl+F4
    if (ctx.caseId != QLatin1String("BASE-06")) {
        bool hasAlt = false, hasCtrl = false, hasF4 = false, hasQ = false;
        for (const QString &k : keys) {
            if (k.compare(QLatin1String("Alt"), Qt::CaseInsensitive) == 0) hasAlt = true;
            else if (k.compare(QLatin1String("Ctrl"), Qt::CaseInsensitive) == 0) hasCtrl = true;
            else if (k.compare(QLatin1String("F4"), Qt::CaseInsensitive) == 0) hasF4 = true;
            else if (k.compare(QLatin1String("Q"), Qt::CaseInsensitive) == 0) hasQ = true;
        }
        const bool isClosingCombo = (hasAlt && hasF4) || (hasCtrl && hasQ) || (hasCtrl && hasF4);
        if (isClosingCombo && (ctx.caseId.startsWith(QLatin1String("TC-AI-"))
                               || ctx.caseId.startsWith(QLatin1String("TC-UI-"))
                               || ctx.caseId.startsWith(QLatin1String("TC-DOC-"))
                               || ctx.caseId.startsWith(QLatin1String("TC-LIFE-")))) {
            sr.outcome = StepOutcome::Blocked;
            sr.reasonCode = QStringLiteral("DANGEROUS_CLOSE_SHORTCUT_BLOCKED");
            sr.expected = QStringLiteral("Non-destructive shortcut");
            sr.observed = QStringLiteral("Blocked window-closing shortcut [%1] outside BASE-06 to preserve live app window")
                              .arg(keys.join(QLatin1Char('+')));
            return sr;
        }
    }

    (void)GuiLifecycle::ensureLiveMainWindow(session, &recorder);
    sr.expected = QStringLiteral("Activate window 0x%1 and send hotkey [%2]")
                      .arg(session.mainWindow.windowId, 0, 16)
                      .arg(keys.join(QLatin1Char('+')));

    QElapsedTimer t;
    t.start();

    IDisplayDriver *display = session.display();
    if (!display || session.mainWindow.windowId == 0) {
        sr.durationMs = t.elapsed();
        sr.outcome = StepOutcome::Blocked;
        sr.reasonCode = QStringLiteral("NO_TARGET_WINDOW");
        sr.observed = QStringLiteral("No active target window available for hotkey");
        return sr;
    }
    (void)dismissForeignExternalBrowserIfOccluding(display, session);

    const QImage beforeFrame = display->captureWindow(session.mainWindow.windowId);
    const QImage beforeRoot = recorder.captureRootEvidenceFrame(session.mainWindow.windowId);
    QString beforeTitle = session.mainWindow.title;
    QSet<quint64> beforeWinIds;
    for (const WindowInfo &w : display->listWindows()) {
        beforeWinIds.insert(w.windowId);
        if (w.windowId == session.mainWindow.windowId && !w.title.isEmpty()) {
            beforeTitle = w.title;
        }
    }
    QSet<quint64> beforePopupIds;
    if (display->supportsPopupObservation()) {
        for (const PopupWindowInfo &p : display->listOverrideRedirectPopups()) {
            beforePopupIds.insert(p.windowId);
        }
    }

    const bool isPureEscape = (keys.size() == 1
                               && keys.first().compare(QLatin1String("Escape"), Qt::CaseInsensitive) == 0);
    const quint64 dispatchWinId = resolveActiveSameAppModal(
        display, session.mainWindow, session.lastExecutedAction);

    const KeyComboResult kr = display->sendKeyCombo(keys, dispatchWinId, session.options().cancelFlag);
    if (kr.ok && isPureEscape) {
        QThread::msleep(120);
        const quint64 actAfterEsc = display->activeWindow();
        if (actAfterEsc != 0 && actAfterEsc != session.mainWindow.windowId) {
            // Some app modal/optional-login dialogs (including cross-process cloud login prompts like
            // WPS wpscloudsvr / Office AAD broker) or app-spawned external browsers (Help -> Firefox/Chromium)
            // ignore Escape and only dismiss via WM_DELETE_WINDOW; close only verified non-crash modals,
            // optional login dialogs, or foreign external helper browsers (never when testing a browser app!).
            const bool isBrowserTarget = (session.result().plan.appProfile == QLatin1String("PROFILE_BROWSER_NET"));
            for (const WindowInfo &w : display->listWindows()) {
                if (w.windowId != actAfterEsc) continue;
                if (StateKeeper::isWineCrashDialogWindow(w)) break;
                const bool sameClass = !session.mainWindow.wmClass.isEmpty()
                    && w.wmClass.compare(session.mainWindow.wmClass, Qt::CaseInsensitive) == 0;
                const bool samePid = (session.mainWindow.pid > 0 && w.pid > 0 && w.pid == session.mainWindow.pid);
                bool isExternalBrowser = false;
                if (!isBrowserTarget && !sameClass && !samePid) {
                    const QString hay = (w.wmClass + QLatin1Char(' ') + w.title).toLower();
                    static const QStringList kExtHelpers = {
                        QStringLiteral("firefox"), QStringLiteral("mozilla"), QStringLiteral("navigator"),
                        QStringLiteral("chromium"), QStringLiteral("google-chrome"), QStringLiteral("chrome"),
                        QStringLiteral("winebrowser"), QStringLiteral("iexplore"), QStringLiteral("msedge"),
                        QStringLiteral("epiphany"), QStringLiteral("evince"), QStringLiteral("okular"),
                    };
                    for (const QString &tok : kExtHelpers) {
                        if (hay.contains(tok)) {
                            isExternalBrowser = true;
                            break;
                        }
                    }
                }
                if (isExternalBrowser
                    || GuiLifecycle::isLoginDialogWindow(w)
                    || (actAfterEsc == dispatchWinId
                        && GuiLifecycle::isLikelyModalOrUtilityDialog(w, session.mainWindow))) {
                    (void)display->closeWindow(actAfterEsc);
                    QThread::msleep(isExternalBrowser ? 240 : 150);
                }
                break;
            }
        }
        if (display->activeWindow() != session.mainWindow.windowId) {
            (void)display->activateWindow(session.mainWindow.windowId);
        }
    }
    sr.durationMs = t.elapsed();
    sr.extra = QJsonObject{
        {"keys", keyArr},
        {"key_events", toJsonStringArray(kr.sentEvents)},
    };

    if (!kr.ok) {
        if (kr.reasonCode == QLatin1String("CANCELLED")) {
            session.result().runStatus = RunStatus::Cancelled;
            sr.outcome = StepOutcome::Cancelled;
            sr.reasonCode = QStringLiteral("CANCELLED");
            sr.observed = kr.detail;
        } else {
            sr.outcome = StepOutcome::Blocked;
            sr.reasonCode = kr.reasonCode;
            sr.observed = kr.detail;
        }
        return sr;
    }

    // F4 & F5: Observe real business state change (title, window set, or visual frame diff) after hotkey!
    ctx.hadInteractiveAction = true;
    sr.dispatchStatus = DispatchStatus::Dispatched;

    const bool requireObs = step.params.value(QLatin1String("require_observable_effect")).toBool(false);
    const bool expectTitleChange = step.params.value(QLatin1String("expect_title_change")).toBool(false);
    const QString expectedTitleRegex = step.params.value(QLatin1String("expected_title_regex")).toString().trimmed();
    // On 1280x800 (~1M px), a single-cell Bold/Italic/Underline/Undo/Formula change touches ~60-800 px (0.00006-0.0008),
    // while static no-op frames have literally 0.0000 diff.
    const double minVisualDiff = step.params.value(QLatin1String("min_visual_diff_ratio")).toDouble(0.00005);

    bool isCtrlN = false;
    {
        bool hasCtrl = false, hasN = false;
        for (const QString &k : keys) {
            if (k.compare(QLatin1String("Ctrl"), Qt::CaseInsensitive) == 0) hasCtrl = true;
            else if (k.compare(QLatin1String("N"), Qt::CaseInsensitive) == 0) hasN = true;
        }
        isCtrlN = hasCtrl && hasN && keys.size() == 2;
    }

    if (requireObs || expectTitleChange || !expectedTitleRegex.isEmpty() || !ctx.caseId.startsWith(QLatin1String("BASE-"))) {
        QThread::msleep(isCtrlN ? 250 : 120);
    }

    QString afterTitle = beforeTitle;
    QSet<quint64> afterWinIds;
    QList<WindowInfo> afterWins;
    bool mainStillPresent = false;
    WindowInfo newlyOpenedSdiWin;
    auto pollAfterState = [&]() {
        afterTitle = beforeTitle;
        afterWinIds.clear();
        afterWins = display->listWindows();
        mainStillPresent = false;
        newlyOpenedSdiWin = WindowInfo{};
        for (const WindowInfo &w : afterWins) {
            afterWinIds.insert(w.windowId);
            if (w.windowId == session.mainWindow.windowId) {
                mainStillPresent = true;
                if (!w.title.isEmpty()) afterTitle = w.title;
            } else if (!beforeWinIds.contains(w.windowId)
                       && w.geometry.width() >= 500 && w.geometry.height() >= 360
                       && !StateKeeper::isWineCrashDialogWindow(w)) {
                const bool sameClass = !session.mainWindow.wmClass.isEmpty()
                    && w.wmClass.compare(session.mainWindow.wmClass, Qt::CaseInsensitive) == 0;
                const bool samePid = (session.mainWindow.pid > 0 && w.pid == session.mainWindow.pid);
                if (sameClass || samePid) {
                    newlyOpenedSdiWin = w;
                }
            }
        }
    };
    pollAfterState();
    // Wine SDI apps (Excel/Word Ctrl+N) often take 300-1000ms to map the new workbook window.
    if (isCtrlN && beforeWinIds == afterWinIds && afterTitle == beforeTitle) {
        QElapsedTimer ctrlNWait;
        ctrlNWait.start();
        while (ctrlNWait.elapsed() < 1200 && !session.isCancelled()) {
            QThread::msleep(150);
            pollAfterState();
            if (beforeWinIds != afterWinIds || afterTitle != beforeTitle) break;
        }
    }
    if (newlyOpenedSdiWin.windowId != 0) {
        session.mainWindow = newlyOpenedSdiWin;
        mainStillPresent = true;
        if (!newlyOpenedSdiWin.title.isEmpty()) afterTitle = newlyOpenedSdiWin.title;
        (void)display->activateWindow(session.mainWindow.windowId);
    }
    const QImage afterFrame = mainStillPresent ? display->captureWindow(session.mainWindow.windowId) : QImage();
    const QImage afterRoot = recorder.captureRootEvidenceFrame(session.mainWindow.windowId);

    QSet<quint64> afterPopupIds;
    if (display->supportsPopupObservation()) {
        for (const PopupWindowInfo &p : display->listOverrideRedirectPopups()) {
            afterPopupIds.insert(p.windowId);
        }
    }
    const bool titleChanged = !beforeTitle.isEmpty() && !afterTitle.isEmpty() && (beforeTitle != afterTitle);
    const bool winSetChanged = (beforeWinIds != afterWinIds);
    const bool popupSetChanged = (beforePopupIds != afterPopupIds);
    double visualDiffRatio = 0.0;
    if (!beforeFrame.isNull() && !afterFrame.isNull()) {
        const ImageDiffResult diff = ImageDiff::compare(beforeFrame, afterFrame, QRect(), 10);
        if (diff.comparable) {
            visualDiffRatio = diff.pixelDiffRatio;
        }
    }
    if (visualDiffRatio < minVisualDiff && !beforeRoot.isNull() && !afterRoot.isNull()) {
        const ImageDiffResult rdiff = ImageDiff::compare(beforeRoot, afterRoot, QRect(), 10);
        if (rdiff.comparable && rdiff.pixelDiffRatio > visualDiffRatio) {
            visualDiffRatio = rdiff.pixelDiffRatio;
        }
    }
    const bool visualChanged = (visualDiffRatio >= minVisualDiff);
    const bool observedEffect = titleChanged || winSetChanged || popupSetChanged || visualChanged;
    if (observedEffect) {
        ctx.hadObservableBusinessEffect = true;
        sr.verificationStatus = VerificationStatus::Verified;
    } else {
        sr.verificationStatus = VerificationStatus::Unverified;
    }

    // F5 + Item #3: Capture fullscreen root before/after frame evidence on non-baseline hotkey steps
    if (!ctx.caseId.startsWith(QLatin1String("BASE-")) && (!beforeRoot.isNull() || !beforeFrame.isNull())) {
        const QString bEv = recorder.saveScreenshot(
            QStringLiteral("%1_%2_before").arg(ctx.caseId, step.id),
            !beforeRoot.isNull() ? beforeRoot : beforeFrame);
        const QString aEv = recorder.saveScreenshot(
            QStringLiteral("%1_%2_after").arg(ctx.caseId, step.id),
            !afterRoot.isNull() ? afterRoot : afterFrame);
        if (!bEv.isEmpty()) {
            sr.beforeFrameThumb = bEv;
            sr.evidencePaths.append(bEv);
            ctx.caseEvidence.append(bEv);
        }
        if (!aEv.isEmpty()) {
            sr.afterFrameThumb = aEv;
            sr.evidencePaths.append(aEv);
            ctx.caseEvidence.append(aEv);
        }
    }

    sr.extra.insert(QStringLiteral("before_title"), beforeTitle);
    sr.extra.insert(QStringLiteral("after_title"), afterTitle);
    sr.extra.insert(QStringLiteral("title_changed"), titleChanged);
    sr.extra.insert(QStringLiteral("window_set_changed"), winSetChanged);
    sr.extra.insert(QStringLiteral("visual_diff_ratio"), std::round(visualDiffRatio * 10000.0) / 10000.0);
    sr.extra.insert(QStringLiteral("business_effect_observed"), observedEffect);

    if (isCtrlN && observedEffect) {
        session.satisfiedPreconditions.insert(QStringLiteral("NEW_DOC_OPENED"));
    }

    const bool hasExplicitEffectAssertion = requireObs || expectTitleChange || !expectedTitleRegex.isEmpty();
    if (hasExplicitEffectAssertion) {
        sr.isAssertion = true;
        sr.assertionExecuted = true;
        if (expectTitleChange && !titleChanged) {
            sr.verificationStatus = VerificationStatus::Contradicted;
            sr.outcome = StepOutcome::Fail;
            sr.reasonCode = isCtrlN ? QStringLiteral("NEW_DOC_NOT_OPENED") : QStringLiteral("HOTKEY_NO_TITLE_CHANGE");
            sr.observed = QStringLiteral("Hotkey [%1] produced no window title change ('%2')")
                              .arg(keys.join(QLatin1Char('+')), afterTitle);
            return sr;
        }
        if (!expectedTitleRegex.isEmpty()) {
            const QRegularExpression re(expectedTitleRegex);
            if (!re.isValid() || !re.match(afterTitle).hasMatch()) {
                sr.verificationStatus = VerificationStatus::Contradicted;
                sr.outcome = StepOutcome::Fail;
                sr.reasonCode = QStringLiteral("HOTKEY_TITLE_MISMATCH");
                sr.observed = QStringLiteral("Window title '%1' did not match regex '%2' after [%3]")
                                  .arg(afterTitle, expectedTitleRegex, keys.join(QLatin1Char('+')));
                return sr;
            }
        }
        if (requireObs && !observedEffect) {
            sr.verificationStatus = VerificationStatus::Contradicted;
            sr.outcome = StepOutcome::Fail;
            sr.reasonCode = isCtrlN ? QStringLiteral("NEW_DOC_NOT_OPENED") : QStringLiteral("HOTKEY_NO_OBSERVABLE_EFFECT");
            sr.observed = QStringLiteral("Hotkey [%1] produced no observable title, window, or visual change (diff=%2)")
                              .arg(keys.join(QLatin1Char('+'))).arg(visualDiffRatio, 0, 'f', 4);
            return sr;
        }
        ctx.hadNonLivenessAssertion = true;
    }

    sr.durationMs = t.elapsed();
    sr.outcome = StepOutcome::Pass;
    sr.observed = kr.detail;
    return sr;
}

StepResult UiActions::assertMenuState(const StepSpec &step,
                                      StepExecutionContext &ctx,
                                      RunSession &session,
                                      RunRecorder &recorder) {
    StepResult sr;
    sr.stepId = step.id;
    sr.action = step.action;
    sr.isAssertion = true;

    const QString expectedState = step.params.value(QLatin1String("expected")).toString();
    const int timeoutMs = step.params.value(QLatin1String("timeout_ms")).toInt(3000);
    const QString bindKey = step.params.value(QLatin1String("bind")).toString().trimmed();
    const QString baselineRef = step.params.value(QLatin1String("baseline_ref")).toString().trimmed();

    sr.expected = QStringLiteral("Anchored menu state '%1' on target window 0x%2 within %3 ms")
                      .arg(expectedState)
                      .arg(session.mainWindow.windowId, 0, 16)
                      .arg(timeoutMs);

    QElapsedTimer stepTimer;
    stepTimer.start();

    IDisplayDriver *display = session.display();
    (void)GuiLifecycle::ensureLiveMainWindow(session, &recorder);
    if (!display || session.mainWindow.windowId == 0) {
        sr.durationMs = stepTimer.elapsed();
        sr.outcome = StepOutcome::Blocked;
        sr.reasonCode = QStringLiteral("NO_TARGET_WINDOW");
        sr.observed = QStringLiteral("No active target window available for assert_menu_state");
        return sr;
    }

    // R2: Pixel diff alone is insufficient; backend MUST provide popup/menu observation probe
    if (!display->supportsPopupObservation()) {
        sr.durationMs = stepTimer.elapsed();
        sr.outcome = StepOutcome::Blocked;
        sr.reasonCode = QStringLiteral("MENU_OBSERVATION_UNSUPPORTED");
        sr.observed = QStringLiteral("Display backend does not support menu/popup observation; pixel diff alone is insufficient");
        return sr;
    }

    QImage baselineImg;
    if (!baselineRef.isEmpty()) {
        baselineImg = ctx.boundFrames.value(baselineRef);
        if (baselineImg.isNull()) {
            sr.durationMs = stepTimer.elapsed();
            sr.outcome = StepOutcome::Blocked;
            sr.reasonCode = QStringLiteral("BASELINE_EVIDENCE_MISSING");
            sr.observed = QStringLiteral("Step %1 (assert_menu_state) missing bound baseline '%2' in current case context")
                              .arg(step.id, baselineRef);
            return sr;
        }
    }

    const QRect observeRect = menuObserveRectFor(session.mainWindow);
    const qint64 deadlineMs = session.elapsedMs() + timeoutMs;

    bool matched = false;
    QImage lastImg;
    int lastAnchoredPopups = 0;
    double lastOverallDiff = 0.0;
    double lastPopupDiff = 0.0;
    bool hadDiff = false;
    bool lastPopupRenderedContent = false;
    PopupWindowInfo matchedPopup;
    QRect matchedPopupLocal;

    while (true) {
        if (session.isCancelled()) {
            session.result().runStatus = RunStatus::Cancelled;
            sr.durationMs = stepTimer.elapsed();
            sr.outcome = StepOutcome::Cancelled;
            sr.reasonCode = QStringLiteral("CANCELLED");
            sr.observed = QStringLiteral("Cancelled while observing menu state");
            return sr;
        }

        lastImg = display->captureRegion(observeRect);
        if (lastImg.isNull()) {
            sr.durationMs = stepTimer.elapsed();
            sr.outcome = StepOutcome::Blocked;
            sr.reasonCode = QStringLiteral("DISPLAY_CAPTURE_FAILED");
            sr.observed = QStringLiteral("Step %1 (assert_menu_state) blocked: captureRegion returned null image").arg(step.id);
            return sr;
        }

        const QList<PopupWindowInfo> anchoredPopups = matchingAnchoredMenuPopups(display, session.mainWindow);
        lastAnchoredPopups = anchoredPopups.size();
        hadDiff = false;
        lastOverallDiff = 0.0;
        lastPopupDiff = 0.0;
        lastPopupRenderedContent = false;
        matchedPopup = PopupWindowInfo{};
        matchedPopupLocal = QRect{};

        if (!baselineImg.isNull()) {
            const ImageDiffResult diff = ImageDiff::compare(baselineImg, lastImg);
            if (!diff.comparable) {
                sr.durationMs = stepTimer.elapsed();
                sr.outcome = StepOutcome::Blocked;
                sr.reasonCode = QStringLiteral("OBSERVATION_INCOMPARABLE");
                sr.observed = QStringLiteral("Step %1 (assert_menu_state) blocked: %2").arg(step.id, diff.nonComparableReason);
                return sr;
            }
            hadDiff = true;
            lastOverallDiff = diff.pixelDiffRatio;
        }

        // Verify recognizable rendered content inside any anchored popup's bounds (R2 / T4)
        for (const PopupWindowInfo &pop : anchoredPopups) {
            const QRect popupLocal = pop.geometry
                                         .translated(-observeRect.x(), -observeRect.y())
                                         .intersected(lastImg.rect());
            if (popupLocal.width() < 20 || popupLocal.height() < 16) continue;
            const QImage popupCrop = lastImg.copy(popupLocal);
            const FrameBlankAnalysis popupBlank = IDisplayDriver::analyzeBlankness(popupCrop);
            if (!baselineImg.isNull()) {
                const ImageDiffResult pd = ImageDiff::compare(baselineImg.copy(popupLocal), popupCrop);
                if (pd.comparable) {
                    if (pd.pixelDiffRatio > lastPopupDiff) {
                        lastPopupDiff = pd.pixelDiffRatio;
                    }
                    if (popupBlank.valid && !popupBlank.isBlank
                        && (pd.pixelDiffRatio >= 0.05 || lastOverallDiff >= 0.005)) {
                        lastPopupRenderedContent = true;
                        matchedPopup = pop;
                        matchedPopupLocal = popupLocal;
                    }
                }
            } else if (popupBlank.valid && !popupBlank.isBlank) {
                lastPopupRenderedContent = true;
                matchedPopup = pop;
                matchedPopupLocal = popupLocal;
            }
        }

        if (expectedState == QLatin1String("open")) {
            // Strictly require an anchored menu popup with rendered content;
            // arbitrary corner pixel changes or tooltips NEVER satisfy menu-open (R2 / T4)!
            if (lastAnchoredPopups > 0 && lastPopupRenderedContent) {
                matched = true;
                break;
            }
        } else {
            const bool noAnchoredPopup = (lastAnchoredPopups == 0);
            const bool visualRestored = (!hadDiff) || (lastOverallDiff <= 0.002);
            if (noAnchoredPopup && visualRestored) {
                matched = true;
                break;
            }
        }

        const qint64 rem = session.remainingBudgetMs(deadlineMs);
        if (rem <= 0) break;
        QThread::msleep(static_cast<unsigned long>(std::min<qint64>(80, rem)));
    }

    QStringList expectedMenuNames = readStringArrayParam(step.params, QStringLiteral("expected_menu_names"));
    const QString singleMenuName = step.params.value(QLatin1String("menu_name")).toString().trimmed();
    if (!singleMenuName.isEmpty() && !expectedMenuNames.contains(singleMenuName)) {
        expectedMenuNames.append(singleMenuName);
    }
    const QStringList expectedMenuItems = readStringArrayParam(step.params, QStringLiteral("expected_menu_items"));

    QString identitySource = QStringLiteral("not_required");
    QString observedMenuLabel;
    QStringList observedMenuItems;

    // T4: When expected menu names/items are declared on expected=open, verify menu identity!
    if (matched && expectedState == QLatin1String("open")
        && (!expectedMenuNames.isEmpty() || !expectedMenuItems.isEmpty())) {
        if (!matchedPopup.menuLabel.trimmed().isEmpty() || !matchedPopup.menuItems.isEmpty()) {
            identitySource = QStringLiteral("driver_metadata");
            observedMenuLabel = matchedPopup.menuLabel.trimmed();
            observedMenuItems = matchedPopup.menuItems;
        } else {
            // Fall back to highlight-normalized OCR on the menu bar header above popup + popup interior
            const int barX = std::max(0, matchedPopupLocal.left() - 4);
            const int barTop = std::max(0, matchedPopupLocal.top() - 24);
            const int barW = std::min(std::max(90, matchedPopupLocal.width()), lastImg.width() - barX);
            const int barH = std::max(0, matchedPopupLocal.top() - barTop);
            if (barW >= 16 && barH >= 10) {
                const QString rawBar = runMenuCropOcr(lastImg.copy(QRect(barX, barTop, barW, barH)));
                if (hasReadableIdentityText(rawBar)) {
                    observedMenuLabel = rawBar.split(QLatin1Char('\n')).first().trimmed();
                }
            }
            const QRect innerPop = matchedPopupLocal.adjusted(2, 2, -2, -2).intersected(lastImg.rect());
            if (innerPop.width() >= 16 && innerPop.height() >= 12) {
                const QString rawPop = runMenuCropOcr(lastImg.copy(innerPop));
                for (const QString &ln : rawPop.split(QLatin1Char('\n'))) {
                    const QString t = ln.trimmed();
                    if (hasReadableIdentityText(t)) {
                        observedMenuItems.append(t);
                    }
                }
            }
            identitySource = (!observedMenuLabel.isEmpty() || !observedMenuItems.isEmpty())
                ? QStringLiteral("ocr_menu_crop")
                : QStringLiteral("none");
        }

        sr.durationMs = stepTimer.elapsed();
        sr.extra = QJsonObject{
            {"anchored_popups", lastAnchoredPopups},
            {"pixel_diff", lastOverallDiff},
            {"popup_diff", lastPopupDiff},
            {"popup_rendered_content", lastPopupRenderedContent},
            {"identity_source", identitySource},
            {"observed_menu_label", observedMenuLabel},
            {"observed_menu_items", toJsonStringArray(observedMenuItems)},
        };

        if (identitySource == QLatin1String("none")) {
            const QString ev = recorder.saveScreenshot(
                QStringLiteral("%1_%2_menu_identity_unverifiable").arg(ctx.caseId, step.id), lastImg);
            if (!ev.isEmpty()) {
                sr.evidencePaths.append(ev);
                ctx.caseEvidence.append(ev);
            }
            sr.assertionExecuted = false;
            sr.outcome = StepOutcome::Blocked;
            sr.reasonCode = QStringLiteral("MENU_IDENTITY_UNVERIFIABLE");
            sr.observed = QStringLiteral("Menu popup opened (anchored_popups=%1), but no readable menu label/items identity signal was available")
                              .arg(lastAnchoredPopups);
            // Dismiss the popup we opened after evidence capture so downstream cases are not polluted
            (void)display->sendKeyCombo(QStringList{QStringLiteral("Escape")}, session.mainWindow.windowId, session.options().cancelFlag);
            (void)display->sendKeyCombo(QStringList{QStringLiteral("Escape")}, session.mainWindow.windowId, session.options().cancelFlag);
            return sr;
        }

        const bool labelChecked = !expectedMenuNames.isEmpty() && !observedMenuLabel.isEmpty();
        const bool labelMatched = labelChecked && matchesAnyExpectedToken(observedMenuLabel, expectedMenuNames);
        const bool itemsChecked = !expectedMenuItems.isEmpty() && !observedMenuItems.isEmpty();
        bool itemsMatched = false;
        if (itemsChecked) {
            for (const QString &it : observedMenuItems) {
                if (matchesAnyExpectedToken(it, expectedMenuItems)) {
                    itemsMatched = true;
                    break;
                }
            }
        }

        const bool labelContradicts = labelChecked && !labelMatched;
        const bool itemsContradict = itemsChecked && !itemsMatched;
        const bool anyPositiveMatch = labelMatched || itemsMatched;

        if (labelContradicts || itemsContradict || !anyPositiveMatch) {
            const QString ev = recorder.saveScreenshot(
                QStringLiteral("%1_%2_wrong_menu").arg(ctx.caseId, step.id), lastImg);
            if (!ev.isEmpty()) {
                sr.evidencePaths.append(ev);
                ctx.caseEvidence.append(ev);
            }
            sr.assertionExecuted = true;
            sr.outcome = StepOutcome::Fail;
            sr.reasonCode = QStringLiteral("WRONG_MENU_OPENED");
            sr.observed = QStringLiteral("Opened wrong menu (source=%1, label='%2', items=[%3]; expected names=[%4], items=[%5])")
                              .arg(identitySource,
                                   observedMenuLabel,
                                   observedMenuItems.join(QStringLiteral(", ")),
                                   expectedMenuNames.join(QStringLiteral(", ")),
                                   expectedMenuItems.join(QStringLiteral(", ")));
            // Dismiss the opened menu after saving failure screenshot so downstream cases (e.g. BASE-06 return_key) are unaffected
            (void)display->sendKeyCombo(QStringList{QStringLiteral("Escape")}, session.mainWindow.windowId, session.options().cancelFlag);
            (void)display->sendKeyCombo(QStringList{QStringLiteral("Escape")}, session.mainWindow.windowId, session.options().cancelFlag);
            return sr;
        }
    }

    const QString obsStr = QStringLiteral("anchored_popups=%1, pixel_diff=%2, popup_diff=%3%4%5")
                               .arg(lastAnchoredPopups)
                               .arg(lastOverallDiff, 0, 'f', 4)
                               .arg(lastPopupDiff, 0, 'f', 4)
                               .arg(hadDiff ? QString() : QStringLiteral(" (baseline capture)"))
                               .arg(identitySource != QLatin1String("not_required")
                                        ? QStringLiteral(", menu_id=%1[%2]").arg(identitySource,
                                                                                 !observedMenuLabel.isEmpty()
                                                                                     ? observedMenuLabel
                                                                                     : observedMenuItems.join(QStringLiteral("/")))
                                        : QString());

    sr.durationMs = stepTimer.elapsed();
    sr.assertionExecuted = true;
    sr.extra = QJsonObject{
        {"anchored_popups", lastAnchoredPopups},
        {"pixel_diff", lastOverallDiff},
        {"popup_diff", lastPopupDiff},
        {"popup_rendered_content", lastPopupRenderedContent},
        {"identity_source", identitySource},
        {"observed_menu_label", observedMenuLabel},
        {"observed_menu_items", toJsonStringArray(observedMenuItems)},
    };

    if (matched) {
        const QString shotTag = QStringLiteral("%1_%2_menu_%3").arg(ctx.caseId, step.id, expectedState);
        const QString ev = recorder.saveScreenshot(shotTag, lastImg);
        if (!ev.isEmpty()) {
            sr.evidencePaths.append(ev);
            ctx.caseEvidence.append(ev);
        }
        if (!bindKey.isEmpty()) {
            ctx.boundFrames.insert(bindKey, lastImg);
        }
        if (expectedState == QLatin1String("open")) {
            ctx.observedMenuOpened = true;
        } else if (expectedState == QLatin1String("closed") && ctx.observedMenuOpened) {
            ctx.observedMenuClosedAfterOpen = true;
        }
        recorder.emitFrame(lastImg, HudEvent{ctx.caseId, QStringLiteral("Menu %1").arg(expectedState), session.mainWindow.geometry, false});
        sr.outcome = StepOutcome::Pass;
        sr.observed = obsStr;
        return sr;
    }

    const QString shotTag = QStringLiteral("%1_%2_menu_%3_timeout").arg(ctx.caseId, step.id, expectedState);
    const QString ev = recorder.saveScreenshot(shotTag, lastImg);
    if (!ev.isEmpty()) {
        sr.evidencePaths.append(ev);
        ctx.caseEvidence.append(ev);
    }
    sr.outcome = StepOutcome::Fail;
    sr.reasonCode = (expectedState == QLatin1String("open"))
        ? QStringLiteral("MENU_NOT_OPENED")
        : QStringLiteral("MENU_NOT_CLOSED");
    sr.observed = QStringLiteral("Timed out after %1 ms (%2)").arg(stepTimer.elapsed()).arg(obsStr);
    return sr;
}

StepResult UiActions::assertWindowResponsive(const StepSpec &step,
                                             StepExecutionContext &ctx,
                                             RunSession &session,
                                             RunRecorder &recorder) {
    const int attempt = step.params.value(QLatin1String("attempt")).toInt(session.currentLaunchAttempt);
    StepResult sr;
    sr.stepId = step.id;
    sr.action = step.action;
    sr.isAssertion = true;
    sr.extra = QJsonObject{{"attempt", attempt}};

    const int timeoutMs = step.params.value(QLatin1String("timeout_ms")).toInt(session.result().plan.thresholds.anrTimeoutMs);
    const bool allowUiFallback = step.params.value(QLatin1String("allow_ui_roundtrip_fallback")).toBool(false);

    QElapsedTimer t;
    t.start();

    if (!session.options().disableProcessTelemetry) {
        const auto smp = session.telemetry().sampleNow(session.elapsedMs());
        if (smp.businessProcCount <= 0) {
            session.result().appCrashed = true;
            sr.durationMs = t.elapsed();
            sr.assertionExecuted = true;
            sr.outcome = StepOutcome::Fail;
            sr.reasonCode = QStringLiteral("BUSINESS_PROCESS_EXITED");
            sr.expected = QStringLiteral("Business process alive and window responsive");
            sr.observed = QStringLiteral("0 business processes running");
            return sr;
        }
    }

    IDisplayDriver *display = session.display();
    (void)GuiLifecycle::ensureLiveMainWindow(session, &recorder);
    if (!display || session.mainWindow.windowId == 0) {
        sr.durationMs = t.elapsed();
        sr.outcome = StepOutcome::Blocked;
        sr.reasonCode = QStringLiteral("NO_TARGET_WINDOW");
        sr.expected = QStringLiteral("Target window responsive");
        sr.observed = QStringLiteral("No target window available");
        return sr;
    }

    if (session.mainWindow.supportsPing && session.availableCaps.contains(QStringLiteral("window_ping"))) {
        int pingMs = -1;
        sr.expected = QStringLiteral("EWMH _NET_WM_PING reply within %1 ms").arg(timeoutMs);
        const bool pingOk = display->pingWindow(session.mainWindow.windowId, timeoutMs, &pingMs);
        sr.durationMs = t.elapsed();
        sr.assertionExecuted = true;
        if (!pingOk) {
            session.result().telemetry.anrDetected = true;
            sr.outcome = StepOutcome::Fail;
            sr.reasonCode = QStringLiteral("WINDOW_UNRESPONSIVE_ANR");
            sr.observed = QStringLiteral("EWMH _NET_WM_PING timed out after %1 ms").arg(timeoutMs);
            return sr;
        }
        sr.outcome = StepOutcome::Pass;
        sr.observed = QStringLiteral("EWMH _NET_WM_PING replied in %1 ms").arg(pingMs);
        return sr;
    }

    if (allowUiFallback && ctx.observedMenuOpened && ctx.observedMenuClosedAfterOpen) {
        sr.expected = QStringLiteral("Window responsive via declared UI roundtrip fallback");
        bool windowStillMapped = false;
        for (const auto &w : display->listWindows()) {
            if (w.windowId == session.mainWindow.windowId) {
                windowStillMapped = true;
                break;
            }
        }
        sr.durationMs = t.elapsed();
        sr.assertionExecuted = true;
        if (!windowStillMapped) {
            sr.outcome = StepOutcome::Fail;
            sr.reasonCode = QStringLiteral("WINDOW_CLOSED_UNEXPECTEDLY");
            sr.observed = QStringLiteral("Main window 0x%1 no longer mapped after UI roundtrip")
                              .arg(session.mainWindow.windowId, 0, 16);
            return sr;
        }
        sr.outcome = StepOutcome::Pass;
        sr.observed = QStringLiteral("Menu open/close UI roundtrip verified and main window still mapped");
        return sr;
    }

    sr.durationMs = t.elapsed();
    sr.outcome = StepOutcome::Blocked;
    sr.reasonCode = QStringLiteral("WINDOW_PING_UNSUPPORTED");
    sr.expected = QStringLiteral("Valid responsiveness probe (_NET_WM_PING or declared UI roundtrip)");
    sr.observed = QStringLiteral("Window does not advertise _NET_WM_PING and no declared UI roundtrip fallback evidence exists");
    return sr;
}

StepResult UiActions::click(const StepSpec &step,
                            StepExecutionContext &ctx,
                            RunSession &session,
                            RunRecorder &recorder) {
    StepResult sr;
    sr.stepId = step.id;
    sr.action = step.action;
    QElapsedTimer t;
    t.start();

    IDisplayDriver *display = session.display();
    (void)GuiLifecycle::ensureLiveMainWindow(session, &recorder);
    if (!display || session.mainWindow.windowId == 0) {
        sr.durationMs = t.elapsed();
        sr.outcome = StepOutcome::Blocked;
        sr.reasonCode = QStringLiteral("NO_TARGET_WINDOW");
        sr.expected = QStringLiteral("Click target on active window");
        sr.observed = QStringLiteral("No active target window available for click");
        return sr;
    }
    (void)dismissForeignExternalBrowserIfOccluding(display, session);

    int x = -1;
    int y = -1;
    const QString targetRef = step.params.value(QLatin1String("target_ref")).toString().trimmed();
    const QString targetName = step.params.value(QLatin1String("target_name")).toString().trimmed();
    const QString targetRole = step.params.value(QLatin1String("target_role")).toString().trimmed();
    const QString targetClass = step.params.value(QLatin1String("target_class")).toString().trimmed();
    // Strip crawler-internal synthetic container segments ("顶部选项卡 > 编辑 > 弹出菜单 > 拷贝" -> "编辑 > 拷贝")
    // so neither path walking nor vision grounding is asked to find labels that never exist on screen.
    QString targetPath = LocatorChain::sanitizeSyntheticPath(
        step.params.value(QLatin1String("target_path")).toString().trimmed());
    if (!targetPath.contains(QLatin1Char('>')) && targetPath.compare(targetName, Qt::CaseInsensitive) == 0) {
        targetPath.clear();
    }
    const bool hasSemanticTarget = !targetName.isEmpty() || !targetRole.isEmpty() || !targetClass.isEmpty() || !targetPath.isEmpty();
    bool relocatedViaProbe = false;
    ControlNode relocatedCtrl;

    if (!targetRef.isEmpty()) {
        if (!ctx.boundRects.contains(targetRef) || !ctx.boundRects.value(targetRef).isValid()) {
            sr.durationMs = t.elapsed();
            sr.outcome = StepOutcome::Blocked;
            sr.reasonCode = QStringLiteral("UNBOUND_TARGET_REF");
            sr.expected = QStringLiteral("Valid bound target_ref '%1'").arg(targetRef);
            sr.observed = QStringLiteral("target_ref '%1' has no bound geometry").arg(targetRef);
            return sr;
        }
        const QRect r = ctx.boundRects.value(targetRef);
        x = r.center().x();
        y = r.center().y();
    } else if (hasSemanticTarget) {
        // A4 + R9: Resolve semantic click via ordered LocatorChain
        // (win32_control_tree -> keytips_accelerator -> offline_ocr -> vision_som);
        // NEVER fall back to stale x/y coordinates and NEVER bypass ambiguous/destructive rejection!
        const int timeoutMs = step.params.value(QLatin1String("timeout_ms")).toInt(5000);
        ControlTreeSnapshot liveTree;
        IControlProbe *probe = session.controlProbe();

        LocatorTarget locTarget;
        locTarget.targetName = targetName;
        locTarget.targetRole = targetRole;
        locTarget.targetClass = targetClass;
        locTarget.targetPath = targetPath;
        locTarget.preferredLocator = step.params.value(QLatin1String("preferred_locator")).toString().trimmed();
        locTarget.officeVersionHint = QStringLiteral("%1 %2").arg(session.result().appName, session.result().appVersion).trimmed();
        locTarget.uiLanguageHint = step.params.value(QLatin1String("ui_language")).toString().trimmed();
        {
            const QJsonArray rr = step.params.value(QLatin1String("recorded_rect")).toArray();
            if (rr.size() == 4) {
                const QRect rec(rr.at(0).toInt(), rr.at(1).toInt(), rr.at(2).toInt(), rr.at(3).toInt());
                if (rec.width() >= 4 && rec.height() >= 4) locTarget.recordedRect = rec;
            }
        }

        LocatorContext locCtx;
        locCtx.display = display;
        locCtx.windowId = session.mainWindow.windowId;
        locCtx.windowGeometry = session.mainWindow.geometry;
        locCtx.windowTitle = session.mainWindow.title;
        locCtx.controlTree = nullptr;
        locCtx.keytipsMap = session.result().plan.keytipsMap;
        locCtx.capabilities = session.runtimeCapabilities;
        locCtx.aiGateway = session.aiGateway();
        locCtx.cancelFlag = session.options().cancelFlag;
        if (probe && probe->isAvailable()) {
            locCtx.liveProbeCallback = [probe, &session, timeoutMs]() {
                return probe->probe(session, std::min(timeoutMs, 4000));
            };
        }

        // Run-scoped verified memo: reuse a previously located position only if the live pixels of that
        // exact region still match what we saw when it was located (same window geometry). Otherwise fall
        // through to the full LocatorChain — never click a stale coordinate blindly.
        const QString memoKey = QStringLiteral("%1|%2").arg(targetPath, targetName).toLower();
        LocatorMatch lm;
        bool memoHit = false;
        auto memoIt = session.locatorMemo.find(memoKey);
        if (memoIt != session.locatorMemo.end()
            && memoIt->windowGeometry == session.mainWindow.geometry
            && !memoIt->patch.isNull() && memoIt->bounds.isValid()) {
            const QImage screenNow = display->captureScreen();
            if (!screenNow.isNull() && screenNow.rect().contains(memoIt->bounds)) {
                const QImage patchNow = screenNow.copy(memoIt->bounds);
                const ImageDiffResult pd = ImageDiff::compare(memoIt->patch, patchNow, QRect(), 18);
                // Tolerate hover/pressed highlight on the same label (structure unchanged) but reject real changes
                const bool sameStructure = pd.ssim >= 0.85 && pd.hammingDistance >= 0 && pd.hammingDistance <= 8;
                if (pd.comparable && (pd.pixelDiffRatio <= 0.03 || sameStructure)) {
                    memoHit = true;
                    memoIt->hits += 1;
                    lm.ok = true;
                    lm.verified = true;
                    lm.strategyUsed = QStringLiteral("memo_patch_verified");
                    lm.confidence = 0.88;
                    lm.clickPoint = memoIt->clickPoint;
                    lm.bounds = memoIt->bounds;
                    lm.matchedControl.name = memoIt->matchedName;
                    lm.matchedControl.rect = memoIt->bounds;
                    lm.triedStrategies = QStringList{QStringLiteral("memo_patch_verified")};
                    lm.detail = QStringLiteral("Reused run-scoped location of '%1' (originally via %2) at (%3,%4); live pixel patch matched (diff=%5)")
                                    .arg(memoIt->matchedName.isEmpty() ? targetName : memoIt->matchedName,
                                         memoIt->strategy)
                                    .arg(lm.clickPoint.x()).arg(lm.clickPoint.y())
                                    .arg(pd.pixelDiffRatio, 0, 'f', 4);
                }
            }
        }
        if (!memoHit) {
            // Fast live-verified path for Phase-2 / recorded-geometry clicks: verify the exact recorded_rect
            // crop via offline OCR (~35 ms) BEFORE spawning the 2-3 s Win32/Wine probe subprocess.
            // Falls through to full probe + LocatorChain on any miss so behavior & R9 safety are 100% preserved.
            bool fastAnchorResolved = false;
            if (locTarget.recordedRect.isValid() && locTarget.preferredLocator.isEmpty()) {
                const LocatorMatch anchorTry = LocatorChain::locateViaRecordedAnchor(locTarget, locCtx);
                if (anchorTry.ok || anchorTry.destructive) {
                    lm = anchorTry;
                    lm.triedStrategies = QStringList{anchorTry.strategyUsed};
                    fastAnchorResolved = true;
                } else if (session.options().dynamicCatalogReplayMode
                           && display->activeWindow() == session.mainWindow.windowId) {
                    // In Phase-2 catalog replay (3,000+ cases), if hover highlight or minor OCR variance
                    // caused recorded_anchor_ocr to miss while mainWindow is unoccluded, check
                    // recorded_anchor_geometry (~15 ms, with live popup-coverage + non-blank glyph + R9 guards)
                    // before spawning the multi-second Win32/Wine probe subprocess.
                    const LocatorMatch geoTry = LocatorChain::locateViaRecordedGeometry(locTarget, locCtx);
                    if (geoTry.ok || geoTry.destructive) {
                        lm = geoTry;
                        lm.triedStrategies = QStringList{anchorTry.strategyUsed, geoTry.strategyUsed};
                        fastAnchorResolved = true;
                    }
                }
            }
            if (!fastAnchorResolved) {
                if (probe && probe->isAvailable()) {
                    liveTree = probe->probe(session, timeoutMs);
                }
                locCtx.controlTree = liveTree.valid ? &liveTree : nullptr;
                lm = LocatorChain::locate(locTarget, locCtx);
            }
            if (lm.ok && !lm.executedDirectly && !lm.destructive && !lm.ambiguous
                && lm.bounds.isValid() && lm.bounds.width() >= 4 && lm.bounds.height() >= 4) {
                const QImage screenAtLocate = display->captureScreen();
                if (!screenAtLocate.isNull() && screenAtLocate.rect().contains(lm.bounds)) {
                    RunSession::LocatorMemoEntry me;
                    me.clickPoint = lm.clickPoint;
                    me.bounds = lm.bounds;
                    me.windowGeometry = session.mainWindow.geometry;
                    me.patch = screenAtLocate.copy(lm.bounds);
                    me.strategy = lm.strategyUsed;
                    me.matchedName = lm.matchedControl.name;
                    session.locatorMemo.insert(memoKey, me);
                }
            }
        }
        sr.locatorUsed = lm.strategyUsed;
        sr.locatorConfidence = lm.confidence;
        if (!lm.strategyUsed.isEmpty()) {
            ctx.lastLocatorUsed = lm.strategyUsed;
            ctx.lastLocatorConfidence = lm.confidence;
        }

        if (lm.ambiguous || lm.destructive) {
            sr.durationMs = t.elapsed();
            sr.outcome = StepOutcome::Blocked;
            sr.reasonCode = lm.reasonCode;
            sr.expected = QStringLiteral("Unique non-destructive control matching name='%1', role='%2', class='%3'")
                              .arg(targetName, targetRole, targetClass);
            sr.observed = lm.detail;
            return sr;
        }

        if (lm.ok && lm.executedDirectly) {
            // KeyTips accelerator already dispatched & step-verified the action
            ctx.hadInteractiveAction = true;
            sr.dispatchStatus = DispatchStatus::Dispatched;
            if (lm.verified) {
                ctx.hadObservableBusinessEffect = true;
                sr.verificationStatus = VerificationStatus::Verified;
            } else {
                sr.verificationStatus = VerificationStatus::Unverified;
            }
            sr.durationMs = t.elapsed();
            sr.outcome = StepOutcome::Pass;
            sr.observed = lm.detail;
            sr.extra = QJsonObject{
                {"locator_used", lm.strategyUsed},
                {"locator_confidence", lm.confidence},
                {"keytips_steps", toJsonStringArray(lm.keytipStepLogs)},
                {"tried_strategies", toJsonStringArray(lm.triedStrategies)},
                {"business_effect_observed", lm.verified},
            };
            return sr;
        }

        if (!lm.ok) {
            if (lm.unverified) {
                // Action was dispatched (e.g. KeyTips Alt) but failed verification -> mark unverified so F5 reports DISPATCHED_UNVERIFIED
                ctx.hadInteractiveAction = true;
                sr.dispatchStatus = DispatchStatus::Dispatched;
                sr.verificationStatus = VerificationStatus::Unverified;
                sr.durationMs = t.elapsed();
                sr.outcome = StepOutcome::Pass;
                sr.reasonCode = lm.reasonCode;
                sr.observed = lm.detail;
                sr.extra = QJsonObject{
                    {"locator_used", lm.strategyUsed},
                    {"locator_confidence", lm.confidence},
                    {"keytips_steps", toJsonStringArray(lm.keytipStepLogs)},
                    {"tried_strategies", toJsonStringArray(lm.triedStrategies)},
                    {"business_effect_observed", false},
                };
                return sr;
            }
            sr.durationMs = t.elapsed();
            sr.outcome = StepOutcome::Blocked;
            const bool probeMissing = (!probe || !probe->isAvailable())
                                      && session.result().plan.keytipsMap.isEmpty()
                                      && !session.runtimeCapabilities.offlineOcrAvailable
                                      && !session.runtimeCapabilities.visionModelAvailable;
            if (probeMissing) {
                sr.reasonCode = QStringLiteral("CONTROL_PROBE_UNAVAILABLE");
            } else if (!liveTree.valid && probe && probe->isAvailable()
                       && session.result().plan.keytipsMap.isEmpty()
                       && !session.runtimeCapabilities.offlineOcrAvailable
                       && !session.runtimeCapabilities.visionModelAvailable) {
                sr.reasonCode = QStringLiteral("CONTROL_PROBE_FAILED");
            } else {
                sr.reasonCode = QStringLiteral("CLICK_TARGET_NOT_FOUND");
            }
            sr.expected = QStringLiteral("Unique control matching name='%1', role='%2', class='%3'")
                              .arg(targetName, targetRole, targetClass);
            sr.observed = QStringLiteral("%1 (tried=[%2]); 0 clicks dispatched")
                              .arg(lm.detail, lm.triedStrategies.join(QStringLiteral(", ")));
            return sr;
        }

        relocatedViaProbe = true;
        relocatedCtrl = lm.matchedControl;
        x = lm.clickPoint.x();
        y = lm.clickPoint.y();
    } else if (step.params.contains(QLatin1String("x")) && step.params.contains(QLatin1String("y"))) {
        x = step.params.value(QLatin1String("x")).toInt(-1);
        y = step.params.value(QLatin1String("y")).toInt(-1);
    } else {
        // Default to main window center when neither target_ref, semantic target, nor explicit coordinates given
        x = session.mainWindow.geometry.center().x();
        y = session.mainWindow.geometry.center().y();
    }

    const int button = step.params.value(QLatin1String("button")).toInt(1);
    sr.expected = relocatedViaProbe
        ? QStringLiteral("Relocate '%1' and click button %2 at (%3, %4)")
              .arg(relocatedCtrl.name.isEmpty() ? targetName : relocatedCtrl.name).arg(button).arg(x).arg(y)
        : QStringLiteral("Click button %1 at (%2, %3)").arg(button).arg(x).arg(y);

    if (x < 0 || y < 0) {
        sr.durationMs = t.elapsed();
        sr.outcome = StepOutcome::Blocked;
        sr.reasonCode = QStringLiteral("INVALID_CLICK_COORDS");
        sr.observed = QStringLiteral("Resolved click coordinates (%1, %2) are invalid").arg(x).arg(y);
        return sr;
    }

    // CRITICAL: When a genuine override-redirect dropdown/popup menu (#32768) is currently open,
    // calling activateWindow(mainWindow) sends _NET_ACTIVE_WINDOW / WM_CANCELMODE and closes the
    // popup menu milliseconds before sendClick(x, y) lands! Ignore full-window overlay containers (WPS/Qt).
    bool hasOpenPopupBeforeClick = false;
    if (display->supportsPopupObservation()) {
        for (const PopupWindowInfo &p : display->listOverrideRedirectPopups()) {
            if (ControlTreeSnapshot::isLikelyPopupMenuWindow(p, session.mainWindow.geometry)) {
                hasOpenPopupBeforeClick = true;
                break;
            }
        }
    }
    if (!hasOpenPopupBeforeClick && !display->activateWindow(session.mainWindow.windowId)) {
        sr.durationMs = t.elapsed();
        sr.outcome = StepOutcome::Blocked;
        sr.reasonCode = QStringLiteral("WINDOW_ACTIVATE_FAILED");
        sr.observed = QStringLiteral("Could not activate main window 0x%1 before click")
                          .arg(session.mainWindow.windowId, 0, 16);
        return sr;
    }

    auto readCurrentMainTitle = [&]() -> QString {
        for (const auto &w : display->listWindows()) {
            if (w.windowId == session.mainWindow.windowId) {
                return w.title;
            }
        }
        return session.mainWindow.title;
    };

    const QString beforeTitle = readCurrentMainTitle();
    const QImage beforeFrame = display->captureWindow(session.mainWindow.windowId);
    const QImage beforeRoot = recorder.captureRootEvidenceFrame(session.mainWindow.windowId);
    QSet<quint64> beforeWinIds;
    for (const auto &w : display->listWindows()) beforeWinIds.insert(w.windowId);
    QSet<quint64> beforePopupIds;
    if (display->supportsPopupObservation()) {
        for (const auto &p : display->listOverrideRedirectPopups()) {
            if (ControlTreeSnapshot::isLikelyPopupMenuWindow(p, session.mainWindow.geometry)) {
                beforePopupIds.insert(p.windowId);
            }
        }
    }

    if (!display->sendClick(x, y, button)) {
        sr.durationMs = t.elapsed();
        sr.outcome = StepOutcome::Blocked;
        sr.reasonCode = QStringLiteral("CLICK_SEND_FAILED");
        sr.observed = QStringLiteral("Display driver rejected sendClick(%1, %2, button=%3)").arg(x).arg(y).arg(button);
        return sr;
    }

    QThread::msleep(150);
    const QString afterTitle = readCurrentMainTitle();
    if (!afterTitle.isEmpty()) {
        session.mainWindow.title = afterTitle;
    }
    QSet<quint64> afterWinIds;
    for (const auto &w : display->listWindows()) afterWinIds.insert(w.windowId);
    QSet<quint64> afterPopupIds;
    if (display->supportsPopupObservation()) {
        for (const auto &p : display->listOverrideRedirectPopups()) {
            if (ControlTreeSnapshot::isLikelyPopupMenuWindow(p, session.mainWindow.geometry)) {
                afterPopupIds.insert(p.windowId);
            }
        }
    }

    // R9: Verify post-click responsiveness honestly — NEVER report post_click_responsive=true when ping was skipped!
    QString postClickPingStatus = QStringLiteral("unknown_skipped");
    QJsonValue postClickResponsiveVal = QJsonValue::Null;
    int postClickPingMs = -1;
    bool postClickPingFailed = false;
    if (relocatedViaProbe && session.mainWindow.supportsPing && session.availableCaps.contains(QStringLiteral("window_ping"))) {
        const bool pingOk = display->pingWindow(session.mainWindow.windowId,
                                                std::min(3000, session.result().plan.thresholds.anrTimeoutMs),
                                                &postClickPingMs);
        postClickResponsiveVal = pingOk;
        postClickPingStatus = pingOk ? QStringLiteral("passed") : QStringLiteral("failed");
        postClickPingFailed = !pingOk;
    }

    const QImage after = display->captureWindow(session.mainWindow.windowId);
    const QImage afterRoot = recorder.captureRootEvidenceFrame(session.mainWindow.windowId);
    if (!after.isNull()) {
        recorder.emitFrame(!afterRoot.isNull() ? afterRoot : after,
                           HudEvent{ctx.caseId, QStringLiteral("click(%1,%2)").arg(x).arg(y),
                                    QRect(x - 16, y - 16, 32, 32), false});
    }

    const bool titleChanged = !beforeTitle.isEmpty() && !afterTitle.isEmpty() && (beforeTitle != afterTitle);
    const bool winSetChanged = (beforeWinIds != afterWinIds);
    const bool popupSetChanged = (beforePopupIds != afterPopupIds);
    const double minVisualDiff = step.params.value(QLatin1String("min_visual_diff_ratio")).toDouble(0.00025);
    double visualDiffRatio = 0.0;
    if (!beforeFrame.isNull() && !after.isNull()) {
        const ImageDiffResult diff = ImageDiff::compare(beforeFrame, after, QRect(), 12);
        if (diff.comparable) {
            visualDiffRatio = diff.pixelDiffRatio;
        }
    }
    if (visualDiffRatio < minVisualDiff && !beforeRoot.isNull() && !afterRoot.isNull()) {
        const ImageDiffResult rdiff = ImageDiff::compare(beforeRoot, afterRoot, QRect(), 12);
        if (rdiff.comparable && rdiff.pixelDiffRatio > visualDiffRatio) {
            visualDiffRatio = rdiff.pixelDiffRatio;
        }
    }
    const bool visualChanged = (visualDiffRatio >= minVisualDiff);
    const bool businessEffectObserved = titleChanged || winSetChanged || popupSetChanged || visualChanged;
    ctx.hadInteractiveAction = true;
    sr.dispatchStatus = DispatchStatus::Dispatched;
    if (businessEffectObserved) {
        ctx.hadObservableBusinessEffect = true;
        sr.verificationStatus = VerificationStatus::Verified;
    } else {
        sr.verificationStatus = VerificationStatus::Unverified;
    }

    const bool expectTitleChange = step.params.value(QLatin1String("expect_title_change")).toBool(false);
    const QString expectedTitleRegex = step.params.value(QLatin1String("expected_title_regex")).toString().trimmed();
    const bool requireObservableEffect = step.params.value(QLatin1String("require_observable_effect")).toBool(false);
    const bool hasBusinessAssertion = expectTitleChange || !expectedTitleRegex.isEmpty() || requireObservableEffect;

    const QString effectScope = hasBusinessAssertion
        ? QStringLiteral("business_assertion")
        : (postClickPingStatus == QLatin1String("passed")
               ? QStringLiteral("dispatch_and_liveness_only")
               : QStringLiteral("dispatch_only_unverified"));

    sr.durationMs = t.elapsed();
    sr.extra = QJsonObject{
        {"x", x},
        {"y", y},
        {"button", button},
        {"relocated_via_probe", relocatedViaProbe},
        {"target_name", relocatedViaProbe ? relocatedCtrl.name : targetName},
        {"target_role", relocatedViaProbe ? relocatedCtrl.role : targetRole},
        {"target_class", relocatedViaProbe ? relocatedCtrl.className : targetClass},
        {"before_title", beforeTitle},
        {"after_title", afterTitle},
        {"title_changed", titleChanged},
        {"visual_diff_ratio", std::round(visualDiffRatio * 10000.0) / 10000.0},
        {"business_effect_observed", businessEffectObserved},
        {"effect_verification_scope", effectScope},
        {"post_click_responsive", postClickResponsiveVal},
        {"post_click_ping_status", postClickPingStatus},
        {"post_click_ping_ms", postClickPingMs},
    };
    if (postClickPingFailed) {
        session.result().telemetry.anrDetected = true;
        sr.assertionExecuted = true;
        sr.outcome = StepOutcome::Fail;
        sr.reasonCode = QStringLiteral("WINDOW_UNRESPONSIVE_AFTER_CLICK");
        sr.observed = QStringLiteral("Window became unresponsive after clicking relocated control '%1' at (%2, %3)")
                          .arg(relocatedCtrl.name).arg(x).arg(y);
        return sr;
    }
    if (hasBusinessAssertion) {
        sr.isAssertion = true;
        sr.assertionExecuted = true;
        if (expectTitleChange && !titleChanged) {
            sr.outcome = StepOutcome::Fail;
            sr.reasonCode = QStringLiteral("CLICK_NO_OBSERVABLE_EFFECT");
            sr.observed = QStringLiteral("Clicked '%1' at (%2, %3), but window title remained unchanged ('%4'); expected observable title update")
                              .arg(relocatedViaProbe ? relocatedCtrl.name : targetName).arg(x).arg(y).arg(afterTitle);
            return sr;
        }
        if (!expectedTitleRegex.isEmpty()) {
            const QRegularExpression re(expectedTitleRegex);
            if (!re.isValid() || !re.match(afterTitle).hasMatch()) {
                sr.outcome = StepOutcome::Fail;
                sr.reasonCode = QStringLiteral("CLICK_TITLE_EXPECTATION_FAILED");
                sr.observed = QStringLiteral("Clicked '%1' at (%2, %3), post-click title '%4' did not match regex '%5'")
                                  .arg(relocatedViaProbe ? relocatedCtrl.name : targetName).arg(x).arg(y)
                                  .arg(afterTitle, expectedTitleRegex);
                return sr;
            }
        }
        if (requireObservableEffect && !businessEffectObserved) {
            sr.outcome = StepOutcome::Fail;
            sr.reasonCode = QStringLiteral("CLICK_NO_OBSERVABLE_EFFECT");
            sr.observed = QStringLiteral("Clicked '%1' at (%2, %3), but neither window title nor client frame changed (diff=%4)")
                              .arg(relocatedViaProbe ? relocatedCtrl.name : targetName).arg(x).arg(y)
                              .arg(visualDiffRatio, 0, 'f', 4);
            return sr;
        }
    }
    sr.outcome = StepOutcome::Pass;
    sr.observed = relocatedViaProbe
        ? QStringLiteral("Relocated '%1' via probe and clicked button %2 at (%3, %4) [scope=%5, ping=%6]")
              .arg(relocatedCtrl.name).arg(button).arg(x).arg(y).arg(effectScope, postClickPingStatus)
        : QStringLiteral("Clicked button %1 at (%2, %3) [scope=%4, ping=%5]")
              .arg(button).arg(x).arg(y).arg(effectScope, postClickPingStatus);
    return sr;
}

static StepResult runVisualMatchCheck(const StepSpec &step,
                                      StepExecutionContext &ctx,
                                      RunSession &session,
                                      RunRecorder &recorder) {
    StepResult sr;
    sr.stepId = step.id;
    sr.action = step.action;
    sr.isAssertion = true;
    QElapsedTimer t;
    t.start();

    IDisplayDriver *display = session.display();
    (void)GuiLifecycle::ensureLiveMainWindow(session, &recorder);
    if (!display || session.mainWindow.windowId == 0) {
        sr.durationMs = t.elapsed();
        sr.outcome = StepOutcome::Blocked;
        sr.reasonCode = QStringLiteral("NO_TARGET_WINDOW");
        sr.expected = QStringLiteral("Visual comparison against reference image");
        sr.observed = QStringLiteral("No active target window available");
        return sr;
    }

    // Item #2 (F6): Validate BOTH reference_image and sample_document BEFORE any UI/filesystem side effects!
    const QString rawSample = step.params.value(QLatin1String("sample_document")).toString().trimmed();
    QString samplePath = rawSample;
    if (!rawSample.isEmpty()) {
        if (!QFileInfo(samplePath).isAbsolute()) {
            const QString underProfiles = QDir(session.profilesDir).filePath(rawSample);
            if (QFileInfo(underProfiles).isFile()) {
                samplePath = underProfiles;
            } else {
                const QString underTask = QDir(session.taskDocsDir()).filePath(rawSample);
                if (QFileInfo(underTask).isFile()) {
                    samplePath = underTask;
                }
            }
        }
        if (!QFileInfo(samplePath).isFile()) {
            sr.durationMs = t.elapsed();
            sr.outcome = StepOutcome::Blocked;
            sr.reasonCode = QStringLiteral("RENDER_SAMPLE_MISSING");
            sr.expected = QStringLiteral("Open sample document '%1' and compare against visual baseline").arg(rawSample);
            sr.observed = QStringLiteral("Sample document '%1' does not exist; cannot execute render visual verification").arg(samplePath);
            return sr;
        }
    }

    const QString rawRef = step.params.value(QLatin1String("reference_image")).toString().trimmed();
    QString refPath = rawRef;
    if (!QFileInfo(refPath).isAbsolute()) {
        const QString underProfiles = QDir(session.profilesDir).filePath(rawRef);
        if (QFileInfo(underProfiles).isFile()) {
            refPath = underProfiles;
        }
    }

    const double minSsim = step.params.value(QLatin1String("min_ssim")).toDouble(0.95);
    const double maxDiffRatio = step.params.value(QLatin1String("max_diff_ratio")).toDouble(0.02);
    const int maxHamming = step.params.value(QLatin1String("max_hamming")).toInt(6);
    const int chanTol = step.params.value(QLatin1String("channel_tolerance")).toInt(12);
    const int expectedDpi = step.params.value(QLatin1String("expected_dpi")).toInt(96);

    QRect roi;
    if (step.params.value(QLatin1String("roi")).isArray()) {
        const QJsonArray arr = step.params.value(QLatin1String("roi")).toArray();
        if (arr.size() == 4) {
            roi = QRect(arr[0].toInt(), arr[1].toInt(), arr[2].toInt(), arr[3].toInt());
        }
    }

    sr.expected = QStringLiteral("Visual match vs '%1' (min_ssim>=%2, max_diff_ratio<=%3, max_hamming<=%4, dpi=%5)")
                      .arg(rawRef)
                      .arg(minSsim, 0, 'f', 3)
                      .arg(maxDiffRatio, 0, 'f', 4)
                      .arg(maxHamming)
                      .arg(expectedDpi);

    const QImage refImg(refPath);
    if (refImg.isNull()) {
        sr.durationMs = t.elapsed();
        // F1 & F6: Missing reference image at runtime is ALWAYS Blocked (never SKIP!)
        sr.outcome = StepOutcome::Blocked;
        sr.reasonCode = QStringLiteral("REFERENCE_IMAGE_MISSING");
        sr.observed = QStringLiteral("Reference image '%1' does not exist or cannot be loaded").arg(refPath);
        return sr;
    }

    // Both sample_document (if specified) and reference_image are valid; now open sample_document cleanly.
    if (!rawSample.isEmpty()) {
        const QString taskCopy = QDir(session.taskDocsDir()).filePath(QFileInfo(samplePath).fileName());
        if (QFileInfo(samplePath).canonicalFilePath() != QFileInfo(taskCopy).canonicalFilePath()) {
            QFile::remove(taskCopy);
            (void)QFile::copy(samplePath, taskCopy);
        }
        if (session.availableCaps.contains(QLatin1String("keyboard"))) {
            QSet<quint64> beforeWins;
            for (const WindowInfo &w : display->listWindows()) {
                beforeWins.insert(w.windowId);
            }
            const KeyComboResult openRes = display->sendKeyCombo(
                {QStringLiteral("Ctrl"), QStringLiteral("O")},
                session.mainWindow.windowId, session.options().cancelFlag);
            if (openRes.ok) {
                ctx.hadInteractiveAction = true;
                sr.dispatchStatus = DispatchStatus::Dispatched;
                QThread::msleep(450);
                auto findOpenDlg = [&]() -> quint64 {
                    for (const WindowInfo &w : display->listWindows()) {
                        if (w.windowId != session.mainWindow.windowId && !beforeWins.contains(w.windowId)) {
                            return w.windowId;
                        }
                    }
                    return 0;
                };
                quint64 dlgId = findOpenDlg();
                if (dlgId == 0 && (session.mainWindow.title.contains(QLatin1String("Excel"), Qt::CaseInsensitive)
                                   || session.mainWindow.title.contains(QLatin1String("Word"), Qt::CaseInsensitive)
                                   || session.mainWindow.title.contains(QLatin1String("PowerPoint"), Qt::CaseInsensitive))) {
                    (void)display->sendKeyCombo({QStringLiteral("Escape")}, session.mainWindow.windowId, session.options().cancelFlag);
                    QThread::msleep(250);
                    (void)display->sendKeyCombo({QStringLiteral("Ctrl"), QStringLiteral("F12")}, session.mainWindow.windowId, session.options().cancelFlag);
                    QThread::msleep(800);
                    dlgId = findOpenDlg();
                }
                if (dlgId != 0) {
                    const QString winPath = QStringLiteral("Z:") + QString(taskCopy).replace(QLatin1Char('/'), QLatin1Char('\\'));
                    (void)display->sendKeyCombo({QStringLiteral("Ctrl"), QStringLiteral("A")}, dlgId, session.options().cancelFlag);
                    QThread::msleep(80);
                    (void)display->sendText(winPath, dlgId, session.options().cancelFlag);
                    QThread::msleep(120);
                    (void)display->sendKeyCombo({QStringLiteral("Return")}, dlgId, session.options().cancelFlag);
                    QThread::msleep(1000);
                } else {
                    QThread::msleep(500);
                }
            }
        }
    }

    const QImage actualImg = display->captureWindow(session.mainWindow.windowId);
    if (actualImg.isNull()) {
        sr.durationMs = t.elapsed();
        sr.outcome = StepOutcome::Blocked;
        sr.reasonCode = QStringLiteral("DISPLAY_CAPTURE_FAILED");
        sr.observed = QStringLiteral("Failed to capture current window frame for visual comparison");
        return sr;
    }

    const QString tag = step.params.value(QLatin1String("tag")).toString(ctx.caseId + QLatin1Char('_') + step.id);
    const QImage rootActual = recorder.captureRootEvidenceFrame(session.mainWindow.windowId);
    const QString actualEv = recorder.saveScreenshot(
        tag + QStringLiteral("_actual"), !rootActual.isNull() ? rootActual : actualImg);
    if (!actualEv.isEmpty()) {
        sr.evidencePaths.append(actualEv);
        ctx.caseEvidence.append(actualEv);
    }

    const QImage compareActual = (!rootActual.isNull()
                                  && refImg.size() != actualImg.size()
                                  && refImg.size() == rootActual.size())
        ? rootActual
        : actualImg;
    const ImageDiffResult diff = ImageDiff::compare(refImg, compareActual, roi, chanTol);
    sr.durationMs = t.elapsed();
    sr.extra = diff.toJson();
    sr.extra.insert(QStringLiteral("reference_image"), rawRef);
    sr.extra.insert(QStringLiteral("expected_dpi"), expectedDpi);
    sr.extra.insert(QStringLiteral("min_ssim"), minSsim);
    sr.extra.insert(QStringLiteral("max_diff_ratio"), maxDiffRatio);
    sr.extra.insert(QStringLiteral("max_hamming"), maxHamming);

    if (!diff.comparable) {
        sr.outcome = StepOutcome::Blocked;
        sr.reasonCode = QStringLiteral("VISUAL_NOT_COMPARABLE");
        sr.observed = QStringLiteral("Frames not visually comparable (%1): ref=%2x%3, actual=%4x%5")
                          .arg(diff.nonComparableReason)
                          .arg(diff.widthA).arg(diff.heightA)
                          .arg(diff.widthB).arg(diff.heightB);
        return sr;
    }

    if (!diff.diffHeatmap.isNull()) {
        const QString diffEv = recorder.saveScreenshot(tag + QStringLiteral("_diff"), diff.diffHeatmap);
        if (!diffEv.isEmpty()) {
            sr.evidencePaths.append(diffEv);
            ctx.caseEvidence.append(diffEv);
            sr.extra.insert(QStringLiteral("diff_heatmap"), diffEv);
        }
    }

    sr.assertionExecuted = true;
    const bool ssimOk = (diff.ssim >= minSsim);
    const bool ratioOk = (diff.pixelDiffRatio <= maxDiffRatio);
    const bool hammingOk = (diff.hammingDistance <= maxHamming);
    if (ssimOk && ratioOk && hammingOk) {
        ctx.hadVisualBaselineAssertion = true;
        ctx.hadBusinessAssertionVerified = true;
        sr.verificationStatus = VerificationStatus::Verified;
        sr.outcome = StepOutcome::Pass;
        sr.observed = QStringLiteral("Visual match passed (ssim=%1, diff_ratio=%2, hamming=%3, size=%4x%5)")
                          .arg(diff.ssim, 0, 'f', 4)
                          .arg(diff.pixelDiffRatio, 0, 'f', 4)
                          .arg(diff.hammingDistance)
                          .arg(actualImg.width()).arg(actualImg.height());
        return sr;
    }

    sr.outcome = StepOutcome::Fail;
    sr.reasonCode = QStringLiteral("VISUAL_DIFF_EXCEEDED");
    sr.observed = QStringLiteral("Visual regression detected (ssim=%1 < %2 or diff_ratio=%3 > %4 or hamming=%5 > %6)")
                      .arg(diff.ssim, 0, 'f', 4).arg(minSsim, 0, 'f', 4)
                      .arg(diff.pixelDiffRatio, 0, 'f', 4).arg(maxDiffRatio, 0, 'f', 4)
                      .arg(diff.hammingDistance).arg(maxHamming);
    return sr;
}

StepResult UiActions::assertVisualMatch(const StepSpec &step,
                                        StepExecutionContext &ctx,
                                        RunSession &session,
                                        RunRecorder &recorder) {
    return runVisualMatchCheck(step, ctx, session, recorder);
}

StepResult UiActions::assertVisible(const StepSpec &step,
                                    StepExecutionContext &ctx,
                                    RunSession &session,
                                    RunRecorder &recorder) {
    if (step.params.contains(QLatin1String("reference_image"))
        && !step.params.value(QLatin1String("reference_image")).toString().trimmed().isEmpty()) {
        return runVisualMatchCheck(step, ctx, session, recorder);
    }

    StepResult sr;
    sr.stepId = step.id;
    sr.action = step.action;
    sr.isAssertion = true;
    QElapsedTimer t;
    t.start();

    IDisplayDriver *display = session.display();
    (void)GuiLifecycle::ensureLiveMainWindow(session, &recorder);
    if (!display || session.mainWindow.windowId == 0) {
        sr.durationMs = t.elapsed();
        sr.outcome = StepOutcome::Blocked;
        sr.reasonCode = QStringLiteral("NO_TARGET_WINDOW");
        sr.expected = QStringLiteral("Target region/window visible and rendered");
        sr.observed = QStringLiteral("No active target window available");
        return sr;
    }

    const QString targetRef = step.params.value(QLatin1String("target_ref")).toString().trimmed();
    QImage regionImg;
    if (!targetRef.isEmpty()) {
        if (!ctx.boundRects.contains(targetRef) || !ctx.boundRects.value(targetRef).isValid()) {
            sr.durationMs = t.elapsed();
            sr.outcome = StepOutcome::Blocked;
            sr.reasonCode = QStringLiteral("UNBOUND_TARGET_REF");
            sr.expected = QStringLiteral("Bound target_ref '%1' visible").arg(targetRef);
            sr.observed = QStringLiteral("target_ref '%1' is not bound").arg(targetRef);
            return sr;
        }
        regionImg = display->captureRegion(ctx.boundRects.value(targetRef));
        sr.expected = QStringLiteral("Bound target '%1' visible and non-blank").arg(targetRef);
    } else {
        regionImg = display->captureWindow(session.mainWindow.windowId);
        sr.expected = QStringLiteral("Main window visible and non-blank");
    }

    if (regionImg.isNull()) {
        sr.durationMs = t.elapsed();
        sr.outcome = StepOutcome::Blocked;
        sr.reasonCode = QStringLiteral("DISPLAY_CAPTURE_FAILED");
        sr.observed = QStringLiteral("Display driver returned null image");
        return sr;
    }

    const FrameBlankAnalysis ba = IDisplayDriver::analyzeBlankness(regionImg);
    const QString ev = recorder.saveScreenshot(ctx.caseId + QLatin1Char('_') + step.id + QStringLiteral("_visible"), regionImg);
    if (!ev.isEmpty()) {
        sr.evidencePaths.append(ev);
        ctx.caseEvidence.append(ev);
    }

    sr.durationMs = t.elapsed();
    sr.assertionExecuted = true;
    if (!ba.valid || ba.isBlank) {
        sr.outcome = StepOutcome::Fail;
        sr.reasonCode = QStringLiteral("TARGET_NOT_VISIBLE");
        sr.observed = QStringLiteral("Captured region %1x%2 is blank (dominant=%3, stddev=%4)")
                          .arg(regionImg.width()).arg(regionImg.height())
                          .arg(ba.dominantColorRatio, 0, 'f', 3)
                          .arg(ba.lumaStdDev, 0, 'f', 2);
        return sr;
    }

    sr.outcome = StepOutcome::Pass;
    sr.observed = QStringLiteral("Target visible (%1x%2, stddev=%3)")
                      .arg(regionImg.width()).arg(regionImg.height())
                      .arg(ba.lumaStdDev, 0, 'f', 2);
    return sr;
}

StepResult UiActions::typeText(const StepSpec &step,
                               StepExecutionContext &ctx,
                               RunSession &session,
                               RunRecorder &recorder) {
    Q_UNUSED(ctx);
    Q_UNUSED(recorder);
    StepResult sr;
    sr.stepId = step.id;
    sr.action = step.action;
    QElapsedTimer t;
    t.start();

    const QString rawText = step.params.value(QLatin1String("text")).toString();
    const QString expanded = session.expandVariables(rawText);
    sr.expected = QStringLiteral("Type text (%1 chars) into active window").arg(expanded.size());

    IDisplayDriver *display = session.display();
    (void)GuiLifecycle::ensureLiveMainWindow(session, &recorder);
    if (!display || session.mainWindow.windowId == 0) {
        sr.durationMs = t.elapsed();
        sr.outcome = StepOutcome::Blocked;
        sr.reasonCode = QStringLiteral("NO_TARGET_WINDOW");
        sr.observed = QStringLiteral("No active target window available for type_text");
        return sr;
    }

    const quint64 dispatchWinId = resolveActiveSameAppModal(
        display, session.mainWindow, session.lastExecutedAction);
    const QImage beforeFrame = display->captureWindow(dispatchWinId);
    const QImage beforeRoot = recorder.captureRootEvidenceFrame(dispatchWinId);
    QString beforeTitle = session.mainWindow.title;
    QSet<quint64> beforeWinIds;
    for (const WindowInfo &w : display->listWindows()) {
        beforeWinIds.insert(w.windowId);
        if (w.windowId == dispatchWinId && !w.title.isEmpty()) {
            beforeTitle = w.title;
        }
    }
    const bool ok = display->sendText(expanded, dispatchWinId, session.options().cancelFlag);
    sr.durationMs = t.elapsed();
    if (!ok) {
        if (session.isCancelled()) {
            session.result().runStatus = RunStatus::Cancelled;
            sr.outcome = StepOutcome::Cancelled;
            sr.reasonCode = QStringLiteral("CANCELLED");
            sr.observed = QStringLiteral("Cancelled during type_text");
            return sr;
        }
        sr.outcome = StepOutcome::Blocked;
        sr.reasonCode = QStringLiteral("TEXT_INPUT_FAILED");
        sr.observed = QStringLiteral("Display driver failed to input text (%1 chars)").arg(expanded.size());
        return sr;
    }

    ctx.hadInteractiveAction = true;
    sr.dispatchStatus = DispatchStatus::Dispatched;
    QThread::msleep(60);
    QString afterTitle = beforeTitle;
    QSet<quint64> afterWinIds;
    for (const WindowInfo &w : display->listWindows()) {
        afterWinIds.insert(w.windowId);
        if (w.windowId == dispatchWinId && !w.title.isEmpty()) {
            afterTitle = w.title;
        }
    }
    const QImage afterFrame = display->captureWindow(dispatchWinId);
    const QImage afterRoot = recorder.captureRootEvidenceFrame(dispatchWinId);
    bool observed = (!beforeTitle.isEmpty() && !afterTitle.isEmpty() && beforeTitle != afterTitle)
                    || (beforeWinIds != afterWinIds);
    double visualDiff = 0.0;
    if (!observed && !beforeFrame.isNull() && !afterFrame.isNull()) {
        const ImageDiffResult diff = ImageDiff::compare(beforeFrame, afterFrame, QRect(), 8);
        if (diff.comparable) {
            visualDiff = diff.pixelDiffRatio;
            if (diff.pixelDiffRatio > 0.00001) {
                observed = true;
            }
        }
    }
    if (!observed && !beforeRoot.isNull() && !afterRoot.isNull()) {
        const ImageDiffResult rdiff = ImageDiff::compare(beforeRoot, afterRoot, QRect(), 8);
        if (rdiff.comparable) {
            if (rdiff.pixelDiffRatio > visualDiff) visualDiff = rdiff.pixelDiffRatio;
            if (rdiff.pixelDiffRatio > 0.00001) {
                observed = true;
            }
        }
    }
    if (observed) {
        ctx.hadObservableBusinessEffect = true;
        ctx.hadBusinessAssertionVerified = true;
        sr.verificationStatus = VerificationStatus::Verified;
    } else {
        sr.verificationStatus = VerificationStatus::Unverified;
    }
    const bool requireObs = step.params.value(QLatin1String("require_observable_effect")).toBool(false);
    sr.extra.insert(QStringLiteral("text_input_mode"), display->lastTextInputMode());
    sr.extra.insert(QStringLiteral("business_effect_observed"), observed);
    sr.extra.insert(QStringLiteral("visual_diff_ratio"), visualDiff);
    if (requireObs) {
        sr.isAssertion = true;
        sr.assertionExecuted = true;
        if (!observed) {
            sr.verificationStatus = VerificationStatus::Contradicted;
            sr.outcome = StepOutcome::Fail;
            sr.reasonCode = QStringLiteral("TEXT_INPUT_NO_OBSERVABLE_EFFECT");
            sr.observed = QStringLiteral("Typed %1 char(s) into window 0x%2, but observed no title or visual change")
                              .arg(expanded.size())
                              .arg(session.mainWindow.windowId, 0, 16);
            return sr;
        }
        ctx.hadNonLivenessAssertion = true;
    }
    sr.outcome = StepOutcome::Pass;
    sr.observed = QStringLiteral("Typed %1 character(s) into window 0x%2 [%3]")
                      .arg(expanded.size())
                      .arg(session.mainWindow.windowId, 0, 16)
                      .arg(display->lastTextInputMode());
    return sr;
}

StepResult UiActions::typeUniqueToken(const StepSpec &step,
                                      StepExecutionContext &ctx,
                                      RunSession &session,
                                      RunRecorder &recorder) {
    Q_UNUSED(recorder);
    StepResult sr;
    sr.stepId = step.id;
    sr.action = step.action;
    QElapsedTimer t;
    t.start();

    const QString prefix = step.params.value(QLatin1String("prefix")).toString();
    const QString bindKey = step.params.value(QLatin1String("bind")).toString().trimmed();
    const QString shortRun = session.result().runId.right(8);
    const QString token = QStringLiteral("%1%2-%3")
                              .arg(prefix, shortRun)
                              .arg(QDateTime::currentMSecsSinceEpoch() % 1000000);
    sr.expected = QStringLiteral("Type unique token bound to '%1'").arg(bindKey);

    IDisplayDriver *display = session.display();
    (void)GuiLifecycle::ensureLiveMainWindow(session, &recorder);
    if (!display || session.mainWindow.windowId == 0) {
        sr.durationMs = t.elapsed();
        sr.outcome = StepOutcome::Blocked;
        sr.reasonCode = QStringLiteral("NO_TARGET_WINDOW");
        sr.observed = QStringLiteral("No active target window available for type_unique_token");
        return sr;
    }

    const QImage beforeFrame = display->captureWindow(session.mainWindow.windowId);
    const bool ok = display->sendText(token, session.mainWindow.windowId, session.options().cancelFlag);
    sr.durationMs = t.elapsed();
    if (!ok) {
        if (session.isCancelled()) {
            session.result().runStatus = RunStatus::Cancelled;
            sr.outcome = StepOutcome::Cancelled;
            sr.reasonCode = QStringLiteral("CANCELLED");
            sr.observed = QStringLiteral("Cancelled during type_unique_token");
            return sr;
        }
        sr.outcome = StepOutcome::Blocked;
        sr.reasonCode = QStringLiteral("TEXT_INPUT_FAILED");
        sr.observed = QStringLiteral("Display driver failed to type unique token (%1 chars)").arg(token.size());
        return sr;
    }

    ctx.hadInteractiveAction = true;
    sr.dispatchStatus = DispatchStatus::Dispatched;
    QThread::msleep(60);
    const QImage afterFrame = display->captureWindow(session.mainWindow.windowId);
    if (!beforeFrame.isNull() && !afterFrame.isNull()) {
        const ImageDiffResult diff = ImageDiff::compare(beforeFrame, afterFrame, QRect(), 8);
        if (diff.comparable && diff.pixelDiffRatio > 0.00001) {
            ctx.hadObservableBusinessEffect = true;
            sr.verificationStatus = VerificationStatus::Verified;
        }
    }
    if (!bindKey.isEmpty()) {
        ctx.boundStrings.insert(bindKey, token);
    }
    sr.extra = QJsonObject{
        {"bind", bindKey},
        {"token", token},
        {"text_input_mode", display->lastTextInputMode()},
    };
    sr.outcome = StepOutcome::Pass;
    sr.observed = QStringLiteral("Typed unique token '%1' and bound to '%2' [%3]")
                      .arg(token, bindKey, display->lastTextInputMode());
    return sr;
}

StepResult UiActions::resizeWindow(const StepSpec &step,
                                   StepExecutionContext &ctx,
                                   RunSession &session,
                                   RunRecorder &recorder) {
    Q_UNUSED(ctx);
    Q_UNUSED(recorder);
    StepResult sr;
    sr.stepId = step.id;
    sr.action = step.action;
    QElapsedTimer t;
    t.start();

    const int targetW = step.params.value(QLatin1String("width")).toInt(0);
    const int targetH = step.params.value(QLatin1String("height")).toInt(0);
    const int timeoutMs = step.params.value(QLatin1String("timeout_ms")).toInt(3000);
    sr.expected = QStringLiteral("Resize main window to %1x%2 within %3 ms").arg(targetW).arg(targetH).arg(timeoutMs);

    IDisplayDriver *display = session.display();
    (void)GuiLifecycle::ensureLiveMainWindow(session, &recorder);
    if (!display || session.mainWindow.windowId == 0) {
        sr.durationMs = t.elapsed();
        sr.outcome = StepOutcome::Blocked;
        sr.reasonCode = QStringLiteral("NO_TARGET_WINDOW");
        sr.observed = QStringLiteral("No active target window available for resize_window");
        return sr;
    }

    const QRect beforeGeom = session.mainWindow.geometry;
    if (!display->resizeWindow(session.mainWindow.windowId, targetW, targetH)) {
        sr.durationMs = t.elapsed();
        sr.outcome = StepOutcome::Blocked;
        sr.reasonCode = QStringLiteral("WINDOW_RESIZE_UNSUPPORTED");
        sr.observed = QStringLiteral("Display driver rejected resizeWindow(0x%1, %2, %3)")
                          .arg(session.mainWindow.windowId, 0, 16)
                          .arg(targetW).arg(targetH);
        return sr;
    }

    QRect afterGeom = beforeGeom;
    bool converged = false;
    while (t.elapsed() < timeoutMs) {
        if (session.isCancelled()) {
            session.result().runStatus = RunStatus::Cancelled;
            sr.durationMs = t.elapsed();
            sr.outcome = StepOutcome::Cancelled;
            sr.reasonCode = QStringLiteral("CANCELLED");
            sr.observed = QStringLiteral("Cancelled while waiting for window resize");
            return sr;
        }
        for (const WindowInfo &w : display->listWindows()) {
            if (w.windowId == session.mainWindow.windowId) {
                afterGeom = w.geometry;
                // Allow modest WM frame/min-size clamping tolerance (32px)
                if (std::abs(afterGeom.width() - targetW) <= 32
                    && std::abs(afterGeom.height() - targetH) <= 32) {
                    session.mainWindow.geometry = afterGeom;
                    converged = true;
                }
                break;
            }
        }
        if (converged) break;
        QThread::msleep(60);
    }

    sr.durationMs = t.elapsed();
    sr.extra = QJsonObject{
        {"before", QStringLiteral("%1x%2").arg(beforeGeom.width()).arg(beforeGeom.height())},
        {"after", QStringLiteral("%1x%2").arg(afterGeom.width()).arg(afterGeom.height())},
        {"target", QStringLiteral("%1x%2").arg(targetW).arg(targetH)},
    };
    if (!converged) {
        sr.outcome = StepOutcome::Fail;
        sr.reasonCode = QStringLiteral("WINDOW_RESIZE_FAILED");
        sr.observed = QStringLiteral("Window size remained %1x%2 (expected ~%3x%4)")
                          .arg(afterGeom.width()).arg(afterGeom.height())
                          .arg(targetW).arg(targetH);
        return sr;
    }

    sr.outcome = StepOutcome::Pass;
    sr.observed = QStringLiteral("Resized window 0x%1 from %2x%3 to %4x%5")
                      .arg(session.mainWindow.windowId, 0, 16)
                      .arg(beforeGeom.width()).arg(beforeGeom.height())
                      .arg(afterGeom.width()).arg(afterGeom.height());
    return sr;
}

} // namespace wv
