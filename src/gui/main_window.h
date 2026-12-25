#pragma once

#include "engine/test_runner.h"
#include "models/case_tree_model.h"
#include "models/run_document.h"
#include "theme/apple_theme.h"
#include "widgets/ai_case_studio_widget.h"
#include "widgets/apple_widgets.h"
#include "widgets/hud_preview_widget.h"
#include "widgets/parity_compare_widget.h"
#include "widgets/regression_spec_widget.h"

#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QEvent>
#include <QFutureWatcher>
#include <QHash>
#include <QLabel>
#include <QLineEdit>
#include <QMainWindow>
#include <QMenu>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QShowEvent>
#include <QSpinBox>
#include <QStackedWidget>
#include <QTabWidget>
#include <QTextBrowser>
#include <QTreeView>

#include <atomic>

namespace wv {

class MainWindow : public QMainWindow {
    Q_OBJECT

public:
    explicit MainWindow(const QString &profilesDir = {}, QWidget *parent = nullptr);
    ~MainWindow() override;

    // Programmatic hooks for both UI & QtTest verification
    void selectInputPathWithoutAnalyzing(const QString &path);
    bool analyzeInputPath(const QString &path, QString *errorOut = nullptr);
    void startAnalyzeAsync(const QString &path);
    void cancelAnalyzeForTesting();
    void loadStartupAiConfigForTesting(const QString &path);
    bool validateStartPreconditions(QString *reasonOut = nullptr) const;
    void setSelectedIntensity(Intensity intensity);
    void setAiModeEnabled(bool enabled);
    void applyRunOutcome(const RunOutcome &outcome);
    bool openReportDirectory(const QString &reportDir, QString *errorOut = nullptr);
    void clearCurrentResults();
    bool restorePersistedLastResult();
    void refreshRecentRunsList();
    const RunDocument &runDocument() const { return m_runDoc; }
    bool hasActiveOutcome() const { return m_hasOutcome; }
    QPushButton *clearResultsButton() const { return m_btnClearResults; }
    QPushButton *analyzeButton() const { return m_btnAnalyze; }
    QPushButton *retestGeneratedButton() const { return m_btnRetestGenerated; }
    int generatedCatalogCount() const { return m_generatedCatalogCases.size(); }
    QSpinBox *retestCountSpinBox() const { return m_spinRetestCount; }
    QCheckBox *full3500RetestCheckBox() const { return m_chkFull3500Retest; }
    QLabel *retestHintLabel() const { return m_lblRetestHint; }
    void setUiStateFileForTesting(const QString &iniPath) { m_uiStateFileOverride = iniPath; }
    void setConfirmClearCallbackForTesting(std::function<bool()> cb) { m_confirmClearCallback = std::move(cb); }
    void setConfirmFull3500CallbackForTesting(std::function<bool()> cb) { m_confirmFull3500Callback = std::move(cb); }
    bool isConfigExpanded() const { return m_cfgFullCard && !m_cfgFullCard->isHidden(); }
    void setConfigExpanded(bool expanded);
    QString caseDetailText() const { return m_caseDetailView ? m_caseDetailView->toPlainText() : QString(); }
    QComboBox *recentRunsCombo() const { return m_comboRecentRuns; }
    QWidget *workspaceStack() const { return m_stack; }
    void setDisplayFactoryForTesting(TestRunner::DisplayFactory factory);
    void setAiTransportFactoryForTesting(RunOptions::AiTransportFactory factory);
    void setWebFetchTransportFactoryForTesting(RunOptions::WebFetchTransportFactory factory);
    void setControlProbeFactoryForTesting(RunOptions::ControlProbeFactory factory);
    void setTakeoverCallbackForTesting(RunOptions::TakeoverCallback cb);
    void setAiConfig(const AiConfig &cfg);
    const AiConfig &aiConfig() const { return m_aiConfig; }
    void setAiConfigFilePathForTesting(const QString &path) { m_aiConfigFileOverride = path; }
    QString aiConfigButtonText() const { return m_btnAiConfig ? m_btnAiConfig->text() : QString(); }
    void setReportBaseDirForTesting(const QString &dir);
    void triggerStartForTesting() { onStartTestClicked(); }
    void triggerCancelForTesting() { onCancelTestClicked(); }
    quint64 activeRunGeneration() const { return m_activeRunGen; }
    bool applyPlanUpdateForGeneration(quint64 runGen, const QList<TestCaseSpec> &addedCases);
    bool applyCaseStartForGeneration(quint64 runGen, const TestCaseSpec &spec);
    bool applyCaseUpdateForGeneration(quint64 runGen, const CaseResult &cr);
    void forceRefreshAfterWakeOrLayout();

