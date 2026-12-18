#include "spec/requirements_spec.h"
#include "util/qt_compat.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>

namespace wv {

namespace {

QJsonArray toJsonArr(const QStringList &list) {
    QJsonArray a;
    for (const QString &s : list) a.append(s);
    return a;
}

QStringList readStrArr(const QJsonObject &obj, const QString &key) {
    QStringList out;
    const QJsonValue v = obj.value(key);
    if (!v.isArray()) return out;
    for (const QJsonValue &item : v.toArray()) {
        if (item.isString()) {
            const QString t = item.toString().trimmed();
            if (!t.isEmpty()) out.append(t);
        }
    }
    return out;
}

QString sha256Hex(const QByteArray &data) {
    return QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex());
}

QString normalizeSlug(const QString &raw) {
    QString out;
    for (const QChar ch : raw.toLower()) {
        if (ch.isLetterOrNumber()) {
            out.append(ch);
        } else if (ch == QLatin1Char('-') || ch == QLatin1Char('_') || ch == QLatin1Char(' ')) {
            if (!out.isEmpty() && out.back() != QLatin1Char('_')) {
                out.append(QLatin1Char('_'));
            }
        }
    }
    while (out.endsWith(QLatin1Char('_'))) out.chop(1);
    return out;
}

Severity inferSeverityFromText(const QString &text, bool *inferredOut = nullptr) {
    const QString low = text.toLower();
    if (low.contains(QLatin1String("[p0]")) || low.contains(QLatin1String("p0:")) || low.contains(QLatin1String("p0 "))) {
        if (inferredOut) *inferredOut = false;
        return Severity::P0;
    }
    if (low.contains(QLatin1String("[p1]")) || low.contains(QLatin1String("p1:")) || low.contains(QLatin1String("p1 "))) {
        if (inferredOut) *inferredOut = false;
        return Severity::P1;
    }
    if (low.contains(QLatin1String("[p2]")) || low.contains(QLatin1String("p2:")) || low.contains(QLatin1String("p2 "))) {
        if (inferredOut) *inferredOut = false;
        return Severity::P2;
    }
    if (low.contains(QLatin1String("[p3]")) || low.contains(QLatin1String("p3:")) || low.contains(QLatin1String("p3 "))) {
        if (inferredOut) *inferredOut = false;
        return Severity::P3;
    }
    if (inferredOut) *inferredOut = true;
    if (low.contains(QStringLiteral("保存")) || low.contains(QStringLiteral("重开"))
        || low.contains(QStringLiteral("回读")) || low.contains(QStringLiteral("启动"))
        || low.contains(QStringLiteral("崩溃")) || low.contains(QLatin1String("save"))
        || low.contains(QLatin1String("reopen")) || low.contains(QLatin1String("roundtrip"))
        || low.contains(QLatin1String("stress"))) {
        return Severity::P0;
    }
    if (low.contains(QStringLiteral("导出")) || low.contains(QLatin1String("export"))
        || low.contains(QLatin1String("pdf"))) {
        return Severity::P2;
    }
    if (low.contains(QStringLiteral("外观")) || low.contains(QStringLiteral("图标"))
        || low.contains(QStringLiteral("间距")) || low.contains(QLatin1String("cosmetic"))) {
        return Severity::P3;
    }
    return Severity::P1;
}

CategoryId inferCategoryFromText(const QString &text) {
    const QString low = text.toLower();
    if (low.contains(QStringLiteral("压测")) || low.contains(QStringLiteral("压力"))
        || low.contains(QLatin1String("stress")) || low.contains(QLatin1String("burst"))) {
        return CategoryId::Stress;
    }
    if (low.contains(QStringLiteral("网络")) || low.contains(QStringLiteral("下载"))
        || low.contains(QLatin1String("http")) || low.contains(QLatin1String("download"))) {
        return CategoryId::Network;
    }
    if (low.contains(QStringLiteral("服务")) || low.contains(QStringLiteral("端口"))
        || low.contains(QLatin1String("daemon")) || low.contains(QLatin1String("service"))) {
        return CategoryId::Service;
    }
    if (low.contains(QStringLiteral("渲染")) || low.contains(QStringLiteral("画面"))
        || low.contains(QStringLiteral("缩放")) || low.contains(QStringLiteral("外观"))
        || low.contains(QLatin1String("render")) || low.contains(QLatin1String("resize"))) {
        return CategoryId::Render;
    }
    if (low.contains(QStringLiteral("启动")) || low.contains(QStringLiteral("退出"))
        || low.contains(QLatin1String("launch")) || low.contains(QLatin1String("exit"))) {
        return CategoryId::Lifecycle;
    }
    return CategoryId::Interaction;
}

QList<StepSpec> buildDraftStepsForRequirement(const ProductRequirement &req,
                                              const ActionRegistry *registry,
                                              QStringList *reqCapsOut,
                                              bool *isStressOut) {
    QList<StepSpec> steps;
    QStringList caps;
    if (isStressOut) *isStressOut = false;

    auto addCap = [&caps](const QString &c) {
        if (!caps.contains(c)) caps.append(c);
    };
    auto makeStep = [](const QString &id, const QString &action, QJsonObject params) {
        StepSpec s;
        s.id = id;
        s.action = action;
        params.insert(QStringLiteral("id"), id);
        params.insert(QStringLiteral("action"), action);
        s.params = params;
        return s;
    };

    const QString combined = (req.title + QLatin1Char(' ')
                              + req.operations.join(QLatin1Char(' ')) + QLatin1Char(' ')
                              + req.expectedObservableStates.join(QLatin1Char(' ')) + QLatin1Char(' ')
                              + req.suggestedActions.join(QLatin1Char(' '))).toLower();

    // If requirement explicitly lists registered actions, honor them first when valid.
    if (!req.suggestedActions.isEmpty()) {
        int idx = 1;
        bool hasAssertion = false;
        for (const QString &act : req.suggestedActions) {
            const ActionSpec *as = registry ? registry->find(act) : nullptr;
            if (registry && (!as || !as->implemented)) continue;
            QJsonObject p;
            p.insert(QStringLiteral("timeout_ms"), 5000);
            if (act == QLatin1String("capture_frame")) {
                p.insert(QStringLiteral("tag"), normalizeSlug(req.reqId));
                addCap(QStringLiteral("display_capture"));
            } else if (act == QLatin1String("assert_frame_not_blank")) {
                addCap(QStringLiteral("display_capture"));
                hasAssertion = true;
            } else if (act == QLatin1String("assert_window_responsive")) {
                addCap(QStringLiteral("window_match"));
                addCap(QStringLiteral("window_ping"));
                hasAssertion = true;
            } else if (act == QLatin1String("assert_menu_state")) {
                p.insert(QStringLiteral("expected"), QStringLiteral("open"));
                addCap(QStringLiteral("display_capture"));
                addCap(QStringLiteral("window_match"));
                hasAssertion = true;
            } else if (act == QLatin1String("assert_document_contains_token")) {
                p.insert(QStringLiteral("filename"), QStringLiteral("wv_roundtrip.docx"));
                p.insert(QStringLiteral("verify_ui_readback"), true);
                addCap(QStringLiteral("display_capture"));
                hasAssertion = true;
            } else if (act == QLatin1String("assert_exported_file_valid")) {
                p.insert(QStringLiteral("filename"), QStringLiteral("wv_export.pdf"));
                p.insert(QStringLiteral("format"), QStringLiteral("pdf"));
                hasAssertion = true;
            } else if (act == QLatin1String("stress_approved_controls")
                       || act == QLatin1String("stress_hotkey_burst")) {
                if (isStressOut) *isStressOut = true;
                addCap(QStringLiteral("process_monitor"));
                addCap(QStringLiteral("window_ping"));
                addCap(act == QLatin1String("stress_approved_controls") ? QStringLiteral("pointer")
                                                                        : QStringLiteral("keyboard"));
            } else if (act == QLatin1String("assert_business_process_alive")) {
                addCap(QStringLiteral("process_monitor"));
                hasAssertion = true;
            } else if (as) {
                if (as->isAssertion) hasAssertion = true;
                for (const QString &c : as->requiredCapabilities) addCap(c);
            }
            steps.append(makeStep(QStringLiteral("s%1").arg(idx++), act, p));
        }
        if (!steps.isEmpty()) {
            if (!hasAssertion) {
                addCap(QStringLiteral("display_capture"));
                steps.append(makeStep(QStringLiteral("s%1").arg(idx++),
                                      QStringLiteral("assert_frame_not_blank"),
                                      QJsonObject{{"timeout_ms", 3000}}));
            }
            if (reqCapsOut) *reqCapsOut = caps;
            return steps;
        }
    }

    // Domain-specific structured templates driven by documented operations & observable states
    if (combined.contains(QStringLiteral("重开")) || combined.contains(QStringLiteral("回读"))
        || combined.contains(QLatin1String("docx")) || combined.contains(QLatin1String("roundtrip"))) {
        caps = QStringList{QStringLiteral("window_match"), QStringLiteral("keyboard"), QStringLiteral("task_filesystem")};
        steps.append(makeStep(QStringLiteral("s1"), QStringLiteral("hotkey"),
                              QJsonObject{{"keys", QJsonArray{"Ctrl", "N"}}, {"timeout_ms", 5000}}));
        steps.append(makeStep(QStringLiteral("s2"), QStringLiteral("type_unique_token"),
                              QJsonObject{{"prefix", QStringLiteral("WineVerity中文验证-")},
                                          {"bind", QStringLiteral("doc_token")},
                                          {"timeout_ms", 5000}}));
        steps.append(makeStep(QStringLiteral("s3"), QStringLiteral("save_document_to_task_dir"),
                              QJsonObject{{"filename", QStringLiteral("wv_roundtrip.docx")}, {"timeout_ms", 15000}}));
        steps.append(makeStep(QStringLiteral("s4"), QStringLiteral("close_and_reopen_document"),
                              QJsonObject{{"filename", QStringLiteral("wv_roundtrip.docx")}, {"timeout_ms", 15000}}));
        steps.append(makeStep(QStringLiteral("s5"), QStringLiteral("assert_document_contains_token"),
                              QJsonObject{{"token_ref", QStringLiteral("doc_token")},
                                          {"filename", QStringLiteral("wv_roundtrip.docx")},
                                          {"verify_ui_readback", true},
                                          {"timeout_ms", 10000}}));
    } else if (combined.contains(QLatin1String("pdf")) || combined.contains(QStringLiteral("导出"))) {
        caps = QStringList{QStringLiteral("window_match"), QStringLiteral("keyboard"), QStringLiteral("task_filesystem")};
        steps.append(makeStep(QStringLiteral("s1"), QStringLiteral("export_secondary_format"),
                              QJsonObject{{"output_name", QStringLiteral("wv_export.pdf")},
                                          {"format", QStringLiteral("pdf")},
                                          {"timeout_ms", 20000}}));
        steps.append(makeStep(QStringLiteral("s2"), QStringLiteral("assert_file_nonempty"),
                              QJsonObject{{"filename", QStringLiteral("wv_export.pdf")},
                                          {"min_bytes", 128},
                                          {"timeout_ms", 5000}}));
    } else if (combined.contains(QStringLiteral("菜单")) || combined.contains(QLatin1String("menu"))) {
        caps = QStringList{QStringLiteral("display_capture"), QStringLiteral("window_match"), QStringLiteral("keyboard")};
        steps.append(makeStep(QStringLiteral("s1"), QStringLiteral("assert_menu_state"),
                              QJsonObject{{"expected", QStringLiteral("closed")},
                                          {"bind", QStringLiteral("before_menu")},
                                          {"timeout_ms", 2000}}));
        steps.append(makeStep(QStringLiteral("s2"), QStringLiteral("hotkey"),
                              QJsonObject{{"keys", QJsonArray{"Alt", "F"}}, {"timeout_ms", 3000}}));
        steps.append(makeStep(QStringLiteral("s3"), QStringLiteral("assert_menu_state"),
                              QJsonObject{{"expected", QStringLiteral("open")},
                                          {"baseline_ref", QStringLiteral("before_menu")},
                                          {"expected_menu_names", QJsonArray{QStringLiteral("File"), QStringLiteral("文件")}},
                                          {"timeout_ms", 3000}}));
        steps.append(makeStep(QStringLiteral("s4"), QStringLiteral("hotkey"),
                              QJsonObject{{"keys", QJsonArray{"Escape"}}, {"timeout_ms", 3000}}));
        steps.append(makeStep(QStringLiteral("s5"), QStringLiteral("assert_menu_state"),
                              QJsonObject{{"expected", QStringLiteral("closed")},
                                          {"baseline_ref", QStringLiteral("before_menu")},
                                          {"timeout_ms", 3000}}));
        steps.append(makeStep(QStringLiteral("s6"), QStringLiteral("assert_window_responsive"),
                              QJsonObject{{"allow_ui_roundtrip_fallback", true}, {"timeout_ms", 5000}}));
    } else if (req.category == CategoryId::Stress) {
        if (isStressOut) *isStressOut = true;
        if (combined.contains(QStringLiteral("按钮")) || combined.contains(QLatin1String("button"))
            || combined.contains(QLatin1String("control"))) {
            caps = QStringList{QStringLiteral("pointer"), QStringLiteral("process_monitor"), QStringLiteral("window_ping")};
            steps.append(makeStep(QStringLiteral("s1"), QStringLiteral("stress_approved_controls"),
                                  QJsonObject{{"timeout_ms", 10000}}));
        } else {
            caps = QStringList{QStringLiteral("keyboard"), QStringLiteral("process_monitor"), QStringLiteral("window_ping")};
            steps.append(makeStep(QStringLiteral("s1"), QStringLiteral("stress_hotkey_burst"),
                                  QJsonObject{{"timeout_ms", 10000}}));
        }
        steps.append(makeStep(QStringLiteral("s2"), QStringLiteral("assert_business_process_alive"),
                              QJsonObject{{"timeout_ms", 3000}}));
        steps.append(makeStep(QStringLiteral("s3"), QStringLiteral("assert_window_responsive"),
                              QJsonObject{{"timeout_ms", 5000}}));
    } else {
        caps = QStringList{QStringLiteral("display_capture"), QStringLiteral("window_match")};
        steps.append(makeStep(QStringLiteral("s1"), QStringLiteral("capture_frame"),
                              QJsonObject{{"tag", normalizeSlug(req.reqId)}, {"timeout_ms", 5000}}));
        steps.append(makeStep(QStringLiteral("s2"), QStringLiteral("assert_frame_not_blank"),
                              QJsonObject{{"timeout_ms", 3000}}));
    }

    if (reqCapsOut) *reqCapsOut = caps;
    return steps;
}

QString stripSeverityTag(const QString &raw) {
    static const QRegularExpression kSevPrefix(
        QStringLiteral("^\\s*\\[P[0-3]\\]\\s*"), QRegularExpression::CaseInsensitiveOption);
    QString s = raw.trimmed();
    s.remove(kSevPrefix);
    return s.trimmed();
}

QString reqMatchKey(const ProductRequirement &r) {
    const QString sec = stripSeverityTag(r.section).toLower();
    const QString tit = stripSeverityTag(r.title).toLower();
    if (sec.isEmpty() || sec == tit) return tit;
    return sec + QStringLiteral("::") + tit;
}

QString requirementSignature(const ProductRequirement &r) {
    QStringList vers = r.applicableVersions;
    vers.sort();
    QStringList pre = r.preconditions;
    pre.sort();
    return r.title.trimmed()
        + QLatin1Char('|') + vers.join(QLatin1Char(','))
        + QLatin1Char('|') + pre.join(QLatin1Char(','))
        + QLatin1Char('|') + toString(r.severity)
        + QLatin1Char('|') + toString(r.category)
        + QLatin1Char('|') + (r.required ? QStringLiteral("1") : QStringLiteral("0"))
        + QLatin1Char('|') + r.operations.join(QLatin1Char(';'))
        + QLatin1Char('|') + r.expectedObservableStates.join(QLatin1Char(';'))
        + QLatin1Char('|') + r.forbiddenActions.join(QLatin1Char(';'))
        + QLatin1Char('|') + r.suggestedActions.join(QLatin1Char(';'));
}

bool specMatchesTargetIdentity(const ProductRequirementsSpec &sp,
                               const AppManifest &manifest,
                               const CandidateEntry &entry) {
    const ProductIdentity ident = RequirementsSpecManager::detectProductIdentity(manifest, entry);
    const QString normApp = normalizeSlug(ident.appId);
    const QString normEntry = normalizeSlug(entry.entryId);
    const QString normExe = normalizeSlug(QFileInfo(entry.targetExeRel).completeBaseName());

    QSet<QString> allowedAppSlugs;
    allowedAppSlugs.insert(normalizeSlug(sp.appId));
    for (const QString &al : sp.appAliases) allowedAppSlugs.insert(normalizeSlug(al));
    allowedAppSlugs.remove(QString());

    QSet<QString> allowedEntrySlugs;
    allowedEntrySlugs.insert(normalizeSlug(sp.entryId));
    for (const QString &al : sp.entryAliases) allowedEntrySlugs.insert(normalizeSlug(al));
    allowedEntrySlugs.remove(QString());

    const bool appMatched = (!normApp.isEmpty() && allowedAppSlugs.contains(normApp))
                            || (!normExe.isEmpty() && allowedAppSlugs.contains(normExe));
    const bool entryMatched = (!normEntry.isEmpty() && allowedEntrySlugs.contains(normEntry))
                              || (!normExe.isEmpty() && allowedEntrySlugs.contains(normExe));
    return appMatched && entryMatched;
}

} // namespace

