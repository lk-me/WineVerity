#include "widgets/regression_spec_widget.h"

#include "i18n/i18n.h"
#include "regression/regression_pack.h"
#include "spec/requirements_spec.h"
#include "theme/apple_theme.h"
#include "util/qt_compat.h"
#include "widgets/apple_widgets.h"
#include "wine_trace/wine_call_index.h"

#include <QFileDialog>
#include <QFileInfo>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QJsonDocument>
#include <QMessageBox>
#include <QScrollArea>
#include <QSplitter>
#include <QStandardPaths>
#include <QVBoxLayout>

namespace wv {

RegressionSpecWidget::RegressionSpecWidget(QWidget *parent)
    : QWidget(parent) {
    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(2, 2, 2, 2);
    outer->setSpacing(8);

    const QString defaultRepo = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)
        + QStringLiteral("/WineVerity/regression_repo");

    // U2: Put top 3 control cards in a scrollable top pane of a vertical QSplitter so
    // the structured output area always gets generous vertical height on 1280x800 / 1366x768!
    auto *mainSplitter = new QSplitter(Qt::Vertical, this);
    mainSplitter->setChildrenCollapsible(false);

    auto *topScroll = new QScrollArea(mainSplitter);
    topScroll->setWidgetResizable(true);
    topScroll->setFrameShape(QFrame::NoFrame);
    auto *topContainer = new QWidget(topScroll);
    auto *topCardsLay = new QVBoxLayout(topContainer);
    topCardsLay->setContentsMargins(0, 0, 4, 0);
    topCardsLay->setSpacing(10);

    // 1. Product Requirements Spec Card
    auto *specCard = new AppleCard(topContainer);
    auto *specGrid = new QGridLayout(specCard);
    specGrid->setContentsMargins(14, 10, 14, 10);
    specGrid->setHorizontalSpacing(8);
    specGrid->setVerticalSpacing(6);

    m_lblSpecTitle = new QLabel(specCard);
    m_lblSpecTitle->setObjectName(QStringLiteral("AppleSectionTitle"));
    m_lblReqPath = new QLabel(specCard);
    m_editReqPath = new QLineEdit(specCard);
    m_btnBrowseReq = new QPushButton(specCard);
    m_btnExtractDoc = new QPushButton(specCard);
    m_btnCheckSpec = new QPushButton(specCard);
    m_btnCheckSpec->setObjectName(QStringLiteral("ApplePrimaryButton"));

    specGrid->addWidget(m_lblSpecTitle, 0, 0, 1, 5);
    specGrid->addWidget(m_lblReqPath, 1, 0);
    specGrid->addWidget(m_editReqPath, 1, 1);
    specGrid->addWidget(m_btnBrowseReq, 1, 2);
    specGrid->addWidget(m_btnExtractDoc, 1, 3);
    specGrid->addWidget(m_btnCheckSpec, 1, 4);
    specGrid->setColumnStretch(1, 1);
    topCardsLay->addWidget(specCard);

    // 2. Regression Pack & Offline Fixed Stress Replay Card
    auto *regCard = new AppleCard(topContainer);
    auto *regGrid = new QGridLayout(regCard);
    regGrid->setContentsMargins(14, 10, 14, 10);
    regGrid->setHorizontalSpacing(8);
    regGrid->setVerticalSpacing(6);

    m_lblRegTitle = new QLabel(regCard);
    m_lblRegTitle->setObjectName(QStringLiteral("AppleSectionTitle"));
    m_lblRepoDir = new QLabel(regCard);
    m_editRepoDir = new QLineEdit(defaultRepo, regCard);
    m_btnBrowseRepo = new QPushButton(regCard);
    m_btnArchiveRun = new QPushButton(regCard);
    m_btnApproveBase = new QPushButton(regCard);
    m_btnApproveBase->setObjectName(QStringLiteral("ApplePrimaryButton"));

    m_lblRecipe = new QLabel(regCard);
    m_editRecipePath = new QLineEdit(regCard);
    m_btnBrowseRecipe = new QPushButton(regCard);
    m_btnReplayStress = new QPushButton(regCard);
    m_btnReplayStress->setObjectName(QStringLiteral("ApplePrimaryButton"));

