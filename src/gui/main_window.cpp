#include "main_window.h"

#include "analyzer/package_analyzer.h"
#include "arch/arch_probe.h"
#include "display/xephyr_display_driver.h"
#include "display/xvfb_display_driver.h"
#include "engine/vnc_takeover.h"
#include "i18n/i18n.h"
#include "plan/plan_compiler.h"
#include "probe/locator_chain.h"
#include "report/report_writer.h"
#include "theme/app_icon.h"
#include "theme/apple_theme.h"

#include <QAbstractItemView>
#include <QApplication>
#include <QDateTime>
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
#include <QPointer>
#include <QScreen>
#include <QScrollArea>
#include <QSettings>
#include <memory>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QSplitter>
#include <QStatusBar>
#include <QThread>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrent>

#include <algorithm>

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

    if (!qEnvironmentVariableIsSet("WINEVERITY_IGNORE_SAVED_AI_CONFIG")) {
        loadStartupAiConfig(AiConfig::defaultConfigPath());
    } else {
        m_aiConfig = AiConfig::fromProviderPreset(QStringLiteral("deepseek"));
    }

    setWindowIcon(AppIcon::applicationIcon());
    setupUi();
    restoreOrFitInitialWindowGeometry();
    connectScreenWakeHooks();
    onAppearanceChanged(AppleTheme::instance().appearance());
    connect(&AppleTheme::instance(), &AppleTheme::appearanceChanged, this, &MainWindow::onAppearanceChanged);
    connect(&I18n::instance(), &I18n::languageChanged, this, &MainWindow::retranslateUi);
    connect(&m_runWatcher, &QFutureWatcher<RunOutcome>::finished, this, &MainWindow::onRunFinished);
    connect(&m_analyzeWatcher, &QFutureWatcher<AnalyzeOutcome>::finished, this, &MainWindow::onAnalyzeFinished);
    retranslateUi();
    refreshRecentRunsList();
    updateEmptyPlaceholders();
    // Fresh launch always starts clean without auto-loading the previous session's report;
    // historical reports remain safely archived on disk via "Open Report..." / "Recent Runs".
    syncRetestControlsFromConfig();
    updateClearResultsButtonState();
    updateRetestGeneratedButtonState();
}

MainWindow::~MainWindow() {
    m_closing = true;
    ++m_activeRunGen;
    ++m_analyzeGen;
    m_cancelFlag.store(true);
    m_analyzeCancelFlag.store(true);
    m_analyzeWatcher.disconnect();
    m_runWatcher.disconnect();
    if (m_analyzeWatcher.isRunning()) {
        m_analyzeWatcher.waitForFinished();
    }
    if (m_runWatcher.isRunning()) {
        m_runWatcher.waitForFinished();
    }
}

void MainWindow::closeEvent(QCloseEvent *event) {
    if (!qEnvironmentVariableIsSet("WINEVERITY_IGNORE_SAVED_AI_CONFIG")) {
        QSettings settings(QStringLiteral("WineVerity"), QStringLiteral("Workbench"));
        settings.setValue(QStringLiteral("mainWindow/geometry"), saveGeometry());
    }
    m_closing = true;
    ++m_activeRunGen;
    ++m_analyzeGen;
    m_cancelFlag.store(true);
    m_analyzeCancelFlag.store(true);
    m_analyzeWatcher.disconnect();
    m_runWatcher.disconnect();
    if (m_analyzeWatcher.isRunning()) {
        m_analyzeWatcher.waitForFinished();
    }
    if (m_runWatcher.isRunning()) {
        m_runWatcher.waitForFinished();
    }
    setAnalyzingState(false);
    setRunningState(false);
    QMainWindow::closeEvent(event);
}

void MainWindow::setDisplayFactoryForTesting(TestRunner::DisplayFactory factory) {
    m_testDisplayFactory = std::move(factory);
}

void MainWindow::setAiTransportFactoryForTesting(RunOptions::AiTransportFactory factory) {
    m_testAiTransportFactory = std::move(factory);
    if (m_aiStudioWidget) {
        m_aiStudioWidget->setAiTransportFactoryForTesting(m_testAiTransportFactory);
    }
}

void MainWindow::setWebFetchTransportFactoryForTesting(RunOptions::WebFetchTransportFactory factory) {
    m_testWebFetchTransportFactory = std::move(factory);
    if (m_aiStudioWidget) {
        m_aiStudioWidget->setWebFetchTransportFactoryForTesting(m_testWebFetchTransportFactory);
    }
}

void MainWindow::setControlProbeFactoryForTesting(RunOptions::ControlProbeFactory factory) {
    m_testControlProbeFactory = std::move(factory);
}

void MainWindow::setTakeoverCallbackForTesting(RunOptions::TakeoverCallback cb) {
    m_testTakeoverCallback = std::move(cb);
}

void MainWindow::setAiConfig(const AiConfig &cfg) {
    m_aiConfig = cfg;
    syncRetestControlsFromConfig();
    updateAiConfigButtonSummary();
    updateCompactConfigSummary();
    if (m_aiStudioWidget) {
        m_aiStudioWidget->setAiSettings(m_chkAiEnabled && m_chkAiEnabled->isChecked(), m_aiConfig);
    }
    if (m_parityWidget) {
        m_parityWidget->setAiConfig(m_aiConfig);
    }
}

void MainWindow::setReportBaseDirForTesting(const QString &dir) {
    m_reportBaseDirOverride = dir;
    refreshRecentRunsList();
}

void MainWindow::restoreOrFitInitialWindowGeometry() {
    QRect avail(0, 0, 1280, 800);
    if (QScreen *scr = QGuiApplication::primaryScreen()) {
        const QRect g = scr->availableGeometry();
        if (g.width() >= 640 && g.height() >= 480) {
            avail = g;
        }
    }

    if (!qEnvironmentVariableIsSet("WINEVERITY_IGNORE_SAVED_AI_CONFIG")) {
        QSettings settings(QStringLiteral("WineVerity"), QStringLiteral("Workbench"));
        const QByteArray saved = settings.value(QStringLiteral("mainWindow/geometry")).toByteArray();
        if (!saved.isEmpty() && restoreGeometry(saved)) {
            if (width() <= avail.width() && height() <= avail.height()) {
                return;
            }
        }
    }

    // U1: Default to ~90% of available screen geometry (capped nicely) and centered
    const int targetW = std::clamp(static_cast<int>(avail.width() * 0.90), 940, std::min(1320, avail.width()));
    const int targetH = std::clamp(static_cast<int>(avail.height() * 0.90), 620, std::min(820, avail.height()));
    resize(targetW, targetH);
    move(avail.x() + std::max(0, (avail.width() - targetW) / 2),
         avail.y() + std::max(0, (avail.height() - targetH) / 2));
}

void MainWindow::loadStartupAiConfig(const QString &path) {
    AiConfig savedCfg;
    if (AiConfig::loadFromFile(path, &savedCfg)) {
        m_aiConfig = savedCfg;
        // Full 3500 retest MUST always default to UNCHECKED on fresh launch; never silently re-arm 3500!
        if (m_aiConfig.maxExecDynamicCases >= 3500) {
            m_aiConfig.maxExecDynamicCases = 30;
        }
        m_nonFullRetestCountBackup = std::max(0, m_aiConfig.maxExecDynamicCases);
    } else {
        m_aiConfig = AiConfig::fromProviderPreset(QStringLiteral("deepseek"));
        m_nonFullRetestCountBackup = 30;
    }
}

void MainWindow::loadStartupAiConfigForTesting(const QString &path) {
    loadStartupAiConfig(path);
    syncRetestControlsFromConfig();
    updateAiConfigButtonSummary();
    updateCompactConfigSummary();
}

void MainWindow::connectScreenWakeHooks() {
    auto hookScreen = [this](QScreen *scr) {
        if (!scr) return;
        connect(scr, &QScreen::geometryChanged, this, [this](const QRect &) {
            forceRefreshAfterWakeOrLayout();
        }, Qt::UniqueConnection);
        connect(scr, &QScreen::availableGeometryChanged, this, [this](const QRect &) {
            forceRefreshAfterWakeOrLayout();
        }, Qt::UniqueConnection);
    };
    for (QScreen *s : QGuiApplication::screens()) {
        hookScreen(s);
    }
    if (auto *guiApp = qobject_cast<QGuiApplication *>(QCoreApplication::instance())) {
        connect(guiApp, &QGuiApplication::screenAdded, this, [hookScreen, this](QScreen *scr) {
            hookScreen(scr);
            forceRefreshAfterWakeOrLayout();
        });
        connect(guiApp, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState st) {
            if (st == Qt::ApplicationActive) {
                forceRefreshAfterWakeOrLayout();
            }
        });
    }
}

void MainWindow::changeEvent(QEvent *event) {
    QMainWindow::changeEvent(event);
    if (!event) return;
    if (event->type() == QEvent::ActivationChange
        || event->type() == QEvent::WindowStateChange) {
        if (isActiveWindow() || (windowState() & Qt::WindowMinimized) == 0) {
            forceRefreshAfterWakeOrLayout();
        }
    }
}

void MainWindow::showEvent(QShowEvent *event) {
    QMainWindow::showEvent(event);
    forceRefreshAfterWakeOrLayout();
}

void MainWindow::expandAllCategoriesInView() {
    if (!m_treeView || !m_filterProxy) return;
    for (int r = 0; r < m_filterProxy->rowCount(); ++r) {
        m_treeView->expand(m_filterProxy->index(r, 0));
    }
}

void MainWindow::forceRefreshAfterWakeOrLayout() {
    if (m_closing) return;
    // Self-heal if model unexpectedly cleared while a valid outcome is still held
    if (!m_running && m_hasOutcome && m_treeModel && m_treeModel->totalCaseCount() == 0
        && !m_lastOutcome.result.cases.isEmpty()) {
        renderActiveRunDocument();
    }
    if (m_treeView) {
        if (m_treeModel && m_treeModel->totalCaseCount() > 0 && m_filterProxy && m_filterProxy->rowCount() > 0) {
            bool anyExpanded = false;
            for (int r = 0; r < m_filterProxy->rowCount(); ++r) {
                if (m_treeView->isExpanded(m_filterProxy->index(r, 0))) {
                    anyExpanded = true;
                    break;
                }
            }
            if (!anyExpanded) {
                expandAllCategoriesInView();
            }
        }
        m_treeView->doItemsLayout();
        if (m_treeView->viewport()) m_treeView->viewport()->update();
        m_treeView->update();
    }
    if (m_caseDetailView) {
        if (m_caseDetailView->viewport()) m_caseDetailView->viewport()->update();
        m_caseDetailView->update();
    }
    if (m_reportHtmlView) {
        if (m_reportHtmlView->viewport()) m_reportHtmlView->viewport()->update();
        m_reportHtmlView->update();
    }
    if (m_reportView) {
        if (m_reportView->viewport()) m_reportView->viewport()->update();
        m_reportView->update();
    }
    if (centralWidget()) centralWidget()->update();
    update();
}

void MainWindow::appendLiveTimelineLine(const QString &line) {
    if (line.trimmed().isEmpty()) return;
    const QString ts = QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss"));
    const QString formatted = QStringLiteral("[%1] %2").arg(ts, line);
    if (!m_liveTimelineLines.isEmpty() && m_liveTimelineLines.last().endsWith(line)) {
        return;
    }
    m_liveTimelineLines.append(formatted);
    while (m_liveTimelineLines.size() > 200) {
        m_liveTimelineLines.removeFirst();
    }
}

void MainWindow::refreshLiveProgressDetailPane() {
    if (!m_caseDetailView || !m_running || m_userPinnedInspectDuringRun) return;
    QStringList lines;
    const QString curDesc = m_liveRunningCaseId.isEmpty()
        ? trBi("准备/编排中...", "Preparing / authoring...")
        : QStringLiteral("%1 — %2").arg(m_liveRunningCaseId, m_liveRunningCaseName);
    lines << trBi("▶ 当前进度: %1/%2 | 通过: %3 · 失败: %4 · 受阻: %5 · 其他: %6 | 当前项: %7",
                  "▶ Live Progress: %1/%2 | Pass: %3 · Fail: %4 · Blocked: %5 · Other: %6 | Current: %7")
                 .arg(m_liveCompletedCount)
                 .arg(std::max(m_liveTotalPlanned, m_liveCompletedCount))
                 .arg(m_livePassCount)
                 .arg(m_liveFailCount)
                 .arg(m_liveBlockedCount)
                 .arg(m_liveOtherCount)
                 .arg(curDesc);
    lines << QStringLiteral("--------------------------------------------------------------------------------");
    const int startIdx = std::max(0, m_liveTimelineLines.size() - 40);
    for (int i = startIdx; i < m_liveTimelineLines.size(); ++i) {
        lines << m_liveTimelineLines.at(i);
    }
    m_caseDetailView->setPlainText(lines.join(QLatin1Char('\n')));
    QTextCursor cursor = m_caseDetailView->textCursor();
    cursor.movePosition(QTextCursor::End);
    m_caseDetailView->setTextCursor(cursor);
}

bool MainWindow::applyPlanUpdateForGeneration(quint64 runGen, const QList<TestCaseSpec> &addedCases) {
    if (m_closing || runGen != m_activeRunGen || addedCases.isEmpty()) {
        return false;
    }
    m_treeModel->appendPlannedCases(addedCases);
    m_liveTotalPlanned = std::max(m_liveTotalPlanned, m_treeModel->totalCaseCount());
    expandAllCategoriesInView();
    appendLiveTimelineLine(
        trBi("已实时同步 %1 条动态编排用例到树表（当前总计划 %2 条）",
             "Synced %1 dynamically authored case(s) to tree (total planned: %2)")
            .arg(addedCases.size())
            .arg(m_liveTotalPlanned));
    updateSummaryBanner();
    refreshLiveProgressDetailPane();
    return true;
}

bool MainWindow::applyCaseStartForGeneration(quint64 runGen, const TestCaseSpec &spec) {
    if (m_closing || runGen != m_activeRunGen) {
        return false;
    }
    const QModelIndex srcIdx = m_treeModel->markCaseRunning(spec);
    m_liveRunningCaseId = spec.caseId;
    m_liveRunningCaseName = spec.name;
    m_liveTotalPlanned = std::max(m_liveTotalPlanned, m_treeModel->totalCaseCount());

    if (m_treeView && m_filterProxy && srcIdx.isValid()) {
        const QModelIndex proxyIdx = m_filterProxy->mapFromSource(srcIdx);
        if (proxyIdx.isValid()) {
            if (proxyIdx.parent().isValid()) {
                m_treeView->expand(proxyIdx.parent());
            }
            if (!m_userPinnedInspectDuringRun) {
                m_programmaticTreeSelect = true;
                m_treeView->setCurrentIndex(proxyIdx);
                m_programmaticTreeSelect = false;
                m_treeView->scrollTo(proxyIdx, QAbstractItemView::PositionAtCenter);
            }
        }
    }
    appendLiveTimelineLine(
        trBi("开始执行 [%1/%2]: %3 · %4", "Starting [%1/%2]: %3 · %4")
            .arg(std::min(std::max(1, m_liveTotalPlanned), m_liveCompletedCount + 1))
            .arg(std::max(1, m_liveTotalPlanned))
            .arg(spec.caseId, spec.name));
    updateSummaryBanner();
    refreshLiveProgressDetailPane();
    return true;
}

bool MainWindow::applyCaseUpdateForGeneration(quint64 runGen, const CaseResult &cr) {
    if (m_closing || runGen != m_activeRunGen) {
        return false;
    }
    const bool alreadyCounted = m_liveCaseResultsById.contains(cr.caseId);
    if (alreadyCounted) {
        const CaseStatus prevSt = m_liveCaseResultsById.value(cr.caseId).status;
        if (prevSt == CaseStatus::Pass) --m_livePassCount;
        else if (prevSt == CaseStatus::Fail) --m_liveFailCount;
        else if (prevSt == CaseStatus::Blocked) --m_liveBlockedCount;
        else --m_liveOtherCount;
    } else {
        ++m_liveCompletedCount;
    }
    m_liveCaseResultsById.insert(cr.caseId, cr);
    if (cr.status == CaseStatus::Pass) ++m_livePassCount;
    else if (cr.status == CaseStatus::Fail) ++m_liveFailCount;
    else if (cr.status == CaseStatus::Blocked) ++m_liveBlockedCount;
    else ++m_liveOtherCount;

    if (m_liveRunningCaseId == cr.caseId) {
        m_liveRunningCaseId.clear();
        m_liveRunningCaseName.clear();
    }

    const QModelIndex srcIdx = m_treeModel->upsertCaseResult(cr);
    m_liveTotalPlanned = std::max(m_liveTotalPlanned, m_treeModel->totalCaseCount());

    if (m_treeView && m_filterProxy && srcIdx.isValid()) {
        const QModelIndex proxyIdx = m_filterProxy->mapFromSource(srcIdx);
        if (proxyIdx.isValid()) {
            if (proxyIdx.parent().isValid()) {
                m_treeView->expand(proxyIdx.parent());
            }
            if (!m_userPinnedInspectDuringRun) {
                m_programmaticTreeSelect = true;
                m_treeView->setCurrentIndex(proxyIdx);
                m_programmaticTreeSelect = false;
                m_treeView->scrollTo(proxyIdx, QAbstractItemView::EnsureVisible);
            }
        }
    }

    const QString reasonPart = !cr.reasonCode.isEmpty()
        ? cr.reasonCode
        : (cr.detail.isEmpty() ? QString() : cr.detail.left(80));
    appendLiveTimelineLine(
        QStringLiteral("%1 %2 (%3 ms)%4")
            .arg(I18n::instance().statusName(cr.status), cr.caseId)
            .arg(cr.durationMs)
            .arg(reasonPart.isEmpty() ? QString() : QStringLiteral(" — ") + reasonPart));
    updateSummaryBanner();
    refreshLiveProgressDetailPane();
    return true;
}

