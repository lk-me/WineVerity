#include "widgets/parity_compare_widget.h"

#include "i18n/i18n.h"
#include "util/qt_compat.h"
#include "widgets/apple_widgets.h"

#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QMessageBox>
#include <QMetaObject>
#include <QPixmap>
#include <QSplitter>
#include <QStandardPaths>
#include <QThread>
#include <QVBoxLayout>

#include <memory>

namespace wv {

namespace {

void setScaledPreviewPixmap(QLabel *lbl, const QString &path, const QString &emptyMsg) {
    if (!lbl) return;
    if (path.isEmpty() || !QFileInfo::exists(path)) {
        lbl->setPixmap(QPixmap());
        lbl->setText(emptyMsg);
        return;
    }
    const QPixmap pm(path);
    if (pm.isNull()) {
        lbl->setPixmap(QPixmap());
        lbl->setText(emptyMsg);
        return;
    }
    const QSize target = lbl->size().expandedTo(QSize(240, 140)) - QSize(8, 8);
    lbl->setText(QString());
    lbl->setPixmap(pm.scaled(target, Qt::KeepAspectRatio, Qt::SmoothTransformation));
}

} // namespace

ParityCompareWidget::ParityCompareWidget(QWidget *parent)
    : QWidget(parent) {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(2, 2, 2, 2);
    root->setSpacing(8);

    // 1. Top Run A / Run B / Compare Card
    auto *cfgCard = new AppleCard(this);
    auto *grid = new QGridLayout(cfgCard);
    grid->setContentsMargins(14, 12, 14, 12);
    grid->setHorizontalSpacing(8);
    grid->setVerticalSpacing(6);

    m_lblA = new QLabel(cfgCard);
    m_lblB = new QLabel(cfgCard);
    m_lblCases = new QLabel(cfgCard);
    m_editA = new QLineEdit(cfgCard);
    m_editB = new QLineEdit(cfgCard);
    m_editCases = new QLineEdit(cfgCard);
    m_btnBrowseA = new QPushButton(cfgCard);
    m_btnBrowseB = new QPushButton(cfgCard);
    m_btnCompare = new QPushButton(cfgCard);
    m_btnCompare->setObjectName(QStringLiteral("ApplePrimaryButton"));
    m_chkEnableIp5 = new QCheckBox(cfgCard);
    m_btnToggleWin = new QPushButton(cfgCard);
    m_btnToggleWin->setCheckable(true);

    grid->addWidget(m_lblA, 0, 0);
    grid->addWidget(m_editA, 0, 1);
    grid->addWidget(m_btnBrowseA, 0, 2);
    grid->addWidget(m_btnCompare, 0, 3, 2, 1);

    grid->addWidget(m_lblB, 1, 0);
    grid->addWidget(m_editB, 1, 1);
    grid->addWidget(m_btnBrowseB, 1, 2);

    grid->addWidget(m_lblCases, 2, 0);
    grid->addWidget(m_editCases, 2, 1);
    grid->addWidget(m_chkEnableIp5, 2, 2);
    grid->addWidget(m_btnToggleWin, 2, 3);
    grid->setColumnStretch(1, 1);
    root->addWidget(cfgCard);

    // 2. Collapsible M3 Windows VM / VNC Replay Panel (hidden by default to keep 1280x800 airy)
    auto *winCard = new AppleCard(this);
    m_winPanel = winCard;
    auto *wg = new QGridLayout(winCard);
    wg->setContentsMargins(14, 10, 14, 10);
    wg->setHorizontalSpacing(8);
    wg->setVerticalSpacing(6);

    m_lblWinAdapter = new QLabel(winCard);
    m_comboWinAdapter = new QComboBox(winCard);
    m_comboWinAdapter->addItem(QStringLiteral("DirectVNC (RFB)"), QStringLiteral("direct_vnc"));
    m_comboWinAdapter->addItem(QStringLiteral("QEMU (QMP + QGA + VNC)"), QStringLiteral("qemu"));
    m_comboWinAdapter->addItem(QStringLiteral("VirtualBox (VBoxManage + VNC)"), QStringLiteral("virtualbox"));
    m_comboWinAdapter->addItem(QStringLiteral("VMware (vmrun + VNC)"), QStringLiteral("vmware"));

    m_lblWinHost = new QLabel(winCard);
    m_editWinHost = new QLineEdit(QStringLiteral("127.0.0.1"), winCard);
    m_spinWinPort = new QSpinBox(winCard);
    m_spinWinPort->setRange(1, 65535);
    m_spinWinPort->setValue(5900);

    m_lblWinPwd = new QLabel(winCard);
    m_editWinPwd = new QLineEdit(winCard);
    m_editWinPwd->setEchoMode(QLineEdit::Password);

    m_lblWinVm = new QLabel(winCard);
    m_editWinVm = new QLineEdit(winCard);
    m_lblWinSnap = new QLabel(winCard);
    m_editWinSnap = new QLineEdit(winCard);
    m_lblWinQmp = new QLabel(winCard);
    m_editWinQmp = new QLineEdit(winCard);
    m_lblWinQga = new QLabel(winCard);
    m_editWinQga = new QLineEdit(winCard);

    m_btnWinPreflight = new QPushButton(winCard);
    m_btnWinReplay = new QPushButton(winCard);
    m_btnWinReplay->setObjectName(QStringLiteral("ApplePrimaryButton"));
    m_lblWinStatus = new QLabel(winCard);
    m_lblWinStatus->setWordWrap(true);

    wg->addWidget(m_lblWinAdapter, 0, 0);
    wg->addWidget(m_comboWinAdapter, 0, 1);
    wg->addWidget(m_lblWinHost, 0, 2);
    auto *hostPortBox = new QHBoxLayout();
    hostPortBox->setContentsMargins(0, 0, 0, 0);
    hostPortBox->setSpacing(4);
    hostPortBox->addWidget(m_editWinHost, 1);
    hostPortBox->addWidget(m_spinWinPort);
    wg->addLayout(hostPortBox, 0, 3);
    wg->addWidget(m_lblWinPwd, 0, 4);
    wg->addWidget(m_editWinPwd, 0, 5);

    wg->addWidget(m_lblWinVm, 1, 0);
    wg->addWidget(m_editWinVm, 1, 1);
    wg->addWidget(m_lblWinSnap, 1, 2);
    wg->addWidget(m_editWinSnap, 1, 3);
    wg->addWidget(m_btnWinPreflight, 1, 4);
    wg->addWidget(m_btnWinReplay, 1, 5);

    wg->addWidget(m_lblWinQmp, 2, 0);
    wg->addWidget(m_editWinQmp, 2, 1, 1, 2);
    wg->addWidget(m_lblWinQga, 2, 3);
    wg->addWidget(m_editWinQga, 2, 4, 1, 2);

    wg->addWidget(m_lblWinStatus, 3, 0, 1, 6);
    wg->setColumnStretch(1, 1);
    wg->setColumnStretch(3, 1);
    m_winPanel->setVisible(false);
    root->addWidget(winCard);

    // 3. Summary Banner
    m_summaryBanner = new QLabel(this);
    m_summaryBanner->setWordWrap(true);
    m_summaryBanner->setObjectName(QStringLiteral("AppleSummaryBanner"));
    root->addWidget(m_summaryBanner);

    // 4. Table + 3-Panel Side-by-Side Diff Viewer + IP-5 Advisory Box
    auto *splitter = new QSplitter(Qt::Vertical, this);
    auto *tableCard = new AppleCard(splitter);
    auto *tableLay = new QVBoxLayout(tableCard);
    tableLay->setContentsMargins(8, 8, 8, 8);
    m_table = new QTableWidget(0, 6, tableCard);
    m_table->setMinimumHeight(130);
    m_table->setAlternatingRowColors(true);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setSelectionMode(QAbstractItemView::SingleSelection);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->horizontalHeader()->setStretchLastSection(true);
    tableLay->addWidget(m_table);
    splitter->addWidget(tableCard);

    auto *diffCard = new AppleCard(splitter);
    auto *diffLay = new QVBoxLayout(diffCard);
    diffLay->setContentsMargins(10, 8, 10, 8);
    diffLay->setSpacing(6);

    auto *bar = new QHBoxLayout();
    m_lblDiffMode = new QLabel(diffCard);
    m_comboDiffMode = new QComboBox(diffCard);
    m_comboDiffMode->addItem(QString(), QStringLiteral("three_panel"));
    m_comboDiffMode->addItem(QString(), QStringLiteral("ab_side_by_side"));
    m_comboDiffMode->addItem(QString(), QStringLiteral("heatmap_only"));
    m_lblVisualMetrics = new QLabel(diffCard);
    m_lblVisualMetrics->setWordWrap(true);
    bar->addWidget(m_lblDiffMode);
    bar->addWidget(m_comboDiffMode);
    bar->addSpacing(8);
    bar->addWidget(m_lblVisualMetrics, 1);
    diffLay->addLayout(bar);

    m_sideBySideContainer = new QWidget(diffCard);
    auto *panesLay = new QHBoxLayout(m_sideBySideContainer);
    panesLay->setContentsMargins(0, 0, 0, 0);
    panesLay->setSpacing(8);

    auto makePane = [&](QLabel **titleOut, QLabel **imgOut) -> QWidget * {
        auto *w = new QWidget(m_sideBySideContainer);
        auto *vl = new QVBoxLayout(w);
        vl->setContentsMargins(0, 0, 0, 0);
        vl->setSpacing(3);
        auto *tl = new QLabel(w);
        tl->setAlignment(Qt::AlignCenter);
        tl->setStyleSheet(QStringLiteral("QLabel { font-weight: 600; font-size: 11px; }"));
        auto *il = new QLabel(w);
        il->setAlignment(Qt::AlignCenter);
        il->setMinimumHeight(110);
        il->setStyleSheet(QStringLiteral("QLabel { background: #161619; color: #AEAEB2; border-radius: 8px; padding: 4px; }"));
        vl->addWidget(tl);
        vl->addWidget(il, 1);
        *titleOut = tl;
        *imgOut = il;
        return w;
    };

    panesLay->addWidget(makePane(&m_titlePaneA, &m_paneA), 1);
    panesLay->addWidget(makePane(&m_titlePaneB, &m_paneB), 1);
    panesLay->addWidget(makePane(&m_titlePaneDiff, &m_diffPreview), 1);
    diffLay->addWidget(m_sideBySideContainer, 1);

    m_ip5Box = new QPlainTextEdit(diffCard);
    m_ip5Box->setReadOnly(true);
    m_ip5Box->setMaximumHeight(92);
    m_ip5Box->setVisible(false);
    diffLay->addWidget(m_ip5Box);

    splitter->addWidget(diffCard);
    splitter->setStretchFactor(0, 3);
    splitter->setStretchFactor(1, 3);
    splitter->setChildrenCollapsible(false);
    root->addWidget(splitter, 1);

    connect(m_btnBrowseA, &QPushButton::clicked, this, &ParityCompareWidget::onBrowseA);
    connect(m_btnBrowseB, &QPushButton::clicked, this, &ParityCompareWidget::onBrowseB);
    connect(m_btnCompare, &QPushButton::clicked, this, &ParityCompareWidget::onRunCompareClicked);
    connect(m_table, &QTableWidget::itemSelectionChanged, this, &ParityCompareWidget::onRowSelected);
    connect(m_comboDiffMode, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &ParityCompareWidget::onDiffModeChanged);
    connect(m_btnToggleWin, &QPushButton::clicked, this, &ParityCompareWidget::onToggleWindowsPanel);
    connect(m_comboWinAdapter, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &ParityCompareWidget::onWindowsAdapterChanged);
    connect(m_btnWinPreflight, &QPushButton::clicked, this, &ParityCompareWidget::onPreflightWindowsClicked);
    connect(m_btnWinReplay, &QPushButton::clicked, this, &ParityCompareWidget::onRunWindowsReplayClicked);
    connect(&I18n::instance(), &I18n::languageChanged, this, &ParityCompareWidget::retranslateUi);

    onWindowsAdapterChanged();
    retranslateUi();
}

ParityCompareWidget::~ParityCompareWidget() {
    m_cancelWin.store(true);
    if (m_winThread && m_winThread->isRunning()) {
        m_winThread->wait(3000);
    }
}

void ParityCompareWidget::setRunDirs(const QString &dirA, const QString &dirB) {
    m_editA->setText(dirA);
    m_editB->setText(dirB);
}

void ParityCompareWidget::setAiConfig(const AiConfig &cfg) {
    m_aiConfig = cfg;
}

WindowsTargetConfig ParityCompareWidget::currentWindowsConfig() const {
    WindowsTargetConfig cfg;
    parseWindowsAdapterType(m_comboWinAdapter->currentData().toString(), &cfg.adapterType);
    cfg.vncHost = m_editWinHost->text().trimmed();
    cfg.vncPort = static_cast<quint16>(m_spinWinPort->value());
    cfg.vncPassword = m_editWinPwd->text();
    cfg.vmIdentifier = m_editWinVm->text().trimmed();
    cfg.snapshotName = m_editWinSnap->text().trimmed();
    cfg.qmpEndpoint = m_editWinQmp->text().trimmed();
    cfg.qgaEndpoint = m_editWinQga->text().trimmed();
    return cfg;
}

void ParityCompareWidget::onBrowseA() {
    const QString d = QFileDialog::getExistingDirectory(this, trBi("选择运行记录 A 目录", "Select Run Report Directory A"));
    if (!d.isEmpty()) m_editA->setText(d);
}

void ParityCompareWidget::onBrowseB() {
    const QString d = QFileDialog::getExistingDirectory(this, trBi("选择运行记录 B 目录", "Select Run Report Directory B"));
    if (!d.isEmpty()) m_editB->setText(d);
}

void ParityCompareWidget::onToggleWindowsPanel() {
    m_winPanel->setVisible(m_btnToggleWin->isChecked());
}

void ParityCompareWidget::onWindowsAdapterChanged() {
    const QString mode = m_comboWinAdapter->currentData().toString();
    const bool isQemu = (mode == QLatin1String("qemu"));
    const bool isVmCli = (mode == QLatin1String("virtualbox") || mode == QLatin1String("vmware"));
    m_lblWinQmp->setVisible(isQemu);
    m_editWinQmp->setVisible(isQemu);
    m_lblWinQga->setVisible(isQemu);
    m_editWinQga->setVisible(isQemu);
    m_lblWinVm->setVisible(isVmCli);
    m_editWinVm->setVisible(isVmCli);
    m_lblWinSnap->setVisible(isQemu || isVmCli);
    m_editWinSnap->setVisible(isQemu || isVmCli);
}

void ParityCompareWidget::onPreflightWindowsClicked() {
    if (m_winBusy.exchange(true)) return;
    m_cancelWin.store(false);
    const WindowsTargetConfig cfg = currentWindowsConfig();
    m_lblWinStatus->setText(trBi("正在检测 Windows 目标连接与能力...", "Probing Windows target capabilities..."));
    m_btnWinPreflight->setEnabled(false);
    m_btnWinReplay->setEnabled(false);

    QPointer<ParityCompareWidget> self(this);
    QThread *th = QThread::create([self, cfg]() {
        auto adapter = createWindowsTargetAdapter(cfg);
        WindowsCapabilities caps;
        QString err;
        const bool ok = adapter->preflight(&caps, &err, self ? &self->m_cancelWin : nullptr);
        adapter->disconnect();
        const QString msg = ok
            ? QStringLiteral("[OK] %1").arg(caps.summary)
            : QStringLiteral("[BLOCKED] %1 (%2)").arg(caps.summary, err);
        if (!self) return;
        QMetaObject::invokeMethod(self, [self, msg]() {
            if (!self) return;
            self->m_lblWinStatus->setText(msg);
            self->m_btnWinPreflight->setEnabled(true);
            self->m_btnWinReplay->setEnabled(true);
            self->m_winBusy.store(false);
        }, Qt::QueuedConnection);
    });
    m_winThread = th;
    connect(th, &QThread::finished, th, &QObject::deleteLater);
    th->start();
}

void ParityCompareWidget::onRunWindowsReplayClicked() {
    const QString wineDir = m_editA->text().trimmed();
    if (wineDir.isEmpty()) {
        QMessageBox::warning(this, trBi("缺少 Wine 基准报告", "Missing Wine Baseline"),
                             trBi("请先在“基准运行 A 目录”选择一份 Wine 测试报告。",
                                  "Please select a Wine report directory in Baseline Run A first."));
        return;
    }
    if (m_winBusy.exchange(true)) return;
    m_cancelWin.store(false);

    WindowsReplayOptions wopts;
    wopts.sourceWineReportDir = wineDir;
    wopts.targetConfig = currentWindowsConfig();
    wopts.revertSnapshotBeforeRun = !wopts.targetConfig.snapshotName.isEmpty();
    const QString cmpBase = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)
                            + QStringLiteral("/WineVerity/comparisons");
    wopts.compareOutputDir = cmpBase + QLatin1Char('/') + QFileInfo(wineDir).fileName().left(24) + QStringLiteral("_vs_windows");
    for (const QString &cid : m_editCases->text().split(QLatin1Char(','), wv::kSkipEmptyParts)) {
        if (!cid.trimmed().isEmpty()) wopts.selectedCaseIds.append(cid.trimmed());
    }
    const bool useIp5 = m_chkEnableIp5->isChecked();
    AiConfig aiCfg = m_aiConfig;
    if (useIp5 && aiCfg.endpoint.isEmpty()) {
        AiConfig saved;
        if (AiConfig::loadFromFile(AiConfig::defaultConfigPath(), &saved)) aiCfg = saved;
    }