    regGrid->addWidget(m_lblRegTitle, 0, 0, 1, 5);
    regGrid->addWidget(m_lblRepoDir, 1, 0);
    regGrid->addWidget(m_editRepoDir, 1, 1);
    regGrid->addWidget(m_btnBrowseRepo, 1, 2);
    regGrid->addWidget(m_btnArchiveRun, 1, 3);
    regGrid->addWidget(m_btnApproveBase, 1, 4);

    regGrid->addWidget(m_lblRecipe, 2, 0);
    regGrid->addWidget(m_editRecipePath, 2, 1, 1, 2);
    regGrid->addWidget(m_btnBrowseRecipe, 2, 3);
    regGrid->addWidget(m_btnReplayStress, 2, 4);
    regGrid->setColumnStretch(1, 1);
    topCardsLay->addWidget(regCard);

    // 3. Wine API Trace & Change-Driven Fast Regression Selector Card
    auto *wineCard = new AppleCard(topContainer);
    auto *wineGrid = new QGridLayout(wineCard);
    wineGrid->setContentsMargins(14, 10, 14, 10);
    wineGrid->setHorizontalSpacing(8);
    wineGrid->setVerticalSpacing(6);

    m_lblWineTitle = new QLabel(wineCard);
    m_lblWineTitle->setObjectName(QStringLiteral("AppleSectionTitle"));
    m_chkTraceEnabled = new QCheckBox(wineCard);
    m_lblTraceMods = new QLabel(wineCard);
    m_editTraceMods = new QLineEdit(QStringLiteral("user32,kernel32"), wineCard);
    m_lblChangedFiles = new QLabel(wineCard);
    m_editChangedFiles = new QLineEdit(QStringLiteral("dlls/user32/menu.c,dlls/kernel32/file.c"), wineCard);
    m_btnSelectReg = new QPushButton(wineCard);
    m_btnSelectReg->setObjectName(QStringLiteral("ApplePrimaryButton"));

    wineGrid->addWidget(m_lblWineTitle, 0, 0, 1, 4);
    wineGrid->addWidget(m_chkTraceEnabled, 1, 0, 1, 2);
    wineGrid->addWidget(m_lblTraceMods, 1, 2);
    wineGrid->addWidget(m_editTraceMods, 1, 3);
    wineGrid->addWidget(m_lblChangedFiles, 2, 0);
    wineGrid->addWidget(m_editChangedFiles, 2, 1, 1, 2);
    wineGrid->addWidget(m_btnSelectReg, 2, 3);
    wineGrid->setColumnStretch(1, 1);
    wineGrid->setColumnStretch(3, 1);
    topCardsLay->addWidget(wineCard);
    topScroll->setWidget(topContainer);
    topScroll->setMinimumHeight(180);
    mainSplitter->addWidget(topScroll);

    // 4. Structured Result Output Card
    auto *outCard = new AppleCard(mainSplitter);
    auto *outLayout = new QVBoxLayout(outCard);
    outLayout->setContentsMargins(14, 10, 14, 12);
    outLayout->setSpacing(6);
    m_lblOutputTitle = new QLabel(outCard);
    m_lblOutputTitle->setObjectName(QStringLiteral("AppleSectionTitle"));
    m_outputView = new QPlainTextEdit(outCard);
    m_outputView->setReadOnly(true);
    m_outputView->setMinimumHeight(150);
    m_outputView->setFont(AppleTheme::preferredMonoFont(10));
    outLayout->addWidget(m_lblOutputTitle);
    outLayout->addWidget(m_outputView, 1);
    mainSplitter->addWidget(outCard);
    mainSplitter->setStretchFactor(0, 3);
    mainSplitter->setStretchFactor(1, 2);
    outer->addWidget(mainSplitter, 1);