QString toString(VerificationBasis v) {
    switch (v) {
    case VerificationBasis::DocSpecified: return QStringLiteral("doc_specified");
    case VerificationBasis::WindowsVerified: return QStringLiteral("windows_verified");
    case VerificationBasis::InferredUnconfirmed: return QStringLiteral("inferred_unconfirmed");
    }
    return QStringLiteral("inferred_unconfirmed");
}

bool parseVerificationBasis(const QString &s, VerificationBasis *out) {
    const QString k = s.trimmed().toLower();
    if (k == QLatin1String("doc_specified")) {
        if (out) *out = VerificationBasis::DocSpecified;
        return true;
    }
    if (k == QLatin1String("windows_verified")) {
        if (out) *out = VerificationBasis::WindowsVerified;
        return true;
    }
    if (k == QLatin1String("inferred_unconfirmed")) {
        if (out) *out = VerificationBasis::InferredUnconfirmed;
        return true;
    }
    return false;
}

QString toString(ReviewStatus v) {
    switch (v) {
    case ReviewStatus::Confirmed: return QStringLiteral("confirmed");
    case ReviewStatus::PendingReview: return QStringLiteral("pending_review");
    case ReviewStatus::Conflict: return QStringLiteral("conflict");
    }
    return QStringLiteral("pending_review");
}

