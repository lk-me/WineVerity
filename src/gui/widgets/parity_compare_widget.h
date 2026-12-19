#pragma once

#include "ai/ai_gateway.h"
#include "parity/parity_comparator.h"
#include "windows/windows_replay_runner.h"

#include <QCheckBox>
#include <QComboBox>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QSpinBox>
#include <QTableWidget>
#include <QThread>
#include <QWidget>

#include <atomic>

namespace wv {

class ParityCompareWidget : public QWidget {
    Q_OBJECT

public:
    explicit ParityCompareWidget(QWidget *parent = nullptr);
    ~ParityCompareWidget() override;

    void setRunDirs(const QString &dirA, const QString &dirB);
    void setAiConfig(const AiConfig &cfg);
    bool runComparisonNow(QString *errorOut = nullptr, AiGateway *overrideGateway = nullptr);
    const ComparisonReport &lastReport() const { return m_lastReport; }
    WindowsTargetConfig currentWindowsConfig() const;

public slots:
    void retranslateUi();

private slots:
    void onBrowseA();
    void onBrowseB();
    void onRunCompareClicked();
    void onRowSelected();
    void onDiffModeChanged();
    void onToggleWindowsPanel();
    void onWindowsAdapterChanged();
    void onPreflightWindowsClicked();
    void onRunWindowsReplayClicked();

private:
    void populateComparisonUi();
    void updateVisualPanelsForRow(int row);

    QLabel *m_lblA = nullptr;
    QLabel *m_lblB = nullptr;
    QLabel *m_lblCases = nullptr;
    QLineEdit *m_editA = nullptr;
    QLineEdit *m_editB = nullptr;
    QLineEdit *m_editCases = nullptr;
    QPushButton *m_btnBrowseA = nullptr;
    QPushButton *m_btnBrowseB = nullptr;
    QPushButton *m_btnCompare = nullptr;
    QCheckBox *m_chkEnableIp5 = nullptr;
    QPushButton *m_btnToggleWin = nullptr;

    // Collapsible M3 Windows VM / VNC Replay Panel
    QWidget *m_winPanel = nullptr;
    QLabel *m_lblWinAdapter = nullptr;
    QComboBox *m_comboWinAdapter = nullptr;
    QLabel *m_lblWinHost = nullptr;
    QLineEdit *m_editWinHost = nullptr;
    QSpinBox *m_spinWinPort = nullptr;
    QLabel *m_lblWinPwd = nullptr;
    QLineEdit *m_editWinPwd = nullptr;
    QLabel *m_lblWinVm = nullptr;
    QLineEdit *m_editWinVm = nullptr;
    QLabel *m_lblWinSnap = nullptr;
    QLineEdit *m_editWinSnap = nullptr;
    QLabel *m_lblWinQmp = nullptr;
    QLineEdit *m_editWinQmp = nullptr;
    QLabel *m_lblWinQga = nullptr;
    QLineEdit *m_editWinQga = nullptr;
    QPushButton *m_btnWinPreflight = nullptr;
    QPushButton *m_btnWinReplay = nullptr;
    QLabel *m_lblWinStatus = nullptr;

    QLabel *m_summaryBanner = nullptr;
    QTableWidget *m_table = nullptr;

    // M3 Side-by-Side Visual Diff Viewer (Run A | Run B | Diff Heatmap) + IP-5 AI Panel
    QLabel *m_lblDiffMode = nullptr;
    QComboBox *m_comboDiffMode = nullptr;
    QLabel *m_lblVisualMetrics = nullptr;
    QWidget *m_sideBySideContainer = nullptr;
    QLabel *m_titlePaneA = nullptr;
    QLabel *m_titlePaneB = nullptr;
    QLabel *m_titlePaneDiff = nullptr;
    QLabel *m_paneA = nullptr;
    QLabel *m_paneB = nullptr;
    QLabel *m_diffPreview = nullptr;
    QPlainTextEdit *m_ip5Box = nullptr;

    AiConfig m_aiConfig;
    QString m_lastOutDir;
    ComparisonReport m_lastReport;
    std::atomic<bool> m_winBusy{false};
    std::atomic<bool> m_cancelWin{false};
    QPointer<QThread> m_winThread;
};

} // namespace wv
