#include "report/archive_validator.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSet>

namespace wv {

namespace {

bool isSafeRelativeArtifactPath(const QString &relPath) {
    if (relPath.isEmpty()) return false;
    if (relPath.contains(QChar(0)) || relPath.contains(QLatin1Char('\\'))) return false;
    if (relPath.startsWith(QLatin1Char('/'))) return false;
    // Reject Windows drive prefix like "C:/..."
    if (relPath.size() >= 2 && relPath[1] == QLatin1Char(':')) return false;

    const QStringList segments = relPath.split(QLatin1Char('/'));
    for (const QString &seg : segments) {
        if (seg.isEmpty() || seg == QLatin1String(".") || seg == QLatin1String("..")) {
            return false;
        }
    }
    const QString cleaned = QDir::cleanPath(relPath);
    if (cleaned.isEmpty() || cleaned == QLatin1String(".")
        || cleaned == QLatin1String("..")
        || cleaned.startsWith(QLatin1String("../"))
        || cleaned.startsWith(QLatin1Char('/'))) {
        return false;
    }
    return true;
}

bool readJsonObjectFile(const QString &path, QJsonObject *out, QString *errOut) {
    if (out) *out = QJsonObject{};
    if (errOut) errOut->clear();
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        if (errOut) *errOut = QStringLiteral("Cannot open JSON file: %1").arg(path);
        return false;
    }
    const QByteArray raw = f.readAll();
    if (raw.trimmed().isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Empty JSON file: %1").arg(path);
        return false;
    }
    QJsonParseError pe{};
    const QJsonDocument doc = QJsonDocument::fromJson(raw, &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
        if (errOut) *errOut = QStringLiteral("Invalid JSON object in %1: %2").arg(path, pe.errorString());
        return false;
    }
    if (out) *out = doc.object();
    return true;
}

} // namespace

QStringList ArchiveValidator::coreRequiredFiles() {
    return QStringList{
        QStringLiteral("result.json"),
        QStringLiteral("report.md"),
        QStringLiteral("replay_bundle/replay_recipe.json"),
        QStringLiteral("replay_bundle/payload_locator.json"),
        QStringLiteral("replay_bundle/baseline_metrics.json"),
    };
}