    m_btnWinPreflight->setEnabled(false);
    m_btnWinReplay->setEnabled(false);
    m_lblWinStatus->setText(trBi("正在执行 Windows VM / VNC 自动复测...", "Running Windows VM / VNC replay..."));

    QPointer<ParityCompareWidget> self(this);
    QThread *th = QThread::create([self, wopts, useIp5, aiCfg]() mutable {
        std::unique_ptr<AiGateway> gw;
        if (useIp5) {
            aiCfg.enabled = true;
            gw = std::make_unique<AiGateway>(aiCfg);
            wopts.aiGateway = gw.get();
        }
        wopts.cancelFlag = self ? &self->m_cancelWin : nullptr;
        wopts.progressCallback = [self](int pct, const QString &, const QString &msg) {
            if (!self) return;
            QMetaObject::invokeMethod(self, [self, pct, msg]() {
                if (!self) return;
                self->m_lblWinStatus->setText(QStringLiteral("[%1%] %2").arg(pct).arg(msg));
            }, Qt::QueuedConnection);
        };
        const WindowsReplayOutcome wout = WindowsReplayRunner::run(wopts);
        if (!self) return;
        QMetaObject::invokeMethod(self, [self, wout]() {
            if (!self) return;
            self->m_btnWinPreflight->setEnabled(true);
            self->m_btnWinReplay->setEnabled(true);
            self->m_winBusy.store(false);
            if (!wout.windowsReportDir.isEmpty()) {
                self->m_editB->setText(wout.windowsReportDir);
            }
            if (wout.comparisonExecuted) {
                self->m_lastOutDir = wout.comparisonDir;
                self->m_lastReport = wout.comparisonReport;
                self->populateComparisonUi();
                self->m_lblWinStatus->setText(trBi("Windows 复测与跨平台对比已完成：%1",
                                                   "Windows replay & comparison finished: %1").arg(wout.comparisonDir));
            } else {
                self->m_lblWinStatus->setText(trBi("Windows 复测未完成：%1",
                                                   "Windows replay failed: %1").arg(wout.errorMessage));
            }
        }, Qt::QueuedConnection);
    });
    m_winThread = th;
    connect(th, &QThread::finished, th, &QObject::deleteLater);
    th->start();
}

