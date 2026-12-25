#include "widgets/ai_case_studio_widget.h"

#include "i18n/i18n.h"
#include "plan/action_registry.h"
#include "report/report_writer.h"
#include "tutorial/tutorial_ingestor.h"
#include "widgets/apple_widgets.h"

#include <QFileDialog>
#include <QFileInfo>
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

    // Hybrid Tutorial Sources bar: Web Search + Uploaded Docs + Uploaded Videos + Tutorial URLs
    auto *tutRow = new QHBoxLayout();
    tutRow->setSpacing(6);
    m_chkWebTutorial = new QCheckBox(topCard);
    m_chkWebTutorial->setChecked(true);
    m_btnUploadDoc = new QPushButton(topCard);
    m_btnUploadDoc->setCursor(Qt::PointingHandCursor);
    m_btnUploadVideo = new QPushButton(topCard);
    m_btnUploadVideo->setCursor(Qt::PointingHandCursor);
    m_btnUploadFolder = new QPushButton(topCard);
    m_btnUploadFolder->setCursor(Qt::PointingHandCursor);
    m_editTutorialUrl = new QLineEdit(topCard);
    m_editTutorialUrl->setMinimumWidth(120);
    m_btnAddTutorialUrl = new QPushButton(topCard);
    m_btnAddTutorialUrl->setCursor(Qt::PointingHandCursor);
    m_btnClearTutorials = new QPushButton(topCard);
    m_btnClearTutorials->setCursor(Qt::PointingHandCursor);
    m_btnClearTutorials->setEnabled(false);

    tutRow->addWidget(m_chkWebTutorial);
    tutRow->addWidget(m_btnUploadDoc);
    tutRow->addWidget(m_btnUploadVideo);
    tutRow->addWidget(m_btnUploadFolder);
    tutRow->addWidget(m_editTutorialUrl, 1);
    tutRow->addWidget(m_btnAddTutorialUrl);
    tutRow->addWidget(m_btnClearTutorials);
    topLay->addLayout(tutRow);

    m_lblTutorialSummary = new QLabel(topCard);
    m_lblTutorialSummary->setWordWrap(true);
    m_lblTutorialSummary->setObjectName(QStringLiteral("AppleMutedLabel"));
    topLay->addWidget(m_lblTutorialSummary);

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

    m_postLoginBanner = new QFrame(topCard);
    m_postLoginBanner->setObjectName(QStringLiteral("ApplePhase2Banner"));
    auto *plRow = new QHBoxLayout(m_postLoginBanner);
    plRow->setContentsMargins(12, 8, 12, 8);
    plRow->setSpacing(10);
    m_lblPostLoginStats = new QLabel(m_postLoginBanner);
    m_lblPostLoginStats->setObjectName(QStringLiteral("ApplePhase2Title"));
    m_lblPostLoginStats->setWordWrap(true);
    m_btnStartPostLoginReplay = new QPushButton(m_postLoginBanner);
    m_btnStartPostLoginReplay->setObjectName(QStringLiteral("ApplePrimaryButton"));
    m_btnStartPostLoginReplay->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    m_btnStartPostLoginReplay->setCursor(Qt::PointingHandCursor);
    m_btnStartPostLoginReplay->setEnabled(false);
    plRow->addWidget(m_lblPostLoginStats, 1);
    plRow->addWidget(m_btnStartPostLoginReplay);
    m_postLoginBanner->setVisible(false);
    topLay->addWidget(m_postLoginBanner);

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
    connect(m_btnUploadDoc, &QPushButton::clicked, this, &AiCaseStudioWidget::onUploadDocClicked);
    connect(m_btnUploadVideo, &QPushButton::clicked, this, &AiCaseStudioWidget::onUploadVideoClicked);
    connect(m_btnUploadFolder, &QPushButton::clicked, this, &AiCaseStudioWidget::onUploadFolderClicked);
    connect(m_btnAddTutorialUrl, &QPushButton::clicked, this, &AiCaseStudioWidget::onAddTutorialUrlClicked);
    connect(m_editTutorialUrl, &QLineEdit::returnPressed, this, &AiCaseStudioWidget::onAddTutorialUrlClicked);
    connect(m_btnClearTutorials, &QPushButton::clicked, this, &AiCaseStudioWidget::onClearTutorialsClicked);
    connect(m_chkWebTutorial, &QCheckBox::toggled, this, [this](bool) { refreshTutorialSummary(); });
    connect(m_btnSendFollowUp, &QPushButton::clicked, this, &AiCaseStudioWidget::onSendFollowUpClicked);
    connect(m_editFollowUp, &QLineEdit::returnPressed, this, &AiCaseStudioWidget::onSendFollowUpClicked);
    connect(m_btnStartPostLoginReplay, &QPushButton::clicked, this, &AiCaseStudioWidget::retestGeneratedRequested);
}