void MainWindow::setupUi() {
    // U1: Minimum size <= 960x640 so 1280x800 and 1366x768 screens never overflow
    setMinimumSize(940, 620);
    setFont(AppleTheme::preferredFont(10));

    auto *central = new QWidget(this);
    central->setObjectName(QStringLiteral("AppleCentral"));
    auto *outerVBox = new QVBoxLayout(central);
    outerVBox->setContentsMargins(0, 0, 0, 0);
    outerVBox->setSpacing(0);

    // 1. Unified Translucent Header Bar (U7: no fake macOS traffic-light circles; normal 16px left margin)
    m_glassHeader = new AppleGlassHeader(central);
    auto *headerRow = new QHBoxLayout(m_glassHeader);
    headerRow->setContentsMargins(16, 7, 16, 7);
    headerRow->setSpacing(8);

    m_lblBrandIcon = new QLabel(m_glassHeader);
    m_lblBrandIcon->setFixedSize(32, 32);
    m_lblBrandIcon->setPixmap(AppIcon::renderPixmap(32));
    m_lblBrandIcon->setScaledContents(true);
    headerRow->addWidget(m_lblBrandIcon);

    auto *titleStack = new QVBoxLayout();
    titleStack->setContentsMargins(0, 0, 0, 0);
    titleStack->setSpacing(0);
    auto *titleLine = new QHBoxLayout();
    titleLine->setContentsMargins(0, 0, 0, 0);
    titleLine->setSpacing(6);
    m_lblHeaderTitle = new QLabel(m_glassHeader);
    m_lblHeaderTitle->setFont(AppleTheme::preferredFont(12, QFont::DemiBold));
    m_lblVersionPill = new QLabel(QStringLiteral("v0.2.0"), m_glassHeader);
    m_lblVersionPill->setObjectName(QStringLiteral("AppleVersionPill"));
    titleLine->addWidget(m_lblHeaderTitle);
    titleLine->addWidget(m_lblVersionPill);
    titleLine->addStretch(1);

    m_lblHeaderSubtitle = new QLabel(m_glassHeader);
    m_lblHeaderSubtitle->setObjectName(QStringLiteral("AppleMutedLabel"));
    titleStack->addLayout(titleLine);
    titleStack->addWidget(m_lblHeaderSubtitle);
    headerRow->addLayout(titleStack);
    headerRow->addStretch(1);

    // U9: Historical report loader ("Open Report") + "Recent Runs" dropdown
    m_btnOpenReport = new QPushButton(m_glassHeader);
    m_btnOpenReport->setObjectName(QStringLiteral("AppleToolbarPill"));
    m_btnOpenReport->setCursor(Qt::PointingHandCursor);

    m_comboRecentRuns = new QComboBox(m_glassHeader);
    m_comboRecentRuns->setMaximumWidth(230);
    m_comboRecentRuns->setMinimumWidth(160);

    m_btnHostEnv = new QPushButton(m_glassHeader);
    m_btnHostEnv->setObjectName(QStringLiteral("AppleToolbarPill"));
    m_btnHostEnv->setCursor(Qt::PointingHandCursor);

    m_btnThemeToggle = new QPushButton(m_glassHeader);
    m_btnThemeToggle->setObjectName(QStringLiteral("AppleToolbarPill"));
    m_btnThemeToggle->setCursor(Qt::PointingHandCursor);

    m_lblLanguage = new QLabel(m_glassHeader);
    m_lblLanguage->setObjectName(QStringLiteral("AppleMutedLabel"));
    m_comboLang = new QComboBox(m_glassHeader);
    m_comboLang->addItem(QStringLiteral("简体中文"), QStringLiteral("zh_CN"));
    m_comboLang->addItem(QStringLiteral("English"), QStringLiteral("en_US"));
    m_comboLang->setCurrentIndex(I18n::instance().isChinese() ? 0 : 1);

    headerRow->addWidget(m_btnOpenReport);
    headerRow->addWidget(m_comboRecentRuns);
    headerRow->addWidget(m_btnHostEnv);
    headerRow->addWidget(m_btnThemeToggle);
    headerRow->addWidget(m_lblLanguage);
    headerRow->addWidget(m_comboLang);
    outerVBox->addWidget(m_glassHeader);

    // 2. Main Split Body: Left Sidebar + Right Workspace Canvas
    auto *bodyRow = new QHBoxLayout();
    bodyRow->setContentsMargins(0, 0, 0, 0);
    bodyRow->setSpacing(0);

    auto *sidebar = new QWidget(central);
    sidebar->setObjectName(QStringLiteral("AppleSidebar"));
    sidebar->setFixedWidth(212);
    auto *sideLayout = new QVBoxLayout(sidebar);
    sideLayout->setContentsMargins(10, 12, 10, 12);
    sideLayout->setSpacing(5);

    m_lblSidebarSection = new QLabel(sidebar);
    m_lblSidebarSection->setObjectName(QStringLiteral("AppleMutedLabel"));
    m_lblSidebarSection->setContentsMargins(8, 0, 0, 4);
    sideLayout->addWidget(m_lblSidebarSection);

    m_navButtons.clear();
    for (int i = 0; i < 6; ++i) {
        auto *nav = new AppleNavButton(sidebar);
        nav->setActive(i == 0);
        connect(nav, &QPushButton::clicked, this, [this, i]() { selectWorkspacePage(i, true); });
        sideLayout->addWidget(nav);
        m_navButtons.append(nav);
    }
    sideLayout->addStretch(1);

    m_lblSidebarStatus = new QLabel(sidebar);
    m_lblSidebarStatus->setObjectName(QStringLiteral("AppleStatusPill"));
    m_lblSidebarStatus->setWordWrap(true);
    sideLayout->addWidget(m_lblSidebarStatus);

    bodyRow->addWidget(sidebar);

    // Right main workspace container
    auto *contentPane = new QWidget(central);
    auto *root = new QVBoxLayout(contentPane);
    root->setContentsMargins(12, 10, 12, 10);
    root->setSpacing(8);

    // 2a-1. U2 Compact Single-Row Config Bar (shown automatically on Pages 1..5 & while running)
    m_cfgCompactBar = new AppleCard(contentPane);
    auto *compactRow = new QHBoxLayout(m_cfgCompactBar);
    compactRow->setContentsMargins(12, 6, 12, 6);
    compactRow->setSpacing(8);
    m_lblCompactSummary = new QLabel(m_cfgCompactBar);
    m_lblCompactSummary->setWordWrap(false);
    // CRITICAL: Use QSizePolicy::Ignored horizontally so long runIds / paths NEVER push
    // Start Test / Cancel / Expand Config buttons off the right edge of the window!
    m_lblCompactSummary->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_lblCompactSummary->setMinimumWidth(100);
    m_btnCompactRetest = new QPushButton(m_cfgCompactBar);
    m_btnCompactRetest->setObjectName(QStringLiteral("ApplePrimaryButton"));
    m_btnCompactRetest->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    m_btnCompactRetest->setCursor(Qt::PointingHandCursor);
    m_btnCompactRetest->setVisible(false);
    m_btnCompactStart = new QPushButton(m_cfgCompactBar);
    m_btnCompactStart->setObjectName(QStringLiteral("ApplePrimaryButton"));
    m_btnCompactStart->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    m_btnCompactStart->setCursor(Qt::PointingHandCursor);
    m_btnCompactCancel = new QPushButton(m_cfgCompactBar);
    m_btnCompactCancel->setObjectName(QStringLiteral("AppleDangerButton"));
    m_btnCompactCancel->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    m_btnCompactCancel->setEnabled(false);
    m_btnToggleCfg = new QPushButton(m_cfgCompactBar);
    m_btnToggleCfg->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    m_btnToggleCfg->setCursor(Qt::PointingHandCursor);
    compactRow->addWidget(m_lblCompactSummary, 1);
    compactRow->addWidget(m_btnCompactRetest);
    compactRow->addWidget(m_btnCompactStart);
    compactRow->addWidget(m_btnCompactCancel);
    compactRow->addWidget(m_btnToggleCfg);
    m_cfgCompactBar->setVisible(false);
    root->addWidget(m_cfgCompactBar);

    // 2a-2. Full Task Configuration Card (expanded by default on Cases page only; U2 & U5)
    m_cfgFullCard = new AppleCard(contentPane);
    auto *cfgVBox = new QVBoxLayout(m_cfgFullCard);
    cfgVBox->setContentsMargins(14, 10, 14, 10);
    cfgVBox->setSpacing(7);

    // Row 0: Input path + Browse + Analyze
    auto *row0 = new QHBoxLayout();
    row0->setSpacing(8);
    m_lblInput = new QLabel(m_cfgFullCard);
    m_editInput = new QLineEdit(m_cfgFullCard);
    m_btnBrowse = new QPushButton(m_cfgFullCard);
    m_btnAnalyze = new QPushButton(m_cfgFullCard);
    row0->addWidget(m_lblInput);
    row0->addWidget(m_editInput, 1);
    row0->addWidget(m_btnBrowse);
    row0->addWidget(m_btnAnalyze);
    cfgVBox->addLayout(row0);

    // Row 1: Entry + Profile + Login Policy
    auto *row1 = new QHBoxLayout();
    row1->setSpacing(8);
    m_lblEntry = new QLabel(m_cfgFullCard);
    m_comboEntry = new QComboBox(m_cfgFullCard);
    m_comboEntry->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    m_comboEntry->setMinimumContentsLength(10);
    m_lblProfile = new QLabel(m_cfgFullCard);
    m_comboProfile = new QComboBox(m_cfgFullCard);
    m_comboProfile->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    m_comboProfile->setMinimumContentsLength(12);
    m_lblLogin = new QLabel(m_cfgFullCard);
    m_comboLogin = new QComboBox(m_cfgFullCard);
    row1->addWidget(m_lblEntry);
    row1->addWidget(m_comboEntry, 2);
    row1->addWidget(m_lblProfile);
    row1->addWidget(m_comboProfile, 2);
    row1->addWidget(m_lblLogin);
    row1->addWidget(m_comboLogin, 1);
    cfgVBox->addLayout(row1);

    // Row 2: Display + Intensity + AI Gateway + AI Config button (U5: spacious, never clipped at 1280x800!)
    auto *row2 = new QHBoxLayout();
    row2->setSpacing(8);
    m_lblDisplay = new QLabel(m_cfgFullCard);
    m_comboDisplay = new QComboBox(m_cfgFullCard);
    m_comboDisplay->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    m_comboDisplay->setMaximumWidth(186);
    m_lblIntensity = new QLabel(m_cfgFullCard);
    m_comboIntensity = new QComboBox(m_cfgFullCard);
    m_comboIntensity->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    m_comboIntensity->setMaximumWidth(218);
    m_chkAiEnabled = new QCheckBox(m_cfgFullCard);
    m_btnAiConfig = new QPushButton(m_cfgFullCard);
    m_btnAiConfig->setCursor(Qt::PointingHandCursor);
    m_chkAutoDeleteSandbox = new QCheckBox(m_cfgFullCard);
    m_chkAutoDeleteSandbox->setChecked(true); // Default delete temp sandbox per spec
    row2->addWidget(m_lblDisplay);
    row2->addWidget(m_comboDisplay);
    row2->addWidget(m_lblIntensity);
    row2->addWidget(m_comboIntensity);
    row2->addWidget(m_chkAiEnabled);
    row2->addWidget(m_btnAiConfig);
    row2->addStretch(1);
    cfgVBox->addLayout(row2);

    // Row 2b: Prominent dynamic retest quantity control + Full 3500 toggle + Phase-2 Retest Generated button + inline note
    auto *retestRow = new QHBoxLayout();
    retestRow->setSpacing(8);
    m_lblRetestCount = new QLabel(m_cfgFullCard);
    m_spinRetestCount = new QSpinBox(m_cfgFullCard);
    m_spinRetestCount->setRange(0, 5000);
    m_spinRetestCount->setSingleStep(50);
    m_spinRetestCount->setMinimumWidth(98);
    m_spinRetestCount->setMaximumWidth(120);
    m_chkFull3500Retest = new QCheckBox(m_cfgFullCard);
    m_btnRetestGenerated = new QPushButton(m_cfgFullCard);
    m_btnRetestGenerated->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    m_btnRetestGenerated->setCursor(Qt::PointingHandCursor);
    m_btnRetestGenerated->setEnabled(false);
    m_lblRetestHint = new QLabel(m_cfgFullCard);
    m_lblRetestHint->setObjectName(QStringLiteral("AppleMutedLabel"));
    m_lblRetestHint->setFont(AppleTheme::preferredFont(9));
    m_lblRetestHint->setWordWrap(true);
    retestRow->addWidget(m_lblRetestCount);
    retestRow->addWidget(m_spinRetestCount);
    retestRow->addWidget(m_chkFull3500Retest);
    retestRow->addWidget(m_btnRetestGenerated);
    retestRow->addWidget(m_lblRetestHint, 1);
    cfgVBox->addLayout(retestRow);

    // Row 3: Primary actions + View Report (U10: no duplicate export menu) + Sandbox cleanup + Collapse
    auto *actionRow = new QHBoxLayout();
    actionRow->setSpacing(8);
    m_btnStart = new QPushButton(m_cfgFullCard);
    m_btnStart->setObjectName(QStringLiteral("ApplePrimaryButton"));
    m_btnStart->setCursor(Qt::PointingHandCursor);
    m_btnCancel = new QPushButton(m_cfgFullCard);
    m_btnCancel->setObjectName(QStringLiteral("AppleDangerButton"));
    m_btnCancel->setEnabled(false);
    m_btnOpenAiStudio = new QPushButton(m_cfgFullCard);
    m_btnOpenAiStudio->setCursor(Qt::PointingHandCursor);
    m_btnViewReport = new QPushButton(m_cfgFullCard);
    m_btnViewReport->setCursor(Qt::PointingHandCursor);
    m_btnClearResults = new QPushButton(m_cfgFullCard);
    m_btnClearResults->setCursor(Qt::PointingHandCursor);
    m_btnClearResults->setEnabled(false);
    m_btnCollapseCfg = new QPushButton(m_cfgFullCard);
    m_btnCollapseCfg->setCursor(Qt::PointingHandCursor);
    m_lblConstraintHint = new QLabel(m_cfgFullCard);
    m_lblConstraintHint->setObjectName(QStringLiteral("AppleConstraintHint"));
    m_lblConstraintHint->setWordWrap(true);

    actionRow->addWidget(m_btnStart);
    actionRow->addWidget(m_btnCancel);
    actionRow->addWidget(m_btnOpenAiStudio);
    actionRow->addWidget(m_btnViewReport);
    actionRow->addWidget(m_btnClearResults);
    actionRow->addWidget(m_chkAutoDeleteSandbox);
    actionRow->addStretch(1);
    actionRow->addWidget(m_btnCollapseCfg);
    cfgVBox->addLayout(actionRow);
    cfgVBox->addWidget(m_lblConstraintHint);
    m_lblConstraintHint->setVisible(false);

    root->addWidget(m_cfgFullCard);

    // Live Activity Progress Strip (placed outside collapsible card so progress stays visible when collapsed!)
    m_progressStrip = new QWidget(contentPane);
    m_progressStrip->setObjectName(QStringLiteral("AppleProgressStrip"));
    auto *progRow = new QHBoxLayout(m_progressStrip);
    progRow->setContentsMargins(12, 6, 12, 6);
    progRow->setSpacing(10);
    auto *progCol = new QVBoxLayout();
    progCol->setContentsMargins(0, 0, 0, 0);
    progCol->setSpacing(4);
    m_progressLabel = new QLabel(m_progressStrip);
    m_progressLabel->setObjectName(QStringLiteral("AppleProgressLabel"));
    m_progressLabel->setWordWrap(false);
    m_progressBar = new QProgressBar(m_progressStrip);
    m_progressBar->setObjectName(QStringLiteral("AppleProgressBar"));
    m_progressBar->setRange(0, 100);
    m_progressBar->setValue(0);
    m_progressBar->setTextVisible(false);
    progCol->addWidget(m_progressLabel);
    progCol->addWidget(m_progressBar);
    m_btnCancelAnalyze = new QPushButton(m_progressStrip);
    m_btnCancelAnalyze->setObjectName(QStringLiteral("AppleDangerButton"));
    m_btnCancelAnalyze->setVisible(false);
    connect(m_btnCancelAnalyze, &QPushButton::clicked, this, &MainWindow::onCancelAnalyzeClicked);
    progRow->addLayout(progCol, 1);
    progRow->addWidget(m_btnCancelAnalyze);
    m_progressStrip->setVisible(false);
    root->addWidget(m_progressStrip);

    // 2b. Immutable Summary Banner (U11: line 1 always shows actual_execution_rate, effective_verification_rate & Top3 blockers)
    m_summaryLabel = new QLabel(contentPane);
    m_summaryLabel->setObjectName(QStringLiteral("AppleSummaryBanner"));
    m_summaryLabel->setWordWrap(true);
    root->addWidget(m_summaryLabel);

    // 2b-2. Prominent Phase-2 Replay Action Banner (shown automatically whenever generated dynamic UI
    // cases are ready after Phase 1 or when loading a report containing authored_ui_cases.json —
    // stays visible even when the top config card is collapsed so users NEVER have to hunt for Phase 2!)
    m_phase2BannerCard = new QFrame(contentPane);
    m_phase2BannerCard->setObjectName(QStringLiteral("ApplePhase2Banner"));
    auto *p2Row = new QHBoxLayout(m_phase2BannerCard);
    p2Row->setContentsMargins(14, 8, 14, 8);
    p2Row->setSpacing(10);
    auto *p2TextCol = new QVBoxLayout();
    p2TextCol->setContentsMargins(0, 0, 0, 0);
    p2TextCol->setSpacing(2);
    m_lblPhase2Title = new QLabel(m_phase2BannerCard);
    m_lblPhase2Title->setObjectName(QStringLiteral("ApplePhase2Title"));
    m_lblPhase2Title->setWordWrap(false);
    m_lblPhase2Title->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_lblPhase2Title->setMinimumWidth(160);
    m_lblPhase2Sub = new QLabel(m_phase2BannerCard);
    m_lblPhase2Sub->setObjectName(QStringLiteral("ApplePhase2Sub"));
    m_lblPhase2Sub->setWordWrap(false);
    m_lblPhase2Sub->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_lblPhase2Sub->setMinimumWidth(160);
    p2TextCol->addWidget(m_lblPhase2Title);
    p2TextCol->addWidget(m_lblPhase2Sub);

    m_lblBannerRetestCount = new QLabel(m_phase2BannerCard);
    m_lblBannerRetestCount->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    m_spinBannerRetestCount = new QSpinBox(m_phase2BannerCard);
    m_spinBannerRetestCount->setRange(0, 5000);
    m_spinBannerRetestCount->setSingleStep(50);
    m_spinBannerRetestCount->setMinimumWidth(96);
    m_spinBannerRetestCount->setMaximumWidth(106);
    m_spinBannerRetestCount->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    m_chkBannerFull3500 = new QCheckBox(m_phase2BannerCard);
    m_chkBannerFull3500->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    m_btnBannerRetest = new QPushButton(m_phase2BannerCard);
    m_btnBannerRetest->setObjectName(QStringLiteral("ApplePrimaryButton"));
    m_btnBannerRetest->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    m_btnBannerRetest->setCursor(Qt::PointingHandCursor);

    p2Row->addLayout(p2TextCol, 1);
    p2Row->addWidget(m_lblBannerRetestCount);
    p2Row->addWidget(m_spinBannerRetestCount);
    p2Row->addWidget(m_chkBannerFull3500);
    p2Row->addWidget(m_btnBannerRetest);
    m_phase2BannerCard->setVisible(false);
    root->addWidget(m_phase2BannerCard);

    // 2c. Workspace Pages
    m_stack = new AppleAnimatedStack(contentPane);

    // Page 0: Test Cases Tree Table + Filter Card + Selected Case Detail Pane (U8)
    auto *casesPage = new QWidget(m_stack);
    auto *casesLayout = new QVBoxLayout(casesPage);
    casesLayout->setContentsMargins(0, 0, 0, 0);
    casesLayout->setSpacing(8);

    auto *filterCard = new AppleCard(casesPage);
    auto *filterRow = new QHBoxLayout(filterCard);
    filterRow->setContentsMargins(12, 7, 12, 7);
    filterRow->setSpacing(6);
    m_lblFilterSev = new QLabel(filterCard);
    m_comboFilterSev = new QComboBox(filterCard);
    m_lblFilterCat = new QLabel(filterCard);
    m_comboFilterCat = new QComboBox(filterCard);
    m_lblFilterStatus = new QLabel(filterCard);
    m_comboFilterStatus = new QComboBox(filterCard);
    m_chkRequiredOnly = new QCheckBox(filterCard);
    m_editSearch = new QLineEdit(filterCard);

    // Item #11: Cap filter dropdown widths at 1280px so the search box is never clipped to "搜···"
    // while keeping full bilingual item labels readable inside both the button and dropdown popup!
    m_comboFilterSev->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    m_comboFilterSev->setMinimumContentsLength(8);
    m_comboFilterSev->setMaximumWidth(136);
    if (m_comboFilterSev->view()) m_comboFilterSev->view()->setMinimumWidth(165);

    m_comboFilterCat->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    m_comboFilterCat->setMinimumContentsLength(10);
    m_comboFilterCat->setMaximumWidth(154);
    if (m_comboFilterCat->view()) m_comboFilterCat->view()->setMinimumWidth(215);

    m_comboFilterStatus->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    m_comboFilterStatus->setMinimumContentsLength(10);
    m_comboFilterStatus->setMaximumWidth(158);
    if (m_comboFilterStatus->view()) m_comboFilterStatus->view()->setMinimumWidth(275);

    m_editSearch->setMinimumWidth(175);

    filterRow->addWidget(m_lblFilterSev);
    filterRow->addWidget(m_comboFilterSev);
    filterRow->addWidget(m_lblFilterCat);
    filterRow->addWidget(m_comboFilterCat);
    filterRow->addWidget(m_lblFilterStatus);
    filterRow->addWidget(m_comboFilterStatus);
    filterRow->addWidget(m_chkRequiredOnly);
    filterRow->addWidget(m_editSearch, 2);
    casesLayout->addWidget(filterCard);

    m_treeModel = new CaseTreeModel(this);
    m_filterProxy = new CaseFilterProxyModel(this);
    m_filterProxy->setSourceModel(m_treeModel);

    // U8: Vertical splitter pairing the Case Tree with an interactive Case Detail Pane
    auto *casesSplitter = new QSplitter(Qt::Vertical, casesPage);
    casesSplitter->setChildrenCollapsible(false);

    auto *treeCard = new AppleCard(casesSplitter);
    auto *treeCardLay = new QVBoxLayout(treeCard);
    treeCardLay->setContentsMargins(8, 8, 8, 8);
    m_treeView = new QTreeView(treeCard);
    m_treeView->setModel(m_filterProxy);
    m_treeView->setAlternatingRowColors(true);
    m_treeView->setUniformRowHeights(true);
    m_treeView->setSortingEnabled(false);
    m_treeView->setMinimumHeight(140);
    // U8: Cap Name column & make Reason/Evidence column stretchable so it is NEVER clipped off-screen!
    m_treeView->header()->setStretchLastSection(true);
    m_treeView->header()->setSectionResizeMode(CaseTreeModel::ColId, QHeaderView::Interactive);
    m_treeView->setColumnWidth(CaseTreeModel::ColId, 145);
    m_treeView->header()->setSectionResizeMode(CaseTreeModel::ColName, QHeaderView::Interactive);
    m_treeView->setColumnWidth(CaseTreeModel::ColName, 195);
    m_treeView->header()->setSectionResizeMode(CaseTreeModel::ColSeverity, QHeaderView::ResizeToContents);
    m_treeView->header()->setSectionResizeMode(CaseTreeModel::ColRequired, QHeaderView::ResizeToContents);
    m_treeView->header()->setSectionResizeMode(CaseTreeModel::ColSource, QHeaderView::ResizeToContents);
    m_treeView->header()->setSectionResizeMode(CaseTreeModel::ColStatus, QHeaderView::ResizeToContents);
    m_treeView->header()->setSectionResizeMode(CaseTreeModel::ColDuration, QHeaderView::ResizeToContents);
    m_treeView->header()->setSectionResizeMode(CaseTreeModel::ColReasonEvidence, QHeaderView::Stretch);
    treeCardLay->addWidget(m_treeView, 1);
    casesSplitter->addWidget(treeCard);

    auto *detailCard = new AppleCard(casesSplitter);
    auto *detailLay = new QVBoxLayout(detailCard);
    detailLay->setContentsMargins(12, 8, 12, 8);
    detailLay->setSpacing(4);
    m_lblCaseDetailTitle = new QLabel(detailCard);
    m_lblCaseDetailTitle->setObjectName(QStringLiteral("AppleSectionTitle"));
    m_caseDetailView = new QPlainTextEdit(detailCard);
    m_caseDetailView->setReadOnly(true);
    m_caseDetailView->setMinimumHeight(88);
    m_caseDetailView->setMaximumHeight(200);
    m_caseDetailView->setFont(AppleTheme::preferredMonoFont(9));
    detailLay->addWidget(m_lblCaseDetailTitle);
    detailLay->addWidget(m_caseDetailView, 1);
    casesSplitter->addWidget(detailCard);
    casesSplitter->setStretchFactor(0, 3);
    casesSplitter->setStretchFactor(1, 1);
    casesLayout->addWidget(casesSplitter, 1);

    // Page 1: Live HUD Monitor
    m_hudWidget = new HudPreviewWidget(m_stack);

    // Page 2: Standard Report Viewer (Rich HTML Preview + Markdown Source + Multi-Format Export)
    auto *reportPage = new QWidget(m_stack);
    auto *reportLay = new QVBoxLayout(reportPage);
    reportLay->setContentsMargins(2, 2, 2, 2);
    reportLay->setSpacing(10);

    auto *reportBarCard = new AppleCard(reportPage);
    auto *reportBar = new QHBoxLayout(reportBarCard);
    reportBar->setContentsMargins(12, 8, 12, 8);
    reportBar->setSpacing(8);
    m_btnReportHtmlPreview = new QPushButton(reportBarCard);
    m_btnReportHtmlPreview->setCheckable(true);
    m_btnReportHtmlPreview->setChecked(true);
    m_btnReportMdSource = new QPushButton(reportBarCard);
    m_btnReportMdSource->setCheckable(true);
    m_btnReportMdSource->setChecked(false);
    m_btnReportExportMd = new QPushButton(reportBarCard);
    m_btnReportExportMd->setEnabled(false);
    m_btnReportExportHtml = new QPushButton(reportBarCard);
    m_btnReportExportHtml->setEnabled(false);
    m_btnReportExportPdf = new QPushButton(reportBarCard);
    m_btnReportExportPdf->setObjectName(QStringLiteral("ApplePrimaryButton"));
    m_btnReportExportPdf->setEnabled(false);
    m_btnReportMd2Pdf = new QPushButton(reportBarCard);

    reportBar->addWidget(m_btnReportHtmlPreview);
    reportBar->addWidget(m_btnReportMdSource);
    reportBar->addStretch(1);
    reportBar->addWidget(m_btnReportExportMd);
    reportBar->addWidget(m_btnReportExportHtml);
    reportBar->addWidget(m_btnReportExportPdf);
    reportBar->addWidget(m_btnReportMd2Pdf);
    reportLay->addWidget(reportBarCard);

    auto *reportCard = new AppleCard(reportPage);
    auto *reportCardLay = new QVBoxLayout(reportCard);
    reportCardLay->setContentsMargins(12, 12, 12, 12);
    m_reportStack = new QStackedWidget(reportCard);
    m_reportHtmlView = new QTextBrowser(m_reportStack);
    m_reportHtmlView->setOpenExternalLinks(false);
    m_reportView = new QPlainTextEdit(m_reportStack);
    m_reportView->setReadOnly(true);
    m_reportView->setFont(AppleTheme::preferredMonoFont(10));
    m_reportStack->addWidget(m_reportHtmlView); // index 0: Rich HTML preview
    m_reportStack->addWidget(m_reportView);     // index 1: Markdown source
    m_reportStack->setCurrentIndex(0);
    reportCardLay->addWidget(m_reportStack);
    reportLay->addWidget(reportCard, 1);

    connect(m_btnReportHtmlPreview, &QPushButton::clicked, this, [this]() {
        m_reportStack->setCurrentIndex(0);
        m_btnReportHtmlPreview->setChecked(true);
        m_btnReportMdSource->setChecked(false);
    });
    connect(m_btnReportMdSource, &QPushButton::clicked, this, [this]() {
        m_reportStack->setCurrentIndex(1);
        m_btnReportHtmlPreview->setChecked(false);
        m_btnReportMdSource->setChecked(true);
    });
    connect(m_btnReportExportMd, &QPushButton::clicked, this, &MainWindow::onExportMarkdownClicked);
    connect(m_btnReportExportHtml, &QPushButton::clicked, this, &MainWindow::onExportHtmlClicked);
    connect(m_btnReportExportPdf, &QPushButton::clicked, this, &MainWindow::onExportPdfClicked);
    connect(m_btnReportMd2Pdf, &QPushButton::clicked, this, &MainWindow::onConvertMarkdownToPdfClicked);

    // Page 3: Cross-Environment Parity Compare
    m_parityWidget = new ParityCompareWidget(m_stack);
    m_parityWidget->setAiConfig(m_aiConfig);

    // Page 4: Product Specs, Regression Pack, Fixed Stress & Wine Trace
    m_regSpecWidget = new RegressionSpecWidget(m_stack);

    // Page 5: Built-in AI Product Doc & Full Case Authoring Studio (100+ Step-1 / 3000+ Post-Login)
    m_aiStudioWidget = new AiCaseStudioWidget(m_stack);

    m_stack->addWidget(casesPage);
    m_stack->addWidget(m_hudWidget);
    m_stack->addWidget(reportPage);
    m_stack->addWidget(m_parityWidget);
    m_stack->addWidget(m_regSpecWidget);
    m_stack->addWidget(m_aiStudioWidget);
    root->addWidget(m_stack, 1);

    bodyRow->addWidget(contentPane, 1);
    outerVBox->addLayout(bodyRow, 1);
    setCentralWidget(central);

    // Wire signals
    connect(m_btnOpenReport, &QPushButton::clicked, this, &MainWindow::onOpenReportDirClicked);
    connect(m_comboRecentRuns, QOverload<int>::of(&QComboBox::activated), this, &MainWindow::onRecentRunSelected);
    connect(m_comboLang, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &MainWindow::onLanguageComboChanged);
    connect(m_btnThemeToggle, &QPushButton::clicked, this, &MainWindow::onToggleThemeClicked);
    connect(m_btnHostEnv, &QPushButton::clicked, this, &MainWindow::onShowHostEnvClicked);
    connect(m_btnBrowse, &QPushButton::clicked, this, &MainWindow::onBrowseInput);
    connect(m_btnAnalyze, &QPushButton::clicked, this, &MainWindow::onAnalyzeClicked);
    connect(m_editInput, &QLineEdit::textChanged, this, [this](const QString &) {
        updateStartButtonState();
        updateRetestGeneratedButtonState();
        updateCompactConfigSummary();
    });
    connect(m_comboEntry, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &MainWindow::onEntryChanged);
    connect(m_comboProfile, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) { rebuildPlanPreview(); });
    connect(m_comboLogin, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) { rebuildPlanPreview(); });
    connect(m_comboIntensity, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) { onIntensityOrAiChanged(); });
    connect(m_chkAiEnabled, &QCheckBox::toggled, this, [this](bool) { onIntensityOrAiChanged(); });
    connect(m_btnAiConfig, &QPushButton::clicked, this, &MainWindow::onConfigureAiClicked);
    connect(m_btnStart, &QPushButton::clicked, this, &MainWindow::onStartTestClicked);
    connect(m_btnCancel, &QPushButton::clicked, this, &MainWindow::onCancelTestClicked);
    connect(m_btnCompactRetest, &QPushButton::clicked, this, &MainWindow::onRetestGeneratedCasesClicked);
    connect(m_btnCompactStart, &QPushButton::clicked, this, &MainWindow::onStartTestClicked);
    connect(m_btnCompactCancel, &QPushButton::clicked, this, &MainWindow::onCancelTestClicked);
    connect(m_spinBannerRetestCount, QOverload<int>::of(&QSpinBox::valueChanged), this, &MainWindow::onRetestCountChanged);
    connect(m_chkBannerFull3500, &QCheckBox::toggled, this, &MainWindow::onFull3500RetestToggled);
    connect(m_btnBannerRetest, &QPushButton::clicked, this, &MainWindow::onRetestGeneratedCasesClicked);
    connect(m_btnToggleCfg, &QPushButton::clicked, this, [this]() {
        m_cfgUserOverride = true;
        setConfigExpanded(true);
    });
    connect(m_btnCollapseCfg, &QPushButton::clicked, this, [this]() {
        m_cfgUserOverride = true;
        setConfigExpanded(false);
    });
    connect(m_btnOpenAiStudio, &QPushButton::clicked, this, [this]() { selectWorkspacePage(5, true); });
    connect(m_btnViewReport, &QPushButton::clicked, this, [this]() { selectWorkspacePage(2, true); });
    connect(m_btnClearResults, &QPushButton::clicked, this, &MainWindow::onClearResultsClicked);
    connect(m_spinRetestCount, QOverload<int>::of(&QSpinBox::valueChanged), this, &MainWindow::onRetestCountChanged);
    connect(m_chkFull3500Retest, &QCheckBox::toggled, this, &MainWindow::onFull3500RetestToggled);
    connect(m_btnRetestGenerated, &QPushButton::clicked, this, &MainWindow::onRetestGeneratedCasesClicked);
    connect(m_regSpecWidget, &RegressionSpecWidget::replayFixedStressRequested,
            this, &MainWindow::onReplayFixedStressRequested);
    connect(m_aiStudioWidget, &AiCaseStudioWidget::casesAppliedToPlan,
            this, &MainWindow::onAiStudioCasesApplied);
    connect(m_aiStudioWidget, &AiCaseStudioWidget::retestGeneratedRequested,
            this, &MainWindow::onRetestGeneratedCasesClicked);
    connect(m_aiStudioWidget, &AiCaseStudioWidget::statusMessageRequested, this, [this](const QString &msg) {
        m_lastStatusMessage = msg;
        statusBar()->showMessage(msg, 8000);
    });

    connect(m_comboFilterSev, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) { onFiltersChanged(); });
    connect(m_comboFilterCat, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) { onFiltersChanged(); });
    connect(m_comboFilterStatus, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) { onFiltersChanged(); });
    connect(m_chkRequiredOnly, &QCheckBox::toggled, this, [this](bool) { onFiltersChanged(); });
    connect(m_editSearch, &QLineEdit::textChanged, this, [this](const QString &) { onFiltersChanged(); });
    if (m_treeView && m_treeView->selectionModel()) {
        connect(m_treeView->selectionModel(), &QItemSelectionModel::currentChanged,
                this, [this](const QModelIndex &, const QModelIndex &) { onTreeSelectionChanged(); });
    }
}

