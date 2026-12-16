#include "main_window.h"

#include "analyzer/package_analyzer.h"
#include "arch/arch_probe.h"
#include "display/xephyr_display_driver.h"
#include "display/xvfb_display_driver.h"
#include "engine/vnc_takeover.h"
#include "i18n/i18n.h"
#include "plan/plan_compiler.h"
#include "report/report_writer.h"

#include <QApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonDocument>
#include <QMessageBox>
#include <QSpinBox>
#include <QStatusBar>
#include <QThread>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrent>

namespace wv {

MainWindow::MainWindow(const QString &profilesDir, QWidget *parent)
    : QMainWindow(parent)
    , m_profilesDir(profilesDir) {
    if (m_profilesDir.isEmpty()) {
        const QStringList candidates = {
            QCoreApplication::applicationDirPath() + QStringLiteral("/../share/wineverity/profiles"),
            QDir::currentPath() + QStringLiteral("/profiles"),
            QStringLiteral(WV_GUI_DEFAULT_PROFILES_DIR),
        };
        for (const QString &c : candidates) {
            if (QFileInfo(c + QStringLiteral("/baseline_l0.json")).isFile()
                && QFileInfo(c + QStringLiteral("/action_registry.json")).isFile()) {
                m_profilesDir = c;
                break;
            }
        }
    }

    setupUi();
    connect(&I18n::instance(), &I18n::languageChanged, this, &MainWindow::retranslateUi);
    connect(&m_runWatcher, &QFutureWatcher<RunOutcome>::finished, this, &MainWindow::onRunFinished);
    retranslateUi();
}

MainWindow::~MainWindow() {
    m_closing = true;
    ++m_activeRunGen;
    m_cancelFlag.store(true);
    if (m_runWatcher.isRunning()) {
        m_runWatcher.waitForFinished();
    }
}

void MainWindow::closeEvent(QCloseEvent *event) {
    m_closing = true;
    ++m_activeRunGen;
    m_cancelFlag.store(true);
    if (m_runWatcher.isRunning()) {
        m_runWatcher.waitForFinished();
    }
    setRunningState(false);
    QMainWindow::closeEvent(event);
}

void MainWindow::setDisplayFactoryForTesting(TestRunner::DisplayFactory factory) {
    m_testDisplayFactory = std::move(factory);
}

void MainWindow::setAiTransportFactoryForTesting(RunOptions::AiTransportFactory factory) {
    m_testAiTransportFactory = std::move(factory);
}

void MainWindow::setControlProbeFactoryForTesting(RunOptions::ControlProbeFactory factory) {
    m_testControlProbeFactory = std::move(factory);
}

void MainWindow::setTakeoverCallbackForTesting(RunOptions::TakeoverCallback cb) {
    m_testTakeoverCallback = std::move(cb);
}

void MainWindow::setReportBaseDirForTesting(const QString &dir) {
    m_reportBaseDirOverride = dir;
}

bool MainWindow::applyCaseUpdateForGeneration(quint64 runGen, const CaseResult &cr) {
    if (m_closing || runGen != m_activeRunGen) {
        return false;
    }
    m_treeModel->upsertCaseResult(cr);
    m_treeView->expandAll();
    return true;
}

void MainWindow::setupUi() {
    resize(1240, 820);
    auto *central = new QWidget(this);
    auto *root = new QVBoxLayout(central);
    root->setContentsMargins(10, 8, 10, 8);
    root->setSpacing(8);

    // 1. Top title + language switcher bar
    auto *topBar = new QHBoxLayout();
    m_lblHeaderTitle = new QLabel(central);
    m_lblHeaderTitle->setStyleSheet(QStringLiteral("font-size: 16px; font-weight: 700; color: #0f172a;"));
    topBar->addWidget(m_lblHeaderTitle);
    topBar->addStretch(1);

    m_btnHostEnv = new QPushButton(central);
    m_lblLanguage = new QLabel(central);
    m_comboLang = new QComboBox(central);
    m_comboLang->addItem(QStringLiteral("简体中文"), QStringLiteral("zh_CN"));
    m_comboLang->addItem(QStringLiteral("English"), QStringLiteral("en_US"));
    m_comboLang->setCurrentIndex(I18n::instance().isChinese() ? 0 : 1);

    topBar->addWidget(m_btnHostEnv);
    topBar->addSpacing(10);
    topBar->addWidget(m_lblLanguage);
    topBar->addWidget(m_comboLang);
    root->addLayout(topBar);

    // 2. Task configuration panel
    auto *cfgBox = new QGroupBox(central);
    auto *cfgGrid = new QGridLayout(cfgBox);
    cfgGrid->setHorizontalSpacing(8);
    cfgGrid->setVerticalSpacing(6);

    m_lblInput = new QLabel(cfgBox);
    m_editInput = new QLineEdit(cfgBox);
    m_btnBrowse = new QPushButton(cfgBox);
    m_btnAnalyze = new QPushButton(cfgBox);

    cfgGrid->addWidget(m_lblInput, 0, 0);
    cfgGrid->addWidget(m_editInput, 0, 1, 1, 4);
    cfgGrid->addWidget(m_btnBrowse, 0, 5);
    cfgGrid->addWidget(m_btnAnalyze, 0, 6);

    m_lblEntry = new QLabel(cfgBox);
    m_comboEntry = new QComboBox(cfgBox);
    m_lblProfile = new QLabel(cfgBox);
    m_comboProfile = new QComboBox(cfgBox);
    m_lblLogin = new QLabel(cfgBox);
    m_comboLogin = new QComboBox(cfgBox);

    cfgGrid->addWidget(m_lblEntry, 1, 0);
    cfgGrid->addWidget(m_comboEntry, 1, 1, 1, 2);
    cfgGrid->addWidget(m_lblProfile, 1, 3);
    cfgGrid->addWidget(m_comboProfile, 1, 4);
    cfgGrid->addWidget(m_lblLogin, 1, 5);
    cfgGrid->addWidget(m_comboLogin, 1, 6);

    m_lblDisplay = new QLabel(cfgBox);
    m_comboDisplay = new QComboBox(cfgBox);
    m_lblIntensity = new QLabel(cfgBox);
    m_comboIntensity = new QComboBox(cfgBox);
    m_chkAiEnabled = new QCheckBox(cfgBox);
    m_btnAiConfig = new QPushButton(cfgBox);
    m_chkAutoDeleteSandbox = new QCheckBox(cfgBox);
    m_chkAutoDeleteSandbox->setChecked(true); // Default delete temp sandbox per spec

    cfgGrid->addWidget(m_lblDisplay, 2, 0);
    cfgGrid->addWidget(m_comboDisplay, 2, 1);
    cfgGrid->addWidget(m_lblIntensity, 2, 2);
    cfgGrid->addWidget(m_comboIntensity, 2, 3);
    auto *aiRow = new QHBoxLayout();
    aiRow->setContentsMargins(0, 0, 0, 0);
    aiRow->addWidget(m_chkAiEnabled);
    aiRow->addWidget(m_btnAiConfig);
    cfgGrid->addLayout(aiRow, 2, 4);
    cfgGrid->addWidget(m_chkAutoDeleteSandbox, 2, 5, 1, 2);

    auto *actionRow = new QHBoxLayout();
    m_btnStart = new QPushButton(cfgBox);
    m_btnStart->setStyleSheet(QStringLiteral("QPushButton { background: #2563eb; color: white; font-weight: 600; padding: 6px 16px; border-radius: 4px; } QPushButton:disabled { background: #94a3b8; }"));
    m_btnCancel = new QPushButton(cfgBox);
    m_btnCancel->setEnabled(false);
    m_btnExportMd = new QPushButton(cfgBox);
    m_btnExportMd->setEnabled(false);
    m_lblConstraintHint = new QLabel(cfgBox);
    m_lblConstraintHint->setStyleSheet(QStringLiteral("color: #b45309; font-weight: 600;"));

    actionRow->addWidget(m_btnStart);
    actionRow->addWidget(m_btnCancel);
    actionRow->addWidget(m_btnExportMd);
    actionRow->addSpacing(12);
    actionRow->addWidget(m_lblConstraintHint, 1);
    cfgGrid->addLayout(actionRow, 3, 0, 1, 7);

    root->addWidget(cfgBox);

    // 3. Immutable summary banner (reflects full plan denominators regardless of view filters)
    m_summaryLabel = new QLabel(central);
    m_summaryLabel->setStyleSheet(
        QStringLiteral("QLabel { background: #eff6ff; border: 1px solid #bfdbfe; border-radius: 4px; padding: 6px 10px; font-weight: 600; color: #1e3a8a; }"));
    root->addWidget(m_summaryLabel);

    // 4. Main workspace tabs
    m_tabs = new QTabWidget(central);

    // Tab 1: Test Cases Tree Table + Filter Toolbar
    auto *casesTab = new QWidget(m_tabs);
    auto *casesLayout = new QVBoxLayout(casesTab);
    casesLayout->setContentsMargins(6, 6, 6, 6);

    auto *filterRow = new QHBoxLayout();
    m_lblFilterSev = new QLabel(casesTab);
    m_comboFilterSev = new QComboBox(casesTab);
    m_lblFilterCat = new QLabel(casesTab);
    m_comboFilterCat = new QComboBox(casesTab);
    m_lblFilterStatus = new QLabel(casesTab);
    m_comboFilterStatus = new QComboBox(casesTab);
    m_chkRequiredOnly = new QCheckBox(casesTab);
    m_editSearch = new QLineEdit(casesTab);

    filterRow->addWidget(m_lblFilterSev);
    filterRow->addWidget(m_comboFilterSev);
    filterRow->addWidget(m_lblFilterCat);
    filterRow->addWidget(m_comboFilterCat);
    filterRow->addWidget(m_lblFilterStatus);
    filterRow->addWidget(m_comboFilterStatus);
    filterRow->addWidget(m_chkRequiredOnly);
    filterRow->addWidget(m_editSearch, 1);
    casesLayout->addLayout(filterRow);

    m_treeModel = new CaseTreeModel(this);
    m_filterProxy = new CaseFilterProxyModel(this);
    m_filterProxy->setSourceModel(m_treeModel);

    m_treeView = new QTreeView(casesTab);
    m_treeView->setModel(m_filterProxy);
    m_treeView->setAlternatingRowColors(true);
    m_treeView->setUniformRowHeights(true);
    m_treeView->setSortingEnabled(false);
    m_treeView->header()->setSectionResizeMode(CaseTreeModel::ColId, QHeaderView::ResizeToContents);
    m_treeView->header()->setSectionResizeMode(CaseTreeModel::ColName, QHeaderView::Stretch);
    m_treeView->header()->setSectionResizeMode(CaseTreeModel::ColSeverity, QHeaderView::ResizeToContents);
    m_treeView->header()->setSectionResizeMode(CaseTreeModel::ColStatus, QHeaderView::ResizeToContents);
    casesLayout->addWidget(m_treeView, 1);

    // Tab 2: Live HUD Monitor
    m_hudWidget = new HudPreviewWidget(m_tabs);

    // Tab 3: Standard Markdown Report
    m_reportView = new QPlainTextEdit(m_tabs);
    m_reportView->setReadOnly(true);

    // Tab 4: Cross-Environment Parity Compare
    m_parityWidget = new ParityCompareWidget(m_tabs);

    m_tabs->addTab(casesTab, QString());
    m_tabs->addTab(m_hudWidget, QString());
    m_tabs->addTab(m_reportView, QString());
    m_tabs->addTab(m_parityWidget, QString());
    root->addWidget(m_tabs, 1);

    setCentralWidget(central);

    // Wire signals
    connect(m_comboLang, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &MainWindow::onLanguageComboChanged);
    connect(m_btnHostEnv, &QPushButton::clicked, this, &MainWindow::onShowHostEnvClicked);
    connect(m_btnBrowse, &QPushButton::clicked, this, &MainWindow::onBrowseInput);
    connect(m_btnAnalyze, &QPushButton::clicked, this, &MainWindow::onAnalyzeClicked);
    connect(m_editInput, &QLineEdit::textChanged, this, [this](const QString &) { updateStartButtonState(); });
    connect(m_comboEntry, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &MainWindow::onEntryChanged);
    connect(m_comboProfile, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) { rebuildPlanPreview(); });
    connect(m_comboLogin, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) { rebuildPlanPreview(); });
    connect(m_comboIntensity, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) { onIntensityOrAiChanged(); });
    connect(m_chkAiEnabled, &QCheckBox::toggled, this, [this](bool) { onIntensityOrAiChanged(); });
    connect(m_btnAiConfig, &QPushButton::clicked, this, &MainWindow::onConfigureAiClicked);
    connect(m_btnStart, &QPushButton::clicked, this, &MainWindow::onStartTestClicked);
    connect(m_btnCancel, &QPushButton::clicked, this, &MainWindow::onCancelTestClicked);
    connect(m_btnExportMd, &QPushButton::clicked, this, &MainWindow::onExportMarkdownClicked);

    connect(m_comboFilterSev, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) { onFiltersChanged(); });
    connect(m_comboFilterCat, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) { onFiltersChanged(); });
    connect(m_comboFilterStatus, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) { onFiltersChanged(); });
    connect(m_chkRequiredOnly, &QCheckBox::toggled, this, [this](bool) { onFiltersChanged(); });
    connect(m_editSearch, &QLineEdit::textChanged, this, [this](const QString &) { onFiltersChanged(); });
}