void AiCaseStudioWidget::retranslateUi() {
    m_lblTitle->setText(trBi("内置 AI 产品文档检索与全量用例工作室", "Built-In AI Product Doc & Full Case Studio"));
    m_btnGenerate->setText(trBi("第一步：AI 获取文档并生成全量用例 (100+)", "Step 1: AI Fetch Doc & Author Cases (100+)"));
    m_btnCancel->setText(trBi("取消生成", "Cancel"));
    m_btnApply->setText(trBi("应用到当前测试计划", "Apply to Test Plan"));
    m_btnExport->setText(trBi("导出文档与用例库", "Export Doc & Cases"));
    m_chkWebTutorial->setText(trBi("联网搜教程", "Web Search"));
    m_chkWebTutorial->setToolTip(
        trBi("混合模式：自动联网检索官方文档/入门教程（配置博查/Tavily/SearXNG Key 更佳，零 Key 自动降级公开文档，离线无感跳过）",
             "Hybrid mode: auto-search online official docs & tutorials (uses Bocha/Tavily/SearXNG if configured, or zero-key public docs; degrades cleanly offline)"));
    m_btnUploadDoc->setText(trBi("上传文档", "Upload Doc"));
    m_btnUploadDoc->setToolTip(trBi("上传入门说明书/手册（支持 MD/TXT/HTML/PDF/DOCX/ODT/截图/字幕）",
                                    "Upload getting-started docs/screenshots (MD/TXT/HTML/PDF/DOCX/ODT/PNG/JPG/SRT/VTT)"));
    m_btnUploadVideo->setText(trBi("上传视频", "Upload Video"));
    m_btnUploadVideo->setToolTip(trBi("上传操作演示视频文件（支持 MP4/MKV/WEBM/MOV/AVI，自动提取字幕与关键帧画面分析）",
                                      "Upload walkthrough video files (MP4/MKV/WEBM/MOV/AVI; auto-extracts subtitles & keyframes via ffmpeg + VLM/OCR)"));
    m_btnUploadFolder->setText(trBi("视频/文档目录", "Upload Folder"));
    m_btnUploadFolder->setToolTip(trBi("选择整个入门视频/文档文件夹（自动按章节数字顺序递归扫描全部视频、配套字幕与讲义文档）",
                                       "Select a tutorial video/document folder (recursively scans videos, sidecar subtitles & docs in natural numeric order)"));
    m_editTutorialUrl->setPlaceholderText(trBi("粘贴入门教程链接 URL...", "Paste tutorial URL..."));
    m_btnAddTutorialUrl->setText(trBi("+ 链接", "+ URL"));
    m_btnClearTutorials->setText(trBi("清空资料", "Clear"));
    // Prevent narrow-width truncation across zh/en buttons
    for (QPushButton *b : {m_btnUploadDoc, m_btnUploadVideo, m_btnUploadFolder, m_btnAddTutorialUrl, m_btnClearTutorials}) {
        b->setMinimumWidth(b->fontMetrics().horizontalAdvance(b->text()) + 22);
    }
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
    if (m_chkWebTutorial) {
        m_chkWebTutorial->setChecked(cfg.enableWebTutorialSearch && cfg.webSearchProvider != QLatin1String("off"));
    }
    refreshViews();
}

void AiCaseStudioWidget::setAiTransportFactoryForTesting(RunOptions::AiTransportFactory factory) {
    m_testTransportFactory = std::move(factory);
}

void AiCaseStudioWidget::setWebFetchTransportFactoryForTesting(RunOptions::WebFetchTransportFactory factory) {
    m_testWebFetchTransportFactory = std::move(factory);
}

void AiCaseStudioWidget::addTutorialFiles(const QStringList &paths) {
    QStringList expandedDocs, expandedVids, warns;
    TutorialIngestor::expandInputPaths(paths, {}, &expandedDocs, &expandedVids, &warns);
    for (const QString &d : expandedDocs) {
        if (!m_tutorialFiles.contains(d)) m_tutorialFiles.append(d);
    }
    for (const QString &v : expandedVids) {
        if (!m_tutorialVideos.contains(v)) m_tutorialVideos.append(v);
    }
    refreshTutorialSummary();
}

