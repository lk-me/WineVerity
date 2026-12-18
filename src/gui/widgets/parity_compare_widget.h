#pragma once

#include "parity/parity_comparator.h"

#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QTableWidget>
#include <QWidget>

namespace wv {

class ParityCompareWidget : public QWidget {
    Q_OBJECT

public:
    explicit ParityCompareWidget(QWidget *parent = nullptr);

    void setRunDirs(const QString &dirA, const QString &dirB);
    bool runComparisonNow(QString *errorOut = nullptr);
    const ComparisonReport &lastReport() const { return m_lastReport; }

public slots:
    void retranslateUi();

private slots:
    void onBrowseA();
    void onBrowseB();
    void onRunCompareClicked();
    void onRowSelected();

private:
    QLabel *m_lblA = nullptr;
    QLabel *m_lblB = nullptr;
    QLabel *m_lblCases = nullptr;
    QLineEdit *m_editA = nullptr;
    QLineEdit *m_editB = nullptr;
    QLineEdit *m_editCases = nullptr;
    QPushButton *m_btnBrowseA = nullptr;
    QPushButton *m_btnBrowseB = nullptr;
    QPushButton *m_btnCompare = nullptr;
    QLabel *m_summaryBanner = nullptr;
    QTableWidget *m_table = nullptr;
    QLabel *m_diffPreview = nullptr;

    QString m_lastOutDir;
    ComparisonReport m_lastReport;
};

} // namespace wv