bool parseReviewStatus(const QString &s, ReviewStatus *out) {
    const QString k = s.trimmed().toLower();
    if (k == QLatin1String("confirmed")) {
        if (out) *out = ReviewStatus::Confirmed;
        return true;
    }
    if (k == QLatin1String("pending_review")) {
        if (out) *out = ReviewStatus::PendingReview;
        return true;
    }
    if (k == QLatin1String("conflict")) {
        if (out) *out = ReviewStatus::Conflict;
        return true;
    }
    return false;
}

QJsonObject ProductSourceRecord::toJson() const {
    return QJsonObject{
        {"source_id", sourceId},
        {"source_type", sourceType},
        {"location", location},
        {"section", section},
        {"content_sha256", contentSha256},
        {"excerpt", excerpt},
        {"captured_at_iso", capturedAtIso},
    };
}

bool ProductSourceRecord::fromJson(const QJsonObject &obj, ProductSourceRecord *out, QString *errOut) {
    if (out) *out = ProductSourceRecord{};
    if (errOut) errOut->clear();

    ProductSourceRecord r;
    r.sourceId = obj.value(QLatin1String("source_id")).toString().trimmed();
    r.sourceType = obj.value(QLatin1String("source_type")).toString(QStringLiteral("local_doc")).trimmed();
    r.location = obj.value(QLatin1String("location")).toString().trimmed();
    r.section = obj.value(QLatin1String("section")).toString().trimmed();
    r.contentSha256 = obj.value(QLatin1String("content_sha256")).toString().trimmed();
    r.excerpt = obj.value(QLatin1String("excerpt")).toString().trimmed();
    r.capturedAtIso = obj.value(QLatin1String("captured_at_iso")).toString().trimmed();

    if (r.sourceId.isEmpty() || r.location.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Source record requires non-empty source_id and location");
        return false;
    }
    if (out) *out = r;
    return true;
}

QJsonObject ProductRequirement::toJson() const {
    return QJsonObject{
        {"req_id", reqId},
        {"title", title},
        {"applicable_versions", toJsonArr(applicableVersions)},
        {"source_id", sourceId},
        {"section", section},
        {"source_excerpt", sourceExcerpt},
        {"verification_basis", toString(verificationBasis)},
        {"review_status", toString(reviewStatus)},
        {"review_note", reviewNote},
        {"category_id", toString(category)},
        {"severity", toString(severity)},
        {"required", required},
        {"preconditions", toJsonArr(preconditions)},
        {"operations", toJsonArr(operations)},
        {"expected_observable_states", toJsonArr(expectedObservableStates)},
        {"forbidden_actions", toJsonArr(forbiddenActions)},
        {"mapped_case_ids", toJsonArr(mappedCaseIds)},
        {"suggested_actions", toJsonArr(suggestedActions)},
    };
}

bool ProductRequirement::fromJson(const QJsonObject &obj, ProductRequirement *out, QString *errOut) {
    if (out) *out = ProductRequirement{};
    if (errOut) errOut->clear();

    ProductRequirement r;
    r.reqId = obj.value(QLatin1String("req_id")).toString().trimmed();
    r.title = obj.value(QLatin1String("title")).toString().trimmed();
    r.applicableVersions = readStrArr(obj, QStringLiteral("applicable_versions"));
    if (r.applicableVersions.isEmpty()) r.applicableVersions.append(QStringLiteral("*"));
    r.sourceId = obj.value(QLatin1String("source_id")).toString().trimmed();
    r.section = obj.value(QLatin1String("section")).toString().trimmed();
    r.sourceExcerpt = obj.value(QLatin1String("source_excerpt")).toString().trimmed();
    r.reviewNote = obj.value(QLatin1String("review_note")).toString().trimmed();

    const QString vbStr = obj.value(QLatin1String("verification_basis")).toString(QStringLiteral("doc_specified"));
    if (!parseVerificationBasis(vbStr, &r.verificationBasis)) {
        if (errOut) *errOut = QStringLiteral("Invalid verification_basis '%1' on %2").arg(vbStr, r.reqId);
        return false;
    }
    const QString rsStr = obj.value(QLatin1String("review_status")).toString(QStringLiteral("pending_review"));
    if (!parseReviewStatus(rsStr, &r.reviewStatus)) {
        if (errOut) *errOut = QStringLiteral("Invalid review_status '%1' on %2").arg(rsStr, r.reqId);
        return false;
    }
    const QString catStr = obj.value(QLatin1String("category_id")).toString(QStringLiteral("CAT_INTERACTION"));
    if (!parseCategoryId(catStr, &r.category)) {
        if (errOut) *errOut = QStringLiteral("Invalid category_id '%1' on %2").arg(catStr, r.reqId);
        return false;
    }
    const QString sevStr = obj.value(QLatin1String("severity")).toString(QStringLiteral("P1"));
    if (!parseSeverity(sevStr, &r.severity)) {
        if (errOut) *errOut = QStringLiteral("Invalid severity '%1' on %2").arg(sevStr, r.reqId);
        return false;
    }

    r.required = obj.value(QLatin1String("required")).toBool(r.severity == Severity::P0 || r.severity == Severity::P1);
    r.preconditions = readStrArr(obj, QStringLiteral("preconditions"));
    r.operations = readStrArr(obj, QStringLiteral("operations"));
    r.expectedObservableStates = readStrArr(obj, QStringLiteral("expected_observable_states"));
    r.forbiddenActions = readStrArr(obj, QStringLiteral("forbidden_actions"));
    r.mappedCaseIds = readStrArr(obj, QStringLiteral("mapped_case_ids"));
    r.suggestedActions = readStrArr(obj, QStringLiteral("suggested_actions"));

    if (r.reqId.isEmpty() || r.title.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Requirement requires non-empty req_id and title");
        return false;
    }
    if (out) *out = r;
    return true;
}

QJsonObject ProductRequirementsSpec::toJson() const {
    QJsonArray srcArr;
    for (const auto &s : sources) srcArr.append(s.toJson());
    QJsonArray reqArr;
    for (const auto &r : requirements) reqArr.append(r.toJson());
    QJsonObject obj{
        {"schema_version", schemaVersion},
        {"artifact_type", QStringLiteral("product_requirements")},
        {"app_id", appId},
        {"entry_id", entryId},
        {"product_name", productName},
        {"product_version", productVersion},
        {"edition", edition},
        {"language", language},
        {"arch", arch},
        {"target_profile_id", targetProfileId},
        {"sources", srcArr},
        {"requirements", reqArr},
    };
    if (!appAliases.isEmpty()) obj.insert(QStringLiteral("app_aliases"), toJsonArr(appAliases));
    if (!entryAliases.isEmpty()) obj.insert(QStringLiteral("entry_aliases"), toJsonArr(entryAliases));
    return obj;
}