void MainWindow::retranslateUi() {
    setWindowTitle(trBi("WineVerity — Wine 应用自动化验证工作台", "WineVerity — Wine Application Verification Workbench"));
    m_lblHeaderTitle->setText(trBi("WineVerity 自动化验证与跨环境对比工作台", "WineVerity Automated Verification & Parity Workbench"));
    m_btnHostEnv->setText(trBi("环境指纹", "Host Fingerprint"));
    m_lblLanguage->setText(trBi("语言:", "Language:"));

    m_lblInput->setText(trBi("安装包 / 入口:", "Package / Entry:"));
    m_editInput->setPlaceholderText(trBi("选择 .deb、.desktop、.sh 或 .exe 文件...", "Select a .deb, .desktop, .sh, or .exe file..."));
    m_btnBrowse->setText(trBi("浏览...", "Browse..."));
    m_btnAnalyze->setText(trBi("静态分析", "Analyze"));

    m_lblEntry->setText(trBi("启动入口:", "Entry:"));
    m_lblProfile->setText(trBi("测试框架:", "Profile:"));
    m_lblLogin->setText(trBi("登录策略:", "Login Policy:"));
    m_lblDisplay->setText(trBi("显示模式:", "Display:"));
    m_lblIntensity->setText(trBi("测试强度:", "Intensity:"));
    m_chkAiEnabled->setText(trBi("启用 AI 网关 (IP-1..IP-6)", "Enable AI Gateway (IP-1..IP-6)"));
    m_btnAiConfig->setText(trBi("AI 配置...", "AI Config..."));
    m_chkAutoDeleteSandbox->setText(trBi("测试后删除临时沙箱（默认）", "Delete temp sandbox after run (default)"));

    m_btnStart->setText(trBi("开始测试", "Start Test"));
    m_btnCancel->setText(trBi("取消测试", "Cancel"));
    m_btnExportMd->setText(trBi("导出 Markdown 报告", "Export Markdown"));

    // Preserve current combobox data values across retranslation
    auto repopulateCombo = [](QComboBox *cb, const QList<QPair<QString, QVariant>> &items) {
        const QVariant prev = cb->currentData();
        const QSignalBlocker blocker(cb);
        cb->clear();
        int restoreIdx = 0;
        for (int i = 0; i < items.size(); ++i) {
            cb->addItem(items[i].first, items[i].second);
            if (prev.isValid() && items[i].second == prev) restoreIdx = i;
        }
        cb->setCurrentIndex(restoreIdx);
    };

    repopulateCombo(m_comboProfile, {
        {trBi("自动匹配", "Auto Classify"), QString()},
        {trBi("办公文档类 (PROFILE_OFFICE)", "Office Suite (PROFILE_OFFICE)"), QStringLiteral("PROFILE_OFFICE")},
        {trBi("网络浏览器类 (PROFILE_BROWSER_NET)", "Browser / Network (PROFILE_BROWSER_NET)"), QStringLiteral("PROFILE_BROWSER_NET")},
        {trBi("后台服务与托盘 (PROFILE_SERVICE_DAEMON)", "Service / Tray (PROFILE_SERVICE_DAEMON)"), QStringLiteral("PROFILE_SERVICE_DAEMON")},
        {trBi("单机工具类 (PROFILE_UTILITY_TOOL)", "Utility Tool (PROFILE_UTILITY_TOOL)"), QStringLiteral("PROFILE_UTILITY_TOOL")},
        {trBi("IM 协同登录类 (PROFILE_IM_COLLAB)", "IM / Collaboration (PROFILE_IM_COLLAB)"), QStringLiteral("PROFILE_IM_COLLAB")},
        {trBi("多媒体与图形 (PROFILE_MEDIA_GRAPHICS)", "Media / Graphics (PROFILE_MEDIA_GRAPHICS)"), QStringLiteral("PROFILE_MEDIA_GRAPHICS")},
    });

    repopulateCombo(m_comboLogin, {
        {trBi("跳过登录（默认）", "Skip Login (Default)"), QStringLiteral("skip")},
        {trBi("人工接管登录 (M2)", "Manual Takeover (M2)"), QStringLiteral("manual_takeover")},
    });

    repopulateCombo(m_comboDisplay, {
        {trBi("后台隐藏 (Xvfb)", "Headless Background (Xvfb)"), QStringLiteral("xvfb")},
        {trBi("前台可视化 (Xephyr + HUD)", "Foreground Visual (Xephyr + HUD)"), QStringLiteral("xephyr")},
    });

    repopulateCombo(m_comboIntensity, {
        {trBi("低强度 (LOW · 固定框架)", "LOW (Fixed Profiles)"), static_cast<int>(Intensity::Low)},
        {trBi("高强度 (HIGH · 必选 AI)", "HIGH (Requires AI)"), static_cast<int>(Intensity::High)},
    });

    m_lblFilterSev->setText(trBi("严重程度:", "Severity:"));
    repopulateCombo(m_comboFilterSev, {
        {trBi("全部等级", "All Severities"), -1},
        {I18n::instance().severityName(Severity::P0), static_cast<int>(Severity::P0)},
        {I18n::instance().severityName(Severity::P1), static_cast<int>(Severity::P1)},
        {I18n::instance().severityName(Severity::P2), static_cast<int>(Severity::P2)},
        {I18n::instance().severityName(Severity::P3), static_cast<int>(Severity::P3)},
    });

    m_lblFilterCat->setText(trBi("功能分类:", "Category:"));
    repopulateCombo(m_comboFilterCat, {
        {trBi("全部分类", "All Categories"), -1},
        {I18n::instance().categoryName(CategoryId::Lifecycle), static_cast<int>(CategoryId::Lifecycle)},
        {I18n::instance().categoryName(CategoryId::Interaction), static_cast<int>(CategoryId::Interaction)},
        {I18n::instance().categoryName(CategoryId::Network), static_cast<int>(CategoryId::Network)},
        {I18n::instance().categoryName(CategoryId::Render), static_cast<int>(CategoryId::Render)},
        {I18n::instance().categoryName(CategoryId::Service), static_cast<int>(CategoryId::Service)},
        {I18n::instance().categoryName(CategoryId::Stress), static_cast<int>(CategoryId::Stress)},
    });

    m_lblFilterStatus->setText(trBi("状态:", "Status:"));
    repopulateCombo(m_comboFilterStatus, {
        {trBi("全部状态", "All Statuses"), -1},
        {trBi("待执行", "Pending"), -2},
        {I18n::instance().statusName(CaseStatus::Pass), static_cast<int>(CaseStatus::Pass)},
        {I18n::instance().statusName(CaseStatus::Fail), static_cast<int>(CaseStatus::Fail)},
        {I18n::instance().statusName(CaseStatus::Blocked), static_cast<int>(CaseStatus::Blocked)},
        {I18n::instance().statusName(CaseStatus::Skip), static_cast<int>(CaseStatus::Skip)},
        {I18n::instance().statusName(CaseStatus::NotApplicable), static_cast<int>(CaseStatus::NotApplicable)},
    });

    m_chkRequiredOnly->setText(trBi("仅看必测", "Required Only"));
    m_editSearch->setPlaceholderText(trBi("搜索用例 ID / 名称 / 原因码...", "Filter by Case ID / name / reason..."));

    m_tabs->setTabText(0, trBi("测试用例与分级树表", "Test Cases & Severity Tree"));
    m_tabs->setTabText(1, trBi("实时可视监控 (HUD)", "Live Visual Monitor (HUD)"));
    m_tabs->setTabText(2, trBi("Markdown 报告预览", "Markdown Report"));
    m_tabs->setTabText(3, trBi("跨环境对比 (Parity Diff)", "Cross-Env Parity Diff"));

    onIntensityOrAiChanged();
    updateSummaryBanner();
}

