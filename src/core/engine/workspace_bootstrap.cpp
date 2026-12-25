#include "engine/workspace_bootstrap.h"

#include "ai/ai_gateway.h"
#include "ai/privacy_guard.h"
#include "display/display_driver.h"
#include "engine/gui_lifecycle.h"
#include "engine/run_recorder.h"
#include "engine/run_session.h"
#include "engine/state_keeper.h"
#include "parity/image_diff.h"
#include "probe/som_annotator.h"

#include <QRegularExpression>
#include <QSet>
#include <QThread>

#include <algorithm>

namespace wv {

namespace {

struct LiveScan {
    ControlTreeSnapshot tree;
    QStringList safeLabels;
    QStringList allRawLabels;
    bool hasSensitiveControl = false;
    bool hasLoginOverlaySignal = false;
    bool hasEditorWorkspaceSignal = false;
    bool hasClassicMenuBarSignal = false;
    bool hasHubMarkers = false;
    bool hasCategoryPickerMarkers = false;
};

bool containsAnyCi(const QString &haystack, const QStringList &needles) {
    for (const QString &n : needles) {
        if (!n.isEmpty() && haystack.contains(n, Qt::CaseInsensitive)) return true;
    }
    return false;
}

bool equalsAnyCi(const QString &text, const QStringList &candidates) {
    const QString t = text.trimmed();
    for (const QString &c : candidates) {
        if (t.compare(c, Qt::CaseInsensitive) == 0) return true;
    }
    return false;
}

LiveScan scanLiveWorkspace(RunSession &session, RunRecorder &recorder) {
    LiveScan sc;
    if (!session.display()) return sc;
    (void)GuiLifecycle::ensureLiveMainWindow(session, &recorder);
    if (session.mainWindow.windowId == 0) return sc;

    if (session.controlProbe() && session.controlProbe()->isAvailable()) {
        sc.tree = session.controlProbe()->probe(session, 5000);
    }

    QSet<QString> seenSafe;
    QSet<QString> seenEditorTabs;
    QSet<QString> seenClassicMenus;
    int pickerHits = 0;

    static const QStringList kEditorTabs = {
        QStringLiteral("开始"), QStringLiteral("插入"), QStringLiteral("页面"), QStringLiteral("页面布局"),
        QStringLiteral("布局"), QStringLiteral("公式"), QStringLiteral("数据"), QStringLiteral("引用"),
        QStringLiteral("审阅"), QStringLiteral("视图"), QStringLiteral("工具"), QStringLiteral("设计"),
        QStringLiteral("切换"), QStringLiteral("动画"),
        QStringLiteral("Home"), QStringLiteral("Insert"), QStringLiteral("Layout"),
        QStringLiteral("Formulas"), QStringLiteral("Data"), QStringLiteral("Review"), QStringLiteral("View"),
    };
    static const QStringList kClassicMenus = {
        QStringLiteral("文件"), QStringLiteral("编辑"), QStringLiteral("查看"), QStringLiteral("视图"),
        QStringLiteral("图像"), QStringLiteral("图层"), QStringLiteral("滤镜"), QStringLiteral("窗口"),
        QStringLiteral("工具"), QStringLiteral("帮助"),
        QStringLiteral("File"), QStringLiteral("Edit"), QStringLiteral("Image"), QStringLiteral("Layer"),
        QStringLiteral("Filter"), QStringLiteral("View"), QStringLiteral("Window"),
        QStringLiteral("Tools"), QStringLiteral("Help"),
    };
    static const QStringList kLoginOverlayMarkers = {
        QStringLiteral("登录一下"), QStringLiteral("微信扫码"), QStringLiteral("扫码登录"),
        QStringLiteral("自动登录"), QStringLiteral("临时登录"), QStringLiteral("WPS 扫码"),
        QStringLiteral("账号登录"), QStringLiteral("手机登录"), QStringLiteral("验证码登录"),
        QStringLiteral("未登录"), QStringLiteral("建议登录"), QStringLiteral("暂不登录"),
        QStringLiteral("跳过登录"), QStringLiteral("稍后登录"),
        QStringLiteral("Sign in to"), QStringLiteral("Log in to"),
        QStringLiteral("Continue without signing in"), QStringLiteral("Stay signed out"),
    };
    static const QStringList kHubMarkers = {
        QStringLiteral("暂无打开记录"), QStringLiteral("最近"), QStringLiteral("稻壳"),
        QStringLiteral("我的云文档"), QStringLiteral("Office文档"), QStringLiteral("在线文档"),
        QStringLiteral("今日精选"), QStringLiteral("空白工作簿"), QStringLiteral("空白文档"),
        QStringLiteral("空白演示文稿"), QStringLiteral("Blank workbook"), QStringLiteral("Blank document"),
        QStringLiteral("Recent"), QStringLiteral("Templates"),
    };
    static const QStringList kPickerCategories = {
        QStringLiteral("文字"), QStringLiteral("表格"), QStringLiteral("演示"),
        QStringLiteral("PDF"), QStringLiteral("Office文档"), QStringLiteral("智能文档"),
    };

    const int winTop = session.mainWindow.geometry.isValid() ? session.mainWindow.geometry.top() : 0;

    bool hasOcrSensitive = false;
    if (sc.tree.valid) {
        sc.hasSensitiveControl = sc.tree.hasAnySensitiveControl();
        for (const auto &w : sc.tree.windows) {
            for (const auto &c : w.controls) {
                if (!c.visible || !c.enabled) continue;
                if (c.sensitive && c.sourceLayer == QLatin1String("ocr")) {
                    hasOcrSensitive = true;
                }
                const QString nm = c.name.trimmed();
                if (nm.isEmpty()) continue;
                sc.allRawLabels.append(nm);
                if (containsAnyCi(nm, kLoginOverlayMarkers)) {
                    sc.hasLoginOverlaySignal = true;
                }
                if (containsAnyCi(nm, kHubMarkers)) {
                    sc.hasHubMarkers = true;
                }
                if (equalsAnyCi(nm, kPickerCategories) || nm.contains(QStringLiteral("Office文档"))) {
                    ++pickerHits;
                }
                if (c.isSafeInteractive() && nm != QLatin1String("[REDACTED]")) {
                    const QString norm = nm.toLower();
                    if (!seenSafe.contains(norm)) {
                        seenSafe.insert(norm);
                        sc.safeLabels.append(nm);
                    }
                    const bool inTopBand = !c.rect.isValid() || (c.rect.top() - winTop <= 180);
                    if (inTopBand) {
                        for (const QString &tab : kEditorTabs) {
                            if (nm.compare(tab, Qt::CaseInsensitive) == 0) {
                                seenEditorTabs.insert(tab.toLower());
                            }
                        }
                        for (const QString &mn : kClassicMenus) {
                            if (nm.compare(mn, Qt::CaseInsensitive) == 0) {
                                seenClassicMenus.insert(mn.toLower());
                            }
                        }
                    }
                }
            }
        }
    }

    static const QRegularExpression kDocTitleRx(
        QStringLiteral(R"((工作簿\d+|文档\d+|文字文稿\d*|演示文稿\d*|Book\d+|Document\d+|Presentation\d+|\.(docx|xlsx|pptx|wps|et|dps|odt|ods)\b))"),
        QRegularExpression::CaseInsensitiveOption);

    const QString title = session.mainWindow.title.trimmed();
    if (seenEditorTabs.size() >= 2
        || (kDocTitleRx.match(title).hasMatch() && !sc.hasHubMarkers && !sc.hasLoginOverlaySignal)) {
        sc.hasEditorWorkspaceSignal = true;
    }
    if (seenClassicMenus.size() >= 2 && !sc.hasHubMarkers && !sc.hasLoginOverlaySignal) {
        sc.hasClassicMenuBarSignal = true;
    }
    if (pickerHits >= 2 && !sc.hasEditorWorkspaceSignal) {
        sc.hasCategoryPickerMarkers = true;
    }

    // Detect title-based login window OR OCR-confirmed QR/credential login overlay
    // (note: a Win32 hwnd password_edit on a normal titled utility window is privacy-sensitive for
    // PrivacyGuard, NOT automatically a blocking login overlay; whereas local OCR reading "微信扫码登录"/
    // "扫码登录"/"密码" directly off screen pixels IS a real login overlay!).
    static const QStringList kLoginTitles = {
        QStringLiteral("sign in"), QStringLiteral("log in"), QStringLiteral("login"),
        QStringLiteral("登录"), QStringLiteral("身份验证"), QStringLiteral("扫码登录"),
    };
    if (containsAnyCi(title, kLoginTitles) || hasOcrSensitive) {
        sc.hasLoginOverlaySignal = true;
    }

    return sc;
}

bool findControlByLabels(const ControlTreeSnapshot &tree,
                         const QStringList &labels,
                         bool exactOnly,
                         bool allowDestructiveForDismiss,
                         const QRect &preferZone,
                         ControlNode *out) {
    if (!tree.valid) return false;
    ControlNode best;
    int bestScore = -1;
    for (const auto &w : tree.windows) {
        for (const auto &c : w.controls) {
            if (!c.visible || !c.enabled || !c.rect.isValid()) continue;
            if (c.sensitive) continue;
            if (!allowDestructiveForDismiss && c.destructive) continue;
            if (!allowDestructiveForDismiss && !c.isSafeInteractive()) continue;
            const QString nm = c.name.trimmed();
            if (nm.isEmpty() || nm == QLatin1String("[REDACTED]")) continue;

            int matchScore = -1;
            for (const QString &lbl : labels) {
                if (nm.compare(lbl, Qt::CaseInsensitive) == 0) {
                    matchScore = 100;
                    break;
                }
                if (!exactOnly && nm.contains(lbl, Qt::CaseInsensitive)) {
                    matchScore = std::max(matchScore, 60);
                }
            }
            if (matchScore < 0) continue;
            if (preferZone.isValid() && preferZone.contains(c.rect.center())) {
                matchScore += 25;
            }
            // Prefer reasonable interactive button geometry over tiny 1-char OCR fragments
            if (c.rect.width() >= 24 && c.rect.height() >= 14) {
                matchScore += 10;
            }
            if (matchScore > bestScore) {
                bestScore = matchScore;
                best = c;
            }
        }
    }
    if (bestScore >= 0) {
        if (out) *out = best;
        return true;
    }
    return false;
}

QString preferredNewDocCategoryForApp(const RunSession &session) {
    const QString hint = QStringLiteral("%1 %2 %3")
        .arg(session.result().appName, session.selectedEntry.displayName, session.selectedEntry.winEntryPath)
        .toLower();
    if (hint.contains(QLatin1String("excel")) || hint.contains(QLatin1String("et.exe"))
        || hint.contains(QLatin1String("calc")) || hint.contains(QStringLiteral("表格"))) {
        return QStringLiteral("表格");
    }
    if (hint.contains(QLatin1String("powerpnt")) || hint.contains(QLatin1String("powerpoint"))
        || hint.contains(QLatin1String("wpp.exe")) || hint.contains(QLatin1String("impress"))
        || hint.contains(QStringLiteral("演示"))) {
        return QStringLiteral("演示");
    }
    return QStringLiteral("文字");
}

} // namespace

WorkspaceBootstrapResult WorkspaceBootstrap::enterInteractiveWorkspace(RunSession &session,
                                                                       RunRecorder &recorder,
                                                                       AiGateway *aiGateway) {
    WorkspaceBootstrapResult res;
    if (!session.display() || !session.mainWindowReady || session.isCancelled()) {
        return res;
    }

    const QString loginStrat = session.options().loginStrategy.trimmed().toLower();
    const bool allowSkipOptionalLogin = (loginStrat != QLatin1String("manual_takeover")
                                         && loginStrat != QLatin1String("interactive"));

    int overlayDismissAttempts = 0;
    int skipLoginBtnClicks = 0;
    int hubNewClicks = 0;
    int categoryPickerClicks = 0;
    bool sentStartReturn = false;
    int visionAdviceCount = 0;

    static const int kMaxRounds = 8;
    for (int round = 1; round <= kMaxRounds && !session.isCancelled(); ++round) {
        LiveScan scan = scanLiveWorkspace(session, recorder);
        if (session.mainWindow.windowId == 0) break;

        const QRect winGeo = session.mainWindow.geometry;
        const QList<WindowInfo> allWins = session.display()->listWindows();
        const quint64 actId = session.display()->activeWindow();

        // Guard: NEVER dismiss or click through a Wine crash dialog!
        bool hasCrashWin = false;
        for (const WindowInfo &w : allWins) {
            if (StateKeeper::isWineCrashDialogWindow(w)) {
                hasCrashWin = true;
                break;
            }
        }
        if (hasCrashWin) break;

        // 0. Unconditional explicit skip-login / continue-without-login button click (handles 2-step
        // confirmation popups such as "未登录仅支持使用部分功能 -> [暂不登录]" where sending Escape
        // would cancel back to the login screen!).
        if (allowSkipOptionalLogin && !scan.hasEditorWorkspaceSignal && skipLoginBtnClicks < 3) {
            static const QStringList kSkipLoginLabels = {
                QStringLiteral("暂不登录"), QStringLiteral("稍后登录"), QStringLiteral("跳过登录"),
                QStringLiteral("以后再说"), QStringLiteral("下次再说"),
                QStringLiteral("Continue without signing in"), QStringLiteral("Stay signed out"),
                QStringLiteral("Not now"), QStringLiteral("Skip sign in"), QStringLiteral("Skip login"),
            };
            ControlNode skipBtn;
            if (findControlByLabels(scan.tree, kSkipLoginLabels, false, true, QRect(), &skipBtn)) {
                ++skipLoginBtnClicks;
                const quint64 targetWin = (actId != 0) ? actId : session.mainWindow.windowId;
                const QImage ovShot = recorder.captureRootEvidenceFrame(targetWin);
                const QString ev = recorder.saveScreenshot(
                    QStringLiteral("bootstrap_skip_login_%1").arg(skipLoginBtnClicks), ovShot);
                (void)session.display()->activateWindow(targetWin);
                (void)session.display()->sendClick(skipBtn.rect.center().x(), skipBtn.rect.center().y(), 1);
                QThread::msleep(1200);
                for (int wTry = 0; wTry < 8 && !session.isCancelled(); ++wTry) {
                    if (GuiLifecycle::ensureLiveMainWindow(session, &recorder) && session.mainWindow.windowId != 0) {
                        break;
                    }
                    QThread::msleep(350);
                }
                res.dismissedOptionalOverlay = true;
                ++res.transitionsPerformed;
                recorder.recordEvent(QStringLiteral("lifecycle"), {}, {},
                                     QStringLiteral("WORKSPACE_BOOTSTRAP_DISMISSED_OVERLAY"), {},
                                     QStringLiteral("Clicked optional skip-login confirmation button '%1' at (%2,%3)")
                                         .arg(skipBtn.name).arg(skipBtn.rect.center().x()).arg(skipBtn.rect.center().y()),
                                     ev);
                continue;
            }
        }

        // 1. Optional vs mandatory login/QR overlay handling (works even on titleless frameless dialogs!)
        if (scan.hasLoginOverlaySignal && !scan.hasEditorWorkspaceSignal) {
            if (!allowSkipOptionalLogin) {
                session.loginGateDetected = true;
                res.mandatoryLoginGateDetected = true;
                res.summary = QStringLiteral("Detected login screen; deferring to %1 strategy").arg(loginStrat);
                break;
            }
            const quint64 overlayId = (actId != 0) ? actId : session.mainWindow.windowId;
            WindowInfo overlayWin = session.mainWindow;
            for (const WindowInfo &w : allWins) {
                if (w.windowId == overlayId) { overlayWin = w; break; }
            }
            const bool isConfirmModalOverOverlay = (allWins.size() >= 2 && overlayId != session.mainWindow.windowId
                                                    && !overlayWin.title.trimmed().isEmpty()
                                                    && !overlayWin.title.contains(QStringLiteral("登录"), Qt::CaseInsensitive)
                                                    && !overlayWin.title.contains(QStringLiteral("Sign in"), Qt::CaseInsensitive));
            // If this is a follow-up confirmation modal (e.g. "提示": "未登录仅支持部分功能 -> [暂不登录]")
            // and OCR missed the button text, DO NOT send Escape (which cancels back to QR login);
            // let the Vision Bootstrap Advisor below see and click "暂不登录" directly!
            if (isConfirmModalOverOverlay && visionAdviceCount < 4
                && aiGateway && aiGateway->config().enabled
                && aiGateway->hasProbedVision() && aiGateway->lastVisionProbe().supported) {
                // Fall through cleanly to Step 8 (VLM Bootstrap Advisor)
            } else if (overlayDismissAttempts < 2) {
                ++overlayDismissAttempts;
                const QImage ovShot = recorder.captureRootEvidenceFrame(overlayId);
                const QString ev = recorder.saveScreenshot(
                    QStringLiteral("bootstrap_overlay_%1").arg(overlayDismissAttempts), ovShot);

                // Only attempt keyboard/window dismissal when this is an optional overlay above another window
                // (e.g. WPS QR popup over Home Hub, allWins.size() >= 2) or a frameless titleless overlay!
                // NEVER send inputs to a sole titled Sign-In dialog when loginStrategy=skip (R4 F5).
                const bool isDismissibleOverlay = (allWins.size() >= 2)
                                                  || (overlayWin.title.trimmed().isEmpty() && !session.loginGateDetected);
                if (!isDismissibleOverlay) {
                    session.loginGateDetected = true;
                    res.mandatoryLoginGateDetected = true;
                    res.summary = QStringLiteral("Sole titled login dialog '%1' detected under login=skip; sending 0 inputs")
                        .arg(overlayWin.title);
                    break;
                }

                if (overlayDismissAttempts == 1) {
                    (void)session.display()->sendKeyCombo({QStringLiteral("Escape")}, overlayId, session.options().cancelFlag);
                    QThread::msleep(500);
                    // If still open and either another same-app window exists behind it (e.g. WPS Home Hub
                    // behind QR modal) OR this is a titleless frameless overlay, close via WM_DELETE_WINDOW.
                    const QList<WindowInfo> afterEscWins = session.display()->listWindows();
                    bool stillThere = false;
                    for (const WindowInfo &w : afterEscWins) {
                        if (w.windowId == overlayId) { stillThere = true; break; }
                    }
                    if (stillThere && (afterEscWins.size() >= 2 || overlayWin.title.trimmed().isEmpty())) {
                        (void)session.display()->closeWindow(overlayId);
                        QThread::msleep(900);
                    }
                } else if ((allWins.size() >= 2 || overlayWin.title.trimmed().isEmpty())
                           && overlayWin.geometry.isValid() && overlayWin.geometry.width() >= 200) {
                    // Frameless Qt/DirectUI login overlay ignoring Escape & WM_DELETE_WINDOW (e.g. WPS QR modal):
                    // click its top-right close '×' corner!
                    const int closeX = overlayWin.geometry.right() - 19;
                    const int closeY = overlayWin.geometry.top() + 18;
                    (void)session.display()->activateWindow(overlayId);
                    (void)session.display()->sendClick(closeX, closeY, 1);
                    QThread::msleep(1000);
                }

                // After dismissing a titleless overlay (which may have been the sole initial window),
                // poll briefly so the main workspace/hub window has time to map cleanly.
                for (int wTry = 0; wTry < 8 && !session.isCancelled(); ++wTry) {
                    if (GuiLifecycle::ensureLiveMainWindow(session, &recorder) && session.mainWindow.windowId != 0) {
                        break;
                    }
                    QThread::msleep(350);
                }
                res.dismissedOptionalOverlay = true;
                ++res.transitionsPerformed;
                recorder.recordEvent(QStringLiteral("lifecycle"), {}, {},
                                     QStringLiteral("WORKSPACE_BOOTSTRAP_DISMISSED_OVERLAY"), {},
                                     QStringLiteral("Dismissed optional login/auth overlay 0x%1 (attempt=%2)")
                                         .arg(overlayId, 0, 16).arg(overlayDismissAttempts),
                                     ev);
                continue;
            } else {
                // Still blocked by login screen after dismissal attempts -> genuine mandatory login gate!
                session.loginGateDetected = true;
                res.mandatoryLoginGateDetected = true;
                res.summary = QStringLiteral("Application remains on mandatory login screen after optional overlay dismissal");
                break;
            }
        }

        // 2. Check if we have ALREADY reached an interactive document/main workspace!
        if (scan.hasEditorWorkspaceSignal) {
            res.reachedInteractiveWorkspace = true;
            res.documentWorkspaceReady = true;
            if (!session.loginGateDetected) {
                session.satisfiedPreconditions.insert(QStringLiteral("NEW_DOC_OPENED"));
            }
            res.summary = QStringLiteral("Entered live document editor workspace '%1' (%2 visible safe controls)")
                .arg(session.mainWindow.title).arg(scan.safeLabels.size());
            break;
        }
        if (scan.hasClassicMenuBarSignal && !scan.hasHubMarkers && !scan.hasCategoryPickerMarkers) {
            res.reachedInteractiveWorkspace = true;
            res.summary = QStringLiteral("App already in classic interactive workspace '%1' (%2 visible safe controls)")
                .arg(session.mainWindow.title).arg(scan.safeLabels.size());
            break;
        }

        // 3. Direct Blank-Document Card (MS Office Start Screen, LibreOffice Start Center, WPS template gallery)
        static const QStringList kBlankCardLabels = {
            QStringLiteral("空白工作簿"), QStringLiteral("空白文档"), QStringLiteral("空白演示文稿"),
            QStringLiteral("新建空白文档"), QStringLiteral("新建空白表格"), QStringLiteral("新建空白演示"),
            QStringLiteral("Blank workbook"), QStringLiteral("Blank document"), QStringLiteral("Blank presentation"),
            QStringLiteral("Writer Document"), QStringLiteral("Calc Spreadsheet"),
        };
        ControlNode blankCard;
        if (findControlByLabels(scan.tree, kBlankCardLabels, false, false, QRect(), &blankCard)) {
            (void)session.display()->activateWindow(session.mainWindow.windowId);
            (void)session.display()->sendClick(blankCard.rect.center().x(), blankCard.rect.center().y(), 1);
            QThread::msleep(1500);
            (void)GuiLifecycle::ensureLiveMainWindow(session, &recorder);
            ++res.transitionsPerformed;
            recorder.recordEvent(QStringLiteral("lifecycle"), {}, {}, QStringLiteral("START_SCREEN_ENTERED"), {},
                                 QStringLiteral("WorkspaceBootstrap clicked blank workspace card '%1'").arg(blankCard.name));
            continue;
        }

        // 4. Generic 2-Step New-Document Category Picker (e.g. "+ 新建" modal showing local "Office文档"
        // row above cloud "在线文档" row). Prefer exact local-row OCR match for preferred category,
        // and when VLM is available let VLM visually pick the local offline document icon rather than
        // risking a lower-row cloud OCR fragment like "智能表格"!
        const bool vlmReady = (aiGateway && aiGateway->config().enabled
                               && aiGateway->hasProbedVision() && aiGateway->lastVisionProbe().supported);
        if (scan.hasCategoryPickerMarkers && categoryPickerClicks < 2) {
            const QString prefCat = preferredNewDocCategoryForApp(session);
            // Measure against active picker window geometry if a foreground popup is open
            QRect pickerGeo = winGeo;
            if (actId != 0 && actId != session.mainWindow.windowId) {
                for (const WindowInfo &w : allWins) {
                    if (w.windowId == actId && w.geometry.isValid()) { pickerGeo = w.geometry; break; }
                }
            }
            const QRect localTopBand = pickerGeo.isValid()
                ? QRect(pickerGeo.left(), pickerGeo.top(), pickerGeo.width(), (pickerGeo.height() * 45) / 100)
                : QRect();
            ControlNode catBtn;
            const bool foundExactPref = findControlByLabels(scan.tree, {prefCat}, true, false, localTopBand, &catBtn)
                && (!localTopBand.isValid() || localTopBand.contains(catBtn.rect.center()));
            const bool foundFallbackNoVlm = !foundExactPref && !vlmReady
                && findControlByLabels(scan.tree, {QStringLiteral("文字"), QStringLiteral("表格"), QStringLiteral("演示")},
                                       true, false, localTopBand, &catBtn);
            if (foundExactPref || foundFallbackNoVlm) {
                ++categoryPickerClicks;
                const quint64 targetWin = (actId != 0) ? actId : session.mainWindow.windowId;
                (void)session.display()->activateWindow(targetWin);
                (void)session.display()->sendClick(catBtn.rect.center().x(), catBtn.rect.center().y(), 1);
                QThread::msleep(2000);
                (void)GuiLifecycle::ensureLiveMainWindow(session, &recorder);
                ++res.transitionsPerformed;
                recorder.recordEvent(QStringLiteral("lifecycle"), {}, {}, QStringLiteral("START_SCREEN_ENTERED"), {},
                                     QStringLiteral("WorkspaceBootstrap selected new-document category '%1'").arg(catBtn.name));
                continue;
            }
        }

        // 5. Generic Hub "+ 新建" / "新建" / "New" Entry Button (e.g. WPS Office Home Hub)
        if (scan.hasHubMarkers && hubNewClicks < 2) {
            static const QStringList kHubNewLabels = {
                QStringLiteral("+ 新建"), QStringLiteral("新建"), QStringLiteral("新建文档"),
                QStringLiteral("New"), QStringLiteral("Create New"),
            };
            const QRect leftTopZone = winGeo.isValid()
                ? QRect(winGeo.left(), winGeo.top(), (winGeo.width() * 60) / 100, (winGeo.height() * 60) / 100)
                : QRect();
            ControlNode newBtn;
            if (findControlByLabels(scan.tree, kHubNewLabels, true, false, leftTopZone, &newBtn)
                || findControlByLabels(scan.tree, {QStringLiteral("新建")}, false, false, leftTopZone, &newBtn)) {
                ++hubNewClicks;
                (void)session.display()->activateWindow(session.mainWindow.windowId);
                (void)session.display()->sendClick(newBtn.rect.center().x(), newBtn.rect.center().y(), 1);
                QThread::msleep(1500);
                (void)GuiLifecycle::ensureLiveMainWindow(session, &recorder);
                ++res.transitionsPerformed;
                recorder.recordEvent(QStringLiteral("lifecycle"), {}, {}, QStringLiteral("START_SCREEN_ENTERED"), {},
                                     QStringLiteral("WorkspaceBootstrap clicked launcher hub '%1'").arg(newBtn.name));
                continue;
            }
        }

        // 6. Generic Welcome / Onboarding / EULA Button (unknown desktop apps)
        static const QStringList kWelcomeLabels = {
            QStringLiteral("立即体验"), QStringLiteral("开始使用"), QStringLiteral("同意并继续"),
            QStringLiteral("我知道了"), QStringLiteral("Get Started"), QStringLiteral("Accept and Continue"),
        };
        ControlNode welcomeBtn;
        if (findControlByLabels(scan.tree, kWelcomeLabels, false, false, QRect(), &welcomeBtn)) {
            (void)session.display()->activateWindow(session.mainWindow.windowId);
            (void)session.display()->sendClick(welcomeBtn.rect.center().x(), welcomeBtn.rect.center().y(), 1);
            QThread::msleep(1200);
            (void)GuiLifecycle::ensureLiveMainWindow(session, &recorder);
            ++res.transitionsPerformed;
            recorder.recordEvent(QStringLiteral("lifecycle"), {}, {}, QStringLiteral("START_SCREEN_ENTERED"), {},
                                 QStringLiteral("WorkspaceBootstrap clicked onboarding button '%1'").arg(welcomeBtn.name));
            continue;
        }

        // 7. MS Office StartScreen Return fallback (preserves fast Office startup entry)
        const QImage curFr = session.display()->captureWindow(session.mainWindow.windowId);
        const FrameBlankAnalysis ba = IDisplayDriver::analyzeBlankness(curFr);
        const StateObservation stObs = StateKeeper::detectState(
            allWins, session.mainWindow.windowId, actId, true, ba.valid && !ba.isBlank,
            scan.safeLabels, StateSignatures{});
        if (stObs.state == AppState::StartScreen && !sentStartReturn) {
            sentStartReturn = true;
            (void)session.display()->activateWindow(session.mainWindow.windowId);
            (void)session.display()->sendKeyCombo({QStringLiteral("Return")}, session.mainWindow.windowId, session.options().cancelFlag);
            QThread::msleep(1200);
            (void)GuiLifecycle::ensureLiveMainWindow(session, &recorder);
            ++res.transitionsPerformed;
            continue;
        }

        // 8. Universal Vision AI Bootstrap Advisor (handles colored/icon-only buttons like WPS "+ 新建" & "文字",
        // follow-up skip-login confirmation popups like "暂不登录", multi-step hubs, and completely unknown apps!)
        const bool needsVlmBootstrap = scan.hasHubMarkers
            || scan.hasCategoryPickerMarkers
            || session.mainWindow.title.trimmed().isEmpty()
            || (actId != 0 && actId != session.mainWindow.windowId)
            || session.result().plan.appProfile == QLatin1String("PROFILE_OFFICE");
        if (visionAdviceCount < 5 && vlmReady
            && !curFr.isNull()
            && needsVlmBootstrap) {
            ++visionAdviceCount;
            // Capture the active foreground window (e.g. WPS "提示" skip-login confirm or "+ 新建" picker)
            // when distinct from mainWindow!
            quint64 advWinId = session.mainWindow.windowId;
            QRect advGeo = winGeo;
            QString advTitle = session.mainWindow.title;
            if (actId != 0 && actId != session.mainWindow.windowId) {
                for (const WindowInfo &w : allWins) {
                    if (w.windowId == actId && w.geometry.isValid() && w.geometry.width() >= 180 && w.geometry.height() >= 120) {
                        advWinId = actId;
                        advGeo = w.geometry;
                        advTitle = w.title;
                        break;
                    }
                }
            }
            const QImage advFrame = (advWinId == session.mainWindow.windowId)
                ? curFr
                : session.display()->captureWindow(advWinId);
            if (!advFrame.isNull()) {
                const QImage redacted = PrivacyGuard::redactImageRegions(
                    advFrame, scan.tree.valid ? scan.tree.allSensitiveRects() : QList<QRect>{}, advGeo.topLeft());
                const SomAnnotationResult som = scan.tree.valid
                    ? SomAnnotator::annotate(redacted, scan.tree, advGeo.topLeft())
                    : SomAnnotationResult{};
                const QImage imgToSend = !som.annotatedImage.isNull() ? som.annotatedImage : redacted;
                const AiBootstrapAdvice adv = aiGateway->adviseWorkspaceBootstrap(
                    imgToSend, advTitle, session.result().appName,
                    scan.tree, som.markToControl, session.options().cancelFlag);
                recorder.recordEvent(QStringLiteral("lifecycle"), {}, {}, QStringLiteral("WORKSPACE_BOOTSTRAP_VLM_ADVICE"),
                                     adv.ok ? QString() : adv.reasonCode,
                                     QStringLiteral("VLM bootstrap #%1 on '%2' (0x%3): ok=%4 state=%5 action=%6 mark=%7 pt=(%8,%9) detail=%10")
                                         .arg(visionAdviceCount).arg(advTitle).arg(advWinId, 0, 16)
                                         .arg(adv.ok ? QStringLiteral("true") : QStringLiteral("false"))
                                         .arg(adv.state, adv.action).arg(adv.markId)
                                         .arg(adv.xNorm).arg(adv.yNorm).arg(adv.detail));
                if (adv.ok) {
                    if (adv.state == QLatin1String("WORKSPACE")) {
                        res.reachedInteractiveWorkspace = true;
                        break;
                    }
                    if (adv.state == QLatin1String("MANDATORY_LOGIN")) {
                        session.loginGateDetected = true;
                        res.mandatoryLoginGateDetected = true;
                        break;
                    }
                    if (adv.action == QLatin1String("click_mark") && som.markToControl.contains(adv.markId)) {
                        const ControlNode target = som.markToControl.value(adv.markId);
                        if (target.isSafeInteractive() && target.rect.isValid()) {
                            (void)session.display()->activateWindow(advWinId);
                            (void)session.display()->sendClick(target.rect.center().x(), target.rect.center().y(), 1);
                            QThread::msleep(1600);
                            for (int wTry = 0; wTry < 6 && !session.isCancelled(); ++wTry) {
                                if (GuiLifecycle::ensureLiveMainWindow(session, &recorder) && session.mainWindow.windowId != 0) break;
                                QThread::msleep(350);
                            }
                            ++res.transitionsPerformed;
                            recorder.recordEvent(QStringLiteral("lifecycle"), {}, {}, QStringLiteral("START_SCREEN_ENTERED"), {},
                                                 QStringLiteral("WorkspaceBootstrap VLM clicked mark #%1 '%2' (%3)")
                                                     .arg(adv.markId).arg(target.name, adv.detail));
                            continue;
                        }
                    } else if (adv.action == QLatin1String("click_point") && adv.hasNormPoint
                               && advGeo.isValid() && advGeo.width() >= 64 && advGeo.height() >= 48) {
                        const int gx = std::clamp(advGeo.left() + (adv.xNorm * advGeo.width()) / 1000,
                                                  advGeo.left() + 1, advGeo.right() - 1);
                        const int gy = std::clamp(advGeo.top() + (adv.yNorm * advGeo.height()) / 1000,
                                                  advGeo.top() + 1, advGeo.bottom() - 1);
                        const QPoint pt(gx, gy);
                        bool hitsBlocked = false;
                        QString blockedName;
                        if (scan.tree.valid) {
                            const bool advIsForegroundChild = (advWinId != session.mainWindow.windowId);
                            for (const auto &w : scan.tree.windows) {
                                // Ignore larger background windows occluded behind an active foreground modal
                                // (e.g. an 800x600 background login window behind a 480x420 "提示" confirmation modal).
                                const bool isBackgroundWin = advIsForegroundChild
                                    && w.rect.isValid()
                                    && (w.rect.width() > advGeo.width() + 60 || w.rect.height() > advGeo.height() + 60)
                                    && (advTitle.isEmpty() || w.title.trimmed() != advTitle.trimmed());
                                for (const auto &c : w.controls) {
                                    if (!(c.destructive || c.sensitive) || !c.rect.isValid() || !c.rect.contains(pt)) {
                                        continue;
                                    }
                                    if (isBackgroundWin && c.sourceLayer != QLatin1String("ocr")) {
                                        continue;
                                    }
                                    // Full-window canvas/container widgets (e.g. top-level "账号登录" container)
                                    // are not clickable buttons and must not mask leaf buttons drawn above them.
                                    const bool isLargeContainer = (c.role == QLatin1String("control")
                                                                   || c.role == QLatin1String("pane")
                                                                   || c.role == QLatin1String("window"))
                                        && c.rect.width() >= (advGeo.width() * 7) / 10
                                        && c.rect.height() >= (advGeo.height() * 7) / 10;
                                    if (isLargeContainer) {
                                        continue;
                                    }
                                    hitsBlocked = true;
                                    blockedName = c.name;
                                    break;
                                }
                                if (hitsBlocked) break;
                            }
                        }
                        if (!hitsBlocked && advGeo.contains(pt)) {
                            (void)session.display()->activateWindow(advWinId);
                            (void)session.display()->sendClick(gx, gy, 1);
                            QThread::msleep(1800);
                            for (int wTry = 0; wTry < 6 && !session.isCancelled(); ++wTry) {
                                if (GuiLifecycle::ensureLiveMainWindow(session, &recorder) && session.mainWindow.windowId != 0) break;
                                QThread::msleep(350);
                            }
                            ++res.transitionsPerformed;
                            recorder.recordEvent(QStringLiteral("lifecycle"), {}, {}, QStringLiteral("START_SCREEN_ENTERED"), {},
                                                 QStringLiteral("WorkspaceBootstrap VLM clicked visual point (%1,%2) (%3)")
                                                     .arg(gx).arg(gy).arg(adv.detail));
                            continue;
                        } else if (hitsBlocked) {
                            recorder.recordEvent(QStringLiteral("lifecycle"), {}, {}, QStringLiteral("WORKSPACE_BOOTSTRAP_BLOCKED_POINT"),
                                                 QStringLiteral("CLICK_TARGET_DESTRUCTIVE"),
                                                 QStringLiteral("Blocked VLM point (%1,%2) intersecting protected control '%3'")
                                                     .arg(gx).arg(gy).arg(blockedName));
                        }
                    } else if (adv.action == QLatin1String("escape") || adv.action == QLatin1String("close_overlay")) {
                        if (adv.action == QLatin1String("close_overlay") && allWins.size() >= 2) {
                            (void)session.display()->closeWindow(advWinId);
                        } else {
                            (void)session.display()->sendKeyCombo({QStringLiteral("Escape")}, advWinId, session.options().cancelFlag);
                        }
                        QThread::msleep(800);
                        (void)GuiLifecycle::ensureLiveMainWindow(session, &recorder);
                        ++res.transitionsPerformed;
                        continue;
                    }
                }
            }
        }

        // App is already in its steady natural workspace (no hub/overlay/wizard detected)
        res.reachedInteractiveWorkspace = true;
        break;
    }

    // For media/graphics editors (e.g. Photoshop / GIMP / Paint) that launch onto an empty workspace
    // with no open canvas (disabling Ctrl+A, Ctrl+S, layers, filters, text tools, document tabs),
    // open a clean blank canvas via Ctrl+N -> Return (retrying after splash->main UI settle) so
    // downstream functional, crawl & Phase-2 replay tests exercise an active document!
    if (!session.isCancelled()
        && !session.loginGateDetected
        && session.mainWindow.windowId != 0
        && session.result().plan.appProfile == QLatin1String("PROFILE_MEDIA_GRAPHICS")
        && !session.satisfiedPreconditions.contains(QStringLiteral("NEW_DOC_OPENED"))) {
        for (int attempt = 1; attempt <= 3 && !session.isCancelled(); ++attempt) {
            if (attempt == 1) {
                // Newly rebound MDI windows (e.g. Photoshop after closing splash) need a brief settle before hotkeys register.
                QThread::msleep(1200);
            } else {
                QThread::msleep(800);
            }
            (void)GuiLifecycle::ensureLiveMainWindow(session, &recorder);
            if (session.mainWindow.windowId == 0) break;
            (void)session.display()->activateWindow(session.mainWindow.windowId);
            // Click neutral workspace center so Wine MDI frame holds keyboard focus before Ctrl+N
            if (session.mainWindow.geometry.isValid() && session.mainWindow.geometry.width() >= 400) {
                (void)session.display()->sendClick(session.mainWindow.geometry.center().x(),
                                                   session.mainWindow.geometry.center().y(), 1);
                QThread::msleep(180);
            }
            const QImage beforeCanvas = session.display()->captureScreen();
            QSet<quint64> beforeIds;
            for (const auto &w : session.display()->listWindows()) beforeIds.insert(w.windowId);
            if (!session.display()->sendKeyCombo({QStringLiteral("Ctrl"), QStringLiteral("N")},
                                                 session.mainWindow.windowId, session.options().cancelFlag).ok) {
                continue;
            }
            bool dialogOpened = false;
            quint64 actAfterCtrlN = 0;
            for (int poll = 0; poll < 8 && !session.isCancelled(); ++poll) {
                QThread::msleep(250);
                actAfterCtrlN = session.display()->activeWindow();
                QSet<quint64> afterIds;
                for (const auto &w : session.display()->listWindows()) afterIds.insert(w.windowId);
                if ((actAfterCtrlN != 0 && actAfterCtrlN != session.mainWindow.windowId)
                    || (afterIds != beforeIds)) {
                    dialogOpened = true;
                    break;
                }
                const QImage afterCtrlN = session.display()->captureScreen();
                if (!beforeCanvas.isNull() && !afterCtrlN.isNull()) {
                    const ImageDiffResult d = ImageDiff::compare(beforeCanvas, afterCtrlN, QRect(), 12);
                    if (d.comparable && d.pixelDiffRatio >= 0.005) {
                        dialogOpened = true;
                        break;
                    }
                }
            }
            if (!dialogOpened) continue;

            const quint64 confirmTarget = (actAfterCtrlN != 0) ? actAfterCtrlN : session.mainWindow.windowId;
            (void)session.display()->sendKeyCombo({QStringLiteral("Return")}, confirmTarget, session.options().cancelFlag);
            QThread::msleep(1500);
            (void)GuiLifecycle::ensureLiveMainWindow(session, &recorder);
            const QImage afterConfirm = session.display()->captureScreen();
            bool canvasVisible = false;
            if (!beforeCanvas.isNull() && !afterConfirm.isNull()) {
                const ImageDiffResult dc = ImageDiff::compare(beforeCanvas, afterConfirm, QRect(), 12);
                canvasVisible = (dc.comparable && dc.pixelDiffRatio >= 0.01);
            }
            if (!canvasVisible) {
                const QString tLow = session.mainWindow.title.toLower();
                canvasVisible = tLow.contains(QStringLiteral("未标题")) || tLow.contains(QLatin1String("untitled"));
            }
            if (canvasVisible) {
                res.documentWorkspaceReady = true;
                ++res.transitionsPerformed;
                session.satisfiedPreconditions.insert(QStringLiteral("NEW_DOC_OPENED"));
                recorder.recordEvent(QStringLiteral("lifecycle"), {}, {}, QStringLiteral("BLANK_CANVAS_OPENED"), {},
                                     QStringLiteral("WorkspaceBootstrap opened blank media canvas via Ctrl+N -> Return (attempt=%1)")
                                         .arg(attempt));
                break;
            }
            (void)session.display()->sendKeyCombo({QStringLiteral("Escape")}, confirmTarget, session.options().cancelFlag);
            QThread::msleep(300);
        }
    }

    // Final stabilized live workspace scan so U3 (Grounded Authoring) and Stage-2 have exact live controls!
    if (!session.isCancelled() && session.mainWindow.windowId != 0) {
        if (res.transitionsPerformed > 0) {
            QThread::msleep(600);
        }
        const LiveScan finalScan = scanLiveWorkspace(session, recorder);
        res.finalWindowTitle = session.mainWindow.title;
        res.visibleLabels = finalScan.safeLabels;
        res.finalControlTree = finalScan.tree;
        if (finalScan.hasEditorWorkspaceSignal) {
            res.reachedInteractiveWorkspace = true;
            res.documentWorkspaceReady = true;
            if (!session.loginGateDetected) {
                session.satisfiedPreconditions.insert(QStringLiteral("NEW_DOC_OPENED"));
            }
        } else if (res.transitionsPerformed > 0
                   && !res.finalWindowTitle.trimmed().isEmpty()
                   && finalScan.safeLabels.size() >= 3
                   && !finalScan.hasHubMarkers
                   && !finalScan.hasCategoryPickerMarkers
                   && !finalScan.hasLoginOverlaySignal) {
            res.reachedInteractiveWorkspace = true;
            if (!session.loginGateDetected && session.result().plan.appProfile == QLatin1String("PROFILE_OFFICE")) {
                res.documentWorkspaceReady = true;
                session.satisfiedPreconditions.insert(QStringLiteral("NEW_DOC_OPENED"));
            }
        }
        if (res.summary.isEmpty()) {
            res.summary = QStringLiteral("Workspace ready ('%1', transitions=%2, visible_controls=%3, doc_ready=%4)")
                .arg(res.finalWindowTitle)
                .arg(res.transitionsPerformed)
                .arg(res.visibleLabels.size())
                .arg(res.documentWorkspaceReady ? QStringLiteral("true") : QStringLiteral("false"));
        }
        recorder.recordEvent(QStringLiteral("lifecycle"), {}, {}, QStringLiteral("WORKSPACE_BOOTSTRAP_READY"), {},
                             res.summary);
    }

    return res;
}

} // namespace wv