bool ProductRequirementsSpec::fromJson(const QJsonObject &obj,
                                       ProductRequirementsSpec *out,
                                       QString *errOut) {
    if (out) *out = ProductRequirementsSpec{};
    if (errOut) errOut->clear();

    ProductRequirementsSpec sp;
    sp.schemaVersion = obj.value(QLatin1String("schema_version")).toString(QStringLiteral("0.2"));
    sp.appId = obj.value(QLatin1String("app_id")).toString().trimmed();
    sp.appAliases = readStrArr(obj, QStringLiteral("app_aliases"));
    sp.entryId = obj.value(QLatin1String("entry_id")).toString().trimmed();
    sp.entryAliases = readStrArr(obj, QStringLiteral("entry_aliases"));
    sp.productName = obj.value(QLatin1String("product_name")).toString().trimmed();
    sp.productVersion = obj.value(QLatin1String("product_version")).toString().trimmed();
    sp.edition = obj.value(QLatin1String("edition")).toString().trimmed();
    sp.language = obj.value(QLatin1String("language")).toString().trimmed();
    sp.arch = obj.value(QLatin1String("arch")).toString().trimmed();
    sp.targetProfileId = obj.value(QLatin1String("target_profile_id")).toString().trimmed();

    if (sp.appId.isEmpty() || sp.entryId.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("requirements.json requires non-empty app_id and entry_id");
        return false;
    }

    const QJsonArray srcArr = obj.value(QLatin1String("sources")).toArray();
    for (const QJsonValue &v : srcArr) {
        if (!v.isObject()) continue;
        ProductSourceRecord rec;
        QString e;
        if (!ProductSourceRecord::fromJson(v.toObject(), &rec, &e)) {
            if (errOut) *errOut = e;
            return false;
        }
        sp.sources.append(rec);
    }

    const QJsonArray reqArr = obj.value(QLatin1String("requirements")).toArray();
    for (const QJsonValue &v : reqArr) {
        if (!v.isObject()) continue;
        ProductRequirement req;
        QString e;
        if (!ProductRequirement::fromJson(v.toObject(), &req, &e)) {
            if (errOut) *errOut = e;
            return false;
        }
        sp.requirements.append(req);
    }

    if (out) *out = sp;
    return true;
}

QJsonObject ProductIdentity::toJson() const {
    return QJsonObject{
        {"app_id", appId},
        {"entry_id", entryId},
        {"product_name", productName},
        {"product_version", productVersion},
        {"edition", edition},
        {"language", language},
        {"arch", arch},
    };
}

QJsonObject RequirementCoverageSummary::toJson() const {
    return QJsonObject{
        {"spec_loaded", specLoaded},
        {"spec_path", specPath},
        {"spec_sha256", specSha256},
        {"detected_identity", detectedIdentity.toJson()},
        {"spec_version", specVersion},
        {"product_identity_matched", productIdentityMatched},
        {"identity_mismatch_reason", identityMismatchReason},
        {"product_version_matched", productVersionMatched},
        {"version_mismatch_reason", versionMismatchReason},
        {"total_requirements", totalRequirements},
        {"applicable_requirements", applicableRequirements},
        {"planned_linked_ids", toJsonArr(plannedLinkedIds)},
        {"executed_passed_ids", toJsonArr(executedPassedIds)},
        {"confirmed_covered_ids", toJsonArr(confirmedCoveredIds)},
        {"confirmed_uncovered_ids", toJsonArr(confirmedUncoveredIds)},
        {"pending_review_ids", toJsonArr(pendingReviewIds)},
        {"conflict_ids", toJsonArr(conflictIds)},
        {"inferred_unconfirmed_ids", toJsonArr(inferredUnconfirmedIds)},
        {"doc_specified_ids", toJsonArr(docSpecifiedIds)},
        {"windows_verified_ids", toJsonArr(windowsVerifiedIds)},
        {"source_drift_warnings", toJsonArr(sourceDriftWarnings)},
        {"uncovered_business_scope", toJsonArr(uncoveredBusinessScope)},
        {"affected_by_change_ids", toJsonArr(affectedByChangeIds)},
        {"warnings", toJsonArr(warnings)},
    };
}

bool RequirementsSpecManager::loadFromFile(const QString &filePath,
                                           ProductRequirementsSpec *specOut,
                                           QString *errorOut) {
    if (specOut) *specOut = ProductRequirementsSpec{};
    if (errorOut) errorOut->clear();

    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly)) {
        if (errorOut) *errorOut = QStringLiteral("Cannot open requirements spec: %1").arg(filePath);
        return false;
    }
    const QByteArray raw = f.readAll();
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(raw, &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
        if (errorOut) {
            *errorOut = QStringLiteral("Invalid JSON in requirements spec '%1': %2")
                            .arg(filePath, pe.errorString());
        }
        return false;
    }

    ProductRequirementsSpec sp;
    if (!ProductRequirementsSpec::fromJson(doc.object(), &sp, errorOut)) {
        return false;
    }
    sp.filePath = QFileInfo(filePath).absoluteFilePath();
    sp.specSha256 = sha256Hex(raw);

    QStringList valErrs;
    if (!validate(sp, &valErrs)) {
        if (errorOut) *errorOut = valErrs.join(QStringLiteral("; "));
        return false;
    }

    if (specOut) *specOut = sp;
    return true;
}

bool RequirementsSpecManager::saveToFile(const QString &filePath,
                                         const ProductRequirementsSpec &spec,
                                         QString *errorOut) {
    if (errorOut) errorOut->clear();

    QStringList valErrs;
    if (!validate(spec, &valErrs)) {
        if (errorOut) *errorOut = valErrs.join(QStringLiteral("; "));
        return false;
    }

    const QFileInfo fi(filePath);
    if (!QDir().mkpath(fi.absolutePath())) {
        if (errorOut) *errorOut = QStringLiteral("Failed to create parent directory: %1").arg(fi.absolutePath());
        return false;
    }
    QFile f(filePath);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (errorOut) *errorOut = QStringLiteral("Cannot write requirements spec: %1").arg(filePath);
        return false;
    }
    const QByteArray payload = QJsonDocument(spec.toJson()).toJson(QJsonDocument::Indented);
    if (f.write(payload) != payload.size()) {
        if (errorOut) *errorOut = QStringLiteral("Short write saving requirements spec: %1").arg(filePath);
        return false;
    }
    return true;
}

bool RequirementsSpecManager::validate(const ProductRequirementsSpec &spec, QStringList *errorsOut) {
    QStringList errs;
    if (spec.appId.isEmpty()) errs.append(QStringLiteral("Missing app_id"));
    if (spec.entryId.isEmpty()) errs.append(QStringLiteral("Missing entry_id"));

    QSet<QString> sourceIds;
    for (const auto &s : spec.sources) {
        if (s.sourceId.isEmpty()) errs.append(QStringLiteral("Empty source_id in sources[]"));
        if (sourceIds.contains(s.sourceId)) {
            errs.append(QStringLiteral("Duplicate source_id '%1'").arg(s.sourceId));
        }
        sourceIds.insert(s.sourceId);
    }

    QSet<QString> reqIds;
    for (const auto &r : spec.requirements) {
        if (reqIds.contains(r.reqId)) {
            errs.append(QStringLiteral("Duplicate req_id '%1'").arg(r.reqId));
        }
        reqIds.insert(r.reqId);
        if (!r.sourceId.isEmpty() && !sourceIds.contains(r.sourceId)) {
            errs.append(QStringLiteral("Requirement '%1' references unknown source_id '%2'")
                            .arg(r.reqId, r.sourceId));
        }
        // An inferred_unconfirmed requirement MUST NOT be marked confirmed without doc or Windows verification
        if (r.verificationBasis == VerificationBasis::InferredUnconfirmed
            && r.reviewStatus == ReviewStatus::Confirmed) {
            errs.append(QStringLiteral("Requirement '%1' has verification_basis=inferred_unconfirmed but review_status=confirmed")
                            .arg(r.reqId));
        }
        if (r.expectedObservableStates.isEmpty()) {
            errs.append(QStringLiteral("Requirement '%1' must declare at least one expected_observable_state")
                            .arg(r.reqId));
        }
    }

    if (errorsOut) *errorsOut = errs;
    return errs.isEmpty();
}