bool ParityCompareWidget::runComparisonNow(QString *errorOut, AiGateway *overrideGateway) {
    const QString a = m_editA->text().trimmed();
    const QString b = m_editB->text().trimmed();
    if (a.isEmpty() || b.isEmpty()) {
        if (errorOut) *errorOut = trBi("请先选择两份运行记录目录。", "Please select both run report directories.");
        return false;
    }

    const QString cmpBase = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)
                            + QStringLiteral("/WineVerity/comparisons");
    m_lastOutDir = cmpBase + QLatin1Char('/')
                   + QFileInfo(a).fileName().left(20) + QStringLiteral("_vs_")
                   + QFileInfo(b).fileName().left(20);

    QStringList selectedCases;
    if (m_editCases) {
        for (const QString &cid : m_editCases->text().split(QLatin1Char(','), wv::kSkipEmptyParts)) {
            const QString t = cid.trimmed();
            if (!t.isEmpty()) selectedCases.append(t);
        }
    }

    std::unique_ptr<AiGateway> ownedGw;
    AiGateway *gw = overrideGateway;
    if (!gw && m_chkEnableIp5 && m_chkEnableIp5->isChecked()) {
        AiConfig cfg = m_aiConfig;
        if (cfg.endpoint.isEmpty()) {
            AiConfig saved;
            if (AiConfig::loadFromFile(AiConfig::defaultConfigPath(), &saved)) cfg = saved;
        }
        if (!cfg.endpoint.isEmpty()) {
            cfg.enabled = true;
            ownedGw = std::make_unique<AiGateway>(cfg);
            gw = ownedGw.get();
        }
    }

    QString err;
    if (!ParityComparator::compareRuns(a, b, m_lastOutDir, &m_lastReport, &err, false, selectedCases, gw)) {
        if (errorOut) *errorOut = err;
        return false;
    }

    populateComparisonUi();
    return true;
}