void AiCaseStudioWidget::addTutorialVideos(const QStringList &paths) {
    QStringList expandedDocs, expandedVids, warns;
    TutorialIngestor::expandInputPaths({}, paths, &expandedDocs, &expandedVids, &warns);
    for (const QString &d : expandedDocs) {
        if (!m_tutorialFiles.contains(d)) m_tutorialFiles.append(d);
    }
    for (const QString &v : expandedVids) {
        if (!m_tutorialVideos.contains(v)) m_tutorialVideos.append(v);
    }
    refreshTutorialSummary();
}

void AiCaseStudioWidget::addTutorialFolder(const QString &dirPath) {
    const QString t = dirPath.trimmed();
    if (t.isEmpty()) return;
    QStringList expandedDocs, expandedVids, warns;
    TutorialIngestor::expandInputPaths({}, {t}, &expandedDocs, &expandedVids, &warns);
    int addedDocs = 0, addedVids = 0;
    for (const QString &d : expandedDocs) {
        if (!m_tutorialFiles.contains(d)) { m_tutorialFiles.append(d); ++addedDocs; }
    }
    for (const QString &v : expandedVids) {
        if (!m_tutorialVideos.contains(v)) { m_tutorialVideos.append(v); ++addedVids; }
    }
    refreshTutorialSummary();
    if (addedDocs == 0 && addedVids == 0 && !warns.isEmpty()) {
        emit statusMessageRequested(warns.first());
    } else {
        emit statusMessageRequested(
            trBi("已从文件夹导入 %1 个视频、%2 份文档（已按章节自然排序并配对字幕）。",
                 "Imported %1 video(s) and %2 doc(s) from folder (natural numeric order, subtitles paired).")
                .arg(addedVids).arg(addedDocs));
    }
}

void AiCaseStudioWidget::addTutorialUrl(const QString &url) {
    const QString t = url.trimmed();
    if (t.isEmpty()) return;
    QString err;
    if (!TutorialIngestor::isSafeHttpUrl(t, false, &err)) {
        emit statusMessageRequested(trBi("教程链接无效：%1", "Invalid tutorial URL: %1").arg(err));
        return;
    }
    if (!m_tutorialUrls.contains(t)) {
        m_tutorialUrls.append(t);
    }
    refreshTutorialSummary();
}

void AiCaseStudioWidget::clearTutorialSources() {
    m_tutorialFiles.clear();
    m_tutorialVideos.clear();
    m_tutorialUrls.clear();
    refreshTutorialSummary();
}

void AiCaseStudioWidget::setWebTutorialSearchEnabled(bool enabled) {
    if (m_chkWebTutorial) m_chkWebTutorial->setChecked(enabled);
    refreshTutorialSummary();
}

bool AiCaseStudioWidget::webTutorialSearchEnabled() const {
    return m_chkWebTutorial ? m_chkWebTutorial->isChecked() : true;
}

void AiCaseStudioWidget::refreshTutorialSummary() {
    if (!m_lblTutorialSummary) return;
    const bool hasAttachments = !m_tutorialFiles.isEmpty() || !m_tutorialVideos.isEmpty() || !m_tutorialUrls.isEmpty();
    if (m_btnClearTutorials) m_btnClearTutorials->setEnabled(!m_busy && hasAttachments);

    QStringList parts;
    if (!m_tutorialFiles.isEmpty()) {
        QStringList names;
        for (const QString &p : m_tutorialFiles.mid(0, 3)) names.append(QFileInfo(p).fileName());
        parts.append(trBi("文档 %1 份 (%2%3)", "Docs: %1 (%2%3)")
                         .arg(m_tutorialFiles.size())
                         .arg(names.join(QStringLiteral(", ")),
                              m_tutorialFiles.size() > 3 ? QStringLiteral(", ...") : QString()));
    }
    if (!m_tutorialVideos.isEmpty()) {
        QStringList names;
        for (const QString &p : m_tutorialVideos.mid(0, 2)) names.append(QFileInfo(p).fileName());
        parts.append(trBi("视频 %1 个 (%2%3)", "Videos: %1 (%2%3)")
                         .arg(m_tutorialVideos.size())
                         .arg(names.join(QStringLiteral(", ")),
                              m_tutorialVideos.size() > 2 ? QStringLiteral(", ...") : QString()));
    }
    if (!m_tutorialUrls.isEmpty()) {
        parts.append(trBi("教程链接 %1 个", "URLs: %1").arg(m_tutorialUrls.size()));
    }
    const QString webTag = webTutorialSearchEnabled()
        ? trBi("联网检索：开启（混合模式）", "Web Search: ON (Hybrid)")
        : trBi("联网检索：关闭（仅本地/内置）", "Web Search: OFF");
    parts.append(webTag);
    m_lblTutorialSummary->setText(trBi("入门教程资料：", "Tutorial Sources: ") + parts.join(QStringLiteral(" · ")));
}

