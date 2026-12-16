#include "widgets/parity_compare_widget.h"

#include "i18n/i18n.h"

#include <QDir>
#include <QFileDialog>
#include <QGridLayout>
#include <QHeaderView>
#include <QMessageBox>
#include <QPixmap>
#include <QSplitter>
#include <QStandardPaths>
#include <QVBoxLayout>

namespace wv {

ParityCompareWidget::ParityCompareWidget(QWidget *parent)
    : QWidget(parent) {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(6, 6, 6, 6);

    auto *grid = new QGridLayout();
    m_lblA = new QLabel(this);
    m_lblB = new QLabel(this);
    m_editA = new QLineEdit(this);
    m_editB = new QLineEdit(this);
    m_btnBrowseA = new QPushButton(this);
    m_btnBrowseB = new QPushButton(this);
    m_btnCompare = new QPushButton(this);

    grid->addWidget(m_lblA, 0, 0);
    grid->addWidget(m_editA, 0, 1);
    grid->addWidget(m_btnBrowseA, 0, 2);
    grid->addWidget(m_lblB, 1, 0);
    grid->addWidget(m_editB, 1, 1);
    grid->addWidget(m_btnBrowseB, 1, 2);
    grid->addWidget(m_btnCompare, 0, 3, 2, 1);
    root->addLayout(grid);

    m_summaryBanner = new QLabel(this);
    m_summaryBanner->setWordWrap(true);
    m_summaryBanner->setStyleSheet(
        QStringLiteral("QLabel { background: #f8fafc; border: 1px solid #cbd5e1; border-radius: 4px; padding: 6px 10px; }"));
    root->addWidget(m_summaryBanner);

    auto *splitter = new QSplitter(Qt::Vertical, this);
    m_table = new QTableWidget(0, 6, splitter);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setSelectionMode(QAbstractItemView::SingleSelection);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->horizontalHeader()->setStretchLastSection(true);
    splitter->addWidget(m_table);

    m_diffPreview = new QLabel(splitter);
    m_diffPreview->setAlignment(Qt::AlignCenter);
    m_diffPreview->setMinimumHeight(180);
    m_diffPreview->setStyleSheet(QStringLiteral("QLabel { background: #161a21; color: #cbd5e1; border-radius: 4px; }"));
    splitter->addWidget(m_diffPreview);
    splitter->setStretchFactor(0, 2);
    splitter->setStretchFactor(1, 2);

    root->addWidget(splitter, 1);

    connect(m_btnBrowseA, &QPushButton::clicked, this, &ParityCompareWidget::onBrowseA);
    connect(m_btnBrowseB, &QPushButton::clicked, this, &ParityCompareWidget::onBrowseB);
    connect(m_btnCompare, &QPushButton::clicked, this, &ParityCompareWidget::onRunCompareClicked);
    connect(m_table, &QTableWidget::itemSelectionChanged, this, &ParityCompareWidget::onRowSelected);
    connect(&I18n::instance(), &I18n::languageChanged, this, &ParityCompareWidget::retranslateUi);
    retranslateUi();
}

void ParityCompareWidget::setRunDirs(const QString &dirA, const QString &dirB) {
    m_editA->setText(dirA);
    m_editB->setText(dirB);
}

void ParityCompareWidget::onBrowseA() {
    const QString d = QFileDialog::getExistingDirectory(this, trBi("选择运行记录 A 目录", "Select Run Report Directory A"));
    if (!d.isEmpty()) m_editA->setText(d);
}

void ParityCompareWidget::onBrowseB() {
    const QString d = QFileDialog::getExistingDirectory(this, trBi("选择运行记录 B 目录", "Select Run Report Directory B"));
    if (!d.isEmpty()) m_editB->setText(d);
}

bool ParityCompareWidget::runComparisonNow(QString *errorOut) {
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

    QString err;
    if (!ParityComparator::compareRuns(a, b, m_lastOutDir, &m_lastReport, &err)) {
        if (errorOut) *errorOut = err;
        return false;
    }

    m_table->setRowCount(m_lastReport.cases.size());
    for (int i = 0; i < m_lastReport.cases.size(); ++i) {
        const auto &c = m_lastReport.cases[i];
        m_table->setItem(i, 0, new QTableWidgetItem(c.caseId));
        m_table->setItem(i, 1, new QTableWidgetItem(c.severity));
        m_table->setItem(i, 2, new QTableWidgetItem(c.statusA));
        m_table->setItem(i, 3, new QTableWidgetItem(c.statusB));
        m_table->setItem(i, 4, new QTableWidgetItem(c.classification));
        const QString vis = c.visualComparable
            ? QStringLiteral("SSIM=%1 (diff %2%)").arg(c.visualSsim, 0, 'f', 4).arg(c.visualDiffRatio * 100.0, 0, 'f', 2)
            : (c.visualNonComparableReason.isEmpty() ? QStringLiteral("-") : c.visualNonComparableReason);
        m_table->setItem(i, 5, new QTableWidgetItem(vis));
    }
    m_table->resizeColumnsToContents();
    retranslateUi();
    return true;
}

void ParityCompareWidget::onRunCompareClicked() {
    QString err;
    if (!runComparisonNow(&err)) {
        QMessageBox::warning(this, trBi("对比失败", "Comparison Failed"), err);
    }
}

void ParityCompareWidget::onRowSelected() {
    const int row = m_table->currentRow();
    if (row < 0 || row >= m_lastReport.cases.size()) return;
    const auto &c = m_lastReport.cases[row];
    if (c.diffImageRelPath.isEmpty()) {
        m_diffPreview->setPixmap(QPixmap());
        m_diffPreview->setText(trBi("该用例无成对视觉差异图", "No paired visual diff image for this case"));
        return;
    }
    const QPixmap pm(m_lastOutDir + QLatin1Char('/') + c.diffImageRelPath);
    if (pm.isNull()) {
        m_diffPreview->setText(trBi("无法加载差异图", "Unable to load diff image"));
        return;
    }
    m_diffPreview->setPixmap(pm.scaled(m_diffPreview->size() - QSize(8, 8), Qt::KeepAspectRatio, Qt::SmoothTransformation));
}

void ParityCompareWidget::retranslateUi() {
    m_lblA->setText(trBi("基准运行 A 目录：", "Baseline Run A:"));
    m_lblB->setText(trBi("对比运行 B 目录：", "Compare Run B:"));
    m_btnBrowseA->setText(trBi("浏览...", "Browse..."));
    m_btnBrowseB->setText(trBi("浏览...", "Browse..."));
    m_btnCompare->setText(trBi("执行对比 Diff", "Run Parity Diff"));
    m_table->setHorizontalHeaderLabels({
        trBi("用例 ID", "Case ID"),
        trBi("等级", "Severity"),
        trBi("运行 A", "Run A"),
        trBi("运行 B", "Run B"),
        trBi("对比分类", "Classification"),
        trBi("视觉相似度", "Visual SSIM"),
    });

    if (m_lastReport.runIdA.isEmpty()) {
        m_summaryBanner->setText(trBi("请选择两次 Wine（或 Windows）测试归档目录，执行功能、视觉与性能多维对比。",
                                      "Select two archived Wine (or Windows) report directories to compare functional, visual, and performance results."));
        m_diffPreview->setText(trBi("选择含截图的对比行以查看三联差异热力图 (A | B | Diff)",
                                    "Select a case row with screenshots to inspect the 3-panel diff heatmap (A | B | Diff)"));
    } else {
        m_summaryBanner->setText(
            trBi("功能可比: %1 | 视觉可比: %2 | 首个分歧: %3\n说明: %4",
                 "Functional Comparable: %1 | Visual Comparable: %2 | First Divergence: %3\nNote: %4")
                .arg(m_lastReport.functionalComparable ? QStringLiteral("YES") : QStringLiteral("NO"),
                     m_lastReport.visualComparable ? QStringLiteral("YES") : QStringLiteral("NO"),
                     m_lastReport.firstDivergenceCaseId.isEmpty() ? trBi("无", "None") : m_lastReport.firstDivergenceDetail,
                     m_lastReport.attributionNote));
    }
}

} // namespace wv
