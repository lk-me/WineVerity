#pragma once

#include "model/types.h"
#include "plan/plan_compiler.h"
#include "report/result_aggregator.h"

#include <QAbstractItemModel>
#include <QSortFilterProxyModel>

namespace wv {

struct CaseRowItem {
    QString caseId;
    QString name;
    CategoryId category = CategoryId::Lifecycle;
    Severity severity = Severity::P1;
    bool required = true;
    CaseSource source = CaseSource::Fixed;
    bool executed = false;
    bool running = false;
    bool catalogOnly = false; // Post-login discovered & authored UI case not executed in this run
    CaseStatus status = CaseStatus::Blocked;
    QString reasonCode;
    QString detail;
    qint64 durationMs = 0;
    QStringList evidencePaths;
};

class CaseTreeModel : public QAbstractItemModel {
    Q_OBJECT

public:
    enum Column {
        ColId = 0,
        ColName,
        ColSeverity,
        ColRequired,
        ColSource,
        ColStatus,
        ColDuration,
        ColReasonEvidence,
        ColCount
    };

    enum CustomRole {
        RoleIsCategory = Qt::UserRole + 1,
        RoleCategoryId,
        RoleSeverity,
        RoleRequired,
        RoleSource,
        RoleExecuted,
        RoleRunning,
        RoleStatus,
        RoleCaseId,
    };

    explicit CaseTreeModel(QObject *parent = nullptr);

    void clear();
    void loadPlan(const TestPlan &plan);
    void appendPlannedCases(const QList<TestCaseSpec> &plannedCases);
    void appendCatalogCases(const QList<TestCaseSpec> &catalogCases);
    void applyResults(const QList<CaseResult> &results);
    QModelIndex markCaseRunning(const TestCaseSpec &spec);
    void clearRunningMarkers();
    QModelIndex upsertCaseResult(const CaseResult &cr);
    QModelIndex indexForCaseId(const QString &caseId) const;
    int totalCaseCount() const;
    int catalogedOnlyCount() const;

    QModelIndex index(int row, int column, const QModelIndex &parent = QModelIndex()) const override;
    QModelIndex parent(const QModelIndex &child) const override;
    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    int columnCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override;

public slots:
    void refreshTranslations();

private:
    struct CategoryBucket {
        CategoryId id = CategoryId::Lifecycle;
        QList<CaseRowItem> items;
        QHash<QString, int> indexByCaseId;
    };

    int bucketIndexFor(CategoryId cat) const;
    void rebuildIndex(CategoryBucket &bucket);
    void sortBucketBySeverity(CategoryBucket &bucket);

    QList<CategoryBucket> m_buckets;
};

class CaseFilterProxyModel : public QSortFilterProxyModel {
    Q_OBJECT

public:
    explicit CaseFilterProxyModel(QObject *parent = nullptr);

    void setSeverityFilter(int severityValue);   // -1 = All, else static_cast<int>(Severity)
    void setCategoryFilter(int categoryValue);   // -1 = All, else static_cast<int>(CategoryId)
    void setStatusFilter(int statusValue);       // -1 = All, -2 = Pending, else static_cast<int>(CaseStatus)
    void setRequiredOnly(bool onlyRequired);
    void setSearchText(const QString &text);

protected:
    bool filterAcceptsRow(int sourceRow, const QModelIndex &sourceParent) const override;

private:
    bool matchesLeaf(const QModelIndex &leafIdx) const;

    int m_severityFilter = -1;
    int m_categoryFilter = -1;
    int m_statusFilter = -1;
    bool m_requiredOnly = false;
    QString m_searchText;
};

} // namespace wv