void ParityCompareWidget::populateComparisonUi() {
    m_table->setRowCount(m_lastReport.cases.size());
    for (int i = 0; i < m_lastReport.cases.size(); ++i) {
        const auto &c = m_lastReport.cases[i];
        m_table->setItem(i, 0, new QTableWidgetItem(c.caseId));
        m_table->setItem(i, 1, new QTableWidgetItem(c.severity));
        m_table->setItem(i, 2, new QTableWidgetItem(c.statusA));
        m_table->setItem(i, 3, new QTableWidgetItem(c.statusB));
        m_table->setItem(i, 4, new QTableWidgetItem(c.classification));
        const QString vis = c.visualComparable
            ? QStringLiteral("SSIM=%1 (diff %2%, dHash=%3)")
                  .arg(c.visualSsim, 0, 'f', 4)
                  .arg(c.visualDiffRatio * 100.0, 0, 'f', 2)
                  .arg(c.visualHamming)
            : (c.visualNonComparableReason.isEmpty() ? QStringLiteral("-") : c.visualNonComparableReason);
        m_table->setItem(i, 5, new QTableWidgetItem(vis));
    }
    m_table->resizeColumnsToContents();

    if (!m_lastReport.aiDiffAnalysis.isEmpty()) {
        const QJsonObject &ai = m_lastReport.aiDiffAnalysis;
        QStringList lines;
        lines << trBi("【IP-5 AI 跨平台差异分析 · 仅供参考，不改变确定性判定】模型: %1 | 视觉: %2 | 用例: %3",
                      "[IP-5 AI Cross-Platform Diff · Advisory Only] Model: %1 | Vision: %2 | Case: %3")
                     .arg(ai.value(QLatin1String("model_used")).toString(QStringLiteral("-")),
                          ai.value(QLatin1String("used_vision")).toBool() ? QStringLiteral("ON") : QStringLiteral("OFF"),
                          ai.value(QLatin1String("analyzed_case_id")).toString(QStringLiteral("OVERALL")));
        lines << ai.value(QLatin1String("summary")).toString();
        auto addList = [&](const QString &hdr, const QString &key) {
            const QJsonArray arr = ai.value(key).toArray();
            if (arr.isEmpty()) return;
            QStringList items;
            for (const QJsonValue &v : arr) items.append(v.toString());
            lines << QStringLiteral("• %1: %2").arg(hdr, items.join(QStringLiteral(" ; ")));
        };
        addList(trBi("环境差异", "Env Diffs"), QStringLiteral("environment_differences"));
        addList(trBi("视觉/排版差异", "Layout Diffs"), QStringLiteral("layout_differences"));
        addList(trBi("疑似兼容差距", "Compat Gaps"), QStringLiteral("suspected_compat_gaps"));
        addList(trBi("建议核查", "Next Checks"), QStringLiteral("recommended_checks"));
        m_ip5Box->setPlainText(lines.join(QLatin1Char('\n')));
        m_ip5Box->setVisible(true);
    } else {
        m_ip5Box->clear();
        m_ip5Box->setVisible(false);
    }

    retranslateUi();
    if (!m_lastReport.cases.isEmpty()) {
        m_table->selectRow(0);
        updateVisualPanelsForRow(0);
    }
}