    CaseTreeModel *caseTreeModel() const { return m_treeModel; }
    CaseFilterProxyModel *filterProxy() const { return m_filterProxy; }
    QTreeView *caseTreeView() const { return m_treeView; }
    QComboBox *statusFilterCombo() const { return m_comboFilterStatus; }
    ParityCompareWidget *parityWidget() const { return m_parityWidget; }
    RegressionSpecWidget *regressionSpecWidget() const { return m_regSpecWidget; }
    AiCaseStudioWidget *aiCaseStudioWidget() const { return m_aiStudioWidget; }
    void selectWorkspacePage(int index, bool animate = true);
    int activeWorkspacePage() const { return m_stack ? m_stack->currentIndex() : 0; }
    QString summaryBannerText() const { return m_summaryLabel ? m_summaryLabel->text() : QString(); }
    QString lastStatusMessage() const { return m_lastStatusMessage; }
    QString reportViewText() const { return m_reportView ? m_reportView->toPlainText() : QString(); }
    QString startButtonText() const { return m_btnStart ? m_btnStart->text() : QString(); }
    QString analyzeButtonText() const { return m_btnAnalyze ? m_btnAnalyze->text() : QString(); }
    QPushButton *startButton() const { return m_btnStart; }
    QPushButton *compactStartButton() const { return m_btnCompactStart; }
    QPushButton *compactRetestButton() const { return m_btnCompactRetest; }
    QWidget *phase2BannerWidget() const { return m_phase2BannerCard; }
    QLabel *phase2BannerTitleLabel() const { return m_lblPhase2Title; }
    QPushButton *bannerRetestButton() const { return m_btnBannerRetest; }
    QSpinBox *bannerRetestCountSpinBox() const { return m_spinBannerRetestCount; }
    QCheckBox *bannerFull3500CheckBox() const { return m_chkBannerFull3500; }
    QLineEdit *inputLineEdit() const { return m_editInput; }
    int entryComboCount() const { return m_comboEntry ? m_comboEntry->count() : 0; }
    bool isRunningTask() const { return m_running; }
    bool isAnalyzingTask() const { return m_analyzing; }
    bool isProgressStripVisible() const { return m_progressStrip && !m_progressStrip->isHidden(); }
    int progressBarValue() const { return m_progressBar ? m_progressBar->value() : -1; }
    QString progressStatusText() const { return m_progressLabel ? m_progressLabel->text() : QString(); }
    bool exportLastReportToHtml(const QString &destPath, QString *errorOut = nullptr) const;
    bool exportLastReportToPdf(const QString &destPath, QString *errorOut = nullptr) const;
    bool convertMarkdownFileToPdf(const QString &srcMdPath, const QString &destPdfPath, QString *errorOut = nullptr) const;

public slots:
    void retranslateUi();

protected:
    void closeEvent(QCloseEvent *event) override;
    void changeEvent(QEvent *event) override;
    void showEvent(QShowEvent *event) override;

private slots:
    void onBrowseInput();
    void onAnalyzeClicked();
    void onCancelAnalyzeClicked();
    void onAnalyzeFinished();
    void onEntryChanged(int index);
    void onIntensityOrAiChanged();
    void onStartTestClicked();
    void onCancelTestClicked();
    void onExportMarkdownClicked();
    void onExportHtmlClicked();
    void onExportPdfClicked();
    void onConvertMarkdownToPdfClicked();
    void onOpenReportDirClicked();
    void onClearResultsClicked();
    void onRetestCountChanged(int value);
    void onFull3500RetestToggled(bool checked);
    void onRetestGeneratedCasesClicked();
    void onRecentRunSelected(int index);
    void onTreeSelectionChanged();
    void onShowHostEnvClicked();
    void onConfigureAiClicked();
    void onLanguageComboChanged(int index);
    void onToggleThemeClicked();
    void onAppearanceChanged(wv::AppleAppearance mode);
    void onReplayFixedStressRequested(const QString &recipePath);
    void onAiStudioCasesApplied(const wv::AiAuthoringResult &result);
    void onFiltersChanged();
    void onRunFinished();

private:
    struct AnalyzeOutcome {
        bool ok = false;
        bool cancelled = false;
        QString inputPath;
        qint64 fileSize = -1;
        qint64 mtimeMs = -1;
        AppManifest manifest;
        QString error;
    };