void MainWindow::setConfigExpanded(bool expanded) {
    if (m_cfgFullCard) m_cfgFullCard->setVisible(expanded);
    if (m_cfgCompactBar) m_cfgCompactBar->setVisible(!expanded);
    updateCompactConfigSummary();
}

void MainWindow::updateCompactConfigSummary() {
    if (!m_lblCompactSummary) return;
    QString targetName;
    QString fullTargetName;
    if (m_runDoc.hasDocument && m_runDoc.isHistorical) {
        const QString appTitle = m_runDoc.outcome.result.appName.isEmpty()
                                     ? m_runDoc.outcome.result.entryId
                                     : m_runDoc.outcome.result.appName;
        const QString fullId = m_runDoc.outcome.result.runId;
        const QString shortId = fullId.size() > 10 ? fullId.right(8) : fullId;
        targetName = trBi("[历史] %1 (#%2)", "[Hist] %1 (#%2)").arg(appTitle, shortId);
        fullTargetName = trBi("[历史报告] %1 (%2)", "[Historical] %1 (%2)").arg(appTitle, fullId);
    } else {
        const QString inp = m_editInput ? m_editInput->text().trimmed() : QString();
        targetName = inp.isEmpty() ? trBi("未选择被测包", "No package selected") : QFileInfo(inp).fileName();
        fullTargetName = targetName;
    }
    const QString prof = m_previewPlan.appProfile.isEmpty()
                             ? (m_runDoc.hasDocument && !m_runDoc.outcome.result.plan.appProfile.isEmpty()
                                    ? m_runDoc.outcome.result.plan.appProfile
                                    : trBi("自动", "Auto"))
                             : m_previewPlan.appProfile;
    const auto intensity = m_comboIntensity
                               ? static_cast<Intensity>(m_comboIntensity->currentData().toInt())
                               : Intensity::Low;
    const QString intTxt = (intensity == Intensity::High) ? QStringLiteral("HIGH") : QStringLiteral("LOW");
    const bool aiOn = m_chkAiEnabled && m_chkAiEnabled->isChecked();
    const QString aiTxt = aiOn
                              ? QStringLiteral("AI:%1").arg(m_aiConfig.model.isEmpty() ? QStringLiteral("ON") : m_aiConfig.model)
                              : trBi("离线", "Offline");
    QString retestTxt;
    if (aiOn && (intensity == Intensity::High || !m_generatedCatalogCases.isEmpty())) {
        if (!m_generatedCatalogCases.isEmpty()) {
            retestTxt = trBi("待回放:%1条", "Ready:%1").arg(m_generatedCatalogCases.size());
        } else {
            retestTxt = (m_aiConfig.maxExecDynamicCases >= 3500)
                            ? trBi("全量3500回测", "Full 3500")
                            : trBi("回测:%1条", "Retest:%1").arg(std::max(0, m_aiConfig.maxExecDynamicCases));
        }
    } else {
        retestTxt = trBi("动态回测:需AI+HIGH", "Retest:AI+HIGH");
    }
    const QString compactTxt = QStringLiteral("%1 · %2 · %3 · %4 · %5")
                                   .arg(targetName, prof, intTxt, aiTxt, retestTxt);
    const QString fullTxt = QStringLiteral("%1 · %2 · %3 · %4 · %5")
                                .arg(fullTargetName, prof, intTxt, aiTxt, retestTxt);
    m_lblCompactSummary->setText(compactTxt);
    m_lblCompactSummary->setToolTip(fullTxt);
}

void MainWindow::selectWorkspacePage(int index, bool animate) {
    if (!m_stack || index < 0 || index >= m_stack->count()) return;
    m_stack->switchToIndex(index, animate);
    for (int i = 0; i < m_navButtons.size(); ++i) {
        m_navButtons[i]->setActive(i == index);
    }
    // U2: Automatically collapse full task config on Pages 1..5 (and while running) so workspace gets maximum space
    m_cfgUserOverride = false;
    setConfigExpanded(index == 0 && !m_running);
}

void MainWindow::onToggleThemeClicked() {
    AppleTheme::instance().toggleAppearance();
}

void MainWindow::onAppearanceChanged(AppleAppearance mode) {
    setStyleSheet(AppleTheme::buildStyleSheet(mode));
    if (m_btnThemeToggle) {
        m_btnThemeToggle->setText(mode == AppleAppearance::Dark
                                      ? trBi("浅色", "Light")
                                      : trBi("深色", "Dark"));
    }
}

void MainWindow::syncRegressionSpecContext() {
    const int idx = m_comboEntry ? m_comboEntry->currentIndex() : -1;
    const CandidateEntry *entryPtr = (idx >= 0 && idx < m_manifest.entries.size()) ? &m_manifest.entries[idx] : nullptr;
    const QString repDir = (m_hasOutcome && m_lastOutcome.published) ? m_lastOutcome.reportDir : QString();
    if (m_regSpecWidget) {
        m_regSpecWidget->setContext(m_profilesDir,
                                    m_manifest.entries.isEmpty() ? nullptr : &m_manifest,
                                    entryPtr,
                                    m_previewPlan.cases.isEmpty() ? nullptr : &m_previewPlan,
                                    repDir);
    }
    if (m_aiStudioWidget) {
        m_aiStudioWidget->setTargetContext(
            m_manifest,
            entryPtr ? *entryPtr : CandidateEntry{},
            m_previewPlan,
            m_profilesDir);
        m_aiStudioWidget->setAiSettings(m_chkAiEnabled && m_chkAiEnabled->isChecked(), m_aiConfig);
        m_aiStudioWidget->setAiTransportFactoryForTesting(m_testAiTransportFactory);
    }
}

void MainWindow::retranslateUi() {
    setWindowTitle(trBi("WineVerity — Wine 应用自动化验证工作台", "WineVerity — Wine Application Verification Workbench"));
    m_lblHeaderTitle->setText(trBi("WineVerity", "WineVerity"));
    m_lblHeaderSubtitle->setText(trBi("Wine 应用自动化验证工作台", "Automated Wine Verification Workbench"));
    if (m_btnOpenReport) m_btnOpenReport->setText(trBi("打开报告...", "Open Report..."));
    m_btnHostEnv->setText(trBi("环境指纹", "Host Info"));
    m_btnThemeToggle->setText(AppleTheme::instance().isDark()
                                  ? trBi("浅色", "Light")
                                  : trBi("深色", "Dark"));
    m_lblLanguage->setText(trBi("语言:", "Lang:"));
    if (m_comboLang) {
        const QSignalBlocker langBlocker(m_comboLang);
        m_comboLang->setCurrentIndex(I18n::instance().isChinese() ? 0 : 1);
    }
    m_lblSidebarSection->setText(trBi("工作区导航", "WORKSPACE"));

    if (m_navButtons.size() >= 6) {
        m_navButtons[0]->setText(trBi("  用例与分级树表", "  Cases && Severity Tree"));
        m_navButtons[1]->setText(trBi("  实时可视监控 (HUD)", "  Live Visual HUD"));
        m_navButtons[2]->setText(trBi("  报告与 PDF 导出", "  Report && PDF Export"));
        m_navButtons[3]->setText(trBi("  跨环境对比 Diff", "  Parity Comparison"));
        m_navButtons[4]->setText(trBi("  规格 · 回归 · 追踪", "  Specs && Regression"));
        m_navButtons[5]->setText(trBi("  AI 文档与全量用例", "  AI Doc && Case Studio"));
    }

    m_lblInput->setText(trBi("安装包 / 入口:", "Package / Entry:"));
    m_editInput->setPlaceholderText(trBi("选择 .deb、.desktop、.sh 或 .exe 文件...", "Select a .deb, .desktop, .sh, or .exe file..."));
    m_btnBrowse->setText(trBi("浏览...", "Browse..."));
    m_btnAnalyze->setText(trBi("开始分析", "Start Analysis"));

    m_lblEntry->setText(trBi("启动入口:", "Entry:"));
    m_lblProfile->setText(trBi("测试框架:", "Profile:"));
    m_lblLogin->setText(trBi("登录策略:", "Login:"));
    m_lblDisplay->setText(trBi("显示模式:", "Display:"));
    m_lblIntensity->setText(trBi("测试强度:", "Intensity:"));
    m_chkAiEnabled->setText(trBi("启用 AI 网关", "Enable AI"));
    m_chkAiEnabled->setToolTip(trBi("启用 DeepSeek / OpenAI 兼容 / Ollama 网关 (IP-1..IP-6)",
                                    "Enable DeepSeek / OpenAI-compatible / Ollama gateway (IP-1..IP-6)"));
    updateAiConfigButtonSummary();
    m_chkAutoDeleteSandbox->setText(trBi("测试后删除沙箱", "Auto-delete sandbox"));

    if (m_lblRetestCount) m_lblRetestCount->setText(trBi("动态回测数量:", "Retest Count:"));
    if (m_spinRetestCount) {
        m_spinRetestCount->setSuffix(trBi(" 条", " cases"));
        m_spinRetestCount->setToolTip(trBi("需先开启「启用 AI 网关」并切至「高强度 (HIGH)」才可用；设置登录后深度爬行生成的动态用例单次实机执行上限（0=仅编录不执行，3500=全量回测）",
                                           "Requires Enable AI + HIGH intensity; sets live execution cap for post-login discovered dynamic UI cases (0=catalog only, 3500=full retest)"));
    }
    if (m_chkFull3500Retest) {
        m_chkFull3500Retest->setText(trBi("全量 3500 回测", "Full 3500 Retest"));
        m_chkFull3500Retest->setToolTip(trBi("需先开启「启用 AI 网关」并切至「高强度 (HIGH)」才可用；勾选后需确认，将把动态实机回测与编排上限设为 3500 条",
                                             "Requires Enable AI + HIGH intensity; when checked (with confirmation), sets dynamic live retest & authoring cap to 3500 cases"));
    }

    if (m_lblBannerRetestCount) m_lblBannerRetestCount->setText(trBi("回放条数:", "Count:"));
    if (m_spinBannerRetestCount) {
        m_spinBannerRetestCount->setSuffix(QString());
        m_spinBannerRetestCount->setToolTip(m_spinRetestCount ? m_spinRetestCount->toolTip() : QString());
    }
    if (m_chkBannerFull3500) {
        m_chkBannerFull3500->setText(trBi("全量 3500", "Full 3500"));
        m_chkBannerFull3500->setToolTip(m_chkFull3500Retest ? m_chkFull3500Retest->toolTip() : QString());
    }

    m_btnStart->setText(trBi("开始测试", "Start Test"));
    m_btnCancel->setText(trBi("取消测试", "Cancel"));
    if (m_btnCompactStart) m_btnCompactStart->setText(trBi("开始测试", "Start Test"));
    if (m_btnCompactCancel) m_btnCompactCancel->setText(trBi("取消", "Cancel"));
    if (m_btnToggleCfg) m_btnToggleCfg->setText(trBi("展开配置", "Expand Config"));
    if (m_btnCollapseCfg) m_btnCollapseCfg->setText(trBi("收起配置", "Collapse"));
    if (m_btnOpenAiStudio) {
        m_btnOpenAiStudio->setText(trBi("AI 全量用例", "AI Case Studio"));
    }
    if (m_btnViewReport) {
        m_btnViewReport->setText(trBi("查看报告", "View Report"));
    }
    if (m_btnClearResults) {
        m_btnClearResults->setText(trBi("清空结果", "Clear Results"));
        m_btnClearResults->setToolTip(trBi("清空当前显示的测试结果与报告预览（不会删除已保存的磁盘报告文件）",
                                           "Clear currently displayed test results (saved report files on disk are kept)"));
    }
    if (m_lblCaseDetailTitle) {
        m_lblCaseDetailTitle->setText(
            m_running
                ? trBi("实时执行记录与当前进度（点击上方树表行可查看单条详情）",
                       "Live Execution Log & Progress (select any row above for case details)")
                : trBi("用例执行详情与证据（点击上方树表行查看）",
                       "Case Execution Details & Evidence (select a row above)"));
    }
    if (m_btnReportHtmlPreview) m_btnReportHtmlPreview->setText(trBi("排版预览 (HTML)", "HTML Preview"));
    if (m_btnReportMdSource) m_btnReportMdSource->setText(trBi("Markdown 源码", "Markdown"));
    if (m_btnReportExportMd) m_btnReportExportMd->setText(trBi("导出 MD", "Export MD"));
    if (m_btnReportExportHtml) m_btnReportExportHtml->setText(trBi("导出 HTML", "Export HTML"));
    if (m_btnReportExportPdf) m_btnReportExportPdf->setText(trBi("导出 PDF", "Export PDF"));
    if (m_btnReportMd2Pdf) m_btnReportMd2Pdf->setText(trBi("Markdown 转 PDF...", "MD to PDF..."));
    if (m_btnCancelAnalyze) {
        m_btnCancelAnalyze->setText(trBi("取消分析", "Cancel Analysis"));
    }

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
        {trBi("后台隐藏 (Xvfb)", "Headless (Xvfb)"), QStringLiteral("xvfb")},
        {trBi("可视化 (Xephyr)", "Visual (Xephyr)"), QStringLiteral("xephyr")},
    });

    repopulateCombo(m_comboIntensity, {
        {trBi("低强度 (LOW)", "LOW (Fixed)"), static_cast<int>(Intensity::Low)},
        {trBi("高强度 (HIGH · 需AI)", "HIGH (AI)"), static_cast<int>(Intensity::High)},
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
        {I18n::instance().statusName(CaseStatus::DispatchedUnverified), static_cast<int>(CaseStatus::DispatchedUnverified)},
        {I18n::instance().statusName(CaseStatus::Blocked), static_cast<int>(CaseStatus::Blocked)},
        {I18n::instance().statusName(CaseStatus::NotSupported), static_cast<int>(CaseStatus::NotSupported)},
        {I18n::instance().statusName(CaseStatus::EnvBlocked), static_cast<int>(CaseStatus::EnvBlocked)},
        {I18n::instance().statusName(CaseStatus::Skip), static_cast<int>(CaseStatus::Skip)},
        {I18n::instance().statusName(CaseStatus::NotApplicable), static_cast<int>(CaseStatus::NotApplicable)},
    });

    m_chkRequiredOnly->setText(trBi("仅看必测", "Required Only"));
    m_editSearch->setPlaceholderText(trBi("搜索用例 ID / 名称 / 原因码...", "Filter by Case ID / name / reason..."));

    if (m_hasOutcome) {
        if (m_treeModel) m_treeModel->refreshTranslations();
        syncRetestControlsFromConfig();
        updateStartButtonState();
    } else {
        onIntensityOrAiChanged();
    }
    updateCompactConfigSummary();
    refreshRecentRunsList();
    updateEmptyPlaceholders();
    updateSummaryBanner();
    onTreeSelectionChanged();
}

void MainWindow::onLanguageComboChanged(int index) {
    const QString code = m_comboLang->itemData(index).toString();
    I18n::instance().setLanguageByCode(code);
}