void AiCaseStudioWidget::onUploadDocClicked() {
    const QStringList files = QFileDialog::getOpenFileNames(
        this,
        trBi("选择入门文档或教程截图", "Select Getting-Started Docs or Screenshots"),
        QString(),
        trBi("教程文档与截图 (*.md *.markdown *.txt *.html *.htm *.pdf *.docx *.odt *.png *.jpg *.jpeg *.webp *.srt *.vtt);;所有文件 (*)",
             "Tutorial Docs & Images (*.md *.markdown *.txt *.html *.htm *.pdf *.docx *.odt *.png *.jpg *.jpeg *.webp *.srt *.vtt);;All Files (*)"));
    if (files.isEmpty()) return;
    addTutorialFiles(files);
    emit statusMessageRequested(trBi("已添加 %1 份入门文档。", "Added %1 tutorial doc(s).").arg(files.size()));
}

void AiCaseStudioWidget::onUploadVideoClicked() {
    const QStringList files = QFileDialog::getOpenFileNames(
        this,
        trBi("选择入门演示视频（支持自动解析同名字幕与关键帧）", "Select Getting-Started Tutorial Videos"),
        QString(),
        trBi("视频文件 (*.mp4 *.mkv *.webm *.mov *.avi *.flv *.m4v);;所有文件 (*)",
             "Video Files (*.mp4 *.mkv *.webm *.mov *.avi *.flv *.m4v);;All Files (*)"));
    if (files.isEmpty()) return;
    addTutorialVideos(files);
    emit statusMessageRequested(trBi("已添加 %1 个入门视频教程。", "Added %1 tutorial video(s).").arg(files.size()));
}

void AiCaseStudioWidget::onUploadFolderClicked() {
    const QString dir = QFileDialog::getExistingDirectory(
        this,
        trBi("选择入门视频/教程文件夹（自动递归扫描全部视频、配套字幕与讲义文档）",
             "Select Tutorial Video / Document Folder (recursive scan)"));
    if (dir.isEmpty()) return;
    addTutorialFolder(dir);
}

void AiCaseStudioWidget::onAddTutorialUrlClicked() {
    const QString url = m_editTutorialUrl ? m_editTutorialUrl->text().trimmed() : QString();
    if (url.isEmpty()) return;
    QString err;
    if (!TutorialIngestor::isSafeHttpUrl(url, false, &err)) {
        QMessageBox::warning(this, trBi("链接格式无效", "Invalid Tutorial URL"), err);
        return;
    }
    addTutorialUrl(url);
    m_editTutorialUrl->clear();
    emit statusMessageRequested(trBi("已添加教程链接：%1", "Added tutorial URL: %1").arg(url));
}

