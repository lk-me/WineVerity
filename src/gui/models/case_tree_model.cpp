#include "models/case_tree_model.h"

#include "i18n/i18n.h"
#include "theme/apple_theme.h"

#include <QBrush>
#include <QColor>
#include <QFont>

#include <algorithm>

namespace wv {

namespace {

QColor severityColor(Severity s) {
    const bool dark = AppleTheme::instance().isDark();
    switch (s) {
    case Severity::P0: return dark ? QColor(255, 69, 58)  : QColor(215, 0, 21);
    case Severity::P1: return dark ? QColor(255, 159, 10) : QColor(201, 100, 0);
    case Severity::P2: return dark ? QColor(10, 132, 255) : QColor(0, 102, 214);
    case Severity::P3: return dark ? QColor(191, 90, 242) : QColor(137, 68, 171);
    }
    return dark ? QColor(174, 174, 178) : QColor(80, 80, 80);
}

QColor statusColor(bool executed, bool running, CaseStatus st) {
    const bool dark = AppleTheme::instance().isDark();
    if (running && !executed) return dark ? QColor(10, 132, 255) : QColor(0, 122, 255);
    if (!executed) return dark ? QColor(152, 152, 157) : QColor(110, 110, 115);
    switch (st) {
    case CaseStatus::Pass:                 return dark ? QColor(48, 209, 88)  : QColor(36, 138, 61);
    case CaseStatus::Fail:                 return dark ? QColor(255, 69, 58)  : QColor(215, 0, 21);
    case CaseStatus::DispatchedUnverified: return dark ? QColor(255, 214, 10) : QColor(178, 122, 0);
    case CaseStatus::Blocked:              return dark ? QColor(255, 159, 10) : QColor(201, 100, 0);
    case CaseStatus::NotSupported:         return dark ? QColor(100, 210, 255): QColor(0, 113, 164);
    case CaseStatus::EnvBlocked:           return dark ? QColor(191, 90, 242) : QColor(137, 68, 171);
    case CaseStatus::Skip:                 return dark ? QColor(142, 142, 147): QColor(99, 99, 102);
    case CaseStatus::NotApplicable:        return dark ? QColor(120, 120, 126): QColor(142, 142, 147);
    }
    return dark ? QColor(174, 174, 178) : QColor(80, 80, 80);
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
        m_buckets.append(CategoryBucket{c, {}, {}});
    }
    connect(&I18n::instance(), &I18n::languageChanged, this, &CaseTreeModel::refreshTranslations);
    connect(&AppleTheme::instance(), &AppleTheme::appearanceChanged, this, [this](AppleAppearance) {
        refreshTranslations();
    });
}

int CaseTreeModel::bucketIndexFor(CategoryId cat) const {
    for (int i = 0; i < m_buckets.size(); ++i) {
        if (m_buckets[i].id == cat) return i;
    }
    return 0;
}

void CaseTreeModel::rebuildIndex(CategoryBucket &bucket) {
    bucket.indexByCaseId.clear();
    bucket.indexByCaseId.reserve(bucket.items.size());
    for (int i = 0; i < bucket.items.size(); ++i) {
        bucket.indexByCaseId.insert(bucket.items[i].caseId, i);
    }
}

void CaseTreeModel::sortBucketBySeverity(CategoryBucket &bucket) {
    std::stable_sort(bucket.items.begin(), bucket.items.end(),
                     [](const CaseRowItem &a, const CaseRowItem &b) {
                         return static_cast<int>(a.severity) < static_cast<int>(b.severity);
                     });
    rebuildIndex(bucket);
}

void CaseTreeModel::clear() {
    beginResetModel();
    for (auto &b : m_buckets) {
        b.items.clear();
        b.indexByCaseId.clear();
    }
    endResetModel();
}

void CaseTreeModel::loadPlan(const TestPlan &plan) {
    beginResetModel();
    for (auto &b : m_buckets) {
        b.items.clear();
        b.indexByCaseId.clear();
    }
    for (const auto &c : plan.cases) {
        CaseRowItem row;
        row.caseId = c.caseId;
        row.name = c.name;
        row.category = c.category;
        row.severity = c.severity;
        row.required = c.required;
        row.source = c.source;
        row.executed = false;
        row.catalogOnly = false;
        auto &b = m_buckets[bucketIndexFor(c.category)];
        if (b.indexByCaseId.contains(row.caseId)) continue;
        b.indexByCaseId.insert(row.caseId, b.items.size());
        b.items.append(row);
    }
    for (auto &b : m_buckets) sortBucketBySeverity(b);
    endResetModel();
}

void CaseTreeModel::appendPlannedCases(const QList<TestCaseSpec> &plannedCases) {
    if (plannedCases.isEmpty()) return;
    QHash<int, QList<CaseRowItem>> toAppendByBucket;
    for (const auto &c : plannedCases) {
        const int bi = bucketIndexFor(c.category);
        auto &b = m_buckets[bi];
        if (b.indexByCaseId.contains(c.caseId)) continue;
        bool alreadyQueued = false;
        for (const auto &q : toAppendByBucket[bi]) {
            if (q.caseId == c.caseId) { alreadyQueued = true; break; }
        }
        if (alreadyQueued) continue;
        CaseRowItem row;
        row.caseId = c.caseId;
        row.name = c.name;
        row.category = c.category;
        row.severity = c.severity;
        row.required = c.required;
        row.source = c.source;
        row.executed = false;
        row.running = false;
        row.catalogOnly = false;
        toAppendByBucket[bi].append(row);
    }
    for (auto it = toAppendByBucket.begin(); it != toAppendByBucket.end(); ++it) {
        const int bi = it.key();
        const QList<CaseRowItem> &rows = it.value();
        if (rows.isEmpty()) continue;
        auto &bucket = m_buckets[bi];
        const QModelIndex catIdx = index(bi, 0);
        const int firstNew = bucket.items.size();
        const int lastNew = firstNew + rows.size() - 1;
        beginInsertRows(catIdx, firstNew, lastNew);
        for (const auto &row : rows) {
            bucket.indexByCaseId.insert(row.caseId, bucket.items.size());
            bucket.items.append(row);
        }
        endInsertRows();
        emit dataChanged(index(bi, 0), index(bi, ColCount - 1));
    }
}

void CaseTreeModel::clearRunningMarkers() {
    for (int bi = 0; bi < m_buckets.size(); ++bi) {
        auto &bucket = m_buckets[bi];
        bool bucketChanged = false;
        const QModelIndex catIdx = index(bi, 0);
        for (int r = 0; r < bucket.items.size(); ++r) {
            if (bucket.items[r].running) {
                bucket.items[r].running = false;
                emit dataChanged(index(r, 0, catIdx), index(r, ColCount - 1, catIdx));
                bucketChanged = true;
            }
        }
        if (bucketChanged) {
            emit dataChanged(index(bi, 0), index(bi, ColCount - 1));
        }
    }
}

QModelIndex CaseTreeModel::markCaseRunning(const TestCaseSpec &spec) {
    clearRunningMarkers();
    const int bi = bucketIndexFor(spec.category);
    auto &bucket = m_buckets[bi];
    const QModelIndex catIdx = index(bi, 0);

    auto existingIt = bucket.indexByCaseId.constFind(spec.caseId);
    if (existingIt != bucket.indexByCaseId.constEnd()) {
        const int r = existingIt.value();
        auto &it = bucket.items[r];
        if (!spec.name.isEmpty()) it.name = spec.name;
        it.running = true;
        it.executed = false;
        it.catalogOnly = false;
        emit dataChanged(index(r, 0, catIdx), index(r, ColCount - 1, catIdx));
        emit dataChanged(index(bi, 0), index(bi, ColCount - 1));
        return index(r, 0, catIdx);
    }

    const int newRow = bucket.items.size();
    beginInsertRows(catIdx, newRow, newRow);
    CaseRowItem row;
    row.caseId = spec.caseId;
    row.name = spec.name;
    row.category = spec.category;
    row.severity = spec.severity;
    row.required = spec.required;
    row.source = spec.source;
    row.executed = false;
    row.running = true;
    row.catalogOnly = false;
    bucket.indexByCaseId.insert(row.caseId, newRow);
    bucket.items.append(row);
    endInsertRows();
    emit dataChanged(index(bi, 0), index(bi, ColCount - 1));
    return index(newRow, 0, catIdx);
}

QModelIndex CaseTreeModel::indexForCaseId(const QString &caseId) const {
    if (caseId.isEmpty()) return {};
    for (int bi = 0; bi < m_buckets.size(); ++bi) {
        auto it = m_buckets[bi].indexByCaseId.constFind(caseId);
        if (it != m_buckets[bi].indexByCaseId.constEnd()) {
            return index(it.value(), 0, index(bi, 0));
        }
    }
    return {};
}

void CaseTreeModel::appendCatalogCases(const QList<TestCaseSpec> &catalogCases) {
    if (catalogCases.isEmpty()) return;
    beginResetModel();
    for (const auto &c : catalogCases) {
        auto &b = m_buckets[bucketIndexFor(c.category)];
        if (b.indexByCaseId.contains(c.caseId)) continue;
        CaseRowItem row;
        row.caseId = c.caseId;
        row.name = c.name;
        row.category = c.category;
        row.severity = c.severity;
        row.required = false;
        row.source = c.source;
        row.executed = false;
        row.catalogOnly = true;
        row.reasonCode = QStringLiteral("CATALOGED");
        row.detail = QStringLiteral("Post-login discovered UI case cataloged for replay");
        b.indexByCaseId.insert(row.caseId, b.items.size());
        b.items.append(row);
    }
    endResetModel();
}

void CaseTreeModel::applyResults(const QList<CaseResult> &results) {
    if (results.size() > 64) {
        beginResetModel();
        for (const auto &cr : results) {
            const int bi = bucketIndexFor(cr.category);
            auto &bucket = m_buckets[bi];
            auto itIdx = bucket.indexByCaseId.constFind(cr.caseId);
            if (itIdx != bucket.indexByCaseId.constEnd()) {
                auto &it = bucket.items[itIdx.value()];
                it.name = cr.name;
                it.severity = cr.severity;
                it.required = cr.required;
                it.source = cr.source;
                it.executed = true;
                it.running = false;
                it.catalogOnly = false;
                it.status = cr.status;
                it.reasonCode = cr.reasonCode;
                it.detail = cr.detail;
                it.durationMs = cr.durationMs;
                it.evidencePaths = cr.evidencePaths;
            } else {
                CaseRowItem row;
                row.caseId = cr.caseId;
                row.name = cr.name;
                row.category = cr.category;
                row.severity = cr.severity;
                row.required = cr.required;
                row.source = cr.source;
                row.executed = true;
                row.catalogOnly = false;
                row.status = cr.status;
                row.reasonCode = cr.reasonCode;
                row.detail = cr.detail;
                row.durationMs = cr.durationMs;
                row.evidencePaths = cr.evidencePaths;
                bucket.indexByCaseId.insert(row.caseId, bucket.items.size());
                bucket.items.append(row);
            }
        }
        endResetModel();
        return;
    }
    for (const auto &cr : results) {
        upsertCaseResult(cr);
    }
}

QModelIndex CaseTreeModel::upsertCaseResult(const CaseResult &cr) {
    const int bi = bucketIndexFor(cr.category);
    auto &bucket = m_buckets[bi];
    const QModelIndex catIdx = index(bi, 0);

    auto existingIt = bucket.indexByCaseId.constFind(cr.caseId);
    if (existingIt != bucket.indexByCaseId.constEnd()) {
        const int r = existingIt.value();
        auto &it = bucket.items[r];
        it.name = cr.name;
        it.severity = cr.severity;
        it.required = cr.required;
        it.source = cr.source;
        it.executed = true;
        it.running = false;
        it.catalogOnly = false;
        it.status = cr.status;
        it.reasonCode = cr.reasonCode;
        it.detail = cr.detail;
        it.durationMs = cr.durationMs;
        it.evidencePaths = cr.evidencePaths;
        emit dataChanged(index(r, 0, catIdx), index(r, ColCount - 1, catIdx));
        emit dataChanged(index(bi, 0), index(bi, ColCount - 1));
        return index(r, 0, catIdx);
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
    row.running = false;
    row.catalogOnly = false;
    row.status = cr.status;
    row.reasonCode = cr.reasonCode;
    row.detail = cr.detail;
    row.durationMs = cr.durationMs;
    row.evidencePaths = cr.evidencePaths;
    bucket.indexByCaseId.insert(row.caseId, newRow);
    bucket.items.append(row);
    endInsertRows();
    emit dataChanged(index(bi, 0), index(bi, ColCount - 1));
    return index(newRow, 0, catIdx);
}

int CaseTreeModel::totalCaseCount() const {
    int n = 0;
    for (const auto &b : m_buckets) n += b.items.size();
    return n;
}

int CaseTreeModel::catalogedOnlyCount() const {
    int n = 0;
    for (const auto &b : m_buckets) {
        for (const auto &it : b.items) {
            if (it.catalogOnly && !it.executed) ++n;
        }
    }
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
            return QBrush(AppleTheme::instance().isDark() ? QColor(52, 52, 58) : QColor(242, 242, 247));
        }
        if (role == Qt::ForegroundRole) {
            return QBrush(AppleTheme::instance().isDark() ? QColor(245, 245, 247) : QColor(29, 29, 31));
        }
        if (role == Qt::DisplayRole) {
            if (idx.column() == ColId) {
                return QStringLiteral("%1 (%2)").arg(i18n.categoryName(b.id)).arg(b.items.size());
            }
            if (idx.column() == ColStatus && !b.items.isEmpty()) {
                int pass = 0, fail = 0, blocked = 0;
                bool anyRunning = false;
                for (const auto &it : b.items) {
                    if (it.running && !it.executed) anyRunning = true;
                    if (!it.executed) continue;
                    if (it.status == CaseStatus::Pass) ++pass;
                    else if (it.status == CaseStatus::Fail) ++fail;
                    else if (it.status == CaseStatus::Blocked) ++blocked;
                }
                const QString runTag = anyRunning ? i18n.bi("  ▶ 执行中", "  ▶ Running") : QString();
                return QStringLiteral("PASS:%1  FAIL:%2  BLK:%3%4").arg(pass).arg(fail).arg(blocked).arg(runTag);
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
    if (role == RoleRunning) return item.running;
    if (role == RoleStatus) return static_cast<int>(item.status);
    if (role == RoleCaseId) return item.caseId;

    if (role == Qt::BackgroundRole && item.running && !item.executed) {
        return QBrush(AppleTheme::instance().isDark() ? QColor(10, 132, 255, 42) : QColor(0, 122, 255, 24));
    }
    if (role == Qt::ForegroundRole) {
        if (idx.column() == ColSeverity) return QBrush(severityColor(item.severity));
        if (idx.column() == ColStatus) return QBrush(statusColor(item.executed, item.running, item.status));
    }
    if (role == Qt::FontRole && (idx.column() == ColSeverity || idx.column() == ColStatus || (item.running && !item.executed))) {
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
        case ColStatus:   return item.executed
                                 ? i18n.statusName(item.status)
                                 : (item.running
                                        ? i18n.bi("执行中...", "Running...")
                                        : (item.catalogOnly
                                               ? i18n.bi("已编录(待回放)", "Cataloged")
                                               : i18n.bi("待执行", "Pending")));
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