void ParityCompareWidget::onRunCompareClicked() {
    QString err;
    if (!runComparisonNow(&err)) {
        QMessageBox::warning(this, trBi("对比失败", "Comparison Failed"), err);
    }
}

void ParityCompareWidget::onRowSelected() {
    updateVisualPanelsForRow(m_table->currentRow());
}

void ParityCompareWidget::onDiffModeChanged() {
    const QString mode = m_comboDiffMode->currentData().toString();
    const bool showAB = (mode == QLatin1String("three_panel") || mode == QLatin1String("ab_side_by_side"));
    const bool showDiff = (mode == QLatin1String("three_panel") || mode == QLatin1String("heatmap_only"));
    if (m_paneA && m_paneA->parentWidget()) m_paneA->parentWidget()->setVisible(showAB);
    if (m_paneB && m_paneB->parentWidget()) m_paneB->parentWidget()->setVisible(showAB);
    if (m_diffPreview && m_diffPreview->parentWidget()) m_diffPreview->parentWidget()->setVisible(showDiff);
    updateVisualPanelsForRow(m_table->currentRow());
}

void ParityCompareWidget::updateVisualPanelsForRow(int row) {
    if (row < 0 || row >= m_lastReport.cases.size()) return;
    const auto &c = m_lastReport.cases[row];

    if (c.visualComparable) {
        m_lblVisualMetrics->setText(
            trBi("用例 %1 | SSIM=%2 | 像素差异=%3% | 感知哈希距离=%4",
                 "Case %1 | SSIM=%2 | Pixel Diff=%3% | pHash Dist=%4")
                .arg(c.caseId)
                .arg(c.visualSsim, 0, 'f', 4)
                .arg(c.visualDiffRatio * 100.0, 0, 'f', 2)
                .arg(c.visualHamming));
    } else {
        m_lblVisualMetrics->setText(
            trBi("用例 %1 | 视觉对比：%2", "Case %1 | Visual: %2")
                .arg(c.caseId, c.visualNonComparableReason.isEmpty() ? QStringLiteral("N/A") : c.visualNonComparableReason));
    }

    setScaledPreviewPixmap(m_paneA, c.screenshotAPath, trBi("运行 A 无截图", "No Run A screenshot"));
    setScaledPreviewPixmap(m_paneB, c.screenshotBPath, trBi("运行 B 无截图", "No Run B screenshot"));
    const QString diffAbs = c.diffImageRelPath.isEmpty() ? QString() : (m_lastOutDir + QLatin1Char('/') + c.diffImageRelPath);
    setScaledPreviewPixmap(m_diffPreview, diffAbs, trBi("无视觉差异热力图", "No diff heatmap"));
}

