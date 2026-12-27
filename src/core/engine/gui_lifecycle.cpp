#include "engine/gui_lifecycle.h"

#include "ai/privacy_guard.h"
#include "engine/lifecycle_strategy.h"
#include "engine/state_keeper.h"
#include "parity/image_diff.h"
#include "probe/control_probe.h"

#include <QBuffer>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QThread>

#include <algorithm>

namespace wv {

namespace {

bool isAuxiliaryToolWindow(const WindowInfo &w) {
    const QString t = w.title.toLower();
    const QString cls = w.wmClass.toLower();
    return t.contains(QStringLiteral("tool palette"))
        || t.contains(QStringLiteral("palette"))
        || cls.contains(QStringLiteral("tool_palette"))
        || cls.contains(QStringLiteral("toolbar"))
        || cls.contains(QStringLiteral("tooltip"));
}

struct WindowCandidateEval {
    WindowInfo win;
    QImage frame;
    bool valid = false;
    bool nonBlank = false;
    bool meetsSize = false;
    bool ownedByTask = false;
    bool notAux = true;
    bool notModal = true;
    qint64 area = 0;

    bool isBetterThan(const WindowCandidateEval &other) const {
        if (!other.valid) return valid;
        if (!valid) return false;
        const bool okA = nonBlank && meetsSize;
        const bool okB = other.nonBlank && other.meetsSize;
        if (okA != okB) return okA;
        if (nonBlank != other.nonBlank) return nonBlank;
        if (notModal != other.notModal) return notModal;
        if (notAux != other.notAux) return notAux;
        if (ownedByTask != other.ownedByTask) return ownedByTask;
        return area > other.area;
    }
};

// Evaluates all mapped windows in one tick by entry/task ownership, role, blankness,
// and assertion size criteria instead of locking onto enumeration order (T5).
WindowCandidateEval selectBestWindowCandidate(const QList<WindowInfo> &wins,
                                              const QSet<qint64> &infraPids,
                                              const QSet<qint64> &bizPids,
                                              IDisplayDriver *display,
                                              int minWidth,
                                              int minHeight,
                                              bool excludeSplash,
                                              bool *sawSplashOut,
                                              bool *hadBlankOnlyOut,
                                              const WindowInfo *primaryRef = nullptr) {
    WindowCandidateEval best;
    bool anyNonBlank = false;
    bool anyCandidate = false;

    for (const WindowInfo &w : wins) {
        if (w.geometry.width() <= 0 || w.geometry.height() <= 0) continue;
        if (GuiLifecycle::isWineInfraWindow(w, infraPids)) continue;
        if (excludeSplash && GuiLifecycle::isSplashWindow(w)) {
            if (sawSplashOut) *sawSplashOut = true;
            continue;
        }
        anyCandidate = true;

        WindowCandidateEval cur;
        cur.win = w;
        cur.valid = true;
        cur.frame = display ? display->captureWindow(w.windowId) : QImage();
        const FrameBlankAnalysis blank = IDisplayDriver::analyzeBlankness(cur.frame);
        cur.nonBlank = (blank.valid && !blank.isBlank);
        if (cur.nonBlank) anyNonBlank = true;
        cur.meetsSize = (w.geometry.width() >= minWidth && w.geometry.height() >= minHeight);
        cur.ownedByTask = (w.pid > 0 && bizPids.contains(w.pid));
        cur.notAux = !isAuxiliaryToolWindow(w);
        cur.notModal = (primaryRef == nullptr) || !GuiLifecycle::isLikelyModalOrUtilityDialog(w, *primaryRef);
        cur.area = static_cast<qint64>(w.geometry.width()) * static_cast<qint64>(w.geometry.height());

        if (cur.isBetterThan(best)) {
            best = cur;
        }
    }

    if (hadBlankOnlyOut) {
        *hadBlankOnlyOut = anyCandidate && !anyNonBlank;
    }
    return best;
}

} // namespace

bool GuiLifecycle::isWineInfraWindow(const WindowInfo &w, const QSet<qint64> &wineInfraPids) {
    if (w.pid > 0 && wineInfraPids.contains(w.pid)) {
        return true;
    }
    const QString cls = w.wmClass.trimmed().toLower();
    static const QStringList kInfraClasses = {
        QStringLiteral("wineboot.exe"),
        QStringLiteral("rundll32.exe"),
        QStringLiteral("explorer.exe"),
        QStringLiteral("winemenubuilder.exe"),
        QStringLiteral("conhost.exe"),
        QStringLiteral("control.exe"),
        QStringLiteral("winedbg.exe"),
    };
    for (const QString &ic : kInfraClasses) {
        if (cls.contains(ic)) return true;
    }
    const QString t = w.title.trimmed().toLower();
    return t == QLatin1String("wine")
        || t == QLatin1String("wine configuration")
        || t == QStringLiteral("程序错误")
        || t == QStringLiteral("程序错误详情")
        || t == QLatin1String("program error")
        || t == QLatin1String("wine debugger");
}

bool GuiLifecycle::isSplashWindow(const WindowInfo &w) {
    // Strictly distinguish splash/tiny helper windows from legitimate small business windows (R1).
    // Business size thresholds (min_width / min_height) are enforced by assert_window_ready!
    if (w.geometry.width() < 32 || w.geometry.height() < 32) {
        return true;
    }
    const QString t = w.title.trimmed().toLower();
    if (t == QLatin1String("splash") || t.contains(QLatin1String("splash screen"))) {
        return true;
    }
    // Filter compact localized startup loading splashes (e.g. Office "正在打开 - Excel" 400x248,
    // "Excel Startup", "Loading...", etc.) while never misclassifying normal small app dialogs/windows.
    const bool compactLoadingSize = (w.geometry.width() <= 560 && w.geometry.height() <= 380);
    if (compactLoadingSize
        && (t.contains(QStringLiteral("正在打开"))
            || t.contains(QStringLiteral("正在启动"))
            || t.contains(QStringLiteral("加载中"))
            || t.contains(QStringLiteral("启动中"))
            || t.startsWith(QLatin1String("opening "))
            || t.startsWith(QLatin1String("starting "))
            || t.startsWith(QLatin1String("loading "))
            || t.contains(QLatin1String("startup"))
            || t.contains(QLatin1String("initializing"))
            || t.contains(QLatin1String("launching"))
            || t.contains(QLatin1String("splash")))) {
        return true;
    }
    return false;
}

bool GuiLifecycle::isLoadingSplashFrame(const QImage &frame, const QString &ocrTextOverride) {
    static const QRegularExpression kSplashOcrRx(
        QStringLiteral(R"((正在读取|正在初始化|正在载入|正在加载|正在启动|读取首选项|初始化面板|正在扫描插件|Reading Preferences|Initializing|Loading plug-?ins|Starting up|Splash Screen))"),
        QRegularExpression::CaseInsensitiveOption);
    // Secondary splash signature ONLY valid when the window ALSO has a heavy shaped pure-black border (>=70%):
    // catches Adobe/commercial splash art whose tiny status line transiently failed OCR while copyright/credits remain crisp!
    static const QRegularExpression kShapedSplashCreditsRx(
        QStringLiteral(R"((All rights reserved|©\s*19\d\d|©\s*20\d\d|199\d[-–]20\d\d|Adobe.{0,24}Extended|Thomas Knoll))"),
        QRegularExpression::CaseInsensitiveOption);

    if (!ocrTextOverride.trimmed().isEmpty()) {
        return kSplashOcrRx.match(ocrTextOverride).hasMatch();
    }
    if (frame.isNull() || frame.width() < 200 || frame.height() < 150) {
        return false;
    }

    // Fast pure-pixel gate: shaped / borderless splash windows (e.g. Adobe Photoshop CS6 848x716)
    // render over pure-black transparent outer corners/margins (>= 45% outer 10% ring pure black).
    // Normal workspace windows fail this check in < 1 ms with zero OCR overhead!
    const QImage rgb = frame.convertToFormat(QImage::Format_RGB32);
    const int w = rgb.width();
    const int h = rgb.height();
    const int marginX = std::max(8, w / 10);
    const int marginY = std::max(8, h / 10);
    int borderSamples = 0;
    int blackSamples = 0;
    for (int y = 0; y < h; y += 4) {
        const QRgb *line = reinterpret_cast<const QRgb *>(rgb.constScanLine(y));
        const bool inVertBorder = (y < marginY || y >= h - marginY);
        for (int x = 0; x < w; x += 4) {
            if (!inVertBorder && x >= marginX && x < w - marginX) continue;
            const QRgb px = line[x];
            ++borderSamples;
            if (qRed(px) < 12 && qGreen(px) < 12 && qBlue(px) < 12) {
                ++blackSamples;
            }
        }
    }
    if (borderSamples <= 0 || (blackSamples * 100) < (borderSamples * 45)) {
        return false;
    }
    const bool heavyShapedBorder = ((blackSamples * 100) >= (borderSamples * 70));

    const QString tessBin = QStandardPaths::findExecutable(QStringLiteral("tesseract"));
    if (tessBin.isEmpty()) return false;

    // Inspect central splash text region (20%..80% X, 20%..82% Y) at 2x dark-theme preprocessed grayscale
    const QRect roi(w / 5, h / 5, std::max(64, (w * 3) / 5), std::max(48, (h * 62) / 100));
    const QImage crop = rgb.copy(roi.intersected(rgb.rect()));
    const QImage scaled = crop.scaled(crop.width() * 2, crop.height() * 2,
                                      Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    const QImage prep = ControlTreeSnapshot::preprocessImageForOcr(scaled);
    QByteArray pngBytes;
    QBuffer buf(&pngBytes);
    buf.open(QIODevice::WriteOnly);
    if (!prep.save(&buf, "PNG") || pngBytes.isEmpty()) return false;

    static QString cachedLangs;
    static bool langsChecked = false;
    if (!langsChecked) {
        langsChecked = true;
        cachedLangs = QStringLiteral("eng");
        QProcess lp;
        lp.start(tessBin, {QStringLiteral("--list-langs")});
        if (lp.waitForStarted(1500) && lp.waitForFinished(2500)) {
            const QString out = QString::fromUtf8(lp.readAllStandardOutput() + lp.readAllStandardError());
            if (out.contains(QLatin1String("chi_sim"), Qt::CaseInsensitive)) {
                cachedLangs = QStringLiteral("chi_sim+eng");
            }
        }
    }

    QProcess tp;
    tp.start(tessBin, {QStringLiteral("stdin"), QStringLiteral("stdout"),
                       QStringLiteral("-l"), cachedLangs,
                       QStringLiteral("--psm"), QStringLiteral("6")});
    if (!tp.waitForStarted(1500)) return false;
    tp.write(pngBytes);
    tp.closeWriteChannel();
    if (!tp.waitForFinished(3000) || tp.exitCode() != 0) {
        tp.kill();
        tp.waitForFinished(400);
        return false;
    }
    const QString ocrText = QString::fromUtf8(tp.readAllStandardOutput());
    if (kSplashOcrRx.match(ocrText).hasMatch()) {
        return true;
    }
    if (heavyShapedBorder && kShapedSplashCreditsRx.match(ocrText).hasMatch()) {
        return true;
    }
    return false;
}

bool GuiLifecycle::isLoginDialogWindow(const WindowInfo &w) {
    const QString t = w.title.trimmed().toLower();
    if (t.isEmpty()) return false;
    return t.contains(QLatin1String("sign in"))
        || t.contains(QLatin1String("log in"))
        || t.contains(QLatin1String("login"))
        || t.contains(QStringLiteral("登录"))
        || t.contains(QStringLiteral("身份验证"));
}

bool GuiLifecycle::isOfficeRecoveryDialog(const WindowInfo &w) {
    if (!w.geometry.isValid()) return false;
    if (StateKeeper::isWineCrashDialogWindow(w)) return false;
    // Office crash-recovery / Safe Mode prompt is a compact modal dialog (e.g. 329x96 "Microsoft Excel")
    // asking "Excel 上次启动失败...是否要在安全模式中启动? [是(Y)] [否(N)]".
    const bool compactModal = (w.geometry.width() >= 180 && w.geometry.width() <= 560
                               && w.geometry.height() >= 60 && w.geometry.height() <= 240);
    if (!compactModal) return false;
    const QString t = w.title.trimmed().toLower();
    return t == QLatin1String("microsoft excel")
        || t == QLatin1String("microsoft word")
        || t == QLatin1String("microsoft powerpoint")
        || t == QLatin1String("excel")
        || t == QLatin1String("word")
        || t == QLatin1String("powerpoint")
        || t.contains(QStringLiteral("安全模式"))
        || t.contains(QLatin1String("safe mode"));
}

bool GuiLifecycle::isLikelyModalOrUtilityDialog(const WindowInfo &candidate, const WindowInfo &primaryMain) {
    if (candidate.windowId == 0 || candidate.windowId == primaryMain.windowId) {
        return false;
    }
    if (candidate.transientFor != 0) {
        return true;
    }
    const QString wt = candidate.windowType.trimmed().toLower();
    if (wt == QLatin1String("dialog")
        || wt == QLatin1String("utility")
        || wt == QLatin1String("splash")
        || wt == QLatin1String("toolbar")
        || wt == QLatin1String("menu")
        || wt == QLatin1String("popup_menu")
        || wt == QLatin1String("dropdown_menu")) {
        return true;
    }
    if (isAuxiliaryToolWindow(candidate) || isLoginDialogWindow(candidate) || isOfficeRecoveryDialog(candidate)) {
        return true;
    }
    const QString title = candidate.title.trimmed();
    static const QRegularExpression kPrimarySdiDocRx(
        QStringLiteral(R"((工作簿\s*\d+|Workbook\s*\d+|文字文稿\s*\d+|文档\s*\d+|Document\s*\d+|演示文稿\s*\d+|Presentation\s*\d+|表格\s*\d+|Sheet\s*\d+|未标题[- ]?\d+|Untitled[- ]?\d+))"),
        QRegularExpression::CaseInsensitiveOption);
    if (!title.isEmpty() && kPrimarySdiDocRx.match(title).hasMatch()
        && candidate.geometry.width() >= 500 && candidate.geometry.height() >= 360) {
        return false;
    }
    // Common modal / tool / export / file-chooser / settings dialogs across Office, WPS, Adobe, Qt, and Win32 apps
    static const QRegularExpression kModalDialogTitleRx(
        QStringLiteral(R"((输出为|导出为|导出PDF|导出OFD|打印|页面设置|另存为|查找和替换|查找与替换|AI校对|拼写检查|字数统计|文档加密|保护工作表|设置单元格格式|宏|加载项|^(导出|选项|设置|首选项|查找|替换|打开|插入|格式|字体|段落|样式|属性|关于|提示|警告|确认|校对|保护|密码|模板)$|\b(Export|Print|Page Setup|Save As|Find and Replace|Options|Settings|Preferences|Properties|About|Spell Check|Word Count|Macro|Add-ins|Open|Load|Save|Choose|Select File|Browse|New Image|Canvas Size|Resize|Customize|Configure|Plugins)\b))"),
        QRegularExpression::CaseInsensitiveOption);
    if (!title.isEmpty() && kModalDialogTitleRx.match(title).hasMatch()) {
        return true;
    }
    // Size-ratio heuristic: a secondary window strictly smaller than 75% of a full primary workspace
    // without a primary SDI document title is almost always a modal/tool dialog.
    if (primaryMain.geometry.isValid() && primaryMain.geometry.width() >= 600 && primaryMain.geometry.height() >= 400
        && candidate.geometry.isValid() && candidate.geometry.width() > 0 && candidate.geometry.height() > 0) {
        const qint64 mainArea = static_cast<qint64>(primaryMain.geometry.width()) * static_cast<qint64>(primaryMain.geometry.height());
        const qint64 candArea = static_cast<qint64>(candidate.geometry.width()) * static_cast<qint64>(candidate.geometry.height());
        if (mainArea > 0 && candArea * 100LL < mainArea * 75LL) {
            return true;
        }
    }
    return false;
}

bool GuiLifecycle::isForeignExternalWindow(const WindowInfo &w,
                                           const WindowInfo &mainWin,
                                           const QSet<qint64> &appPids,
                                           bool isBrowserTarget) {
    if (isBrowserTarget || w.windowId == 0 || w.windowId == mainWin.windowId) {
        return false;
    }
    if (StateKeeper::isWineCrashDialogWindow(w)) {
        return false;
    }
    if (w.transientFor != 0 && w.transientFor == mainWin.windowId) {
        return false;
    }
    const bool sameClass = !mainWin.wmClass.isEmpty()
        && w.wmClass.compare(mainWin.wmClass, Qt::CaseInsensitive) == 0;
    const bool samePid = (mainWin.pid > 0 && w.pid > 0 && w.pid == mainWin.pid)
        || (w.pid > 0 && appPids.contains(w.pid));
    if (sameClass || samePid) {
        return false;
    }
    const QString clsLow = w.wmClass.trimmed().toLower();
    const QString hay = (clsLow + QLatin1Char(' ') + w.title.trimmed().toLower());
    // Explicit Wine external URL/help launcher processes
    if (clsLow.contains(QLatin1String("winebrowser")) || clsLow.contains(QLatin1String("iexplore"))) {
        return true;
    }
    // If mainWindow is a Wine Windows app (*.exe WM_CLASS), ANY non-.exe Linux native host window
    // from a foreign PID (Firefox, Chromium, Evince, Okular, Yelp, xdg-open helper, etc.) is a
    // foreign external helper application — zero hardcoded browser name list required!
    const bool mainIsWineExe = mainWin.wmClass.trimmed().endsWith(QLatin1String(".exe"), Qt::CaseInsensitive);
    const bool candIsWineExe = clsLow.endsWith(QLatin1String(".exe"));
    if (mainIsWineExe && !candIsWineExe && !clsLow.isEmpty()) {
        if (clsLow.contains(QLatin1String("openbox")) || clsLow.contains(QLatin1String("wine"))) {
            return false;
        }
        return true;
    }
    // Fallback for non-.exe mainWindow (e.g. mock/native Linux tests)
    static const QStringList kExternalHelpers = {
        QStringLiteral("firefox"), QStringLiteral("mozilla"), QStringLiteral("navigator"),
        QStringLiteral("chromium"), QStringLiteral("google-chrome"), QStringLiteral("chrome"),
        QStringLiteral("winebrowser"), QStringLiteral("iexplore"), QStringLiteral("msedge"),
        QStringLiteral("epiphany"), QStringLiteral("evince"), QStringLiteral("okular"),
    };
    for (const QString &tok : kExternalHelpers) {
        if (hay.contains(tok)) return true;
    }
    return false;
}

bool GuiLifecycle::isChromeInvariantViolated(const QRect &baselineGeom,
                                             const QRect &currentGeom,
                                             const QSize &screenSize,
                                             const QImage &baselineTopBand,
                                             const QImage &currentTopBand,
                                             QString *reasonOut) {
    if (reasonOut) reasonOut->clear();
    if (!baselineGeom.isValid() || !currentGeom.isValid()) {
        return false;
    }
    double topDiff = 0.0;
    bool topDiffValid = false;
    double baseLumaStd = 0.0;
    double curLumaStd = 0.0;
    if (!baselineTopBand.isNull() && !currentTopBand.isNull()
        && baselineTopBand.width() >= 64 && baselineTopBand.height() >= 12) {
        const QImage curAligned = (currentTopBand.size() == baselineTopBand.size())
            ? currentTopBand
            : currentTopBand.scaled(baselineTopBand.size(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        const ImageDiffResult dr = ImageDiff::compare(baselineTopBand, curAligned, QRect(), 18);
        if (dr.comparable) {
            topDiff = dr.pixelDiffRatio;
            topDiffValid = true;
        }
        baseLumaStd = IDisplayDriver::analyzeBlankness(baselineTopBand).lumaStdDev;
        curLumaStd = IDisplayDriver::analyzeBlankness(curAligned).lumaStdDev;
    }

    if (screenSize.isValid() && screenSize.width() >= 640 && screenSize.height() >= 480) {
        const bool baseWasNonFullscreen = (baselineGeom.width() < screenSize.width() - 12)
            || (baselineGeom.height() < screenSize.height() - 12);
        const bool curCoversFullScreen = (currentGeom.width() >= screenSize.width() - 4)
            && (currentGeom.height() >= screenSize.height() - 4);
        if (baseWasNonFullscreen && curCoversFullScreen
            && (!topDiffValid || topDiff >= 0.02 || curLumaStd < baseLumaStd * 0.6)) {
            if (reasonOut) {
                *reasonOut = QStringLiteral("Window entered fullscreen (%1x%2 -> %3x%4, topBandDiff=%5)")
                    .arg(baselineGeom.width()).arg(baselineGeom.height())
                    .arg(currentGeom.width()).arg(currentGeom.height())
                    .arg(topDiff, 0, 'f', 3);
            }
            return true;
        }
    }

    if (topDiffValid && baseLumaStd >= 12.0 && curLumaStd < 4.5 && topDiff >= 0.02) {
        if (reasonOut) {
            *reasonOut = QStringLiteral("Top menu chrome vanished (lumaStdDev %1 -> %2, diff=%3)")
                .arg(baseLumaStd, 0, 'f', 1).arg(curLumaStd, 0, 'f', 1).arg(topDiff, 0, 'f', 3);
        }
        return true;
    }
    return false;
}

bool GuiLifecycle::ensureLiveMainWindow(RunSession &session, RunRecorder *recorder) {
    IDisplayDriver *display = session.display();
    if (!display || session.mainWindow.windowId == 0) {
        return false;
    }

    const QList<WindowInfo> wins = display->listWindows();
    for (const WindowInfo &w : wins) {
        if (w.windowId == session.mainWindow.windowId) {
            // Keep exact window handle when still mapped (never mask a frozen/ANR window)
            if (w.geometry.isValid()) session.mainWindow.geometry = w.geometry;
            if (!w.title.isEmpty()) session.mainWindow.title = w.title;
            session.mainWindow.supportsPing = w.supportsPing;
            return true;
        }
    }

    QSet<qint64> infraPids;
    QSet<qint64> bizPids;
    if (!session.options().disableProcessTelemetry) {
        for (const auto &p : session.telemetry().scanTaskProcesses()) {
            if (p.role == ProcessRole::WineInfra) infraPids.insert(p.pid);
            else if (p.role == ProcessRole::Business && p.state != 'Z') bizPids.insert(p.pid);
        }
    }

    const int rebindMinW = std::max(100, session.result().plan.thresholds.minMainWidth);
    const int rebindMinH = std::max(80, session.result().plan.thresholds.minMainHeight);
    const WindowCandidateEval bestEval = selectBestWindowCandidate(
        wins, infraPids, bizPids, display, rebindMinW, rebindMinH, true, nullptr, nullptr, &session.mainWindow);
    if (bestEval.valid && bestEval.nonBlank && bestEval.meetsSize) {
        const quint64 oldId = session.mainWindow.windowId;
        session.mainWindow = bestEval.win;
        session.mainWindowReady = true;
        if (recorder) {
            recorder->recordEvent(
                QStringLiteral("lifecycle"), {}, {}, QStringLiteral("WINDOW_REBOUND"), {},
                QStringLiteral("Initial window 0x%1 closed; rebound to successor '%2' (0x%3, %4x%5)")
                    .arg(oldId, 0, 16)
                    .arg(bestEval.win.title)
                    .arg(bestEval.win.windowId, 0, 16)
                    .arg(bestEval.win.geometry.width())
                    .arg(bestEval.win.geometry.height()));
        }
        return true;
    }
    return false;
}

void GuiLifecycle::registerActions(StepExecutor &executor) {
    executor.registerHandler(QStringLiteral("prepare_sandbox"), &GuiLifecycle::prepareSandbox);
    executor.registerHandler(QStringLiteral("verify_original_entry"), &GuiLifecycle::verifyOriginalEntry);
    executor.registerHandler(QStringLiteral("assert_runtime_ready"), &GuiLifecycle::assertRuntimeReady);
    executor.registerHandler(QStringLiteral("launch_original_entry"), &GuiLifecycle::launchOriginalEntry);
    executor.registerHandler(QStringLiteral("wait_business_ready"), &LifecycleStrategy::waitBusinessReady);
    executor.registerHandler(QStringLiteral("assert_window_ready"), &LifecycleStrategy::assertBusinessReady);
    executor.registerHandler(QStringLiteral("request_graceful_exit"), &LifecycleStrategy::requestGracefulExit);
    executor.registerHandler(QStringLiteral("assert_clean_exit_and_zero_zombies"), &GuiLifecycle::assertCleanExitAndZeroZombies);
}

StepResult GuiLifecycle::prepareSandbox(const StepSpec &step,
                                        StepExecutionContext &,
                                        RunSession &session,
                                        RunRecorder &recorder) {
    StepResult sr;
    sr.stepId = step.id;
    sr.action = step.action;
    sr.expected = QStringLiteral("L1 isolated sandbox prepared");
    QElapsedTimer t;
    t.start();

    if (session.isCancelled()) {
        session.result().runStatus = RunStatus::Cancelled;
        sr.outcome = StepOutcome::Cancelled;
        sr.reasonCode = QStringLiteral("CANCELLED");
        sr.observed = QStringLiteral("Cancelled before sandbox preparation");
        return sr;
    }

    if (!session.preparedRootfsDir.isEmpty()) {
        session.sandbox().setPreparedRootfsDir(session.preparedRootfsDir);
    }
    session.sandbox().setUseInstalledAppRoot(session.options().useInstalledAppRoot);

    QString prepRc, prepErr;
    if (!session.sandbox().prepare(session.result().manifest, session.selectedEntry, &prepRc, &prepErr)) {
        session.result().verificationScope.insert(QStringLiteral("unpack"), QStringLiteral("fail"));
        session.result().runStatus = RunStatus::Blocked;
        recorder.recordWarning(prepErr);
        sr.durationMs = t.elapsed();
        sr.outcome = StepOutcome::Blocked;
        sr.reasonCode = prepRc.isEmpty() ? QStringLiteral("SANDBOX_PREPARE_FAILED") : prepRc;
        sr.observed = prepErr;
        return sr;
    }

    session.sandboxPrepared = true;
    session.result().verificationScope.insert(QStringLiteral("unpack"), QStringLiteral("pass"));
    session.refreshAvailableCapabilities();
    sr.durationMs = t.elapsed();
    sr.outcome = StepOutcome::Pass;
    sr.observed = session.sandbox().paths().sandboxRoot;
    return sr;
}

StepResult GuiLifecycle::verifyOriginalEntry(const StepSpec &step,
                                             StepExecutionContext &,
                                             RunSession &session,
                                             RunRecorder &recorder) {
    StepResult sr;
    sr.stepId = step.id;
    sr.action = step.action;
    sr.expected = QStringLiteral("Valid original entry and isolated display driver started");
    QElapsedTimer t;
    t.start();

    if (session.isCancelled()) {
        session.result().runStatus = RunStatus::Cancelled;
        sr.outcome = StepOutcome::Cancelled;
        sr.reasonCode = QStringLiteral("CANCELLED");
        sr.observed = QStringLiteral("Cancelled before display startup");
        return sr;
    }

    if (!session.hasSelectedEntry || !session.selectedEntry.valid) {
        sr.durationMs = t.elapsed();
        sr.outcome = StepOutcome::Blocked;
        sr.reasonCode = QStringLiteral("INVALID_ENTRY");
        sr.observed = QStringLiteral("Selected entry is missing or invalid");
        return sr;
    }

    const bool needsDisplay = LifecycleStrategy::requiresDisplayDriver(session.result().plan.lifecycle);
    if (needsDisplay && !session.displayStarted) {
        QString dispErr;
        if (!session.createDisplayDriver(&dispErr)) {
            session.result().runStatus = RunStatus::Blocked;
            recorder.recordWarning(dispErr);
            sr.durationMs = t.elapsed();
            sr.outcome = StepOutcome::Blocked;
            sr.reasonCode = QStringLiteral("DISPLAY_UNAVAILABLE");
            sr.observed = dispErr;
            return sr;
        }
    }

    sr.durationMs = t.elapsed();
    sr.outcome = StepOutcome::Pass;
    if (needsDisplay && session.display()) {
        sr.observed = QStringLiteral("Entry '%1' verified; display %2 (%3) started")
                          .arg(session.selectedEntry.entryId,
                               session.display()->displayName(),
                               session.display()->driverName());
    } else {
        sr.observed = QStringLiteral("Entry '%1' verified (headless %2 lifecycle, display not required)")
                          .arg(session.selectedEntry.entryId, toString(session.result().plan.lifecycle));
    }
    return sr;
}

StepResult GuiLifecycle::assertRuntimeReady(const StepSpec &step,
                                            StepExecutionContext &,
                                            RunSession &session,
                                            RunRecorder &) {
    StepResult sr;
    sr.stepId = step.id;
    sr.action = step.action;
    sr.isAssertion = true;
    const bool needsDisplay = LifecycleStrategy::requiresDisplayDriver(session.result().plan.lifecycle);
    sr.expected = needsDisplay
        ? QStringLiteral("L1 sandbox prepared and isolated display running")
        : QStringLiteral("L1 sandbox prepared for headless %1 lifecycle").arg(toString(session.result().plan.lifecycle));
    QElapsedTimer t;
    t.start();

    if (!session.sandboxPrepared
        || (needsDisplay && (!session.displayStarted || !session.display() || !session.display()->isRunning()))) {
        sr.durationMs = t.elapsed();
        sr.outcome = StepOutcome::Blocked;
        sr.reasonCode = QStringLiteral("RUNTIME_NOT_READY");
        sr.observed = QStringLiteral("Sandbox or display driver is not active");
        return sr;
    }

    session.satisfiedPreconditions.insert(QStringLiteral("SANDBOX_READY"));
    sr.durationMs = t.elapsed();
    sr.assertionExecuted = true;
    sr.outcome = StepOutcome::Pass;
    sr.observed = (needsDisplay && session.display())
        ? QStringLiteral("Sandbox & display %1 ready").arg(session.display()->displayName())
        : QStringLiteral("Sandbox ready (%1 headless lifecycle)").arg(toString(session.result().plan.lifecycle));
    return sr;
}

StepResult GuiLifecycle::launchOriginalEntry(const StepSpec &step,
                                             StepExecutionContext &,
                                             RunSession &session,
                                             RunRecorder &recorder) {
    const int attempt = step.params.value(QLatin1String("attempt")).toInt(1);
    StepResult sr;
    sr.stepId = step.id;
    sr.action = step.action;
    sr.expected = QStringLiteral("Build isolated launch command and start original entry process (attempt=%1)").arg(attempt);
    sr.extra = QJsonObject{{"attempt", attempt}};
    QElapsedTimer t;
    t.start();

    if (session.isCancelled()) {
        session.result().runStatus = RunStatus::Cancelled;
        sr.outcome = StepOutcome::Cancelled;
        sr.reasonCode = QStringLiteral("CANCELLED");
        sr.observed = QStringLiteral("Cancelled before launching application (attempt=%1)").arg(attempt);
        return sr;
    }

    const bool needsDisplay = LifecycleStrategy::requiresDisplayDriver(session.result().plan.lifecycle);
    if (needsDisplay && !session.display()) {
        sr.durationMs = t.elapsed();
        sr.outcome = StepOutcome::Blocked;
        sr.reasonCode = QStringLiteral("DISPLAY_UNAVAILABLE");
        sr.observed = QStringLiteral("Display driver unavailable before launch (attempt=%1)").arg(attempt);
        return sr;
    }

    // Reset per-attempt window/readiness state cleanly
    session.currentLaunchAttempt = attempt;
    session.mainWindow = WindowInfo{};
    session.mainWindowReady = false;
    session.trayOrServiceResidentReady = false;
    session.cliFinished = false;
    session.cliExitCode = -1;
    session.wrapperExitedEarly = false;
    session.sawAnyMappedWindow = false;
    session.sawSplashWindow = false;
    session.sawOnlyBlankWindow = false;
    session.loginGateDetected = false;
    session.loginDialogTitle.clear();
    session.launchAttemptTimer.start();

    const QString dispName = (session.display() && session.displayStarted) ? session.display()->displayName() : QString();
    const QString xauthPath = (session.display() && session.displayStarted) ? session.display()->xauthFile() : QString();

    if (attempt <= 1 || !session.hasLaunchCmd) {
        QString cmdErr;
        if (!session.sandbox().buildLaunchCommand(session.result().manifest,
                                                  session.selectedEntry,
                                                  session.options().fileArgs,
                                                  dispName,
                                                  xauthPath,
                                                  &session.launchCmd,
                                                  &cmdErr)) {
            session.result().runStatus = RunStatus::Blocked;
            recorder.recordWarning(cmdErr);
            sr.durationMs = t.elapsed();
            sr.outcome = StepOutcome::Blocked;
            sr.reasonCode = QStringLiteral("LAUNCH_COMMAND_BUILD_FAILED");
            sr.observed = cmdErr;
            return sr;
        }
        session.hasLaunchCmd = true;
    }

    QProcess &proc = session.processForAttempt(attempt);
    proc.setProgram(session.launchCmd.program);
    proc.setArguments(session.launchCmd.arguments);
    proc.setWorkingDirectory(session.launchCmd.workingDirectory);
    proc.setProcessEnvironment(session.launchCmd.environment);
    if (session.result().plan.lifecycle != LifecycleType::Cli) {
        proc.setStandardErrorFile(session.sandbox().paths().wineLogPath, QIODevice::Append);
        proc.setStandardOutputFile(session.sandbox().paths().logsDir + QStringLiteral("/app_stdout.log"), QIODevice::Append);
    }

    proc.start();
    if (!proc.waitForStarted(5000)) {
        sr.durationMs = t.elapsed();
        sr.outcome = StepOutcome::Fail;
        sr.reasonCode = QStringLiteral("LAUNCH_FAILED");
        sr.observed = QStringLiteral("Failed to spawn isolated launcher process (attempt=%1)").arg(attempt);
        return sr;
    }

    session.appLaunched = true;
    sr.durationMs = t.elapsed();
    sr.outcome = StepOutcome::Pass;
    sr.extra.insert(QStringLiteral("launcher_pid"), proc.processId());
    sr.observed = QStringLiteral("Launcher started (attempt=%1, pid=%2)").arg(attempt).arg(proc.processId());
    return sr;
}

StepResult GuiLifecycle::waitBusinessReady(const StepSpec &step,
                                           StepExecutionContext &ctx,
                                           RunSession &session,
                                           RunRecorder &recorder) {
    const int attempt = step.params.value(QLatin1String("attempt")).toInt(session.currentLaunchAttempt);
    StepResult sr;
    sr.stepId = step.id;
    sr.action = step.action;
    sr.extra = QJsonObject{{"attempt", attempt}};

    const bool excludeSplash = step.params.value(QLatin1String("exclude_splash")).toBool(true);
    const bool excludeBlank = step.params.value(QLatin1String("exclude_blank")).toBool(true);
    const int stepTimeoutMs = step.params.value(QLatin1String("timeout_ms")).toInt(session.result().plan.thresholds.readyTimeoutMs);
    const int timeoutMs = session.resolvedReadyTimeoutMs(stepTimeoutMs);
    const QString timeoutSource = (session.options().readyTimeoutMsOverride > 0)
        ? QStringLiteral("override")
        : ((session.result().plan.thresholds.readyTimeoutMs > stepTimeoutMs
            || session.result().hostEnv.translator != QLatin1String("none"))
               ? QStringLiteral("profile")
               : QStringLiteral("step_default"));
    if (attempt == 1) {
        session.result().telemetry.effectiveReadyTimeoutMs = timeoutMs;
        session.result().telemetry.readyTimeoutSource = timeoutSource;
    }
    sr.extra.insert(QStringLiteral("effective_ready_timeout_ms"), timeoutMs);
    sr.extra.insert(QStringLiteral("ready_timeout_source"), timeoutSource);

    sr.expected = QStringLiteral("Candidate window mapped%1%2 within %3 ms (attempt=%4)")
                      .arg(excludeSplash ? QStringLiteral(" (excluding splash)") : QString(),
                           excludeBlank ? QStringLiteral(" and non-blank") : QString())
                      .arg(timeoutMs)
                      .arg(attempt);

    QElapsedTimer stepTimer;
    stepTimer.start();
    qint64 deadlineMs = session.elapsedMs() + timeoutMs;

    const QString seededMarker = session.sandbox().resolveTaskPrefixPath(session.selectedEntry)
                                 + QStringLiteral("/.exeharbor-seeded");
    const bool expectTemplateSeeding = (attempt == 1)
                                       && (session.selectedEntry.layoutType == QLatin1String("exeharbor"))
                                       && !session.selectedEntry.templatePath.isEmpty()
                                       && (session.options().readyTimeoutMsOverride <= 0)
                                       && !QFileInfo::exists(seededMarker)
                                       && QFileInfo(session.sandbox().paths().rootfsDir + session.selectedEntry.templatePath).isDir();
    constexpr qint64 kMaxTemplateSeedGraceMs = 180000;
    bool waitingForTemplateSeed = expectTemplateSeeding;
    bool sawBusinessProc = false;
    int safeModeDismissAttempts = 0;
    const int effMinW = std::max(1, session.result().plan.thresholds.minMainWidth);
    const int effMinH = std::max(1, session.result().plan.thresholds.minMainHeight);
    // Minimum sane business window size (matches baseline_l0 assert_window_ready 100x80 default):
    // when an app briefly maps a tiny startup helper window (e.g. Notepad++ 139x63 "Configurator")
    // before its real main window, grant a bounded grace window so we don't lock onto the tiny helper
    // while still failing honestly with WINDOW_SIZE_BELOW_THRESHOLD if no larger window ever appears!
    const int saneBusinessMinW = std::max(100, effMinW);
    const int saneBusinessMinH = std::max(80, effMinH);
    const qint64 smallWinGraceMs = std::min<qint64>(15000, std::max<qint64>(600, timeoutMs / 3));
    QElapsedTimer smallWinTimer;
    bool waitingPastSmallHelper = false;
    QString failReason;
    QString failDetail;
    WindowInfo lastCandidate;

    while (true) {
        if (session.isCancelled()) {
            session.result().runStatus = RunStatus::Cancelled;
            sr.durationMs = stepTimer.elapsed();
            sr.outcome = StepOutcome::Cancelled;
            sr.reasonCode = QStringLiteral("CANCELLED");
            sr.observed = QStringLiteral("Run cancelled while waiting for candidate window (attempt=%1)").arg(attempt);
            return sr;
        }

        if (!session.display()) {
            sr.durationMs = stepTimer.elapsed();
            sr.outcome = StepOutcome::Blocked;
            sr.reasonCode = QStringLiteral("DISPLAY_UNAVAILABLE");
            sr.observed = QStringLiteral("Display driver unavailable during wait_business_ready (attempt=%1)").arg(attempt);
            return sr;
        }

        if (attempt == 1 && session.result().telemetry.templateSeedMs < 0 && QFileInfo::exists(seededMarker)) {
            session.result().telemetry.templateSeedMs = stepTimer.elapsed();
            if (waitingForTemplateSeed) {
                waitingForTemplateSeed = false;
                // Grant the full business-readiness budget AFTER first-run template copy completes
                deadlineMs = session.elapsedMs() + timeoutMs;
            }
        } else if (waitingForTemplateSeed && stepTimer.elapsed() < kMaxTemplateSeedGraceMs) {
            // While ExeHarbor wrapper is still copying a multi-GB template on ext4, do not starve Wine startup
            deadlineMs = session.elapsedMs() + timeoutMs;
        } else if (waitingForTemplateSeed) {
            waitingForTemplateSeed = false;
        }

        int bizAlive = 0;
        QSet<qint64> infraPids;
        QSet<qint64> bizPids;
        if (!session.options().disableProcessTelemetry) {
            const auto procs = session.telemetry().scanTaskProcesses();
            for (const auto &p : procs) {
                if (p.role == ProcessRole::WineInfra) {
                    infraPids.insert(p.pid);
                } else if (p.role == ProcessRole::Business && p.state != 'Z') {
                    bizAlive += 1;
                    bizPids.insert(p.pid);
                    sawBusinessProc = true;
                    if (!session.result().telemetry.observedBusinessProcesses.contains(p.comm)) {
                        session.result().telemetry.observedBusinessProcesses.append(p.comm);
                    }
                }
            }
        }

        QProcess &proc = session.processForAttempt(attempt);
        if (proc.state() == QProcess::NotRunning || proc.waitForFinished(1)) {
            session.wrapperExitedEarly = true;
        }

        const QList<WindowInfo> wins = session.display()->listWindows();

        // Detect and non-maskingly dismiss Office Safe Mode crash-recovery prompts (e.g. 329x96 "Microsoft Excel")
        // by selecting No ('N') so the full business workspace launches instead of binding a tiny dialog!
        if (safeModeDismissAttempts < 2 && session.result().plan.appProfile == QLatin1String("PROFILE_OFFICE")) {
            bool hasFullMainWin = false;
            WindowInfo recoveryDlg;
            for (const WindowInfo &w : wins) {
                if (w.geometry.width() >= std::max(420, effMinW) && w.geometry.height() >= std::max(260, effMinH)
                    && !isWineInfraWindow(w, infraPids) && !isSplashWindow(w)) {
                    hasFullMainWin = true;
                    break;
                }
                if (recoveryDlg.windowId == 0 && isOfficeRecoveryDialog(w)) {
                    recoveryDlg = w;
                }
            }
            if (!hasFullMainWin && recoveryDlg.windowId != 0) {
                ++safeModeDismissAttempts;
                const QImage dlgShot = recorder.captureRootEvidenceFrame(recoveryDlg.windowId);
                const QString ev = recorder.saveScreenshot(
                    QStringLiteral("base02_attempt%1_safemode_%2").arg(attempt).arg(safeModeDismissAttempts), dlgShot);
                if (!ev.isEmpty()) {
                    sr.evidencePaths.append(ev);
                    ctx.caseEvidence.append(ev);
                }
                recorder.recordEvent(
                    QStringLiteral("lifecycle"), ctx.caseId, step.id,
                    QStringLiteral("RECOVERY_SAFE_MODE_DIALOG"), QStringLiteral("RECOVERY_SAFE_MODE_DIALOG"),
                    QStringLiteral("Detected Office Safe Mode / recovery dialog '%1' (%2x%3); sending 'N' to launch normal mode")
                        .arg(recoveryDlg.title).arg(recoveryDlg.geometry.width()).arg(recoveryDlg.geometry.height()),
                    ev);
                (void)session.display()->activateWindow(recoveryDlg.windowId);
                QThread::msleep(100);
                (void)session.display()->sendKeyCombo({QStringLiteral("N")}, recoveryDlg.windowId, session.options().cancelFlag);
                QThread::msleep(350);
                continue;
            }
        }

        bool sawSplashThisTick = false;
        bool hadBlankOnlyThisTick = false;
        const WindowCandidateEval best = selectBestWindowCandidate(
            wins, infraPids, bizPids, session.display(),
            saneBusinessMinW, saneBusinessMinH, excludeSplash, &sawSplashThisTick, &hadBlankOnlyThisTick);

        if (sawSplashThisTick) {
            session.sawSplashWindow = true;
        }
        const bool meetsProfileMin = best.valid
            && best.win.geometry.width() >= effMinW
            && best.win.geometry.height() >= effMinH;
        const bool belowSaneBusiness = best.valid && !best.meetsSize;
        if (belowSaneBusiness && meetsProfileMin) {
            if (!waitingPastSmallHelper) {
                waitingPastSmallHelper = true;
                smallWinTimer.start();
            }
            if (smallWinTimer.elapsed() < smallWinGraceMs && session.remainingBudgetMs(deadlineMs) > 400) {
                lastCandidate = best.win;
                const qint64 rem = session.remainingBudgetMs(deadlineMs);
                QThread::msleep(static_cast<unsigned long>(std::min<qint64>(200, rem)));
                continue;
            }
        }
        if (best.valid && (best.meetsSize || meetsProfileMin)) {
            const qint64 mapElapsed = session.launchAttemptTimer.isValid()
                ? session.launchAttemptTimer.elapsed()
                : stepTimer.elapsed();
            if (!session.sawAnyMappedWindow) {
                session.sawAnyMappedWindow = true;
                if (attempt == 1 && session.result().telemetry.firstWindowMapMs < 0) {
                    session.result().telemetry.firstWindowMapMs = mapElapsed;
                }
            }

            if (!excludeBlank || best.nonBlank) {
                session.mainWindow = best.win;
                session.mainWindowReady = true;
                if (isLoginDialogWindow(best.win)) {
                    session.loginGateDetected = true;
                    session.loginDialogTitle = best.win.title;
                }
                const QString shotTag = (attempt >= 2)
                    ? QStringLiteral("base02_attempt%1_candidate").arg(attempt)
                    : QStringLiteral("base02_candidate_%1").arg(step.id);
                const QImage rootCand = recorder.captureRootEvidenceFrame(best.win.windowId);
                const QString shot = recorder.saveScreenshot(shotTag, !rootCand.isNull() ? rootCand : best.frame);
                if (!shot.isEmpty()) {
                    sr.evidencePaths.append(shot);
                    ctx.caseEvidence.append(shot);
                }
                recorder.emitFrame(best.frame, HudEvent{ctx.caseId, best.win.title, best.win.geometry, false});
                sr.durationMs = stepTimer.elapsed();
                sr.outcome = StepOutcome::Pass;
                sr.extra.insert(QStringLiteral("candidate_mapped_ms"), mapElapsed);
                sr.observed = QStringLiteral("Candidate window '%1' (%2x%3) mapped in %4 ms (attempt=%5)%6")
                                  .arg(best.win.title)
                                  .arg(best.win.geometry.width())
                                  .arg(best.win.geometry.height())
                                  .arg(mapElapsed)
                                  .arg(attempt)
                                  .arg(session.loginGateDetected ? QStringLiteral(" [login_dialog]") : QString());
                return sr;
            }
            lastCandidate = best.win;
            session.mainWindow = best.win;
        }

        if (hadBlankOnlyThisTick) {
            session.sawOnlyBlankWindow = true;
        }

        if (!session.options().disableProcessTelemetry
            && session.wrapperExitedEarly && bizAlive == 0 && wins.isEmpty() && stepTimer.elapsed() > 800) {
            if (session.sawSplashWindow || session.sawAnyMappedWindow) {
                failReason = QStringLiteral("SPLASH_EXITED_BEFORE_READY");
                failDetail = QStringLiteral("Window appeared transiently and process exited before business readiness (attempt=%1)").arg(attempt);
            } else if (sawBusinessProc || proc.exitCode() != 0) {
                failReason = QStringLiteral("PROCESS_EXITED_BEFORE_READY");
                failDetail = QStringLiteral("Application exited before mapping a ready window (attempt=%1, launcher exit=%2)")
                                 .arg(attempt)
                                 .arg(proc.exitCode());
            } else {
                failReason = QStringLiteral("PROCESS_EXITED_BEFORE_READY");
                failDetail = QStringLiteral("Launcher exited before any window mapped (attempt=%1, exit=%2)")
                                 .arg(attempt)
                                 .arg(proc.exitCode());
            }
            break;
        }

        const qint64 rem = session.remainingBudgetMs(deadlineMs);
        if (rem <= 0) break;
        QThread::msleep(static_cast<unsigned long>(std::min<qint64>(200, rem)));
    }

    const QImage shot = recorder.captureRootEvidenceFrame(lastCandidate.windowId);
    const QString failTag = (attempt >= 2)
        ? QStringLiteral("base02_attempt%1_not_ready").arg(attempt)
        : QStringLiteral("base02_not_ready");
    const QString ev = recorder.saveScreenshot(failTag, shot);
    if (!ev.isEmpty()) {
        sr.evidencePaths.append(ev);
        ctx.caseEvidence.append(ev);
    }

    if (failReason.isEmpty()) {
        if (session.sawOnlyBlankWindow) {
            failReason = QStringLiteral("BLANK_WINDOW_NOT_READY");
            failDetail = QStringLiteral("Window mapped but remained blank/solid-color until timeout (%1 ms, attempt=%2)").arg(timeoutMs).arg(attempt);
        } else if (session.sawSplashWindow || session.sawAnyMappedWindow) {
            // F10: Distinguish unstable/splash window timeout from total absence of windows
            failReason = QStringLiteral("READY_TIMEOUT_UNSTABLE_WINDOW");
            failDetail = QStringLiteral("Window/splash appeared but never satisfied ready conditions within %1 ms (attempt=%2)").arg(timeoutMs).arg(attempt);
        } else {
            failReason = QStringLiteral("READY_TIMEOUT_NO_WINDOW");
            failDetail = QStringLiteral("No application window ever mapped within %1 ms (attempt=%2)").arg(timeoutMs).arg(attempt);
        }
    } else if (failReason == QLatin1String("PROCESS_EXITED_BEFORE_READY")) {
        // Surface actionable Wine stderr diagnostics & F9 xattr detection directly in BASE-02 detail
        QFile wf(session.sandbox().paths().wineLogPath);
        if (wf.open(QIODevice::ReadOnly)) {
            if (wf.size() > 32768) wf.seek(wf.size() - 32768);
            const QString rawTail = QString::fromUtf8(wf.readAll());
            const QStringList lines = rawTail.split('\n');
            QStringList keyErrs;
            bool sawReparseXattrErr = false;
            for (const QString &raw : lines) {
                const QString l = raw.trimmed();
                if (l.contains(QLatin1String("resolve_reparse_point"), Qt::CaseInsensitive)
                    || l.contains(QLatin1String("user.WINEREPARSE"), Qt::CaseInsensitive)
                    || (l.contains(QLatin1String("AppVIsvSubsystems"), Qt::CaseInsensitive)
                        && (l.contains(QLatin1String("c0000135"), Qt::CaseInsensitive)
                            || l.contains(QLatin1String("not found"), Qt::CaseInsensitive)))) {
                    sawReparseXattrErr = true;
                }
                if (l.contains(QLatin1String("err:module:"))
                    || l.contains(QLatin1String("err:file:resolve_reparse_point"))
                    || l.contains(QLatin1String("status c0000135"))
                    || l.contains(QLatin1String("err:seh:"))) {
                    keyErrs.append(l);
                }
            }
            if (!keyErrs.isEmpty()) {
                const QString excerpt = PrivacyGuard::redactText(keyErrs.mid(std::max(0, keyErrs.size() - 3)).join(QStringLiteral(" | "))).left(360);
                failDetail += QStringLiteral(" [wine_err: %1]").arg(excerpt);
            }
            if (sawReparseXattrErr) {
                failReason = QStringLiteral("WINE_REPARSE_XATTR_MISSING");
                failDetail += QStringLiteral(" | 修复建议: 包内 NTFS reparse 点缺少 user.WINEREPARSE xattr；请确认缓存目录所在文件系统支持 user.* xattr 或使用 --use-installed-opt 运行已安装 /opt 目录。");
            }
        }
    }

    if (attempt == 1) {
        session.result().verificationScope.insert(QStringLiteral("original_entry"), QStringLiteral("fail"));
    }
    sr.durationMs = stepTimer.elapsed();
    sr.outcome = StepOutcome::Fail;
    sr.reasonCode = failReason;
    sr.observed = failDetail;
    return sr;
}

StepResult GuiLifecycle::assertWindowReady(const StepSpec &step,
                                           StepExecutionContext &ctx,
                                           RunSession &session,
                                           RunRecorder &recorder) {
    const int attempt = step.params.value(QLatin1String("attempt")).toInt(session.currentLaunchAttempt);
    StepResult sr;
    sr.stepId = step.id;
    sr.action = step.action;
    sr.isAssertion = true;

    // Strictly read min_width, min_height, timeout_ms from the frozen StepSpec (R1),
    // tightened by profile-declared min_main_width/min_main_height (e.g. 420x260 for Office)!
    const int minWidth = std::max(step.params.value(QLatin1String("min_width")).toInt(100),
                                  session.result().plan.thresholds.minMainWidth);
    const int minHeight = std::max(step.params.value(QLatin1String("min_height")).toInt(80),
                                   session.result().plan.thresholds.minMainHeight);
    const int rawTimeoutMs = step.params.value(QLatin1String("timeout_ms")).toInt(5000);
    // F3: Continuous stability window requirement (default 0 for fast legacy mocks, 3000ms for Office, overridable via CLI/GUI)
    const int stableWindowMs = session.resolvedStableWindowMs();
    const int timeoutMs = (stableWindowMs > 0)
        ? std::max(rawTimeoutMs, stableWindowMs + 10000)
        : rawTimeoutMs;

    sr.expected = QStringLiteral("Non-blank stable business window >=%1x%2 (stable=%3 ms) within %4 ms (attempt=%5)")
                      .arg(minWidth)
                      .arg(minHeight)
                      .arg(stableWindowMs)
                      .arg(timeoutMs)
                      .arg(attempt);

    QElapsedTimer stepTimer;
    stepTimer.start();
    const qint64 deadlineMs = session.elapsedMs() + timeoutMs;

    WindowInfo lastWin = session.mainWindow;
    bool lastNonBlank = false;
    quint64 stableCandidateId = 0;
    QSize stableCandidateSize;
    QElapsedTimer stableTimer;
    QElapsedTimer splashContentCheckTimer;
    bool lastSplashFrameDetected = false;

    while (true) {
        if (session.isCancelled()) {
            session.result().runStatus = RunStatus::Cancelled;
            sr.durationMs = stepTimer.elapsed();
            sr.outcome = StepOutcome::Cancelled;
            sr.reasonCode = QStringLiteral("CANCELLED");
            sr.observed = QStringLiteral("Run cancelled during assert_window_ready");
            return sr;
        }

        QSet<qint64> infraPids;
        QSet<qint64> bizPids;
        if (!session.options().disableProcessTelemetry) {
            const auto procs = session.telemetry().scanTaskProcesses();
            for (const auto &p : procs) {
                if (p.role == ProcessRole::WineInfra) infraPids.insert(p.pid);
                else if (p.role == ProcessRole::Business && p.state != 'Z') bizPids.insert(p.pid);
            }
        }

        if (!session.display()) {
            sr.durationMs = stepTimer.elapsed();
            sr.outcome = StepOutcome::Blocked;
            sr.reasonCode = QStringLiteral("DISPLAY_UNAVAILABLE");
            sr.observed = QStringLiteral("Display driver unavailable during assert_window_ready");
            return sr;
        }

        // Re-evaluate ALL candidate windows every tick (never stay locked on a splash or auxiliary small window — F3 / T5!)
        const QList<WindowInfo> wins = session.display()->listWindows();
        const WindowCandidateEval bestEval = selectBestWindowCandidate(
            wins, infraPids, bizPids, session.display(),
            minWidth, minHeight, true, nullptr, nullptr);

        if (bestEval.valid) {
            const WindowInfo &best = bestEval.win;
            const QImage &frame = bestEval.frame;
            lastWin = best;
            lastNonBlank = bestEval.nonBlank;

            if (bestEval.nonBlank && bestEval.meetsSize) {
                // Reject large shaped startup loading splashes (e.g. Adobe Photoshop CS6 848x716 "正在读取首选项...")
                // when stability checking is enabled so BASE-02 waits for the genuine main workspace window!
                if (stableWindowMs > 0) {
                    const bool shouldCheckSplashContent = !splashContentCheckTimer.isValid()
                        || splashContentCheckTimer.elapsed() >= 1200
                        || stableCandidateId != best.windowId;
                    if (shouldCheckSplashContent) {
                        splashContentCheckTimer.restart();
                        lastSplashFrameDetected = isLoadingSplashFrame(frame);
                    }
                    if (lastSplashFrameDetected) {
                        session.sawSplashWindow = true;
                        stableCandidateId = 0;
                        stableCandidateSize = QSize();
                        const qint64 rem = session.remainingBudgetMs(deadlineMs);
                        if (rem <= 0) break;
                        QThread::msleep(static_cast<unsigned long>(std::min<qint64>(200, rem)));
                        continue;
                    }
                }

                // F3: Continuous stability window check — if window handle changed (splash -> successor)
                // or geometry jumped substantially (>100px), reset stability timer and follow the successor!
                const bool sizeJumped = stableCandidateSize.isValid()
                    && (std::abs(best.geometry.width() - stableCandidateSize.width()) > 100
                        || std::abs(best.geometry.height() - stableCandidateSize.height()) > 100);
                if (stableCandidateId != best.windowId || sizeJumped) {
                    stableCandidateId = best.windowId;
                    stableCandidateSize = best.geometry.size();
                    stableTimer.restart();
                }

                if (stableWindowMs > 0 && stableTimer.elapsed() < stableWindowMs) {
                    const qint64 rem = session.remainingBudgetMs(deadlineMs);
                    if (rem <= 0) break;
                    QThread::msleep(static_cast<unsigned long>(std::min<qint64>(100, rem)));
                    continue;
                }

                session.mainWindow = best;
                session.mainWindowReady = true;
                if (isLoginDialogWindow(best)) {
                    session.loginGateDetected = true;
                    session.loginDialogTitle = best.title;
                } else {
                    session.loginGateDetected = false;
                    session.loginDialogTitle.clear();
                }

                // Mark runtime preconditions based on verified window state (R2 / F5)
                session.satisfiedPreconditions.insert(QStringLiteral("APP_BUSINESS_READY"));
                if (!session.loginGateDetected) {
                    session.satisfiedPreconditions.insert(QStringLiteral("STANDARD_FILE_MENU"));
                    session.satisfiedPreconditions.insert(QStringLiteral("OFFLINE_OR_LOGGED_IN"));
                } else {
                    session.satisfiedPreconditions.remove(QStringLiteral("STANDARD_FILE_MENU"));
                    session.satisfiedPreconditions.remove(QStringLiteral("OFFLINE_OR_LOGGED_IN"));
                    session.satisfiedPreconditions.remove(QStringLiteral("NEW_DOC_OPENED"));
                    session.satisfiedPreconditions.insert(QStringLiteral("PRELOGIN_VISIBLE"));
                }

                const qint64 readyElapsed = session.launchAttemptTimer.isValid()
                    ? session.launchAttemptTimer.elapsed()
                    : stepTimer.elapsed();
                if (attempt == 1) {
                    session.result().telemetry.firstReadyMs = readyElapsed;
                    session.result().verificationScope.insert(QStringLiteral("original_entry"), QStringLiteral("pass"));
                } else if (attempt == 2) {
                    session.result().telemetry.secondReadyMs = readyElapsed;
                }

                // Always save the actual frame AFTER stability window and list it first for BASE-02 (F3 / T1 / T5)
                const QString readyTag = (attempt >= 2)
                    ? QStringLiteral("base02_attempt%1_ready_%2").arg(attempt).arg(step.id)
                    : QStringLiteral("base02_ready_%1").arg(step.id);
                const QImage rootReady = recorder.captureRootEvidenceFrame(best.windowId);
                const QString shot = recorder.saveScreenshot(readyTag, !rootReady.isNull() ? rootReady : frame);
                if (!shot.isEmpty()) {
                    sr.evidencePaths.append(shot);
                    ctx.caseEvidence.prepend(shot);
                }
                recorder.emitFrame(frame, HudEvent{ctx.caseId, best.title, best.geometry, false});

                sr.durationMs = stepTimer.elapsed();
                sr.assertionExecuted = true;
                sr.outcome = StepOutcome::Pass;
                sr.observed = QStringLiteral("Window '%1' (%2x%3) satisfies >=%4x%5 (stable=%6 ms) in %7 ms (attempt=%8)%9")
                                  .arg(best.title)
                                  .arg(best.geometry.width())
                                  .arg(best.geometry.height())
                                  .arg(minWidth)
                                  .arg(minHeight)
                                  .arg(stableWindowMs > 0 ? stableTimer.elapsed() : 0)
                                  .arg(readyElapsed)
                                  .arg(attempt)
                                  .arg(session.loginGateDetected ? QStringLiteral(" [login_dialog]") : QString());
                sr.extra = QJsonObject{
                    {"attempt", attempt},
                    {"ready_ms", readyElapsed},
                    {"stable_window_ms", stableWindowMs},
                    {"planned_min_width", minWidth},
                    {"planned_min_height", minHeight},
                    {"observed_width", best.geometry.width()},
                    {"observed_height", best.geometry.height()},
                    {"login_dialog_detected", session.loginGateDetected},
                };
                return sr;
            }
            // Window dropped below threshold or became blank -> reset stability timer
            stableCandidateId = 0;
            stableCandidateSize = QSize();
        } else {
            // Candidate window disappeared (e.g. splash closed before successor mapped) -> reset stability timer
            stableCandidateId = 0;
            stableCandidateSize = QSize();
        }

        const qint64 rem = session.remainingBudgetMs(deadlineMs);
        if (rem <= 0) break;
        QThread::msleep(static_cast<unsigned long>(std::min<qint64>(100, rem)));
    }

    // Assertion failed: preserve screenshot evidence and exact planned vs observed size
    const QImage shot = recorder.captureRootEvidenceFrame(lastWin.windowId);
    const QString failTag = (attempt >= 2)
        ? QStringLiteral("base02_attempt%1_%2_failed").arg(attempt).arg(step.id)
        : QStringLiteral("base02_%1_failed").arg(step.id);
    const QString ev = recorder.saveScreenshot(failTag, shot);
    if (!ev.isEmpty()) {
        sr.evidencePaths.append(ev);
        ctx.caseEvidence.append(ev);
    }

    session.mainWindowReady = false;
    if (attempt == 1) {
        session.result().verificationScope.insert(QStringLiteral("original_entry"), QStringLiteral("fail"));
    }
    sr.durationMs = stepTimer.elapsed();
    sr.assertionExecuted = true;
    sr.outcome = StepOutcome::Fail;
    if (lastWin.windowId == 0) {
        sr.reasonCode = (session.sawSplashWindow || session.sawAnyMappedWindow)
            ? QStringLiteral("READY_TIMEOUT_UNSTABLE_WINDOW")
            : QStringLiteral("READY_TIMEOUT_NO_WINDOW");
        sr.observed = QStringLiteral("No stable business window met ready criteria within %1 ms (attempt=%2)").arg(timeoutMs).arg(attempt);
    } else if (!lastNonBlank) {
        sr.reasonCode = QStringLiteral("BLANK_WINDOW_NOT_READY");
        sr.observed = QStringLiteral("Window '%1' (%2x%3) remained blank after %4 ms (attempt=%5)")
                          .arg(lastWin.title)
                          .arg(lastWin.geometry.width())
                          .arg(lastWin.geometry.height())
                          .arg(stepTimer.elapsed())
                          .arg(attempt);
    } else {
        sr.reasonCode = QStringLiteral("WINDOW_SIZE_BELOW_THRESHOLD");
        sr.observed = QStringLiteral("Window '%1' stayed %2x%3 (< %4x%5) after %6 ms (attempt=%7)")
                          .arg(lastWin.title)
                          .arg(lastWin.geometry.width())
                          .arg(lastWin.geometry.height())
                          .arg(minWidth)
                          .arg(minHeight)
                          .arg(stepTimer.elapsed())
                          .arg(attempt);
    }
    sr.extra = QJsonObject{
        {"attempt", attempt},
        {"planned_min_width", minWidth},
        {"planned_min_height", minHeight},
        {"observed_width", lastWin.geometry.width()},
        {"observed_height", lastWin.geometry.height()},
    };
    return sr;
}

StepResult GuiLifecycle::requestGracefulExit(const StepSpec &step,
                                             StepExecutionContext &ctx,
                                             RunSession &session,
                                             RunRecorder &recorder) {
    const int attempt = step.params.value(QLatin1String("attempt")).toInt(session.currentLaunchAttempt);
    StepResult sr;
    sr.stepId = step.id;
    sr.action = step.action;
    sr.extra = QJsonObject{{"attempt", attempt}};
    const QString &exitAction = session.options().exitAction;
    sr.expected = QStringLiteral("Dispatch graceful close (%1) to target window (attempt=%2)").arg(exitAction).arg(attempt);

    QElapsedTimer t;
    t.start();

    if (session.isCancelled()) {
        session.result().runStatus = RunStatus::Cancelled;
        sr.outcome = StepOutcome::Cancelled;
        sr.reasonCode = QStringLiteral("CANCELLED");
        sr.observed = QStringLiteral("Cancelled before dispatching graceful exit");
        return sr;
    }

    IDisplayDriver *display = session.display();
    (void)ensureLiveMainWindow(session, &recorder);
    if (!display || session.mainWindow.windowId == 0) {
        sr.durationMs = t.elapsed();
        sr.outcome = StepOutcome::Blocked;
        sr.reasonCode = QStringLiteral("NO_TARGET_WINDOW");
        sr.observed = QStringLiteral("No active target window available to dispatch graceful exit");
        return sr;
    }

    // Dismiss any leftover non-crash modal dialog (e.g. file chooser / options dialog) blocking mainWindow
    // before dispatching graceful exit so WM_DELETE_WINDOW/Alt+F4 actually reaches the main window!
    for (int md = 0; md < 2 && !session.isCancelled(); ++md) {
        const quint64 actId = display->activeWindow();
        if (actId == 0 || actId == session.mainWindow.windowId) break;
        bool closedOne = false;
        for (const WindowInfo &w : display->listWindows()) {
            if (w.windowId == actId
                && !StateKeeper::isWineCrashDialogWindow(w)
                && isLikelyModalOrUtilityDialog(w, session.mainWindow)) {
                (void)display->sendKeyCombo({QStringLiteral("Escape")}, actId, session.options().cancelFlag);
                QThread::msleep(150);
                if (display->activeWindow() == actId) {
                    (void)display->closeWindow(actId);
                    QThread::msleep(180);
                }
                closedOne = true;
                break;
            }
        }
        if (!closedOne) break;
    }
    (void)ensureLiveMainWindow(session, &recorder);

    if (exitAction == QLatin1String("return_key")) {
        const KeyComboResult kr = display->sendKeyCombo(
            QStringList{QStringLiteral("Return")}, session.mainWindow.windowId, session.options().cancelFlag);
        sr.durationMs = t.elapsed();
        if (!kr.ok) {
            if (kr.reasonCode == QLatin1String("CANCELLED")) {
                session.result().runStatus = RunStatus::Cancelled;
                sr.outcome = StepOutcome::Cancelled;
                sr.reasonCode = QStringLiteral("CANCELLED");
                sr.observed = kr.detail;
            } else {
                sr.outcome = StepOutcome::Blocked;
                sr.reasonCode = kr.reasonCode;
                sr.observed = QStringLiteral("Failed to dispatch return_key graceful exit: %1").arg(kr.detail);
            }
            return sr;
        }
    } else {
        // Before activating mainWindow for graceful close, dismiss any lingering harmless modal dialog
        // opened by an earlier test case (e.g. "Excel 选项" / "保护工作表") that disables mainWindow in Win32.
        // Never dismiss Wine crash dialogs or save-changes prompts here.
        for (int mTry = 0; mTry < 2 && !session.isCancelled(); ++mTry) {
            const quint64 actId = display->activeWindow();
            if (actId == 0 || actId == session.mainWindow.windowId) break;
            WindowInfo actWin;
            bool foundAct = false;
            for (const WindowInfo &w : display->listWindows()) {
                if (w.windowId == actId) {
                    actWin = w;
                    foundAct = true;
                    break;
                }
            }
            if (!foundAct) break;
            if (StateKeeper::isWineCrashDialogWindow(actWin) || StateKeeper::isSaveChangesDialogWindow(actWin)) {
                break;
            }
            const DialogObservation dob = StateKeeper::inspectDialogNonMasking(
                actWin, QString(), QString(), session.lastExecutedAction, 1000, StateSignatures{});
            if (dob.reasonCode == QLatin1String("UNEXPECTED_APP_ERROR_DIALOG")
                || dob.reasonCode == QLatin1String("UNEXPECTED_ENV_DIALOG")) {
                break;
            }
            if (mTry == 0) {
                (void)display->sendKeyCombo({QStringLiteral("Escape")}, actId, session.options().cancelFlag);
                QThread::msleep(160);
            } else {
                (void)display->closeWindow(actId);
                QThread::msleep(200);
            }
        }
        if (!display->activateWindow(session.mainWindow.windowId)) {
            sr.durationMs = t.elapsed();
            sr.outcome = StepOutcome::Blocked;
            sr.reasonCode = QStringLiteral("WINDOW_ACTIVATE_FAILED");
            sr.observed = QStringLiteral("activateWindow(0x%1) returned false before closeWindow")
                              .arg(session.mainWindow.windowId, 0, 16);
            return sr;
        }
        if (session.isCancelled()) {
            session.result().runStatus = RunStatus::Cancelled;
            sr.durationMs = t.elapsed();
            sr.outcome = StepOutcome::Cancelled;
            sr.reasonCode = QStringLiteral("CANCELLED");
            sr.observed = QStringLiteral("Cancelled after activating window before closeWindow");
            return sr;
        }
        QThread::msleep(60);
        if (!display->closeWindow(session.mainWindow.windowId)) {
            sr.durationMs = t.elapsed();
            sr.outcome = StepOutcome::Blocked;
            sr.reasonCode = QStringLiteral("WINDOW_CLOSE_DISPATCH_FAILED");
            sr.observed = QStringLiteral("closeWindow(0x%1) returned false; exit request not dispatched")
                              .arg(session.mainWindow.windowId, 0, 16);
            return sr;
        }
        // For multi-window SDI apps (e.g. Excel with "工作簿1" + "工作簿2"), also send wm_close to sibling
        // top-level document windows of the same app so closing only one workbook doesn't cause exit timeout.
        for (const WindowInfo &w : display->listWindows()) {
            if (w.windowId == session.mainWindow.windowId || w.windowId == 0) continue;
            if (StateKeeper::isWineCrashDialogWindow(w) || StateKeeper::isSaveChangesDialogWindow(w)) continue;
            const bool sameClass = !session.mainWindow.wmClass.isEmpty()
                && w.wmClass.compare(session.mainWindow.wmClass, Qt::CaseInsensitive) == 0;
            const bool samePid = (session.mainWindow.pid > 0 && w.pid == session.mainWindow.pid);
            if ((sameClass || samePid) && w.geometry.width() >= 500 && w.geometry.height() >= 360) {
                QThread::msleep(80);
                (void)display->closeWindow(w.windowId);
            }
        }
    }

    // Check cancellation immediately after dispatch (R4: cancelDuringClose!)
    if (session.isCancelled()) {
        session.result().runStatus = RunStatus::Cancelled;
        sr.durationMs = t.elapsed();
        sr.outcome = StepOutcome::Cancelled;
        sr.reasonCode = QStringLiteral("CANCELLED");
        sr.observed = QStringLiteral("Run cancelled during graceful exit dispatch");
        return sr;
    }

    ctx.gracefulExitDispatched = true;
    sr.durationMs = t.elapsed();
    sr.outcome = StepOutcome::Pass;
    sr.observed = QStringLiteral("Dispatched exit action '%1' to window 0x%2")
                      .arg(exitAction)
                      .arg(session.mainWindow.windowId, 0, 16);
    return sr;
}

StepResult GuiLifecycle::assertCleanExitAndZeroZombies(const StepSpec &step,
                                                       StepExecutionContext &ctx,
                                                       RunSession &session,
                                                       RunRecorder &recorder) {
    const int attempt = step.params.value(QLatin1String("attempt")).toInt(session.currentLaunchAttempt);
    StepResult sr;
    sr.stepId = step.id;
    sr.action = step.action;
    sr.isAssertion = true;
    sr.extra = QJsonObject{{"attempt", attempt}};

    const int stepTimeoutMs = step.params.value(QLatin1String("timeout_ms")).toInt(session.result().plan.thresholds.gracefulExitTimeoutMs);
    const int exitTimeoutMs = session.resolvedExitTimeoutMs(stepTimeoutMs);
    sr.expected = QStringLiteral("Application exits cleanly within %1 ms with 0 residual business procs and 0 zombies (attempt=%2)")
                      .arg(exitTimeoutMs)
                      .arg(attempt);

    if (!ctx.gracefulExitDispatched) {
        sr.outcome = StepOutcome::Blocked;
        sr.reasonCode = QStringLiteral("EXIT_NOT_DISPATCHED");
        sr.observed = QStringLiteral("Graceful exit request was not successfully dispatched");
        return sr;
    }

    QElapsedTimer exitTimer;
    exitTimer.start();
    const qint64 deadlineMs = session.elapsedMs() + exitTimeoutMs;
    bool exitedCleanly = false;
    bool savePromptHandled = false;
    int savePromptAttempts = 0;
    qint64 exitElapsed = -1;

    while (true) {
        if (session.isCancelled()) {
            session.result().runStatus = RunStatus::Cancelled;
            sr.durationMs = exitTimer.elapsed();
            sr.outcome = StepOutcome::Cancelled;
            sr.reasonCode = QStringLiteral("CANCELLED");
            sr.observed = QStringLiteral("Cancelled while waiting for graceful exit (attempt=%1)").arg(attempt);
            return sr;
        }

        const auto procs = session.telemetry().scanTaskProcesses();
        int bizAlive = 0;
        for (const auto &p : procs) {
            if (p.role == ProcessRole::Business && p.state != 'Z') bizAlive += 1;
        }
        const QList<WindowInfo> curWins = session.display() ? session.display()->listWindows() : QList<WindowInfo>{};
        if (bizAlive == 0 && curWins.isEmpty()) {
            exitedCleanly = true;
            exitElapsed = exitTimer.elapsed();
            if (attempt == 1 || session.result().telemetry.gracefulExitMs < 0) {
                session.result().telemetry.gracefulExitMs = exitElapsed;
            }
            break;
        }

        // Item #4: Before failing GRACEFUL_EXIT_TIMEOUT, inspect mapped windows for a "是否保存更改" / "存储...更改" /
        // "Save changes" confirmation dialog caused by our earlier test edits! Screenshot + inspect dialog body text
        // via StateKeeper non-masking FIRST, then choose "Don't Save" / "否(N)" and record as EXPECTED_TEST_DIALOG.
        // Allow up to 8 prompts to cleanly drain multi-document apps (e.g. 5 unsaved Photoshop tabs on exit).
        if (session.display() && savePromptAttempts < 8 && exitTimer.elapsed() >= 900) {
            auto extractDialogBodyText = [&](const WindowInfo &dlg, QPoint *dontSaveBtnPtOut) -> QString {
                if (dontSaveBtnPtOut) *dontSaveBtnPtOut = QPoint();
                QStringList parts;
                const QImage dlgImg = session.display()->captureWindow(dlg.windowId);
                if (dlgImg.isNull() || dlgImg.width() < 120 || dlgImg.height() < 60) {
                    return {};
                }
                const QString tessBin = QStandardPaths::findExecutable(QStringLiteral("tesseract"));
                if (tessBin.isEmpty()) return {};
                const QImage scaled = dlgImg.scaled(dlgImg.width() * 2, dlgImg.height() * 2,
                                                    Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
                const QImage prep = ControlTreeSnapshot::preprocessImageForOcr(scaled);
                QByteArray pngBytes;
                QBuffer buf(&pngBytes);
                buf.open(QIODevice::WriteOnly);
                if (!prep.save(&buf, "PNG") || pngBytes.isEmpty()) return {};

                static QString cachedDlgLangs;
                static bool dlgLangChecked = false;
                if (!dlgLangChecked) {
                    dlgLangChecked = true;
                    cachedDlgLangs = QStringLiteral("eng");
                    QProcess lp;
                    lp.start(tessBin, {QStringLiteral("--list-langs")});
                    if (lp.waitForStarted(1500) && lp.waitForFinished(2500)) {
                        const QString out = QString::fromUtf8(lp.readAllStandardOutput() + lp.readAllStandardError());
                        if (out.contains(QLatin1String("chi_sim"), Qt::CaseInsensitive)) {
                            cachedDlgLangs = QStringLiteral("chi_sim+eng");
                        }
                    }
                }
                // Use --psm 6 (uniform block of text) which reads compact MessageBox sentences far more accurately than --psm 11
                QProcess tp;
                tp.start(tessBin, {QStringLiteral("stdin"), QStringLiteral("stdout"),
                                   QStringLiteral("-l"), cachedDlgLangs,
                                   QStringLiteral("--psm"), QStringLiteral("6"),
                                   QStringLiteral("tsv")});
                if (!tp.waitForStarted(1500)) return {};
                tp.write(pngBytes);
                tp.closeWriteChannel();
                if (!tp.waitForFinished(3000) || tp.exitCode() != 0) {
                    tp.kill();
                    tp.waitForFinished(400);
                    return {};
                }
                const QByteArray tsv = tp.readAllStandardOutput();
                const QList<ControlNode> nodes = ControlTreeSnapshot::parseTesseractTsv(
                    tsv, QPoint(0, 0), prep.size(), QStringLiteral("0x%1").arg(dlg.windowId, 0, 16), 2.0, 0);
                for (const ControlNode &n : nodes) {
                    if (!n.name.isEmpty()) parts.append(n.name);
                    if (dontSaveBtnPtOut && dontSaveBtnPtOut->isNull()) {
                        const QString nm = ControlTreeSnapshot::stripMenuMnemonic(n.name).trimmed();
                        if (nm == QStringLiteral("否") || nm == QStringLiteral("不保存")
                            || nm == QStringLiteral("不存储")
                            || nm.compare(QLatin1String("No"), Qt::CaseInsensitive) == 0
                            || nm.compare(QLatin1String("Don't Save"), Qt::CaseInsensitive) == 0) {
                            const int gx = dlg.geometry.left() + n.rect.center().x() / 2;
                            const int gy = dlg.geometry.top() + n.rect.center().y() / 2;
                            if (dlg.geometry.contains(gx, gy)) {
                                *dontSaveBtnPtOut = QPoint(gx, gy);
                            }
                        }
                    }
                }
                for (const QByteArray &rawLn : tsv.split('\n')) {
                    const QList<QByteArray> cols = rawLn.trimmed().split('\t');
                    if (cols.size() >= 12 && cols[0].toInt() == 5) {
                        const QString wtxt = QString::fromUtf8(cols[11]).trimmed();
                        if (!wtxt.isEmpty()) parts.append(wtxt);
                    }
                }
                return parts.join(QString());
            };

            WindowInfo saveDlg;
            QString saveDlgVisibleText;
            QPoint saveDlgDontSavePt;
            bool foundSaveDlg = false;
            for (const WindowInfo &w : curWins) {
                if (StateKeeper::isWineCrashDialogWindow(w)) {
                    // Never mask a crash dialog during exit!
                    foundSaveDlg = false;
                    break;
                }
                if (StateKeeper::isSaveChangesDialogWindow(w)) {
                    saveDlg = w;
                    saveDlgVisibleText = w.title;
                    foundSaveDlg = true;
                    break;
                }
                // Secondary smaller modal dialog spawned after graceful exit request on ANY desktop app
                if (w.windowId != session.mainWindow.windowId
                    && w.geometry.isValid() && w.geometry.width() >= 180 && w.geometry.width() <= 760
                    && w.geometry.height() >= 80 && w.geometry.height() <= 440) {
                    const QString tLow = w.title.toLower();
                    if (tLow.contains(QLatin1String("excel")) || tLow.contains(QLatin1String("word"))
                        || tLow.contains(QLatin1String("powerpoint")) || tLow.contains(QLatin1String("wps"))
                        || tLow.contains(QLatin1String("save")) || w.title.contains(QStringLiteral("保存"))
                        || w.title.contains(QStringLiteral("存储"))) {
                        saveDlg = w;
                        saveDlgVisibleText = w.title;
                        foundSaveDlg = true;
                        break;
                    }
                    // Universal OCR body inspection for dialogs whose title is just the app name
                    // (e.g. "Adobe Photoshop CS6 Extended" asking "要在退出之前存储对...的更改吗？")
                    QPoint btnPt;
                    const QString bodyText = extractDialogBodyText(w, &btnPt);
                    if (!bodyText.isEmpty() && StateKeeper::isSaveChangesDialogWindow(w, bodyText)) {
                        saveDlg = w;
                        saveDlgVisibleText = bodyText;
                        saveDlgDontSavePt = btnPt;
                        foundSaveDlg = true;
                        break;
                    }
                }
            }
            if (foundSaveDlg) {
                ++savePromptAttempts;
                const QImage dlgRoot = recorder.captureRootEvidenceFrame(saveDlg.windowId);
                const QString dlgEv = recorder.saveScreenshot(
                    QStringLiteral("base06_save_prompt_%1").arg(savePromptAttempts), dlgRoot);
                if (!dlgEv.isEmpty()) {
                    sr.evidencePaths.append(dlgEv);
                    ctx.caseEvidence.append(dlgEv);
                }
                const DialogObservation dObs = StateKeeper::inspectDialogNonMasking(
                    saveDlg, saveDlgVisibleText, dlgEv,
                    QStringLiteral("request_graceful_exit"), exitTimer.elapsed(), StateSignatures{});
                if (dObs.safeToAutoDismiss || StateKeeper::isSaveChangesDialogWindow(saveDlg, saveDlgVisibleText)) {
                    recorder.recordEvent(
                        QStringLiteral("lifecycle"), ctx.caseId, step.id,
                        QStringLiteral("EXPECTED_TEST_DIALOG"), QStringLiteral("EXPECTED_TEST_DIALOG"),
                        QStringLiteral("Detected save-changes prompt '%1' (%2) on exit; StateKeeper selecting Don't Save (test-action-induced)")
                            .arg(saveDlg.title, saveDlg.wmClass),
                        dlgEv);
                    (void)session.display()->activateWindow(saveDlg.windowId);
                    QThread::msleep(120);
                    if (!saveDlgDontSavePt.isNull()) {
                        (void)session.display()->sendClick(saveDlgDontSavePt.x(), saveDlgDontSavePt.y(), 1);
                    } else if ((savePromptAttempts % 3) == 1) {
                        (void)session.display()->sendKeyCombo(
                            {QStringLiteral("Alt"), QStringLiteral("N")}, saveDlg.windowId, session.options().cancelFlag);
                    } else if ((savePromptAttempts % 3) == 2) {
                        (void)session.display()->sendKeyCombo(
                            {QStringLiteral("N")}, saveDlg.windowId, session.options().cancelFlag);
                    } else {
                        (void)session.display()->sendKeyCombo(
                            {QStringLiteral("Right")}, saveDlg.windowId, session.options().cancelFlag);
                        QThread::msleep(100);
                        (void)session.display()->sendKeyCombo(
                            {QStringLiteral("Return")}, saveDlg.windowId, session.options().cancelFlag);
                    }
                    savePromptHandled = true;
                    QThread::msleep(400);
                    continue;
                }
            }
        }

        const qint64 rem = session.remainingBudgetMs(deadlineMs);
        if (rem <= 0) break;
        QThread::msleep(static_cast<unsigned long>(std::min<qint64>(150, rem)));
    }

    if (session.isCancelled()) {
        session.result().runStatus = RunStatus::Cancelled;
        sr.durationMs = exitTimer.elapsed();
        sr.outcome = StepOutcome::Cancelled;
        sr.reasonCode = QStringLiteral("CANCELLED");
        sr.observed = QStringLiteral("Cancelled at end of graceful exit observation (attempt=%1)").arg(attempt);
        return sr;
    }

    // Snapshot residual & zombie counts BEFORE framework forced cleanup (A05)
    const auto postExitProcs = session.telemetry().scanTaskProcesses();
    int residualBiz = 0;
    int zombies = 0;
    int wineserverCount = 0;
    for (const auto &p : postExitProcs) {
        if (p.state == 'Z') zombies += 1;
        else if (p.role == ProcessRole::Business) residualBiz += 1;
        else if (p.comm == QLatin1String("wineserver")) wineserverCount += 1;
    }
    if (attempt == 1) {
        session.result().telemetry.residualBusinessProcsBeforeCleanup = residualBiz;
        session.result().telemetry.zombieProcsBeforeCleanup = zombies;
    } else {
        session.result().telemetry.residualBusinessProcsBeforeCleanup =
            std::max(session.result().telemetry.residualBusinessProcsBeforeCleanup, residualBiz);
        session.result().telemetry.zombieProcsBeforeCleanup =
            std::max(session.result().telemetry.zombieProcsBeforeCleanup, zombies);
    }
    session.result().telemetry.wineserverExitNote = (wineserverCount > 0)
        ? QStringLiteral("wineserver linger active (%1 proc) before cleanup").arg(wineserverCount)
        : QStringLiteral("wineserver exited");

    sr.extra.insert(QStringLiteral("residual_business_procs"), residualBiz);
    sr.extra.insert(QStringLiteral("zombie_procs"), zombies);
    sr.extra.insert(QStringLiteral("save_prompt_handled"), savePromptHandled);
    sr.assertionExecuted = true;
    if (exitedCleanly && residualBiz == 0 && zombies == 0) {
        sr.durationMs = exitElapsed;
        sr.extra.insert(QStringLiteral("graceful_exit_ms"), exitElapsed);
        sr.outcome = StepOutcome::Pass;
        sr.observed = QStringLiteral("Exited cleanly in %1 ms with 0 residual business procs and 0 zombies (attempt=%2%3)")
                          .arg(exitElapsed)
                          .arg(attempt)
                          .arg(savePromptHandled ? QStringLiteral(", save_prompt=dismissed_dont_save") : QString());
        return sr;
    }

    const QImage lastImg = session.display() ? session.display()->captureScreen() : QImage();
    const QString timeoutTag = (attempt >= 2)
        ? QStringLiteral("base06_attempt%1_exit_timeout").arg(attempt)
        : QStringLiteral("base06_exit_timeout");
    const QString ev = recorder.saveScreenshot(timeoutTag, lastImg);
    if (!ev.isEmpty()) {
        sr.evidencePaths.append(ev);
        ctx.caseEvidence.append(ev);
    }
    sr.durationMs = exitTimer.elapsed();
    sr.outcome = StepOutcome::Fail;
    sr.reasonCode = QStringLiteral("GRACEFUL_EXIT_TIMEOUT");
    sr.observed = QStringLiteral("Graceful exit failed after %1 ms (attempt=%2, residual_business=%3, zombies=%4)")
                      .arg(exitTimer.elapsed())
                      .arg(attempt)
                      .arg(residualBiz)
                      .arg(zombies);
    return sr;
}

bool GuiLifecycle::appendSecondLaunchCase(TestPlan *plan) {
    if (!plan || plan->lifecycle != LifecycleType::Gui) return false;
    const TestCaseSpec *base02 = nullptr;
    const TestCaseSpec *base05 = nullptr;
    const TestCaseSpec *base06 = nullptr;
    for (const TestCaseSpec &c : plan->cases) {
        if (c.caseId == QLatin1String("BASE-02-REUSE")) return false;
        if (c.caseId == QLatin1String("BASE-02")) base02 = &c;
        else if (c.caseId == QLatin1String("BASE-05")) base05 = &c;
        else if (c.caseId == QLatin1String("BASE-06")) base06 = &c;
    }
    if (!base02 || !base06) return false;

    TestCaseSpec reuse;
    reuse.caseId = QStringLiteral("BASE-02-REUSE");
    reuse.name = QStringLiteral("复用同任务 Prefix 二次启动、就绪、响应与优雅退出验证");
    reuse.category = CategoryId::Lifecycle;
    reuse.severity = Severity::P0;
    reuse.required = true;
    reuse.intensity = Intensity::Low;
    reuse.source = CaseSource::Fixed;
    reuse.dependsOn = QStringList{QStringLiteral("BASE-06")};
    reuse.platforms = base02->platforms;
    reuse.requiresCaps = QStringList{
        QStringLiteral("display_capture"),
        QStringLiteral("window_match"),
        QStringLiteral("window_control"),
        QStringLiteral("process_monitor"),
    };
    reuse.preconditions = QStringList{QStringLiteral("SANDBOX_READY")};

    int nextIdx = 1;
    auto cloneWithAttempt2 = [&](const StepSpec &src) {
        StepSpec dst = src;
        dst.id = QStringLiteral("s%1").arg(nextIdx++);
        dst.params.insert(QStringLiteral("attempt"), 2);
        return dst;
    };

    for (const StepSpec &s : base02->steps) {
        reuse.steps.append(cloneWithAttempt2(s));
    }

    bool addedResponsive = false;
    if (base05) {
        for (const StepSpec &s : base05->steps) {
            if (s.action == QLatin1String("assert_window_responsive")) {
                reuse.steps.append(cloneWithAttempt2(s));
                addedResponsive = true;
                break;
            }
        }
    }
    if (!addedResponsive) {
        StepSpec resp;
        resp.id = QStringLiteral("s%1").arg(nextIdx++);
        resp.action = QStringLiteral("assert_window_responsive");
        resp.params = QJsonObject{
            {"attempt", 2},
            {"timeout_ms", plan->thresholds.anrTimeoutMs},
        };
        reuse.steps.append(resp);
    }

    for (const StepSpec &s : base06->steps) {
        reuse.steps.append(cloneWithAttempt2(s));
    }

    plan->cases.append(reuse);
    return true;
}

} // namespace wv