ArchiveValidationResult ArchiveValidator::validateReportDir(const QString &reportDir,
                                                            ArchivePolicy policy) {
    ArchiveValidationResult res;
    if (reportDir.trimmed().isEmpty() || !QFileInfo(reportDir).isDir()) {
        res.reasonCode = QStringLiteral("REPORT_DIR_MISSING");
        res.message = QStringLiteral("Report archive directory does not exist: %1").arg(reportDir);
        return res;
    }

    const QDir baseDir(reportDir);
    const QString markerPath = baseDir.filePath(QStringLiteral(".published"));
    const QFileInfo markerInfo(markerPath);
    const bool markerExists = markerInfo.exists() || markerInfo.isSymLink();

    QStringList coreFiles = coreRequiredFiles();
    QSet<QString> coreSet;
    for (const QString &f : coreFiles) coreSet.insert(f);
    QStringList extraMarkerFiles;
    QSet<QString> extraMarkerSet;

    if (markerExists) {
        // Never downgrade a present-but-corrupt .published marker to legacy mode!
        if (!markerInfo.isFile() || markerInfo.size() <= 0) {
            res.reasonCode = QStringLiteral("PUBLISH_MARKER_INVALID");
            res.message = QStringLiteral("Completion marker .published is empty or not a regular file: %1").arg(markerPath);
            return res;
        }
        QString jsonErr;
        if (!readJsonObjectFile(markerPath, &res.markerJson, &jsonErr)) {
            res.reasonCode = QStringLiteral("PUBLISH_MARKER_INVALID");
            res.message = QStringLiteral("Invalid .published marker JSON: %1").arg(jsonErr);
            return res;
        }
        const QString markerRunId = res.markerJson.value(QLatin1String("run_id")).toString().trimmed();
        if (markerRunId.isEmpty()) {
            res.reasonCode = QStringLiteral("PUBLISH_MARKER_INVALID");
            res.message = QStringLiteral("Completion marker .published is missing non-empty run_id");
            return res;
        }
        const QJsonValue filesVal = res.markerJson.value(QLatin1String("files"));
        if (!filesVal.isArray() || filesVal.toArray().isEmpty()) {
            res.reasonCode = QStringLiteral("PUBLISH_MARKER_INVALID");
            res.message = QStringLiteral("Completion marker .published is missing non-empty files list");
            return res;
        }

        QSet<QString> listedSet;
        for (const QJsonValue &fv : filesVal.toArray()) {
            if (!fv.isString()) {
                res.reasonCode = QStringLiteral("PUBLISH_MARKER_INVALID");
                res.message = QStringLiteral("Completion marker .published contains non-string file entry");
                return res;
            }
            const QString rel = fv.toString();
            if (!isSafeRelativeArtifactPath(rel)) {
                res.reasonCode = QStringLiteral("PUBLISH_MARKER_INVALID");
                res.message = QStringLiteral("Completion marker .published contains unsafe path: %1").arg(rel);
                return res;
            }
            listedSet.insert(rel);
            if (!coreSet.contains(rel) && !extraMarkerSet.contains(rel)) {
                extraMarkerSet.insert(rel);
                extraMarkerFiles.append(rel);
            }
        }
        for (const QString &core : coreRequiredFiles()) {
            if (!listedSet.contains(core)) {
                res.reasonCode = QStringLiteral("PUBLISH_MARKER_INCOMPLETE");
                res.message = QStringLiteral("Completion marker .published omits required artifact: %1").arg(core);
                return res;
            }
        }
    } else {
        if (policy != ArchivePolicy::AllowLegacyUnmarked) {
            res.reasonCode = QStringLiteral("PUBLISH_MARKER_MISSING");
            res.message = QStringLiteral("Missing .published completion marker in %1; archive is incomplete or unpublished").arg(reportDir);
            return res;
        }
        res.isLegacyUnmarked = true;
    }

    // Verify core report files exist as regular non-empty files inside reportDir first
    const QString canonicalBase = QFileInfo(reportDir).canonicalFilePath();
    for (const QString &rel : coreFiles) {
        const QString fullPath = baseDir.filePath(rel);
        const QFileInfo fi(fullPath);
        if (!fi.exists() || !fi.isFile() || fi.size() <= 0) {
            res.missingFiles.append(rel);
            continue;
        }
        if (!canonicalBase.isEmpty()) {
            const QString canonicalFile = fi.canonicalFilePath();
            if (!canonicalFile.startsWith(canonicalBase + QLatin1Char('/'))) {
                res.reasonCode = QStringLiteral("PUBLISH_MARKER_INVALID");
                res.message = QStringLiteral("Archived artifact escapes report directory: %1").arg(rel);
                return res;
            }
        }
    }
    if (!res.missingFiles.isEmpty()) {
        res.reasonCode = QStringLiteral("REPORT_ARCHIVE_INCOMPLETE");
        res.message = QStringLiteral("Report archive %1 is missing or has empty required files: %2")
                          .arg(reportDir, res.missingFiles.join(QStringLiteral(", ")));
        return res;
    }

    // Parse and verify result.json
    QString jsonErr;
    if (!readJsonObjectFile(baseDir.filePath(QStringLiteral("result.json")), &res.resultJson, &jsonErr)) {
        res.reasonCode = QStringLiteral("RESULT_JSON_INVALID");
        res.message = jsonErr;
        return res;
    }
    res.runId = res.resultJson.value(QLatin1String("run_id")).toString().trimmed();
    if (res.runId.isEmpty()) {
        res.reasonCode = QStringLiteral("RESULT_JSON_INVALID");
        res.message = QStringLiteral("result.json is missing non-empty run_id");
        return res;
    }
    res.verdict = res.resultJson.value(QLatin1String("summary")).toObject()
                      .value(QLatin1String("verdict")).toString().trimmed();

    if (markerExists) {
        const QString markerRunId = res.markerJson.value(QLatin1String("run_id")).toString().trimmed();
        if (res.runId != markerRunId) {
            res.reasonCode = QStringLiteral("ARCHIVE_RUN_ID_MISMATCH");
            res.message = QStringLiteral("Archive run_id mismatch (.published=%1 vs result.json=%2)")
                              .arg(markerRunId, res.runId);
            return res;
        }
        const QString markerVerdict = res.markerJson.value(QLatin1String("verdict")).toString().trimmed();
        if (!markerVerdict.isEmpty() && !res.verdict.isEmpty() && res.verdict != markerVerdict) {
            res.reasonCode = QStringLiteral("ARCHIVE_VERDICT_MISMATCH");
            res.message = QStringLiteral("Archive verdict mismatch (.published=%1 vs result.json=%2)")
                              .arg(markerVerdict, res.verdict);
            return res;
        }
    }

    // Verify replay_bundle JSON files are parseable objects AND cross-consistent with result.json (T7)
    QJsonObject recipeObj;
    if (!readJsonObjectFile(baseDir.filePath(QStringLiteral("replay_bundle/replay_recipe.json")), &recipeObj, &jsonErr)) {
        res.reasonCode = QStringLiteral("REPLAY_BUNDLE_INVALID");
        res.message = QStringLiteral("Invalid replay_bundle/replay_recipe.json: %1").arg(jsonErr);
        return res;
    }
    QJsonObject locatorObj;
    if (!readJsonObjectFile(baseDir.filePath(QStringLiteral("replay_bundle/payload_locator.json")), &locatorObj, &jsonErr)) {
        res.reasonCode = QStringLiteral("REPLAY_BUNDLE_INVALID");
        res.message = QStringLiteral("Invalid replay_bundle/payload_locator.json: %1").arg(jsonErr);
        return res;
    }
    QJsonObject baselineObj;
    if (!readJsonObjectFile(baseDir.filePath(QStringLiteral("replay_bundle/baseline_metrics.json")), &baselineObj, &jsonErr)) {
        res.reasonCode = QStringLiteral("REPLAY_BUNDLE_INVALID");
        res.message = QStringLiteral("Invalid replay_bundle/baseline_metrics.json: %1").arg(jsonErr);
        return res;
    }

    const QJsonObject planObj = res.resultJson.value(QLatin1String("plan")).toObject();
    const QJsonObject manObj = res.resultJson.value(QLatin1String("manifest")).toObject();

    // 1. Cross-check replay_recipe.json against result.json
    const QString recipeRunId = recipeObj.value(QLatin1String("run_id")).toString().trimmed();
    if (recipeRunId.isEmpty() || recipeRunId != res.runId) {
        res.reasonCode = QStringLiteral("ARCHIVE_CROSS_FILE_MISMATCH");
        res.message = QStringLiteral("replay_recipe.json run_id mismatch (%1 vs result.json %2)")
                          .arg(recipeRunId, res.runId);
        return res;
    }
    const QString resEntryId = res.resultJson.value(QLatin1String("entry_id")).toString();
    if (recipeObj.value(QLatin1String("entry_id")).toString() != resEntryId) {
        res.reasonCode = QStringLiteral("ARCHIVE_CROSS_FILE_MISMATCH");
        res.message = QStringLiteral("replay_recipe.json entry_id mismatch (%1 vs %2)")
                          .arg(recipeObj.value(QLatin1String("entry_id")).toString(), resEntryId);
        return res;
    }
    if (recipeObj.value(QLatin1String("app_profile")).toString() != planObj.value(QLatin1String("app_profile")).toString()
        || recipeObj.value(QLatin1String("template_version")).toString() != planObj.value(QLatin1String("template_version")).toString()) {
        res.reasonCode = QStringLiteral("ARCHIVE_CROSS_FILE_MISMATCH");
        res.message = QStringLiteral("replay_recipe.json profile/template_version mismatch with result.json");
        return res;
    }
    if (recipeObj.value(QLatin1String("cases")) != planObj.value(QLatin1String("cases"))) {
        res.reasonCode = QStringLiteral("ARCHIVE_CROSS_FILE_MISMATCH");
        res.message = QStringLiteral("replay_recipe.json cases do not match result.json plan.cases");
        return res;
    }

    // 2. Cross-check baseline_metrics.json against result.json
    const QString baselineRunId = baselineObj.value(QLatin1String("run_id")).toString().trimmed();
    if (baselineRunId.isEmpty() || baselineRunId != res.runId) {
        res.reasonCode = QStringLiteral("ARCHIVE_CROSS_FILE_MISMATCH");
        res.message = QStringLiteral("baseline_metrics.json run_id mismatch (%1 vs result.json %2)")
                          .arg(baselineRunId, res.runId);
        return res;
    }
    if (baselineObj.value(QLatin1String("telemetry")) != res.resultJson.value(QLatin1String("telemetry"))) {
        res.reasonCode = QStringLiteral("ARCHIVE_CROSS_FILE_MISMATCH");
        res.message = QStringLiteral("baseline_metrics.json telemetry does not match result.json telemetry");
        return res;
    }

    // 3. Cross-check payload_locator.json against result.json manifest (original installer file still not required on disk)
    if (locatorObj.value(QLatin1String("source_sha256")).toString() != manObj.value(QLatin1String("input_sha256")).toString()
        || locatorObj.value(QLatin1String("source_type")).toString() != manObj.value(QLatin1String("input_type")).toString()
        || locatorObj.value(QLatin1String("source_path")).toString() != manObj.value(QLatin1String("input_path")).toString()) {
        res.reasonCode = QStringLiteral("ARCHIVE_CROSS_FILE_MISMATCH");
        res.message = QStringLiteral("payload_locator.json metadata does not match result.json manifest");
        return res;
    }

    // Core report and cross-file metadata are valid & readable (T7)
    res.reportReadable = true;

    // 4. T7: Verify EVERY declared evidence artifact in .published / result.json / baseline_metrics.json exists & is non-empty!
    QStringList declaredEvidence;
    QSet<QString> declaredSet;
    auto addDeclared = [&](const QString &raw) {
        const QString p = raw.trimmed();
        if (p.isEmpty() || declaredSet.contains(p)) return;
        declaredSet.insert(p);
        declaredEvidence.append(p);
    };

    for (const QString &rel : extraMarkerFiles) {
        addDeclared(rel);
    }

    const QJsonObject evIndex = res.resultJson.value(QLatin1String("evidence_index")).toObject();
    for (auto it = evIndex.constBegin(); it != evIndex.constEnd(); ++it) {
        if (it.value().isString()) addDeclared(it.value().toString());
    }
    for (const QJsonValue &cv : res.resultJson.value(QLatin1String("cases")).toArray()) {
        for (const QJsonValue &ev : cv.toObject().value(QLatin1String("evidence_paths")).toArray()) {
            if (ev.isString()) addDeclared(ev.toString());
        }
    }
    for (const QJsonValue &dv : res.resultJson.value(QLatin1String("defects")).toArray()) {
        for (const QJsonValue &ev : dv.toObject().value(QLatin1String("evidence_paths")).toArray()) {
            if (ev.isString()) addDeclared(ev.toString());
        }
    }
    const QString dynExportPath = res.resultJson.value(QLatin1String("ai_exploration")).toObject()
                                      .value(QLatin1String("exported_profile_path")).toString();
    if (!dynExportPath.isEmpty()) addDeclared(dynExportPath);

    const QString baselineCsv = baselineObj.value(QLatin1String("telemetry_csv")).toString();
    if (!baselineCsv.isEmpty()) addDeclared(baselineCsv);

    for (const QString &rel : declaredEvidence) {
        if (!isSafeRelativeArtifactPath(rel)) {
            res.missingEvidenceFiles.append(rel);
            res.missingFiles.append(rel);
            continue;
        }
        const QString fullPath = baseDir.filePath(rel);
        const QFileInfo fi(fullPath);
        if (!fi.exists() || !fi.isFile() || fi.size() <= 0) {
            res.missingEvidenceFiles.append(rel);
            res.missingFiles.append(rel);
            continue;
        }
        if (!canonicalBase.isEmpty()) {
            const QString canonicalFile = fi.canonicalFilePath();
            if (!canonicalFile.startsWith(canonicalBase + QLatin1Char('/'))) {
                res.missingEvidenceFiles.append(rel);
                res.missingFiles.append(rel);
            }
        }
    }

    if (!res.missingEvidenceFiles.isEmpty()) {
        res.evidenceComplete = false;
        res.comparable = false;
        res.ok = false;
        res.reasonCode = QStringLiteral("ARCHIVE_EVIDENCE_MISSING");
        res.message = QStringLiteral("Report is readable, but declared evidence files are missing or empty (%1): %2")
                          .arg(res.missingEvidenceFiles.size())
                          .arg(res.missingEvidenceFiles.join(QStringLiteral(", ")));
        return res;
    }

    res.evidenceComplete = true;
    res.comparable = true;
    res.ok = true;
    res.reasonCode = QStringLiteral("OK");
    res.message = res.isLegacyUnmarked
        ? QStringLiteral("Legacy unmarked report archive verified (no .published marker)")
        : QStringLiteral("Published report archive verified");
    return res;
}

} // namespace wv
