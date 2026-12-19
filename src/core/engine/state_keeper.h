#pragma once

#include "display/display_driver.h"
#include "model/types.h"
#include "monitor/telemetry_monitor.h"

#include <QJsonObject>
#include <QList>
#include <QRect>
#include <QSize>
#include <QString>
#include <QStringList>

#include <atomic>

namespace wv {

enum class AppState {
    Unknown,
    Exited,
    Splash,
    LoginGate,
    StartScreen,
    Backstage,
    ModalDialog,
    Document
};

QString toString(AppState s);
bool parseAppState(const QString &s, AppState *out);

struct StateSignatures {
    QString splashTitleRegex = QStringLiteral(R"(^(正在打开|正在启动|加载中|Starting|Opening|Loading))");
    QString startScreenTitleRegex = QStringLiteral(R"(^(Excel|Word|PowerPoint|WPS Office)$)");
    QString documentTitleRegex = QStringLiteral(R"((工作簿|文档|演示文稿|Book\d+|Document\d+|Presentation\d+|\.docx?|\.xlsx?|\.pptx?))");
    QStringList startScreenMarkers = {
        QStringLiteral("空白工作簿"), QStringLiteral("空白文档"), QStringLiteral("空白演示文稿"),
        QStringLiteral("Blank workbook"), QStringLiteral("Blank document"), QStringLiteral("Blank presentation")
    };
    QStringList backstageMarkers = {
        QStringLiteral("另存为"), QStringLiteral("其他位置"), QStringLiteral("Share options"),
        QStringLiteral("Save As"), QStringLiteral("Info"), QStringLiteral("Account")
    };
    QString expectedDialogTitleRegex = QStringLiteral(R"((保存更改|另存为|打开|打印|Save As|Save changes|Open|Print))");
    QString unexpectedDialogTitleRegex = QStringLiteral(R"((应用程序错误|遇到严重问题|已停止工作|崩溃|Program Error|Application Error|Unhandled exception|Fatal Error|Wine))");
    int minMainWidth = 640;
    int minMainHeight = 400;
    int stableWindowMs = 3000;
    int maxAutoRelaunch = 1;
};

struct DialogObservation {
    bool present = false;
    quint64 windowId = 0;
    QString title;
    QString wmClass;
    QString visibleText;
    QString screenshotRelPath;
    bool expectedFromTestAction = false;
    bool safeToAutoDismiss = false;
    FailureAttribution attribution = FailureAttribution::None;
    QString reasonCode;
    QString defectSummary;
};

struct StateObservation {
    AppState state = AppState::Unknown;
    quint64 activeWindowId = 0;
    QString windowTitle;
    QRect geometry;
    bool businessProcessAlive = false;
    bool frameNonBlank = false;
    DialogObservation dialog;
    QString detail;
};

struct WineCrashObservation {
    bool detected = false;
    bool hasWineDbgWindow = false;
    bool hasWineDbgProcess = false;
    bool hasBacktraceLog = false;
    quint64 crashWindowId = 0;
    QString crashWindowTitle;
    QString crashWindowClass;
    QString backtraceText;
    QString summary;
};

struct SessionHealthDecision {
    bool healthy = true;
    bool needsRecovery = false;
    bool shouldRelaunch = false;
    bool recordAppCrashDefect = false;
    bool preserveScene = false;
    FailureAttribution attribution = FailureAttribution::None;
    QString reasonCode;
    QString rootCauseCase;
    QString rootCauseStep;
    QString detail;
};

// A1: Declarative application state recognizer, non-masking dialog inspector (Review-7 #4),
// and anti-masking AppSessionGuard session health evaluator (Review-7 F2).
class StateKeeper {
public:
    static StateObservation detectState(const QList<WindowInfo> &windows,
                                        quint64 mainWindowId,
                                        quint64 activeWindowId,
                                        bool businessProcessAlive,
                                        bool frameNonBlank,
                                        const QStringList &visibleLabels,
                                        const StateSignatures &sigs,
                                        const QSize &screenSize = QSize(1280, 800));

    // Non-masking dialog inspection (Review-7 #4):
    // Records title/text/class/screenshot BEFORE any dismissal.
    // Only test-traceable expected dialogs may be auto-dismissed; unexpected crash/error dialogs
    // MUST be attributed as APP/ENV first and NEVER silently masked.
    static DialogObservation inspectDialogNonMasking(const WindowInfo &dialogWin,
                                                     const QString &visibleText,
                                                     const QString &screenshotRelPath,
                                                     const QString &lastAction,
                                                     qint64 msSinceLastAction,
                                                     const StateSignatures &sigs);

    // Item #3: Detects winedbg crash dialog windows, winedbg processes, and extracts AeDebug backtrace blocks.
    static bool isWineCrashDialogWindow(const WindowInfo &w);
    static bool hasCompleteWineBacktrace(const QString &backtraceText);
    static QString extractWineBacktraceFromLog(const QString &wineLogPath, qint64 minLogOffset = 0);
    static QString waitForCompleteWineBacktrace(const QString &wineLogPath,
                                                const QString &initialBt,
                                                bool expectDebugger,
                                                int maxWaitMs = 8000,
                                                std::atomic<bool> *cancelFlag = nullptr,
                                                qint64 minLogOffset = 0);
    static WineCrashObservation detectWineCrash(const QList<WindowInfo> &windows,
                                                const QList<ProcessSnapshot> &procs,
                                                const QString &wineLogPath,
                                                qint64 minLogOffset = 0);

    // Item #4: Identifies "是否保存更改" / "Save changes" exit confirmation dialogs.
    static bool isSaveChangesDialogWindow(const WindowInfo &w, const QString &visibleText = QString());

    // Anti-masking session-loss evaluator (Review-7 F2 + Follow-up Item #4):
    // Distinguishes test-caused session loss (TEST_DESIGN), SESSION_UNOBSERVABLE (alive + no winedbg/exit),
    // and spontaneous app crash/exit (APP defect).
    static SessionHealthDecision evaluateSessionHealth(bool businessProcessAlive,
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
                                                       bool hasWineDbgWindow = false);
};

} // namespace wv