    connect(m_editReqPath, &QLineEdit::textChanged, this, &RegressionSpecWidget::requirementsPathChanged);
    connect(m_btnBrowseReq, &QPushButton::clicked, this, &RegressionSpecWidget::onBrowseReq);
    connect(m_btnExtractDoc, &QPushButton::clicked, this, &RegressionSpecWidget::onExtractSpecFromDoc);
    connect(m_btnCheckSpec, &QPushButton::clicked, this, &RegressionSpecWidget::onCheckSpecCoverage);
    connect(m_btnBrowseRepo, &QPushButton::clicked, this, &RegressionSpecWidget::onBrowseRepo);
    connect(m_btnArchiveRun, &QPushButton::clicked, this, &RegressionSpecWidget::onArchiveLastRun);
    connect(m_btnApproveBase, &QPushButton::clicked, this, &RegressionSpecWidget::onApproveBaseline);
    connect(m_btnBrowseRecipe, &QPushButton::clicked, this, &RegressionSpecWidget::onBrowseRecipe);
    connect(m_btnReplayStress, &QPushButton::clicked, this, &RegressionSpecWidget::onReplayStressClicked);
    connect(m_btnSelectReg, &QPushButton::clicked, this, &RegressionSpecWidget::onRunChangeSelectionClicked);
    connect(&I18n::instance(), &I18n::languageChanged, this, &RegressionSpecWidget::retranslateUi);

    retranslateUi();
}

void RegressionSpecWidget::setContext(const QString &profilesDir,
                                      const AppManifest *manifest,
                                      const CandidateEntry *entry,
                                      const TestPlan *plan,
                                      const QString &lastPublishedReportDir) {
    m_profilesDir = profilesDir;
    m_manifest = manifest;
    m_entry = entry;
    m_plan = plan;
    m_lastReportDir = lastPublishedReportDir;
}

QStringList RegressionSpecWidget::traceWineModules() const {
    QStringList out;
    if (!m_editTraceMods) return out;
    for (const QString &m : m_editTraceMods->text().split(QLatin1Char(','), wv::kSkipEmptyParts)) {
        const QString t = m.trimmed();
        if (!t.isEmpty()) out.append(t);
    }
    return out;
}

void RegressionSpecWidget::setRegressionRepoDir(const QString &dir) {
    if (m_editRepoDir) m_editRepoDir->setText(dir);
}

void RegressionSpecWidget::setChangedFilesText(const QString &csv) {
    if (m_editChangedFiles) m_editChangedFiles->setText(csv);
}

void RegressionSpecWidget::retranslateUi() {
    m_lblSpecTitle->setText(trBi("产品说明与版本需求规格 (requirements.json)", "Product Documentation & Requirements Spec"));
    m_lblReqPath->setText(trBi("规格文件:", "Spec JSON:"));
    m_editReqPath->setPlaceholderText(trBi("可选：选择已审阅的 requirements.json（留空则按应用+入口自动发现）",
                                           "Optional: select reviewed requirements.json (empty = auto-discover by app+entry)"));
    m_btnBrowseReq->setText(trBi("浏览...", "Browse..."));
    m_btnExtractDoc->setText(trBi("从说明提取", "Extract Doc"));
    m_btnCheckSpec->setText(trBi("核查覆盖度", "Check Coverage"));

    m_lblRegTitle->setText(trBi("按应用版本化回归包 · 基线审批与离线固定压测回放", "Per-App Regression Pack · Approval & Offline Fixed Stress"));
    m_lblRepoDir->setText(trBi("回归库目录:", "Repo Dir:"));
    m_btnBrowseRepo->setText(trBi("浏览...", "Browse..."));
    m_btnArchiveRun->setText(trBi("归档上次运行", "Archive Run"));
    m_btnApproveBase->setText(trBi("审批为基线", "Approve Baseline"));

    m_lblRecipe->setText(trBi("压测配方:", "Stress Recipe:"));
    m_editRecipePath->setPlaceholderText(trBi("选择已审批的 stress_recipe.json（离线免 AI 回放）...",
                                              "Select an approved stress_recipe.json (offline, no AI required)..."));
    m_btnBrowseRecipe->setText(trBi("浏览...", "Browse..."));
    m_btnReplayStress->setText(trBi("离线压测回放", "Replay Stress"));

    m_lblWineTitle->setText(trBi("Wine API 限量诊断追踪 (+relay) 与变更驱动快速选测", "Bounded Wine API Trace (+relay) & Change-Driven Selection"));
    m_chkTraceEnabled->setText(trBi("下次运行启用限量诊断追踪（排除性能基线且禁批基线）",
                                    "Enable bounded diagnostic trace on next run (excluded from perf/baseline approval)"));
    m_lblTraceMods->setText(trBi("追踪模块:", "Modules:"));
    m_lblChangedFiles->setText(trBi("改动源码:", "Changed Files:"));
    m_btnSelectReg->setText(trBi("生成回归选测清单", "Select Regression"));

    m_lblOutputTitle->setText(trBi("规格 / 审批 / 选测结构化输出", "Structured Spec / Approval / Selection Output"));
}

