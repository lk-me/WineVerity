#include "engine/dynamic_replay_planner.h"

#include "probe/locator_chain.h"

#include <QFile>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRect>
#include <QRegularExpression>
#include <QSet>

namespace wv {

namespace {

QRect rectFromJson(const QJsonValue &v) {
    const QJsonArray a = v.toArray();
    if (a.size() != 4) return {};
    const QRect r(a.at(0).toInt(), a.at(1).toInt(), a.at(2).toInt(), a.at(3).toInt());
    return (r.width() >= 4 && r.height() >= 4) ? r : QRect();
}

QString pathKey(const QString &rawPath, const QString &name) {
    QString p = LocatorChain::sanitizeSyntheticPath(rawPath);
    if (p.isEmpty()) p = name.trimmed();
    return p.toLower();
}

bool isOffscreenRect(const QRect &r) {
    if (!r.isValid()) return false;
    return r.right() < 0 || r.bottom() < 0 || r.left() > 7680 || r.top() > 4320;
}

bool isLeftIconToolboxOcrHallucination(const QRect &r, const QString &targetClass) {
    if (!r.isValid()) return false;
    if (!targetClass.isEmpty() && targetClass.compare(QLatin1String("OcrTextControl"), Qt::CaseInsensitive) != 0) {
        return false;
    }
    // Narrow left-edge vertical icon strip (e.g. Photoshop tool palette at x<36, y>50, tiny box <=28x18)
    return r.left() < 36 && r.top() > 50 && r.width() <= 28 && r.height() <= 18;
}

} // namespace

QString DynamicReplayPlanStats::summaryZh() const {
    return QStringLiteral("用例库 %1 条：可回放 %2 条，本次选中 %3 条；质量门禁排除 %4 条（OCR 噪声 %5、状态栏/说明文字 %6、屏幕外隐藏控件 %7）；"
                          "点击步骤 %8 个中 %9 个带首轮记录坐标（本次补全 %10 个）")
        .arg(catalogTotal).arg(replayable).arg(selected).arg(excludedTotal())
        .arg(excludedOcrNoise).arg(excludedStatusText).arg(excludedOffscreen)
        .arg(clickStepsTotal).arg(stepsWithRecordedRect).arg(recordedRectsBackfilled);
}

QString DynamicReplayPlanStats::summaryEn() const {
    return QStringLiteral("Catalog %1: replayable %2, selected %3; quality gate excluded %4 (OCR noise %5, status text %6, off-screen %7); "
                          "%9/%8 click steps carry Phase-1 recorded geometry (%10 backfilled)")
        .arg(catalogTotal).arg(replayable).arg(selected).arg(excludedTotal())
        .arg(excludedOcrNoise).arg(excludedStatusText).arg(excludedOffscreen)
        .arg(clickStepsTotal).arg(stepsWithRecordedRect).arg(recordedRectsBackfilled);
}

bool DynamicReplayPlanner::loadCatalogFromReportDir(const QString &reportDir, QList<TestCaseSpec> *out, QString *errorOut) {
    if (errorOut) errorOut->clear();
    if (!out) return false;
    out->clear();
    QFile f(reportDir + QStringLiteral("/replay_bundle/authored_ui_cases.json"));
    if (!f.open(QIODevice::ReadOnly)) {
        if (errorOut) *errorOut = QStringLiteral("Cannot open %1: %2").arg(f.fileName(), f.errorString());
        return false;
    }
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
        if (errorOut) *errorOut = QStringLiteral("Invalid authored catalog JSON: %1").arg(pe.errorString());
        return false;
    }
    for (const QJsonValue &v : doc.object().value(QLatin1String("cases")).toArray()) {
        if (!v.isObject()) continue;
        TestCaseSpec tc;
        QList<ValidationError> errs;
        if (PlanCompiler::parseCaseJson(v.toObject(), &tc, &errs)) {
            out->append(tc);
        }
    }
    return true;
}

int DynamicReplayPlanner::backfillRecordedRects(QList<TestCaseSpec> &cases, const QString &discoveredTreeJsonPath) {
    QFile f(discoveredTreeJsonPath);
    if (!f.open(QIODevice::ReadOnly)) return 0;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
    if (!doc.isObject()) return 0;

    QHash<QString, QRect> byPath;
    QHash<QString, QList<QRect>> byName;
    auto addEntry = [&](const QJsonObject &o) {
        const QRect r = rectFromJson(o.value(QLatin1String("rect")));
        if (!r.isValid()) return;
        const QString name = o.value(QLatin1String("name")).toString().trimmed();
        const QString key = pathKey(o.value(QLatin1String("full_path")).toString(), name);
        if (!key.isEmpty() && !byPath.contains(key)) byPath.insert(key, r);
        if (!name.isEmpty()) {
            QList<QRect> &lst = byName[name.toLower()];
            if (!lst.contains(r)) lst.append(r);
        }
    };
    for (const QJsonValue &ev : doc.object().value(QLatin1String("elements")).toArray()) {
        const QJsonObject eo = ev.toObject();
        addEntry(eo);
        for (const QJsonValue &nv : eo.value(QLatin1String("navigation_chain")).toArray()) {
            addEntry(nv.toObject());
        }
    }

    int filled = 0;
    for (TestCaseSpec &tc : cases) {
        for (StepSpec &st : tc.steps) {
            if (st.action != QLatin1String("click")) continue;
            if (st.params.contains(QLatin1String("recorded_rect"))) continue;
            const QString name = st.params.value(QLatin1String("target_name")).toString().trimmed();
            const QString key = pathKey(st.params.value(QLatin1String("target_path")).toString(), name);
            QRect r = byPath.value(key);
            if (!r.isValid() && !name.isEmpty()) {
                const QList<QRect> cands = byName.value(name.toLower());
                if (cands.size() == 1) r = cands.first(); // only when unambiguous
            }
            if (r.isValid()) {
                st.params.insert(QStringLiteral("recorded_rect"), QJsonArray{r.x(), r.y(), r.width(), r.height()});
                ++filled;
            }
        }
    }
    return filled;
}