ProductIdentity RequirementsSpecManager::detectProductIdentity(const AppManifest &manifest,
                                                               const CandidateEntry &entry) {
    ProductIdentity id;
    id.entryId = entry.entryId;
    id.appId = !manifest.debPackage.isEmpty() ? manifest.debPackage
             : (!entry.packageName.isEmpty() ? entry.packageName : entry.entryId);
    id.productName = !entry.pe.productName.isEmpty() ? entry.pe.productName
                   : (!entry.registry.displayName.isEmpty() ? entry.registry.displayName
                   : (!entry.displayName.isEmpty() ? entry.displayName : id.appId));
    id.productVersion = !entry.pe.productVersion.isEmpty() ? entry.pe.productVersion
                      : (!entry.registry.displayVersion.isEmpty() ? entry.registry.displayVersion
                      : manifest.debVersion);
    id.arch = !entry.pe.machine.isEmpty() ? entry.pe.machine
            : (!manifest.debArchitecture.isEmpty() ? manifest.debArchitecture : QStringLiteral("unknown"));

    const QString nameLow = (id.productName + QLatin1Char(' ') + entry.displayName + QLatin1Char(' ') + manifest.debPackage).toLower();
    if (nameLow.contains(QLatin1String("pro")) || nameLow.contains(QStringLiteral("专业"))) {
        id.edition = QStringLiteral("professional");
    } else if (nameLow.contains(QLatin1String("personal")) || nameLow.contains(QStringLiteral("个人"))) {
        id.edition = QStringLiteral("personal");
    } else {
        id.edition = QStringLiteral("standard");
    }

    bool hasCjk = false;
    for (const QChar ch : id.productName + entry.displayName) {
        if (ch.unicode() >= 0x4E00 && ch.unicode() <= 0x9FFF) {
            hasCjk = true;
            break;
        }
    }
    id.language = hasCjk ? QStringLiteral("zh-CN") : QStringLiteral("en-US");
    return id;
}

bool RequirementsSpecManager::versionMatchesPattern(const QString &detectedVersion,
                                                    const QString &pattern) {
    const QString pat = pattern.trimmed();
    if (pat.isEmpty() || pat == QLatin1String("*")) return true;
    const QString det = detectedVersion.trimmed();
    if (det.isEmpty()) return false;
    if (pat == det) return true;
    if (pat.endsWith(QLatin1Char('*'))) {
        const QString prefix = pat.left(pat.size() - 1);
        return det.startsWith(prefix, Qt::CaseInsensitive);
    }
    return false;
}

bool RequirementsSpecManager::isRequirementApplicable(const ProductRequirement &req,
                                                      const QString &detectedVersion) {
    if (req.applicableVersions.isEmpty()) return true;
    for (const QString &pat : req.applicableVersions) {
        if (versionMatchesPattern(detectedVersion, pat)) return true;
    }
    return false;
}

QString RequirementsSpecManager::discoverForEntry(const QString &profilesDir,
                                                  const AppManifest &manifest,
                                                  const CandidateEntry &entry,
                                                  const QString &profileId) {
    const QString appsRoot = profilesDir + QStringLiteral("/apps");
    if (!QFileInfo(appsRoot).isDir()) return {};

    const ProductIdentity ident = detectProductIdentity(manifest, entry);
    const QString normApp = normalizeSlug(ident.appId);
    const QString normEntry = normalizeSlug(entry.entryId);

    QString bestPath;
    int bestScore = 0;

    QDirIterator it(appsRoot, QStringList{QStringLiteral("requirements.json")},
                    QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString p = it.next();
        ProductRequirementsSpec sp;
        QString err;
        if (!loadFromFile(p, &sp, &err)) continue;

        // R8: Auto-discovery MUST positively verify BOTH product identity AND entry identity!
        // A generic profile_id match alone MUST NEVER attach another product's requirements.json!
        if (!specMatchesTargetIdentity(sp, manifest, entry)) {
            continue;
        }

        int score = 60;
        if (normalizeSlug(sp.appId) == normApp) score += 20;
        if (normalizeSlug(sp.entryId) == normEntry) score += 20;
        if (!profileId.isEmpty() && sp.targetProfileId == profileId) score += 10;

        if (score > bestScore) {
            bestScore = score;
            bestPath = p;
        }
    }
    return bestPath;
}

