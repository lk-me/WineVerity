#pragma once

#include "model/types.h"
#include "plan/action_registry.h"
#include "plan/plan_compiler.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

namespace wv {

enum class VerificationBasis {
    DocSpecified,
    WindowsVerified,
    InferredUnconfirmed
};

enum class ReviewStatus {
    Confirmed,
    PendingReview,
    Conflict
};

QString toString(VerificationBasis v);
bool parseVerificationBasis(const QString &s, VerificationBasis *out);

QString toString(ReviewStatus v);
bool parseReviewStatus(const QString &s, ReviewStatus *out);

struct ProductSourceRecord {
    QString sourceId;
    QString sourceType;     // "local_doc", "release_notes", "help_manual", "sop", "url"
    QString location;       // local path or reference URL
    QString section;
    QString contentSha256;
    QString excerpt;
    QString capturedAtIso;

    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &obj, ProductSourceRecord *out, QString *errOut = nullptr);
};

struct ProductRequirement {
    QString reqId;
    QString title;
    QStringList applicableVersions; // e.g. ["*"], ["12.1.*"], ["12.1.0.15712"]
    QString sourceId;
    QString section;
    QString sourceExcerpt;
    VerificationBasis verificationBasis = VerificationBasis::DocSpecified;
    ReviewStatus reviewStatus = ReviewStatus::PendingReview;
    QString reviewNote;
    CategoryId category = CategoryId::Interaction;
    Severity severity = Severity::P1;
    bool required = true;
    QStringList preconditions;
    QStringList operations;
    QStringList expectedObservableStates;
    QStringList forbiddenActions;
    QStringList mappedCaseIds;
    QStringList suggestedActions;

    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &obj, ProductRequirement *out, QString *errOut = nullptr);
};

struct ProductRequirementsSpec {
    QString schemaVersion = QStringLiteral("0.2");
    QString appId;
    QStringList appAliases;   // R8: explicit package / product aliases allowed for auto-discovery
    QString entryId;
    QStringList entryAliases; // R8: explicit entry / executable aliases allowed for auto-discovery
    QString productName;
    QString productVersion;
    QString edition;
    QString language;
    QString arch;
    QString targetProfileId;
    QList<ProductSourceRecord> sources;
    QList<ProductRequirement> requirements;

    // Runtime metadata (not persisted inside JSON content hash)
    QString filePath;
    QString specSha256;

    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &obj, ProductRequirementsSpec *out, QString *errOut = nullptr);
};

struct ProductIdentity {
    QString appId;
    QString entryId;
    QString productName;
    QString productVersion;
    QString edition;
    QString language;
    QString arch;

    QJsonObject toJson() const;
};

struct RequirementCoverageSummary {
    bool specLoaded = false;
    QString specPath;
    QString specSha256;
    ProductIdentity detectedIdentity;
    QString specVersion;
    bool productIdentityMatched = false;
    QString identityMismatchReason;
    bool productVersionMatched = false;
    QString versionMismatchReason;

    int totalRequirements = 0;
    int applicableRequirements = 0;
    QStringList plannedLinkedIds;   // R8: requirements linked to cases in the frozen plan
    QStringList executedPassedIds;  // R8: requirements whose linked cases actually executed and PASSED
    QStringList confirmedCoveredIds;
    QStringList confirmedUncoveredIds;
    QStringList pendingReviewIds;
    QStringList conflictIds;
    QStringList inferredUnconfirmedIds;
    QStringList docSpecifiedIds;
    QStringList windowsVerifiedIds;
    QStringList sourceDriftWarnings;
    QStringList uncoveredBusinessScope;
    QStringList affectedByChangeIds;
    QStringList warnings;

    QJsonObject toJson() const;
};

class RequirementsSpecManager {
public:
    static bool loadFromFile(const QString &filePath,
                             ProductRequirementsSpec *specOut,
                             QString *errorOut);

    static bool saveToFile(const QString &filePath,
                           const ProductRequirementsSpec &spec,
                           QString *errorOut);

    static bool validate(const ProductRequirementsSpec &spec,
                         QStringList *errorsOut);

    static ProductIdentity detectProductIdentity(const AppManifest &manifest,
                                                 const CandidateEntry &entry);

    static bool versionMatchesPattern(const QString &detectedVersion,
                                      const QString &pattern);

    static bool isRequirementApplicable(const ProductRequirement &req,
                                        const QString &detectedVersion);

    // Discovers a reviewed profiles/apps/<app>/<entry>/requirements.json without
    // polluting Profile auto-discovery.
    static QString discoverForEntry(const QString &profilesDir,
                                    const AppManifest &manifest,
                                    const CandidateEntry &entry,
                                    const QString &profileId);

    // Parses local product documentation / release notes (Markdown or plain text) into a
    // structured requirements spec with SHA-256 source fingerprints.
    static bool extractFromProductDoc(const QString &docPath,
                                      const QString &appId,
                                      const QString &entryId,
                                      const QString &productName,
                                      const QString &targetProfileId,
                                      const QString &edition,
                                      const QString &language,
                                      const QString &arch,
                                      ProductRequirementsSpec *specOut,
                                      QString *errorOut);

    // Compares updated documentation or a new product version against an existing reviewed spec.
    // ONLY affected requirements are marked pending_review; unaffected confirmed items stay confirmed.
    static bool detectDocOrVersionChanges(const ProductRequirementsSpec &existing,
                                          const QString &updatedDocPath,
                                          const QString &newDetectedVersion,
                                          ProductRequirementsSpec *updatedOut,
                                          QStringList *affectedReqIdsOut,
                                          QString *errorOut);

    // Generates P0-P3 TestCaseSpec drafts mapped to ActionRegistry actions with requirement_ids links.
    // Unconfirmed / inferred items are clearly marked and never promoted as authoritative product defects.
    static QList<TestCaseSpec> generateDraftCases(const ProductRequirementsSpec &spec,
                                                  const ActionRegistry *registry,
                                                  QStringList *warningsOut = nullptr);

    // Evaluates requirement coverage of a compiled TestPlan.
    // If spec is null/unloaded, baseline still runs and uncovered_business_scope is reported explicitly.
    static RequirementCoverageSummary evaluatePlanCoverage(const ProductRequirementsSpec *spec,
                                                           const TestPlan &plan,
                                                           const AppManifest &manifest,
                                                           const CandidateEntry &entry);
};

} // namespace wv