void MainWindow::selectInputPathWithoutAnalyzing(const QString &path) {
    if (m_running || m_analyzing || m_closing) return;
    const QString trimmed = path.trimmed();
    if (trimmed.isEmpty()) return;
    const bool switchedTarget = (trimmed != m_analyzedInputPath);
    m_editInput->setText(trimmed);
    // Switching to a new .deb / package MUST immediately clear previous test cases & report!
    if (switchedTarget || m_hasOutcome) {
        clearDisplayedResultsSilently();
        m_analyzedInputPath.clear();
        m_analyzedFileSize = -1;
        m_analyzedMtimeMs = -1;
        m_manifest = AppManifest{};
        m_previewPlan = TestPlan{};
        m_planValid = false;
        m_planErrorHint.clear();
        if (m_comboEntry) {
            const QSignalBlocker blocker(m_comboEntry);
            m_comboEntry->clear();
        }
        if (m_treeModel) m_treeModel->clear();
        updateEmptyPlaceholders();
        updateSummaryBanner();
        updateStartButtonState();
        updateCompactConfigSummary();
    }
    m_lastStatusMessage = trBi("已选择新安装包/入口：%1（已清空旧用例），请点击“开始分析”按钮执行静态分析。",
                               "Selected new package/entry: %1 (cleared previous cases). Click 'Start Analysis' to analyze.")
                              .arg(QFileInfo(trimmed).fileName());
    statusBar()->showMessage(m_lastStatusMessage, 6000);
}

void MainWindow::onBrowseInput() {
    if (m_running || m_analyzing || m_closing) return;
    const QString path = QFileDialog::getOpenFileName(
        this,
        trBi("选择被测安装包或入口", "Select Package or Entry"),
        QString(),
        trBi("支持的文件 (*.deb *.desktop *.sh *.exe);;所有文件 (*)", "Supported Files (*.deb *.desktop *.sh *.exe);;All Files (*)"));
    if (!path.isEmpty()) {
        // Only fill the path on selection; wait for the user to explicitly click "开始分析"!
        selectInputPathWithoutAnalyzing(path);
    }
}

void MainWindow::onAnalyzeClicked() {
    if (m_running || m_analyzing || m_closing) return;
    const QString trimmed = m_editInput->text().trimmed();
    if (trimmed.isEmpty()) {
        QMessageBox::warning(this,
                             trBi("静态分析失败", "Static Analysis Failed"),
                             trBi("请先指定被测 .deb 或程序入口路径。", "Please specify a .deb or entry path first."));
        return;
    }
    startAnalyzeAsync(trimmed);
}

QString MainWindow::formatStageProgressText(bool isAnalyze,
                                            const QString &stage,
                                            const QString &detail,
                                            int percent) const {
    QString prefix = isAnalyze ? trBi("静态分析", "Analyzing") : trBi("测试执行", "Testing");
    QString stageLabel;
    if (stage == QLatin1String("hashing")) {
        stageLabel = trBi("计算安装包 SHA256 校验和", "Computing SHA-256 checksum");
    } else if (stage == QLatin1String("control")) {
        stageLabel = trBi("读取 DEBIAN/control 元数据", "Reading DEBIAN/control metadata");
    } else if (stage == QLatin1String("scanning")) {
        stageLabel = trBi("流式扫描安装包结构（不落盘冗余文件）", "Streaming package entries (selective)");
    } else if (stage == QLatin1String("parsing") || stage == QLatin1String("parse")) {
        stageLabel = trBi("解析启动入口、PE 与注册表", "Parsing entries, PE & registry");
    } else if (stage == QLatin1String("parse_cached")) {
        stageLabel = trBi("复用已完成静态分析清单", "Reusing analyzed manifest");
    } else if (stage == QLatin1String("unpack_cache")) {
        stageLabel = trBi("命中本地只读沙箱缓存", "Hit local read-only sandbox cache");
    } else if (stage == QLatin1String("unpacking")) {
        stageLabel = trBi("解压只读沙箱镜像到缓存", "Extracting read-only sandbox cache");
    } else if (stage == QLatin1String("plan")) {
        stageLabel = trBi("编译与冻结测试计划", "Compiling & freezing test plan");
    } else if (stage == QLatin1String("ai_plan")) {
        stageLabel = trBi("AI 文档检索与全量用例编写", "AI doc retrieval & case authoring");
    } else if (stage == QLatin1String("execute")) {
        stageLabel = trBi("执行测试用例", "Executing test cases");
    } else if (stage == QLatin1String("login_takeover")) {
        stageLabel = trBi("等待人工 VNC 登录接管", "Waiting for VNC login takeover");
    } else if (stage == QLatin1String("ai_explore")) {
        stageLabel = trBi("AI 高强度动态探索", "AI runtime exploration");
    } else if (stage == QLatin1String("finalize")) {
        stageLabel = trBi("归档证据、清理沙箱并生成报告", "Archiving evidence & publishing report");
    } else if (stage == QLatin1String("done")) {
        stageLabel = trBi("完成", "Completed");
    } else {
        stageLabel = stage;
    }

    QString out = QStringLiteral("%1 · %2").arg(prefix, stageLabel);
    if (!detail.isEmpty()) {
        out += QStringLiteral(" — %1").arg(detail);
    }
    if (percent >= 0) {
        out += QStringLiteral(" (%1%)").arg(std::clamp(percent, 0, 100));
    }
    return out;
}

void MainWindow::updateProgressDisplay(bool active, int percent, const QString &text, bool showCancelAnalyze) {
    if (!m_progressStrip || !m_progressBar || !m_progressLabel) return;
    m_progressStrip->setVisible(active);
    if (!active) {
        m_progressBar->setRange(0, 100);
        m_progressBar->setValue(0);
        m_progressLabel->clear();
        if (m_btnCancelAnalyze) m_btnCancelAnalyze->setVisible(false);
        return;
    }
    if (percent < 0) {
        if (m_progressBar->maximum() != 0) {
            m_progressBar->setRange(0, 0); // Smooth macOS indeterminate progress animation
        }
    } else {
        if (m_progressBar->maximum() != 100) {
            m_progressBar->setRange(0, 100);
        }
        m_progressBar->setValue(std::clamp(percent, 0, 100));
    }
    m_progressLabel->setText(text);
    if (m_btnCancelAnalyze) {
        m_btnCancelAnalyze->setVisible(showCancelAnalyze);
        m_btnCancelAnalyze->setEnabled(showCancelAnalyze && !m_analyzeCancelFlag.load());
    }
}

void MainWindow::setAnalyzingState(bool analyzing) {
    m_analyzing = analyzing;
    if (m_glassHeader) m_glassHeader->setRunningPulse(m_running || m_analyzing);
    const bool busy = m_running || m_analyzing;
    m_btnAnalyze->setEnabled(!busy);
    m_btnBrowse->setEnabled(!busy);
    syncRetestControlsFromConfig();
    if (!analyzing && !m_running) {
        updateProgressDisplay(false, 0, QString(), false);
    }
    updateStartButtonState();
    updateClearResultsButtonState();
}

void MainWindow::startAnalyzeAsync(const QString &path) {
    if (m_running || m_closing) return;
    const QString trimmed = path.trimmed();
    if (trimmed.isEmpty()) {
        AnalyzeOutcome emptyOut;
        emptyOut.ok = false;
        emptyOut.error = trBi("请先指定被测 .deb 或程序入口路径。", "Please specify a .deb or entry path first.");
        applyAnalyzeOutcome(emptyOut, true);
        return;
    }
    if (m_analyzeWatcher.isRunning()) {
        m_analyzeCancelFlag.store(true);
        m_analyzeWatcher.disconnect();
        m_analyzeWatcher.waitForFinished();
        connect(&m_analyzeWatcher, &QFutureWatcher<AnalyzeOutcome>::finished, this, &MainWindow::onAnalyzeFinished);
    }

    m_editInput->setText(trimmed);
    m_analyzeCancelFlag.store(false);
    const quint64 gen = ++m_analyzeGen;
    m_watcherAnalyzeGen = gen;
    setAnalyzingState(true);

    const QString fname = QFileInfo(trimmed).fileName();
    const QString initText = formatStageProgressText(true, QStringLiteral("hashing"), fname, 0);
    updateProgressDisplay(true, 0, initText, true);
    statusBar()->showMessage(initText);

    m_analyzeWatcher.setFuture(QtConcurrent::run([this, gen, trimmed]() -> AnalyzeOutcome {
        AnalyzeOutcome out;
        out.inputPath = trimmed;
        const QFileInfo fi(trimmed);
        if (fi.exists()) {
            out.fileSize = fi.size();
            out.mtimeMs = fi.lastModified().toMSecsSinceEpoch();
        }
        auto cb = [this, gen](const AnalyzeProgress &ap) {
            QMetaObject::invokeMethod(this, [this, gen, ap]() {
                if (m_closing || gen != m_analyzeGen || !m_analyzing) return;
                const QString msg = formatStageProgressText(true, ap.stage, ap.detail, ap.percent);
                updateProgressDisplay(true, ap.percent, msg, true);
                statusBar()->showMessage(msg);
            }, Qt::QueuedConnection);
        };
        out.ok = PackageAnalyzer::analyze(trimmed, &out.manifest, &out.error, cb, &m_analyzeCancelFlag);
        out.cancelled = m_analyzeCancelFlag.load();
        return out;
    }));
}

void MainWindow::onCancelAnalyzeClicked() {
    if (!m_analyzing) return;
    m_analyzeCancelFlag.store(true);
    if (m_btnCancelAnalyze) m_btnCancelAnalyze->setEnabled(false);
    const QString msg = trBi("正在取消静态分析并清理临时文件...", "Cancelling static analysis and cleaning temporary files...");
    updateProgressDisplay(true, -1, msg, true);
    statusBar()->showMessage(msg);
}

void MainWindow::cancelAnalyzeForTesting() {
    onCancelAnalyzeClicked();
}

void MainWindow::onAnalyzeFinished() {
    if (m_closing || m_watcherAnalyzeGen != m_analyzeGen) {
        setAnalyzingState(false);
        return;
    }
    const AnalyzeOutcome out = m_analyzeWatcher.result();
    setAnalyzingState(false);
    applyAnalyzeOutcome(out, !out.cancelled);
}

void MainWindow::applyAnalyzeOutcome(const AnalyzeOutcome &outcome, bool showErrorDialog) {
    // Analyzing a package always clears previous test results so the tree shows ONLY the new target's cases!
    clearDisplayedResultsSilently();

    auto resetInvalidAnalysis = [&]() {
        m_analyzedInputPath.clear();
        m_analyzedFileSize = -1;
        m_analyzedMtimeMs = -1;
        m_manifest = AppManifest{};
        m_previewPlan = TestPlan{};
        m_planValid = false;
        m_planErrorHint.clear();
        {
            const QSignalBlocker blocker(m_comboEntry);
            m_comboEntry->clear();
        }
        m_treeModel->clear();
        updateEmptyPlaceholders();
        updateCompactConfigSummary();
        updateSummaryBanner();
        updateStartButtonState();
        updateClearResultsButtonState();
    };

    if (outcome.cancelled) {
        resetInvalidAnalysis();
        m_lastStatusMessage = trBi("已取消静态分析。", "Static analysis cancelled.");
        statusBar()->showMessage(m_lastStatusMessage, 5000);
        return;
    }

    if (!outcome.ok) {
        resetInvalidAnalysis();
        m_planErrorHint = outcome.error;
        updateStartButtonState();
        m_lastStatusMessage = trBi("静态分析失败：%1", "Static analysis failed: %1").arg(outcome.error);
        statusBar()->showMessage(m_lastStatusMessage, 8000);
        if (showErrorDialog) {
            QMessageBox::warning(this, trBi("静态分析失败", "Static Analysis Failed"), outcome.error);
        }
        return;
    }

    m_manifest = outcome.manifest;
    m_analyzedInputPath = outcome.inputPath;
    m_analyzedFileSize = outcome.fileSize;
    m_analyzedMtimeMs = outcome.mtimeMs;
    if (!m_hasOutcome) {
        ++m_activeRunGen;
        updateEmptyPlaceholders();
    }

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
    if (!m_manifest.warnings.isEmpty() && m_lblConstraintHint && m_lblConstraintHint->text().isEmpty()) {
        m_lblConstraintHint->setText(trBi("包结构预警：%1", "Package Warning: %1").arg(m_manifest.warnings.first()));
        m_lblConstraintHint->setVisible(true);
    }
    updateCompactConfigSummary();
    updateClearResultsButtonState();
    m_lastStatusMessage = m_hasOutcome
        ? trBi("已完成静态分析（%1 个入口，待测用例 %2 条）；当前仍保留上次测试结果，点击“开始测试”将运行新程序或点击“清空结果”清除。",
               "Static analysis complete (%1 entry(s), %2 planned cases); previous test results remain displayed until you start the next test or click Clear Results.")
              .arg(m_manifest.entries.size())
              .arg(m_previewPlan.cases.size())
        : trBi("已完成静态分析：发现 %1 个候选入口", "Static analysis complete: found %1 candidate entry(s)")
              .arg(m_manifest.entries.size());
    statusBar()->showMessage(m_lastStatusMessage, 7000);
}

bool MainWindow::analyzeInputPath(const QString &path, QString *errorOut) {
    if (errorOut) errorOut->clear();
    const QString trimmed = path.trimmed();
    AnalyzeOutcome out;
    out.inputPath = trimmed;
    if (trimmed.isEmpty()) {
        out.ok = false;
        out.error = trBi("请先指定被测 .deb 或程序入口路径。", "Please specify a .deb or entry path first.");
        applyAnalyzeOutcome(out, false);
        if (errorOut) *errorOut = out.error;
        return false;
    }
    m_editInput->setText(trimmed);
    const QFileInfo fi(trimmed);
    if (fi.exists()) {
        out.fileSize = fi.size();
        out.mtimeMs = fi.lastModified().toMSecsSinceEpoch();
    }
    out.ok = PackageAnalyzer::analyze(trimmed, &out.manifest, &out.error);
    applyAnalyzeOutcome(out, false);
    if (!out.ok && errorOut) {
        *errorOut = out.error;
    }
    return out.ok;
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
            *reasonOut = trBi("当前路径尚未完成有效静态分析，请先点击“开始分析”。",
                              "Current input path has not been analyzed; click 'Start Analysis' first.");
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
    if (m_lblConstraintHint) {
        m_lblConstraintHint->setVisible(!m_lblConstraintHint->text().trimmed().isEmpty());
    }
    const bool canStart = !m_running && !m_analyzing && !m_closing && ok;
    const QString tip = canStart
                            ? trBi("点击开始自动化测试", "Click to start automated verification")
                            : (reason.isEmpty() ? trBi("当前无法开始测试", "Cannot start test right now") : reason);
    m_btnStart->setEnabled(canStart);
    m_btnStart->setToolTip(tip);
    if (m_btnCompactStart) {
        m_btnCompactStart->setEnabled(canStart);
        m_btnCompactStart->setToolTip(tip);
    }
}

void MainWindow::onIntensityOrAiChanged() {
    rebuildPlanPreview();
    syncRetestControlsFromConfig();
}

void MainWindow::rebuildPlanPreview() {
    m_planValid = false;
    m_planErrorHint.clear();

    if (m_manifest.entries.isEmpty()) {
        m_previewPlan = TestPlan{};
        if (!m_hasOutcome) m_treeModel->clear();
        updateSummaryBanner();
        updateStartButtonState();
        return;
    }
    const int idx = m_comboEntry->currentIndex();
    if (idx < 0 || idx >= m_manifest.entries.size()) {
        m_previewPlan = TestPlan{};
        if (!m_hasOutcome) m_treeModel->clear();
        updateSummaryBanner();
        updateStartButtonState();
        return;
    }
    const auto &entry = m_manifest.entries[idx];
    if (!entry.valid) {
        m_previewPlan = TestPlan{};
        if (!m_hasOutcome) m_treeModel->clear();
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
        // Keep previous test results visible until the user explicitly clears results or starts the next test!
        if (!m_hasOutcome) {
            m_treeModel->loadPlan(plan);
            m_treeView->expandAll();
        }
    } else {
        m_previewPlan = TestPlan{};
        if (!m_hasOutcome) m_treeModel->clear();
        if (!bMsg.isEmpty()) {
            m_planErrorHint = bMsg;
        } else if (!errs.isEmpty()) {
            m_planErrorHint = errs.first().format();
        }
    }
    updateSummaryBanner();
    updateStartButtonState();
    syncRegressionSpecContext();
}

void MainWindow::onAiStudioCasesApplied(const AiAuthoringResult &result) {
    if (result.authoredCases.isEmpty() || m_previewPlan.cases.isEmpty()) return;
    QSet<QString> existingIds;
    for (const auto &c : m_previewPlan.cases) existingIds.insert(c.caseId);
    int merged = 0;
    for (TestCaseSpec tc : result.authoredCases) {
        if (existingIds.contains(tc.caseId) || tc.caseId.startsWith(QLatin1String("BASE-"))) continue;
        if (m_previewPlan.intensity == Intensity::Low && (tc.intensity == Intensity::High || tc.hasStressProfile)) {
            tc.intensity = Intensity::Low;
            tc.hasStressProfile = false;
            tc.stressProfile = QJsonObject{};
        }
        existingIds.insert(tc.caseId);
        m_previewPlan.cases.append(tc);
        ++merged;
    }
    if (!m_hasOutcome) {
        m_treeModel->loadPlan(m_previewPlan);
        m_treeView->expandAll();
    }
    updateSummaryBanner();
    if (merged > 0) {
        m_lastStatusMessage = trBi("已合并 %1 条 AI 文档用例，当前待测用例共 %2 条。",
                                   "Merged %1 AI doc-driven cases; total planned cases: %2.")
                                  .arg(merged).arg(m_previewPlan.cases.size());
        statusBar()->showMessage(m_lastStatusMessage, 8000);
    }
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
    if (m_running) {
        const int totalDisp = std::max(m_liveTotalPlanned, std::max(m_liveCompletedCount, m_treeModel ? m_treeModel->totalCaseCount() : 0));
        const QString curItem = m_liveRunningCaseId.isEmpty()
            ? trBi("准备 / 编排中", "Preparing / Authoring")
            : QStringLiteral("%1 · %2").arg(m_liveRunningCaseId, m_liveRunningCaseName.left(32));
        m_summaryLabel->setText(
            trBi("实时测试中 · 已完成: %1/%2 | 通过: %3 · 失败: %4 · 受阻: %5 · 其他: %6 | 当前执行: %7",
                 "Running Live · Progress: %1/%2 | Pass: %3 · Fail: %4 · Blocked: %5 · Other: %6 | Active: %7")
                .arg(m_liveCompletedCount)
                .arg(totalDisp)
                .arg(m_livePassCount)
                .arg(m_liveFailCount)
                .arg(m_liveBlockedCount)
                .arg(m_liveOtherCount)
                .arg(curItem));
    } else if (m_hasOutcome) {
        const auto &sum = m_lastOutcome.result.summary;
        const int authoredUiCnt = m_lastOutcome.result.aiExploration.value(QLatin1String("authored_ui_cases_count")).toInt(0);
        const QString authoredTag = authoredUiCnt > 0
            ? trBi(" | 登录后自动编排: %1 条", " | Post-Login Authored: %1").arg(authoredUiCnt)
            : QString();
        QString topBlockTag;
        if (!sum.topBlockReasons.isEmpty()) {
            QStringList parts;
            for (const auto &br : sum.topBlockReasons) {
                parts.append(QStringLiteral("%1×%2").arg(br.reasonCode).arg(br.count));
            }
            topBlockTag = trBi(" | 阻塞 Top3: %1", " | Top Blockers: %1").arg(parts.join(QStringLiteral(", ")));
        }
        const QString legacyTag = m_lastOutcome.result.isLegacyReport
            ? trBi(" | [历史 0.2 重算]", " | [Legacy 0.2 Recalculated]")
            : (m_runDoc.isHistorical ? trBi(" | [历史报告]", " | [Historical]") : QString());
        const QString publishTag = m_lastOutcome.published
            ? QString()
            : trBi(" | [报告发布失败]", " | [REPORT UNPUBLISHED]");
        const QString actualExecTxt = sum.actualExecutionRateText.isEmpty() ? sum.fixedCoverageRateText : sum.actualExecutionRateText;
        const QString effVerTxt = sum.effectiveVerificationRateText.isEmpty() ? QStringLiteral("N/A") : sum.effectiveVerificationRateText;
        m_summaryLabel->setText(
            trBi("实际执行: %1 | 有效验证: %2 | 结论: %3%4%5 | 运行: %6 | 清理: %7 | 固定通过(次级): %8 | 去重缺陷: %9 (P0:%10 P1:%11 P2:%12 P3:%13)%14%15",
                 "Actual Exec: %1 | Verified: %2 | Verdict: %3%4%5 | Run: %6 | Cleanup: %7 | Fixed Pass: %8 | Unique Defects: %9 (P0:%10 P1:%11 P2:%12 P3:%13)%14%15")
                .arg(actualExecTxt,
                     effVerTxt,
                     I18n::instance().verdictName(sum.verdict),
                     topBlockTag,
                     legacyTag,
                     toString(m_lastOutcome.result.runStatus),
                     toString(m_lastOutcome.result.cleanupStatus),
                     sum.fixedExecPassRateText)
                .arg(sum.totalUniqueDefects)
                .arg(sum.defectsBySeverity.value(Severity::P0, 0))
                .arg(sum.defectsBySeverity.value(Severity::P1, 0))
                .arg(sum.defectsBySeverity.value(Severity::P2, 0))
                .arg(sum.defectsBySeverity.value(Severity::P3, 0))
                .arg(authoredTag, publishTag));
    } else if (!m_previewPlan.cases.isEmpty()) {
        m_summaryLabel->setText(
            trBi("已冻结固定计划预览 · 分类: %1 | 生命周期: %2 | 共 %3 项适用用例（筛选视图不改变统计分母）",
                 "Frozen Plan Preview · Profile: %1 | Lifecycle: %2 | %3 total planned cases (view filters never alter denominators)")
                .arg(m_previewPlan.appProfile, toString(m_previewPlan.lifecycle))
                .arg(m_previewPlan.cases.size()));
    } else {
        m_summaryLabel->setText(
            trBi("就绪：选择 .deb/入口后点击“开始分析”，或点击右上角“打开报告...”查阅历史运行结果。",
                 "Ready: select a .deb/entry and click 'Start Analysis', or click 'Open Report...' to inspect historical runs."));
    }
    if (m_lblSidebarStatus) {
        const QString modeTxt = m_running
            ? trBi("状态：执行中", "State: Running")
            : (m_hasOutcome
                   ? trBi("当前结论：%1", "Verdict: %1").arg(I18n::instance().verdictName(m_lastOutcome.result.summary.verdict))
                   : trBi("状态：就绪", "State: Ready"));
        const QString prof = m_previewPlan.appProfile.isEmpty()
            ? (m_hasOutcome ? m_lastOutcome.result.plan.appProfile : QString())
            : m_previewPlan.appProfile;
        const QString profTxt = prof.isEmpty()
            ? trBi("模板：未分析", "Profile: —")
            : trBi("模板：%1", "Profile: %1").arg(prof);
        const QString traceTxt = (m_regSpecWidget && m_regSpecWidget->traceWineApiEnabled())
            ? trBi("追踪：+relay 诊断", "Trace: +relay ON")
            : trBi("追踪：正常关闭", "Trace: Normal OFF");
        m_lblSidebarStatus->setText(QStringLiteral("%1\n%2\n%3").arg(modeTxt, profTxt, traceTxt));
    }
}