void MainWindow::onLanguageComboChanged(int index) {
    const QString code = m_comboLang->itemData(index).toString();
    I18n::instance().setLanguageByCode(code);
}

void MainWindow::onBrowseInput() {
    const QString path = QFileDialog::getOpenFileName(
        this,
        trBi("选择被测安装包或入口", "Select Package or Entry"),
        QString(),
        trBi("支持的文件 (*.deb *.desktop *.sh *.exe);;所有文件 (*)", "Supported Files (*.deb *.desktop *.sh *.exe);;All Files (*)"));
    if (!path.isEmpty()) {
        m_editInput->setText(path);
        QString err;
        if (!analyzeInputPath(path, &err)) {
            QMessageBox::warning(this, trBi("静态分析失败", "Static Analysis Failed"), err);
        }
    }
}

void MainWindow::onAnalyzeClicked() {
    QString err;
    if (!analyzeInputPath(m_editInput->text().trimmed(), &err)) {
        QMessageBox::warning(this, trBi("静态分析失败", "Static Analysis Failed"), err);
    }
}

bool MainWindow::analyzeInputPath(const QString &path, QString *errorOut) {
    if (errorOut) errorOut->clear();
    const QString trimmed = path.trimmed();
    auto resetInvalidAnalysis = [&]() {
        m_analyzedInputPath.clear();
        m_manifest = AppManifest{};
        m_previewPlan = TestPlan{};
        m_planValid = false;
        m_planErrorHint.clear();
        m_hasOutcome = false;
        m_btnExportMd->setEnabled(false);
        {
            const QSignalBlocker blocker(m_comboEntry);
            m_comboEntry->clear();
        }
        m_treeModel->clear();
        updateSummaryBanner();
        updateStartButtonState();
    };

    if (trimmed.isEmpty()) {
        resetInvalidAnalysis();
        if (errorOut) *errorOut = trBi("请先指定被测 .deb 或程序入口路径。", "Please specify a .deb or entry path first.");
        return false;
    }
    m_editInput->setText(trimmed);

    AppManifest manifest;
    QString err;
    if (!PackageAnalyzer::analyze(trimmed, &manifest, &err)) {
        resetInvalidAnalysis();
        m_planErrorHint = err;
        updateStartButtonState();
        if (errorOut) *errorOut = err;
        return false;
    }

    m_manifest = manifest;
    m_analyzedInputPath = trimmed;
    ++m_activeRunGen;
    m_hasOutcome = false;
    m_btnExportMd->setEnabled(false);

    {
        const QSignalBlocker blocker(m_comboEntry);
        m_comboEntry->clear();
        for (const auto &e : m_manifest.entries) {
            const QString tag = e.valid
                ? QStringLiteral("%1 [%2 · %3]").arg(e.displayName, e.entryId, e.layoutType)
                : QStringLiteral("[INVALID] %1 (%2)").arg(e.entryId, e.reasonCode);
            m_comboEntry->addItem(tag, e.entryId);
        }
    }

    rebuildPlanPreview();
    statusBar()->showMessage(
        trBi("已完成静态分析：发现 %1 个候选入口", "Static analysis complete: found %1 candidate entry(s)")
            .arg(m_manifest.entries.size()),
        5000);
    return true;
}

