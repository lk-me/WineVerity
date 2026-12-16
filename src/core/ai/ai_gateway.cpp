#include "ai/ai_gateway.h"

#include <QBuffer>
#include <QCryptographicHash>
#include <QEventLoop>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTimer>
#include <QUrl>

namespace wv {

namespace {

QByteArray encodeImageToPng(const QImage &img) {
    if (img.isNull()) return {};
    QByteArray bytes;
    QBuffer buf(&bytes);
    buf.open(QIODevice::WriteOnly);
    img.save(&buf, "PNG");
    return bytes;
}

QString resolveApiKey(const AiConfig &cfg) {
    if (!cfg.apiKeyEnvVar.isEmpty()) {
        const QByteArray v = qgetenv(cfg.apiKeyEnvVar.toLatin1().constData());
        if (!v.isEmpty()) return QString::fromUtf8(v).trimmed();
    }
    const QByteArray fallback = qgetenv("OPENAI_API_KEY");
    return QString::fromUtf8(fallback).trimmed();
}

QString normalizeEndpoint(const QString &ep) {
    QString out = ep.trimmed();
    while (out.endsWith(QLatin1Char('/'))) out.chop(1);
    return out;
}

QJsonArray toJsonStringArray(const QStringList &list) {
    QJsonArray a;
    for (const QString &s : list) a.append(s);
    return a;
}

QStringList fromJsonStringArray(const QJsonArray &arr) {
    QStringList out;
    for (const QJsonValue &v : arr) {
        if (v.isString() && !v.toString().trimmed().isEmpty()) {
            out.append(v.toString().trimmed());
        }
    }
    return out;
}

} // namespace

QJsonObject AiVisualFinding::toJson() const {
    return QJsonObject{
        {"kind", kind},
        {"description", description},
        {"confidence", confidence},
    };
}

QJsonObject AiDiagnosticReport::toJson() const {
    return QJsonObject{
        {"ok", ok},
        {"reason_code", reasonCode},
        {"summary", summary},
        {"probable_causes", toJsonStringArray(probableCauses)},
        {"troubleshooting_steps", toJsonStringArray(troubleshootingSteps)},
        {"cited_evidence", toJsonStringArray(citedEvidence)},
    };
}

bool HttpAiTransport::checkHealth(const AiConfig &cfg,
                                  QString *detailOut,
                                  const std::atomic<bool> *cancelFlag) {
    if (detailOut) detailOut->clear();
    const QString ep = normalizeEndpoint(cfg.endpoint);
    if (ep.isEmpty()) {
        if (detailOut) *detailOut = QStringLiteral("AI endpoint URL is empty");
        return false;
    }

    QNetworkAccessManager nam;
    QNetworkRequest req(QUrl(ep + QStringLiteral("/models")));
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    const QString apiKey = resolveApiKey(cfg);
    if (!apiKey.isEmpty()) {
        req.setRawHeader("Authorization", QByteArray("Bearer ") + apiKey.toUtf8());
    }

    QNetworkReply *reply = nam.get(req);
    QEventLoop loop;
    QTimer timeoutTimer;
    timeoutTimer.setSingleShot(true);
    QTimer cancelPoll;
    cancelPoll.setInterval(80);

    bool timedOut = false;
    bool cancelled = false;

    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    QObject::connect(&timeoutTimer, &QTimer::timeout, &loop, [&]() {
        timedOut = true;
        reply->abort();
        loop.quit();
    });
    QObject::connect(&cancelPoll, &QTimer::timeout, &loop, [&]() {
        if (cancelFlag && cancelFlag->load()) {
            cancelled = true;
            reply->abort();
            loop.quit();
        }
    });

    timeoutTimer.start(std::min(cfg.perRequestTimeoutMs, 6000));
    cancelPoll.start();
    loop.exec();
    timeoutTimer.stop();
    cancelPoll.stop();

    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QNetworkReply::NetworkError netErr = reply->error();
    const QString errStr = reply->errorString();
    reply->deleteLater();

    if (cancelled) {
        if (detailOut) *detailOut = QStringLiteral("Health check cancelled");
        return false;
    }
    if (timedOut) {
        if (detailOut) *detailOut = QStringLiteral("AI health check timed out contacting %1").arg(ep);
        return false;
    }
    if (netErr != QNetworkReply::NoError || status < 200 || status >= 300) {
        if (detailOut) {
            *detailOut = QStringLiteral("AI endpoint %1 unavailable (http=%2, err=%3)")
                             .arg(ep).arg(status).arg(errStr);
        }
        return false;
    }

    if (detailOut) *detailOut = QStringLiteral("AI endpoint %1 reachable (http=%2)").arg(ep).arg(status);
    return true;
}

AiRawResponse HttpAiTransport::chatCompletion(const AiConfig &cfg,
                                              const QString &model,
                                              const QString &systemPrompt,
                                              const QString &userText,
                                              const QByteArray &pngImageBytes,
                                              const std::atomic<bool> *cancelFlag) {
    AiRawResponse out;
    const QString ep = normalizeEndpoint(cfg.endpoint);
    if (ep.isEmpty()) {
        out.errorCode = QStringLiteral("AI_UNAVAILABLE");
        out.errorDetail = QStringLiteral("AI endpoint URL is empty");
        return out;
    }

    QJsonArray messages;
    messages.append(QJsonObject{
        {"role", QStringLiteral("system")},
        {"content", systemPrompt},
    });

    if (pngImageBytes.isEmpty()) {
        messages.append(QJsonObject{
            {"role", QStringLiteral("user")},
            {"content", userText},
        });
    } else {
        QJsonArray parts;
        parts.append(QJsonObject{
            {"type", QStringLiteral("text")},
            {"text", userText},
        });
        parts.append(QJsonObject{
            {"type", QStringLiteral("image_url")},
            {"image_url", QJsonObject{
                {"url", QStringLiteral("data:image/png;base64,") + QString::fromLatin1(pngImageBytes.toBase64())}
            }},
        });
        messages.append(QJsonObject{
            {"role", QStringLiteral("user")},
            {"content", parts},
        });
    }

    const QJsonObject payload{
        {"model", model},
        {"temperature", 0.1},
        {"messages", messages},
    };

    QNetworkAccessManager nam;
    QNetworkRequest req(QUrl(ep + QStringLiteral("/chat/completions")));
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    const QString apiKey = resolveApiKey(cfg);
    if (!apiKey.isEmpty()) {
        req.setRawHeader("Authorization", QByteArray("Bearer ") + apiKey.toUtf8());
    }

    QNetworkReply *reply = nam.post(req, QJsonDocument(payload).toJson(QJsonDocument::Compact));
    QEventLoop loop;
    QTimer timeoutTimer;
    timeoutTimer.setSingleShot(true);
    QTimer cancelPoll;
    cancelPoll.setInterval(80);

    bool timedOut = false;
    bool cancelled = false;
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    QObject::connect(&timeoutTimer, &QTimer::timeout, &loop, [&]() {
        timedOut = true;
        reply->abort();
        loop.quit();
    });
    QObject::connect(&cancelPoll, &QTimer::timeout, &loop, [&]() {
        if (cancelFlag && cancelFlag->load()) {
            cancelled = true;
            reply->abort();
            loop.quit();
        }
    });

    timeoutTimer.start(std::max(1000, cfg.perRequestTimeoutMs));
    cancelPoll.start();
    loop.exec();
    timeoutTimer.stop();
    cancelPoll.stop();

    out.httpStatus = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QByteArray body = reply->readAll();
    const QNetworkReply::NetworkError netErr = reply->error();
    const QString errStr = reply->errorString();
    reply->deleteLater();

    if (cancelled) {
        out.errorCode = QStringLiteral("CANCELLED");
        out.errorDetail = QStringLiteral("AI request cancelled");
        return out;
    }
    if (timedOut) {
        out.errorCode = QStringLiteral("AI_TIMEOUT");
        out.errorDetail = QStringLiteral("AI request timed out after %1 ms").arg(cfg.perRequestTimeoutMs);
        return out;
    }
    if (netErr != QNetworkReply::NoError || out.httpStatus < 200 || out.httpStatus >= 300) {
        out.errorCode = QStringLiteral("AI_HTTP_ERROR");
        out.errorDetail = QStringLiteral("HTTP %1: %2").arg(out.httpStatus).arg(errStr);
        return out;
    }

    const QJsonDocument doc = QJsonDocument::fromJson(body);
    if (!doc.isObject()) {
        out.errorCode = QStringLiteral("AI_INVALID_RESPONSE");
        out.errorDetail = QStringLiteral("Response body is not JSON object");
        return out;
    }
    const QJsonArray choices = doc.object().value(QLatin1String("choices")).toArray();
    if (choices.isEmpty()) {
        out.errorCode = QStringLiteral("AI_INVALID_RESPONSE");
        out.errorDetail = QStringLiteral("Response contains no choices");
        return out;
    }
    out.content = choices[0].toObject().value(QLatin1String("message")).toObject()
                      .value(QLatin1String("content")).toString();
    out.ok = !out.content.trimmed().isEmpty();
    if (!out.ok) {
        out.errorCode = QStringLiteral("AI_EMPTY_CONTENT");
        out.errorDetail = QStringLiteral("Model returned empty message content");
    }
    return out;
}

AiGateway::AiGateway(AiConfig config, std::shared_ptr<IAiTransport> transport)
    : m_config(std::move(config)),
      m_transport(transport ? std::move(transport) : std::make_shared<HttpAiTransport>()) {}

bool AiGateway::checkHealth(QString *detailOut, const std::atomic<bool> *cancelFlag) {
    if (!m_config.enabled) {
        if (detailOut) *detailOut = QStringLiteral("AI mode is disabled");
        return false;
    }
    return m_transport->checkHealth(m_config, detailOut, cancelFlag);
}

bool AiGateway::extractJsonObject(const QString &modelText, QJsonObject *out) {
    if (out) *out = QJsonObject{};
    QString trimmed = modelText.trimmed();
    // Strip optional ```json ... ``` markdown fences
    if (trimmed.startsWith(QLatin1String("```"))) {
        const int nl = trimmed.indexOf(QLatin1Char('\n'));
        if (nl > 0) trimmed = trimmed.mid(nl + 1);
        if (trimmed.endsWith(QLatin1String("```"))) trimmed.chop(3);
        trimmed = trimmed.trimmed();
    }
    const int start = trimmed.indexOf(QLatin1Char('{'));
    const int end = trimmed.lastIndexOf(QLatin1Char('}'));
    if (start < 0 || end <= start) return false;
    QJsonParseError pe{};
    const QJsonDocument doc = QJsonDocument::fromJson(trimmed.mid(start, end - start + 1).toUtf8(), &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) return false;
    if (out) *out = doc.object();
    return true;
}

AiRawResponse AiGateway::invokeWithBudget(bool isVision,
                                          const QString &systemPrompt,
                                          const QString &userText,
                                          const QByteArray &pngBytes,
                                          const std::atomic<bool> *cancelFlag) {
    AiRawResponse out;
    if (!m_config.enabled) {
        out.errorCode = QStringLiteral("AI_DISABLED");
        out.errorDetail = QStringLiteral("AI gateway called while AI mode is disabled");
        return out;
    }
    if (isVision && isVisionBudgetExhausted()) {
        out.errorCode = QStringLiteral("AI_BUDGET_EXHAUSTED");
        out.errorDetail = QStringLiteral("Vision call budget exhausted (%1/%2)")
                              .arg(m_visionCallsUsed).arg(m_config.maxVisionCalls);
        return out;
    }
    if (!isVision && isTextBudgetExhausted()) {
        out.errorCode = QStringLiteral("AI_BUDGET_EXHAUSTED");
        out.errorDetail = QStringLiteral("Text call budget exhausted (%1/%2)")
                              .arg(m_textCallsUsed).arg(m_config.maxTextCalls);
        return out;
    }

    if (isVision) m_visionCallsUsed += 1;
    else m_textCallsUsed += 1;

    const QString model = (isVision && !m_config.visionModel.isEmpty()) ? m_config.visionModel : m_config.model;
    return m_transport->chatCompletion(m_config, model, systemPrompt, userText, pngBytes, cancelFlag);
}

AiPlanProposal AiGateway::planCandidates(const AppManifest &manifest,
                                         const TestPlan &basePlan,
                                         const ActionRegistry &registry,
                                         const std::atomic<bool> *cancelFlag) {
    AiPlanProposal prop;
    const QJsonObject redactedManifest = PrivacyGuard::redactJson(manifest.toJson());
    const QString systemPrompt = QStringLiteral(
        "You are WineVerity IP-1 Test Planner. Output ONLY valid JSON with keys: "
        "suggested_profile_id (string), suggested_login_gate (NONE|OPTIONAL|REQUIRED), "
        "candidate_cases (array of WineVerity v0.2 TestCase objects using registered actions only).");
    const QString userPrompt = QStringLiteral("Manifest:\n%1\nBase profile: %2\nIntensity: %3\n")
                                   .arg(QString::fromUtf8(QJsonDocument(redactedManifest).toJson(QJsonDocument::Compact)),
                                        basePlan.appProfile,
                                        toString(basePlan.intensity));

    QJsonObject parsed;
    bool schemaOk = false;
    QString lastErr;
    for (int attempt = 0; attempt < 3; ++attempt) {
        const AiRawResponse raw = invokeWithBudget(false, systemPrompt, userPrompt, {}, cancelFlag);
        if (!raw.ok) {
            prop.reasonCode = raw.errorCode;
            prop.detail = raw.errorDetail;
            return prop;
        }
        if (extractJsonObject(raw.content, &parsed) && parsed.contains(QLatin1String("candidate_cases"))) {
            schemaOk = true;
            break;
        }
        lastErr = QStringLiteral("Model IP-1 output failed JSON schema check (attempt %1)").arg(attempt + 1);
    }
    if (!schemaOk) {
        prop.reasonCode = QStringLiteral("AI_SCHEMA_INVALID");
        prop.detail = lastErr;
        return prop;
    }

    prop.suggestedProfileId = parsed.value(QLatin1String("suggested_profile_id")).toString();
    prop.suggestedLoginGate = parsed.value(QLatin1String("suggested_login_gate")).toString();

    QSet<QString> existingIds;
    for (const auto &c : basePlan.cases) existingIds.insert(c.caseId);

    const QJsonArray arr = parsed.value(QLatin1String("candidate_cases")).toArray();
    for (const QJsonValue &v : arr) {
        if (!v.isObject()) continue;
        QJsonObject co = v.toObject();
        // Enforce AI_PLANNED provenance and never overwrite fixed/baseline cases
        co.insert(QStringLiteral("source"), QStringLiteral("AI_PLANNED"));
        if (basePlan.intensity == Intensity::Low) {
            co.insert(QStringLiteral("intensity"), QStringLiteral("LOW"));
            co.remove(QStringLiteral("stress_profile"));
        }
        TestCaseSpec spec;
        QList<ValidationError> errs;
        if (!PlanCompiler::parseCaseJson(co, &spec, &errs, &registry)) {
            continue; // Silently reject invalid AI proposals per Section 5.3
        }
        if (existingIds.contains(spec.caseId) || spec.caseId.startsWith(QLatin1String("BASE-"))) {
            continue;
        }
        existingIds.insert(spec.caseId);
        prop.candidateCases.append(spec);
    }

    prop.ok = true;
    prop.detail = QStringLiteral("Validated %1 AI-planned candidate case(s)").arg(prop.candidateCases.size());
    return prop;
}

AiExploreProposal AiGateway::proposeExplorationStep(const QImage &somImage,
                                                    const QString &windowTitle,
                                                    const ControlTreeSnapshot &controls,
                                                    const QHash<int, ControlNode> &markMap,
                                                    const QStringList &alreadyExecutedSummary,
                                                    int depth,
                                                    const QString &scopeKey,
                                                    const std::atomic<bool> *cancelFlag) {
    AiExploreProposal prop;
    // Privacy gate FIRST before encoding or sending any frame
    const PrivacyCheckResult priv = PrivacyGuard::checkScreenContext(windowTitle, &controls);
    if (!priv.safeToSend) {
        prop.reasonCode = QStringLiteral("PRIVACY_BLOCKED");
        prop.detail = priv.blockReason;
        return prop;
    }

    const QByteArray png = encodeImageToPng(somImage);
    if (png.isEmpty()) {
        prop.reasonCode = QStringLiteral("EMPTY_SCREENSHOT");
        prop.detail = QStringLiteral("SoM screenshot encoding returned empty PNG");
        return prop;
    }
    const QString cacheKey = QStringLiteral("ip2:%1:%2:%3:%4")
                                 .arg(scopeKey, m_config.visionModel.isEmpty() ? m_config.model : m_config.visionModel)
                                 .arg(depth)
                                 .arg(QString::fromLatin1(QCryptographicHash::hash(png, QCryptographicHash::Sha256).toHex().left(16)));

    QJsonObject parsed;
    if (m_scopedCache.contains(cacheKey)) {
        parsed = m_scopedCache.value(cacheKey);
    } else {
        QJsonArray marksArr;
        for (auto it = markMap.constBegin(); it != markMap.constEnd(); ++it) {
            marksArr.append(QJsonObject{
                {"mark_id", it.key()},
                {"role", it.value().role},
                {"name", PrivacyGuard::redactText(it.value().name)},
            });
        }
        const QString systemPrompt = QStringLiteral(
            "You are WineVerity IP-2 Runtime Explorer. Output ONLY valid JSON with keys: "
            "done (bool), case_name (string), action (click|hotkey|assert_visible|assert_window_responsive), "
            "mark_id (int, for click), keys (array of valid key names, for hotkey), severity (P1|P2|P3). "
            "Never choose destructive or sensitive actions.");
        const QString userPrompt = QStringLiteral("Window: %1\nDepth: %2\nSafe marks: %3\nExecuted: %4\n")
                                       .arg(PrivacyGuard::redactText(windowTitle))
                                       .arg(depth)
                                       .arg(QString::fromUtf8(QJsonDocument(marksArr).toJson(QJsonDocument::Compact)),
                                            PrivacyGuard::redactText(alreadyExecutedSummary.join(QStringLiteral("; "))));

        bool schemaOk = false;
        QString lastErr;
        for (int attempt = 0; attempt < 3; ++attempt) {
            const AiRawResponse raw = invokeWithBudget(true, systemPrompt, userPrompt, png, cancelFlag);
            if (!raw.ok) {
                prop.reasonCode = raw.errorCode;
                prop.detail = raw.errorDetail;
                return prop;
            }
            if (extractJsonObject(raw.content, &parsed)
                && (parsed.value(QLatin1String("done")).toBool(false) || parsed.contains(QLatin1String("action")))) {
                schemaOk = true;
                break;
            }
            lastErr = QStringLiteral("Model IP-2 output failed JSON schema check (attempt %1)").arg(attempt + 1);
        }
        if (!schemaOk) {
            prop.reasonCode = QStringLiteral("AI_SCHEMA_INVALID");
            prop.detail = lastErr;
            return prop;
        }
        m_scopedCache.insert(cacheKey, parsed);
    }

    prop.done = parsed.value(QLatin1String("done")).toBool(false);
    if (prop.done) {
        prop.ok = true;
        prop.detail = QStringLiteral("Model signaled exploration complete");
        return prop;
    }

    prop.caseName = parsed.value(QLatin1String("case_name")).toString(QStringLiteral("AI Runtime Exploration Step"));
    prop.action = parsed.value(QLatin1String("action")).toString().trimmed();
    prop.targetMarkId = parsed.value(QLatin1String("mark_id")).toInt(-1);
    prop.keys = fromJsonStringArray(parsed.value(QLatin1String("keys")).toArray());
    Severity sev = Severity::P2;
    if (parseSeverity(parsed.value(QLatin1String("severity")).toString(), &sev)) {
        prop.suggestedSeverity = sev;
    }

    // Strict local safety validation before returning to engine
    static const QStringList kAllowedExploreActions = {
        QStringLiteral("click"), QStringLiteral("hotkey"),
        QStringLiteral("assert_visible"), QStringLiteral("assert_window_responsive")
    };
    if (!kAllowedExploreActions.contains(prop.action)) {
        prop.reasonCode = QStringLiteral("AI_ACTION_REJECTED");
        prop.detail = QStringLiteral("Action '%1' is not permitted in runtime exploration").arg(prop.action);
        return prop;
    }
    if (prop.action == QLatin1String("click")) {
        if (!markMap.contains(prop.targetMarkId) || !markMap.value(prop.targetMarkId).isSafeInteractive()) {
            prop.reasonCode = QStringLiteral("AI_TARGET_REJECTED");
            prop.detail = QStringLiteral("Target mark_id=%1 is missing or unsafe/destructive").arg(prop.targetMarkId);
            return prop;
        }
    }

    prop.ok = true;
    prop.detail = QStringLiteral("Approved AI exploration action '%1'").arg(prop.action);
    return prop;
}

AiPopupDecision AiGateway::classifyPopup(const QString &popupTitle,
                                         const QString &ocrText,
                                         const ControlTreeSnapshot *controls,
                                         const std::atomic<bool> *cancelFlag) {
    AiPopupDecision dec;
    const PrivacyCheckResult priv = PrivacyGuard::checkScreenContext(popupTitle, controls, ocrText);
    if (!priv.safeToSend) {
        dec.ok = true;
        dec.classification = PopupClassification::Login;
        dec.allowAutoDismiss = false;
        dec.reasonCode = QStringLiteral("PRIVACY_BLOCKED");
        dec.explanation = priv.blockReason;
        return dec;
    }

    const QString systemPrompt = QStringLiteral(
        "You are WineVerity IP-3 Popup Classifier. Output ONLY valid JSON: "
        "{\"classification\":\"SAFE_ONBOARDING|LOGIN|LICENSE|APP_ERROR|UNKNOWN\","
        "\"dismiss_action\":\"escape|return|\",\"explanation\":\"...\"}.");
    const QString userPrompt = QStringLiteral("Popup title: %1\nVisible text: %2\n")
                                   .arg(PrivacyGuard::redactText(popupTitle),
                                        PrivacyGuard::redactText(ocrText.left(1000)));

    QJsonObject parsed;
    bool schemaOk = false;
    for (int attempt = 0; attempt < 3; ++attempt) {
        const AiRawResponse raw = invokeWithBudget(false, systemPrompt, userPrompt, {}, cancelFlag);
        if (!raw.ok) {
            dec.reasonCode = raw.errorCode;
            dec.explanation = raw.errorDetail;
            return dec;
        }
        if (extractJsonObject(raw.content, &parsed) && parsed.contains(QLatin1String("classification"))) {
            schemaOk = true;
            break;
        }
    }
    if (!schemaOk) {
        dec.reasonCode = QStringLiteral("AI_SCHEMA_INVALID");
        dec.explanation = QStringLiteral("Popup classifier output invalid");
        return dec;
    }

    const QString cls = parsed.value(QLatin1String("classification")).toString().toUpper();
    if (cls == QLatin1String("SAFE_ONBOARDING")) {
        dec.classification = PopupClassification::SafeOnboarding;
        dec.allowAutoDismiss = true;
        const QString act = parsed.value(QLatin1String("dismiss_action")).toString().toLower();
        dec.dismissAction = (act == QLatin1String("return")) ? QStringLiteral("return") : QStringLiteral("escape");
    } else if (cls == QLatin1String("LOGIN")) {
        dec.classification = PopupClassification::Login;
        dec.allowAutoDismiss = false;
    } else if (cls == QLatin1String("LICENSE")) {
        dec.classification = PopupClassification::License;
        dec.allowAutoDismiss = false;
    } else if (cls == QLatin1String("APP_ERROR")) {
        dec.classification = PopupClassification::AppError;
        dec.allowAutoDismiss = false;
    } else {
        dec.classification = PopupClassification::Unknown;
        dec.allowAutoDismiss = false;
    }

    dec.ok = true;
    dec.explanation = parsed.value(QLatin1String("explanation")).toString();
    return dec;
}

AiVisualReview AiGateway::reviewVisualKeyframe(const QImage &frame,
                                               const QString &windowTitle,
                                               const ControlTreeSnapshot *controls,
                                               const QString &contextTag,
                                               const std::atomic<bool> *cancelFlag) {
    AiVisualReview rev;
    const PrivacyCheckResult priv = PrivacyGuard::checkScreenContext(windowTitle, controls);
    if (!priv.safeToSend) {
        rev.reasonCode = QStringLiteral("PRIVACY_BLOCKED");
        rev.detail = priv.blockReason;
        return rev;
    }

    const QByteArray png = encodeImageToPng(frame);
    if (png.isEmpty()) {
        rev.reasonCode = QStringLiteral("EMPTY_SCREENSHOT");
        rev.detail = QStringLiteral("Keyframe PNG encoding returned empty bytes");
        return rev;
    }
    const QString systemPrompt = QStringLiteral(
        "You are WineVerity IP-4 Visual Reviewer. Inspect the screenshot for garbled_text, overlap, "
        "dpi_blur, black_box, or missing_icon. Output ONLY JSON: {\"findings\":[{\"kind\":\"...\",\"description\":\"...\",\"confidence\":\"low|medium|high\"}]}.");
    const QString userPrompt = QStringLiteral("Context tag: %1, Window: %2")
                                   .arg(contextTag, PrivacyGuard::redactText(windowTitle));

    QJsonObject parsed;
    bool schemaOk = false;
    for (int attempt = 0; attempt < 3; ++attempt) {
        const AiRawResponse raw = invokeWithBudget(true, systemPrompt, userPrompt, png, cancelFlag);
        if (!raw.ok) {
            rev.reasonCode = raw.errorCode;
            rev.detail = raw.errorDetail;
            return rev;
        }
        if (extractJsonObject(raw.content, &parsed) && parsed.value(QLatin1String("findings")).isArray()) {
            schemaOk = true;
            break;
        }
    }
    if (!schemaOk) {
        rev.reasonCode = QStringLiteral("AI_SCHEMA_INVALID");
        rev.detail = QStringLiteral("Visual review output invalid");
        return rev;
    }

    for (const QJsonValue &fv : parsed.value(QLatin1String("findings")).toArray()) {
        if (!fv.isObject()) continue;
        const QJsonObject fo = fv.toObject();
        AiVisualFinding f;
        f.kind = fo.value(QLatin1String("kind")).toString(QStringLiteral("other"));
        f.description = fo.value(QLatin1String("description")).toString();
        f.confidence = fo.value(QLatin1String("confidence")).toString(QStringLiteral("medium"));
        if (!f.description.isEmpty()) rev.findings.append(f);
    }
    rev.ok = true;
    rev.detail = QStringLiteral("IP-4 advisory review returned %1 finding(s)").arg(rev.findings.size());
    return rev;
}

AiDiagnosticReport AiGateway::diagnoseFailures(const QJsonObject &redactedRunSummary,
                                               const QString &wineLogExcerpt,
                                               const std::atomic<bool> *cancelFlag) {
    AiDiagnosticReport rep;
    const QJsonObject safeSummary = PrivacyGuard::redactJson(redactedRunSummary);
    const QString safeLog = PrivacyGuard::redactText(wineLogExcerpt.left(4000));

    const QString systemPrompt = QStringLiteral(
        "You are WineVerity IP-6 Fault Analyst. Provide read-only root cause hypotheses and troubleshooting "
        "steps referencing observed evidence only. Output ONLY JSON: "
        "{\"summary\":\"...\",\"probable_causes\":[],\"troubleshooting_steps\":[],\"cited_evidence\":[]}.");
    const QString userPrompt = QStringLiteral("Run Summary:\n%1\nWine Log Excerpt:\n%2\n")
                                   .arg(QString::fromUtf8(QJsonDocument(safeSummary).toJson(QJsonDocument::Compact)),
                                        safeLog);

    QJsonObject parsed;
    bool schemaOk = false;
    for (int attempt = 0; attempt < 3; ++attempt) {
        const AiRawResponse raw = invokeWithBudget(false, systemPrompt, userPrompt, {}, cancelFlag);
        if (!raw.ok) {
            rep.reasonCode = raw.errorCode;
            rep.summary = raw.errorDetail;
            return rep;
        }
        if (extractJsonObject(raw.content, &parsed) && parsed.contains(QLatin1String("summary"))) {
            schemaOk = true;
            break;
        }
    }
    if (!schemaOk) {
        rep.reasonCode = QStringLiteral("AI_SCHEMA_INVALID");
        rep.summary = QStringLiteral("Diagnostic output failed JSON schema validation");
        return rep;
    }

    rep.ok = true;
    rep.summary = parsed.value(QLatin1String("summary")).toString();
    rep.probableCauses = fromJsonStringArray(parsed.value(QLatin1String("probable_causes")).toArray());
    rep.troubleshootingSteps = fromJsonStringArray(parsed.value(QLatin1String("troubleshooting_steps")).toArray());
    rep.citedEvidence = fromJsonStringArray(parsed.value(QLatin1String("cited_evidence")).toArray());
    return rep;
}

} // namespace wv
