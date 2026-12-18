#pragma once

#include <QJsonObject>
#include <QString>
#include <QStringList>

namespace wv {

enum class ArchivePolicy {
    // Default strict mode: requires a valid .published completion marker whose run_id/verdict
    // match result.json, and requires every listed + core artifact file to exist and be non-empty.
    StrictPublished,
    // Explicit legacy compatibility opt-in: ONLY accepted when .published does not exist at all,
    // and still requires result.json + report.md + complete replay_bundle/* to be present and valid.
    // A present-but-corrupt .published marker is ALWAYS rejected even in this mode.
    AllowLegacyUnmarked,
};

struct ArchiveValidationResult {
    bool ok = false;
    bool reportReadable = false;   // T7: core JSON/MD + cross-file consistency valid
    bool evidenceComplete = false; // T7: every declared event/screenshot/telemetry/evidence file exists & non-empty
    bool comparable = false;       // T7: eligible for parity comparison
    bool isLegacyUnmarked = false;
    QString reasonCode;
    QString message;
    QString runId;
    QString verdict;
    QJsonObject resultJson;
    QJsonObject markerJson;
    QStringList missingFiles;
    QStringList missingEvidenceFiles;
};

// Shared report archive integrity validator used by both ReportWriter::verifyArchivedReplay()
// and ParityComparator::compareRuns() (R5). Does not require original installer files on disk.
class ArchiveValidator {
public:
    static QStringList coreRequiredFiles();

    static ArchiveValidationResult validateReportDir(
        const QString &reportDir,
        ArchivePolicy policy = ArchivePolicy::StrictPublished);
};

} // namespace wv