void MainWindow::onEntryChanged(int) {
    rebuildPlanPreview();
}

void MainWindow::setSelectedIntensity(Intensity intensity) {
    for (int i = 0; i < m_comboIntensity->count(); ++i) {
        if (m_comboIntensity->itemData(i).toInt() == static_cast<int>(intensity)) {
            m_comboIntensity->setCurrentIndex(i);
            break;
        }
    }
}

void MainWindow::setAiModeEnabled(bool enabled) {
    m_chkAiEnabled->setChecked(enabled);
}

bool MainWindow::validateStartPreconditions(QString *reasonOut) const {
    if (reasonOut) reasonOut->clear();
    const auto intensity = static_cast<Intensity>(m_comboIntensity->currentData().toInt());
    if (intensity == Intensity::High && !m_chkAiEnabled->isChecked()) {
        if (reasonOut) {
            *reasonOut = trBi("高强度模式（HIGH）必须开启 AI 模式；关闭 AI 时请切换为低强度（LOW）。",
                              "HIGH intensity requires AI Mode enabled; switch to LOW intensity for offline execution.");
        }
        return false;
    }
    const QString currentInput = m_editInput->text().trimmed();
    if (currentInput.isEmpty()) {
        if (reasonOut) {
            *reasonOut = trBi("请先导入并分析被测程序。", "Please import and analyze a target application first.");
        }
        return false;
    }
    if (m_analyzedInputPath.isEmpty() || currentInput != m_analyzedInputPath || m_manifest.entries.isEmpty()) {
        if (reasonOut) {
            *reasonOut = trBi("当前路径尚未完成有效静态分析，请点击“静态分析”。",
                              "Current input path has not been analyzed; click Analyze first.");
        }
        return false;
    }
    const int idx = m_comboEntry->currentIndex();
    if (idx < 0 || idx >= m_manifest.entries.size() || !m_manifest.entries[idx].valid) {
        if (reasonOut) {
            *reasonOut = m_planErrorHint.isEmpty()
                ? trBi("当前选中的启动入口无效，无法开始测试。", "Selected launch entry is invalid; cannot start test.")
                : m_planErrorHint;
        }
        return false;
    }
    if (!m_planValid || m_previewPlan.cases.isEmpty()) {
        if (reasonOut) {
            *reasonOut = m_planErrorHint.isEmpty()
                ? trBi("测试计划编译未通过，请检查配置或入口。", "Test plan compilation failed; check configuration or entry.")
                : m_planErrorHint;
        }
        return false;
    }
    return true;
}

