#include "engine/deep_ui_crawler.h"

#include "ai/privacy_guard.h"
#include "engine/gui_lifecycle.h"
#include "engine/state_keeper.h"
#include "parity/image_diff.h"
#include "probe/locator_chain.h"
#include "util/qt_compat.h"

#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QQueue>
#include <QSet>
#include <QThread>

#include <algorithm>

namespace wv {

namespace {

bool isExpandableRoleName(const QString &role) {
    return role == QLatin1String("tab_item")
        || role == QLatin1String("tab_bar")
        || role == QLatin1String("menu")
        || role == QLatin1String("dropdown_button")
        || role == QLatin1String("split_button")
        || role == QLatin1String("combo_box");
}

bool isRibbonOrMenuTab(const QString &role) {
    return role == QLatin1String("tab_item") || role == QLatin1String("menu");
}

bool isBackstageTabName(const QString &name) {
    const QString t = name.trimmed();
    return t.compare(QStringLiteral("文件"), Qt::CaseInsensitive) == 0
        || t.compare(QStringLiteral("File"), Qt::CaseInsensitive) == 0;
}

// Menu items that hide the app's menu bar / title bar or toggle fullscreen / distraction-free /
// external-donation flows. Blindly toggling them during crawl or automated regression hides the
// window chrome needed by every subsequent test case!
bool isChromeMutatingOrExternalMenuItem(const QString &name) {
    const QString low = name.trimmed().toLower();
    if (low.isEmpty()) return false;
    static const QStringList kBlocked = {
        QStringLiteral("full screen"), QStringLiteral("fullscreen"),
        QStringLiteral("post-it"), QStringLiteral("distraction"),
        QStringLiteral("free mode"), QStringLiteral("zen mode"),
        QStringLiteral("presentation mode"), QStringLiteral("kiosk"),
        QStringLiteral("hide menu"), QStringLiteral("hide toolbar"),
        QStringLiteral("minimal interface"), QStringLiteral("always on top"),
        QStringLiteral("donate"),
        QStringLiteral("全屏"), QStringLiteral("隐藏菜单"),
        QStringLiteral("隐藏工具栏"), QStringLiteral("隐藏功能区"),
        QStringLiteral("专注模式"), QStringLiteral("精简界面"),
        QStringLiteral("无干扰"), QStringLiteral("极简模式"),
        QStringLiteral("总在最前"), QStringLiteral("捐赠"),
    };
    for (const QString &kw : kBlocked) {
        if (low.contains(kw)) return true;
    }
    // Single-word OCR split of "Toggle Full Screen Mode" / "Always on Top" in View menu
    if (low == QLatin1String("toggle") || low == QLatin1String("always")) {
        return true;
    }
    return false;
}

QString normalizeSig(const QString &winTitle, const QString &parentPath, const QString &role, const QString &name) {
    return QStringLiteral("%1|%2|%3|%4")
        .arg(winTitle.trimmed().toLower(),
             parentPath.trimmed().toLower(),
             role.trimmed().toLower(),
             name.trimmed().toLower());
}

QString moduleNameForElement(const DiscoveredUiElement &el) {
    if (el.role == QLatin1String("tab_item") || el.role == QLatin1String("menu")) {
        return el.name.trimmed().isEmpty() ? QStringLiteral("顶层菜单") : el.name.trimmed();
    }
    if (!el.parentPath.trimmed().isEmpty()) {
        const QStringList segs = el.parentPath.split(QStringLiteral(">"), wv::kSkipEmptyParts);
        for (const QString &seg : segs) {
            const QString t = seg.trimmed();
            if (!t.isEmpty() && t != QStringLiteral("顶部选项卡") && t != QStringLiteral("功能区")) {
                return t;
            }
        }
        if (!segs.isEmpty()) {
            return segs.first().trimmed();
        }
    }
    return QStringLiteral("主界面控件");
}

CategoryId categoryForElement(const DiscoveredUiElement &el) {
    const QString low = (el.fullPath + QLatin1Char(' ') + el.name).toLower();
    if (low.contains(QStringLiteral("视图")) || low.contains(QStringLiteral("缩放"))
        || low.contains(QLatin1String("view")) || low.contains(QLatin1String("zoom"))
        || low.contains(QStringLiteral("主题")) || low.contains(QStringLiteral("样式"))
        || low.contains(QStringLiteral("颜色")) || low.contains(QStringLiteral("图表"))
        || low.contains(QStringLiteral("布局")) || low.contains(QStringLiteral("打印"))) {
        return CategoryId::Render;
    }
    if (low.contains(QStringLiteral("网络")) || low.contains(QStringLiteral("云"))
        || low.contains(QStringLiteral("同步")) || low.contains(QStringLiteral("更新"))
        || low.contains(QStringLiteral("链接")) || low.contains(QLatin1String("network"))
        || low.contains(QLatin1String("http")) || low.contains(QLatin1String("share"))) {
        return CategoryId::Network;
    }
    return CategoryId::Interaction;
}

QString stableHash8(const QString &key) {
    return QString::fromLatin1(QCryptographicHash::hash(key.toUtf8(), QCryptographicHash::Sha256).toHex().left(8)).toUpper();
}

QString allocCaseId(const QString &prefix, const QString &seed, QSet<QString> &usedIds) {
    const QString base = QStringLiteral("TC-UI-%1-%2").arg(prefix, stableHash8(seed));
    if (!usedIds.contains(base)) {
        usedIds.insert(base);
        return base;
    }
    for (int i = 2; i < 10000; ++i) {
        const QString cand = QStringLiteral("%1-%2").arg(base).arg(i);
        if (!usedIds.contains(cand)) {
            usedIds.insert(cand);
            return cand;
        }
    }
    return base;
}

QStringList parseShortcutTokens(const QString &hint) {
    QStringList out;
    if (hint.trimmed().isEmpty()) return out;
    static const QSet<QString> kAllowed = {
        QStringLiteral("Alt"), QStringLiteral("Ctrl"), QStringLiteral("Shift"), QStringLiteral("Super"),
        QStringLiteral("Escape"), QStringLiteral("Return"), QStringLiteral("Tab"), QStringLiteral("Space"),
        QStringLiteral("F1"), QStringLiteral("F2"), QStringLiteral("F3"), QStringLiteral("F4"),
        QStringLiteral("F5"), QStringLiteral("F6"), QStringLiteral("F7"), QStringLiteral("F8"),
        QStringLiteral("F9"), QStringLiteral("F10"), QStringLiteral("F11"), QStringLiteral("F12"),
    };
    for (QString tok : hint.split(QLatin1Char('+'), wv::kSkipEmptyParts)) {
        tok = tok.trimmed();
        if (tok.compare(QLatin1String("Ctrl"), Qt::CaseInsensitive) == 0) { out.append(QStringLiteral("Ctrl")); continue; }
        if (tok.compare(QLatin1String("Alt"), Qt::CaseInsensitive) == 0) { out.append(QStringLiteral("Alt")); continue; }
        if (tok.compare(QLatin1String("Shift"), Qt::CaseInsensitive) == 0) { out.append(QStringLiteral("Shift")); continue; }
        if (tok.size() == 1 && tok[0].isLetterOrNumber()) { out.append(tok.toUpper()); continue; }
        for (const QString &k : kAllowed) {
            if (tok.compare(k, Qt::CaseInsensitive) == 0) {
                out.append(k);
                break;
            }
        }
    }
    return out;
}

StepSpec makeHotkeyStep(const QString &id, const QStringList &keys);

StepSpec makeClickStep(const QString &id, const UiNavStep &nav, bool requireObservableEffect = false) {
    if (nav.role == QLatin1String("hotkey_trigger") && !nav.name.trimmed().isEmpty()) {
        const QStringList keys = parseShortcutTokens(nav.name);
        if (!keys.isEmpty()) {
            return makeHotkeyStep(id, keys);
        }
    }
    StepSpec s;
    s.id = id;
    s.action = QStringLiteral("click");
    QJsonObject p{
        {"id", id},
        {"action", s.action},
        {"button", 1},
        {"target_name", nav.name},
        {"timeout_ms", 4000},
    };
    if (!nav.role.trimmed().isEmpty()) p.insert(QStringLiteral("target_role"), nav.role);
    if (!nav.className.trimmed().isEmpty()) p.insert(QStringLiteral("target_class"), nav.className);
    {
        // Persist only real on-screen labels in target_path (strip synthetic "顶部选项卡"/"弹出菜单" containers)
        const QString cleanPath = LocatorChain::sanitizeSyntheticPath(nav.fullPath);
        if (cleanPath.contains(QLatin1Char('>'))
            || (!cleanPath.isEmpty() && cleanPath.compare(nav.name.trimmed(), Qt::CaseInsensitive) != 0)) {
            p.insert(QStringLiteral("target_path"), cleanPath);
        }
    }
    if (requireObservableEffect) p.insert(QStringLiteral("require_observable_effect"), true);
    if (nav.lastRect.isValid() && nav.lastRect.width() >= 4 && nav.lastRect.height() >= 4) {
        // Phase-1 observed screen geometry; Phase-2 replay verifies it via OCR before clicking
        p.insert(QStringLiteral("recorded_rect"),
                 QJsonArray{nav.lastRect.x(), nav.lastRect.y(), nav.lastRect.width(), nav.lastRect.height()});
    }
    s.params = p;
    return s;
}

StepSpec makeHotkeyStep(const QString &id, const QStringList &keys) {
    QJsonArray kArr;
    for (const QString &k : keys) kArr.append(k);
    StepSpec s;
    s.id = id;
    s.action = QStringLiteral("hotkey");
    s.params = QJsonObject{
        {"id", id},
        {"action", s.action},
        {"target_window", QStringLiteral("main")},
        {"keys", kArr},
        {"timeout_ms", 3000},
    };
    return s;
}

StepSpec makeAssertNotBlankStep(const QString &id) {
    StepSpec s;
    s.id = id;
    s.action = QStringLiteral("assert_frame_not_blank");
    s.params = QJsonObject{
        {"id", id},
        {"action", s.action},
        {"timeout_ms", 3000},
    };
    return s;
}

StepSpec makeAssertAliveStep(const QString &id) {
    StepSpec s;
    s.id = id;
    s.action = QStringLiteral("assert_business_process_alive");
    s.params = QJsonObject{
        {"id", id},
        {"action", s.action},
        {"timeout_ms", 3000},
    };
    return s;
}

StepSpec makeAssertResponsiveStep(const QString &id) {
    StepSpec s;
    s.id = id;
    s.action = QStringLiteral("assert_window_responsive");
    s.params = QJsonObject{
        {"id", id},
        {"action", s.action},
        {"target_window", QStringLiteral("main")},
        {"timeout_ms", 5000},
    };
    return s;
}

StepSpec makeCaptureStep(const QString &id, const QString &tag) {
    StepSpec s;
    s.id = id;
    s.action = QStringLiteral("capture_frame");
    s.params = QJsonObject{
        {"id", id},
        {"action", s.action},
        {"tag", tag},
        {"timeout_ms", 4000},
    };
    return s;
}

StepSpec makeTypeTextStep(const QString &id, const QString &text) {
    StepSpec s;
    s.id = id;
    s.action = QStringLiteral("type_text");
    s.params = QJsonObject{
        {"id", id},
        {"action", s.action},
        {"text", text},
        {"timeout_ms", 3000},
    };
    return s;
}

StepSpec makeResizeStep(const QString &id, int width, int height) {
    StepSpec s;
    s.id = id;
    s.action = QStringLiteral("resize_window");
    s.params = QJsonObject{
        {"id", id},
        {"action", s.action},
        {"width", width},
        {"height", height},
        {"timeout_ms", 4000},
    };
    return s;
}

QList<UiNavStep> ensureNavChain(const DiscoveredUiElement &el) {
    if (!el.navigationChain.isEmpty()) return el.navigationChain;
    UiNavStep leaf;
    leaf.name = el.name;
    leaf.role = el.role;
    leaf.className = el.className;
    leaf.fullPath = el.fullPath;
    leaf.lastRect = el.rect;
    return {leaf};
}

bool locateNodeInSnapshot(const ControlTreeSnapshot &snap, const UiNavStep &nav, ControlNode *out) {
    for (const auto &w : snap.windows) {
        for (const auto &c : w.controls) {
            if (!c.isSafeInteractive()) continue;
            if (!nav.fullPath.isEmpty() && c.fullUiPath().compare(nav.fullPath, Qt::CaseInsensitive) == 0) {
                if (out) *out = c;
                return true;
            }
        }
    }
    for (const auto &w : snap.windows) {
        for (const auto &c : w.controls) {
            if (!c.isSafeInteractive()) continue;
            if (c.name.trimmed().compare(nav.name.trimmed(), Qt::CaseInsensitive) == 0
                && (nav.role.isEmpty() || c.role.compare(nav.role, Qt::CaseInsensitive) == 0)) {
                if (out) *out = c;
                return true;
            }
        }
    }
    // 3rd fallback for OCR nodes whose inferred role band can shift slightly between frames
    const ControlNode *uniqueByName = nullptr;
    int nameHits = 0;
    for (const auto &w : snap.windows) {
        for (const auto &c : w.controls) {
            if (!c.isSafeInteractive()) continue;
            if (c.name.trimmed().compare(nav.name.trimmed(), Qt::CaseInsensitive) == 0) {
                uniqueByName = &c;
                ++nameHits;
            }
        }
    }
    if (nameHits == 1 && uniqueByName) {
        if (out) *out = *uniqueByName;
        return true;
    }
    return false;
}

bool appendValidatedCase(const TestCaseSpec &spec,
                         const ActionRegistry &registry,
                         QList<TestCaseSpec> &out,
                         QMap<QString, int> *byModuleOut,
                         const QString &modName,
                         int maxCases) {
    if (out.size() >= maxCases) return false;
    TestCaseSpec validated;
    QList<ValidationError> errs;
    if (!PlanCompiler::parseCaseJson(spec.toJson(), &validated, &errs, &registry)) {
        return false;
    }
    out.append(validated);
    if (byModuleOut) (*byModuleOut)[modName] += 1;
    return true;
}

} // namespace

QJsonObject UiNavStep::toJson() const {
    return QJsonObject{
        {"name", name},
        {"role", role},
        {"class_name", className},
        {"full_path", fullPath},
        {"rect", QJsonArray{lastRect.x(), lastRect.y(), lastRect.width(), lastRect.height()}},
    };
}

QJsonObject DiscoveredUiElement::toJson() const {
    QJsonArray chain;
    for (const auto &s : navigationChain) chain.append(s.toJson());
    return QJsonObject{
        {"signature", signature},
        {"window_title", windowTitle},
        {"name", name},
        {"role", role},
        {"class_name", className},
        {"source_layer", sourceLayer},
        {"parent_path", parentPath},
        {"full_path", fullPath},
        {"shortcut_hint", shortcutHint},
        {"rect", QJsonArray{rect.x(), rect.y(), rect.width(), rect.height()}},
        {"depth", depth},
        {"expandable", expandable},
        {"expanded_during_crawl", expandedDuringCrawl},
        {"navigation_chain", chain},
    };
}

QJsonObject DeepCrawlResult::toTreeJson() const {
    QJsonArray els;
    for (const auto &e : elements) els.append(e.toJson());
    QJsonObject byMod;
    for (auto it = authoredByModule.constBegin(); it != authoredByModule.constEnd(); ++it) {
        byMod.insert(it.key(), it.value());
    }
    return QJsonObject{
        {"schema_version", QStringLiteral("0.2")},
        {"ok", ok},
        {"stopped_early", stoppedEarly},
        {"stopped_reason", stoppedReason},
        {"depth_reached", depthReached},
        {"total_controls_discovered", totalControlsDiscovered},
        {"subitems_discovered", subitemsDiscovered},
        {"tabs_expanded", tabsExpanded},
        {"dropdowns_expanded", dropdownsExpanded},
        {"authored_cases_count", authoredCases.size()},
        {"executed_cases_count", executedCases.size()},
        {"authored_by_module", byMod},
        {"elements", els},
    };
}

QList<TestCaseSpec> DeepUiCrawler::authorCasesFromElements(const QList<DiscoveredUiElement> &elements,
                                                           const QString &targetPlatform,
                                                           const ActionRegistry &registry,
                                                           const QSet<QString> &reservedIds,
                                                           int maxCases,
                                                           bool includeMultiDimensionVariants,
                                                           QMap<QString, int> *byModuleOut,
                                                           bool includeResizeVariants) {
    if (byModuleOut) byModuleOut->clear();
    QList<TestCaseSpec> out;
    if (elements.isEmpty() || maxCases <= 0) return out;

    QSet<QString> usedIds = reservedIds;
    const int cap = std::max(1, maxCases);
    out.reserve(std::min(cap, elements.size() * 6));

    auto makeBaseCase = [&](const QString &caseId,
                            const QString &name,
                            CategoryId cat,
                            Severity sev,
                            const QStringList &reqCaps,
                            const QList<StepSpec> &steps) {
        TestCaseSpec tc;
        tc.caseId = caseId;
        tc.name = name;
        tc.category = cat;
        tc.severity = sev;
        tc.required = false;
        tc.intensity = Intensity::Low; // Strictly LOW-replayable (Section 9.1)
        tc.source = CaseSource::AiRuntimeExpanded;
        tc.parentEventId = 0;
        tc.dependsOn = QStringList{QStringLiteral("BASE-02")};
        tc.platforms = QStringList{targetPlatform.isEmpty() ? QStringLiteral("WINE") : targetPlatform};
        tc.requiresCaps = reqCaps;
        tc.preconditions = QStringList{QStringLiteral("APP_BUSINESS_READY")};
        tc.steps = steps;
        return tc;
    };

    // Group elements by parent path so we can also synthesize sibling/workflow combinations
    QMap<QString, QList<int>> siblingGroups;
    for (int i = 0; i < elements.size(); ++i) {
        const QString grpKey = elements[i].parentPath.trimmed().isEmpty()
                                   ? QStringLiteral("<ROOT>")
                                   : elements[i].parentPath.trimmed();
        siblingGroups[grpKey].append(i);
    }

    // For persistent Ribbon/tabbed UIs (tabs that reveal in-window buttons rather than transient #32768 popups),
    // clicking an ALREADY-ACTIVE top-level tab produces diff=0.0000. Prepend a different non-Backstage sibling tab
    // ON THE SAME HORIZONTAL TAB ROW (never mixing document title-bar tabs 30px above the Ribbon!) so every
    // top-level Ribbon tab test genuinely switches into that tab and yields an observable Ribbon redraw!
    QList<UiNavStep> allTopTabs;
    int inWindowRibbonChildren = 0;
    int popupMenuChildren = 0;
    for (const DiscoveredUiElement &e : elements) {
        if (e.role == QLatin1String("tab_item") && e.depth == 1 && !isBackstageTabName(e.name)) {
            const QList<UiNavStep> ch = ensureNavChain(e);
            if (ch.size() == 1) allTopTabs.append(ch.first());
        } else if (e.depth >= 2) {
            if (e.role == QLatin1String("menu_item") || e.parentPath.contains(QStringLiteral("弹出菜单"))) {
                ++popupMenuChildren;
            } else {
                ++inWindowRibbonChildren;
            }
        }
    }
    // Cluster top tabs by Y coordinate (|y1 - y2| <= 14px) and pick the dominant horizontal Ribbon tab row
    QList<UiNavStep> topRibbonTabs;
    for (const UiNavStep &cand : allTopTabs) {
        QList<UiNavStep> cluster;
        for (const UiNavStep &other : allTopTabs) {
            if (!cand.lastRect.isValid() || !other.lastRect.isValid()
                || std::abs(cand.lastRect.center().y() - other.lastRect.center().y()) <= 14) {
                cluster.append(other);
            }
        }
        if (cluster.size() > topRibbonTabs.size()) {
            topRibbonTabs = cluster;
        }
    }
    const bool isPersistentRibbonUi = (topRibbonTabs.size() >= 3
                                       && inWindowRibbonChildren >= 3
                                       && inWindowRibbonChildren > popupMenuChildren * 2);
    auto isCleanSwitchTabName = [](const QString &nm) -> bool {
        const QString t = nm.trimmed();
        if (t.size() < 2) return false;
        // Prefer standard named tabs (any CJK char or standard English tab words) over OCR icon garble like "DAP"
        for (const QChar &ch : t) {
            if (ch.unicode() >= 0x4E00 && ch.unicode() <= 0x9FFF) return true;
        }
        return t.compare(QLatin1String("Home"), Qt::CaseInsensitive) == 0
            || t.compare(QLatin1String("Insert"), Qt::CaseInsensitive) == 0
            || t.compare(QLatin1String("View"), Qt::CaseInsensitive) == 0
            || t.compare(QLatin1String("Review"), Qt::CaseInsensitive) == 0
            || t.compare(QLatin1String("Layout"), Qt::CaseInsensitive) == 0
            || t.compare(QLatin1String("Data"), Qt::CaseInsensitive) == 0;
    };
    auto ensureNavChainForCase = [&](const DiscoveredUiElement &el) -> QList<UiNavStep> {
        QList<UiNavStep> ch = ensureNavChain(el);
        if (isPersistentRibbonUi && ch.size() == 1 && el.role == QLatin1String("tab_item")
            && !isBackstageTabName(el.name)) {
            const int elCy = el.rect.isValid() ? el.rect.center().y() : -1;
            const UiNavStep *bestSib = nullptr;
            for (const UiNavStep &sib : topRibbonTabs) {
                if (sib.name.trimmed().compare(el.name.trimmed(), Qt::CaseInsensitive) == 0) continue;
                if (elCy >= 0 && sib.lastRect.isValid() && std::abs(sib.lastRect.center().y() - elCy) > 14) continue;
                if (!bestSib || (isCleanSwitchTabName(sib.name) && !isCleanSwitchTabName(bestSib->name))) {
                    bestSib = &sib;
                    if (isCleanSwitchTabName(sib.name)) break;
                }
            }
            if (bestSib) {
                ch.prepend(*bestSib);
            }
        }
        return ch;
    };

    // Pass 1: Direct functional invocation for EVERY discovered visible button, tab, menu, and nested sub-item
    for (const DiscoveredUiElement &el : elements) {
        if (out.size() >= cap) break;
        const QString mod = moduleNameForElement(el);
        const CategoryId cat = categoryForElement(el);
        const QString dispPath = el.fullPath.isEmpty() ? el.name : el.fullPath;
        const QList<UiNavStep> chain = ensureNavChainForCase(el);

        QList<StepSpec> steps;
        int sid = 1;
        for (int ni = 0; ni < chain.size(); ++ni) {
            steps.append(makeClickStep(QStringLiteral("s%1").arg(sid++), chain[ni], ni + 1 == chain.size()));
        }
        steps.append(makeAssertNotBlankStep(QStringLiteral("s%1").arg(sid++)));
        steps.append(makeHotkeyStep(QStringLiteral("s%1").arg(sid++), {QStringLiteral("Escape")}));

        const QString cid = allocCaseId(QStringLiteral("INV"), QStringLiteral("invoke|%1|%2").arg(dispPath, el.role), usedIds);
        const Severity sev = (el.depth >= 2 || el.expandable) ? Severity::P1 : Severity::P2;
        const TestCaseSpec tc = makeBaseCase(
            cid,
            QStringLiteral("[%1] 控件直达交互验证：%2 (%3)").arg(mod, dispPath, el.role),
            cat,
            sev,
            {QStringLiteral("pointer"), QStringLiteral("display_capture"), QStringLiteral("keyboard"), QStringLiteral("window_match")},
            steps);
        (void)appendValidatedCase(tc, registry, out, byModuleOut, mod, cap);
    }

    if (!includeMultiDimensionVariants || out.size() >= cap) {
        return out;
    }

    // Pass 2: Expand/Dismiss & Visual Rendering roundtrip for expandable controls, tabs, dropdowns, sub-items
    for (const DiscoveredUiElement &el : elements) {
        if (out.size() >= cap) break;
        const QString mod = moduleNameForElement(el);
        const QString dispPath = el.fullPath.isEmpty() ? el.name : el.fullPath;
        const QList<UiNavStep> chain = ensureNavChainForCase(el);

        // 2a. Expand/dismiss or focus/restore roundtrip
        {
            QList<StepSpec> steps;
            int sid = 1;
            for (int ni = 0; ni < chain.size(); ++ni) {
                steps.append(makeClickStep(QStringLiteral("s%1").arg(sid++), chain[ni], ni + 1 == chain.size()));
            }
            steps.append(makeCaptureStep(QStringLiteral("s%1").arg(sid++),
                                         QStringLiteral("ui_rt_%1").arg(stableHash8(dispPath).toLower())));
            steps.append(makeHotkeyStep(QStringLiteral("s%1").arg(sid++), {QStringLiteral("Escape")}));
            steps.append(makeHotkeyStep(QStringLiteral("s%1").arg(sid++), {QStringLiteral("Escape")}));
            steps.append(makeAssertNotBlankStep(QStringLiteral("s%1").arg(sid++)));
            steps.append(makeAssertResponsiveStep(QStringLiteral("s%1").arg(sid++)));

            const QString cid = allocCaseId(QStringLiteral("RND"), QStringLiteral("roundtrip|%1|%2").arg(dispPath, el.role), usedIds);
            const QString label = el.expandable
                ? QStringLiteral("[%1] 展开与 Esc 收起渲染闭环：%2").arg(mod, dispPath)
                : QStringLiteral("[%1] 触发后界面重绘与响应闭环：%2").arg(mod, dispPath);
            const TestCaseSpec tc = makeBaseCase(
                cid, label, CategoryId::Render, Severity::P2,
                {QStringLiteral("pointer"), QStringLiteral("display_capture"), QStringLiteral("keyboard"), QStringLiteral("window_match")},
                steps);
            (void)appendValidatedCase(tc, registry, out, byModuleOut, mod, cap);
        }

        if (out.size() >= cap) break;

        // 2b. Undo/Redo state preservation variant (especially valuable for edit/insert/table/column/format sub-items)
        {
            QList<StepSpec> steps;
            int sid = 1;
            for (const auto &nav : chain) {
                steps.append(makeClickStep(QStringLiteral("s%1").arg(sid++), nav));
            }
            steps.append(makeHotkeyStep(QStringLiteral("s%1").arg(sid++), {QStringLiteral("Escape")}));
            steps.append(makeHotkeyStep(QStringLiteral("s%1").arg(sid++), {QStringLiteral("Ctrl"), QStringLiteral("Z")}));
            steps.append(makeHotkeyStep(QStringLiteral("s%1").arg(sid++), {QStringLiteral("Ctrl"), QStringLiteral("Y")}));
            steps.append(makeAssertNotBlankStep(QStringLiteral("s%1").arg(sid++)));
            steps.append(makeAssertAliveStep(QStringLiteral("s%1").arg(sid++)));

            const QString cid = allocCaseId(QStringLiteral("UND"), QStringLiteral("undo|%1|%2").arg(dispPath, el.role), usedIds);
            const TestCaseSpec tc = makeBaseCase(
                cid,
                QStringLiteral("[%1] 执行后撤销/重做状态恢复：%2").arg(mod, dispPath),
                CategoryId::Interaction,
                Severity::P2,
                {QStringLiteral("pointer"), QStringLiteral("keyboard"), QStringLiteral("window_match"), QStringLiteral("display_capture"), QStringLiteral("process_monitor")},
                steps);
            (void)appendValidatedCase(tc, registry, out, byModuleOut, mod, cap);
        }
    }

    if (out.size() >= cap) return out;

    // Pass 3: Keyboard navigation / shortcut & repeated-trigger stability for every discovered element
    for (const DiscoveredUiElement &el : elements) {
        if (out.size() >= cap) break;
        const QString mod = moduleNameForElement(el);
        const QString dispPath = el.fullPath.isEmpty() ? el.name : el.fullPath;
        const QList<UiNavStep> chain = ensureNavChainForCase(el);

        // 3a. Repeated double-invoke stability & zero-ANR boundary
        {
            QList<StepSpec> steps;
            int sid = 1;
            for (int rep = 0; rep < 2; ++rep) {
                for (const auto &nav : chain) {
                    steps.append(makeClickStep(QStringLiteral("s%1").arg(sid++), nav));
                }
                steps.append(makeHotkeyStep(QStringLiteral("s%1").arg(sid++), {QStringLiteral("Escape")}));
            }
            steps.append(makeAssertNotBlankStep(QStringLiteral("s%1").arg(sid++)));
            steps.append(makeAssertAliveStep(QStringLiteral("s%1").arg(sid++)));

            const QString cid = allocCaseId(QStringLiteral("REP"), QStringLiteral("repeat|%1|%2").arg(dispPath, el.role), usedIds);
            const TestCaseSpec tc = makeBaseCase(
                cid,
                QStringLiteral("[%1] 连续重复触发无异常与存活校验：%2").arg(mod, dispPath),
                CategoryId::Lifecycle,
                Severity::P2,
                {QStringLiteral("pointer"), QStringLiteral("keyboard"), QStringLiteral("window_match"), QStringLiteral("display_capture"), QStringLiteral("process_monitor")},
                steps);
            (void)appendValidatedCase(tc, registry, out, byModuleOut, mod, cap);
        }

        if (out.size() >= cap) break;

        // 3b. Keyboard focus / shortcut activation variant
        {
            const QStringList scKeys = parseShortcutTokens(el.shortcutHint);
            QList<StepSpec> steps;
            int sid = 1;
            if (!scKeys.isEmpty()) {
                steps.append(makeHotkeyStep(QStringLiteral("s%1").arg(sid++), scKeys));
            } else {
                for (const auto &nav : chain) {
                    steps.append(makeClickStep(QStringLiteral("s%1").arg(sid++), nav));
                }
                steps.append(makeHotkeyStep(QStringLiteral("s%1").arg(sid++), {QStringLiteral("Tab")}));
                steps.append(makeHotkeyStep(QStringLiteral("s%1").arg(sid++), {QStringLiteral("Shift"), QStringLiteral("Tab")}));
            }
            steps.append(makeHotkeyStep(QStringLiteral("s%1").arg(sid++), {QStringLiteral("Escape")}));
            steps.append(makeAssertNotBlankStep(QStringLiteral("s%1").arg(sid++)));

            const QString cid = allocCaseId(QStringLiteral("KEY"), QStringLiteral("keynav|%1|%2").arg(dispPath, el.role), usedIds);
            const QString title = !scKeys.isEmpty()
                ? QStringLiteral("[%1] 快捷键直达与恢复校验：%2 (%3)").arg(mod, dispPath, el.shortcutHint)
                : QStringLiteral("[%1] 键盘焦点切换与回退校验：%2").arg(mod, dispPath);
            QStringList caps{QStringLiteral("keyboard"), QStringLiteral("window_match"), QStringLiteral("display_capture")};
            if (scKeys.isEmpty()) caps.prepend(QStringLiteral("pointer"));
            const TestCaseSpec tc = makeBaseCase(cid, title, CategoryId::Interaction, Severity::P3, caps, steps);
            (void)appendValidatedCase(tc, registry, out, byModuleOut, mod, cap);
        }
    }

    if (out.size() >= cap) return out;

    // Pass 4: Data-input + control interaction roundtrip (type sample text -> invoke control -> Escape -> Undo)
    for (const DiscoveredUiElement &el : elements) {
        if (out.size() >= cap) break;
        const QString mod = moduleNameForElement(el);
        const QString dispPath = el.fullPath.isEmpty() ? el.name : el.fullPath;
        const QList<UiNavStep> chain = ensureNavChainForCase(el);

        QList<StepSpec> steps;
        int sid = 1;
        steps.append(makeTypeTextStep(QStringLiteral("s%1").arg(sid++), QStringLiteral("WV_UI_Test_2026")));
        for (const auto &nav : chain) {
            steps.append(makeClickStep(QStringLiteral("s%1").arg(sid++), nav));
        }
        steps.append(makeHotkeyStep(QStringLiteral("s%1").arg(sid++), {QStringLiteral("Escape")}));
        steps.append(makeHotkeyStep(QStringLiteral("s%1").arg(sid++), {QStringLiteral("Ctrl"), QStringLiteral("Z")}));
        steps.append(makeAssertNotBlankStep(QStringLiteral("s%1").arg(sid++)));
        steps.append(makeAssertAliveStep(QStringLiteral("s%1").arg(sid++)));

        const QString cid = allocCaseId(QStringLiteral("DAT"), QStringLiteral("datainput|%1|%2").arg(dispPath, el.role), usedIds);
        const TestCaseSpec tc = makeBaseCase(
            cid,
            QStringLiteral("[%1] 文本输入后控件联动与撤销校验：%2").arg(mod, dispPath),
            CategoryId::Interaction,
            Severity::P2,
            {QStringLiteral("pointer"), QStringLiteral("keyboard"), QStringLiteral("window_match"), QStringLiteral("display_capture"), QStringLiteral("process_monitor")},
            steps);
        (void)appendValidatedCase(tc, registry, out, byModuleOut, mod, cap);
    }

    if (out.size() >= cap) return out;

    // Pass 5: Window resize & layout redraw consistency after invoking each discovered control
    // (Skipped automatically when runtime self-check proved the window refuses WM_SIZE, avoiding 60+ duplicate RSZ fails.)
    if (includeResizeVariants)
    for (const DiscoveredUiElement &el : elements) {
        if (out.size() >= cap) break;
        const QString mod = moduleNameForElement(el);
        const QString dispPath = el.fullPath.isEmpty() ? el.name : el.fullPath;
        const QList<UiNavStep> chain = ensureNavChainForCase(el);

        QList<StepSpec> steps;
        int sid = 1;
        steps.append(makeResizeStep(QStringLiteral("s%1").arg(sid++), 1024, 700));
        for (const auto &nav : chain) {
            steps.append(makeClickStep(QStringLiteral("s%1").arg(sid++), nav));
        }
        steps.append(makeHotkeyStep(QStringLiteral("s%1").arg(sid++), {QStringLiteral("Escape")}));
        steps.append(makeResizeStep(QStringLiteral("s%1").arg(sid++), 1280, 800));
        steps.append(makeAssertNotBlankStep(QStringLiteral("s%1").arg(sid++)));
        steps.append(makeAssertResponsiveStep(QStringLiteral("s%1").arg(sid++)));

        const QString cid = allocCaseId(QStringLiteral("RSZ"), QStringLiteral("resize|%1|%2").arg(dispPath, el.role), usedIds);
        const TestCaseSpec tc = makeBaseCase(
            cid,
            QStringLiteral("[%1] 窗口缩放自适应与控件重绘校验：%2").arg(mod, dispPath),
            CategoryId::Render,
            Severity::P3,
            {QStringLiteral("window_control"), QStringLiteral("pointer"), QStringLiteral("keyboard"), QStringLiteral("window_match"), QStringLiteral("display_capture")},
            steps);
        (void)appendValidatedCase(tc, registry, out, byModuleOut, mod, cap);
    }

    if (out.size() >= cap) return out;

    auto appendPairCase = [&](const QString &prefix,
                              const QString &title,
                              const QString &mod,
                              const DiscoveredUiElement &a,
                              const DiscoveredUiElement &b) -> bool {
        if (out.size() >= cap) return false;
        const QList<UiNavStep> chainA = ensureNavChainForCase(a);
        const QList<UiNavStep> chainB = ensureNavChainForCase(b);
        QList<StepSpec> steps;
        int sid = 1;
        for (const auto &nav : chainA) steps.append(makeClickStep(QStringLiteral("s%1").arg(sid++), nav));
        steps.append(makeHotkeyStep(QStringLiteral("s%1").arg(sid++), {QStringLiteral("Escape")}));
        for (const auto &nav : chainB) steps.append(makeClickStep(QStringLiteral("s%1").arg(sid++), nav));
        steps.append(makeHotkeyStep(QStringLiteral("s%1").arg(sid++), {QStringLiteral("Escape")}));
        steps.append(makeAssertNotBlankStep(QStringLiteral("s%1").arg(sid++)));
        steps.append(makeAssertAliveStep(QStringLiteral("s%1").arg(sid++)));

        const QString cid = allocCaseId(prefix,
                                        QStringLiteral("%1|%2|%3").arg(prefix, a.fullPath, b.fullPath),
                                        usedIds);
        const TestCaseSpec tc = makeBaseCase(
            cid,
            title,
            CategoryId::Interaction,
            Severity::P2,
            {QStringLiteral("pointer"), QStringLiteral("keyboard"), QStringLiteral("window_match"), QStringLiteral("display_capture"), QStringLiteral("process_monitor")},
            steps);
        return appendValidatedCase(tc, registry, out, byModuleOut, mod, cap);
    };

    // Pass 6: Sibling workflow combinations within each submenu / ribbon group (e.g. 插入表格 -> 插入列 -> 合并单元格)
    for (auto it = siblingGroups.constBegin(); it != siblingGroups.constEnd() && out.size() < cap; ++it) {
        const QList<int> &idxs = it.value();
        if (idxs.size() < 2) continue;
        for (int i = 0; i + 1 < idxs.size() && out.size() < cap; ++i) {
            const DiscoveredUiElement &a = elements[idxs[i]];
            const DiscoveredUiElement &b = elements[idxs[i + 1]];
            const QString mod = moduleNameForElement(a);
            (void)appendPairCase(QStringLiteral("CMB"),
                                 QStringLiteral("[%1] 同组联动组合验证：%2 → %3").arg(mod, a.name, b.name),
                                 mod, a, b);
        }
    }

    // Pass 6b: Extended intra-group ordered pairs for complex multi-control suites (>= 25 controls)
    if (elements.size() >= 25 && out.size() < cap) {
        for (auto it = siblingGroups.constBegin(); it != siblingGroups.constEnd() && out.size() < cap; ++it) {
            const QList<int> &idxs = it.value();
            const int lim = std::min(idxs.size(), 18);
            if (lim < 3) continue;
            for (int i = 0; i < lim && out.size() < cap; ++i) {
                for (int j = i + 2; j < lim && out.size() < cap; ++j) {
                    const DiscoveredUiElement &a = elements[idxs[i]];
                    const DiscoveredUiElement &b = elements[idxs[j]];
                    const QString mod = moduleNameForElement(a);
                    (void)appendPairCase(QStringLiteral("CMB"),
                                         QStringLiteral("[%1] 组内交叉联动验证：%2 → %3").arg(mod, a.name, b.name),
                                         mod, a, b);
                }
            }
        }
    }

    // Pass 7: Cross-module / cross-tab end-to-end business workflow combinations for large office/productivity suites
    // (Activates only when >= 30 genuine visible controls are discovered, so compact utilities never get bloated.)
    if (elements.size() >= 30 && out.size() < cap) {
        int multiCharCount = 0;
        for (const auto &e : elements) {
            if (e.name.trimmed().size() >= 2) ++multiCharCount;
        }
        const bool preferMultiCharXmod = (multiCharCount >= 16);
        QMap<QString, QList<int>> moduleGroups;
        for (int i = 0; i < elements.size(); ++i) {
            if (preferMultiCharXmod && elements[i].name.trimmed().size() < 2) continue;
            moduleGroups[moduleNameForElement(elements[i])].append(i);
        }
        const QStringList modKeys = moduleGroups.keys();
        if (modKeys.size() >= 2) {
            int maxModLen = 0;
            for (const QString &mk : modKeys) {
                maxModLen = std::max(maxModLen, moduleGroups[mk].size());
            }
            // Round-robin over (offsetA, offsetB) across all distinct module pairs so coverage stays balanced
            for (int oa = 0; oa < maxModLen && out.size() < cap; ++oa) {
                for (int ob = 0; ob < maxModLen && out.size() < cap; ++ob) {
                    for (int m1 = 0; m1 < modKeys.size() && out.size() < cap; ++m1) {
                        const QList<int> &g1 = moduleGroups[modKeys[m1]];
                        if (oa >= g1.size()) continue;
                        for (int m2 = m1 + 1; m2 < modKeys.size() && out.size() < cap; ++m2) {
                            const QList<int> &g2 = moduleGroups[modKeys[m2]];
                            if (ob >= g2.size()) continue;
                            const DiscoveredUiElement &a = elements[g1[oa]];
                            const DiscoveredUiElement &b = elements[g2[ob]];
                            const QString modLabel = QStringLiteral("跨模块流程(%1→%2)").arg(modKeys[m1], modKeys[m2]);
                            (void)appendPairCase(
                                QStringLiteral("XMOD"),
                                QStringLiteral("[跨模块联动] %1:%2 → %3:%4").arg(modKeys[m1], a.name, modKeys[m2], b.name),
                                modLabel, a, b);
                        }
                    }
                }
            }
        }
        // Fallback when rich UI controls sit inside a single top-level toolbar/module
        if (out.size() < cap) {
            const int n = elements.size();
            for (int stride = 2; stride < n && out.size() < cap; ++stride) {
                for (int i = 0; i + stride < n && out.size() < cap; ++i) {
                    const DiscoveredUiElement &a = elements[i];
                    const DiscoveredUiElement &b = elements[i + stride];
                    if (a.signature == b.signature) continue;
                    const QString mod = moduleNameForElement(a);
                    (void)appendPairCase(
                        QStringLiteral("XMOD"),
                        QStringLiteral("[%1] 复合操作流验证：%2 → %3").arg(mod, a.name, b.name),
                        mod, a, b);
                }
            }
        }
    }

    return out;
}

DeepCrawlResult DeepUiCrawler::crawlAndAuthor(RunSession &session,
                                              RunRecorder &recorder,
                                              const CaseExecutor &caseExecutor,
                                              AiGateway *aiGateway,
                                              const DeepCrawlOptions &opts,
                                              ProgressCallback onProgress) {
    DeepCrawlResult res;
    auto notify = [&](int pct, const QString &detail) {
        if (onProgress) onProgress(pct, detail);
    };

    IDisplayDriver *display = session.display();
    if (!display || !session.mainWindowReady || session.mainWindow.windowId == 0) {
        res.stoppedEarly = true;
        res.stoppedReason = QStringLiteral("NO_MAIN_WINDOW");
        return res;
    }

    IControlProbe *probe = session.controlProbe();
    if (!probe || !probe->isAvailable()) {
        res.stoppedEarly = true;
        res.stoppedReason = QStringLiteral("CONTROL_PROBE_UNAVAILABLE");
        recorder.recordWarning(QStringLiteral("Deep UI crawl skipped: Win32/MSAA control probe unavailable"));
        return res;
    }

    // 0. Dismiss any harmless startup notice modal (e.g. DB Browser for SQLite Qt font notice "[OK]")
    //    that sits on top of the main window and disables its menu bar, WITHOUT touching crash/error dialogs.
    for (int preTry = 0; preTry < 3 && !session.isCancelled(); ++preTry) {
        const quint64 actId = display->activeWindow();
        if (actId == 0 || actId == session.mainWindow.windowId) break;
        WindowInfo actWin;
        bool foundAct = false;
        for (const WindowInfo &w : display->listWindows()) {
            if (w.windowId == actId) { actWin = w; foundAct = true; break; }
        }
        if (!foundAct || StateKeeper::isWineCrashDialogWindow(actWin)) break;
        const DialogObservation dob = StateKeeper::inspectDialogNonMasking(
            actWin, QString(), QString(), QStringLiteral("startup_notice"), 1000, StateSignatures{});
        if (dob.reasonCode == QLatin1String("UNEXPECTED_APP_ERROR_DIALOG")
            || dob.reasonCode == QLatin1String("UNEXPECTED_ENV_DIALOG")) {
            break;
        }
        const qint64 mainArea = qint64(std::max(1, session.mainWindow.geometry.width()))
                                * qint64(std::max(1, session.mainWindow.geometry.height()));
        const qint64 actArea = qint64(std::max(0, actWin.geometry.width()))
                               * qint64(std::max(0, actWin.geometry.height()));
        if (!GuiLifecycle::isLikelyModalOrUtilityDialog(actWin, session.mainWindow)
            && actArea > mainArea * 65 / 100) {
            break;
        }
        if (preTry == 0) {
            (void)display->sendKeyCombo({QStringLiteral("Escape")}, actId, session.options().cancelFlag);
        } else if (preTry == 1) {
            (void)display->sendKeyCombo({QStringLiteral("Return")}, actId, session.options().cancelFlag);
        } else {
            (void)display->closeWindow(actId);
        }
        if (opts.postClickSettleMs > 0) {
            QThread::msleep(static_cast<unsigned long>(std::min(opts.postClickSettleMs, 220)));
        }
    }
    // Also dismiss any background first-run privacy/welcome notice window of the same app
    // (e.g. VLC "隐私与网络访问策略") so it never steals focus or intercepts menus during crawl.
    for (const WindowInfo &w : display->listWindows()) {
        if (w.windowId == 0 || w.windowId == session.mainWindow.windowId) continue;
        if (StateKeeper::isWineCrashDialogWindow(w)) continue;
        const QString lt = w.title.trimmed().toLower();
        const bool isFirstRunNotice = lt.contains(QStringLiteral("隐私"))
            || lt.contains(QStringLiteral("privacy"))
            || lt.contains(QStringLiteral("network access policy"))
            || lt.contains(QStringLiteral("tip of the day"));
        if (!isFirstRunNotice) continue;
        const DialogObservation dob = StateKeeper::inspectDialogNonMasking(
            w, QString(), QString(), QStringLiteral("startup_notice"), 1000, StateSignatures{});
        if (dob.reasonCode == QLatin1String("UNEXPECTED_APP_ERROR_DIALOG")
            || dob.reasonCode == QLatin1String("UNEXPECTED_ENV_DIALOG")) {
            continue;
        }
        (void)display->activateWindow(w.windowId);
        (void)display->sendKeyCombo({QStringLiteral("Return")}, w.windowId, session.options().cancelFlag);
        (void)display->closeWindow(w.windowId);
        if (opts.postClickSettleMs > 0) {
            QThread::msleep(static_cast<unsigned long>(std::min(opts.postClickSettleMs, 200)));
        }
    }
    (void)display->activateWindow(session.mainWindow.windowId);

    // 1. Capture Window Chrome Invariant baseline (geometry, screen size, top menu band pixels)
    //    and run a single lightweight windowResizable self-check (~250 ms) so non-resizable
    //    borderless/kiosk apps do not multiply 1 unsupported WM_SIZE into 60+ duplicate RSZ fails.
    const QRect baselineMainGeom = session.mainWindow.geometry;
    const QImage baselineScreen = display->captureScreen();
    const QSize baselineScreenSize = baselineScreen.isNull() ? QSize() : baselineScreen.size();
    auto captureMainTopBand = [&]() -> QImage {
        const QImage wFrame = display->captureWindow(session.mainWindow.windowId);
        if (wFrame.isNull() || wFrame.width() < 64 || wFrame.height() < 64) return {};
        return wFrame.copy(0, 0, wFrame.width(), std::min(wFrame.height(), 64));
    };
    const QImage baselineTopBand = captureMainTopBand();

    if (!session.windowResizableProbed && opts.postClickSettleMs > 0
        && baselineMainGeom.isValid() && baselineMainGeom.width() >= 480 && baselineMainGeom.height() >= 360
        && session.availableCaps.contains(QStringLiteral("window_control"))) {
        session.windowResizableProbed = true;
        // Match Pass-5 RSZ target size (1024x700) when window is large, otherwise shrink 60px
        const int testW = (baselineMainGeom.width() >= 1120) ? 1024 : std::max(360, baselineMainGeom.width() - 60);
        const int testH = (baselineMainGeom.height() >= 760) ? 700 : std::max(280, baselineMainGeom.height() - 60);
        bool resizedOk = false;
        if (display->resizeWindow(session.mainWindow.windowId, testW, testH)) {
            QThread::msleep(160);
            for (const WindowInfo &w : display->listWindows()) {
                if (w.windowId == session.mainWindow.windowId && w.geometry.isValid()) {
                    if (std::abs(w.geometry.width() - baselineMainGeom.width()) >= 20
                        || std::abs(w.geometry.height() - baselineMainGeom.height()) >= 20) {
                        resizedOk = true;
                    }
                    break;
                }
            }
            (void)display->resizeWindow(session.mainWindow.windowId,
                                        baselineMainGeom.width(),
                                        baselineMainGeom.height());
            QThread::msleep(160);
        }
        session.windowResizable = resizedOk;
        if (!resizedOk) {
            recorder.recordEvent(
                QStringLiteral("deep_crawl"), {}, {}, QStringLiteral("CAPABILITY_WINDOW_NOT_RESIZABLE"), {},
                QStringLiteral("Main window (%1x%2) refused test resize to %3x%4; skipping duplicate RSZ variants")
                    .arg(baselineMainGeom.width()).arg(baselineMainGeom.height()).arg(testW).arg(testH));
        }
    }

    // 1b. Probe root UI snapshot (HWND + Win32 HMENU recursive menus + MSAA Ribbon/Toolbar)
    notify(5, QStringLiteral("正在抓取登录后主窗口完整控件树（HWND / 菜单栏 / MSAA Ribbon）..."));
    const ControlTreeSnapshot rootTree = probe->probe(session, 8000);
    if (!rootTree.valid) {
        res.stoppedEarly = true;
        res.stoppedReason = QStringLiteral("CONTROL_PROBE_FAILED");
        recorder.recordWarning(QStringLiteral("Deep UI crawl failed initial probe: %1").arg(rootTree.error));
        return res;
    }

    const PrivacyCheckResult rootPriv = PrivacyGuard::checkScreenContext(session.mainWindow.title, &rootTree);
    if (!rootPriv.safeToSend) {
        res.stoppedEarly = true;
        res.stoppedReason = QStringLiteral("PRIVACY_BLOCKED");
        recorder.recordWarning(QStringLiteral("Deep UI crawl halted on sensitive screen: %1").arg(rootPriv.blockReason));
        return res;
    }

    QHash<QString, int> sigToIdx;
    QQueue<int> tabExpandQueue;
    QQueue<int> subExpandQueue;
    QQueue<int> backstageTabQueue;
    QSet<QString> rootBaselineSigs;

    // Detect if the initial root workspace is a multi-tab Ribbon UI (e.g. WPS / Microsoft Office) so
    // depth-1 Ribbon-band buttons discovered on the initial tab automatically record their parent tab
    // (e.g. "开始 > 样式") instead of becoming orphaned 1-step paths that break once another tab is active!
    const QRect mainWinGeom = session.mainWindow.geometry;
    UiNavStep defaultActiveRibbonTab;
    bool hasDefaultRibbonTab = false;
    int defaultTabBarBottom = 0;
    int dominantTabRowY = -1;
    {
        QList<ControlNode> rootTopTabs;
        for (const auto &w : rootTree.windows) {
            for (const auto &c : w.controls) {
                if (!c.isCatalogableUiNode()) continue;
                if (c.role == QLatin1String("tab_item") && c.rect.isValid()) {
                    const int relTop = mainWinGeom.isValid() ? (c.rect.top() - mainWinGeom.top()) : c.rect.top();
                    if (relTop <= 150) {
                        rootTopTabs.append(c);
                    }
                }
            }
        }
        // Cluster top tabs by Y coordinate (|y1 - y2| <= 14px) to separate the true Ribbon tab bar
        // from window title-bar document tabs sitting 30-40px above it (e.g. WPS "文字文稿 1" at y=90 vs tabs at y=130).
        QList<ControlNode> bestRow;
        for (const auto &cand : rootTopTabs) {
            QList<ControlNode> cluster;
            for (const auto &other : rootTopTabs) {
                if (std::abs(cand.rect.center().y() - other.rect.center().y()) <= 14) {
                    cluster.append(other);
                }
            }
            if (cluster.size() > bestRow.size()) {
                bestRow = cluster;
            }
        }
        if (bestRow.size() >= 4) {
            int ySum = 0;
            for (const auto &t : bestRow) ySum += t.rect.center().y();
            dominantTabRowY = ySum / bestRow.size();
            rootTopTabs = bestRow;
        }
        // Only treat as persistent Ribbon UI when >= 3 top tabs exist AND there are Ribbon commands directly below them
        int ribbonCommandsBelowTabs = 0;
        int tabBottom = 0;
        for (const auto &t : rootTopTabs) tabBottom = std::max(tabBottom, t.rect.bottom());
        if (rootTopTabs.size() >= 3) {
            for (const auto &w : rootTree.windows) {
                for (const auto &c : w.controls) {
                    if (!c.isCatalogableUiNode() || !c.rect.isValid()) continue;
                    if (c.role == QLatin1String("tab_item") || c.role == QLatin1String("menu")) continue;
                    const int relCy = mainWinGeom.isValid() ? (c.rect.center().y() - mainWinGeom.top()) : c.rect.center().y();
                    if (c.rect.top() >= tabBottom - 4 && relCy <= 152) {
                        ++ribbonCommandsBelowTabs;
                    }
                }
            }
        }
        if (rootTopTabs.size() >= 3 && ribbonCommandsBelowTabs >= 3) {
            const ControlNode *chosen = nullptr;
            for (const auto &t : rootTopTabs) {
                const QString nm = t.name.trimmed();
                if (nm == QStringLiteral("开始") || nm.compare(QLatin1String("Home"), Qt::CaseInsensitive) == 0) {
                    chosen = &t;
                    break;
                }
            }
            if (!chosen) {
                for (const auto &t : rootTopTabs) {
                    if (!isBackstageTabName(t.name)) {
                        chosen = &t;
                        break;
                    }
                }
            }
            if (chosen) {
                defaultActiveRibbonTab.name = chosen->name.trimmed();
                defaultActiveRibbonTab.role = chosen->role;
                defaultActiveRibbonTab.className = chosen->className;
                defaultActiveRibbonTab.fullPath = chosen->fullUiPath();
                defaultActiveRibbonTab.lastRect = chosen->rect;
                defaultTabBarBottom = tabBottom;
                hasDefaultRibbonTab = true;
            }
        }
    }

    auto registerSnapshotNodes = [&](const ControlTreeSnapshot &snap,
                                     const QString &parentPrefix,
                                     const QList<UiNavStep> &parentChain,
                                     int baseDepth,
                                     bool onlyNewlyRevealed) -> int {
        int addedCount = 0;
        QList<PopupWindowInfo> genuinePopups;
        if (display && display->supportsPopupObservation()) {
            for (const PopupWindowInfo &pw : display->listOverrideRedirectPopups()) {
                if (ControlTreeSnapshot::isLikelyPopupMenuWindow(pw, mainWinGeom)) {
                    genuinePopups.append(pw);
                }
            }
        }
        for (const auto &w : snap.windows) {
            for (const auto &c : w.controls) {
                if (!c.isCatalogableUiNode()) continue;
                // Drop OCR fragments that are not real controls (shortcut column text like "CtrhC",
                // single glyphs, pure digits/punctuation) so generated cases target genuine items only.
                if (c.sourceLayer == QLatin1String("ocr") && LocatorChain::isLikelyOcrNoiseLabel(c.name)) {
                    continue;
                }
                // Skip fullscreen / menu-hiding / distraction-free / donate items whose blind toggle
                // hides the window chrome required by all subsequent test cases.
                if (isChromeMutatingOrExternalMenuItem(c.name)) {
                    continue;
                }
                // Drop tiny top-left corner app logo OCR noise (e.g. Photoshop "Ps"/"PSs" icon at x<38,y<24)
                if (c.sourceLayer == QLatin1String("ocr")
                    && c.rect.isValid() && c.rect.left() < 38 && c.rect.top() < 24 && c.rect.width() < 34) {
                    continue;
                }
                // Drop OCR text read from window title/document-tab bar well ABOVE the dominant Ribbon tab row
                // (e.g. WPS "文字文稿 1" / "模板" at y=90 vs real Ribbon tabs at y=130).
                if (c.sourceLayer == QLatin1String("ocr") && dominantTabRowY > 0
                    && c.rect.isValid() && c.rect.center().y() < dominantTabRowY - 20) {
                    continue;
                }
                // Drop OCR text read from passive guest/info banners or document canvas below the top Ribbon
                // (y - winTop > 152) unless it belongs to a genuine open popup menu!
                if (c.sourceLayer == QLatin1String("ocr") && c.rect.isValid() && mainWinGeom.isValid()
                    && (c.rect.top() - mainWinGeom.top()) > 152) {
                    bool insidePopup = (c.parentPath.trimmed() == QStringLiteral("弹出菜单"));
                    if (!insidePopup) {
                        for (const PopupWindowInfo &pw : genuinePopups) {
                            if (pw.geometry.contains(c.rect.center())) {
                                insidePopup = true;
                                break;
                            }
                        }
                    }
                    if (!insidePopup) continue;
                }
                // Top-level Ribbon tabs live at depth 1; never nest them under another tab/dropdown
                if (onlyNewlyRevealed
                    && (c.role == QLatin1String("tab_item")
                        || c.parentPath.trimmed() == QStringLiteral("顶部选项卡"))) {
                    continue;
                }
                QString effParent = c.parentPath.trimmed();
                QList<UiNavStep> effChain = parentChain;
                int effDepth = baseDepth;
                if (!onlyNewlyRevealed && effChain.isEmpty() && hasDefaultRibbonTab
                    && c.role != QLatin1String("tab_item") && c.role != QLatin1String("menu")
                    && c.rect.isValid() && c.rect.top() >= defaultTabBarBottom - 4
                    && (!mainWinGeom.isValid() || (c.rect.center().y() - mainWinGeom.top()) <= 152)) {
                    effChain.append(defaultActiveRibbonTab);
                    if (effParent.isEmpty()) {
                        effParent = defaultActiveRibbonTab.name;
                    } else if (!effParent.startsWith(defaultActiveRibbonTab.name, Qt::CaseInsensitive)) {
                        effParent = defaultActiveRibbonTab.name + QStringLiteral(" > ") + effParent;
                    }
                    effDepth = std::max(effDepth, 2);
                } else if (effParent.isEmpty()) {
                    effParent = parentPrefix;
                } else if (!parentPrefix.isEmpty()
                           && !effParent.startsWith(parentPrefix, Qt::CaseInsensitive)) {
                    effParent = parentPrefix + QStringLiteral(" > ") + effParent;
                }
                const QString effFull = effParent.isEmpty()
                                            ? c.name.trimmed()
                                            : (effParent + QStringLiteral(" > ") + c.name.trimmed());
                const QString rawSig = normalizeSig(w.title, c.parentPath, c.role, c.name);
                if (onlyNewlyRevealed && rootBaselineSigs.contains(rawSig)) {
                    continue;
                }
                const QString fullSig = normalizeSig(w.title, effParent, c.role, c.name);
                if (sigToIdx.contains(fullSig)) {
                    continue;
                }

                DiscoveredUiElement el;
                el.signature = fullSig;
                el.windowTitle = w.title;
                el.name = c.name.trimmed();
                el.role = c.role;
                el.className = c.className;
                el.sourceLayer = c.sourceLayer;
                el.parentPath = effParent;
                el.fullPath = effFull;
                el.shortcutHint = c.shortcutHint;
                el.rect = c.rect;
                el.depth = std::max(effDepth, std::max(1, c.depth));
                el.expandable = c.expandable || isExpandableRoleName(c.role);

                el.navigationChain = effChain;
                UiNavStep selfNav;
                selfNav.name = el.name;
                selfNav.role = el.role;
                selfNav.className = el.className;
                selfNav.fullPath = el.fullPath;
                selfNav.lastRect = el.rect;
                el.navigationChain.append(selfNav);

                const int idx = res.elements.size();
                res.elements.append(el);
                sigToIdx.insert(fullSig, idx);
                if (!onlyNewlyRevealed) {
                    rootBaselineSigs.insert(rawSig);
                }
                res.depthReached = std::max(res.depthReached, el.depth);
                if (el.depth >= 2 || !el.parentPath.isEmpty()) {
                    res.subitemsDiscovered += 1;
                }
                addedCount += 1;

                if (c.isSafeInteractive() && el.expandable && el.depth < opts.maxCrawlDepth) {
                    if (isRibbonOrMenuTab(el.role) && el.depth == 1) {
                        if (isBackstageTabName(el.name)) backstageTabQueue.enqueue(idx);
                        else tabExpandQueue.enqueue(idx);
                    } else {
                        // Prevent cyclic self-re-expansion (e.g. "文本 > 功能区 > 文本") when OCR re-reads a static ribbon
                        bool alreadyInAncestor = false;
                        for (const UiNavStep &anc : parentChain) {
                            if (anc.name.trimmed().compare(el.name.trimmed(), Qt::CaseInsensitive) == 0) {
                                alreadyInAncestor = true;
                                break;
                            }
                        }
                        if (!alreadyInAncestor) {
                            subExpandQueue.enqueue(idx);
                        }
                    }
                }
            }
        }
        return addedCount;
    };

    (void)registerSnapshotNodes(rootTree, {}, {}, 1, false);
    res.totalControlsDiscovered = res.elements.size();

    // Borderless / hidden-menu fallback (e.g. SumatraPDF, modern WinUI/UWP apps whose menu bar only
    // appears via Alt accelerators while the start screen has < 3 real top-bar controls): probe standard
    // Alt menu mnemonics (F/V/G/Z/S/H) so ALL real Win32 #32768 menus are discovered and expanded to 3,000+ cases!
    int rootTopBarCount = 0;
    for (const auto &el : res.elements) {
        if (el.role != QLatin1String("tab_item") && el.role != QLatin1String("menu")) continue;
        const int relTop = (el.rect.isValid() && mainWinGeom.isValid())
            ? (el.rect.top() - mainWinGeom.top())
            : (el.rect.isValid() ? el.rect.top() : 0);
        // Only count genuine top menu-bar items (relTop <= 60), never start-screen body text (e.g. y=85)
        if (relTop <= 60) {
            ++rootTopBarCount;
        }
    }
    if (rootTopBarCount < 3 && display->supportsPopupObservation() && session.mainWindow.windowId != 0) {
        const QList<QPair<QString, QString>> kAltMenus = {
            {QStringLiteral("F"), QStringLiteral("文件(Alt+F)")},
            {QStringLiteral("V"), QStringLiteral("视图(Alt+V)")},
            {QStringLiteral("G"), QStringLiteral("转到(Alt+G)")},
            {QStringLiteral("Z"), QStringLiteral("缩放(Alt+Z)")},
            {QStringLiteral("A"), QStringLiteral("收藏(Alt+A)")},
            {QStringLiteral("S"), QStringLiteral("设置(Alt+S)")},
            {QStringLiteral("H"), QStringLiteral("帮助(Alt+H)")},
        };
        int totalAltAdded = 0;
        for (const auto &am : kAltMenus) {
            if (session.isCancelled()) break;
            (void)display->activateWindow(session.mainWindow.windowId);
        // Park pointer in neutral bottom-right corner so hover highlights never pollute OCR/pixel patches
        if (session.mainWindow.geometry.isValid() && session.mainWindow.geometry.height() >= 120) {
            (void)display->movePointer(
                std::max(session.mainWindow.geometry.left() + 4, session.mainWindow.geometry.right() - 8),
                std::max(session.mainWindow.geometry.top() + 80, session.mainWindow.geometry.bottom() - 8));
        }
            const KeyComboResult altKey = display->sendKeyCombo(
                {QStringLiteral("Alt"), am.first}, session.mainWindow.windowId, session.options().cancelFlag);
            if (!altKey.ok) continue;
            if (opts.postClickSettleMs > 0) {
                QThread::msleep(static_cast<unsigned long>(std::max(opts.postClickSettleMs, 240)));
            }
            bool openedHiddenPopup = false;
            for (const PopupWindowInfo &pw : display->listOverrideRedirectPopups()) {
                if (ControlTreeSnapshot::isLikelyPopupMenuWindow(pw, session.mainWindow.geometry)) {
                    openedHiddenPopup = true;
                    break;
                }
            }
            if (openedHiddenPopup) {
                const ControlTreeSnapshot altSnap = probe->probe(session, 5000);
                if (altSnap.valid) {
                    UiNavStep altTrigger;
                    altTrigger.name = QStringLiteral("Alt+") + am.first;
                    altTrigger.role = QStringLiteral("hotkey_trigger");
                    altTrigger.fullPath = am.second;
                    const int addedAlt = registerSnapshotNodes(
                        altSnap, am.second, {altTrigger}, 2, true);
                    totalAltAdded += addedAlt;
                    res.totalControlsDiscovered = res.elements.size();
                    if (addedAlt > 0) {
                        recorder.recordEvent(QStringLiteral("deep_crawl"), {}, {}, QStringLiteral("DISCOVERED"), {},
                                             QStringLiteral("Expanded hidden menu via Alt+%1 -> +%2 real menu item(s)")
                                                 .arg(am.first).arg(addedAlt));
                    }
                }
                (void)display->sendKeyCombo({QStringLiteral("Escape")}, session.mainWindow.windowId, session.options().cancelFlag);
                if (opts.postClickSettleMs > 0) {
                    QThread::msleep(static_cast<unsigned long>(std::min(opts.postClickSettleMs, 150)));
                }
            } else if (am.first == QLatin1String("F")) {
                // If Alt+F didn't open a hidden popup menu, don't probe extra mnemonics blindly
                break;
            }
        }
        if (totalAltAdded > 0) {
            QList<DiscoveredUiElement> filtered;
            for (const auto &el : res.elements) {
                if (el.depth == 1 && el.sourceLayer == QLatin1String("ocr")
                    && !el.navigationChain.isEmpty()
                    && el.navigationChain.first().role != QLatin1String("hotkey_trigger")) {
                    continue;
                }
                filtered.append(el);
            }
            if (!filtered.isEmpty()) {
                res.elements = filtered;
                res.totalControlsDiscovered = res.elements.size();
            }
        }
    }

    // 2. Recursive prioritized BFS expansion:
    //    (a) Regular Ribbon/Menu tabs first -> exposes full toolbar commands across all tabs quickly;
    //    (b) Dropdown/split/combo buttons next (reusing active tab cache to avoid redundant clicks/probes);
    //    (c) Backstage ("文件"/"File") tab last, cleanly unwound with double-Escape.
    const int maxExpands = std::max(0, opts.maxExpandClicks);
    int expandClicks = 0;
    QElapsedTimer crawlTimer;
    crawlTimer.start();

    ControlTreeSnapshot currentSnap = rootTree;
    QHash<QString, ControlTreeSnapshot> tabSnapshots;
    QString currentActiveTabName;
    bool popupMightBeOpen = false;

    auto dismissTransientPopups = [&](int presses = 1) {
        // First dismiss any active harmless same-app modal dialog (e.g. "合并计算", "文本分列")
        // directly targeting actId (NEVER touch Wine crash dialogs or unexpected error dialogs!).
        for (int mTry = 0; mTry < 3 && !session.isCancelled(); ++mTry) {
            const quint64 actId = display->activeWindow();
            if (actId == 0 || actId == session.mainWindow.windowId) break;
            WindowInfo actWin;
            bool foundAct = false;
            for (const WindowInfo &w : display->listWindows()) {
                if (w.windowId == actId) { actWin = w; foundAct = true; break; }
            }
            if (!foundAct || StateKeeper::isWineCrashDialogWindow(actWin)) break;
            const DialogObservation dob = StateKeeper::inspectDialogNonMasking(
                actWin, QString(), QString(), QStringLiteral("click"), 1000, StateSignatures{});
            if (dob.reasonCode == QLatin1String("UNEXPECTED_APP_ERROR_DIALOG")
                || dob.reasonCode == QLatin1String("UNEXPECTED_ENV_DIALOG")) {
                break;
            }
            if (mTry < 2) {
                (void)display->sendKeyCombo({QStringLiteral("Escape")}, actId, session.options().cancelFlag);
            } else {
                (void)display->closeWindow(actId);
            }
            if (opts.postClickSettleMs > 0) {
                QThread::msleep(static_cast<unsigned long>(std::min(opts.postClickSettleMs, 180)));
            }
        }
        (void)display->activateWindow(session.mainWindow.windowId);
        // Park pointer in neutral bottom-right corner so hover highlights never pollute OCR/pixel patches
        if (session.mainWindow.geometry.isValid() && session.mainWindow.geometry.height() >= 120) {
            (void)display->movePointer(
                std::max(session.mainWindow.geometry.left() + 4, session.mainWindow.geometry.right() - 8),
                std::max(session.mainWindow.geometry.top() + 80, session.mainWindow.geometry.bottom() - 8));
        }
        for (int i = 0; i < presses; ++i) {
            (void)display->sendKeyCombo({QStringLiteral("Escape")}, session.mainWindow.windowId, session.options().cancelFlag);
            if (opts.postClickSettleMs > 0) {
                QThread::msleep(static_cast<unsigned long>(std::min(opts.postClickSettleMs / 2, 100)));
            }
        }
        popupMightBeOpen = false;
    };

    auto dequeueNext = [&]() -> int {
        if (!tabExpandQueue.isEmpty()) return tabExpandQueue.dequeue();
        if (!subExpandQueue.isEmpty()) return subExpandQueue.dequeue();
        if (!backstageTabQueue.isEmpty()) return backstageTabQueue.dequeue();
        return -1;
    };

    auto checkCrawlSessionAlive = [&](QString *stopReasonOut) -> bool {
        if (stopReasonOut) stopReasonOut->clear();
        if (session.appLaunched && !session.options().disableProcessTelemetry) {
            const QList<ProcessSnapshot> procs = session.telemetry().scanTaskProcesses();
            int bizAlive = 0;
            for (const auto &p : procs) {
                if (p.role == ProcessRole::Business && p.state != 'Z') ++bizAlive;
            }
            const WineCrashObservation crash = StateKeeper::detectWineCrash(
                display->listWindows(), procs,
                session.sandbox().paths().wineLogPath, session.wineLogRelaunchOffset);
            if (crash.detected) {
                if (stopReasonOut) *stopReasonOut = QStringLiteral("APP_CRASH_DURING_CRAWL");
                return false;
            }
            if (bizAlive == 0) {
                if (stopReasonOut) *stopReasonOut = QStringLiteral("APP_EXITED_DURING_CRAWL");
                return false;
            }
        }
        if (display->listWindows().isEmpty()) {
            if (stopReasonOut) *stopReasonOut = QStringLiteral("MAIN_WINDOW_LOST_DURING_CRAWL");
            return false;
        }
        return true;
    };

    QSet<QString> chromeMutatingSignatures;
    while (expandClicks < maxExpands) {
        if (session.isCancelled()) {
            session.result().runStatus = RunStatus::Cancelled;
            res.stoppedEarly = true;
            res.stoppedReason = QStringLiteral("CANCELLED");
            break;
        }
        QString liveStopRc;
        if (!checkCrawlSessionAlive(&liveStopRc)) {
            res.stoppedEarly = true;
            res.stoppedReason = liveStopRc;
            recorder.recordEvent(QStringLiteral("deep_crawl"), {}, {}, QStringLiteral("STOPPED_SESSION_LOST"),
                                 liveStopRc, QStringLiteral("Stopped live UI crawl immediately to avoid phantom clicks on dead session"));
            break;
        }
        if (opts.postClickSettleMs > 0 && opts.maxCrawlDurationMs > 0
            && crawlTimer.elapsed() >= opts.maxCrawlDurationMs) {
            recorder.recordEvent(QStringLiteral("deep_crawl"), {}, {}, QStringLiteral("CRAWL_TIME_BUDGET_REACHED"), {},
                                 QStringLiteral("Reached %1 ms live crawl budget with %2 discovered controls; proceeding to case authoring")
                                     .arg(opts.maxCrawlDurationMs).arg(res.elements.size()));
            break;
        }

        const int curIdx = dequeueNext();
        if (curIdx < 0) break;
        if (curIdx >= res.elements.size()) continue;
        // Copy chain because res.elements may reallocate during registration
        const DiscoveredUiElement curCopy = res.elements[curIdx];
        if (curCopy.expandedDuringCrawl || curCopy.depth >= opts.maxCrawlDepth) continue;
        res.elements[curIdx].expandedDuringCrawl = true;

        notify(10 + std::min(55, (expandClicks * 55) / std::max(1, maxExpands)),
               QStringLiteral("正在展开控件子项 [%1]：%2（已发现 %3 个控件/子项）")
                   .arg(expandClicks + 1)
                   .arg(curCopy.fullPath)
                   .arg(res.elements.size()));

        if (popupMightBeOpen) {
            dismissTransientPopups(1);
        }
        (void)display->activateWindow(session.mainWindow.windowId);
        // Park pointer in neutral bottom-right corner so hover highlights never pollute OCR/pixel patches
        if (session.mainWindow.geometry.isValid() && session.mainWindow.geometry.height() >= 120) {
            (void)display->movePointer(
                std::max(session.mainWindow.geometry.left() + 4, session.mainWindow.geometry.right() - 8),
                std::max(session.mainWindow.geometry.top() + 80, session.mainWindow.geometry.bottom() - 8));
        }

        int startStep = 0;
        ControlTreeSnapshot liveSnap = currentSnap;
        if (curCopy.navigationChain.size() >= 2
            && isRibbonOrMenuTab(curCopy.navigationChain.first().role)
            && !currentActiveTabName.isEmpty()
            && curCopy.navigationChain.first().name.compare(currentActiveTabName, Qt::CaseInsensitive) == 0
            && tabSnapshots.contains(currentActiveTabName)) {
            const ControlTreeSnapshot &cachedTabSnap = tabSnapshots[currentActiveTabName];
            ControlNode probeTarget;
            if (locateNodeInSnapshot(cachedTabSnap, curCopy.navigationChain[1], &probeTarget)) {
                liveSnap = cachedTabSnap;
                startStep = 1;
            }
        }

        bool chainOk = true;
        QSet<quint64> popupsBeforeFinalClick;
        for (int sIdx = startStep; sIdx < curCopy.navigationChain.size(); ++sIdx) {
            const UiNavStep &step = curCopy.navigationChain[sIdx];
            if (!liveSnap.valid) {
                liveSnap = probe->probe(session, 5000);
            }
            if (!liveSnap.valid) {
                chainOk = false;
                break;
            }
            ControlNode target;
            bool found = locateNodeInSnapshot(liveSnap, step, &target);
            if (!found && sIdx == 0) {
                found = locateNodeInSnapshot(rootTree, step, &target);
            }
            if (!found) {
                liveSnap = probe->probe(session, 5000);
                if (liveSnap.valid) {
                    found = locateNodeInSnapshot(liveSnap, step, &target);
                }
            }
            if (!found || target.sensitive || target.destructive || !target.rect.isValid()) {
                chainOk = false;
                break;
            }
            if (sIdx + 1 == curCopy.navigationChain.size() && curCopy.depth >= 2
                && display->supportsPopupObservation()) {
                popupsBeforeFinalClick.clear();
                for (const PopupWindowInfo &pw : display->listOverrideRedirectPopups()) {
                    if (ControlTreeSnapshot::isLikelyPopupMenuWindow(pw, session.mainWindow.geometry)) {
                        popupsBeforeFinalClick.insert(pw.windowId);
                    }
                }
            }
            if (!display->sendClick(target.rect.center().x(), target.rect.center().y(), 1)) {
                chainOk = false;
                break;
            }
            expandClicks += 1;
            if (opts.postClickSettleMs > 0) {
                QThread::msleep(static_cast<unsigned long>(opts.postClickSettleMs));
            }
            liveSnap = probe->probe(session, 5000);
            currentSnap = liveSnap;
            if (sIdx == 0 && isRibbonOrMenuTab(step.role) && !isBackstageTabName(step.name) && liveSnap.valid) {
                currentActiveTabName = step.name;
                tabSnapshots.insert(step.name, liveSnap);
            }
        }

        if (!chainOk || !liveSnap.valid) {
            dismissTransientPopups(1);
            continue;
        }

        // CRITICAL: If clicking ANY control (tab, menu item, or button — e.g. Quick-Access Save icon "DAP"
        // or LazPaint "Select > Load selection") opened a top-level modal dialog (e.g. "另存为", "Load selection",
        // "Open texture"), DO NOT catalog the modal file-chooser's controls as children of that menu/tab, and
        // immediately dismiss the modal dialog so it NEVER blocks subsequent Ribbon/menu crawl steps!
        const quint64 actAfterClick = display->activeWindow();
        bool mainStillMapped = false;
        WindowInfo actWinInfo;
        for (const WindowInfo &w : display->listWindows()) {
            if (w.windowId == session.mainWindow.windowId) mainStillMapped = true;
            if (w.windowId == actAfterClick) actWinInfo = w;
        }
        const bool openedModalDialog = (actAfterClick != 0 && session.mainWindow.windowId != 0
                                        && actAfterClick != session.mainWindow.windowId)
                                       || (!mainStillMapped && actWinInfo.windowId != 0
                                           && GuiLifecycle::isLikelyModalOrUtilityDialog(actWinInfo, session.mainWindow));
        if (openedModalDialog) {
            dismissTransientPopups(1);
            currentActiveTabName.clear();
            recorder.recordEvent(QStringLiteral("deep_crawl"), {}, {}, QStringLiteral("MODAL_DISMISSED_DURING_CRAWL"),
                                 {}, QStringLiteral("Clicking '%1' opened modal window '%2' (0x%3); dismissed without cataloging dialog controls")
                                         .arg(curCopy.fullPath, actWinInfo.title).arg(actAfterClick, 0, 16));
            continue;
        }

        // Universal Window Chrome Invariant guard (zero keyword/language dependency):
        // If clicking ANY control unexpectedly pushed the main window into fullscreen or hid its
        // top menu bar (e.g. Notepad++ F11/Post-It, Zen Mode, Presentation Mode in ANY language),
        // automatically recover the window chrome and exclude this control from regular regression cases!
        {
            QRect curMainGeom = session.mainWindow.geometry;
            for (const WindowInfo &w : display->listWindows()) {
                if (w.windowId == session.mainWindow.windowId && w.geometry.isValid()) {
                    curMainGeom = w.geometry;
                    break;
                }
            }
            QString chromeReason;
            if (GuiLifecycle::isChromeInvariantViolated(
                    baselineMainGeom, curMainGeom, baselineScreenSize,
                    baselineTopBand, captureMainTopBand(), &chromeReason)) {
                chromeMutatingSignatures.insert(curCopy.signature);
                (void)display->sendKeyCombo({QStringLiteral("F11")}, session.mainWindow.windowId, session.options().cancelFlag);
                QThread::msleep(180);
                (void)display->sendKeyCombo({QStringLiteral("Escape")}, session.mainWindow.windowId, session.options().cancelFlag);
                QThread::msleep(180);
                if (baselineMainGeom.isValid()) {
                    (void)display->resizeWindow(session.mainWindow.windowId,
                                                baselineMainGeom.width(), baselineMainGeom.height());
                    QThread::msleep(180);
                }
                currentActiveTabName.clear();
                recorder.recordEvent(
                    QStringLiteral("deep_crawl"), {}, {}, QStringLiteral("CHROME_INVARIANT_RECOVERED"), {},
                    QStringLiteral("Clicking '%1' violated window chrome invariant (%2); recovered and excluded from catalog")
                        .arg(curCopy.fullPath, chromeReason));
                continue;
            }
        }

        // Guard against stumbling onto a login/sensitive popup
        const PrivacyCheckResult subPriv = PrivacyGuard::checkScreenContext(session.mainWindow.title, &liveSnap);
        if (!subPriv.safeToSend) {
            dismissTransientPopups(2);
            currentActiveTabName.clear();
            recorder.recordEvent(QStringLiteral("deep_crawl"), {}, {}, QStringLiteral("SKIP_SENSITIVE"),
                                 QStringLiteral("PRIVACY_BLOCKED"), curCopy.fullPath);
            continue;
        }

        if (isRibbonOrMenuTab(curCopy.role)) res.tabsExpanded += 1;
        else res.dropdownsExpanded += 1;

        // CRITICAL: When clicking a depth>=2 item inside an already-open popup menu (e.g. a disabled leaf
        // item like Notepad++ "Edit > Paste" or 7-Zip "文件 > 合并文件"), only register cascading depth-3
        // children if a BRAND-NEW override-redirect submenu popup window actually appeared!
        // Otherwise we would falsely re-catalog the parent popup's sibling items as bogus depth-3 children!
        if (curCopy.depth >= 2 && !popupsBeforeFinalClick.isEmpty() && display->supportsPopupObservation()) {
            bool openedNewSubmenuPopup = false;
            for (const PopupWindowInfo &pw : display->listOverrideRedirectPopups()) {
                if (ControlTreeSnapshot::isLikelyPopupMenuWindow(pw, session.mainWindow.geometry)
                    && !popupsBeforeFinalClick.contains(pw.windowId)) {
                    openedNewSubmenuPopup = true;
                    break;
                }
            }
            if (!openedNewSubmenuPopup) {
                dismissTransientPopups(1);
                continue;
            }
        }

        const int newlyFound = registerSnapshotNodes(
            liveSnap, curCopy.fullPath, curCopy.navigationChain, curCopy.depth + 1, true);
        res.totalControlsDiscovered = res.elements.size();
        if (newlyFound > 0) {
            recorder.recordEvent(QStringLiteral("deep_crawl"), {}, {}, QStringLiteral("DISCOVERED"), {},
                                 QStringLiteral("Expanded '%1' -> +%2 sub-items (total=%3)")
                                     .arg(curCopy.fullPath).arg(newlyFound).arg(res.elements.size()));
        }

        // Dismiss transient dropdown/popup menus, Backstage, OR any modal dialog opened by a Ribbon button!
        bool popupOpened = false;
        if (display->supportsPopupObservation()) {
            for (const PopupWindowInfo &pw : display->listOverrideRedirectPopups()) {
                if (ControlTreeSnapshot::isLikelyPopupMenuWindow(pw, session.mainWindow.geometry)) {
                    popupOpened = true;
                    break;
                }
            }
        }
        if (isRibbonOrMenuTab(curCopy.role) && isBackstageTabName(curCopy.name)) {
            dismissTransientPopups(2);
            currentActiveTabName.clear();
        } else if (openedModalDialog || popupOpened || !isRibbonOrMenuTab(curCopy.role)) {
            popupMightBeOpen = true;
            dismissTransientPopups(1);
        }
    }

    dismissTransientPopups(1);

    // Exclude any control dynamically proven to violate the Window Chrome Invariant during crawl
    if (!chromeMutatingSignatures.isEmpty()) {
        QList<DiscoveredUiElement> safeEls;
        safeEls.reserve(res.elements.size());
        for (const DiscoveredUiElement &el : res.elements) {
            if (!chromeMutatingSignatures.contains(el.signature)) {
                safeEls.append(el);
            }
        }
        res.elements = safeEls;
        res.totalControlsDiscovered = res.elements.size();
    }

    // Record detected runtime UI archetype (app-agnostic diagnostic metadata)
    {
        int hmenuCount = 0, hotkeyCount = 0, ribbonCount = 0, popupCount = 0;
        for (const DiscoveredUiElement &el : res.elements) {
            if (el.sourceLayer == QLatin1String("menu")) ++hmenuCount;
            if (!el.navigationChain.isEmpty() && el.navigationChain.first().role == QLatin1String("hotkey_trigger")) ++hotkeyCount;
            if (el.depth >= 2) {
                if (el.role == QLatin1String("menu_item") || el.parentPath.contains(QStringLiteral("弹出菜单"))) ++popupCount;
                else ++ribbonCount;
            }
        }
        if (hotkeyCount > 0) session.detectedUiArchetype = QStringLiteral("borderless_alt_menu");
        else if (hmenuCount >= 3) session.detectedUiArchetype = QStringLiteral("native_hmenu");
        else if (ribbonCount >= 3 && ribbonCount > popupCount * 2) session.detectedUiArchetype = QStringLiteral("persistent_ribbon");
        else session.detectedUiArchetype = QStringLiteral("custom_top_bar");
        recorder.recordEvent(QStringLiteral("deep_crawl"), {}, {}, QStringLiteral("UI_ARCHETYPE_DETECTED"), {},
                             QStringLiteral("archetype=%1 window_resizable=%2 controls=%3")
                                 .arg(session.detectedUiArchetype,
                                      session.windowResizable ? QStringLiteral("true") : QStringLiteral("false"))
                                 .arg(res.elements.size()));
    }

    // 3. Author comprehensive hierarchical test cases from all discovered controls & nested sub-items
    notify(70, QStringLiteral("正在为已发现的 %1 个界面控件与子项自动编写全量测试用例...").arg(res.elements.size()));

    QSet<QString> reservedIds;
    for (const auto &c : session.result().plan.cases) reservedIds.insert(c.caseId);
    for (auto it = recorder.caseStatuses().constBegin(); it != recorder.caseStatuses().constEnd(); ++it) {
        reservedIds.insert(it.key());
    }

    const bool emitResizeVariants = !session.windowResizableProbed || session.windowResizable;
    res.authoredCases = authorCasesFromElements(
        res.elements,
        session.targetPlatform,
        session.actionRegistry(),
        reservedIds,
        opts.maxAuthoredCases,
        opts.includeMultiDimensionVariants,
        &res.authoredByModule,
        emitResizeVariants);

    // Optional AI semantic workflow augmentation using the redacted discovered UI tree
    if (opts.useAiComboAugment
        && aiGateway
        && aiGateway->config().enabled
        && !aiGateway->isTextBudgetExhausted()
        && !res.elements.isEmpty()
        && res.authoredCases.size() < opts.maxAuthoredCases
        && !session.isCancelled()) {
        QStringList topPaths;
        for (int i = 0; i < res.elements.size() && topPaths.size() < 80; ++i) {
            topPaths.append(QStringLiteral("%1 (%2)").arg(res.elements[i].fullPath, res.elements[i].role));
        }
        const QString sysPrompt = QStringLiteral(
            "You are WineVerity Post-Login UI Workflow Author. Output ONLY valid JSON: "
            "{\"workflows\":[{\"name\":\"中文组合场景名\",\"paths\":[\"路径1\",\"路径2\"]}]}. "
            "Pick ONLY paths present in the provided discovered UI list.");
        const QString userPrompt = QStringLiteral(
            "主窗口：%1\n已真实发现的界面控件与子项（前 80 项）：\n%2\n"
            "请基于上述真实存在的控件与子项，设计 8-15 条跨模块组合业务流测试场景（如插入表格->插入列->格式调整）。")
            .arg(PrivacyGuard::redactText(session.mainWindow.title),
                 PrivacyGuard::redactText(topPaths.join(QLatin1Char('\n'))));

        const AiRawResponse wfResp = aiGateway->invokeTextDialogue(sysPrompt, userPrompt, session.options().cancelFlag);
        if (wfResp.ok) {
            QJsonObject wfObj;
            if (AiGateway::extractJsonObject(wfResp.content, &wfObj)) {
                QHash<QString, int> pathToEl;
                for (int i = 0; i < res.elements.size(); ++i) {
                    pathToEl.insert(res.elements[i].fullPath.toLower(), i);
                    pathToEl.insert(res.elements[i].name.toLower(), i);
                }
                for (const auto &c : res.authoredCases) reservedIds.insert(c.caseId);
                for (const QJsonValue &wv : wfObj.value(QLatin1String("workflows")).toArray()) {
                    if (res.authoredCases.size() >= opts.maxAuthoredCases) break;
                    if (!wv.isObject()) continue;
                    const QJsonObject wo = wv.toObject();
                    const QString wname = wo.value(QLatin1String("name")).toString().trimmed();
                    const QJsonArray paths = wo.value(QLatin1String("paths")).toArray();
                    if (wname.isEmpty() || paths.isEmpty()) continue;

                    QList<StepSpec> steps;
                    int sid = 1;
                    int matchedNodes = 0;
                    for (const QJsonValue &pv : paths) {
                        const QString pstr = pv.toString().trimmed().toLower();
                        if (!pathToEl.contains(pstr)) continue;
                        const DiscoveredUiElement &el = res.elements[pathToEl.value(pstr)];
                        for (const auto &nav : ensureNavChain(el)) {
                            steps.append(makeClickStep(QStringLiteral("s%1").arg(sid++), nav));
                        }
                        steps.append(makeHotkeyStep(QStringLiteral("s%1").arg(sid++), {QStringLiteral("Escape")}));
                        matchedNodes += 1;
                    }
                    if (matchedNodes == 0) continue;
                    steps.append(makeAssertNotBlankStep(QStringLiteral("s%1").arg(sid++)));
                    steps.append(makeAssertAliveStep(QStringLiteral("s%1").arg(sid++)));

                    TestCaseSpec tc;
                    tc.caseId = allocCaseId(QStringLiteral("WFL"), QStringLiteral("wf|%1").arg(wname), reservedIds);
                    tc.name = QStringLiteral("[AI 业务流] %1").arg(wname);
                    tc.category = CategoryId::Interaction;
                    tc.severity = Severity::P1;
                    tc.required = false;
                    tc.intensity = Intensity::Low;
                    tc.source = CaseSource::AiRuntimeExpanded;
                    tc.parentEventId = 0;
                    tc.dependsOn = QStringList{QStringLiteral("BASE-02")};
                    tc.platforms = QStringList{session.targetPlatform};
                    tc.requiresCaps = QStringList{QStringLiteral("pointer"), QStringLiteral("keyboard"), QStringLiteral("window_match"), QStringLiteral("display_capture"), QStringLiteral("process_monitor")};
                    tc.preconditions = QStringList{QStringLiteral("APP_BUSINESS_READY")};
                    tc.steps = steps;
                    (void)appendValidatedCase(tc, session.actionRegistry(), res.authoredCases,
                                              &res.authoredByModule, QStringLiteral("AI 组合业务流"), opts.maxAuthoredCases);
                }
            }
        }
    }

    // 4. Persist full discovered UI tree & full authored 3,000+ catalog BEFORE live execution sampling
    res.ok = !res.elements.isEmpty();
    const QString replayDir = session.outcome().reportDir + QStringLiteral("/replay_bundle");
    if (!session.outcome().reportDir.isEmpty()) {
        QString ioErr;
        const QString treePath = replayDir + QStringLiteral("/discovered_ui_tree.json");
        if (exportDiscoveredTreeJson(res, treePath, &ioErr)) {
            res.discoveredTreeRelPath = QStringLiteral("replay_bundle/discovered_ui_tree.json");
            session.result().evidenceIndex.insert(QStringLiteral("discovered_ui_tree"), res.discoveredTreeRelPath);
        }
        const QString catPath = replayDir + QStringLiteral("/authored_ui_cases.json");
        if (exportAuthoredCatalogJson(res.authoredCases, session.result().plan.appProfile, catPath, &ioErr)) {
            res.authoredCasesRelPath = QStringLiteral("replay_bundle/authored_ui_cases.json");
            session.result().evidenceIndex.insert(QStringLiteral("authored_ui_cases"), res.authoredCasesRelPath);
        }
    }

    // 5. Execute prioritized live sampling subset (honest real execution; unexecuted cataloged cases are NEVER faked as PASS)
    QString preExecStopRc;
    const bool sessionHealthyForSampling = !res.stoppedEarly && checkCrawlSessionAlive(&preExecStopRc);
    if (!sessionHealthyForSampling && !res.stoppedEarly && !preExecStopRc.isEmpty()) {
        res.stoppedEarly = true;
        res.stoppedReason = preExecStopRc;
        recorder.recordEvent(QStringLiteral("deep_crawl"), {}, {}, QStringLiteral("STOPPED_SESSION_LOST"),
                             preExecStopRc, QStringLiteral("Skipped dynamic UI sampling because app session exited or crashed during crawl"));
    }
    const int execBudget = sessionHealthyForSampling
        ? std::min(std::max(0, opts.maxExecuteCases), res.authoredCases.size())
        : 0;
    if (execBudget > 0 && !session.isCancelled()) {
        // Prioritize clean P1 / multi-char named Ribbon tabs & commands (skip noisy 1-char OCR fragments when clean controls exist)
        auto isCleanLabel = [](const TestCaseSpec &c) -> bool {
            if (c.steps.isEmpty()) return false;
            const QString tn = c.steps.last().action == QLatin1String("click")
                ? c.steps.last().params.value(QLatin1String("target_name")).toString().trimmed()
                : c.steps.first().params.value(QLatin1String("target_name")).toString().trimmed();
            return tn.size() >= 2;
        };
        QList<int> selectedIdx;
        selectedIdx.reserve(execBudget);
        QSet<int> picked;
        for (int i = 0; i < res.authoredCases.size() && selectedIdx.size() < execBudget; ++i) {
            if (res.authoredCases[i].severity == Severity::P1 && isCleanLabel(res.authoredCases[i])) {
                selectedIdx.append(i);
                picked.insert(i);
            }
        }
        for (int i = 0; i < res.authoredCases.size() && selectedIdx.size() < execBudget; ++i) {
            if (res.authoredCases[i].severity == Severity::P1 && !picked.contains(i)) {
                selectedIdx.append(i);
                picked.insert(i);
            }
        }
        for (int i = 0; i < res.authoredCases.size() && selectedIdx.size() < execBudget; ++i) {
            if (!picked.contains(i)) {
                selectedIdx.append(i);
                picked.insert(i);
            }
        }

        // Snapshot baseline main window geometry before dynamic sampling so resize cases (TC-UI-RSZ-*)
        // that fail or block midway NEVER leave the workspace shrunk for hundreds of subsequent cases!
        QRect baselineMainGeom = session.mainWindow.geometry;
        if (!baselineMainGeom.isValid() || baselineMainGeom.width() < 640 || baselineMainGeom.height() < 480) {
            for (const WindowInfo &w : display->listWindows()) {
                if (w.windowId == session.mainWindow.windowId && w.geometry.isValid()
                    && w.geometry.width() >= 640 && w.geometry.height() >= 480) {
                    baselineMainGeom = w.geometry;
                    break;
                }
            }
        }
        auto restoreBaselineGeometryIfDrifted = [&]() {
            if (!baselineMainGeom.isValid() || session.mainWindow.windowId == 0) return;
            QRect curGeom = session.mainWindow.geometry;
            for (const WindowInfo &w : display->listWindows()) {
                if (w.windowId == session.mainWindow.windowId && w.geometry.isValid()) {
                    curGeom = w.geometry;
                    break;
                }
            }
            if (std::abs(curGeom.width() - baselineMainGeom.width()) > 40
                || std::abs(curGeom.height() - baselineMainGeom.height()) > 40) {
                if (display->resizeWindow(session.mainWindow.windowId,
                                          baselineMainGeom.width(),
                                          baselineMainGeom.height())) {
                    if (opts.postClickSettleMs > 0) {
                        QThread::msleep(static_cast<unsigned long>(std::min(opts.postClickSettleMs, 200)));
                    }
                    for (const WindowInfo &w : display->listWindows()) {
                        if (w.windowId == session.mainWindow.windowId && w.geometry.isValid()) {
                            session.mainWindow.geometry = w.geometry;
                            break;
                        }
                    }
                }
            }
        };

        auto firstClickRootKey = [](const TestCaseSpec &tc) -> QString {
            for (const StepSpec &st : tc.steps) {
                if (st.action == QLatin1String("click")) {
                    const QString tn = st.params.value(QLatin1String("target_name")).toString().trimmed();
                    const QString tp = st.params.value(QLatin1String("target_path")).toString().trimmed();
                    const QString raw = !tn.isEmpty() ? tn : tp.section(QLatin1Char('>'), 0, 0).trimmed();
                    return ControlTreeSnapshot::stripMenuMnemonic(raw).toLower();
                }
            }
            return {};
        };
        auto caseHasResizeStep = [](const TestCaseSpec &tc) -> bool {
            for (const StepSpec &st : tc.steps) {
                if (st.action == QLatin1String("resize_window")) return true;
            }
            return false;
        };

        QHash<QString, int> consecutiveRootMisses;
        QHash<QString, QString> unlocatableRootCauseCase;
        QSet<QString> rootEverLocated;

        for (int k = 0; k < selectedIdx.size(); ++k) {
            if (session.isCancelled()) {
                session.result().runStatus = RunStatus::Cancelled;
                res.stoppedEarly = true;
                res.stoppedReason = QStringLiteral("CANCELLED");
                break;
            }
            QString stepStopRc;
            if (!checkCrawlSessionAlive(&stepStopRc)) {
                res.stoppedEarly = true;
                res.stoppedReason = stepStopRc;
                recorder.recordEvent(QStringLiteral("deep_crawl"), {}, {}, QStringLiteral("STOPPED_SESSION_LOST"),
                                     stepStopRc, QStringLiteral("Halted dynamic sampling after %1/%2 case(s): app exited/crashed")
                                                     .arg(k).arg(selectedIdx.size()));
                break;
            }
            const TestCaseSpec &tc = res.authoredCases[selectedIdx[k]];
            const QString rootKey = firstClickRootKey(tc);

            // Smart prefix pruning: once a Step-1 click target has failed CLICK_TARGET_NOT_FOUND
            // 3 consecutive times even after popup dismissal & window geometry restore, honestly
            // fast-block redundant cases sharing that exact broken Step-1 target (zero fake PASS,
            // saves hours of repeated identical failures while still testing all other targets!).
            if (!rootKey.isEmpty() && unlocatableRootCauseCase.contains(rootKey)) {
                CaseResult cr;
                cr.caseId = tc.caseId;
                cr.name = tc.name;
                cr.category = tc.category;
                cr.severity = tc.severity;
                cr.required = tc.required;
                cr.source = tc.source;
                cr.status = CaseStatus::Blocked;
                cr.dispatchStatus = DispatchStatus::NotRun;
                cr.verificationStatus = VerificationStatus::NotApplicable;
                cr.attribution = FailureAttribution::Framework;
                cr.reasonCode = QStringLiteral("UPSTREAM_TARGET_UNLOCATABLE");
                cr.rootCauseCase = unlocatableRootCauseCase.value(rootKey);
                cr.detail = QStringLiteral("Skipped redundant retry: Step-1 target '%1' genuinely failed CLICK_TARGET_NOT_FOUND repeatedly after recovery (root_cause=%2)")
                                .arg(rootKey, cr.rootCauseCase);
                cr.durationMs = 0;
                recorder.recordCaseResult(cr);
                continue;
            }

            // Close any app-spawned external browser window (e.g. Help menu opening Firefox/Chromium/winebrowser)
            // that occludes mainWindow during inline dynamic sampling!
            if (session.result().plan.appProfile != QLatin1String("PROFILE_BROWSER_NET")) {
                QStringList closedExt;
                for (const WindowInfo &w : display->listWindows()) {
                    if (w.windowId == 0 || w.windowId == session.mainWindow.windowId) continue;
                    if (StateKeeper::isWineCrashDialogWindow(w)) continue;
                    const bool sameClass = !session.mainWindow.wmClass.isEmpty()
                        && w.wmClass.compare(session.mainWindow.wmClass, Qt::CaseInsensitive) == 0;
                    const bool samePid = (session.mainWindow.pid > 0 && w.pid > 0 && w.pid == session.mainWindow.pid);
                    if (sameClass || samePid) continue;
                    const QString hay = (w.wmClass + QLatin1Char(' ') + w.title).toLower();
                    static const QStringList kHelpers = {
                        QStringLiteral("firefox"), QStringLiteral("mozilla"), QStringLiteral("navigator"),
                        QStringLiteral("chromium"), QStringLiteral("google-chrome"), QStringLiteral("chrome"),
                        QStringLiteral("winebrowser"), QStringLiteral("iexplore"), QStringLiteral("msedge"),
                        QStringLiteral("epiphany"), QStringLiteral("evince"), QStringLiteral("okular"),
                    };
                    for (const QString &tok : kHelpers) {
                        if (hay.contains(tok)) {
                            closedExt.append(w.title);
                            (void)display->closeWindow(w.windowId);
                            break;
                        }
                    }
                }
                if (!closedExt.isEmpty() && opts.postClickSettleMs > 0) {
                    QThread::msleep(220);
                    (void)display->activateWindow(session.mainWindow.windowId);
        // Park pointer in neutral bottom-right corner so hover highlights never pollute OCR/pixel patches
        if (session.mainWindow.geometry.isValid() && session.mainWindow.geometry.height() >= 120) {
            (void)display->movePointer(
                std::max(session.mainWindow.geometry.left() + 4, session.mainWindow.geometry.right() - 8),
                std::max(session.mainWindow.geometry.top() + 80, session.mainWindow.geometry.bottom() - 8));
        }
                    recorder.recordEvent(QStringLiteral("lifecycle"), tc.caseId, {},
                                         QStringLiteral("EXTERNAL_HELPER_WINDOW_CLOSED"), {},
                                         QStringLiteral("Closed app-spawned external helper window(s) [%1] during dynamic sampling")
                                             .arg(closedExt.join(QStringLiteral(", "))));
                }
            }

            dismissTransientPopups(1);
            if (session.options().callbacks.onCaseStarted) {
                session.options().callbacks.onCaseStarted(tc);
            }
            notify(75 + (20 * (k + 1)) / std::max(1, selectedIdx.size()),
                   QStringLiteral("正在实机执行抽样动态用例 [%1/%2]：%3")
                       .arg(k + 1).arg(selectedIdx.size()).arg(tc.name));

            const QImage beforeFrame = display->captureWindow(session.mainWindow.windowId);
            const QString beforeTitle = session.mainWindow.title;
            const CaseStatus st = caseExecutor.executeCase(tc, QStringLiteral("explore"), session, recorder);
            res.executedCases.append(tc);
            session.executedDynamicCases.append(tc.toJson());

            if (caseHasResizeStep(tc)) {
                restoreBaselineGeometryIfDrifted();
            }

            if (st == CaseStatus::Pass) {
                if (!rootKey.isEmpty()) {
                    consecutiveRootMisses.insert(rootKey, 0);
                    rootEverLocated.insert(rootKey);
                }
                const QImage afterFrame = display->captureWindow(session.mainWindow.windowId);
                QString afterTitle = beforeTitle;
                for (const WindowInfo &w : display->listWindows()) {
                    if (w.windowId == session.mainWindow.windowId) {
                        afterTitle = w.title;
                        break;
                    }
                }
                const bool titleChanged = (afterTitle != beforeTitle);
                bool visualChanged = false;
                if (!beforeFrame.isNull() && !afterFrame.isNull()) {
                    const ImageDiffResult diff = ImageDiff::compare(beforeFrame, afterFrame);
                    visualChanged = (diff.comparable && diff.pixelDiffRatio >= 0.00025);
                }
                if (titleChanged || visualChanged) {
                    res.verifiedBusinessEffectIds.append(tc.caseId);
                } else {
                    res.dispatchOnlyUnverifiedIds.append(tc.caseId);
                }
            } else if (!session.result().cases.isEmpty()
                       && session.result().cases.last().caseId == tc.caseId) {
                const CaseResult &lastCr = session.result().cases.last();
                if (lastCr.reasonCode == QLatin1String("APP_CRASH")) {
                    res.stoppedEarly = true;
                    res.stoppedReason = QStringLiteral("APP_CRASH_DURING_SAMPLING");
                    break;
                }
                if (!rootKey.isEmpty()) {
                    if (lastCr.dispatchStatus == DispatchStatus::Dispatched) {
                        consecutiveRootMisses.insert(rootKey, 0);
                        rootEverLocated.insert(rootKey);
                    } else if (lastCr.status == CaseStatus::Blocked
                               && lastCr.reasonCode == QLatin1String("CLICK_TARGET_NOT_FOUND")
                               && !LocatorChain::isTransientLocatorResourceFailure(lastCr.detail)) {
                        const int threshold = rootEverLocated.contains(rootKey) ? 10 : 3;
                        const int misses = consecutiveRootMisses.value(rootKey, 0) + 1;
                        consecutiveRootMisses.insert(rootKey, misses);
                        if (misses < threshold) {
                            dismissTransientPopups(2);
                            restoreBaselineGeometryIfDrifted();
                        } else {
                            unlocatableRootCauseCase.insert(rootKey, tc.caseId);
                            recorder.recordEvent(
                                QStringLiteral("deep_crawl"), tc.caseId, {},
                                QStringLiteral("ROOT_TARGET_PRUNED"),
                                QStringLiteral("UPSTREAM_TARGET_UNLOCATABLE"),
                                QStringLiteral("Step-1 target '%1' genuinely missed %2 consecutive times after recovery; fast-blocking remaining same-root dynamic cases")
                                    .arg(rootKey).arg(misses));
                        }
                    }
                }
            }
        }
        dismissTransientPopups(2);
        restoreBaselineGeometryIfDrifted();
        // Refresh discovered_ui_tree.json so executed_cases_count matches final live sampling count
        if (!session.outcome().reportDir.isEmpty() && !res.executedCases.isEmpty()) {
            QString ioErr;
            (void)exportDiscoveredTreeJson(res, replayDir + QStringLiteral("/discovered_ui_tree.json"), &ioErr);
        }
    }

    // Export executed dynamic cases as LOW-constrained replay profile if requested
    QString exportPath = session.options().exportDynamicProfilePath.trimmed();
    if (exportPath.isEmpty() && !session.outcome().reportDir.isEmpty() && !res.executedCases.isEmpty()) {
        exportPath = replayDir + QStringLiteral("/dynamic_low_profile.json");
    }
    if (!exportPath.isEmpty() && !res.executedCases.isEmpty()) {
        QString expErr;
        if (HighIntensityExplorer::exportDynamicCasesAsLowProfile(
                res.executedCases, session.result().plan.appProfile, exportPath, &expErr)) {
            res.exportedLowProfilePath = exportPath;
        }
    }

    // Optional advisory IP-4 visual review (when vision model is configured)
    if (aiGateway && aiGateway->config().shouldSendVisionImage() && !aiGateway->isVisionBudgetExhausted() && !session.isCancelled()) {
        const QImage finalFrame = display->captureWindow(session.mainWindow.windowId);
        const ControlTreeSnapshot finalTree = probe->probe(session, 5000);
        if (!finalFrame.isNull() && finalTree.valid) {
            const AiVisualReview vr = aiGateway->reviewVisualKeyframe(
                finalFrame, session.mainWindow.title, &finalTree, QStringLiteral("post_deep_crawl"), session.options().cancelFlag);
            if (vr.ok) res.visualFindings = vr.findings;
        }
    }

    res.ok = true;
    notify(100, QStringLiteral("登录后深度爬行完成：发现 %1 个控件/子项，自动编写 %2 条用例（本次实机执行 %3 条）")
                    .arg(res.totalControlsDiscovered)
                    .arg(res.authoredCases.size())
                    .arg(res.executedCases.size()));
    return res;
}

bool DeepUiCrawler::exportDiscoveredTreeJson(const DeepCrawlResult &result,
                                             const QString &outputPath,
                                             QString *errorOut) {
    if (errorOut) errorOut->clear();
    if (outputPath.trimmed().isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("Output path is empty");
        return false;
    }
    QDir().mkpath(QFileInfo(outputPath).absolutePath());
    QFile f(outputPath);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (errorOut) *errorOut = QStringLiteral("Cannot open discovered UI tree path: %1").arg(f.errorString());
        return false;
    }
    const QByteArray bytes = QJsonDocument(result.toTreeJson()).toJson(QJsonDocument::Indented);
    if (f.write(bytes) != bytes.size() || !f.flush()) {
        if (errorOut) *errorOut = QStringLiteral("Incomplete write to discovered UI tree: %1").arg(f.errorString());
        return false;
    }
    return true;
}