void RegressionSpecWidget::appendOutputJson(const QString &title, const QJsonObject &obj) {
    const QString pretty = QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Indented));
    m_outputView->setPlainText(QStringLiteral("=== %1 ===\n%2").arg(title, pretty));
}

void RegressionSpecWidget::onBrowseReq() {
    const QString p = QFileDialog::getOpenFileName(
        this, trBi("选择产品需求规格文件", "Select Product Requirements Spec"),
        m_profilesDir, QStringLiteral("JSON (*.json);;All Files (*)"));
    if (!p.isEmpty()) m_editReqPath->setText(p);
}

void RegressionSpecWidget::onExtractSpecFromDoc() {
    const QString docPath = QFileDialog::getOpenFileName(
        this, trBi("选择产品使用说明或版本发布文档", "Select Product Guide or Release Notes"),
        QString(), QStringLiteral("Markdown / Text (*.md *.txt);;All Files (*)"));
    if (docPath.isEmpty()) return;

    const QString savePath = QFileDialog::getSaveFileName(
        this, trBi("保存提取的 requirements.json", "Save Extracted requirements.json"),
        QStringLiteral("requirements.json"), QStringLiteral("JSON (*.json)"));
    if (savePath.isEmpty()) return;

    const QString appId = (m_manifest && !m_manifest->debPackage.isEmpty())
        ? m_manifest->debPackage
        : QFileInfo(docPath).completeBaseName();
    const QString entryId = (m_entry && !m_entry->entryId.isEmpty()) ? m_entry->entryId : QStringLiteral("main");
    const QString profileId = (m_plan && !m_plan->appProfile.isEmpty()) ? m_plan->appProfile : QStringLiteral("PROFILE_UTILITY_TOOL");

    ProductRequirementsSpec spec;
    QString err;
    if (!RequirementsSpecManager::extractFromProductDoc(
            docPath, appId, entryId, appId, profileId,
            QStringLiteral("standard"), QStringLiteral("zh-CN"), QStringLiteral("i386"), &spec, &err)) {
        QMessageBox::warning(this, trBi("提取失败", "Extraction Failed"), err);
        return;
    }
    if (!RequirementsSpecManager::saveToFile(savePath, spec, &err)) {
        QMessageBox::warning(this, trBi("保存失败", "Save Failed"), err);
        return;
    }
    m_editReqPath->setText(savePath);
    appendOutputJson(trBi("已从产品说明提取需求规格", "Extracted Product Requirements Spec"), spec.toJson());
}

void RegressionSpecWidget::onCheckSpecCoverage() {
    if (!m_manifest || !m_entry || !m_plan || m_plan->cases.isEmpty()) {
        QMessageBox::information(this, trBi("需要静态分析", "Analysis Required"),
                                 trBi("请先在上方导入并完成目标应用静态分析。",
                                      "Please import and analyze a target application first."));
        return;
    }
    QString specFile = requirementsPath();
    if (specFile.isEmpty() && !m_profilesDir.isEmpty()) {
        specFile = RequirementsSpecManager::discoverForEntry(m_profilesDir, *m_manifest, *m_entry, m_plan->appProfile);
    }
    ProductRequirementsSpec spec;
    const ProductRequirementsSpec *specPtr = nullptr;
    if (!specFile.isEmpty()) {
        QString err;
        if (!RequirementsSpecManager::loadFromFile(specFile, &spec, &err)) {
            QMessageBox::warning(this, trBi("规格加载失败", "Spec Load Failed"), err);
            return;
        }
        specPtr = &spec;
    }
    const RequirementCoverageSummary cov =
        RequirementsSpecManager::evaluatePlanCoverage(specPtr, *m_plan, *m_manifest, *m_entry);
    appendOutputJson(trBi("产品规格覆盖度核查", "Product Spec Coverage Check"), cov.toJson());
}

void RegressionSpecWidget::onBrowseRepo() {
    const QString dir = QFileDialog::getExistingDirectory(
        this, trBi("选择按应用回归库根目录", "Select Regression Repository Root"),
        m_editRepoDir->text().trimmed());
    if (!dir.isEmpty()) m_editRepoDir->setText(dir);
}