void MainWindow::updateStartButtonState() {
    QString reason;
    const bool ok = validateStartPreconditions(&reason);
    const auto intensity = static_cast<Intensity>(m_comboIntensity->currentData().toInt());
    if (intensity == Intensity::High && !m_chkAiEnabled->isChecked()) {
        m_lblConstraintHint->setText(reason);
    } else if (!m_planErrorHint.isEmpty()) {
        m_lblConstraintHint->setText(m_planErrorHint);
    } else {
        m_lblConstraintHint->clear();
    }
    m_btnStart->setEnabled(!m_running && !m_closing && ok);
}

void MainWindow::onIntensityOrAiChanged() {
    rebuildPlanPreview();
}

void MainWindow::rebuildPlanPreview() {
    m_planValid = false;
    m_planErrorHint.clear();

    if (m_manifest.entries.isEmpty()) {
        m_previewPlan = TestPlan{};
        m_treeModel->clear();
        updateSummaryBanner();
        updateStartButtonState();
        return;
    }
    const int idx = m_comboEntry->currentIndex();
    if (idx < 0 || idx >= m_manifest.entries.size()) {
        m_previewPlan = TestPlan{};
        m_treeModel->clear();
        updateSummaryBanner();
        updateStartButtonState();
        return;
    }
    const auto &entry = m_manifest.entries[idx];
    if (!entry.valid) {
        m_previewPlan = TestPlan{};
        m_treeModel->clear();
        m_planErrorHint = QStringLiteral("%1: %2").arg(entry.reasonCode, entry.invalidReason);
        updateSummaryBanner();
        updateStartButtonState();
        return;
    }

    const auto intensity = static_cast<Intensity>(m_comboIntensity->currentData().toInt());
    const bool aiOn = m_chkAiEnabled->isChecked();
    TestPlan plan;
    QList<ValidationError> errs;
    QString bCode, bMsg;
    if (PlanCompiler::compile(entry, m_profilesDir, m_comboProfile->currentData().toString(),
                              intensity, aiOn, m_comboLogin->currentData().toString(),
                              &plan, &errs, &bCode, &bMsg)
        && !plan.cases.isEmpty()) {
        m_previewPlan = plan;
        m_planValid = true;
        m_treeModel->loadPlan(plan);
        m_treeView->expandAll();
    } else {
        m_previewPlan = TestPlan{};
        m_treeModel->clear();
        if (!bMsg.isEmpty()) {
            m_planErrorHint = bMsg;
        } else if (!errs.isEmpty()) {
            m_planErrorHint = errs.first().format();
        }
    }
    updateSummaryBanner();
    updateStartButtonState();
}