void MainWindow::setRunningState(bool running) {
    m_running = running;
    if (m_glassHeader) m_glassHeader->setRunningPulse(m_running || m_analyzing);
    const bool busy = m_running || m_analyzing;
    m_btnAnalyze->setEnabled(!busy);
    m_btnBrowse->setEnabled(!busy);
    syncRetestControlsFromConfig();
    m_btnCancel->setEnabled(running);
    if (m_btnCompactCancel) m_btnCompactCancel->setEnabled(running);
    if (running) {
        m_runProgressHighWater = 1;
        setConfigExpanded(false);
        updateProgressDisplay(true,
                              1,
                              formatStageProgressText(false, QStringLiteral("parse"), QFileInfo(m_editInput->text().trimmed()).fileName(), 1),
                              false);
    } else if (!m_analyzing) {
        m_runProgressHighWater = 0;
        updateProgressDisplay(false, 0, QString(), false);
        if (activeWorkspacePage() == 0 && !m_cfgUserOverride) {
            setConfigExpanded(true);
        }
    }
    if (m_lblCaseDetailTitle) {
        m_lblCaseDetailTitle->setText(
            running
                ? trBi("实时执行记录与当前进度（点击上方树表行可查看单条详情）",
                       "Live Execution Log & Progress (select any row above for case details)")
                : trBi("用例执行详情与证据（点击上方树表行查看）",
                       "Case Execution Details & Evidence (select a row above)"));
    }
    updateStartButtonState();
    updateClearResultsButtonState();
    updateSummaryBanner();
}

void MainWindow::onStartTestClicked() {
    if (m_running || m_analyzing || m_runWatcher.isRunning() || m_closing) {
        return;
    }
    QString reason;
    if (!validateStartPreconditions(&reason)) {
        QMessageBox::warning(this, trBi("无法启动测试", "Cannot Start Test"), reason);
        return;
    }

    RunOptions opts;
    opts.inputPath = m_editInput->text().trimmed();
    if (m_analyzedInputPath == opts.inputPath && !m_manifest.entries.isEmpty()) {
        opts.precomputedManifest = m_manifest;
        opts.precomputedFileSize = m_analyzedFileSize;
        opts.precomputedMtimeMs = m_analyzedMtimeMs;
    }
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
    opts.enableAiDocAuthoring = opts.aiEnabled && m_aiConfig.enableDocDrivenAuthoring;
    opts.deepUiCrawl = opts.aiEnabled && (opts.intensity == Intensity::High) && m_aiConfig.deepUiCrawl;
    // Two-phase GUI workflow: Phase 1 ("开始测试") focuses on FIXED + AI_PLANNED tests and catalogs
    // discovered dynamic UI cases into authored_ui_cases.json WITHOUT executing them yet; once Phase 1
    // finishes, the user clicks "再测生成用例" to launch Phase 2 execution!
    opts.executeGeneratedDynamicCases = false;
    if (m_aiStudioWidget) {
        opts.tutorialFiles = m_aiStudioWidget->tutorialFiles();
        opts.tutorialVideos = m_aiStudioWidget->tutorialVideos();
        opts.tutorialUrls = m_aiStudioWidget->tutorialUrls();
        if (!opts.tutorialFiles.isEmpty() || !opts.tutorialVideos.isEmpty() || !opts.tutorialUrls.isEmpty()
            || !m_aiStudioWidget->webTutorialSearchEnabled()) {
            opts.webTutorialSearchExplicit = true;
            opts.enableWebTutorialSearch = m_aiStudioWidget->webTutorialSearchEnabled();
        }
        if (m_aiStudioWidget->hasAuthoredCasesForCurrentTarget()) {
            const AiAuthoringResult &ar = m_aiStudioWidget->lastResult();
            opts.extraPlannedCases = ar.authoredCases;
            QJsonObject sumObj = ar.toJson();
            sumObj.remove(QStringLiteral("cases"));
            sumObj.remove(QStringLiteral("transcript"));
            opts.precomputedAiAuthoringSummary = sumObj;
            opts.precomputedProductDocMarkdown = ar.productDoc.markdownDoc;
            if (ar.tutorialBundle.hasUsableContent() || !ar.tutorialBundle.sources.isEmpty()) {
                opts.precomputedTutorialBundle = ar.tutorialBundle;
            }
        }
    }
    opts.loginStrategy = m_comboLogin->currentData().toString();
    opts.retainSandbox = !m_chkAutoDeleteSandbox->isChecked();
    opts.readyTimeoutMsOverride = m_readyTimeoutOverrideMs;
    opts.stableWindowMsOverride = m_stableWindowOverrideMs;
    opts.useInstalledAppRoot = m_useInstalledAppRoot;
    if (m_regSpecWidget) {
        opts.requirementsPath = m_regSpecWidget->requirementsPath();
        opts.traceWineApi = m_regSpecWidget->traceWineApiEnabled();
        opts.traceModules = m_regSpecWidget->traceWineModules();
    }
    launchRunWithOptions(std::move(opts));
}

void MainWindow::onReplayFixedStressRequested(const QString &recipePath) {
    if (m_running || m_analyzing || m_runWatcher.isRunning() || m_closing) {
        return;
    }
    const QString inputPath = m_editInput->text().trimmed();
    if (inputPath.isEmpty()) {
        QMessageBox::warning(this, trBi("缺少安装包", "Input Package Required"),
                             trBi("请先在顶部输入栏选择要回放的目标 .deb 或程序入口。",
                                  "Please select the target .deb or entry path in the top bar first."));
        return;
    }
    RunOptions opts;
    opts.inputPath = inputPath;
    if (m_analyzedInputPath == opts.inputPath && !m_manifest.entries.isEmpty()) {
        opts.precomputedManifest = m_manifest;
        opts.precomputedFileSize = m_analyzedFileSize;
        opts.precomputedMtimeMs = m_analyzedMtimeMs;
    }
    opts.entryId = m_comboEntry->currentData().toString();
    opts.profilesDir = m_profilesDir;
    if (!m_reportBaseDirOverride.isEmpty()) {
        opts.reportBaseDir = m_reportBaseDirOverride;
    }
    opts.fixedStressReplay = true;
    opts.stressRecipePath = recipePath;
    opts.aiEnabled = false;
    opts.loginStrategy = m_comboLogin->currentData().toString();
    opts.retainSandbox = !m_chkAutoDeleteSandbox->isChecked();
    opts.readyTimeoutMsOverride = m_readyTimeoutOverrideMs;
    opts.stableWindowMsOverride = m_stableWindowOverrideMs;
    opts.useInstalledAppRoot = m_useInstalledAppRoot;
    if (m_regSpecWidget) {
        opts.traceWineApi = m_regSpecWidget->traceWineApiEnabled();
        opts.traceModules = m_regSpecWidget->traceWineModules();
    }
    selectWorkspacePage(1, true);
    launchRunWithOptions(std::move(opts));
}

