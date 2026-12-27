#pragma once

#include "engine/step_executor.h"

#include <QSet>

namespace wv {

// Implements GUI application lifecycle actions: sandbox/display prepare,
// launch, candidate window discovery, window-size readiness assertion (R1),
// login-dialog recognition (R2), graceful exit dispatch & residual verification (R4),
// and optional second launch reusing the same task WINEPREFIX.
class GuiLifecycle {
public:
    static bool isWineInfraWindow(const WindowInfo &w, const QSet<qint64> &wineInfraPids);
    static bool isSplashWindow(const WindowInfo &w);
    static bool isLoadingSplashFrame(const QImage &frame, const QString &ocrTextOverride = QString());
    static bool isLoginDialogWindow(const WindowInfo &w);
    static bool isOfficeRecoveryDialog(const WindowInfo &w);
    // Distinguishes transient/modal/tool/export dialogs (e.g. "输出为OFD", "输出为PDF", "AI校对", "打印")
    // from genuine full-size SDI sibling document windows (e.g. "工作簿2 - Excel", "文字文稿2 - WPS Office")
    // so modal dialogs are cleanly dismissed rather than hijacking session.mainWindow!
    static bool isLikelyModalOrUtilityDialog(const WindowInfo &candidate, const WindowInfo &primaryMain);

    // Universal topology-based foreign external window detector (zero browser-name allowlist dependency):
    // identifies any top-level window from an external host application (e.g. Linux browser, PDF/help viewer,
    // winebrowser) spawned by the app under test that occludes mainWindow, without touching same-app
    // multi-process windows, Wine crash dialogs, or browser apps under test.
    static bool isForeignExternalWindow(const WindowInfo &w,
                                        const WindowInfo &mainWin,
                                        const QSet<qint64> &appPids,
                                        bool isBrowserTarget = false);

    // Universal Window Chrome Invariant detector (zero keyword/language dependency):
    // returns true if a test action unexpectedly pushed the main window into fullscreen mode
    // or hid/collapsed its top interactive menu bar compared to the BASE-02 baseline.
    static bool isChromeInvariantViolated(const QRect &baselineGeom,
                                          const QRect &currentGeom,
                                          const QSize &screenSize,
                                          const QImage &baselineTopBand,
                                          const QImage &currentTopBand,
                                          QString *reasonOut = nullptr);

    // Ensures session.mainWindow still exists in display->listWindows(). If the initial
    // splash/launcher shell window was closed and replaced by a live successor main window
    // (common in multi-stage commercial apps such as WPS Office), rebinds cleanly to the successor.
    // Never replaces a window that still exists (preserves ANR/hang detection).
    static bool ensureLiveMainWindow(RunSession &session, RunRecorder *recorder = nullptr);

    static void registerActions(StepExecutor &executor);

    // Individual step handlers (also directly testable)
    static StepResult prepareSandbox(const StepSpec &step, StepExecutionContext &ctx, RunSession &session, RunRecorder &recorder);
    static StepResult verifyOriginalEntry(const StepSpec &step, StepExecutionContext &ctx, RunSession &session, RunRecorder &recorder);
    static StepResult assertRuntimeReady(const StepSpec &step, StepExecutionContext &ctx, RunSession &session, RunRecorder &recorder);

    static StepResult launchOriginalEntry(const StepSpec &step, StepExecutionContext &ctx, RunSession &session, RunRecorder &recorder);
    static StepResult waitBusinessReady(const StepSpec &step, StepExecutionContext &ctx, RunSession &session, RunRecorder &recorder);
    static StepResult assertWindowReady(const StepSpec &step, StepExecutionContext &ctx, RunSession &session, RunRecorder &recorder);

    static StepResult requestGracefulExit(const StepSpec &step, StepExecutionContext &ctx, RunSession &session, RunRecorder &recorder);
    static StepResult assertCleanExitAndZeroZombies(const StepSpec &step, StepExecutionContext &ctx, RunSession &session, RunRecorder &recorder);

    // Optional second launch reusing the same isolated task prefix (9.2 / A01)
    static bool appendSecondLaunchCase(TestPlan *plan);
};

} // namespace wv