void MainWindow::onFiltersChanged() {
    m_filterProxy->setSeverityFilter(m_comboFilterSev->currentData().toInt());
    m_filterProxy->setCategoryFilter(m_comboFilterCat->currentData().toInt());
    m_filterProxy->setStatusFilter(m_comboFilterStatus->currentData().toInt());
    m_filterProxy->setRequiredOnly(m_chkRequiredOnly->isChecked());
    m_filterProxy->setSearchText(m_editSearch->text());
    m_treeView->expandAll();
    // Note: Intentionally do NOT alter m_summaryLabel denominators on view filter changes (v0.2 Section 4.5)
}

void MainWindow::updateSummaryBanner() {
    if (m_hasOutcome) {
        const auto &sum = m_lastOutcome.result.summary;
        const QString publishTag = m_lastOutcome.published
            ? QString()
            : trBi(" | [报告发布失败]", " | [REPORT UNPUBLISHED]");
        m_summaryLabel->setText(
            trBi("结论: %1 | 运行: %2 | 清理: %3 | 固定计划通过率: %4 | 覆盖率: %5 | 去重缺陷: %6 (P0:%7 P1:%8 P2:%9 P3:%10)%11",
                 "Verdict: %1 | Run: %2 | Cleanup: %3 | Fixed Pass Rate: %4 | Coverage: %5 | Unique Defects: %6 (P0:%7 P1:%8 P2:%9 P3:%10)%11")
                .arg(I18n::instance().verdictName(sum.verdict),
                     toString(m_lastOutcome.result.runStatus),
                     toString(m_lastOutcome.result.cleanupStatus),
                     sum.fixedExecPassRateText,
                     sum.fixedCoverageRateText)
                .arg(sum.totalUniqueDefects)
                .arg(sum.defectsBySeverity.value(Severity::P0, 0))
                .arg(sum.defectsBySeverity.value(Severity::P1, 0))
                .arg(sum.defectsBySeverity.value(Severity::P2, 0))
                .arg(sum.defectsBySeverity.value(Severity::P3, 0))
                .arg(publishTag));
    } else if (!m_previewPlan.cases.isEmpty()) {
        m_summaryLabel->setText(
            trBi("已冻结固定计划预览 · 分类: %1 | 生命周期: %2 | 共 %3 项适用用例（筛选视图不改变统计分母）",
                 "Frozen Plan Preview · Profile: %1 | Lifecycle: %2 | %3 total planned cases (view filters never alter denominators)")
                .arg(m_previewPlan.appProfile, toString(m_previewPlan.lifecycle))
                .arg(m_previewPlan.cases.size()));
    } else {
        m_summaryLabel->setText(
            trBi("就绪：请导入 .deb 安装包或程序入口并点击“静态分析”生成分层测试计划。",
                 "Ready: import a .deb package or application entry and click Analyze to generate the test plan."));
    }
}

void MainWindow::setRunningState(bool running) {
    m_running = running;
    m_btnAnalyze->setEnabled(!running);
    m_btnBrowse->setEnabled(!running);
    m_btnCancel->setEnabled(running);
    updateStartButtonState();
}