void MainWindow::launchRunWithOptions(RunOptions opts) {
    opts.aiTransportFactory = m_testAiTransportFactory;
    opts.webFetchTransportFactory = m_testWebFetchTransportFactory;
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
    if (m_reportHtmlView) m_reportHtmlView->clear();
    if (m_caseDetailView) m_caseDetailView->clear();
    m_runDoc.clear();
    m_hasOutcome = false;
    m_liveCompletedCount = 0;
    m_livePassCount = 0;
    m_liveFailCount = 0;
    m_liveBlockedCount = 0;
    m_liveOtherCount = 0;
    m_liveRunningCaseId.clear();
    m_liveRunningCaseName.clear();
    m_liveCaseResultsById.clear();
    m_liveTimelineLines.clear();
    m_userPinnedInspectDuringRun = false;
    if (m_btnReportExportMd) m_btnReportExportMd->setEnabled(false);
    if (m_btnReportExportHtml) m_btnReportExportHtml->setEnabled(false);
    if (m_btnReportExportPdf) m_btnReportExportPdf->setEnabled(false);
    if (!m_previewPlan.cases.isEmpty()) {
        m_treeModel->loadPlan(m_previewPlan);
        expandAllCategoriesInView();
        m_liveTotalPlanned = m_treeModel->totalCaseCount();
    } else {
        m_treeModel->clear();
        m_liveTotalPlanned = 0;
    }
    setRunningState(true);
    appendLiveTimelineLine(
        trBi("测试已启动：%1（计划用例 %2 条，正在实时同步进度...）",
             "Test started: %1 (%2 planned cases, streaming live progress...)")
            .arg(QFileInfo(opts.inputPath).fileName())
            .arg(m_liveTotalPlanned));
    refreshLiveProgressDetailPane();

    // Thread-safe queued UI updates from background TestRunner, filtered by runGen
    opts.callbacks.onStage = [this, runGen](const QString &stage, const QString &detail) {
        QMetaObject::invokeMethod(this, [this, runGen, stage, detail]() {
            if (m_closing || runGen != m_activeRunGen) return;
            m_hudWidget->appendLog(stage, detail);
            appendLiveTimelineLine(QStringLiteral("[%1] %2").arg(stage, detail));
            refreshLiveProgressDetailPane();
            statusBar()->showMessage(QStringLiteral("[%1] %2").arg(stage, detail));
        }, Qt::QueuedConnection);
    };
    opts.callbacks.onProgress = [this, runGen](int percent, const QString &stage, const QString &detail) {
        QMetaObject::invokeMethod(this, [this, runGen, percent, stage, detail]() {
            if (m_closing || runGen != m_activeRunGen || !m_running) return;
            int effPct = percent;
            if (effPct >= 0) {
                effPct = std::clamp(effPct, m_runProgressHighWater, 100);
                m_runProgressHighWater = effPct;
            }
            const QString msg = formatStageProgressText(false, stage, detail, effPct);
            updateProgressDisplay(true, effPct, msg, false);
            if (stage != QLatin1String("execute")) {
                appendLiveTimelineLine(msg);
                refreshLiveProgressDetailPane();
            }
            statusBar()->showMessage(msg);
        }, Qt::QueuedConnection);
    };
    opts.callbacks.onPlanUpdated = [this, runGen](const QList<TestCaseSpec> &addedCases) {
        QMetaObject::invokeMethod(this, [this, runGen, addedCases]() {
            (void)applyPlanUpdateForGeneration(runGen, addedCases);
        }, Qt::QueuedConnection);
    };
    opts.callbacks.onCaseStarted = [this, runGen](const TestCaseSpec &spec) {
        QMetaObject::invokeMethod(this, [this, runGen, spec]() {
            (void)applyCaseStartForGeneration(runGen, spec);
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
    m_liveCaseResultsById.clear();
    m_liveRunningCaseId.clear();
    m_liveRunningCaseName.clear();
    m_userPinnedInspectDuringRun = false;
    m_runDoc.loadFromLiveOutcome(outcome);
    m_lastOutcome = m_runDoc.outcome;
    m_hasOutcome = true;
    loadGeneratedCatalogFromOutcome();
    setRunningState(false);
    renderActiveRunDocument();
    refreshRecentRunsList();
    if (m_lastOutcome.published && !m_lastOutcome.reportDir.isEmpty()) {
        persistLastDisplayedResult(m_lastOutcome.reportDir, false);
    }
    updateClearResultsButtonState();
    updateRetestGeneratedButtonState();
    syncRetestControlsFromConfig();
}

bool MainWindow::openReportDirectory(const QString &reportDir, QString *errorOut) {
    if (errorOut) errorOut->clear();
    QString err;
    RunDocument loaded;
    if (!loaded.loadFromReportDir(reportDir, &err)) {
        if (errorOut) *errorOut = err;
        m_lastStatusMessage = trBi("打开历史报告失败：%1", "Failed to open report: %1").arg(err);
        statusBar()->showMessage(m_lastStatusMessage, 8000);
        return false;
    }
    m_runDoc = std::move(loaded);
    m_lastOutcome = m_runDoc.outcome;
    m_hasOutcome = true;
    loadGeneratedCatalogFromOutcome();
    renderActiveRunDocument();
    persistLastDisplayedResult(m_runDoc.sourceDir, false);
    updateClearResultsButtonState();
    updateRetestGeneratedButtonState();
    syncRetestControlsFromConfig();
    m_lastStatusMessage = m_runDoc.outcome.result.isLegacyReport
        ? trBi("已按 Schema 0.3 只读重算加载历史 0.2 报告：%1",
               "Loaded legacy 0.2 report (read-only recalculated under Schema 0.3): %1")
              .arg(m_runDoc.sourceDir)
        : trBi("已加载历史报告：%1", "Loaded historical report: %1").arg(m_runDoc.sourceDir);
    statusBar()->showMessage(m_lastStatusMessage, 10000);
    return true;
}

void MainWindow::updateClearResultsButtonState() {
    if (!m_btnClearResults) return;
    const bool busy = m_running || m_analyzing || m_closing;
    m_btnClearResults->setEnabled(m_hasOutcome && !busy);
}

void MainWindow::persistLastDisplayedResult(const QString &reportDir, bool explicitlyCleared) {
    const bool useCustomIni = !m_uiStateFileOverride.isEmpty();
    if (!useCustomIni
        && (qEnvironmentVariableIsSet("WINEVERITY_IGNORE_SAVED_AI_CONFIG")
            || QCoreApplication::applicationName().startsWith(QLatin1String("test_")))) {
        return;
    }
    std::unique_ptr<QSettings> settings = useCustomIni
        ? std::make_unique<QSettings>(m_uiStateFileOverride, QSettings::IniFormat)
        : std::make_unique<QSettings>(QStringLiteral("WineVerity"), QStringLiteral("Workbench"));
    settings->setValue(QStringLiteral("results/explicitlyCleared"), explicitlyCleared);
    settings->setValue(QStringLiteral("results/lastReportDir"), explicitlyCleared ? QString() : reportDir);
    settings->sync();
}

bool MainWindow::restorePersistedLastResult() {
    const bool useCustomIni = !m_uiStateFileOverride.isEmpty();
    if (!useCustomIni
        && (qEnvironmentVariableIsSet("WINEVERITY_IGNORE_SAVED_AI_CONFIG")
            || QCoreApplication::applicationName().startsWith(QLatin1String("test_")))) {
        return false;
    }
    std::unique_ptr<QSettings> settings = useCustomIni
        ? std::make_unique<QSettings>(m_uiStateFileOverride, QSettings::IniFormat)
        : std::make_unique<QSettings>(QStringLiteral("WineVerity"), QStringLiteral("Workbench"));
    if (settings->value(QStringLiteral("results/explicitlyCleared"), false).toBool()) {
        return false;
    }
    const QString targetDir = settings->value(QStringLiteral("results/lastReportDir")).toString().trimmed();
    if (!targetDir.isEmpty() && QFileInfo(targetDir + QStringLiteral("/result.json")).isFile()) {
        return openReportDirectory(targetDir);
    }
    // First upgrade or CLI-generated run: automatically display the latest published report in reports dir!
    const QString baseDir = m_reportBaseDirOverride.isEmpty()
                                ? RunDocument::defaultReportsDir()
                                : m_reportBaseDirOverride;
    const QList<RecentRunEntry> recent = RunDocument::listRecentReports(baseDir, 1);
    if (!recent.isEmpty() && !recent.first().reportDir.isEmpty()) {
        return openReportDirectory(recent.first().reportDir);
    }
    return false;
}

void MainWindow::clearDisplayedResultsSilently() {
    if (m_running || m_analyzing || m_closing) return;
    ++m_activeRunGen;
    m_liveCaseResultsById.clear();
    m_liveTimelineLines.clear();
    m_liveRunningCaseId.clear();
    m_liveRunningCaseName.clear();
    m_liveTotalPlanned = 0;
    m_liveCompletedCount = 0;
    m_livePassCount = 0;
    m_liveFailCount = 0;
    m_liveBlockedCount = 0;
    m_liveOtherCount = 0;
    m_userPinnedInspectDuringRun = false;
    m_generatedCatalogCases.clear();
    m_generatedCatalogInputPath.clear();
    m_generatedCatalogEntryId.clear();
    m_runDoc.clear();
    m_lastOutcome = RunOutcome{};
    m_hasOutcome = false;
    if (m_hudWidget) m_hudWidget->clearAll();
    if (m_aiStudioWidget) m_aiStudioWidget->setPostLoginCatalogStats(0, 0, 0, {});
    if (m_reportView) m_reportView->clear();
    if (m_reportHtmlView) m_reportHtmlView->clear();
    if (m_caseDetailView) m_caseDetailView->clear();
    if (m_btnReportExportMd) m_btnReportExportMd->setEnabled(false);
    if (m_btnReportExportHtml) m_btnReportExportHtml->setEnabled(false);
    if (m_btnReportExportPdf) m_btnReportExportPdf->setEnabled(false);
    updateClearResultsButtonState();
    updateRetestGeneratedButtonState();
}

void MainWindow::loadGeneratedCatalogFromOutcome() {
    m_generatedCatalogCases.clear();
    m_generatedCatalogInputPath.clear();
    m_generatedCatalogEntryId.clear();
    if (!m_hasOutcome) return;

    m_generatedCatalogInputPath = !m_lastOutcome.result.manifest.inputPath.isEmpty()
        ? m_lastOutcome.result.manifest.inputPath
        : (m_editInput ? m_editInput->text().trimmed() : QString());
    m_generatedCatalogEntryId = m_lastOutcome.result.entryId;

    if (!m_lastOutcome.result.authoredUiCatalog.isEmpty()) {
        m_generatedCatalogCases = m_lastOutcome.result.authoredUiCatalog;
        return;
    }

    // Fallback: load from replay_bundle/authored_ui_cases.json on disk (e.g. when reopening a Phase-1 report)
    const QString baseDir = !m_runDoc.sourceDir.isEmpty() ? m_runDoc.sourceDir : m_lastOutcome.reportDir;
    if (baseDir.isEmpty()) return;
    const QString catPath = baseDir + QStringLiteral("/replay_bundle/authored_ui_cases.json");
    QFile f(catPath);
    if (!f.open(QIODevice::ReadOnly)) return;
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) return;
    const QJsonArray arr = doc.object().value(QLatin1String("cases")).toArray();
    for (const QJsonValue &v : arr) {
        if (!v.isObject()) continue;
        TestCaseSpec tc;
        QList<ValidationError> errs;
        if (PlanCompiler::parseCaseJson(v.toObject(), &tc, &errs)) {
            m_generatedCatalogCases.append(tc);
        }
    }
}

void MainWindow::updateRetestGeneratedButtonState() {
    const int n = m_generatedCatalogCases.size();
    const bool busy = m_running || m_analyzing || m_closing;
    const bool aiOn = m_chkAiEnabled && m_chkAiEnabled->isChecked();
    const QString effInput = (m_editInput && !m_editInput->text().trimmed().isEmpty())
        ? m_editInput->text().trimmed()
        : m_generatedCatalogInputPath;
    const bool hasInput = !effInput.isEmpty() && QFileInfo::exists(effInput);
    const bool canRun = !busy && aiOn && n > 0 && hasInput;
    const int plannedExec = (n > 0) ? std::min(n, std::max(1, m_aiConfig.maxExecDynamicCases)) : 0;

    QString tip;
    if (n <= 0) {
        tip = trBi("需先完成一轮 HIGH 高强度测试（自动扫描界面生成动态用例库）后，方可点击此按钮开始二轮实机再测。",
                   "Run Phase-1 HIGH test first to discover & catalog dynamic UI cases, then click here to run Phase 2.");
    } else if (!aiOn) {
        tip = trBi("已编录 %1 条动态用例，请先勾选「启用 AI 网关」后再开始二轮再测。",
                   "%1 generated cases ready; enable AI Gateway first to start Phase-2 retest.").arg(n);
    } else if (!hasInput) {
        tip = trBi("已编录 %1 条动态用例，但找不到原安装包路径，请在顶部重新选择安装包。",
                   "%1 generated cases ready, but original package path not found; select it above.").arg(n);
    } else {
        tip = trBi("点击开始第二阶段回放：将从首轮生成的 %1 条动态界面用例中实机执行 %2 条（受「动态回测数量」与「全量 3500 回测」控制）。",
                   "Start Phase-2 replay: executes %2 of %1 Phase-1 generated dynamic UI cases (controlled by Retest Count / Full 3500).")
                  .arg(n).arg(plannedExec);
    }

    if (m_btnRetestGenerated) {
        m_btnRetestGenerated->setText(
            n > 0
                ? trBi("▶ 开始回放生成用例 (%1)", "▶ Replay Gen (%1)").arg(n)
                : trBi("再测生成用例", "Retest Gen"));
        const QString desiredObj = canRun ? QStringLiteral("ApplePrimaryButton") : QString();
        if (m_btnRetestGenerated->objectName() != desiredObj) {
            m_btnRetestGenerated->setObjectName(desiredObj);
            m_btnRetestGenerated->style()->unpolish(m_btnRetestGenerated);
            m_btnRetestGenerated->style()->polish(m_btnRetestGenerated);
        }
        m_btnRetestGenerated->setEnabled(canRun);
        m_btnRetestGenerated->setToolTip(tip);
    }

    if (m_btnCompactRetest) {
        m_btnCompactRetest->setVisible(n > 0 && !busy);
        m_btnCompactRetest->setText(
            plannedExec >= n && n > 0
                ? trBi("▶ 全量回放 (%1)", "▶ Full Replay (%1)").arg(n)
                : trBi("▶ 回放用例 (%1/%2)", "▶ Replay (%1/%2)").arg(plannedExec).arg(n));
        m_btnCompactRetest->setEnabled(canRun);
        m_btnCompactRetest->setToolTip(tip);
    }

    if (m_phase2BannerCard) {
        const bool showBanner = (n > 0 && !busy);
        m_phase2BannerCard->setVisible(showBanner);
        if (showBanner) {
            if (m_lblPhase2Title) {
                const QString titleText = trBi("第二阶段就绪：已生成 %1 条待回放用例",
                                               "Phase 2 Ready: %1 Cases Ready to Replay")
                                              .arg(n);
                m_lblPhase2Title->setText(titleText);
                m_lblPhase2Title->setToolTip(titleText);
            }
            if (m_lblPhase2Sub) {
                QString subText;
                if (!aiOn) {
                    subText = trBi("请展开配置勾选「启用 AI 网关」即可点击右侧按钮启动二轮回放",
                                   "Enable AI Gateway in config to start Phase-2 replay");
                } else if (!hasInput) {
                    subText = trBi("未找到原安装包路径，请在顶部配置重新选择对应安装包后回放",
                                   "Re-select original package path in top config to start replay");
                } else if (plannedExec >= n) {
                    subText = trBi("已选全量回放：点右侧蓝色按钮直接回放全部 %1 条（无需再点“开始测试”）",
                                   "Full replay (%1) ready: click the blue button (do not re-run Start Test)")
                                  .arg(n);
                } else {
                    subText = trBi("将回放前 %1/%2 条；勾选右侧「全量 3500」再点蓝色按钮可全量回放",
                                   "Will replay %1/%2 cases; check 'Full 3500' to replay all, then click the blue button")
                                  .arg(plannedExec).arg(n);
                }
                m_lblPhase2Sub->setText(subText);
                m_lblPhase2Sub->setToolTip(subText);
            }
            if (m_btnBannerRetest) {
                m_btnBannerRetest->setText(
                    plannedExec >= n
                        ? trBi("▶ 开始全量回放 (%1)", "▶ Start Full Replay (%1)").arg(n)
                        : trBi("▶ 开始回放 (%1/%2)", "▶ Start Replay (%1/%2)").arg(plannedExec).arg(n));
                m_btnBannerRetest->setEnabled(canRun);
                m_btnBannerRetest->setToolTip(tip);
            }
        }
    }

    if (m_aiStudioWidget) {
        m_aiStudioWidget->setPostLoginReplayState(canRun, plannedExec, tip);
    }
}

void MainWindow::onRetestGeneratedCasesClicked() {
    if (m_running || m_analyzing || m_runWatcher.isRunning() || m_closing) {
        return;
    }
    if (m_generatedCatalogCases.isEmpty()) {
        QMessageBox::information(this,
                                 trBi("尚无已生成的动态用例", "No Generated Cases Available"),
                                 trBi("请先完成一轮高强度测试（自动扫描界面并生成动态用例库），完成后再点击“再测生成用例”。",
                                      "Complete a Phase-1 HIGH run first to generate the dynamic UI case catalog, then click Retest Gen."));
        return;
    }
    if (!m_chkAiEnabled || !m_chkAiEnabled->isChecked()) {
        QMessageBox::warning(this,
                             trBi("需先开启 AI 网关", "AI Gateway Required"),
                             trBi("请先勾选「启用 AI 网关」后再启动生成用例的二轮再测。",
                                  "Please enable AI Gateway before starting Phase-2 dynamic case retest."));
        return;
    }
    QString inputPath = m_editInput ? m_editInput->text().trimmed() : QString();
    if (inputPath.isEmpty() || !QFileInfo::exists(inputPath)) {
        inputPath = m_generatedCatalogInputPath;
    }
    if (inputPath.isEmpty() || !QFileInfo::exists(inputPath)) {
        QMessageBox::warning(this,
                             trBi("缺少目标安装包", "Target Package Missing"),
                             trBi("找不到原安装包或启动入口，请先在顶部输入栏选择对应安装包。",
                                  "Original package or launch entry not found; please select it in the top input bar."));
        return;
    }

    // Prioritize clean multi-char control labels first (matching DeepUiCrawler sampling quality).
    // Cases whose click targets are OCR noise fragments (shortcut column text like "CtrhC", single glyphs,
    // pure digits) are NOT real controls: exclude them at plan time and report the count honestly.
    auto hasNoiseClickTarget = [](const TestCaseSpec &c) -> bool {
        for (const StepSpec &st : c.steps) {
            if (st.action != QLatin1String("click")) continue;
            if (LocatorChain::isLikelyOcrNoiseLabel(st.params.value(QLatin1String("target_name")).toString())) {
                return true;
            }
        }
        return false;
    };
    QList<TestCaseSpec> replayable;
    replayable.reserve(m_generatedCatalogCases.size());
    int noiseExcluded = 0;
    for (const TestCaseSpec &tc : m_generatedCatalogCases) {
        if (hasNoiseClickTarget(tc)) {
            ++noiseExcluded;
        } else {
            replayable.append(tc);
        }
    }
    const int budget = std::min(replayable.size(), std::max(1, m_aiConfig.maxExecDynamicCases));
    auto isCleanLabel = [](const TestCaseSpec &c) -> bool {
        if (c.steps.isEmpty()) return false;
        const QString tn = c.steps.last().action == QLatin1String("click")
            ? c.steps.last().params.value(QLatin1String("target_name")).toString().trimmed()
            : c.steps.first().params.value(QLatin1String("target_name")).toString().trimmed();
        return tn.size() >= 2;
    };
    QList<TestCaseSpec> chosen;
    chosen.reserve(budget);
    for (int pass = 0; pass < 3 && chosen.size() < budget; ++pass) {
        for (const TestCaseSpec &tc : replayable) {
            if (chosen.size() >= budget) break;
            const bool clean = isCleanLabel(tc);
            const bool match = (pass == 0 && clean && tc.severity == Severity::P1)
                || (pass == 1 && clean && tc.severity != Severity::P1)
                || (pass == 2 && !clean);
            if (match) chosen.append(tc);
        }
    }

    RunOptions opts;
    opts.inputPath = inputPath;
    if (m_analyzedInputPath == opts.inputPath && !m_manifest.entries.isEmpty()) {
        opts.precomputedManifest = m_manifest;
        opts.precomputedFileSize = m_analyzedFileSize;
        opts.precomputedMtimeMs = m_analyzedMtimeMs;
    }
    opts.entryId = (m_comboEntry && m_comboEntry->currentIndex() >= 0)
        ? m_comboEntry->currentData().toString()
        : m_generatedCatalogEntryId;
    opts.explicitProfileId = m_comboProfile ? m_comboProfile->currentData().toString() : QString();
    opts.profilesDir = m_profilesDir;
    if (!m_reportBaseDirOverride.isEmpty()) {
        opts.reportBaseDir = m_reportBaseDirOverride;
    }
    opts.intensity = Intensity::High;
    opts.aiEnabled = true;
    opts.aiConfig = m_aiConfig;
    opts.aiConfig.enabled = true;
    opts.aiModel = m_aiConfig.model;
    opts.enableAiDocAuthoring = false;
    opts.deepUiCrawl = false;
    opts.executeGeneratedDynamicCases = false;
    opts.dynamicCatalogReplayMode = true;
    opts.dynamicReplayCases = chosen;
    opts.loginStrategy = m_comboLogin ? m_comboLogin->currentData().toString() : QStringLiteral("skip");
    opts.retainSandbox = m_chkAutoDeleteSandbox ? !m_chkAutoDeleteSandbox->isChecked() : false;
    opts.readyTimeoutMsOverride = m_readyTimeoutOverrideMs;
    opts.stableWindowMsOverride = m_stableWindowOverrideMs;
    opts.useInstalledAppRoot = m_useInstalledAppRoot;
    if (m_regSpecWidget) {
        opts.traceWineApi = m_regSpecWidget->traceWineApiEnabled();
        opts.traceModules = m_regSpecWidget->traceWineModules();
    }
    selectWorkspacePage(0, false);
    launchRunWithOptions(std::move(opts));
    if (noiseExcluded > 0) {
        m_lastStatusMessage = trBi("第二阶段回放已启动：执行 %1 条；已排除 %2 条 OCR 噪声标签用例（如快捷键列文字/单字碎片，非真实控件）。",
                                   "Phase-2 replay started: %1 case(s); excluded %2 OCR-noise label case(s) (shortcut text / glyph fragments, not real controls).")
                                  .arg(chosen.size()).arg(noiseExcluded);
        statusBar()->showMessage(m_lastStatusMessage, 12000);
    }
}

void MainWindow::clearCurrentResults() {
    if (m_running || m_analyzing || m_closing) return;
    clearDisplayedResultsSilently();
    persistLastDisplayedResult(QString(), true);

    if (m_planValid && !m_previewPlan.cases.isEmpty()) {
        m_treeModel->loadPlan(m_previewPlan);
        m_treeView->expandAll();
    } else {
        m_treeModel->clear();
    }
    updateEmptyPlaceholders();
    updateCompactConfigSummary();
    updateSummaryBanner();
    syncRegressionSpecContext();
    updateClearResultsButtonState();
    updateRetestGeneratedButtonState();
    syncRetestControlsFromConfig();
    m_lastStatusMessage = trBi("已清空当前显示的测试结果（历史报告文件仍保留在磁盘中）。",
                               "Cleared displayed test results (saved report files on disk remain intact).");
    statusBar()->showMessage(m_lastStatusMessage, 6000);
}

void MainWindow::onClearResultsClicked() {
    if (!m_hasOutcome || m_running || m_analyzing || m_closing) return;
    bool confirmed = false;
    if (m_confirmClearCallback) {
        confirmed = m_confirmClearCallback();
    } else {
        QMessageBox box(this);
        box.setIcon(QMessageBox::Question);
        box.setWindowTitle(trBi("确认清空当前测试结果", "Confirm Clear Test Results"));
        box.setText(trBi("确定要清空当前界面显示的测试结果吗？\n\n"
                         "仅会清除当前界面展示与重启自动恢复状态；已生成的历史报告文件仍保留在磁盘中，随时可通过“打开报告...”或“最近运行”重新查看。",
                         "Are you sure you want to clear the currently displayed test results?\n\n"
                         "Only the current view and auto-restore state will be cleared; saved report files on disk remain intact and can be reopened anytime."));
        QPushButton *btnConfirm = box.addButton(trBi("确认清空", "Clear Results"), QMessageBox::AcceptRole);
        QPushButton *btnCancel = box.addButton(trBi("取消", "Cancel"), QMessageBox::RejectRole);
        box.setDefaultButton(btnCancel);
        box.setEscapeButton(btnCancel);
        box.exec();
        confirmed = (box.clickedButton() == btnConfirm);
    }
    if (!confirmed) {
        m_lastStatusMessage = trBi("已取消清空操作，继续保留当前测试结果。",
                                   "Clear cancelled; current test results remain displayed.");
        statusBar()->showMessage(m_lastStatusMessage, 4000);
        return;
    }
    clearCurrentResults();
}

void MainWindow::persistAiConfigIfAllowed() {
    if (!m_aiConfigFileOverride.isEmpty()) {
        (void)AiConfig::saveToFile(m_aiConfigFileOverride, m_aiConfig);
        return;
    }
    if (qEnvironmentVariableIsSet("WINEVERITY_IGNORE_SAVED_AI_CONFIG")
        || QCoreApplication::applicationName().startsWith(QLatin1String("test_"))) {
        return;
    }
    (void)AiConfig::saveToFile(AiConfig::defaultConfigPath(), m_aiConfig);
}

void MainWindow::syncRetestControlsFromConfig() {
    const int cur = std::clamp(m_aiConfig.maxExecDynamicCases, 0, 5000);
    if (cur < 3500) {
        m_nonFullRetestCountBackup = std::max(0, cur);
    }
    const bool aiOn = m_chkAiEnabled && m_chkAiEnabled->isChecked();
    const auto intensity = m_comboIntensity
        ? static_cast<Intensity>(m_comboIntensity->currentData().toInt())
        : Intensity::Low;
    const bool isHigh = (intensity == Intensity::High);
    const bool busy = m_running || m_analyzing || m_closing;
    const int catCount = m_generatedCatalogCases.size();
    // Enforce strict AI + HIGH gate before Phase 1, and also unlock count / Full 3500 whenever
    // a Phase-1 generated catalog is already loaded (e.g., reopened historical report) with AI enabled.
    const bool canUseRetest = !busy && aiOn && (isHigh || catCount > 0);

    if (m_spinRetestCount) {
        const QSignalBlocker blocker(m_spinRetestCount);
        m_spinRetestCount->setValue(cur);
        m_spinRetestCount->setEnabled(canUseRetest);
    }
    if (m_chkFull3500Retest) {
        const QSignalBlocker blocker(m_chkFull3500Retest);
        m_chkFull3500Retest->setChecked(canUseRetest && cur >= 3500);
        m_chkFull3500Retest->setEnabled(canUseRetest);
    }
    if (m_spinBannerRetestCount) {
        const QSignalBlocker blocker(m_spinBannerRetestCount);
        m_spinBannerRetestCount->setValue(cur);
        m_spinBannerRetestCount->setEnabled(canUseRetest);
    }
    if (m_chkBannerFull3500) {
        const QSignalBlocker blocker(m_chkBannerFull3500);
        m_chkBannerFull3500->setChecked(canUseRetest && cur >= 3500);
        m_chkBannerFull3500->setEnabled(canUseRetest);
    }
    if (m_lblRetestHint) {
        if (!aiOn) {
            m_lblRetestHint->setText(
                trBi("需先开启「启用 AI 网关」并切至 HIGH 才可用；首轮测试将扫描界面生成用例库，完成后点「再测生成用例」二轮回测（日常抽样，发版前选 3500 全量）",
                     "Requires Enable AI + HIGH; Phase 1 catalogs discovered UI cases, then click 'Retest Gen' for Phase 2 (sampling for daily, Full 3500 before release)"));
        } else if (!isHigh) {
            m_lblRetestHint->setText(
                trBi("需将测试强度切至「高强度 (HIGH)」才可用；首轮扫描生成用例后，点「再测生成用例」按设定数量二轮回测（发版前选 3500 全量）",
                     "Switch to HIGH intensity; Phase 1 catalogs UI cases, then click 'Retest Gen' for Phase 2 (use Full 3500 before release)"));
        } else if (catCount > 0) {
            m_lblRetestHint->setText(
                cur >= 3500
                    ? trBi("首轮已生成 %1 条动态用例！当前已选全量 3500（发版前全界面深度覆盖），点击「再测生成用例」开始二轮实机回测",
                           "%1 generated cases ready! Full 3500 selected (pre-release deep coverage); click 'Retest Gen' to start Phase 2")
                          .arg(catCount)
                    : trBi("首轮已生成 %1 条动态用例！点击「再测生成用例」将实机执行 %2 条（日常快速验收保持抽样，发版前勾选全量 3500）",
                           "%1 generated cases ready! Click 'Retest Gen' to execute %2 (sampling for daily checks, Full 3500 before release)")
                          .arg(catCount)
                          .arg(std::min(catCount, std::max(1, cur))));
        } else if (cur >= 3500) {
            m_lblRetestHint->setText(
                trBi("说明：已设二轮全量 3500 回测（用于发版前全界面深度覆盖）；先点「开始测试」完成首轮并生成用例，结束后再点「再测生成用例」",
                     "Purpose: Phase-2 Full 3500 selected (pre-release deep coverage); run Phase 1 first to generate cases, then click 'Retest Gen'"));
        } else {
            m_lblRetestHint->setText(
                trBi("说明：首轮先测基础/AI 用例并扫描界面生成动态用例，完成后点「再测生成用例」执行（当前抽样 %1 条，日常快速验收用抽样，发版前勾全量 3500）",
                     "Purpose: Phase 1 runs base/AI cases & catalogs UI cases; then click 'Retest Gen' (%1 sample for daily checks, Full 3500 before release)")
                    .arg(cur));
        }
    }
    updateRetestGeneratedButtonState();
    updateCompactConfigSummary();
}

void MainWindow::onRetestCountChanged(int value) {
    const bool aiOn = m_chkAiEnabled && m_chkAiEnabled->isChecked();
    const bool isHigh = m_comboIntensity
        && static_cast<Intensity>(m_comboIntensity->currentData().toInt()) == Intensity::High;
    const bool hasCatalog = !m_generatedCatalogCases.isEmpty();
    if (m_running || m_analyzing || m_closing || !aiOn || (!isHigh && !hasCatalog)) {
        syncRetestControlsFromConfig();
        return;
    }
    const int clamped = std::clamp(value, 0, 5000);
    m_aiConfig.maxExecDynamicCases = clamped;
    if (clamped > 0) {
        m_aiConfig.deepUiCrawl = true;
    }
    if (clamped > m_aiConfig.maxAuthoredUiCases) {
        m_aiConfig.maxAuthoredUiCases = clamped;
    }
    persistAiConfigIfAllowed();
    syncRetestControlsFromConfig();
}

void MainWindow::onFull3500RetestToggled(bool checked) {
    const bool aiOn = m_chkAiEnabled && m_chkAiEnabled->isChecked();
    const bool isHigh = m_comboIntensity
        && static_cast<Intensity>(m_comboIntensity->currentData().toInt()) == Intensity::High;
    const bool hasCatalog = !m_generatedCatalogCases.isEmpty();
    if (m_running || m_analyzing || m_closing || !aiOn || (!isHigh && !hasCatalog)) {
        syncRetestControlsFromConfig();
        return;
    }
    if (checked) {
        bool confirmed = false;
        if (m_confirmFull3500Callback) {
            confirmed = m_confirmFull3500Callback();
        } else {
            QMessageBox box(this);
            box.setIcon(QMessageBox::Question);
            box.setWindowTitle(trBi("确认开启全量 3500 回测", "Confirm Full 3500 Retest"));
            box.setText(trBi("确定要将动态实机回测数量切换为 3500 条全量回测吗？\n\n"
                             "• 开启后将在 HIGH 高强度模式下自动执行全部编排用例（上限 3500 条），运行耗时可能达到 20–40 分钟以上；\n"
                             "• 若只需日常快速验证，可保持抽样执行（例如 30–100 条），其余用例仍会自动编录保存供后续回放。",
                             "Switch dynamic live retest count to Full 3500 cases?\n\n"
                             "• In HIGH mode, this executes all authored UI cases up to 3500 (may take 20–40+ minutes);\n"
                             "• For fast routine runs, keep sampling (e.g. 30–100 cases); remaining cases are still cataloged for replay."));
            QPushButton *btnYes = box.addButton(trBi("开启 3500 全量回测", "Enable Full 3500"), QMessageBox::AcceptRole);
            QPushButton *btnNo = box.addButton(trBi("保持当前抽样", "Keep Current Sample"), QMessageBox::RejectRole);
            box.setDefaultButton(btnNo);
            box.setEscapeButton(btnNo);
            box.exec();
            confirmed = (box.clickedButton() == btnYes);
        }
        if (!confirmed) {
            syncRetestControlsFromConfig();
            m_lastStatusMessage = trBi("已取消全量 3500 回测，保持当前 %1 条抽样设置。",
                                       "Cancelled full 3500 retest; keeping %1 sample cases.")
                                      .arg(m_aiConfig.maxExecDynamicCases);
            statusBar()->showMessage(m_lastStatusMessage, 4000);
            return;
        }
        if (m_aiConfig.maxExecDynamicCases < 3500) {
            m_nonFullRetestCountBackup = std::max(0, m_aiConfig.maxExecDynamicCases);
        }
        m_aiConfig.maxExecDynamicCases = 3500;
        m_aiConfig.maxAuthoredUiCases = std::max(3500, m_aiConfig.maxAuthoredUiCases);
        m_aiConfig.deepUiCrawl = true;
        persistAiConfigIfAllowed();
        syncRetestControlsFromConfig();
        m_lastStatusMessage = trBi("已开启全量 3500 回测（动态实机执行上限已设为 3500 条）。",
                                   "Full 3500 retest enabled (dynamic live execution cap set to 3500).");
        statusBar()->showMessage(m_lastStatusMessage, 5000);
    } else {
        const int restored = (m_nonFullRetestCountBackup > 0 && m_nonFullRetestCountBackup < 3500)
                                 ? m_nonFullRetestCountBackup
                                 : 30;
        m_aiConfig.maxExecDynamicCases = restored;
        persistAiConfigIfAllowed();
        syncRetestControlsFromConfig();
        m_lastStatusMessage = trBi("已关闭全量 3500 回测，恢复为单次实机抽样 %1 条。",
                                   "Disabled full 3500 retest; restored live sample cap to %1.")
                                  .arg(restored);
        statusBar()->showMessage(m_lastStatusMessage, 4000);
    }
}

void MainWindow::onOpenReportDirClicked() {
    if (m_running || m_analyzing || m_closing) return;
    const QString baseDir = m_reportBaseDirOverride.isEmpty()
                                ? RunDocument::defaultReportsDir()
                                : m_reportBaseDirOverride;
    const QString dir = QFileDialog::getExistingDirectory(
        this,
        trBi("选择历史测试报告目录（包含 result.json）", "Select Historical Report Directory (containing result.json)"),
        QDir(baseDir).exists() ? baseDir : QDir::homePath());
    if (dir.isEmpty()) return;
    QString err;
    if (!openReportDirectory(dir, &err)) {
        QMessageBox::warning(this,
                             trBi("打开报告失败", "Failed to Open Report"),
                             err);
    }
}

void MainWindow::refreshRecentRunsList() {
    if (!m_comboRecentRuns) return;
    const QString baseDir = m_reportBaseDirOverride.isEmpty()
                                ? RunDocument::defaultReportsDir()
                                : m_reportBaseDirOverride;
    const QList<RecentRunEntry> entries = RunDocument::listRecentReports(baseDir, 20);
    const QSignalBlocker blocker(m_comboRecentRuns);
    m_comboRecentRuns->clear();
    m_comboRecentRuns->addItem(
        entries.isEmpty()
            ? trBi("最近运行 (0)", "Recent Runs (0)")
            : trBi("最近运行 (%1)", "Recent Runs (%1)").arg(entries.size()),
        QString());
    for (const auto &e : entries) {
        const QString legacyMark = e.isLegacy ? QStringLiteral(" [0.2]") : QString();
        const QString shortId = e.runId.size() > 16 ? e.runId.right(12) : e.runId;
        const QString label = QStringLiteral("%1 · %2 · %3%4")
                                  .arg(e.appName.isEmpty() ? shortId : e.appName,
                                       e.verdictText,
                                       e.actualExecutionText.isEmpty() ? QStringLiteral("-") : e.actualExecutionText,
                                       legacyMark);
        m_comboRecentRuns->addItem(label, e.reportDir);
        m_comboRecentRuns->setItemData(m_comboRecentRuns->count() - 1, e.reportDir, Qt::ToolTipRole);
    }
    m_comboRecentRuns->setCurrentIndex(0);
}

void MainWindow::onRecentRunSelected(int index) {
    if (!m_comboRecentRuns || index <= 0) return;
    const QString dir = m_comboRecentRuns->itemData(index).toString();
    if (dir.isEmpty()) return;
    QString err;
    if (!openReportDirectory(dir, &err)) {
        QMessageBox::warning(this,
                             trBi("打开历史报告失败", "Failed to Open Historical Report"),
                             err);
    }
}

void MainWindow::renderActiveRunDocument() {
    if (!m_runDoc.hasDocument) {
        updateEmptyPlaceholders();
        return;
    }

    if (!m_lastOutcome.result.plan.cases.isEmpty()) {
        m_treeModel->loadPlan(m_lastOutcome.result.plan);
    } else {
        m_treeModel->clear();
    }
    m_treeModel->applyResults(m_lastOutcome.result.cases);
    const QList<TestCaseSpec> &catalogCases = !m_lastOutcome.result.authoredUiCatalog.isEmpty()
        ? m_lastOutcome.result.authoredUiCatalog
        : m_generatedCatalogCases;
    if (!catalogCases.isEmpty()) {
        m_treeModel->appendCatalogCases(catalogCases);
    }
    if (m_treeModel->totalCaseCount() <= 400) {
        m_treeView->expandAll();
    } else {
        for (int r = 0; r < m_filterProxy->rowCount(); ++r) {
            m_treeView->expand(m_filterProxy->index(r, 0));
        }
    }
    if (m_aiStudioWidget) {
        const QJsonObject ex = m_lastOutcome.result.aiExploration;
        QStringList samples;
        for (const QJsonValue &v : ex.value(QLatin1String("sample_ui_paths")).toArray()) {
            samples.append(v.toString());
        }
        const int controlsDisc = ex.value(QLatin1String("controls_discovered")).toInt();
        const int subitemsDisc = ex.value(QLatin1String("subitems_discovered")).toInt();
        const int authoredCnt = std::max(ex.value(QLatin1String("authored_ui_cases_count")).toInt(),
                                         catalogCases.size());
        m_aiStudioWidget->setPostLoginCatalogStats(controlsDisc, subitemsDisc, authoredCnt, samples);
    }

    if (m_runDoc.isHistorical) {
        m_hudWidget->clearAll();
        for (const QString &line : m_runDoc.recentEventLines) {
            m_hudWidget->appendLog(QStringLiteral("history"), line);
        }
    }
    m_hudWidget->updateTelemetry(m_lastOutcome.result.telemetry);

    if (m_btnReportExportMd) m_btnReportExportMd->setEnabled(true);
    if (m_btnReportExportHtml) m_btnReportExportHtml->setEnabled(true);
    if (m_btnReportExportPdf) m_btnReportExportPdf->setEnabled(true);

    updateCompactConfigSummary();
    updateSummaryBanner();
    syncRegressionSpecContext();

    // Auto-select the first meaningful executed case (preferring FAIL/BLOCKED) so the bottom detail
    // pane immediately shows real case evidence instead of reverting to an empty prompt!
    if (m_treeView && m_filterProxy && m_filterProxy->rowCount() > 0) {
        QModelIndex pickIdx;
        for (int r = 0; r < m_filterProxy->rowCount() && !pickIdx.isValid(); ++r) {
            const QModelIndex catIdx = m_filterProxy->index(r, 0);
            const int cnt = m_filterProxy->rowCount(catIdx);
            for (int c = 0; c < cnt; ++c) {
                const QModelIndex leaf = m_filterProxy->index(c, 0, catIdx);
                const int st = leaf.data(CaseTreeModel::RoleStatus).toInt();
                if (leaf.data(CaseTreeModel::RoleExecuted).toBool()
                    && (st == static_cast<int>(CaseStatus::Fail) || st == static_cast<int>(CaseStatus::Blocked))) {
                    pickIdx = leaf;
                    break;
                }
            }
        }
        if (!pickIdx.isValid()) {
            const QModelIndex firstCat = m_filterProxy->index(0, 0);
            if (m_filterProxy->rowCount(firstCat) > 0) {
                pickIdx = m_filterProxy->index(0, 0, firstCat);
            }
        }
        if (pickIdx.isValid()) {
            m_programmaticTreeSelect = true;
            m_treeView->setCurrentIndex(pickIdx);
            m_programmaticTreeSelect = false;
        }
    }
    onTreeSelectionChanged();

    const QString md = m_runDoc.markdownReport.isEmpty()
                           ? ReportWriter::renderMarkdown(m_lastOutcome.result)
                           : m_runDoc.markdownReport;
    if (m_lastOutcome.published) {
        m_reportView->setPlainText(md);
        if (m_reportHtmlView) {
            m_reportHtmlView->setHtml(m_runDoc.htmlReport.isEmpty()
                                          ? ReportWriter::renderHtml(m_lastOutcome.result)
                                          : m_runDoc.htmlReport);
        }
        if (!m_runDoc.isHistorical) {
            m_lastStatusMessage =
                trBi("测试结束：%1 · 报告已留存至 %2", "Test finished: %1 · Report saved to %2")
                    .arg(I18n::instance().verdictName(m_lastOutcome.result.summary.verdict), m_lastOutcome.reportDir);
            statusBar()->showMessage(m_lastStatusMessage, 10000);
        }
    } else {
        const QString errText = m_lastOutcome.publishError.isEmpty()
            ? trBi("未知写入错误", "Unknown write error")
            : m_lastOutcome.publishError;
        const bool dirExists = !m_lastOutcome.reportDir.isEmpty() && QFileInfo(m_lastOutcome.reportDir).isDir();
        const QString usablePathHint = dirExists
            ? trBi("实际目录状态：目录存在但未完成发布（不可作归档读取）：%1；可在“报告与 PDF 导出”页另存为 Markdown / HTML / PDF。",
                   "Actual path status: directory exists but publish did not complete (not a valid archive): %1; export from Report page as Markdown / HTML / PDF.")
                  .arg(m_lastOutcome.reportDir)
            : trBi("实际目录状态：未生成可用报告目录（原目标：%1）；可在“报告与 PDF 导出”页另存为 Markdown / HTML / PDF。",
                   "Actual path status: no usable report directory created (target: %1); export from Report page as Markdown / HTML / PDF.")
                  .arg(m_lastOutcome.reportDir);

        const QString banner =
            trBi("> [警告] 报告发布失败（%1）\n> 失败原因：%2\n> %3\n\n",
                 "> [WARNING] Report publish failed (%1)\n> Reason: %2\n> %3\n\n")
                .arg(I18n::instance().verdictName(m_lastOutcome.result.summary.verdict), errText, usablePathHint);
        const QString fullMd = banner + md;
        m_reportView->setPlainText(fullMd);
        if (m_reportHtmlView) {
            m_reportHtmlView->setHtml(ReportWriter::markdownToHtml(fullMd));
        }

        m_lastStatusMessage =
            trBi("报告发布失败（结论：%1）· 原因：%2 · %3",
                 "Report publish failed (Verdict: %1) · Reason: %2 · %3")
                .arg(I18n::instance().verdictName(m_lastOutcome.result.summary.verdict), errText, usablePathHint);
        m_hudWidget->appendLog(QStringLiteral("publish_error"), m_lastStatusMessage);
        statusBar()->showMessage(m_lastStatusMessage, 15000);
    }
}

void MainWindow::onTreeSelectionChanged() {
    if (!m_treeView || !m_caseDetailView) return;
    if (m_programmaticTreeSelect) return;
    const QModelIndex cur = m_treeView->currentIndex();
    if (!cur.isValid() || cur.data(CaseTreeModel::RoleIsCategory).toBool()) {
        if (m_running) {
            m_userPinnedInspectDuringRun = false;
            refreshLiveProgressDetailPane();
            return;
        }
        updateCaseDetailPane(QString());
        return;
    }
    const QString caseId = cur.data(CaseTreeModel::RoleCaseId).toString();
    if (m_running) {
        m_userPinnedInspectDuringRun = (caseId != m_liveRunningCaseId);
        if (!m_userPinnedInspectDuringRun) {
            refreshLiveProgressDetailPane();
            return;
        }
    }
    updateCaseDetailPane(caseId);
}

void MainWindow::updateCaseDetailPane(const QString &caseId) {
    if (!m_caseDetailView) return;
    if (caseId.isEmpty()) {
        if (m_running) {
            refreshLiveProgressDetailPane();
            return;
        }
        m_caseDetailView->setPlainText(
            m_hasOutcome
                ? trBi("请在上方树表中点击任意具体用例行，查看完整状态、派发/验证拆分、归因、定位方式与证据路径。",
                       "Select any test case row above to inspect status, dispatch/verification split, attribution, locator, and evidence paths.")
                : trBi("尚无运行结果。请先选择安装包并点击“开始分析”运行测试，或点击右上角“打开报告...”载入历史报告。",
                       "No execution results yet. Select a package, click 'Start Analysis' and run tests, or click 'Open Report...' to inspect a historical report."));
        return;
    }

    const CaseResult *cr = m_runDoc.findCaseById(caseId);
    CaseResult liveCopy;
    if (!cr) {
        auto liveIt = m_liveCaseResultsById.constFind(caseId);
        if (liveIt != m_liveCaseResultsById.constEnd()) {
            liveCopy = liveIt.value();
            cr = &liveCopy;
        }
    }
    if (!cr) {
        if (m_running && caseId == m_liveRunningCaseId) {
            refreshLiveProgressDetailPane();
            return;
        }
        // Show planned case preview if not yet executed
        for (const auto &tc : m_previewPlan.cases) {
            if (tc.caseId == caseId) {
                QStringList lines;
                lines << QStringLiteral("%1 — %2").arg(tc.caseId, tc.name);
                lines << trBi("状态: 待执行 | 等级: %1 | 必测: %2 | 来源: %3",
                              "Status: Pending | Severity: %1 | Required: %2 | Source: %3")
                             .arg(toString(tc.severity),
                                  tc.required ? trBi("是", "Yes") : trBi("否", "No"),
                                  toString(tc.source));
                lines << trBi("步骤数: %1 | 前置依赖: %2", "Steps: %1 | Dependencies: %2")
                             .arg(tc.steps.size())
                             .arg(tc.dependsOn.isEmpty() ? QStringLiteral("-") : tc.dependsOn.join(QStringLiteral(", ")));
                m_caseDetailView->setPlainText(lines.join(QLatin1Char('\n')));
                return;
            }
        }
        m_caseDetailView->setPlainText(trBi("用例 %1 尚未产生执行结果。", "Case %1 has no execution result yet.").arg(caseId));
        return;
    }

    QStringList lines;
    lines << QStringLiteral("%1 — %2").arg(cr->caseId, cr->name);
    lines << trBi("状态: %1 | 派发: %2 | 验证: %3 | 归因: %4 | 耗时: %5 ms",
                  "Status: %1 | Dispatch: %2 | Verification: %3 | Attribution: %4 | Duration: %5 ms")
                 .arg(I18n::instance().statusName(cr->status),
                      toString(cr->dispatchStatus),
                      toString(cr->verificationStatus),
                      toString(cr->attribution))
                 .arg(cr->durationMs);
    if (!cr->reasonCode.isEmpty() || !cr->rootCauseCase.isEmpty()) {
        lines << trBi("原因码: %1 | 根因用例: %2 | 根因步骤: %3",
                      "Reason Code: %1 | Root Cause Case: %2 | Root Cause Step: %3")
                     .arg(cr->reasonCode.isEmpty() ? QStringLiteral("-") : cr->reasonCode,
                          cr->rootCauseCase.isEmpty() ? QStringLiteral("-") : cr->rootCauseCase,
                          cr->rootCauseStep.isEmpty() ? QStringLiteral("-") : cr->rootCauseStep);
    }
    if (!cr->locatorUsed.isEmpty() || cr->locatorConfidence > 0.0) {
        lines << trBi("定位策略: %1 (置信度: %2)", "Locator: %1 (Confidence: %2)")
                     .arg(cr->locatorUsed.isEmpty() ? QStringLiteral("-") : cr->locatorUsed)
                     .arg(cr->locatorConfidence, 0, 'f', 2);
    }
    if (!cr->detail.isEmpty()) {
        lines << trBi("详情: %1", "Detail: %1").arg(cr->detail);
    }
    if (!cr->evidencePaths.isEmpty()) {
        lines << trBi("证据文件: %1", "Evidence: %1").arg(cr->evidencePaths.join(QStringLiteral(", ")));
    }
    m_caseDetailView->setPlainText(lines.join(QLatin1Char('\n')));
}

void MainWindow::updateEmptyPlaceholders() {
    if (m_hasOutcome) return;
    const QString htmlHint = trBi(
        "<div style='padding:28px; color:#6E6E73; font-family:sans-serif;'>"
        "<h3 style='margin-top:0;'>尚未加载测试报告</h3>"
        "<p>您可以：</p>"
        "<ul>"
        "<li>在左侧 <b>用例与分级树表</b> 页面导入 .deb / 启动入口并运行测试；或</li>"
        "<li>点击右上角 <b>打开报告...</b> 或从 <b>最近运行</b> 下拉菜单直接查看历史报告（支持 Schema 0.3 与旧版 0.2 只读重算）。</li>"
        "</ul></div>",
        "<div style='padding:28px; color:#6E6E73; font-family:sans-serif;'>"
        "<h3 style='margin-top:0;'>No Test Report Loaded Yet</h3>"
        "<p>You can:</p>"
        "<ul>"
        "<li>Import a .deb / launch entry on the <b>Cases &amp; Severity Tree</b> page and run a test; or</li>"
        "<li>Click <b>Open Report...</b> or select a run from <b>Recent Runs</b> in the top bar (supports Schema 0.3 and read-only Legacy 0.2 recalculation).</li>"
        "</ul></div>");
    if (m_reportHtmlView) m_reportHtmlView->setHtml(htmlHint);
    if (m_reportView) {
        m_reportView->setPlainText(trBi(
            "尚无报告内容。运行测试或通过右上角“打开报告...”加载已有报告目录后，此处将显示标准 Markdown 源码。",
            "No report loaded yet. Run a test or click 'Open Report...' in the top bar to inspect standard Markdown output here."));
    }
    updateCaseDetailPane(QString());
}

bool MainWindow::exportLastReportToHtml(const QString &destPath, QString *errorOut) const {
    if (errorOut) errorOut->clear();
    if (!m_hasOutcome) {
        if (errorOut) *errorOut = trBi("尚无已完成的测试报告。", "No completed test report available.");
        return false;
    }
    const QString title = QStringLiteral("WineVerity 测试报告 - %1 (%2)")
                              .arg(m_lastOutcome.result.appName.isEmpty() ? QStringLiteral("Application") : m_lastOutcome.result.appName,
                                   m_lastOutcome.result.runId);
    return ReportWriter::exportHtml(ReportWriter::renderMarkdown(m_lastOutcome.result), destPath, title, errorOut);
}

bool MainWindow::exportLastReportToPdf(const QString &destPath, QString *errorOut) const {
    if (errorOut) errorOut->clear();
    if (!m_hasOutcome) {
        if (errorOut) *errorOut = trBi("尚无已完成的测试报告。", "No completed test report available.");
        return false;
    }
    return ReportWriter::exportPdf(m_lastOutcome.result, destPath, errorOut);
}

bool MainWindow::convertMarkdownFileToPdf(const QString &srcMdPath,
                                          const QString &destPdfPath,
                                          QString *errorOut) const {
    if (errorOut) errorOut->clear();
    QFile f(srcMdPath);
    if (!f.open(QIODevice::ReadOnly)) {
        if (errorOut) {
            *errorOut = trBi("无法读取 Markdown 文件：%1 (%2)", "Cannot read Markdown file: %1 (%2)")
                            .arg(srcMdPath, f.errorString());
        }
        return false;
    }
    const QString md = QString::fromUtf8(f.readAll());
    const QString title = QFileInfo(srcMdPath).completeBaseName();
    return ReportWriter::markdownToPdf(md, destPdfPath, title, errorOut);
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
    statusBar()->showMessage(trBi("已导出 Markdown 报告：%1", "Markdown report exported: %1").arg(dest), 5000);
}

void MainWindow::onExportHtmlClicked() {
    if (!m_hasOutcome) return;
    QString dest = QFileDialog::getSaveFileName(
        this,
        trBi("导出 HTML 测试报告", "Export HTML Test Report"),
        m_lastOutcome.result.runId + QStringLiteral(".html"),
        QStringLiteral("HTML (*.html *.htm)"));
    if (dest.isEmpty()) return;
    if (!dest.endsWith(QLatin1String(".html"), Qt::CaseInsensitive)
        && !dest.endsWith(QLatin1String(".htm"), Qt::CaseInsensitive)) {
        dest += QStringLiteral(".html");
    }
    QString err;
    if (!exportLastReportToHtml(dest, &err)) {
        QMessageBox::warning(this, trBi("导出 HTML 失败", "HTML Export Failed"), err);
        return;
    }
    statusBar()->showMessage(trBi("已导出 HTML 报告：%1", "HTML report exported: %1").arg(dest), 5000);
}

void MainWindow::onExportPdfClicked() {
    if (!m_hasOutcome) return;
    QString dest = QFileDialog::getSaveFileName(
        this,
        trBi("导出 PDF 测试报告 (Markdown 转 PDF)", "Export PDF Test Report (Markdown to PDF)"),
        m_lastOutcome.result.runId + QStringLiteral(".pdf"),
        QStringLiteral("PDF (*.pdf)"));
    if (dest.isEmpty()) return;
    if (!dest.endsWith(QLatin1String(".pdf"), Qt::CaseInsensitive)) {
        dest += QStringLiteral(".pdf");
    }
    QString err;
    if (!exportLastReportToPdf(dest, &err)) {
        QMessageBox::warning(this, trBi("导出 PDF 失败", "PDF Export Failed"), err);
        return;
    }
    statusBar()->showMessage(trBi("已导出 PDF 报告：%1", "PDF report exported: %1").arg(dest), 5000);
}

void MainWindow::onConvertMarkdownToPdfClicked() {
    const QString srcMd = QFileDialog::getOpenFileName(
        this,
        trBi("选择要转换为 PDF 的 Markdown 文件", "Select Markdown File to Convert to PDF"),
        (m_hasOutcome && !m_lastOutcome.reportDir.isEmpty()) ? m_lastOutcome.reportDir : QString(),
        QStringLiteral("Markdown (*.md *.markdown);;All Files (*)"));
    if (srcMd.isEmpty()) return;
    const QFileInfo fi(srcMd);
    const QString suggestedPdf = fi.dir().filePath(fi.completeBaseName() + QStringLiteral(".pdf"));
    QString destPdf = QFileDialog::getSaveFileName(
        this,
        trBi("保存转换后的 PDF 文件", "Save Converted PDF File"),
        suggestedPdf,
        QStringLiteral("PDF (*.pdf)"));
    if (destPdf.isEmpty()) return;
    if (!destPdf.endsWith(QLatin1String(".pdf"), Qt::CaseInsensitive)) {
        destPdf += QStringLiteral(".pdf");
    }
    QString err;
    if (!convertMarkdownFileToPdf(srcMd, destPdf, &err)) {
        QMessageBox::warning(this, trBi("Markdown 转 PDF 失败", "Markdown to PDF Failed"), err);
        return;
    }
    statusBar()->showMessage(trBi("已将 Markdown 转为 PDF：%1", "Converted Markdown to PDF: %1").arg(destPdf), 6000);
}

void MainWindow::onShowHostEnvClicked() {
    const HostEnvironment env = ArchProbe::probeHost();
    const QString json = QString::fromUtf8(QJsonDocument(env.toJson()).toJson(QJsonDocument::Indented));
    QMessageBox::information(this, trBi("宿主机与跨架构环境指纹", "Host & Cross-Arch Environment Fingerprint"), json);
}

void MainWindow::updateAiConfigButtonSummary() {
    if (!m_btnAiConfig) return;
    const QString pid = (m_aiConfig.providerId.isEmpty() || m_aiConfig.providerId == QLatin1String("custom"))
                            ? AiConfig::inferProviderId(m_aiConfig.endpoint)
                            : m_aiConfig.providerId.trimmed().toLower();
    QString shortProvider;
    if (pid == QLatin1String("deepseek")) shortProvider = QStringLiteral("DeepSeek");
    else if (pid == QLatin1String("openai")) shortProvider = QStringLiteral("OpenAI");
    else if (pid == QLatin1String("dashscope")) shortProvider = QStringLiteral("Qwen");
    else if (pid == QLatin1String("zhipu")) shortProvider = QStringLiteral("GLM");
    else if (pid == QLatin1String("moonshot")) shortProvider = QStringLiteral("Kimi");
    else if (pid == QLatin1String("siliconflow")) shortProvider = QStringLiteral("SiliconFlow");
    else if (pid == QLatin1String("ollama")) shortProvider = QStringLiteral("Ollama");
    else shortProvider = trBi("自定义", "Custom");

    AiProviderPreset preset;
    const bool needsKey = AiConfig::findProviderPreset(pid, &preset) && preset.requiresApiKey;
    const bool hasKey = m_aiConfig.hasApiKey();
    if (hasKey) {
        m_btnAiConfig->setText(trBi("AI 配置 (%1 · 已配 Key)", "AI Config (%1 · Key Ready)").arg(shortProvider));
    } else if (needsKey) {
        m_btnAiConfig->setText(trBi("AI 配置 (%1 · 未填 Key)", "AI Config (%1 · No Key)").arg(shortProvider));
    } else {
        m_btnAiConfig->setText(trBi("AI 配置 (%1)", "AI Config (%1)").arg(shortProvider));
    }
    // U5: Guarantee sufficient minimum width so label text is never clipped at 1280x800
    m_btnAiConfig->setMinimumWidth(m_btnAiConfig->fontMetrics().horizontalAdvance(m_btnAiConfig->text()) + 28);

    const QString masked = m_aiConfig.maskedApiKey();
    m_btnAiConfig->setToolTip(
        trBi("服务商: %1\n接口地址: %2\n文本模型: %3\n视觉模式: %4\nAPI Key: %5",
             "Provider: %1\nEndpoint: %2\nChat Model: %3\nVision Mode: %4\nAPI Key: %5")
            .arg(shortProvider,
                 AiConfig::normalizeEndpointUrl(m_aiConfig.endpoint),
                 m_aiConfig.model,
                 m_aiConfig.shouldSendVisionImage()
                     ? trBi("多模态图片+控件树", "Multimodal Image + Controls")
                     : trBi("纯文本结构化控件树", "Text-Only Control Tree"),
                 masked.isEmpty() ? trBi("未配置", "Not configured") : masked));
}

void MainWindow::onConfigureAiClicked() {
    QDialog dlg(this);
    dlg.setWindowTitle(trBi("AI 模型与 API Key 配置 (DeepSeek / OpenAI 兼容)",
                            "AI Model & API Key Configuration (DeepSeek / OpenAI-Compatible)"));
    dlg.setMinimumWidth(590);

    auto *outer = new QVBoxLayout(&dlg);
    outer->setContentsMargins(16, 16, 16, 16);
    outer->setSpacing(12);

    // Card 1: Provider, API Key, Endpoint, Models
    auto *apiCard = new AppleCard(&dlg);
    auto *apiForm = new QFormLayout(apiCard);
    apiForm->setContentsMargins(16, 14, 16, 14);
    apiForm->setSpacing(10);
    apiForm->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);

    auto *cbProvider = new QComboBox(apiCard);
    const QList<AiProviderPreset> presets = AiConfig::providerPresets();
    const QString initialPid = (m_aiConfig.providerId.isEmpty() || m_aiConfig.providerId == QLatin1String("custom"))
                                   ? AiConfig::inferProviderId(m_aiConfig.endpoint)
                                   : m_aiConfig.providerId.trimmed().toLower();
    int initialIdx = 0;
    for (int i = 0; i < presets.size(); ++i) {
        cbProvider->addItem(trBi(presets[i].nameZh.toUtf8().constData(),
                                 presets[i].nameEn.toUtf8().constData()),
                            presets[i].id);
        if (presets[i].id == initialPid) initialIdx = i;
    }
    cbProvider->setCurrentIndex(initialIdx);

    auto *edApiKey = new QLineEdit(m_aiConfig.apiKey, apiCard);
    edApiKey->setEchoMode(QLineEdit::Password);
    edApiKey->setClearButtonEnabled(true);
    edApiKey->setPlaceholderText(trBi("直接粘贴 sk-...（留空则自动读取下方环境变量）",
                                      "Paste sk-... directly (or leave empty to use env var below)"));

    auto *btnToggleKey = new QPushButton(trBi("显示", "Show"), apiCard);
    btnToggleKey->setCheckable(true);
    btnToggleKey->setFixedWidth(68);
    connect(btnToggleKey, &QPushButton::toggled, &dlg, [edApiKey, btnToggleKey](bool show) {
        edApiKey->setEchoMode(show ? QLineEdit::Normal : QLineEdit::Password);
        btnToggleKey->setText(show ? trBi("隐藏", "Hide") : trBi("显示", "Show"));
    });
    auto *keyRow = new QHBoxLayout();
    keyRow->setContentsMargins(0, 0, 0, 0);
    keyRow->setSpacing(6);
    keyRow->addWidget(edApiKey, 1);
    keyRow->addWidget(btnToggleKey);

    auto *edEndpoint = new QLineEdit(m_aiConfig.endpoint, apiCard);
    edEndpoint->setPlaceholderText(QStringLiteral("https://api.deepseek.com/v1"));

    auto *cbModel = new QComboBox(apiCard);
    cbModel->setEditable(true);
    cbModel->setInsertPolicy(QComboBox::NoInsert);
    auto refillModelSuggestions = [cbModel](const QStringList &models, const QString &currentModel) {
        const QSignalBlocker blocker(cbModel);
        cbModel->clear();
        QStringList merged = models;
        if (!currentModel.trimmed().isEmpty() && !merged.contains(currentModel.trimmed())) {
            merged.prepend(currentModel.trimmed());
        }
        for (const QString &m : merged) cbModel->addItem(m);
        cbModel->setEditText(currentModel.trimmed());
    };
    AiProviderPreset initPreset;
    if (AiConfig::findProviderPreset(initialPid, &initPreset)) {
        refillModelSuggestions(initPreset.suggestedModels, m_aiConfig.model);
    } else {
        refillModelSuggestions({}, m_aiConfig.model);
    }

    auto *edVision = new QLineEdit(m_aiConfig.visionModel, apiCard);
    edVision->setClearButtonEnabled(true);
    edVision->setPlaceholderText(trBi("留空则复用文本模型（如 deepseek-flash），运行时自动视觉探测",
                                      "Leave empty to reuse chat model (e.g. deepseek-flash); probed at runtime"));

    auto *chkTextOnly = new QCheckBox(
        trBi("强制纯文本模式（不发送截图，跳过视觉探测；如需对 deepseek-flash 启用视觉请取消勾选）",
             "Force text-only mode (never send screenshots; uncheck to allow vision probe on deepseek-flash)"),
        apiCard);
    chkTextOnly->setChecked(!m_aiConfig.allowVisionInput);

    auto *edKeyEnv = new QLineEdit(m_aiConfig.apiKeyEnvVar, apiCard);
    edKeyEnv->setPlaceholderText(QStringLiteral("DEEPSEEK_API_KEY"));

    apiForm->addRow(trBi("服务商预设:", "Provider Preset:"), cbProvider);
    apiForm->addRow(trBi("API Key:", "API Key:"), keyRow);
    apiForm->addRow(trBi("API 地址:", "Base URL:"), edEndpoint);
    apiForm->addRow(trBi("文本模型:", "Chat Model:"), cbModel);
    apiForm->addRow(trBi("视觉模型:", "Vision Model:"), edVision);
    apiForm->addRow(QString(), chkTextOnly);
    apiForm->addRow(trBi("备用环境变量:", "Fallback Env Var:"), edKeyEnv);
    outer->addWidget(apiCard);

    // Card 2: Connection test + budgets + secure persistence
    auto *ctlCard = new AppleCard(&dlg);
    auto *ctlVBox = new QVBoxLayout(ctlCard);
    ctlVBox->setContentsMargins(16, 12, 16, 12);
    ctlVBox->setSpacing(10);

    auto *testRow = new QHBoxLayout();
    testRow->setSpacing(8);
    auto *btnTest = new QPushButton(trBi("测试连接 / 拉取模型", "Test Connection / Fetch Models"), ctlCard);
    btnTest->setObjectName(QStringLiteral("ApplePrimaryButton"));
    auto *lblTestStatus = new QLabel(ctlCard);
    lblTestStatus->setWordWrap(true);
    lblTestStatus->setText(trBi("输入 API Key 后点击测试连接即可验证鉴权与可用模型。",
                                "Paste your API key and click Test Connection to verify auth and models."));
    testRow->addWidget(btnTest);
    testRow->addWidget(lblTestStatus, 1);
    ctlVBox->addLayout(testRow);

    auto *budgetGrid = new QGridLayout();
    budgetGrid->setHorizontalSpacing(12);
    budgetGrid->setVerticalSpacing(6);
    auto *spVision = new QSpinBox(ctlCard);
    spVision->setRange(1, 500);
    spVision->setValue(m_aiConfig.maxVisionCalls);
    auto *spText = new QSpinBox(ctlCard);
    spText->setRange(1, 500);
    spText->setValue(m_aiConfig.maxTextCalls);
    auto *spDepth = new QSpinBox(ctlCard);
    spDepth->setRange(1, 12);
    spDepth->setValue(m_aiConfig.maxExploreDepth);
    auto *spTimeout = new QSpinBox(ctlCard);
    spTimeout->setRange(2000, 180000);
    spTimeout->setSingleStep(1000);
    spTimeout->setValue(m_aiConfig.perRequestTimeoutMs);

    auto *chkDocAuthoring = new QCheckBox(
        trBi("第一步启用内置 AI 产品文档对话与全量用例编写（大型软件默认 >= 100 条）",
             "Step 1: Built-in AI product doc dialogue & full case authoring (>= 100 cases for major apps)"),
        ctlCard);
    chkDocAuthoring->setChecked(m_aiConfig.enableDocDrivenAuthoring);
    auto *spMinDocCases = new QSpinBox(ctlCard);
    spMinDocCases->setRange(20, 1000);
    spMinDocCases->setSingleStep(10);
    spMinDocCases->setValue(std::max(100, m_aiConfig.minPlannedCasesForKnownApp));

    auto *chkDeepCrawl = new QCheckBox(
        trBi("登录后启用全界面按钮与多级下拉子项（如插入列）深度发现与全量编排",
             "Post-login deep recursive UI & submenu discovery (e.g. Insert Columns) & full authoring"),
        ctlCard);
    chkDeepCrawl->setChecked(m_aiConfig.deepUiCrawl);
    auto *spMaxAuthored = new QSpinBox(ctlCard);
    spMaxAuthored->setRange(100, 20000);
    spMaxAuthored->setSingleStep(500);
    spMaxAuthored->setValue(std::max(100, m_aiConfig.maxAuthoredUiCases));
    auto *spMaxExecDyn = new QSpinBox(ctlCard);
    spMaxExecDyn->setRange(0, 5000);
    spMaxExecDyn->setSingleStep(10);
    spMaxExecDyn->setValue(std::max(0, m_aiConfig.maxExecDynamicCases));

    budgetGrid->addWidget(new QLabel(trBi("最大文本调用:", "Max Text Calls:"), ctlCard), 0, 0);
    budgetGrid->addWidget(spText, 0, 1);
    budgetGrid->addWidget(new QLabel(trBi("最大视觉调用:", "Max Vision Calls:"), ctlCard), 0, 2);
    budgetGrid->addWidget(spVision, 0, 3);
    budgetGrid->addWidget(new QLabel(trBi("爬行最大深度:", "Max Crawl Depth:"), ctlCard), 1, 0);
    budgetGrid->addWidget(spDepth, 1, 1);
    budgetGrid->addWidget(new QLabel(trBi("请求超时 (ms):", "Timeout (ms):"), ctlCard), 1, 2);
    budgetGrid->addWidget(spTimeout, 1, 3);
    budgetGrid->addWidget(new QLabel(trBi("第一步文档目标用例:", "Step-1 Doc Case Target:"), ctlCard), 2, 0);
    budgetGrid->addWidget(spMinDocCases, 2, 1);
    budgetGrid->addWidget(new QLabel(trBi("登录后最大编排用例:", "Max Post-Login Cases:"), ctlCard), 2, 2);
    budgetGrid->addWidget(spMaxAuthored, 2, 3);
    budgetGrid->addWidget(new QLabel(trBi("单次实机抽样执行:", "Live Exec Sample Cap:"), ctlCard), 3, 0);
    budgetGrid->addWidget(spMaxExecDyn, 3, 1);

    // F3 / F9 / F10 GUI Runtime Overrides (Office ready_timeout_ms / stable_window_ms / --use-installed-opt)
    auto *spReadyTimeout = new QSpinBox(ctlCard);
    spReadyTimeout->setRange(0, 600000);
    spReadyTimeout->setSingleStep(10000);
    spReadyTimeout->setSpecialValueText(trBi("模板默认 (Office 120s)", "Profile Default (Office 120s)"));
    spReadyTimeout->setValue(std::max(0, m_readyTimeoutOverrideMs));
    auto *spStableWin = new QSpinBox(ctlCard);
    spStableWin->setRange(-1, 30000);
    spStableWin->setSingleStep(500);
    spStableWin->setSpecialValueText(trBi("模板默认 (Office 3s)", "Profile Default (Office 3s)"));
    spStableWin->setValue(m_stableWindowOverrideMs);
    auto *chkUseInstalledOpt = new QCheckBox(
        trBi("复用宿主机已安装目录 (--use-installed-opt，适用于含 user.WINEREPARSE xattr 的包)",
             "Use host installed appRoot (--use-installed-opt, for packages relying on user.WINEREPARSE xattr)"),
        ctlCard);
    chkUseInstalledOpt->setChecked(m_useInstalledAppRoot);

    auto *cbSearchProv = new QComboBox(ctlCard);
    cbSearchProv->addItem(trBi("自动混合 (优先搜索Key/降级公开文档)", "Auto Hybrid (Search API / Public Docs)"), QStringLiteral("auto"));
    cbSearchProv->addItem(trBi("博查中文搜索 (Bocha API)", "Bocha Search API"), QStringLiteral("bocha"));
    cbSearchProv->addItem(trBi("Tavily AI Search API", "Tavily AI Search API"), QStringLiteral("tavily"));
    cbSearchProv->addItem(trBi("自建 SearXNG (零 Key)", "Self-Hosted SearXNG"), QStringLiteral("searxng"));
    cbSearchProv->addItem(trBi("Bing Web Search API", "Bing Web Search API"), QStringLiteral("bing"));
    cbSearchProv->addItem(trBi("仅公开文档 (Wikipedia/GitHub/DDG)", "Public Docs Only"), QStringLiteral("public_docs"));
    cbSearchProv->addItem(trBi("关闭联网检索", "Disabled"), QStringLiteral("off"));
    {
        const int spIdx = cbSearchProv->findData(m_aiConfig.webSearchProvider.trimmed().toLower());
        if (spIdx >= 0) cbSearchProv->setCurrentIndex(spIdx);
    }
    auto *edSearchKey = new QLineEdit(m_aiConfig.webSearchApiKey, ctlCard);
    edSearchKey->setEchoMode(QLineEdit::Password);
    edSearchKey->setPlaceholderText(trBi("可选：博查/Tavily/Bing Key（留空自动用免费公开文档）",
                                         "Optional: Bocha/Tavily/Bing Key (empty uses zero-key public docs)"));
    auto *edSearchEndpoint = new QLineEdit(m_aiConfig.webSearchEndpoint, ctlCard);
    edSearchEndpoint->setPlaceholderText(trBi("可选：SearXNG 或自定义搜索 URL", "Optional: SearXNG or custom search URL"));

    budgetGrid->addWidget(new QLabel(trBi("就绪超时覆写 (ms):", "Ready Timeout Override (ms):"), ctlCard), 3, 2);
    budgetGrid->addWidget(spReadyTimeout, 3, 3);
    budgetGrid->addWidget(new QLabel(trBi("稳定窗口覆写 (ms):", "Stable Window Override (ms):"), ctlCard), 4, 0);
    budgetGrid->addWidget(spStableWin, 4, 1);
    budgetGrid->addWidget(new QLabel(trBi("教程联网检索源:", "Web Tutorial Search:"), ctlCard), 4, 2);
    budgetGrid->addWidget(cbSearchProv, 4, 3);
    budgetGrid->addWidget(new QLabel(trBi("搜索 API Key:", "Search API Key:"), ctlCard), 5, 0);
    budgetGrid->addWidget(edSearchKey, 5, 1);
    budgetGrid->addWidget(new QLabel(trBi("自定义搜索地址:", "Search Endpoint:"), ctlCard), 5, 2);
    budgetGrid->addWidget(edSearchEndpoint, 5, 3);

    ctlVBox->addLayout(budgetGrid);
    ctlVBox->addWidget(chkDocAuthoring);
    ctlVBox->addWidget(chkDeepCrawl);
    ctlVBox->addWidget(chkUseInstalledOpt);

    const QString saveTargetPath = m_aiConfigFileOverride.isEmpty()
                                       ? AiConfig::defaultConfigPath()
                                       : m_aiConfigFileOverride;
    auto *chkSaveLocal = new QCheckBox(
        trBi("安全保存到本机配置文件 (%1，权限 0600 仅当前用户可读；永不写入测试报告)",
             "Save securely to local config (%1, mode 0600 owner-only; never written to reports)")
            .arg(saveTargetPath),
        ctlCard);
    chkSaveLocal->setChecked(true);
    ctlVBox->addWidget(chkSaveLocal);
    outer->addWidget(ctlCard);

    // Preset switching updates endpoint/model/env while keeping user's pasted API key intact
    connect(cbProvider, QOverload<int>::of(&QComboBox::currentIndexChanged), &dlg, [&](int idx) {
        const QString pid = cbProvider->itemData(idx).toString();
        AiProviderPreset preset;
        if (!AiConfig::findProviderPreset(pid, &preset)) return;
        if (!preset.endpoint.isEmpty()) edEndpoint->setText(preset.endpoint);
        if (!preset.defaultModel.isEmpty()) {
            refillModelSuggestions(preset.suggestedModels, preset.defaultModel);
        }
        edVision->setText(preset.defaultVisionModel);
        if (!preset.defaultApiKeyEnvVar.isEmpty()) edKeyEnv->setText(preset.defaultApiKeyEnvVar);
        chkTextOnly->setChecked(!preset.supportsVisionByDefault);
        lblTestStatus->setStyleSheet(QString());
        lblTestStatus->setText(preset.requiresApiKey
                                   ? trBi("已切换至 %1 预设，请粘贴 API Key 后测试连接。",
                                          "Switched to %1 preset. Paste API Key and test connection.")
                                         .arg(trBi(preset.nameZh.toUtf8().constData(), preset.nameEn.toUtf8().constData()))
                                   : trBi("已切换至 %1 预设。", "Switched to %1 preset.")
                                         .arg(trBi(preset.nameZh.toUtf8().constData(), preset.nameEn.toUtf8().constData())));
    });

    auto buildDraftConfig = [&]() -> AiConfig {
        AiConfig c = m_aiConfig;
        c.enabled = true;
        c.providerId = cbProvider->currentData().toString().trimmed();
        c.endpoint = AiConfig::normalizeEndpointUrl(edEndpoint->text());
        c.model = cbModel->currentText().trimmed();
        c.visionModel = edVision->text().trimmed();
        c.apiKey = edApiKey->text().trimmed();
        c.apiKeyEnvVar = edKeyEnv->text().trimmed();
        c.allowVisionInput = !chkTextOnly->isChecked();
        c.maxTextCalls = spText->value();
        c.maxVisionCalls = spVision->value();
        c.maxExploreDepth = spDepth->value();
        c.perRequestTimeoutMs = spTimeout->value();
        c.enableDocDrivenAuthoring = chkDocAuthoring->isChecked();
        c.minPlannedCasesForKnownApp = spMinDocCases->value();
        c.deepUiCrawl = chkDeepCrawl->isChecked();
        c.maxAuthoredUiCases = spMaxAuthored->value();
        c.maxExecDynamicCases = spMaxExecDyn->value();
        c.webSearchProvider = cbSearchProv->currentData().toString().trimmed().toLower();
        c.enableWebTutorialSearch = (c.webSearchProvider != QLatin1String("off"));
        c.webSearchApiKey = edSearchKey->text().trimmed();
        c.webSearchEndpoint = edSearchEndpoint->text().trimmed();
        if (c.providerId.isEmpty() || c.providerId == QLatin1String("custom")) {
            c.providerId = AiConfig::inferProviderId(c.endpoint);
        }
        return c;
    };

    struct ProbeResult {
        bool ok = false;
        QStringList models;
        QString detail;
    };
    auto probeCancel = std::make_shared<std::atomic<bool>>(false);
    auto *probeWatcher = new QFutureWatcher<ProbeResult>(&dlg);

    connect(probeWatcher, &QFutureWatcher<ProbeResult>::finished, &dlg, [&]() {
        btnTest->setEnabled(true);
        const ProbeResult res = probeWatcher->result();
        if (res.ok) {
            if (!res.models.isEmpty()) {
                const QString curModel = cbModel->currentText().trimmed();
                refillModelSuggestions(res.models, curModel.isEmpty() ? res.models.first() : curModel);
            }
            const QString color = AppleTheme::instance().isDark() ? QStringLiteral("#30D158") : QStringLiteral("#15803D");
            lblTestStatus->setStyleSheet(QStringLiteral("color: %1; font-weight: 600;").arg(color));
            lblTestStatus->setText(trBi("连接成功：%1", "Connected: %1").arg(res.detail));
        } else {
            const QString color = AppleTheme::instance().isDark() ? QStringLiteral("#FF453A") : QStringLiteral("#B91C1C");
            lblTestStatus->setStyleSheet(QStringLiteral("color: %1; font-weight: 600;").arg(color));
            lblTestStatus->setText(trBi("连接失败：%1", "Connection failed: %1").arg(res.detail));
        }
    });

    connect(btnTest, &QPushButton::clicked, &dlg, [&]() {
        if (probeWatcher->isRunning()) return;
        const AiConfig draft = buildDraftConfig();
        if (draft.endpoint.isEmpty()) {
            const QString color = AppleTheme::instance().isDark() ? QStringLiteral("#FF453A") : QStringLiteral("#B91C1C");
            lblTestStatus->setStyleSheet(QStringLiteral("color: %1; font-weight: 600;").arg(color));
            lblTestStatus->setText(trBi("请先填写 API 地址（如 https://api.deepseek.com/v1）。",
                                        "Please enter an API Base URL first (e.g. https://api.deepseek.com/v1)."));
            return;
        }
        probeCancel->store(false);
        btnTest->setEnabled(false);
        lblTestStatus->setStyleSheet(QString());
        lblTestStatus->setText(trBi("正在连接 %1 并校验 Key...", "Connecting to %1 and verifying key...")
                                   .arg(draft.endpoint));

        auto transportFactory = m_testAiTransportFactory;
        auto cancelToken = probeCancel;
        probeWatcher->setFuture(QtConcurrent::run([draft, transportFactory, cancelToken]() -> ProbeResult {
            ProbeResult out;
            std::shared_ptr<IAiTransport> transport = transportFactory ? transportFactory() : nullptr;
            AiGateway gw(draft, std::move(transport));
            out.ok = gw.listModels(&out.models, &out.detail, cancelToken.get());
            if (!out.ok && !cancelToken->load()) {
                out.ok = gw.checkHealth(&out.detail, cancelToken.get());
            }
            return out;
        }));
    });

    auto *btns = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    btns->button(QDialogButtonBox::Ok)->setText(trBi("保存并应用", "Save & Apply"));
    btns->button(QDialogButtonBox::Cancel)->setText(trBi("取消", "Cancel"));
    connect(btns, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(btns, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    outer->addWidget(btns);

    const int rc = dlg.exec();
    // Always cancel, disconnect UI slots, and join any in-flight background probe before dialog widgets unwind
    probeCancel->store(true);
    probeWatcher->disconnect();
    if (probeWatcher->isRunning()) {
        probeWatcher->waitForFinished();
    }

    if (rc == QDialog::Accepted) {
        m_aiConfig = buildDraftConfig();
        m_readyTimeoutOverrideMs = spReadyTimeout->value();
        m_stableWindowOverrideMs = spStableWin->value();
        m_useInstalledAppRoot = chkUseInstalledOpt->isChecked();
        syncRetestControlsFromConfig();
        updateAiConfigButtonSummary();
        if (m_aiStudioWidget) {
            m_aiStudioWidget->setAiSettings(m_chkAiEnabled && m_chkAiEnabled->isChecked(), m_aiConfig);
        }
        if (chkSaveLocal->isChecked()) {
            QString saveErr;
            if (!AiConfig::saveToFile(saveTargetPath, m_aiConfig, &saveErr)) {
                QMessageBox::warning(this,
                                     trBi("保存 AI 配置失败", "Failed to Save AI Config"),
                                     saveErr);
            } else {
                statusBar()->showMessage(
                    trBi("AI 配置已安全保存至 %1 (权限 0600)", "AI config saved securely to %1 (mode 0600)")
                        .arg(saveTargetPath),
                    5000);
            }
        }
    }
}

} // namespace wv