bool DeepUiCrawler::exportAuthoredCatalogJson(const QList<TestCaseSpec> &cases,
                                              const QString &baseProfileId,
                                              const QString &outputPath,
                                              QString *errorOut) {
    if (errorOut) errorOut->clear();
    if (outputPath.trimmed().isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("Output path is empty");
        return false;
    }
    QDir().mkpath(QFileInfo(outputPath).absolutePath());
    QJsonArray arr;
    for (const auto &c : cases) {
        QJsonObject co = c.toJson();
        co.insert(QStringLiteral("intensity"), QStringLiteral("LOW"));
        co.remove(QStringLiteral("stress_profile"));
        arr.append(co);
    }
    const QJsonObject root{
        {"schema_version", QStringLiteral("0.2")},
        {"profile_id", (baseProfileId.isEmpty() ? QStringLiteral("PROFILE_DYNAMIC") : baseProfileId) + QStringLiteral("_POST_LOGIN_CATALOG")},
        {"display_name", QStringLiteral("登录后深度控件树全量编排用例库（LOW 约束可回放）")},
        {"description", QStringLiteral("Automatically discovered & authored from live post-login UI hierarchy (buttons, tabs, menus, dropdown sub-items)")},
        {"default_lifecycle", QStringLiteral("GUI")},
        {"login_gate_hint", QStringLiteral("OPTIONAL")},
        {"authored_cases_count", arr.size()},
        {"cases", arr},
    };
    QFile f(outputPath);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (errorOut) *errorOut = QStringLiteral("Cannot open authored catalog path: %1").arg(f.errorString());
        return false;
    }
    const QByteArray bytes = QJsonDocument(root).toJson(QJsonDocument::Indented);
    if (f.write(bytes) != bytes.size() || !f.flush()) {
        if (errorOut) *errorOut = QStringLiteral("Incomplete write to authored catalog: %1").arg(f.errorString());
        return false;
    }
    return true;
}

} // namespace wv
