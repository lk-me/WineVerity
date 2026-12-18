#pragma once

#include "model/types.h"
#include "plan/plan_compiler.h"
#include "report/result_aggregator.h"

#include <QCheckBox>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QWidget>

namespace wv {

// Apple-styled panel exposing Round 4-6 Product Specs, Per-App Regression Packs,
// Manual Baseline Approval, Offline Fixed Stress Replay, Wine API Trace, and Change-Driven Selection.
class RegressionSpecWidget : public QWidget {
    Q_OBJECT

public:
    explicit RegressionSpecWidget(QWidget *parent = nullptr);

    void setContext(const QString &profilesDir,
                    const AppManifest *manifest,
                    const CandidateEntry *entry,
                    const TestPlan *plan,
                    const QString &lastPublishedReportDir);

    QString requirementsPath() const { return m_editReqPath ? m_editReqPath->text().trimmed() : QString(); }
    bool traceWineApiEnabled() const { return m_chkTraceEnabled && m_chkTraceEnabled->isChecked(); }
    QStringList traceWineModules() const;
    QString stressRecipePath() const { return m_editRecipePath ? m_editRecipePath->text().trimmed() : QString(); }
    QString regressionRepoDir() const { return m_editRepoDir ? m_editRepoDir->text().trimmed() : QString(); }
    QString outputLogText() const { return m_outputView ? m_outputView->toPlainText() : QString(); }

    void setRegressionRepoDir(const QString &dir);
    void setChangedFilesText(const QString &csv);
    bool runChangeSelectionNow(QString *errorOut = nullptr);

signals:
    void requirementsPathChanged(const QString &path);
    void replayFixedStressRequested(const QString &recipePath);

public slots:
    void retranslateUi();

private slots:
    void onBrowseReq();
    void onExtractSpecFromDoc();
    void onCheckSpecCoverage();
    void onBrowseRepo();
    void onArchiveLastRun();
    void onApproveBaseline();
    void onBrowseRecipe();
    void onReplayStressClicked();
    void onRunChangeSelectionClicked();

private:
    void appendOutputJson(const QString &title, const QJsonObject &obj);

    QString m_profilesDir;
    const AppManifest *m_manifest = nullptr;
    const CandidateEntry *m_entry = nullptr;
    const TestPlan *m_plan = nullptr;
    QString m_lastReportDir;

    // Card 1: Product Requirements Spec
    QLabel *m_lblSpecTitle = nullptr;
    QLabel *m_lblReqPath = nullptr;
    QLineEdit *m_editReqPath = nullptr;
    QPushButton *m_btnBrowseReq = nullptr;
    QPushButton *m_btnExtractDoc = nullptr;
    QPushButton *m_btnCheckSpec = nullptr;

    // Card 2: Regression Pack & Fixed Stress Replay
    QLabel *m_lblRegTitle = nullptr;
    QLabel *m_lblRepoDir = nullptr;
    QLineEdit *m_editRepoDir = nullptr;
    QPushButton *m_btnBrowseRepo = nullptr;
    QPushButton *m_btnArchiveRun = nullptr;
    QPushButton *m_btnApproveBase = nullptr;
    QLabel *m_lblRecipe = nullptr;
    QLineEdit *m_editRecipePath = nullptr;
    QPushButton *m_btnBrowseRecipe = nullptr;
    QPushButton *m_btnReplayStress = nullptr;

    // Card 3: Wine API Diagnostic Trace & Change-Driven Selection
    QLabel *m_lblWineTitle = nullptr;
    QCheckBox *m_chkTraceEnabled = nullptr;
    QLabel *m_lblTraceMods = nullptr;
    QLineEdit *m_editTraceMods = nullptr;
    QLabel *m_lblChangedFiles = nullptr;
    QLineEdit *m_editChangedFiles = nullptr;
    QPushButton *m_btnSelectReg = nullptr;

    // Structured JSON / Status Output
    QLabel *m_lblOutputTitle = nullptr;
    QPlainTextEdit *m_outputView = nullptr;
};

} // namespace wv
