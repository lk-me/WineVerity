#pragma once

#include "engine/test_runner.h"
#include "models/case_tree_model.h"
#include "widgets/hud_preview_widget.h"
#include "widgets/parity_compare_widget.h"

#include <QCheckBox>
#include <QComboBox>
#include <QFutureWatcher>
#include <QLabel>
#include <QLineEdit>
#include <QMainWindow>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTabWidget>
#include <QTreeView>

#include <atomic>

namespace wv {

class MainWindow : public QMainWindow {
    Q_OBJECT

public:
    explicit MainWindow(const QString &profilesDir = {}, QWidget *parent = nullptr);
    ~MainWindow() override;

    // Programmatic hooks for both UI & QtTest verification
    bool analyzeInputPath(const QString &path, QString *errorOut = nullptr);
    bool validateStartPreconditions(QString *reasonOut = nullptr) const;
    void setSelectedIntensity(Intensity intensity);
    void setAiModeEnabled(bool enabled);

    CaseTreeModel *caseTreeModel() const { return m_treeModel; }
    CaseFilterProxyModel *filterProxy() const { return m_filterProxy; }
    QTreeView *caseTreeView() const { return m_treeView; }
    ParityCompareWidget *parityWidget() const { return m_parityWidget; }
    QString summaryBannerText() const { return m_summaryLabel ? m_summaryLabel->text() : QString(); }
    QString startButtonText() const { return m_btnStart ? m_btnStart->text() : QString(); }
    QString analyzeButtonText() const { return m_btnAnalyze ? m_btnAnalyze->text() : QString(); }
    int entryComboCount() const { return m_comboEntry ? m_comboEntry->count() : 0; }
    bool isRunningTask() const { return m_running; }

public slots:
    void retranslateUi();

private slots:
    void onBrowseInput();
    void onAnalyzeClicked();
    void onEntryChanged(int index);
    void onIntensityOrAiChanged();
    void onStartTestClicked();
    void onCancelTestClicked();
    void onExportMarkdownClicked();
    void onShowHostEnvClicked();
    void onLanguageComboChanged(int index);
    void onFiltersChanged();
    void onRunFinished();

private:
    void setupUi();
    void rebuildPlanPreview();
    void updateSummaryBanner();
    void setRunningState(bool running);

    QString m_profilesDir;
    AppManifest m_manifest;
    TestPlan m_previewPlan;
    RunOutcome m_lastOutcome;
    bool m_hasOutcome = false;
    bool m_running = false;
    std::atomic<bool> m_cancelFlag{false};
    QFutureWatcher<RunOutcome> m_runWatcher;

    // Top bar & language switcher
    QLabel *m_lblHeaderTitle = nullptr;
    QLabel *m_lblLanguage = nullptr;
    QComboBox *m_comboLang = nullptr;
    QPushButton *m_btnHostEnv = nullptr;

    // Task setup panel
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
    QCheckBox *m_chkAutoDeleteSandbox = nullptr;

    QPushButton *m_btnStart = nullptr;
    QPushButton *m_btnCancel = nullptr;
    QPushButton *m_btnExportMd = nullptr;
    QLabel *m_lblConstraintHint = nullptr;

    // Filter bar (affects ONLY tree view, NEVER summary denominators per v0.2 4.5)
    QLabel *m_lblFilterSev = nullptr;
    QComboBox *m_comboFilterSev = nullptr;
    QLabel *m_lblFilterCat = nullptr;
    QComboBox *m_comboFilterCat = nullptr;
    QLabel *m_lblFilterStatus = nullptr;
    QComboBox *m_comboFilterStatus = nullptr;
    QCheckBox *m_chkRequiredOnly = nullptr;
    QLineEdit *m_editSearch = nullptr;

    // Immutable summary banner & tabs
    QLabel *m_summaryLabel = nullptr;
    QTabWidget *m_tabs = nullptr;
    CaseTreeModel *m_treeModel = nullptr;
    CaseFilterProxyModel *m_filterProxy = nullptr;
    QTreeView *m_treeView = nullptr;
    HudPreviewWidget *m_hudWidget = nullptr;
    QPlainTextEdit *m_reportView = nullptr;
    ParityCompareWidget *m_parityWidget = nullptr;
};

} // namespace wv