    void setupUi();
    void loadStartupAiConfig(const QString &path);
    void connectScreenWakeHooks();
    void expandAllCategoriesInView();
    void appendLiveTimelineLine(const QString &line);
    void refreshLiveProgressDetailPane();
    void applyAnalyzeOutcome(const AnalyzeOutcome &outcome, bool showErrorDialog);
    void updateProgressDisplay(bool active, int percent, const QString &text, bool showCancelAnalyze);
    QString formatStageProgressText(bool isAnalyze, const QString &stage, const QString &detail, int percent) const;
    void launchRunWithOptions(RunOptions opts);
    void syncRegressionSpecContext();
    void rebuildPlanPreview();
    void renderActiveRunDocument();
    void updateCompactConfigSummary();
    void updateCaseDetailPane(const QString &caseId);
    void updateEmptyPlaceholders();
    void updateSummaryBanner();
    void updateStartButtonState();
    void updateClearResultsButtonState();
    void clearDisplayedResultsSilently();
    void loadGeneratedCatalogFromOutcome();
    void updateRetestGeneratedButtonState();
    void syncRetestControlsFromConfig();
    void persistAiConfigIfAllowed();
    void persistLastDisplayedResult(const QString &reportDir, bool explicitlyCleared);
    void updateAiConfigButtonSummary();
    void setRunningState(bool running);
    void setAnalyzingState(bool analyzing);
    void restoreOrFitInitialWindowGeometry();

    QString m_profilesDir;
    QString m_analyzedInputPath;
    qint64 m_analyzedFileSize = -1;
    qint64 m_analyzedMtimeMs = -1;
    AppManifest m_manifest;
    TestPlan m_previewPlan;
    bool m_planValid = false;
    QString m_planErrorHint;
    RunDocument m_runDoc;
    RunOutcome m_lastOutcome;
    QString m_lastStatusMessage;
    bool m_hasOutcome = false;
    bool m_cfgUserOverride = false;
    int m_readyTimeoutOverrideMs = 0;    // F10 GUI override (0 = profile default)
    int m_stableWindowOverrideMs = -1;   // F3 GUI override (-1 = profile default)
    bool m_useInstalledAppRoot = false;  // F9 GUI toggle (--use-installed-opt)
    bool m_running = false;
    bool m_analyzing = false;
    bool m_closing = false;
    quint64 m_activeRunGen = 0;
    quint64 m_watcherRunGen = 0;
    quint64 m_analyzeGen = 0;
    quint64 m_watcherAnalyzeGen = 0;
    std::atomic<bool> m_cancelFlag{false};
    std::atomic<bool> m_analyzeCancelFlag{false};
    QFutureWatcher<RunOutcome> m_runWatcher;
    QFutureWatcher<AnalyzeOutcome> m_analyzeWatcher;
    TestRunner::DisplayFactory m_testDisplayFactory;
    RunOptions::AiTransportFactory m_testAiTransportFactory;
    RunOptions::WebFetchTransportFactory m_testWebFetchTransportFactory;
    RunOptions::ControlProbeFactory m_testControlProbeFactory;
    RunOptions::TakeoverCallback m_testTakeoverCallback;
    AiConfig m_aiConfig;
    QString m_aiConfigFileOverride;
    QString m_reportBaseDirOverride;
    QString m_uiStateFileOverride;
    std::function<bool()> m_confirmClearCallback;
    std::function<bool()> m_confirmFull3500Callback;
    int m_nonFullRetestCountBackup = 30;
    QList<TestCaseSpec> m_generatedCatalogCases;
    QString m_generatedCatalogInputPath;
    QString m_generatedCatalogEntryId;

    // Live execution tracking state (keeps tree view, summary banner & detail pane synced in real time)
    int m_liveTotalPlanned = 0;
    int m_liveCompletedCount = 0;
    int m_livePassCount = 0;
    int m_liveFailCount = 0;
    int m_liveBlockedCount = 0;
    int m_liveOtherCount = 0;
    QString m_liveRunningCaseId;
    QString m_liveRunningCaseName;
    QHash<QString, CaseResult> m_liveCaseResultsById;
    QStringList m_liveTimelineLines;
    bool m_programmaticTreeSelect = false;
    bool m_userPinnedInspectDuringRun = false;

    // Top Apple glass chrome bar & appearance/language controls
    AppleGlassHeader *m_glassHeader = nullptr;
    QLabel *m_lblBrandIcon = nullptr;
    QLabel *m_lblHeaderTitle = nullptr;
    QLabel *m_lblHeaderSubtitle = nullptr;
    QLabel *m_lblVersionPill = nullptr;
    QPushButton *m_btnThemeToggle = nullptr;
    QLabel *m_lblLanguage = nullptr;
    QComboBox *m_comboLang = nullptr;
    QPushButton *m_btnOpenReport = nullptr;
    QComboBox *m_comboRecentRuns = nullptr;
    QPushButton *m_btnHostEnv = nullptr;

    // macOS vibrancy sidebar navigation
    QLabel *m_lblSidebarSection = nullptr;
    QList<AppleNavButton *> m_navButtons;
    QLabel *m_lblSidebarStatus = nullptr;