void MainWindow::onStartTestClicked() {
    if (m_running || m_runWatcher.isRunning() || m_closing) {
        return;
    }
    QString reason;
    if (!validateStartPreconditions(&reason)) {
        QMessageBox::warning(this, trBi("无法启动测试", "Cannot Start Test"), reason);
        return;
    }

    RunOptions opts;
    opts.inputPath = m_editInput->text().trimmed();
    opts.entryId = m_comboEntry->currentData().toString();
    opts.explicitProfileId = m_comboProfile->currentData().toString();
    opts.profilesDir = m_profilesDir;
    if (!m_reportBaseDirOverride.isEmpty()) {
        opts.reportBaseDir = m_reportBaseDirOverride;
    }
    opts.intensity = static_cast<Intensity>(m_comboIntensity->currentData().toInt());
    opts.aiEnabled = m_chkAiEnabled->isChecked();
    opts.aiConfig = m_aiConfig;
    opts.aiConfig.enabled = opts.aiEnabled;
    opts.aiModel = m_aiConfig.model;
    opts.loginStrategy = m_comboLogin->currentData().toString();
    opts.retainSandbox = !m_chkAutoDeleteSandbox->isChecked();
    opts.aiTransportFactory = m_testAiTransportFactory;
    opts.controlProbeFactory = m_testControlProbeFactory;
    m_cancelFlag.store(false);
    opts.cancelFlag = &m_cancelFlag;

    const quint64 runGen = ++m_activeRunGen;
    m_watcherRunGen = runGen;

    if (m_testTakeoverCallback) {
        opts.takeoverCallback = m_testTakeoverCallback;
    } else if (opts.loginStrategy == QLatin1String("manual_takeover")) {
        opts.takeoverCallback = [this, runGen](const VncTakeoverInfo &info) -> TakeoverOutcome {
            auto done = std::make_shared<std::atomic<bool>>(false);
            auto chosen = std::make_shared<std::atomic<int>>(static_cast<int>(TakeoverOutcome::Skipped));
            QMetaObject::invokeMethod(this, [this, runGen, info, done, chosen]() {
                if (m_closing || runGen != m_activeRunGen) {
                    chosen->store(static_cast<int>(TakeoverOutcome::Cancelled));
                    done->store(true);
                    return;
                }
                QMessageBox box(this);
                box.setWindowTitle(trBi("人工 VNC 登录接管", "Manual VNC Login Takeover"));
                box.setText(trBi("检测到登录窗口“%1”，已暂停自动输入与 AI 外发。\n\n"
                                 "请使用本机 VNC 客户端连接：\n"
                                 "  地址：%2:%3（仅限 127.0.0.1）\n"
                                 "  一次性密码：%4\n\n"
                                 "完成登录后点击“我已完成登录”，或点击“跳过登录”。",
                                 "Login dialog '%1' detected; automated input and AI calls are paused.\n\n"
                                 "Connect via local VNC client:\n"
                                 "  Address: %2:%3 (localhost only)\n"
                                 "  One-time password: %4\n\n"
                                 "Click 'Login Completed' after signing in, or 'Skip Login'.")
                                .arg(info.loginWindowTitle, info.host).arg(info.port).arg(info.oneTimePassword));
                QPushButton *btnDone = box.addButton(trBi("我已完成登录", "Login Completed"), QMessageBox::AcceptRole);
                box.addButton(trBi("跳过登录", "Skip Login"), QMessageBox::RejectRole);
                box.exec();
                chosen->store(static_cast<int>(box.clickedButton() == btnDone
                                                   ? TakeoverOutcome::Completed
                                                   : TakeoverOutcome::Skipped));
                done->store(true);
            }, Qt::QueuedConnection);

            int waited = 0;
            while (!done->load() && waited < info.timeoutMs) {
                if (m_cancelFlag.load() || m_closing) {
                    return TakeoverOutcome::Cancelled;
                }
                QThread::msleep(100);
                waited += 100;
            }
            if (!done->load()) return TakeoverOutcome::TimedOut;
            return static_cast<TakeoverOutcome>(chosen->load());
        };
    }

    const QString dispBackend = m_comboDisplay->currentData().toString();
    const TestRunner::DisplayFactory customFactory = m_testDisplayFactory;
    m_hudWidget->clearAll();
    m_reportView->clear();
    m_hasOutcome = false;
    setRunningState(true);

    // Thread-safe queued UI updates from background TestRunner, filtered by runGen
    opts.callbacks.onStage = [this, runGen](const QString &stage, const QString &detail) {
        QMetaObject::invokeMethod(this, [this, runGen, stage, detail]() {
            if (m_closing || runGen != m_activeRunGen) return;
            m_hudWidget->appendLog(stage, detail);
            statusBar()->showMessage(QStringLiteral("[%1] %2").arg(stage, detail));
        }, Qt::QueuedConnection);
    };
    opts.callbacks.onCaseUpdated = [this, runGen](const CaseResult &cr) {
        QMetaObject::invokeMethod(this, [this, runGen, cr]() {
            (void)applyCaseUpdateForGeneration(runGen, cr);
        }, Qt::QueuedConnection);
    };
    opts.callbacks.onFrame = [this, runGen](const QImage &frame, const HudEvent &hud) {
        QMetaObject::invokeMethod(this, [this, runGen, frame, hud]() {
            if (m_closing || runGen != m_activeRunGen) return;
            m_hudWidget->updateFrame(frame, hud);
        }, Qt::QueuedConnection);
    };

    m_runWatcher.setFuture(QtConcurrent::run([opts, dispBackend, customFactory]() -> RunOutcome {
        TestRunner runner(customFactory
            ? customFactory
            : TestRunner::DisplayFactory([dispBackend](const QString &workDir) -> IDisplayDriver * {
                  if (dispBackend == QLatin1String("xephyr")) {
                      return new XephyrDisplayDriver(workDir);
                  }
                  return new XvfbDisplayDriver(workDir);
              }));
        return runner.run(opts);
    }));
}

void MainWindow::onCancelTestClicked() {
    m_cancelFlag.store(true);
    m_btnCancel->setEnabled(false);
    m_hudWidget->appendLog(QStringLiteral("cancel"), trBi("正在安全停止测试并回收资源...", "Cancelling test and cleaning up resources..."));
}

void MainWindow::onRunFinished() {
    if (m_closing || m_watcherRunGen != m_activeRunGen) {
        setRunningState(false);
        return;
    }
    applyRunOutcome(m_runWatcher.result());
}