void RegressionSpecWidget::onArchiveLastRun() {
    if (m_lastReportDir.isEmpty() || !QFileInfo(m_lastReportDir).isDir()) {
        QMessageBox::information(this, trBi("无已发布报告", "No Published Report"),
                                 trBi("请先完成一次已成功发布的测试运行，或选择归档目录。",
                                      "Complete a published test run first before archiving."));
        return;
    }
    RegressionArchiveInfo info;
    QString err;
    if (!RegressionPack::archiveRun(m_lastReportDir, regressionRepoDir(), {}, &info, &err)) {
        QMessageBox::warning(this, trBi("归档失败", "Archive Failed"), err);
        return;
    }
    appendOutputJson(trBi("回归包归档完成", "Regression Run Archived"), info.toJson());
}

void RegressionSpecWidget::onApproveBaseline() {
    const QString archDir = QFileDialog::getExistingDirectory(
        this, trBi("选择待审批的已归档运行目录", "Select Archived Run Directory to Approve"),
        regressionRepoDir());
    if (archDir.isEmpty()) return;

    bool ok = false;
    const QString note = QInputDialog::getText(
        this, trBi("审批说明", "Approval Note"),
        trBi("请输入人工审批备注（仅接受完整 PASS 且通过交叉验证的运行）：",
             "Enter approval note (only complete, cross-validated PASS runs are accepted):"),
        QLineEdit::Normal, QStringLiteral("Verified in WineVerity GUI"), &ok);
    if (!ok) return;

    QString err;
    if (!RegressionPack::approveBaseline(regressionRepoDir(), archDir, note.trimmed(), &err)) {
        appendOutputJson(trBi("基线审批被拒（安全拦截）", "Baseline Approval Rejected"),
                         QJsonObject{{"ok", false}, {"archived_run_dir", archDir}, {"error", err}});
        QMessageBox::warning(this, trBi("基线审批被拒", "Baseline Approval Rejected"), err);
        return;
    }
    appendOutputJson(trBi("基线审批通过", "Baseline Approved"),
                     QJsonObject{{"ok", true}, {"archived_run_dir", archDir}, {"note", note.trimmed()}});
}

void RegressionSpecWidget::onBrowseRecipe() {
    const QString p = QFileDialog::getOpenFileName(
        this, trBi("选择已审批固定压测配方", "Select Approved Stress Recipe"),
        regressionRepoDir(), QStringLiteral("Stress Recipe (stress_recipe.json *.json);;All Files (*)"));
    if (!p.isEmpty()) m_editRecipePath->setText(p);
}

void RegressionSpecWidget::onReplayStressClicked() {
    const QString rec = stressRecipePath();
    if (rec.isEmpty()) {
        QMessageBox::warning(this, trBi("缺少配方", "Recipe Required"),
                             trBi("请先选择一个已审批的 stress_recipe.json 配方文件。",
                                  "Please select an approved stress_recipe.json file first."));
        return;
    }
    emit replayFixedStressRequested(rec);
}

bool RegressionSpecWidget::runChangeSelectionNow(QString *errorOut) {
    if (errorOut) errorOut->clear();
    QStringList changed;
    for (const QString &f : m_editChangedFiles->text().split(QLatin1Char(','), wv::kSkipEmptyParts)) {
        const QString t = f.trimmed();
        if (!t.isEmpty()) changed.append(t);
    }
    if (changed.isEmpty()) {
        if (errorOut) *errorOut = trBi("请输入至少一个 Wine 源码改动路径。", "Enter at least one changed Wine source file path.");
        return false;
    }
    RegressionSelectionResult sel;
    QString err;
    if (!WineCallIndex::selectRegressionForChangedFiles(regressionRepoDir(), changed, &sel, &err)) {
        if (errorOut) *errorOut = err;
        return false;
    }
    appendOutputJson(trBi("变更驱动回归选测清单", "Change-Driven Regression Selection"), sel.toJson());
    return true;
}

void RegressionSpecWidget::onRunChangeSelectionClicked() {
    QString err;
    if (!runChangeSelectionNow(&err)) {
        QMessageBox::warning(this, trBi("选测失败", "Selection Failed"), err);
    }
}

} // namespace wv