    // Collapsible Task setup panel (U2: expanded on Cases page, collapsed to compact bar on other pages / running)
    AppleCard *m_cfgFullCard = nullptr;
    AppleCard *m_cfgCompactBar = nullptr;
    QLabel *m_lblCompactSummary = nullptr;
    QPushButton *m_btnToggleCfg = nullptr;
    QPushButton *m_btnCollapseCfg = nullptr;
    QPushButton *m_btnCompactRetest = nullptr;
    QPushButton *m_btnCompactStart = nullptr;
    QPushButton *m_btnCompactCancel = nullptr;

    QLabel *m_lblInput = nullptr;
    QLineEdit *m_editInput = nullptr;
    QPushButton *m_btnBrowse = nullptr;
    QPushButton *m_btnAnalyze = nullptr;

    QLabel *m_lblEntry = nullptr;
    QComboBox *m_comboEntry = nullptr;
    QLabel *m_lblProfile = nullptr;
    QComboBox *m_comboProfile = nullptr;
    QLabel *m_lblLogin = nullptr;
    QComboBox *m_comboLogin = nullptr;

    QLabel *m_lblDisplay = nullptr;
    QComboBox *m_comboDisplay = nullptr;
    QLabel *m_lblIntensity = nullptr;
    QComboBox *m_comboIntensity = nullptr;
    QCheckBox *m_chkAiEnabled = nullptr;
    QPushButton *m_btnAiConfig = nullptr;
    QCheckBox *m_chkAutoDeleteSandbox = nullptr;

    // Prominent live retest / full-3500 control bar directly on the main test workbench
    QLabel *m_lblRetestCount = nullptr;
    QSpinBox *m_spinRetestCount = nullptr;
    QCheckBox *m_chkFull3500Retest = nullptr;
    QPushButton *m_btnRetestGenerated = nullptr;
    QLabel *m_lblRetestHint = nullptr;

    QPushButton *m_btnStart = nullptr;
    QPushButton *m_btnCancel = nullptr;
    QPushButton *m_btnOpenAiStudio = nullptr;
    QPushButton *m_btnViewReport = nullptr;
    QPushButton *m_btnClearResults = nullptr;
    QLabel *m_lblConstraintHint = nullptr;

    // Live non-blocking progress strip (shared by async static analysis & test execution)
    QWidget *m_progressStrip = nullptr;
    QLabel *m_progressLabel = nullptr;
    QProgressBar *m_progressBar = nullptr;
    QPushButton *m_btnCancelAnalyze = nullptr;
    int m_runProgressHighWater = 0;

    // Filter bar (affects ONLY tree view, NEVER summary denominators per v0.2 4.5)
    QLabel *m_lblFilterSev = nullptr;
    QComboBox *m_comboFilterSev = nullptr;
    QLabel *m_lblFilterCat = nullptr;
    QComboBox *m_comboFilterCat = nullptr;
    QLabel *m_lblFilterStatus = nullptr;
    QComboBox *m_comboFilterStatus = nullptr;
    QCheckBox *m_chkRequiredOnly = nullptr;
    QLineEdit *m_editSearch = nullptr;

    // Immutable summary banner, prominent Phase-2 replay banner & animated workspace pages
    QLabel *m_summaryLabel = nullptr;
    QFrame *m_phase2BannerCard = nullptr;
    QLabel *m_lblPhase2Title = nullptr;
    QLabel *m_lblPhase2Sub = nullptr;
    QLabel *m_lblBannerRetestCount = nullptr;
    QSpinBox *m_spinBannerRetestCount = nullptr;
    QCheckBox *m_chkBannerFull3500 = nullptr;
    QPushButton *m_btnBannerRetest = nullptr;
    AppleAnimatedStack *m_stack = nullptr;
    CaseTreeModel *m_treeModel = nullptr;
    CaseFilterProxyModel *m_filterProxy = nullptr;
    QTreeView *m_treeView = nullptr;
    QLabel *m_lblCaseDetailTitle = nullptr;
    QPlainTextEdit *m_caseDetailView = nullptr;
    HudPreviewWidget *m_hudWidget = nullptr;
    QStackedWidget *m_reportStack = nullptr;
    QTextBrowser *m_reportHtmlView = nullptr;
    QPlainTextEdit *m_reportView = nullptr;
    QPushButton *m_btnReportHtmlPreview = nullptr;
    QPushButton *m_btnReportMdSource = nullptr;
    QPushButton *m_btnReportExportMd = nullptr;
    QPushButton *m_btnReportExportHtml = nullptr;
    QPushButton *m_btnReportExportPdf = nullptr;
    QPushButton *m_btnReportMd2Pdf = nullptr;
    ParityCompareWidget *m_parityWidget = nullptr;
    RegressionSpecWidget *m_regSpecWidget = nullptr;
    AiCaseStudioWidget *m_aiStudioWidget = nullptr;
};

} // namespace wv