void MainWindow::applyRunOutcome(const RunOutcome &outcome) {
    m_lastOutcome = outcome;
    m_hasOutcome = true;
    setRunningState(false);

    if (!m_lastOutcome.result.plan.cases.isEmpty()) {
        m_treeModel->loadPlan(m_lastOutcome.result.plan);
    }
    m_treeModel->applyResults(m_lastOutcome.result.cases);
    m_treeView->expandAll();
    m_hudWidget->updateTelemetry(m_lastOutcome.result.telemetry);
    m_btnExportMd->setEnabled(true);
    updateSummaryBanner();

    const QString md = ReportWriter::renderMarkdown(m_lastOutcome.result);
    if (m_lastOutcome.published) {
        m_reportView->setPlainText(md);
        m_lastStatusMessage =
            trBi("测试结束：%1 · 报告已留存至 %2", "Test finished: %1 · Report saved to %2")
                .arg(I18n::instance().verdictName(m_lastOutcome.result.summary.verdict), m_lastOutcome.reportDir);
        statusBar()->showMessage(m_lastStatusMessage, 10000);
    } else {
        const QString errText = m_lastOutcome.publishError.isEmpty()
            ? trBi("未知写入错误", "Unknown write error")
            : m_lastOutcome.publishError;
        const bool dirExists = !m_lastOutcome.reportDir.isEmpty() && QFileInfo(m_lastOutcome.reportDir).isDir();
        const QString usablePathHint = dirExists
            ? trBi("实际目录状态：目录存在但未完成发布（不可作归档读取）：%1；可点击“导出 Markdown 报告”将内存结果另存到其他可写位置。",
                   "Actual path status: directory exists but publish did not complete (not a valid archive): %1; use Export Markdown Report to save the in-memory report to another writable path.")
                  .arg(m_lastOutcome.reportDir)
            : trBi("实际目录状态：未生成可用报告目录（原目标：%1）；可点击“导出 Markdown 报告”将内存结果另存到其他可写位置。",
                   "Actual path status: no usable report directory created (target: %1); use Export Markdown Report to save the in-memory report to another writable path.")
                  .arg(m_lastOutcome.reportDir);

        const QString banner =
            trBi("> [警告] 报告发布失败（%1）\n> 失败原因：%2\n> %3\n\n",
                 "> [WARNING] Report publish failed (%1)\n> Reason: %2\n> %3\n\n")
                .arg(I18n::instance().verdictName(m_lastOutcome.result.summary.verdict), errText, usablePathHint);
        m_reportView->setPlainText(banner + md);

        m_lastStatusMessage =
            trBi("报告发布失败（结论：%1）· 原因：%2 · %3",
                 "Report publish failed (Verdict: %1) · Reason: %2 · %3")
                .arg(I18n::instance().verdictName(m_lastOutcome.result.summary.verdict), errText, usablePathHint);
        m_hudWidget->appendLog(QStringLiteral("publish_error"), m_lastStatusMessage);
        statusBar()->showMessage(m_lastStatusMessage, 15000);
    }
}

void MainWindow::onExportMarkdownClicked() {
    if (!m_hasOutcome) return;
    const QString dest = QFileDialog::getSaveFileName(
        this,
        trBi("导出 Markdown 测试报告", "Export Markdown Test Report"),
        m_lastOutcome.result.runId + QStringLiteral(".md"),
        QStringLiteral("Markdown (*.md)"));
    if (dest.isEmpty()) return;
    QFile f(dest);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        QMessageBox::warning(this, trBi("导出失败", "Export Failed"),
                             trBi("无法写入文件：%1", "Cannot write file: %1").arg(dest));
        return;
    }
    f.write(ReportWriter::renderMarkdown(m_lastOutcome.result).toUtf8());
    statusBar()->showMessage(trBi("已导出报告：%1", "Report exported: %1").arg(dest), 5000);
}

void MainWindow::onShowHostEnvClicked() {
    const HostEnvironment env = ArchProbe::probeHost();
    const QString json = QString::fromUtf8(QJsonDocument(env.toJson()).toJson(QJsonDocument::Indented));
    QMessageBox::information(this, trBi("宿主机与跨架构环境指纹", "Host & Cross-Arch Environment Fingerprint"), json);
}

void MainWindow::onConfigureAiClicked() {
    QDialog dlg(this);
    dlg.setWindowTitle(trBi("AI 网关配置 (OpenAI 兼容 / Ollama)", "AI Gateway Configuration (OpenAI-Compatible / Ollama)"));
    auto *form = new QFormLayout(&dlg);

    auto *edEndpoint = new QLineEdit(m_aiConfig.endpoint, &dlg);
    auto *edModel = new QLineEdit(m_aiConfig.model, &dlg);
    auto *edVision = new QLineEdit(m_aiConfig.visionModel, &dlg);
    edVision->setPlaceholderText(trBi("留空则复用文本模型", "Leave empty to reuse chat model"));
    auto *edKeyEnv = new QLineEdit(m_aiConfig.apiKeyEnvVar, &dlg);
    auto *spVision = new QSpinBox(&dlg);
    spVision->setRange(1, 500);
    spVision->setValue(m_aiConfig.maxVisionCalls);
    auto *spDepth = new QSpinBox(&dlg);
    spDepth->setRange(1, 10);
    spDepth->setValue(m_aiConfig.maxExploreDepth);

    form->addRow(trBi("API 地址:", "Endpoint URL:"), edEndpoint);
    form->addRow(trBi("文本模型:", "Chat Model:"), edModel);
    form->addRow(trBi("视觉模型:", "Vision Model:"), edVision);
    form->addRow(trBi("密钥环境变量:", "API Key Env Var:"), edKeyEnv);
    form->addRow(trBi("最大视觉调用:", "Max Vision Calls:"), spVision);
    form->addRow(trBi("最大探索深度:", "Max Explore Depth:"), spDepth);

    auto *btns = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    connect(btns, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(btns, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    form->addRow(btns);

    if (dlg.exec() == QDialog::Accepted) {
        m_aiConfig.endpoint = edEndpoint->text().trimmed();
        m_aiConfig.model = edModel->text().trimmed();
        m_aiConfig.visionModel = edVision->text().trimmed();
        m_aiConfig.apiKeyEnvVar = edKeyEnv->text().trimmed();
        m_aiConfig.maxVisionCalls = spVision->value();
        m_aiConfig.maxExploreDepth = spDepth->value();
    }
}

} // namespace wv