bool RequirementsSpecManager::extractFromProductDoc(const QString &docPath,
                                                    const QString &appId,
                                                    const QString &entryId,
                                                    const QString &productName,
                                                    const QString &targetProfileId,
                                                    const QString &edition,
                                                    const QString &language,
                                                    const QString &arch,
                                                    ProductRequirementsSpec *specOut,
                                                    QString *errorOut) {
    if (specOut) *specOut = ProductRequirementsSpec{};
    if (errorOut) errorOut->clear();

    QFile f(docPath);
    if (!f.open(QIODevice::ReadOnly)) {
        if (errorOut) *errorOut = QStringLiteral("Cannot open product doc: %1").arg(docPath);
        return false;
    }
    const QByteArray raw = f.readAll();
    const QString text = QString::fromUtf8(raw);
    const QString docSha = sha256Hex(raw);

    ProductRequirementsSpec sp;
    sp.appId = appId.trimmed();
    sp.entryId = entryId.trimmed();
    sp.productName = productName.trimmed().isEmpty() ? sp.appId : productName.trimmed();
    sp.targetProfileId = targetProfileId.trimmed();
    sp.edition = edition.trimmed().isEmpty() ? QStringLiteral("standard") : edition.trimmed();
    sp.language = language.trimmed().isEmpty() ? QStringLiteral("zh-CN") : language.trimmed();
    sp.arch = arch.trimmed().isEmpty() ? QStringLiteral("i386") : arch.trimmed();

    // Detect product version from document header ("Version: 12.1.0" / "版本: 12.1.0" / "v12.1.0")
    static const QRegularExpression kVerRe(
        QStringLiteral("(?:version|版本)\\s*[:：=]\\s*([0-9]+(?:\\.[0-9]+){1,3}(?:-[A-Za-z0-9_.-]+)?)|\\bv([0-9]+\\.[0-9]+(?:\\.[0-9]+){0,2})\\b"),
        QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch vm = kVerRe.match(text);
    if (vm.hasMatch()) {
        sp.productVersion = !vm.captured(1).isEmpty() ? vm.captured(1) : vm.captured(2);
    } else {
        sp.productVersion = QStringLiteral("unknown");
    }

    ProductSourceRecord src;
    src.sourceId = QStringLiteral("SRC-DOC-1");
    src.sourceType = QStringLiteral("local_doc");
    src.location = QFileInfo(docPath).absoluteFilePath();
    src.section = QStringLiteral("full_document");
    src.contentSha256 = docSha;
    src.excerpt = text.left(240).simplified();
    src.capturedAtIso = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
    sp.sources.append(src);

    // Parse sections (## Heading) and structured bullet requirements
    QString currentSection = QStringLiteral("Overview");
    ProductRequirement currentReq;
    bool hasCurrentReq = false;
    int reqSeq = 1;
    const QString prefixSlug = normalizeSlug(sp.appId).toUpper().replace(QLatin1Char('_'), QLatin1Char('-'));
    const QString reqPrefix = prefixSlug.isEmpty() ? QStringLiteral("APP") : prefixSlug;

    auto flushCurrent = [&]() {
        if (!hasCurrentReq) return;
        if (currentReq.expectedObservableStates.isEmpty()) {
            // No explicit observable state in doc -> mark as inferred_unconfirmed + pending_review!
            currentReq.expectedObservableStates.append(
                QStringLiteral("Inferred observable completion for: %1 (requires Windows or doc confirmation)")
                    .arg(currentReq.title));
            currentReq.verificationBasis = VerificationBasis::InferredUnconfirmed;
            currentReq.reviewStatus = ReviewStatus::PendingReview;
            currentReq.reviewNote = QStringLiteral("Observable acceptance criteria missing in source doc; requires confirmation");
        }
        if (currentReq.applicableVersions.isEmpty()) {
            currentReq.applicableVersions.append(sp.productVersion == QLatin1String("unknown")
                                                     ? QStringLiteral("*")
                                                     : sp.productVersion);
        }
        sp.requirements.append(currentReq);
        currentReq = ProductRequirement{};
        hasCurrentReq = false;
    };

    const QStringList lines = text.split(QLatin1Char('\n'));
    for (const QString &rawLine : lines) {
        const QString line = rawLine.trimmed();
        if (line.isEmpty()) continue;

        if (line.startsWith(QLatin1String("## ")) || line.startsWith(QLatin1String("### "))) {
            flushCurrent();
            currentSection = line.mid(line.indexOf(QLatin1Char(' ')) + 1).trimmed();

            // Treat level-3 headings or explicit feature/requirement headings as requirement blocks
            if (line.startsWith(QLatin1String("### "))
                || currentSection.contains(QLatin1String("[P0]"), Qt::CaseInsensitive)
                || currentSection.contains(QLatin1String("[P1]"), Qt::CaseInsensitive)
                || currentSection.contains(QLatin1String("[P2]"), Qt::CaseInsensitive)
                || currentSection.contains(QLatin1String("[P3]"), Qt::CaseInsensitive)) {
                currentReq = ProductRequirement{};
                currentReq.reqId = QStringLiteral("REQ-%1-%2").arg(reqPrefix).arg(reqSeq++, 3, 10, QLatin1Char('0'));
                currentReq.title = currentSection;
                currentReq.sourceId = src.sourceId;
                currentReq.section = currentSection;
                currentReq.sourceExcerpt = currentSection;
                bool inferredSev = false;
                currentReq.severity = inferSeverityFromText(currentSection, &inferredSev);
                currentReq.category = inferCategoryFromText(currentSection);
                currentReq.required = (currentReq.severity == Severity::P0 || currentReq.severity == Severity::P1);
                currentReq.verificationBasis = VerificationBasis::DocSpecified;
                currentReq.reviewStatus = ReviewStatus::PendingReview;
                hasCurrentReq = true;
            }
            continue;
        }

        // Structured fields inside a requirement block
        auto extractField = [&](const QStringList &keys, QString *valOut) -> bool {
            QString cleaned = line;
            if (cleaned.startsWith(QLatin1String("- ")) || cleaned.startsWith(QLatin1String("* "))) {
                cleaned = cleaned.mid(2).trimmed();
            }
            for (const QString &k : keys) {
                if (cleaned.startsWith(k + QLatin1Char(':'), Qt::CaseInsensitive)
                    || cleaned.startsWith(k + QStringLiteral("："), Qt::CaseInsensitive)) {
                    const int sep = cleaned.indexOf(QRegularExpression(QStringLiteral("[:：]")));
                    if (valOut) *valOut = cleaned.mid(sep + 1).trimmed();
                    return true;
                }
            }
            return false;
        };

        QString fieldVal;
        if (hasCurrentReq && extractField({QStringLiteral("操作"), QStringLiteral("Operation"), QStringLiteral("Operations"), QStringLiteral("步骤")}, &fieldVal)) {
            if (!fieldVal.isEmpty()) currentReq.operations.append(fieldVal);
            continue;
        }
        if (hasCurrentReq && extractField({QStringLiteral("预期"), QStringLiteral("Expected"), QStringLiteral("验收"), QStringLiteral("可观察结果")}, &fieldVal)) {
            if (!fieldVal.isEmpty()) currentReq.expectedObservableStates.append(fieldVal);
            continue;
        }
        if (hasCurrentReq && extractField({QStringLiteral("前置"), QStringLiteral("Precondition"), QStringLiteral("Preconditions")}, &fieldVal)) {
            for (const QString &p : fieldVal.split(QRegularExpression(QStringLiteral("[,，;]")), wv::kSkipEmptyParts)) {
                currentReq.preconditions.append(p.trimmed());
            }
            continue;
        }
        if (hasCurrentReq && extractField({QStringLiteral("禁止"), QStringLiteral("Forbidden"), QStringLiteral("禁止动作")}, &fieldVal)) {
            if (!fieldVal.isEmpty()) currentReq.forbiddenActions.append(fieldVal);
            continue;
        }
        if (hasCurrentReq && extractField({QStringLiteral("适用版本"), QStringLiteral("ApplicableVersions"), QStringLiteral("Versions")}, &fieldVal)) {
            currentReq.applicableVersions.clear();
            for (const QString &v : fieldVal.split(QRegularExpression(QStringLiteral("[,，;]")), wv::kSkipEmptyParts)) {
                currentReq.applicableVersions.append(v.trimmed());
            }
            continue;
        }
        if (hasCurrentReq && extractField({QStringLiteral("依据"), QStringLiteral("Basis")}, &fieldVal)) {
            VerificationBasis vb;
            if (parseVerificationBasis(fieldVal, &vb)) {
                currentReq.verificationBasis = vb;
            }
            continue;
        }
        if (hasCurrentReq && extractField({QStringLiteral("建议动作"), QStringLiteral("Actions")}, &fieldVal)) {
            for (const QString &a : fieldVal.split(QRegularExpression(QStringLiteral("[,，;]")), wv::kSkipEmptyParts)) {
                currentReq.suggestedActions.append(a.trimmed());
            }
            continue;
        }

        // Top-level bullet requirement directly under a `##` section (when not inside a `###` block)
        if (!hasCurrentReq && (line.startsWith(QLatin1String("- ")) || line.startsWith(QLatin1String("* ")))) {
            const QString body = line.mid(2).trimmed();
            if (body.size() < 4) continue;
            // Skip metadata bullets like "- Version: 1.0"
            if (body.startsWith(QLatin1String("Version:"), Qt::CaseInsensitive)
                || body.startsWith(QStringLiteral("版本:"))) {
                continue;
            }
            ProductRequirement r;
            r.reqId = QStringLiteral("REQ-%1-%2").arg(reqPrefix).arg(reqSeq++, 3, 10, QLatin1Char('0'));
            r.title = body.left(96);
            r.sourceId = src.sourceId;
            r.section = currentSection;
            r.sourceExcerpt = body;
            bool inferredSev = false;
            r.severity = inferSeverityFromText(body, &inferredSev);
            r.category = inferCategoryFromText(body + QLatin1Char(' ') + currentSection);
            r.required = (r.severity == Severity::P0 || r.severity == Severity::P1);
            r.operations.append(body);
            if (body.contains(QStringLiteral("应")) || body.contains(QStringLiteral("必须"))
                || body.contains(QLatin1String("must"), Qt::CaseInsensitive)
                || body.contains(QLatin1String("should"), Qt::CaseInsensitive)) {
                r.expectedObservableStates.append(body);
                r.verificationBasis = VerificationBasis::DocSpecified;
            } else {
                r.expectedObservableStates.append(
                    QStringLiteral("Inferred expected state from bullet: %1").arg(body));
                r.verificationBasis = VerificationBasis::InferredUnconfirmed;
                r.reviewNote = QStringLiteral("Bullet lacks explicit acceptance assertion; confirm before freezing");
            }
            r.reviewStatus = ReviewStatus::PendingReview;
            r.applicableVersions.append(sp.productVersion == QLatin1String("unknown")
                                            ? QStringLiteral("*")
                                            : sp.productVersion);
            sp.requirements.append(r);
        }
    }
    flushCurrent();

    if (sp.requirements.isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("No extractable feature requirements found in '%1'").arg(docPath);
        return false;
    }

    sp.specSha256 = sha256Hex(QJsonDocument(sp.toJson()).toJson(QJsonDocument::Compact));
    if (specOut) *specOut = sp;
    return true;
}

bool RequirementsSpecManager::detectDocOrVersionChanges(const ProductRequirementsSpec &existing,
                                                        const QString &updatedDocPath,
                                                        const QString &newDetectedVersion,
                                                        ProductRequirementsSpec *updatedOut,
                                                        QStringList *affectedReqIdsOut,
                                                        QString *errorOut) {
    if (updatedOut) *updatedOut = existing;
    if (affectedReqIdsOut) affectedReqIdsOut->clear();
    if (errorOut) errorOut->clear();

    ProductRequirementsSpec updated = existing;
    QSet<QString> affected;

    // 1. Check version applicability changes: ONLY mark requirements whose version pattern
    //    does NOT cover newDetectedVersion (or whose spec version changed AND are version-pinned).
    const QString newVer = newDetectedVersion.trimmed();
    if (!newVer.isEmpty() && newVer != existing.productVersion) {
        updated.productVersion = newVer;
        for (ProductRequirement &req : updated.requirements) {
            if (!isRequirementApplicable(req, newVer)) {
                req.reviewStatus = ReviewStatus::PendingReview;
                req.reviewNote = QStringLiteral("Product version changed (%1 -> %2) outside applicable_versions [%3]; re-verify requirement")
                                     .arg(existing.productVersion, newVer, req.applicableVersions.join(QStringLiteral(", ")));
                affected.insert(req.reqId);
            }
        }
    }

    // 2. Check updated document content hash & full-field requirement diff so unchanged items stay confirmed,
    //    changes to preconditions/applicable_versions/severity/operations/expected/forbidden mark pending_review,
    //    and newly added requirements enter pending_review! (R8)
    if (!updatedDocPath.isEmpty()) {
        ProductRequirementsSpec parsedNew;
        QString parseErr;
        if (!extractFromProductDoc(updatedDocPath, existing.appId, existing.entryId,
                                   existing.productName, existing.targetProfileId,
                                   existing.edition, existing.language, existing.arch,
                                   &parsedNew, &parseErr)) {
            if (errorOut) *errorOut = parseErr;
            return false;
        }
        const QString newDocSha = parsedNew.sources.isEmpty() ? QString() : parsedNew.sources.first().contentSha256;
        QHash<QString, ProductRequirement> newReqByKey;
        for (const auto &nr : parsedNew.requirements) {
            newReqByKey.insert(reqMatchKey(nr), nr);
        }

        // Compare source SHA-256 and track which local_doc source(s) changed
        QSet<QString> changedSourceIds;
        QString primaryLocalSourceId;
        bool hadLocalDocSource = false;
        for (ProductSourceRecord &src : updated.sources) {
            if (src.sourceType == QLatin1String("local_doc")) {
                hadLocalDocSource = true;
                if (primaryLocalSourceId.isEmpty()) primaryLocalSourceId = src.sourceId;
                if (!newDocSha.isEmpty() && src.contentSha256 != newDocSha) {
                    src.contentSha256 = newDocSha;
                    src.location = QFileInfo(updatedDocPath).absoluteFilePath();
                    src.capturedAtIso = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
                    changedSourceIds.insert(src.sourceId);
                }
            }
        }
        if (!hadLocalDocSource && !parsedNew.sources.isEmpty()) {
            updated.sources.append(parsedNew.sources.first());
            primaryLocalSourceId = parsedNew.sources.first().sourceId;
            changedSourceIds.insert(primaryLocalSourceId);
        }

        if (!changedSourceIds.isEmpty()) {
            QSet<QString> existingKeys;
            QSet<QString> usedReqIds;
            int maxSeqNum = 0;
            static const QRegularExpression kSeqRe(QStringLiteral("(\\d+)$"));
            for (const ProductRequirement &r : updated.requirements) {
                usedReqIds.insert(r.reqId);
                const QRegularExpressionMatch sm = kSeqRe.match(r.reqId);
                if (sm.hasMatch()) {
                    maxSeqNum = std::max(maxSeqNum, sm.captured(1).toInt());
                }
            }

            for (ProductRequirement &req : updated.requirements) {
                if (!req.sourceId.isEmpty() && !changedSourceIds.contains(req.sourceId)) {
                    continue;
                }
                const QString key = reqMatchKey(req);
                existingKeys.insert(key);
                const auto it = newReqByKey.constFind(key);
                const bool sectionPresent = (it != newReqByKey.constEnd());
                const bool sectionChanged = !sectionPresent || (requirementSignature(it.value()) != requirementSignature(req));
                if (sectionChanged) {
                    if (sectionPresent) {
                        const ProductRequirement &nr = it.value();
                        req.title = nr.title;
                        req.section = nr.section;
                        req.sourceExcerpt = nr.sourceExcerpt;
                        req.applicableVersions = nr.applicableVersions;
                        req.preconditions = nr.preconditions;
                        req.severity = nr.severity;
                        req.category = nr.category;
                        req.required = nr.required;
                        req.operations = nr.operations;
                        req.expectedObservableStates = nr.expectedObservableStates;
                        req.forbiddenActions = nr.forbiddenActions;
                        req.suggestedActions = nr.suggestedActions;
                        req.verificationBasis = nr.verificationBasis;
                    }
                    req.reviewStatus = ReviewStatus::PendingReview;
                    req.reviewNote = sectionPresent
                        ? QStringLiteral("Source doc section '%1' changed (sha256=%2); review required")
                              .arg(req.section, newDocSha.left(12))
                        : QStringLiteral("Source doc section '%1' removed or renamed (sha256=%2); review required")
                              .arg(req.section, newDocSha.left(12));
                    affected.insert(req.reqId);
                }
            }

            // Append newly added requirements from updated doc as pending_review
            const QString prefixSlug = normalizeSlug(existing.appId).toUpper().replace(QLatin1Char('_'), QLatin1Char('-'));
            const QString reqPrefix = prefixSlug.isEmpty() ? QStringLiteral("APP") : prefixSlug;
            for (ProductRequirement nr : parsedNew.requirements) {
                const QString key = reqMatchKey(nr);
                if (existingKeys.contains(key)) continue;
                existingKeys.insert(key);
                if (nr.reqId.isEmpty() || usedReqIds.contains(nr.reqId)) {
                    do {
                        maxSeqNum += 1;
                        nr.reqId = QStringLiteral("REQ-%1-%2").arg(reqPrefix).arg(maxSeqNum, 3, 10, QLatin1Char('0'));
                    } while (usedReqIds.contains(nr.reqId));
                }
                usedReqIds.insert(nr.reqId);
                if (!primaryLocalSourceId.isEmpty()) {
                    nr.sourceId = primaryLocalSourceId;
                }
                nr.reviewStatus = ReviewStatus::PendingReview;
                nr.reviewNote = QStringLiteral("New requirement added in updated source doc (sha256=%1); review required")
                                    .arg(newDocSha.left(12));
                updated.requirements.append(nr);
                affected.insert(nr.reqId);
            }
        }
    }

    QStringList affectedList = affected.values();
    affectedList.sort();
    updated.specSha256 = sha256Hex(QJsonDocument(updated.toJson()).toJson(QJsonDocument::Compact));
    if (updatedOut) *updatedOut = updated;
    if (affectedReqIdsOut) *affectedReqIdsOut = affectedList;
    return true;
}

QList<TestCaseSpec> RequirementsSpecManager::generateDraftCases(const ProductRequirementsSpec &spec,
                                                                const ActionRegistry *registry,
                                                                QStringList *warningsOut) {
    QList<TestCaseSpec> out;
    QStringList warns;

    // Sort requirements deterministically by severity P0 -> P1 -> P2 -> P3, then req_id
    QList<ProductRequirement> sorted = spec.requirements;
    std::stable_sort(sorted.begin(), sorted.end(), [](const ProductRequirement &a, const ProductRequirement &b) {
        if (a.severity != b.severity) return static_cast<int>(a.severity) < static_cast<int>(b.severity);
        return a.reqId < b.reqId;
    });

    int seq = 1;
    const QString slug = normalizeSlug(spec.appId).toUpper().left(6);
    const QString casePrefix = slug.isEmpty() ? QStringLiteral("REQ") : slug;

    for (const ProductRequirement &req : sorted) {
        if (req.reviewStatus == ReviewStatus::Conflict) {
            warns.append(QStringLiteral("Requirement '%1' is in CONFLICT (%2); excluded from executable draft cases until resolved")
                             .arg(req.reqId, req.reviewNote));
            continue;
        }
        if (req.verificationBasis == VerificationBasis::InferredUnconfirmed
            || req.reviewStatus == ReviewStatus::PendingReview) {
            warns.append(QStringLiteral("Requirement '%1' (%2 / %3) generated as non-required draft; confirm before freezing")
                             .arg(req.reqId, toString(req.verificationBasis), toString(req.reviewStatus)));
        }

        TestCaseSpec tc;
        tc.caseId = !req.mappedCaseIds.isEmpty()
            ? req.mappedCaseIds.first()
            : QStringLiteral("TC-%1-%2").arg(casePrefix).arg(seq++, 3, 10, QLatin1Char('0'));
        tc.name = req.title;
        tc.category = req.category;
        tc.severity = req.severity;
        // Never treat unconfirmed/inferred expectations as authoritative required failures!
        const bool authoritative = (req.reviewStatus == ReviewStatus::Confirmed
                                    && req.verificationBasis != VerificationBasis::InferredUnconfirmed);
        tc.required = authoritative ? req.required : false;
        tc.source = CaseSource::Manual;
        tc.dependsOn = QStringList{QStringLiteral("BASE-02")};
        tc.platforms = QStringList{QStringLiteral("WINE"), QStringLiteral("WINDOWS")};
        tc.preconditions = req.preconditions.isEmpty()
            ? QStringList{QStringLiteral("APP_BUSINESS_READY")}
            : req.preconditions;
        tc.requirementIds = QStringList{req.reqId};

        bool isStress = false;
        tc.steps = buildDraftStepsForRequirement(req, registry, &tc.requiresCaps, &isStress);
        tc.intensity = isStress ? Intensity::High : Intensity::Low;
        if (isStress) {
            tc.hasStressProfile = true;
            tc.stressProfile = QJsonObject{
                {"target_scope", QStringLiteral("approved_safe_buttons")},
                {"rate_hz", 10},
                {"duration_ms", 3000},
                {"cooldown_observe_ms", 5000},
                {"stop_on_focus_loss", true},
                {"min_load_ratio", 0.5},
            };
        }
        out.append(tc);
    }

    if (warningsOut) *warningsOut = warns;
    return out;
}

RequirementCoverageSummary RequirementsSpecManager::evaluatePlanCoverage(const ProductRequirementsSpec *spec,
                                                                         const TestPlan &plan,
                                                                         const AppManifest &manifest,
                                                                         const CandidateEntry &entry) {
    RequirementCoverageSummary sum;
    sum.detectedIdentity = detectProductIdentity(manifest, entry);

    if (!spec || spec->appId.isEmpty()) {
        sum.specLoaded = false;
        sum.productVersionMatched = false;
        sum.versionMismatchReason = QStringLiteral("No reviewed requirements.json attached; running generic baseline/profile only");
        sum.uncoveredBusinessScope.append(
            QStringLiteral("Product-specific documented workflows for '%1' (entry='%2', version='%3') are not backed by a reviewed requirements.json")
                .arg(sum.detectedIdentity.productName,
                     sum.detectedIdentity.entryId,
                     sum.detectedIdentity.productVersion.isEmpty() ? QStringLiteral("unknown") : sum.detectedIdentity.productVersion));
        return sum;
    }

    sum.specLoaded = true;
    sum.specPath = spec->filePath;
    sum.specSha256 = spec->specSha256;
    sum.specVersion = spec->productVersion;
    sum.totalRequirements = spec->requirements.size();

    // R8: Verify product & entry identity EVEN for explicitly supplied --requirements files!
    // Passing another product's requirements.json MUST NOT fabricate confirmed_covered_ids!
    sum.productIdentityMatched = specMatchesTargetIdentity(*spec, manifest, entry);
    if (!sum.productIdentityMatched) {
        sum.identityMismatchReason = QStringLiteral("Detected product '%1' (entry='%2') does not match spec app_id='%3' (entry_id='%4')")
                                         .arg(sum.detectedIdentity.appId, sum.detectedIdentity.entryId,
                                              spec->appId, spec->entryId);
        sum.warnings.append(sum.identityMismatchReason);
    }

    if (spec->productVersion.isEmpty() || spec->productVersion == QLatin1String("*")) {
        sum.productVersionMatched = true;
    } else if (versionMatchesPattern(sum.detectedIdentity.productVersion, spec->productVersion)) {
        sum.productVersionMatched = true;
    } else {
        sum.productVersionMatched = false;
        sum.versionMismatchReason = QStringLiteral("Detected version '%1' differs from spec product_version '%2'")
                                        .arg(sum.detectedIdentity.productVersion.isEmpty() ? QStringLiteral("unknown")
                                                                                           : sum.detectedIdentity.productVersion,
                                             spec->productVersion);
        sum.warnings.append(sum.versionMismatchReason);
    }

    // R8: Check local source document existence & real SHA-256 drift automatically!
    QSet<QString> driftedSourceIds;
    const QDir specDir = QFileInfo(spec->filePath).isFile() ? QFileInfo(spec->filePath).absoluteDir() : QDir::current();
    for (const ProductSourceRecord &src : spec->sources) {
        if (src.sourceType == QLatin1String("url") || src.location.startsWith(QLatin1String("http://"))
            || src.location.startsWith(QLatin1String("https://"))) {
            continue;
        }
        QString resolvedLoc;
        const QStringList candidates = {
            src.location,
            QDir::current().filePath(src.location),
            specDir.filePath(src.location),
            specDir.filePath(QStringLiteral("../../../../") + src.location),
        };
        for (const QString &cand : candidates) {
            if (QFileInfo(cand).isFile()) {
                resolvedLoc = QFileInfo(cand).absoluteFilePath();
                break;
            }
        }
        if (resolvedLoc.isEmpty()) {
            driftedSourceIds.insert(src.sourceId);
            const QString msg = QStringLiteral("Source '%1' file missing: '%2'").arg(src.sourceId, src.location);
            sum.sourceDriftWarnings.append(msg);
            sum.warnings.append(msg);
            continue;
        }
        QFile sf(resolvedLoc);
        if (sf.open(QIODevice::ReadOnly)) {
            const QString actualSha = sha256Hex(sf.readAll());
            if (!src.contentSha256.isEmpty() && src.contentSha256 != actualSha) {
                driftedSourceIds.insert(src.sourceId);
                const QString msg = QStringLiteral("Source '%1' ('%2') SHA-256 drifted (recorded=%3, actual=%4)")
                                        .arg(src.sourceId, src.location, src.contentSha256.left(12), actualSha.left(12));
                sum.sourceDriftWarnings.append(msg);
                sum.warnings.append(msg);
            }
        }
    }

    // Collect case IDs present in frozen plan and explicit requirement_ids links on cases
    QSet<QString> planCaseIds;
    QSet<QString> planLinkedReqIds;
    for (const TestCaseSpec &c : plan.cases) {
        planCaseIds.insert(c.caseId);
        for (const QString &rid : c.requirementIds) {
            planLinkedReqIds.insert(rid);
        }
    }

    for (const ProductRequirement &req : spec->requirements) {
        const bool applicable = isRequirementApplicable(req, sum.detectedIdentity.productVersion);
        if (!applicable) {
            sum.affectedByChangeIds.append(req.reqId);
            sum.pendingReviewIds.append(req.reqId);
            sum.uncoveredBusinessScope.append(
                QStringLiteral("%1 (%2): outside applicable_versions [%3] for detected version '%4'")
                    .arg(req.reqId, req.title, req.applicableVersions.join(QStringLiteral(", ")),
                         sum.detectedIdentity.productVersion));
            continue;
        }
        sum.applicableRequirements += 1;

        if (req.verificationBasis == VerificationBasis::DocSpecified) {
            sum.docSpecifiedIds.append(req.reqId);
        } else if (req.verificationBasis == VerificationBasis::WindowsVerified) {
            sum.windowsVerifiedIds.append(req.reqId);
        } else {
            sum.inferredUnconfirmedIds.append(req.reqId);
        }

        bool linkedToPlan = planLinkedReqIds.contains(req.reqId);
        if (!linkedToPlan) {
            for (const QString &cid : req.mappedCaseIds) {
                if (planCaseIds.contains(cid)) {
                    linkedToPlan = true;
                    break;
                }
            }
        }
        if (linkedToPlan) {
            sum.plannedLinkedIds.append(req.reqId);
        }

        // R8: Product identity mismatch, top-level version mismatch, OR drifted/missing source file
        // forces affected requirements into pending_review — NEVER count them as confirmed_covered!
        if (!sum.productIdentityMatched) {
            sum.affectedByChangeIds.append(req.reqId);
            sum.pendingReviewIds.append(req.reqId);
            sum.uncoveredBusinessScope.append(
                QStringLiteral("%1 (%2): pending_review due to product identity mismatch (%3)")
                    .arg(req.reqId, req.title, sum.identityMismatchReason));
            continue;
        }
        if (!sum.productVersionMatched) {
            sum.affectedByChangeIds.append(req.reqId);
            sum.pendingReviewIds.append(req.reqId);
            sum.uncoveredBusinessScope.append(
                QStringLiteral("%1 (%2): pending_review due to product_version mismatch (%3 vs %4)")
                    .arg(req.reqId, req.title, sum.detectedIdentity.productVersion, spec->productVersion));
            continue;
        }
        if (!req.sourceId.isEmpty() && driftedSourceIds.contains(req.sourceId)) {
            sum.affectedByChangeIds.append(req.reqId);
            sum.pendingReviewIds.append(req.reqId);
            sum.uncoveredBusinessScope.append(
                QStringLiteral("%1 (%2): pending_review due to source '%3' missing/modified")
                    .arg(req.reqId, req.title, req.sourceId));
            continue;
        }

        if (req.reviewStatus == ReviewStatus::Conflict) {
            sum.conflictIds.append(req.reqId);
            sum.warnings.append(QStringLiteral("Requirement '%1' has conflicting expectations: %2")
                                    .arg(req.reqId, req.reviewNote));
            sum.uncoveredBusinessScope.append(QStringLiteral("%1 (%2): conflict pending resolution").arg(req.reqId, req.title));
            continue;
        }
        if (req.reviewStatus == ReviewStatus::PendingReview) {
            sum.pendingReviewIds.append(req.reqId);
            sum.warnings.append(QStringLiteral("Requirement '%1' is pending review (%2); not treated as confirmed product defect")
                                    .arg(req.reqId, req.reviewNote.isEmpty() ? toString(req.verificationBasis) : req.reviewNote));
            sum.uncoveredBusinessScope.append(QStringLiteral("%1 (%2): pending_review").arg(req.reqId, req.title));
            continue;
        }

        if (linkedToPlan) {
            sum.confirmedCoveredIds.append(req.reqId);
        } else {
            sum.confirmedUncoveredIds.append(req.reqId);
            sum.uncoveredBusinessScope.append(
                QStringLiteral("%1 [%2] (%3): confirmed requirement not covered by current plan (intensity=%4)")
                    .arg(req.reqId, toString(req.severity), req.title, toString(plan.intensity)));
        }
    }

    return sum;
}

} // namespace wv