bool DynamicReplayPlanner::isNonActionableStatusText(const QString &label) {
    const QString t = label.trimmed();
    if (t.isEmpty()) return false;
    static const QRegularExpression kDigit(QStringLiteral("\\d"));
    if (!kDigit.match(t).hasMatch()) return false;
    // e.g. "452.2k/0 字节", "文档:12.5M/0 字节", "66.67%", "1280 x 800 像素", "300 ppi"
    static const QRegularExpression kStatus(
        QStringLiteral("(字节|bytes?\\b|\\d\\s*[kKmMgG]?\\s*/\\s*\\d|\\d\\s*%|\\d\\s*[xX×]\\s*\\d|\\d\\s*(px|ppi|dpi)\\b)"),
        QRegularExpression::CaseInsensitiveOption);
    return kStatus.match(t).hasMatch();
}

QList<TestCaseSpec> DynamicReplayPlanner::selectForReplay(const QList<TestCaseSpec> &catalog,
                                                          int maxCount,
                                                          DynamicReplayPlanStats *statsOut) {
    DynamicReplayPlanStats st;
    st.catalogTotal = catalog.size();
    QList<TestCaseSpec> replayable;
    replayable.reserve(catalog.size());
    for (const TestCaseSpec &tc : catalog) {
        bool noise = false, status = false, offscreen = false;
        for (const StepSpec &s : tc.steps) {
            if (s.action != QLatin1String("click")) continue;
            const QString name = s.params.value(QLatin1String("target_name")).toString();
            const QRect rec = rectFromJson(s.params.value(QLatin1String("recorded_rect")));
            const QString cls = s.params.value(QLatin1String("target_class")).toString();
            if (LocatorChain::isLikelyOcrNoiseLabel(name) || isLeftIconToolboxOcrHallucination(rec, cls)) noise = true;
            else if (isNonActionableStatusText(name)) status = true;
            else if (isOffscreenRect(rec)) offscreen = true;
        }
        if (noise) { ++st.excludedOcrNoise; continue; }
        if (status) { ++st.excludedStatusText; continue; }
        if (offscreen) { ++st.excludedOffscreen; continue; }
        replayable.append(tc);
    }
    st.replayable = replayable.size();

    const int budget = std::min(replayable.size(), std::max(1, maxCount));
    auto isCleanLabel = [](const TestCaseSpec &c) -> bool {
        if (c.steps.isEmpty()) return false;
        const QString tn = c.steps.last().action == QLatin1String("click")
            ? c.steps.last().params.value(QLatin1String("target_name")).toString().trimmed()
            : c.steps.first().params.value(QLatin1String("target_name")).toString().trimmed();
        return tn.size() >= 2;
    };
    QList<TestCaseSpec> chosen;
    chosen.reserve(budget);
    QSet<QString> picked;
    for (int pass = 0; pass < 3 && chosen.size() < budget; ++pass) {
        for (const TestCaseSpec &tc : replayable) {
            if (chosen.size() >= budget) break;
            if (picked.contains(tc.caseId)) continue;
            const bool clean = isCleanLabel(tc);
            const bool match = (pass == 0 && clean && tc.severity == Severity::P1)
                || (pass == 1 && clean && tc.severity != Severity::P1)
                || (pass == 2);
            if (match) {
                chosen.append(tc);
                picked.insert(tc.caseId);
            }
        }
    }
    st.selected = chosen.size();
    for (const TestCaseSpec &tc : chosen) {
        for (const StepSpec &s : tc.steps) {
            if (s.action != QLatin1String("click")) continue;
            ++st.clickStepsTotal;
            if (rectFromJson(s.params.value(QLatin1String("recorded_rect"))).isValid()) ++st.stepsWithRecordedRect;
        }
    }
    if (statsOut) {
        const int backfilled = statsOut->recordedRectsBackfilled;
        *statsOut = st;
        statsOut->recordedRectsBackfilled = backfilled;
    }
    return chosen;
}

} // namespace wv
