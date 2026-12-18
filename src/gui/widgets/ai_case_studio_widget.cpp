#include "widgets/ai_case_studio_widget.h"

#include "i18n/i18n.h"
#include "plan/action_registry.h"
#include "report/report_writer.h"
#include "widgets/apple_widgets.h"

#include <QFileDialog>
#include <QHBoxLayout>
#include <QMessageBox>
#include <QMetaObject>
#include <QSplitter>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>

namespace wv {

namespace {

QString entryKeyFor(const AppManifest &m, const CandidateEntry &e) {
    return m.inputSha256 + QLatin1Char('|') + e.entryId;
}

} // namespace

AiCaseStudioWidget::AiCaseStudioWidget(QWidget *parent)
    : QWidget(parent) {
    setupUi();
    connect(&m_genWatcher, &QFutureWatcher<AiAuthoringResult>::finished, this, &AiCaseStudioWidget::onGenerateFinished);
    connect(&m_refineWatcher, &QFutureWatcher<RefineOutcome>::finished, this, &AiCaseStudioWidget::onRefineFinished);
    connect(&I18n::instance(), &I18n::languageChanged, this, &AiCaseStudioWidget::retranslateUi);
    retranslateUi();
}

AiCaseStudioWidget::~AiCaseStudioWidget() {
    m_closing = true;
    m_cancelFlag.store(true);
    if (m_genWatcher.isRunning()) {
        m_genWatcher.disconnect();
        m_genWatcher.waitForFinished();
    }
    if (m_refineWatcher.isRunning()) {
        m_refineWatcher.disconnect();
        m_refineWatcher.waitForFinished();
    }
}

void AiCaseStudioWidget::setupUi() {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(2, 2, 2, 2);
    root->setSpacing(10);

    // Top control & recognition card
    auto *topCard = new AppleCard(this);
    auto *topLay = new QVBoxLayout(topCard);
    topLay->setContentsMargins(16, 12, 16, 12);
    topLay->setSpacing(8);

    auto *headRow = new QHBoxLayout();
    m_lblTitle = new QLabel(topCard);
    QFont tf = m_lblTitle->font();
    tf.setBold(true);
    tf.setPointSize(tf.pointSize() + 2);
    m_lblTitle->setFont(tf);

    m_lblRecognitionBadge = new QLabel(topCard);
    m_lblRecognitionBadge->setObjectName(QStringLiteral("AppleStatusPill"));
    m_lblRecognitionBadge->setWordWrap(true);
    headRow->addWidget(m_lblTitle);
    headRow->addSpacing(10);
    headRow->addWidget(m_lblRecognitionBadge, 1);
    topLay->addLayout(headRow);

    auto *btnRow = new QHBoxLayout();
    btnRow->setSpacing(8);
    m_btnGenerate = new QPushButton(topCard);
    m_btnGenerate->setObjectName(QStringLiteral("ApplePrimaryButton"));
    m_btnGenerate->setCursor(Qt::PointingHandCursor);
    m_btnCancel = new QPushButton(topCard);
    m_btnCancel->setObjectName(QStringLiteral("AppleDangerButton"));
    m_btnCancel->setVisible(false);
    m_btnApply = new QPushButton(topCard);
    m_btnApply->setEnabled(false);
    m_btnExport = new QPushButton(topCard);
    m_btnExport->setEnabled(false);

    btnRow->addWidget(m_btnGenerate);
    btnRow->addWidget(m_btnCancel);
    btnRow->addWidget(m_btnApply);
    btnRow->addWidget(m_btnExport);
    btnRow->addStretch(1);
    topLay->addLayout(btnRow);

    m_progressWrap = new QWidget(topCard);
    m_progressWrap->setObjectName(QStringLiteral("AppleProgressStrip"));
    auto *pLay = new QVBoxLayout(m_progressWrap);
    pLay->setContentsMargins(10, 6, 10, 6);
    pLay->setSpacing(4);
    m_lblProgress = new QLabel(m_progressWrap);
    m_lblProgress->setObjectName(QStringLiteral("AppleProgressLabel"));
    m_progressBar = new QProgressBar(m_progressWrap);
    m_progressBar->setObjectName(QStringLiteral("AppleProgressBar"));
    m_progressBar->setRange(0, 100);
    m_progressBar->setTextVisible(false);
    pLay->addWidget(m_lblProgress);
    pLay->addWidget(m_progressBar);
    m_progressWrap->setVisible(false);
    topLay->addWidget(m_progressWrap);

    m_lblPostLoginStats = new QLabel(topCard);
    m_lblPostLoginStats->setWordWrap(true);
    m_lblPostLoginStats->setVisible(false);
    topLay->addWidget(m_lblPostLoginStats);

    root->addWidget(topCard);

    // Middle splitter: Left (Product Doc + Dialogue Transcript), Right (Module & Case Breakdown)
    auto *split = new QSplitter(Qt::Horizontal, this);

    auto *leftCard = new AppleCard(split);
    auto *leftLay = new QVBoxLayout(leftCard);
    leftLay->setContentsMargins(10, 10, 10, 10);
    m_leftTabs = new QTabWidget(leftCard);
    m_docBrowser = new QTextBrowser(m_leftTabs);
    m_docBrowser->setOpenExternalLinks(false);
    m_chatLog = new QPlainTextEdit(m_leftTabs);
    m_chatLog->setReadOnly(true);
    m_leftTabs->addTab(m_docBrowser, QString());
    m_leftTabs->addTab(m_chatLog, QString());
    leftLay->addWidget(m_leftTabs);

    auto *rightCard = new AppleCard(split);
    auto *rightLay = new QVBoxLayout(rightCard);
    rightLay->setContentsMargins(10, 10, 10, 10);
    m_moduleSummary = new QPlainTextEdit(rightCard);
    m_moduleSummary->setReadOnly(true);
    m_moduleSummary->setPlaceholderText(
        trBi("点击“第一步：AI 获取文档并生成全量用例”后，此处展示软件识别结果、按模块用例分布与来源拆分统计。",
             "Click 'Step 1: AI Fetch Doc & Author Cases' to view app recognition, module breakdown, and case-origin stats here."));
    rightLay->addWidget(m_moduleSummary);

    split->addWidget(leftCard);
    split->addWidget(rightCard);
    split->setStretchFactor(0, 3);
    split->setStretchFactor(1, 2);
    root->addWidget(split, 1);

    // Bottom interactive follow-up dialogue bar
    auto *chatCard = new AppleCard(this);
    auto *chatRow = new QHBoxLayout(chatCard);
    chatRow->setContentsMargins(14, 10, 14, 10);
    chatRow->setSpacing(8);
    m_editFollowUp = new QLineEdit(chatCard);
    m_btnSendFollowUp = new QPushButton(chatCard);
    m_btnSendFollowUp->setObjectName(QStringLiteral("ApplePrimaryButton"));
    m_btnSendFollowUp->setEnabled(false);
    chatRow->addWidget(m_editFollowUp, 1);
    chatRow->addWidget(m_btnSendFollowUp);
    root->addWidget(chatCard);

    connect(m_btnGenerate, &QPushButton::clicked, this, &AiCaseStudioWidget::onGenerateClicked);
    connect(m_btnCancel, &QPushButton::clicked, this, &AiCaseStudioWidget::onCancelClicked);
    connect(m_btnApply, &QPushButton::clicked, this, &AiCaseStudioWidget::onApplyClicked);
    connect(m_btnExport, &QPushButton::clicked, this, &AiCaseStudioWidget::onExportClicked);
    connect(m_btnSendFollowUp, &QPushButton::clicked, this, &AiCaseStudioWidget::onSendFollowUpClicked);
    connect(m_editFollowUp, &QLineEdit::returnPressed, this, &AiCaseStudioWidget::onSendFollowUpClicked);
}

void AiCaseStudioWidget::retranslateUi() {
    m_lblTitle->setText(trBi("内置 AI 产品文档检索与全量用例工作室", "Built-In AI Product Doc & Full Case Studio"));
    m_btnGenerate->setText(trBi("第一步：AI 获取文档并生成全量用例 (100+)", "Step 1: AI Fetch Doc & Author Cases (100+)"));
    m_btnCancel->setText(trBi("取消生成", "Cancel"));
    m_btnApply->setText(trBi("应用到当前测试计划", "Apply to Test Plan"));
    m_btnExport->setText(trBi("导出文档与用例库", "Export Doc & Cases"));
    m_leftTabs->setTabText(0, trBi("产品使用文档与功能模块", "Product Usage Doc & Modules"));
    m_leftTabs->setTabText(1, trBi("内置 AI 对话记录", "AI Dialogue Transcript"));
    m_editFollowUp->setPlaceholderText(
        trBi("继续向内置 AI 对话补充测试要求（例如：重点补充插入列、合并单元格、数据透视表与快捷键边界）...",
             "Send follow-up prompt to AI (e.g. add Insert Columns, Merge Cells, Pivot Table & shortcut edge cases)..."));
    m_btnSendFollowUp->setText(trBi("发送补充对话", "Send Follow-Up"));
    refreshViews();
}

void AiCaseStudioWidget::setTargetContext(const AppManifest &manifest,
                                          const CandidateEntry &entry,
                                          const TestPlan &basePlan,
                                          const QString &profilesDir) {
    m_manifest = manifest;
    m_entry = entry;
    m_basePlan = basePlan;
    m_profilesDir = profilesDir;
    m_hasTarget = !entry.entryId.isEmpty() && entry.valid;
    const QString key = entryKeyFor(manifest, entry);
    if (m_resultEntryKey != key) {
        m_hasResult = false;
        m_result = AiAuthoringResult{};
        m_resultEntryKey = key;
    }
    refreshViews();
}

void AiCaseStudioWidget::setAiSettings(bool aiEnabled, const AiConfig &cfg) {
    m_aiEnabled = aiEnabled;
    m_aiConfig = cfg;
    refreshViews();
}

void AiCaseStudioWidget::setAiTransportFactoryForTesting(RunOptions::AiTransportFactory factory) {
    m_testTransportFactory = std::move(factory);
}

void AiCaseStudioWidget::setPostLoginCatalogStats(int controlsDiscovered,
                                                  int subitemsDiscovered,
                                                  int authoredUiCases,
                                                  const QStringList &samplePaths) {
    m_postLoginControls = controlsDiscovered;
    m_postLoginSubitems = subitemsDiscovered;
    m_postLoginAuthoredCases = authoredUiCases;
    m_postLoginSamplePaths = samplePaths;
    refreshViews();
}

bool AiCaseStudioWidget::hasAuthoredCasesForCurrentTarget() const {
    return m_hasTarget && m_hasResult && m_result.ok && !m_result.authoredCases.isEmpty()
        && m_resultEntryKey == entryKeyFor(m_manifest, m_entry);
}

void AiCaseStudioWidget::setBusy(bool busy) {
    m_busy = busy;
    m_btnGenerate->setEnabled(!busy && m_hasTarget);
    m_btnCancel->setVisible(busy);
    m_btnCancel->setEnabled(busy && !m_cancelFlag.load());
    m_btnApply->setEnabled(!busy && hasAuthoredCasesForCurrentTarget());
    m_btnExport->setEnabled(!busy && hasAuthoredCasesForCurrentTarget());
    m_btnSendFollowUp->setEnabled(!busy && hasAuthoredCasesForCurrentTarget() && m_aiEnabled);
    m_progressWrap->setVisible(busy);
}

void AiCaseStudioWidget::refreshViews() {
    if (!m_hasTarget) {
        m_lblRecognitionBadge->setText(trBi("尚未静态分析安装包：请先在顶部导入并静态分析 .deb 或程序入口。",
                                            "No target analyzed yet: import and analyze a .deb or entry first."));
        m_btnGenerate->setEnabled(false);
        m_btnApply->setEnabled(false);
        m_btnExport->setEnabled(false);
        m_btnSendFollowUp->setEnabled(false);
        m_docBrowser->setPlainText(trBi("完成静态分析后，点击上方“第一步：AI 获取文档并生成全量用例”即可自动识别已知大型软件（如 Microsoft Office / WPS）或未知软件，通过内置 AI 对话获取使用文档并生成 100+ 全量测试用例。",
                                        "Analyze a package first, then click Step 1 to recognize known/unknown apps and generate 100+ doc-driven cases."));
        m_moduleSummary->clear();
        m_chatLog->clear();
        return;
    }

    const SoftwareRecognition rec = m_hasResult
        ? m_result.recognition
        : AppCaseAuthor::classifySoftware(m_manifest, m_entry, m_basePlan.appProfile);

    if (rec.isKnownMajorApp) {
        m_lblRecognitionBadge->setText(
            trBi("已知大型软件：%1 %2 · 模块数 %3 · 第一步 AI 文档对话目标 >= %4 条，登录后自动控件/子项编排目标 >= 3,000 条",
                 "Known Major App: %1 %2 · %3 modules · Step-1 AI doc target >= %4 cases, post-login UI crawl target >= 3,000 cases")
                .arg(rec.canonicalName, rec.detectedVersion)
                .arg(rec.defaultModules.size())
                .arg(std::max(100, m_aiConfig.minPlannedCasesForKnownApp)));
    } else {
        m_lblRecognitionBadge->setText(
            trBi("未知软件：%1 · 将采用通用化测试框架（%2 个通用维度，开启 AI 可自动增强）",
                 "Unknown Software: %1 · Universal generic test framework (%2 dimensions, AI-enhanced when enabled)")
                .arg(rec.canonicalName)
                .arg(rec.defaultModules.size()));
    }

    if (m_postLoginAuthoredCases > 0 || m_postLoginControls > 0) {
        m_lblPostLoginStats->setVisible(true);
        const QString sampleTxt = m_postLoginSamplePaths.isEmpty()
            ? QString()
            : trBi(" · 示例路径：%1", " · Samples: %1").arg(m_postLoginSamplePaths.mid(0, 6).join(QStringLiteral(" | ")));
        m_lblPostLoginStats->setText(
            trBi("最近一次登录后深度 UI 发现：共发现 %1 个控件（含 %2 个多级子项/菜单），已自动编写 %3 条可回放用例（已载入“测试用例树”）%4",
                 "Latest Post-Login Deep UI Discovery: %1 controls (%2 nested sub-items), %3 authored cases loaded into Case Tree%4")
                .arg(m_postLoginControls)
                .arg(m_postLoginSubitems)
                .arg(m_postLoginAuthoredCases)
                .arg(sampleTxt));
    } else {
        m_lblPostLoginStats->setVisible(false);
    }

    if (!m_busy) {
        m_btnGenerate->setEnabled(true);
        m_btnApply->setEnabled(hasAuthoredCasesForCurrentTarget());
        m_btnExport->setEnabled(hasAuthoredCasesForCurrentTarget());
        m_btnSendFollowUp->setEnabled(hasAuthoredCasesForCurrentTarget() && m_aiEnabled);
    }

    if (!m_hasResult) {
        m_docBrowser->setPlainText(
            trBi("已识别目标：%1 %2（%3）。\n点击「第一步：AI 获取文档并生成全量用例」开始执行内置 AI 文档检索与分模块全量用例编写。",
                 "Recognized target: %1 %2 (%3).\nClick Step 1 to run built-in AI documentation retrieval and per-module test authoring.")
                .arg(rec.canonicalName, rec.detectedVersion,
                     rec.isKnownMajorApp ? trBi("已知大型软件", "Known Major App") : trBi("未知软件-通用框架", "Unknown-Universal")));
        m_moduleSummary->setPlainText(trBi("等待生成用例...\n预计覆盖模块：\n- ", "Waiting to author cases...\nPlanned modules:\n- ")
                                      + rec.defaultModules.join(QStringLiteral("\n- ")));
        return;
    }

    // Render Product Doc HTML
    const QString html = ReportWriter::markdownToHtml(
        m_result.productDoc.markdownDoc,
        QStringLiteral("%1 Product Doc").arg(m_result.recognition.canonicalName));
    m_docBrowser->setHtml(html);

    // Render AI Dialogue Transcript
    QString txText;
    for (const auto &msg : m_result.transcript) {
        txText += QStringLiteral("[%1 · %2]\n%3\n\n")
                      .arg(msg.role.toUpper(), msg.stage, msg.content.left(1500));
    }
    m_chatLog->setPlainText(txText);

    // Render Module Breakdown & Authored Cases Preview
    QString modTxt;
    modTxt += QStringLiteral("=== %1 ===\n").arg(m_result.summary);
    modTxt += trBi("总生成用例：%1 条（AI 直接生成 %2 条 + 文档规格展开 %3 条 · AI 调用 %4 次）\n\n模块分布：\n",
                   "Total Authored: %1 (AI direct: %2, Doc-derived: %3 · AI calls: %4)\n\nBy Module:\n")
                  .arg(m_result.authoredCases.size())
                  .arg(m_result.aiParsedCaseCount)
                  .arg(m_result.docDerivedCaseCount)
                  .arg(m_result.aiCallsUsed);
    for (auto it = m_result.casesByModule.constBegin(); it != m_result.casesByModule.constEnd(); ++it) {
        modTxt += QStringLiteral("  • %1: %2 条\n").arg(it.key()).arg(it.value());
    }
    modTxt += trBi("\n前 60 条用例预览：\n", "\nPreview (first 60 cases):\n");
    const int previewMax = std::min(60, m_result.authoredCases.size());
    for (int i = 0; i < previewMax; ++i) {
        const auto &c = m_result.authoredCases[i];
        modTxt += QStringLiteral("%1. [%2 | %3] %4 (%5 步)\n")
                      .arg(i + 1)
                      .arg(c.caseId, toString(c.severity), c.name)
                      .arg(c.steps.size());
    }
    if (m_result.authoredCases.size() > previewMax) {
        modTxt += trBi("... 其余 %1 条请点击“应用到当前测试计划”在完整用例树中搜索与筛选。\n",
                       "... %1 more cases; click Apply to inspect all in the Case Tree.\n")
                      .arg(m_result.authoredCases.size() - previewMax);
    }
    m_moduleSummary->setPlainText(modTxt);
}

void AiCaseStudioWidget::startGenerateAsync() {
    onGenerateClicked();
}

void AiCaseStudioWidget::cancelAsync() {
    onCancelClicked();
}

void AiCaseStudioWidget::onGenerateClicked() {
    if (m_busy || !m_hasTarget || m_closing) return;
    m_cancelFlag.store(false);
    setBusy(true);
    m_progressBar->setRange(0, 100);
    m_progressBar->setValue(2);
    m_lblProgress->setText(trBi("正在启动内置 AI 文档检索与全量用例编写...", "Starting built-in AI doc retrieval & case authoring..."));

    const AppManifest manifestCopy = m_manifest;
    const CandidateEntry entryCopy = m_entry;
    const TestPlan planCopy = m_basePlan;
    const QString profDirCopy = m_profilesDir;
    AiConfig cfgCopy = m_aiConfig;
    cfgCopy.enabled = m_aiEnabled;
    const auto transportFactory = m_testTransportFactory;

    m_genWatcher.setFuture(QtConcurrent::run([this, manifestCopy, entryCopy, planCopy, profDirCopy, cfgCopy, transportFactory]() -> AiAuthoringResult {
        QString regErr;
        const ActionRegistry reg = ActionRegistry::loadForProfilesDir(profDirCopy, &regErr);
        std::unique_ptr<AiGateway> gw;
        if (cfgCopy.enabled) {
            std::shared_ptr<IAiTransport> tr = transportFactory ? transportFactory() : nullptr;
            gw = std::make_unique<AiGateway>(cfgCopy, std::move(tr));
        }
        AiAuthoringOptions aOpts;
        aOpts.targetMinCasesKnown = std::max(100, cfgCopy.minPlannedCasesForKnownApp);
        aOpts.intensity = planCopy.intensity;
        auto cb = [this](const AiAuthoringProgress &ap) {
            QMetaObject::invokeMethod(this, [this, ap]() {
                if (m_closing || !m_busy) return;
                if (ap.percent >= 0) m_progressBar->setValue(std::clamp(ap.percent, 0, 100));
                m_lblProgress->setText(QStringLiteral("%1 (%2%)").arg(ap.detail).arg(std::clamp(ap.percent, 0, 100)));
            }, Qt::QueuedConnection);
        };
        return AppCaseAuthor::authorCasesWithAiDialogue(
            gw.get(), manifestCopy, entryCopy, planCopy, reg, aOpts, cb, &m_cancelFlag);
    }));
}

void AiCaseStudioWidget::onCancelClicked() {
    if (!m_busy) return;
    m_cancelFlag.store(true);
    m_btnCancel->setEnabled(false);
    m_lblProgress->setText(trBi("正在取消当前 AI 对话生成任务...", "Cancelling AI authoring task..."));
}

void AiCaseStudioWidget::onGenerateFinished() {
    if (m_closing) return;
    const AiAuthoringResult res = m_genWatcher.result();
    setBusy(false);
    if (res.cancelled) {
        emit statusMessageRequested(trBi("已取消 AI 用例生成。", "AI case generation cancelled."));
        refreshViews();
        return;
    }
    m_result = res;
    m_hasResult = res.ok;
    m_resultEntryKey = entryKeyFor(m_manifest, m_entry);
    refreshViews();
    if (res.ok && !res.authoredCases.isEmpty()) {
        emit statusMessageRequested(res.summary);
        emit casesAppliedToPlan(m_result);
    } else {
        QMessageBox::warning(this, trBi("AI 用例生成失败", "AI Case Authoring Failed"),
                             res.error.isEmpty() ? trBi("未生成有效测试用例。", "No valid test cases authored.") : res.error);
    }
}

void AiCaseStudioWidget::onApplyClicked() {
    if (!hasAuthoredCasesForCurrentTarget()) return;
    emit casesAppliedToPlan(m_result);
    emit statusMessageRequested(trBi("已将 %1 条 AI 文档用例应用到当前测试计划。",
                                     "Applied %1 AI doc-driven cases to current test plan.")
                                    .arg(m_result.authoredCases.size()));
}

void AiCaseStudioWidget::onExportClicked() {
    if (!hasAuthoredCasesForCurrentTarget()) return;
    const QString dir = QFileDialog::getExistingDirectory(
        this, trBi("选择导出目录（保存产品使用文档、用例库 JSON 和 AI 对话记录）",
                   "Choose export directory (saves product doc, cases JSON & AI transcript)"));
    if (dir.isEmpty()) return;
    QString docP, casesP, txP, err;
    if (!AppCaseAuthor::exportAuthoredArtifacts(m_result, dir, &docP, &casesP, &txP, &err)) {
        QMessageBox::warning(this, trBi("导出失败", "Export Failed"), err);
        return;
    }
    emit statusMessageRequested(trBi("已导出文档与 %1 条用例至：%2", "Exported doc & %1 cases to: %2")
                                    .arg(m_result.authoredCases.size()).arg(dir));
}

void AiCaseStudioWidget::onSendFollowUpClicked() {
    if (m_busy || !hasAuthoredCasesForCurrentTarget() || !m_aiEnabled || m_closing) return;
    const QString text = m_editFollowUp->text().trimmed();
    if (text.isEmpty()) return;

    m_cancelFlag.store(false);
    setBusy(true);
    m_progressBar->setRange(0, 0);
    m_lblProgress->setText(trBi("正在向内置 AI 发送补充对话并校验新增用例...", "Sending follow-up prompt to AI..."));

    const AiAuthoringResult stateCopy = m_result;
    const TestPlan planCopy = m_basePlan;
    const QString profDirCopy = m_profilesDir;
    AiConfig cfgCopy = m_aiConfig;
    cfgCopy.enabled = true;
    const auto transportFactory = m_testTransportFactory;

    m_refineWatcher.setFuture(QtConcurrent::run([this, text, stateCopy, planCopy, profDirCopy, cfgCopy, transportFactory]() -> RefineOutcome {
        RefineOutcome out;
        out.updatedState = stateCopy;
        QString regErr;
        const ActionRegistry reg = ActionRegistry::loadForProfilesDir(profDirCopy, &regErr);
        std::shared_ptr<IAiTransport> tr = transportFactory ? transportFactory() : nullptr;
        AiGateway gw(cfgCopy, std::move(tr));
        out.ok = AppCaseAuthor::continueDialogueRefine(
            &gw, text, planCopy, reg, &out.updatedState, &out.reply, &out.added, &m_cancelFlag);
        return out;
    }));
}

void AiCaseStudioWidget::onRefineFinished() {
    if (m_closing) return;
    const RefineOutcome out = m_refineWatcher.result();
    setBusy(false);
    m_progressBar->setRange(0, 100);
    m_result = out.updatedState;
    m_hasResult = m_result.ok;
    if (out.ok) {
        m_editFollowUp->clear();
        m_leftTabs->setCurrentIndex(1); // Show AI dialogue transcript
        refreshViews();
        if (out.added > 0) {
            emit casesAppliedToPlan(m_result);
        }
        emit statusMessageRequested(trBi("AI 补充对话完成：新增 %1 条用例（累计 %2 条）",
                                         "AI follow-up complete: +%1 cases (total %2)")
                                        .arg(out.added).arg(m_result.authoredCases.size()));
    } else {
        refreshViews();
        QMessageBox::warning(this, trBi("AI 补充对话失败", "AI Follow-Up Failed"), out.reply);
    }
}

} // namespace wv