void ParityCompareWidget::retranslateUi() {
    m_lblA->setText(trBi("基准运行 A：", "Baseline Run A:"));
    m_lblB->setText(trBi("对比运行 B：", "Compare Run B:"));
    m_lblCases->setText(trBi("限定用例：", "Scope Cases:"));
    m_editCases->setPlaceholderText(trBi("可选：逗号分隔用例 ID（如 TC-UTL-004），留空对比全部",
                                         "Optional: comma-separated case IDs (e.g. TC-UTL-004), empty = all"));
    m_btnBrowseA->setText(trBi("浏览...", "Browse..."));
    m_btnBrowseB->setText(trBi("浏览...", "Browse..."));
    m_btnCompare->setText(trBi("执行对比 Diff", "Run Parity Diff"));
    m_chkEnableIp5->setText(trBi("启用 IP-5 AI 解释", "Enable IP-5 AI Diff"));
    m_btnToggleWin->setText(trBi("Windows VM / VNC 复测...", "Windows VM / VNC Replay..."));

    m_lblWinAdapter->setText(trBi("目标适配器：", "Adapter:"));
    m_lblWinHost->setText(trBi("VNC 地址：", "VNC Host:"));
    m_lblWinPwd->setText(trBi("VNC 密码：", "VNC Password:"));
    m_lblWinVm->setText(trBi("VM 名称/.vmx：", "VM / .vmx:"));
    m_lblWinSnap->setText(trBi("快照名：", "Snapshot:"));
    m_lblWinQmp->setText(trBi("QMP 端点：", "QMP Socket:"));
    m_lblWinQga->setText(trBi("QGA 端点：", "QGA Socket:"));
    m_editWinQmp->setPlaceholderText(QStringLiteral("/tmp/qemu-qmp.sock or tcp:127.0.0.1:4444"));
    m_editWinQga->setPlaceholderText(QStringLiteral("/tmp/qemu-qga.sock or tcp:127.0.0.1:4445"));
    m_btnWinPreflight->setText(trBi("连接预检", "Preflight"));
    m_btnWinReplay->setText(trBi("执行 Windows 复测并对比", "Replay & Compare"));

    m_lblDiffMode->setText(trBi("视图模式：", "Diff View:"));
    m_comboDiffMode->setItemText(0, trBi("三联并排 (A | B | 热力图)", "3-Panel (A | B | Diff)"));
    m_comboDiffMode->setItemText(1, trBi("左右对比 (A | B)", "Side-by-Side (A | B)"));
    m_comboDiffMode->setItemText(2, trBi("仅差异热力图", "Diff Heatmap Only"));

    const QString platA = m_lastReport.platformA.isEmpty() ? QStringLiteral("Run A") : m_lastReport.platformA;
    const QString platB = m_lastReport.platformB.isEmpty() ? QStringLiteral("Run B") : m_lastReport.platformB;
    m_titlePaneA->setText(trBi("运行 A (%1)", "Run A (%1)").arg(platA));
    m_titlePaneB->setText(trBi("运行 B (%1)", "Run B (%1)").arg(platB));
    m_titlePaneDiff->setText(trBi("像素差异热力图", "Visual Diff Heatmap"));

    m_table->setHorizontalHeaderLabels({
        trBi("用例 ID", "Case ID"),
        trBi("等级", "Severity"),
        trBi("运行 A", "Run A"),
        trBi("运行 B", "Run B"),
        trBi("对比分类", "Classification"),
        trBi("视觉相似度", "Visual SSIM"),
    });

    if (m_lastReport.runIdA.isEmpty()) {
        m_summaryBanner->setText(trBi("请选择两份 Wine 或 Windows 归档目录执行对比，或展开“Windows VM / VNC 复测”直接连接 Windows 虚拟机复测。",
                                      "Select two archived Wine/Windows report directories, or expand 'Windows VM / VNC Replay' to replay directly against a Windows VM."));
        m_paneA->setText(trBi("运行 A 关键帧", "Run A Keyframe"));
        m_paneB->setText(trBi("运行 B 关键帧", "Run B Keyframe"));
        m_diffPreview->setText(trBi("选择含截图的对比行以查看三联差异图",
                                    "Select a case row with screenshots to inspect the side-by-side visual diff"));
    } else {
        const QString gateTag = m_lastReport.regressionGatePassed
            ? trBi("通过放行 (PASS)", "PASSED")
            : trBi("拦截放行 (BLOCKED)", "BLOCKED");
        const QString commonFails = m_lastReport.commonFailCaseIds.isEmpty()
            ? trBi("无", "None")
            : m_lastReport.commonFailCaseIds.join(QStringLiteral(", "));
        const QString modeTag = m_lastReport.crossPlatformMode
            ? QStringLiteral(" [%1 vs %2]").arg(m_lastReport.platformA, m_lastReport.platformB)
            : QString();
        m_summaryBanner->setText(
            trBi("发布门禁: %1%2 | 功能可比: %3 | 视觉可比: %4 | 性能可比: %5 | 首个分歧: %6 | 共同失败: %7\n说明: %8",
                 "Release Gate: %1%2 | Functional: %3 | Visual: %4 | Perf: %5 | First Divergence: %6 | Common Fails: %7\nNote: %8")
                .arg(gateTag, modeTag,
                     m_lastReport.functionalComparable ? QStringLiteral("YES") : QStringLiteral("NO"),
                     m_lastReport.visualComparable ? QStringLiteral("YES") : QStringLiteral("NO"),
                     m_lastReport.performanceComparable ? QStringLiteral("YES") : QStringLiteral("NO"),
                     m_lastReport.firstDivergenceCaseId.isEmpty() ? trBi("无", "None") : m_lastReport.firstDivergenceDetail,
                     commonFails,
                     m_lastReport.attributionNote));
    }
}

} // namespace wv