void AiCaseStudioWidget::onClearTutorialsClicked() {
    clearTutorialSources();
    emit statusMessageRequested(trBi("已清空已挂载的入门文档、视频与链接。", "Cleared uploaded tutorial docs, videos & URLs."));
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

void AiCaseStudioWidget::setPostLoginReplayState(bool canReplay, int plannedExecCount, const QString &tooltip) {
    m_postLoginCanReplay = canReplay;
    m_postLoginPlannedExec = plannedExecCount;
    m_postLoginReplayTooltip = tooltip;
    if (m_btnStartPostLoginReplay) {
        const int total = m_postLoginAuthoredCases;
        if (total > 0) {
            const int eff = plannedExecCount > 0 ? std::min(total, plannedExecCount) : total;
            m_btnStartPostLoginReplay->setText(
                eff >= total
                    ? trBi("▶ 开始全量回放 (%1)", "▶ Start Full Replay (%1)").arg(total)
                    : trBi("▶ 开始回放生成用例 (%1/%2)", "▶ Start Replay (%1/%2)").arg(eff).arg(total));
        } else {
            m_btnStartPostLoginReplay->setText(trBi("▶ 开始回放生成用例", "▶ Start Replay"));
        }
        m_btnStartPostLoginReplay->setEnabled(canReplay && total > 0 && !m_busy);
        m_btnStartPostLoginReplay->setToolTip(tooltip);
    }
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
    if (m_btnUploadDoc) m_btnUploadDoc->setEnabled(!busy);
    if (m_btnUploadVideo) m_btnUploadVideo->setEnabled(!busy);
    if (m_btnUploadFolder) m_btnUploadFolder->setEnabled(!busy);
    if (m_btnAddTutorialUrl) m_btnAddTutorialUrl->setEnabled(!busy);
    if (m_chkWebTutorial) m_chkWebTutorial->setEnabled(!busy);
    if (m_btnClearTutorials) {
        m_btnClearTutorials->setEnabled(!busy && (!m_tutorialFiles.isEmpty() || !m_tutorialVideos.isEmpty() || !m_tutorialUrls.isEmpty()));
    }
    m_progressWrap->setVisible(busy);
}

void AiCaseStudioWidget::refreshViews() {
    refreshTutorialSummary();
    auto updatePostLoginBanner = [this]() {
        if (!m_postLoginBanner || !m_lblPostLoginStats) return;
        if (m_postLoginAuthoredCases > 0 || m_postLoginControls > 0) {
            m_postLoginBanner->setVisible(true);
            const QString sampleTxt = m_postLoginSamplePaths.isEmpty()
                ? QString()
                : trBi(" · 示例路径：%1", " · Samples: %1").arg(m_postLoginSamplePaths.mid(0, 4).join(QStringLiteral(" | ")));
            m_lblPostLoginStats->setText(
                trBi("第二阶段待回放用例已就绪：已发现 %1 个控件（含 %2 个子项/菜单），编录 %3 条动态用例%4",
                     "Phase 2 Ready: %1 controls (%2 nested sub-items) discovered, %3 generated cases ready to replay%4")
                    .arg(m_postLoginControls)
                    .arg(m_postLoginSubitems)
                    .arg(m_postLoginAuthoredCases)
                    .arg(sampleTxt));
            setPostLoginReplayState(m_postLoginCanReplay, m_postLoginPlannedExec, m_postLoginReplayTooltip);
        } else {
            m_postLoginBanner->setVisible(false);
        }
    };
    updatePostLoginBanner();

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
    const auto webFetchFactory = m_testWebFetchTransportFactory;
    const QStringList tutDocsCopy = m_tutorialFiles;
    const QStringList tutVideosCopy = m_tutorialVideos;
    const QStringList tutUrlsCopy = m_tutorialUrls;
    const bool webSearchCopy = webTutorialSearchEnabled()
        && (!transportFactory || webFetchFactory != nullptr);

    m_genWatcher.setFuture(QtConcurrent::run([this, manifestCopy, entryCopy, planCopy, profDirCopy, cfgCopy,
                                              transportFactory, webFetchFactory, tutDocsCopy, tutVideosCopy,
                                              tutUrlsCopy, webSearchCopy]() -> AiAuthoringResult {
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

        if (!tutDocsCopy.isEmpty() || !tutVideosCopy.isEmpty() || !tutUrlsCopy.isEmpty() || webSearchCopy) {
            TutorialIngestOptions tOpts;
            tOpts.appName = entryCopy.displayName.isEmpty() ? manifestCopy.debPackage : entryCopy.displayName;
            tOpts.appVersion = manifestCopy.debVersion;
            tOpts.packageName = manifestCopy.debPackage;
            tOpts.domainHint = planCopy.appProfile;
            tOpts.localDocFiles = tutDocsCopy;
            tOpts.localVideoFiles = tutVideosCopy;
            tOpts.userUrls = tutUrlsCopy;
            tOpts.enableWebSearch = webSearchCopy;
            tOpts.webSearchProvider = cfgCopy.webSearchProvider;
            tOpts.webSearchEndpoint = cfgCopy.webSearchEndpoint;
            tOpts.webSearchApiKey = cfgCopy.resolveWebSearchApiKey();
            tOpts.maxWebPages = cfgCopy.maxWebTutorialPages;
            tOpts.maxVideoKeyframes = cfgCopy.maxVideoKeyframes;
            std::shared_ptr<IWebFetchTransport> wtx = webFetchFactory ? webFetchFactory() : nullptr;
            aOpts.tutorialBundle = TutorialIngestor::ingest(
                tOpts, gw.get(), std::move(wtx),
                [this](const TutorialIngestProgress &tp) {
                    QMetaObject::invokeMethod(this, [this, tp]() {
                        if (m_closing || !m_busy) return;
                        m_progressBar->setValue(std::clamp(tp.percent / 5, 2, 20));
                        m_lblProgress->setText(tp.detail);
                    }, Qt::QueuedConnection);
                },
                &m_cancelFlag);
            if (aOpts.tutorialBundle.cancelled) {
                AiAuthoringResult cr;
                cr.cancelled = true;
                cr.error = QStringLiteral("CANCELLED");
                return cr;
            }
        }

        auto cb = [this](const AiAuthoringProgress &ap) {
            QMetaObject::invokeMethod(this, [this, ap]() {
                if (m_closing || !m_busy) return;
                if (ap.percent >= 0) m_progressBar->setValue(std::clamp(20 + (ap.percent * 80) / 100, 20, 100));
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
