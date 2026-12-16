#include "models/case_tree_model.h"

#include "i18n/i18n.h"

#include <QBrush>
#include <QColor>
#include <QFont>

#include <algorithm>

namespace wv {

namespace {

QColor severityColor(Severity s) {
    switch (s) {
    case Severity::P0: return QColor(200, 38, 38);
    case Severity::P1: return QColor(205, 110, 18);
    case Severity::P2: return QColor(37, 109, 195);
    case Severity::P3: return QColor(124, 77, 185);
    }
    return QColor(80, 80, 80);
}

QColor statusColor(bool executed, CaseStatus st) {
    if (!executed) return QColor(110, 120, 132);
    switch (st) {
    case CaseStatus::Pass:          return QColor(22, 138, 66);
    case CaseStatus::Fail:          return QColor(205, 36, 36);
    case CaseStatus::Blocked:       return QColor(196, 122, 14);
    case CaseStatus::Skip:          return QColor(95, 112, 135);
    case CaseStatus::NotApplicable: return QColor(130, 130, 130);
    }
    return QColor(80, 80, 80);
}

} // namespace

CaseTreeModel::CaseTreeModel(QObject *parent)
    : QAbstractItemModel(parent) {
    static const QList<CategoryId> kOrder = {
        CategoryId::Lifecycle,
        CategoryId::Interaction,
        CategoryId::Network,
        CategoryId::Render,
        CategoryId::Service,
        CategoryId::Stress,
    };
    for (CategoryId c : kOrder) {
        m_buckets.append(CategoryBucket{c, {}});
    }
    connect(&I18n::instance(), &I18n::languageChanged, this, &CaseTreeModel::refreshTranslations);
}

int CaseTreeModel::bucketIndexFor(CategoryId cat) const {
    for (int i = 0; i < m_buckets.size(); ++i) {
        if (m_buckets[i].id == cat) return i;
    }
    return 0;
}

void CaseTreeModel::sortBucketBySeverity(CategoryBucket &bucket) {
    std::stable_sort(bucket.items.begin(), bucket.items.end(),
                     [](const CaseRowItem &a, const CaseRowItem &b) {
                         return static_cast<int>(a.severity) < static_cast<int>(b.severity);
                     });
}

void CaseTreeModel::clear() {
    beginResetModel();
    for (auto &b : m_buckets) b.items.clear();
    endResetModel();
}

void CaseTreeModel::loadPlan(const TestPlan &plan) {
    beginResetModel();
    for (auto &b : m_buckets) b.items.clear();
    for (const auto &c : plan.cases) {
        CaseRowItem row;
        row.caseId = c.caseId;
        row.name = c.name;
        row.category = c.category;
        row.severity = c.severity;
        row.required = c.required;
        row.source = c.source;
        row.executed = false;
        m_buckets[bucketIndexFor(c.category)].items.append(row);
    }
    for (auto &b : m_buckets) sortBucketBySeverity(b);
    endResetModel();
}

void CaseTreeModel::applyResults(const QList<CaseResult> &results) {
    for (const auto &cr : results) {
        upsertCaseResult(cr);
    }
}

void CaseTreeModel::upsertCaseResult(const CaseResult &cr) {
    const int bi = bucketIndexFor(cr.category);
    auto &bucket = m_buckets[bi];
    const QModelIndex catIdx = index(bi, 0);

    for (int r = 0; r < bucket.items.size(); ++r) {
        if (bucket.items[r].caseId == cr.caseId) {
            auto &it = bucket.items[r];
            it.name = cr.name;
            it.severity = cr.severity;
            it.required = cr.required;
            it.source = cr.source;
            it.executed = true;
            it.status = cr.status;
            it.reasonCode = cr.reasonCode;
            it.detail = cr.detail;
            it.durationMs = cr.durationMs;
            it.evidencePaths = cr.evidencePaths;
            emit dataChanged(index(r, 0, catIdx), index(r, ColCount - 1, catIdx));
            emit dataChanged(index(bi, 0), index(bi, ColCount - 1));
            return;
        }
    }

    const int newRow = bucket.items.size();
    beginInsertRows(catIdx, newRow, newRow);
    CaseRowItem row;
    row.caseId = cr.caseId;
    row.name = cr.name;
    row.category = cr.category;
    row.severity = cr.severity;
    row.required = cr.required;
    row.source = cr.source;
    row.executed = true;
    row.status = cr.status;
    row.reasonCode = cr.reasonCode;
    row.detail = cr.detail;
    row.durationMs = cr.durationMs;
    row.evidencePaths = cr.evidencePaths;
    bucket.items.append(row);
    endInsertRows();
    emit dataChanged(index(bi, 0), index(bi, ColCount - 1));
}

int CaseTreeModel::totalCaseCount() const {
    int n = 0;
    for (const auto &b : m_buckets) n += b.items.size();
    return n;
}

QModelIndex CaseTreeModel::index(int row, int column, const QModelIndex &parent) const {
    if (column < 0 || column >= ColCount || row < 0) return {};
    if (!parent.isValid()) {
        if (row >= m_buckets.size()) return {};
        return createIndex(row, column, quintptr(0));
    }
    if (parent.internalId() != 0) {
        return {}; // Leaf nodes have no children
    }
    const int bi = parent.row();
    if (bi < 0 || bi >= m_buckets.size() || row >= m_buckets[bi].items.size()) return {};
    return createIndex(row, column, static_cast<quintptr>(bi + 1));
}

QModelIndex CaseTreeModel::parent(const QModelIndex &child) const {
    if (!child.isValid() || child.internalId() == 0) return {};
    const int bi = static_cast<int>(child.internalId()) - 1;
    if (bi < 0 || bi >= m_buckets.size()) return {};
    return createIndex(bi, 0, quintptr(0));
}

int CaseTreeModel::rowCount(const QModelIndex &parent) const {
    if (!parent.isValid()) return m_buckets.size();
    if (parent.internalId() != 0) return 0;
    const int bi = parent.row();
    if (bi < 0 || bi >= m_buckets.size()) return 0;
    return m_buckets[bi].items.size();
}

int CaseTreeModel::columnCount(const QModelIndex &) const {
    return ColCount;
}

QVariant CaseTreeModel::data(const QModelIndex &idx, int role) const {
    if (!idx.isValid()) return {};
    const auto &i18n = I18n::instance();

    // Category group row
    if (idx.internalId() == 0) {
        const auto &b = m_buckets[idx.row()];
        if (role == RoleIsCategory) return true;
        if (role == RoleCategoryId) return static_cast<int>(b.id);
        if (role == Qt::FontRole) {
            QFont f;
            f.setBold(true);
            return f;
        }
        if (role == Qt::BackgroundRole) {
            return QBrush(QColor(241, 245, 249));
        }
        if (role == Qt::DisplayRole) {
            if (idx.column() == ColId) {
                return QStringLiteral("%1 (%2)").arg(i18n.categoryName(b.id)).arg(b.items.size());
            }
            if (idx.column() == ColStatus && !b.items.isEmpty()) {
                int pass = 0, fail = 0, blocked = 0;
                for (const auto &it : b.items) {
                    if (!it.executed) continue;
                    if (it.status == CaseStatus::Pass) ++pass;
                    else if (it.status == CaseStatus::Fail) ++fail;
                    else if (it.status == CaseStatus::Blocked) ++blocked;
                }
                return QStringLiteral("PASS:%1  FAIL:%2  BLK:%3").arg(pass).arg(fail).arg(blocked);
            }
        }
        return {};
    }

    // Leaf case row
    const int bi = static_cast<int>(idx.internalId()) - 1;
    const auto &item = m_buckets[bi].items[idx.row()];

    if (role == RoleIsCategory) return false;
    if (role == RoleCategoryId) return static_cast<int>(item.category);
    if (role == RoleSeverity) return static_cast<int>(item.severity);
    if (role == RoleRequired) return item.required;
    if (role == RoleSource) return static_cast<int>(item.source);
    if (role == RoleExecuted) return item.executed;
    if (role == RoleStatus) return static_cast<int>(item.status);
    if (role == RoleCaseId) return item.caseId;

    if (role == Qt::ForegroundRole) {
        if (idx.column() == ColSeverity) return QBrush(severityColor(item.severity));
        if (idx.column() == ColStatus) return QBrush(statusColor(item.executed, item.status));
    }
    if (role == Qt::FontRole && (idx.column() == ColSeverity || idx.column() == ColStatus)) {
        QFont f;
        f.setBold(true);
        return f;
    }
    if (role == Qt::ToolTipRole) {
        return item.detail.isEmpty() ? item.name : item.detail;
    }

    if (role == Qt::DisplayRole) {
        switch (idx.column()) {
        case ColId:       return item.caseId;
        case ColName:     return item.name;
        case ColSeverity: return i18n.severityName(item.severity);
        case ColRequired: return item.required ? i18n.bi("是", "Yes") : i18n.bi("否", "No");
        case ColSource:   return i18n.sourceName(item.source);
        case ColStatus:   return item.executed ? i18n.statusName(item.status) : i18n.bi("待执行", "Pending");
        case ColDuration: return item.executed ? QStringLiteral("%1 ms").arg(item.durationMs) : QStringLiteral("-");
        case ColReasonEvidence: {
            QStringList parts;
            if (!item.reasonCode.isEmpty()) parts.append(item.reasonCode);
            if (!item.evidencePaths.isEmpty()) parts.append(item.evidencePaths.join(QStringLiteral(", ")));
            return parts.isEmpty() ? item.detail : parts.join(QStringLiteral(" | "));
        }
        default: break;
        }
    }
    return {};
}

QVariant CaseTreeModel::headerData(int section, Qt::Orientation orientation, int role) const {
    if (orientation != Qt::Horizontal || role != Qt::DisplayRole) return {};
    const auto &i18n = I18n::instance();
    switch (section) {
    case ColId:             return i18n.bi("分类 / 用例 ID", "Category / Case ID");
    case ColName:           return i18n.bi("测试项名称", "Test Case Name");
    case ColSeverity:       return i18n.bi("严重程度", "Severity");
    case ColRequired:       return i18n.bi("必测", "Req");
    case ColSource:         return i18n.bi("来源", "Source");
    case ColStatus:         return i18n.bi("状态", "Status");
    case ColDuration:       return i18n.bi("耗时", "Duration");
    case ColReasonEvidence: return i18n.bi("原因码 / 证据", "Reason / Evidence");
    default: break;
    }
    return {};
}

void CaseTreeModel::refreshTranslations() {
    emit headerDataChanged(Qt::Horizontal, 0, ColCount - 1);
    for (int bi = 0; bi < m_buckets.size(); ++bi) {
        const QModelIndex catIdx = index(bi, 0);
        emit dataChanged(index(bi, 0), index(bi, ColCount - 1));
        if (!m_buckets[bi].items.isEmpty()) {
            emit dataChanged(index(0, 0, catIdx), index(m_buckets[bi].items.size() - 1, ColCount - 1, catIdx));
        }
    }
}

// ==================== CaseFilterProxyModel ====================

CaseFilterProxyModel::CaseFilterProxyModel(QObject *parent)
    : QSortFilterProxyModel(parent) {}

void CaseFilterProxyModel::setSeverityFilter(int severityValue) {
    m_severityFilter = severityValue;
    invalidateFilter();
}

void CaseFilterProxyModel::setCategoryFilter(int categoryValue) {
    m_categoryFilter = categoryValue;
    invalidateFilter();
}

void CaseFilterProxyModel::setStatusFilter(int statusValue) {
    m_statusFilter = statusValue;
    invalidateFilter();
}

void CaseFilterProxyModel::setRequiredOnly(bool onlyRequired) {
    m_requiredOnly = onlyRequired;
    invalidateFilter();
}

void CaseFilterProxyModel::setSearchText(const QString &text) {
    m_searchText = text.trimmed();
    invalidateFilter();
}

bool CaseFilterProxyModel::matchesLeaf(const QModelIndex &leafIdx) const {
    if (!leafIdx.isValid()) return false;
    if (m_categoryFilter >= 0 && leafIdx.data(CaseTreeModel::RoleCategoryId).toInt() != m_categoryFilter) {
        return false;
    }
    if (m_severityFilter >= 0 && leafIdx.data(CaseTreeModel::RoleSeverity).toInt() != m_severityFilter) {
        return false;
    }
    if (m_requiredOnly && !leafIdx.data(CaseTreeModel::RoleRequired).toBool()) {
        return false;
    }
    if (m_statusFilter == -2) {
        if (leafIdx.data(CaseTreeModel::RoleExecuted).toBool()) return false;
    } else if (m_statusFilter >= 0) {
        if (!leafIdx.data(CaseTreeModel::RoleExecuted).toBool()) return false;
        if (leafIdx.data(CaseTreeModel::RoleStatus).toInt() != m_statusFilter) return false;
    }
    if (!m_searchText.isEmpty()) {
        const QString cid = leafIdx.sibling(leafIdx.row(), CaseTreeModel::ColId).data().toString();
        const QString nm = leafIdx.sibling(leafIdx.row(), CaseTreeModel::ColName).data().toString();
        const QString rs = leafIdx.sibling(leafIdx.row(), CaseTreeModel::ColReasonEvidence).data().toString();
        if (!cid.contains(m_searchText, Qt::CaseInsensitive)
            && !nm.contains(m_searchText, Qt::CaseInsensitive)
            && !rs.contains(m_searchText, Qt::CaseInsensitive)) {
            return false;
        }
    }
    return true;
}

bool CaseFilterProxyModel::filterAcceptsRow(int sourceRow, const QModelIndex &sourceParent) const {
    const QModelIndex idx = sourceModel()->index(sourceRow, 0, sourceParent);
    if (!idx.isValid()) return false;

    if (idx.data(CaseTreeModel::RoleIsCategory).toBool()) {
        if (m_categoryFilter >= 0 && idx.data(CaseTreeModel::RoleCategoryId).toInt() != m_categoryFilter) {
            return false;
        }
        const int childCount = sourceModel()->rowCount(idx);
        for (int r = 0; r < childCount; ++r) {
            if (matchesLeaf(sourceModel()->index(r, 0, idx))) {
                return true;
            }
        }
        return false;
    }
    return matchesLeaf(idx);
}

} // namespace wv
