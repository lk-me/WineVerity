#pragma once

#include "ai/ai_gateway.h"
#include "ai/app_case_author.h"
#include "engine/test_runner.h"
#include "plan/plan_compiler.h"

#include <QCheckBox>
#include <QFutureWatcher>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QTabWidget>
#include <QTextBrowser>
#include <QWidget>

#include <atomic>

namespace wv {

// Built-in AI Product Documentation & Full Test Case Dialogue Studio:
// - Recognizes known large software (e.g. Microsoft Office Word/Excel/PowerPoint, WPS) vs unknown software
// - Runs asynchronous multi-turn AI dialogue to retrieve usage documentation & author 100+ cases across modules
// - Supports interactive follow-up user prompts to refine/add test cases on the fly
// - Applies authored cases directly into the workbench plan and exports docs/cases JSON
class AiCaseStudioWidget : public QWidget {
    Q_OBJECT

public:
    explicit AiCaseStudioWidget(QWidget *parent = nullptr);
    ~AiCaseStudioWidget() override;

    void setTargetContext(const AppManifest &manifest,
                          const CandidateEntry &entry,
                          const TestPlan &basePlan,
                          const QString &profilesDir);
    void setAiSettings(bool aiEnabled, const AiConfig &cfg);
    void setAiTransportFactoryForTesting(RunOptions::AiTransportFactory factory);
    void setWebFetchTransportFactoryForTesting(RunOptions::WebFetchTransportFactory factory);
    void setPostLoginCatalogStats(int controlsDiscovered, int subitemsDiscovered, int authoredUiCases, const QStringList &samplePaths);
    void setPostLoginReplayState(bool canReplay, int plannedExecCount, const QString &tooltip);
    QPushButton *startPostLoginReplayButton() const { return m_btnStartPostLoginReplay; }

    // Hybrid getting-started tutorial attachments (uploaded docs/videos/folders/URLs + web search toggle)
    void addTutorialFiles(const QStringList &paths);
    void addTutorialVideos(const QStringList &paths);
    void addTutorialFolder(const QString &dirPath);
    void addTutorialUrl(const QString &url);
    void clearTutorialSources();
    void setWebTutorialSearchEnabled(bool enabled);
    bool webTutorialSearchEnabled() const;
    QStringList tutorialFiles() const { return m_tutorialFiles; }
    QStringList tutorialVideos() const { return m_tutorialVideos; }
    QStringList tutorialUrls() const { return m_tutorialUrls; }

    bool hasAuthoredCasesForCurrentTarget() const;
    const AiAuthoringResult &lastResult() const { return m_result; }
    bool isBusy() const { return m_busy; }

    void startGenerateAsync();
    void cancelAsync();

signals:
    void casesAppliedToPlan(const wv::AiAuthoringResult &result);
    void statusMessageRequested(const QString &msg);
    void retestGeneratedRequested();

public slots:
    void retranslateUi();

private slots:
    void onGenerateClicked();
    void onCancelClicked();
    void onApplyClicked();
    void onExportClicked();
    void onUploadDocClicked();
    void onUploadVideoClicked();
    void onUploadFolderClicked();
    void onAddTutorialUrlClicked();
    void onClearTutorialsClicked();
    void onSendFollowUpClicked();
    void onGenerateFinished();
    void onRefineFinished();

private:
    struct RefineOutcome {
        bool ok = false;
        QString reply;
        int added = 0;
        AiAuthoringResult updatedState;
    };

    void setupUi();
    void setBusy(bool busy);
    void refreshViews();
    void refreshTutorialSummary();

    AppManifest m_manifest;
    CandidateEntry m_entry;
    TestPlan m_basePlan;
    QString m_profilesDir;
    bool m_hasTarget = false;
    bool m_aiEnabled = false;
    AiConfig m_aiConfig;
    RunOptions::AiTransportFactory m_testTransportFactory;
    RunOptions::WebFetchTransportFactory m_testWebFetchTransportFactory;

    QStringList m_tutorialFiles;
    QStringList m_tutorialVideos;
    QStringList m_tutorialUrls;

    AiAuthoringResult m_result;
    bool m_hasResult = false;
    QString m_resultEntryKey;

    int m_postLoginControls = 0;
    int m_postLoginSubitems = 0;
    int m_postLoginAuthoredCases = 0;
    QStringList m_postLoginSamplePaths;
    bool m_postLoginCanReplay = false;
    int m_postLoginPlannedExec = 0;
    QString m_postLoginReplayTooltip;

    bool m_busy = false;
    bool m_closing = false;
    std::atomic<bool> m_cancelFlag{false};
    QFutureWatcher<AiAuthoringResult> m_genWatcher;
    QFutureWatcher<RefineOutcome> m_refineWatcher;

    QLabel *m_lblTitle = nullptr;
    QLabel *m_lblRecognitionBadge = nullptr;
    QFrame *m_postLoginBanner = nullptr;
    QLabel *m_lblPostLoginStats = nullptr;
    QPushButton *m_btnStartPostLoginReplay = nullptr;
    QPushButton *m_btnGenerate = nullptr;
    QPushButton *m_btnCancel = nullptr;
    QPushButton *m_btnApply = nullptr;
    QPushButton *m_btnExport = nullptr;

    QCheckBox *m_chkWebTutorial = nullptr;
    QPushButton *m_btnUploadDoc = nullptr;
    QPushButton *m_btnUploadVideo = nullptr;
    QPushButton *m_btnUploadFolder = nullptr;
    QLineEdit *m_editTutorialUrl = nullptr;
    QPushButton *m_btnAddTutorialUrl = nullptr;
    QPushButton *m_btnClearTutorials = nullptr;
    QLabel *m_lblTutorialSummary = nullptr;

    QWidget *m_progressWrap = nullptr;
    QLabel *m_lblProgress = nullptr;
    QProgressBar *m_progressBar = nullptr;

    QTabWidget *m_leftTabs = nullptr;
    QTextBrowser *m_docBrowser = nullptr;
    QPlainTextEdit *m_chatLog = nullptr;
    QPlainTextEdit *m_moduleSummary = nullptr;

    QLineEdit *m_editFollowUp = nullptr;
    QPushButton *m_btnSendFollowUp = nullptr;
};

} // namespace wv
