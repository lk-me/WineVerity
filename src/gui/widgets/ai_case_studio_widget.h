#pragma once

#include "ai/ai_gateway.h"
#include "ai/app_case_author.h"
#include "engine/test_runner.h"
#include "plan/plan_compiler.h"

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
    void setPostLoginCatalogStats(int controlsDiscovered, int subitemsDiscovered, int authoredUiCases, const QStringList &samplePaths);

    bool hasAuthoredCasesForCurrentTarget() const;
    const AiAuthoringResult &lastResult() const { return m_result; }
    bool isBusy() const { return m_busy; }

    void startGenerateAsync();
    void cancelAsync();

signals:
    void casesAppliedToPlan(const wv::AiAuthoringResult &result);
    void statusMessageRequested(const QString &msg);

public slots:
    void retranslateUi();

private slots:
    void onGenerateClicked();
    void onCancelClicked();
    void onApplyClicked();
    void onExportClicked();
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

    AppManifest m_manifest;
    CandidateEntry m_entry;
    TestPlan m_basePlan;
    QString m_profilesDir;
    bool m_hasTarget = false;
    bool m_aiEnabled = false;
    AiConfig m_aiConfig;
    RunOptions::AiTransportFactory m_testTransportFactory;

    AiAuthoringResult m_result;
    bool m_hasResult = false;
    QString m_resultEntryKey;

    int m_postLoginControls = 0;
    int m_postLoginSubitems = 0;
    int m_postLoginAuthoredCases = 0;
    QStringList m_postLoginSamplePaths;

    bool m_busy = false;
    bool m_closing = false;
    std::atomic<bool> m_cancelFlag{false};
    QFutureWatcher<AiAuthoringResult> m_genWatcher;
    QFutureWatcher<RefineOutcome> m_refineWatcher;

    QLabel *m_lblTitle = nullptr;
    QLabel *m_lblRecognitionBadge = nullptr;
    QLabel *m_lblPostLoginStats = nullptr;
    QPushButton *m_btnGenerate = nullptr;
    QPushButton *m_btnCancel = nullptr;
    QPushButton *m_btnApply = nullptr;
    QPushButton *m_btnExport = nullptr;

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
