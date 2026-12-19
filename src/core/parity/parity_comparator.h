#pragma once

#include "ai/ai_gateway.h"
#include "parity/image_diff.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>

#include <atomic>

namespace wv {

struct CaseComparisonItem {
    QString caseId;
    QString name;
    QString severity;
    QString statusA;
    QString statusB;
    QString reasonA;
    QString reasonB;
    QString classification; // "MATCH_PASS", "MATCH_FAIL", "DIVERGED_A_FAIL", "DIVERGED_B_FAIL", "INCOMPLETE_SIDE", "NON_COMPARABLE"
    bool ruleComparable = true;
    QStringList ruleDiffs;
    bool visualComparable = false;
    QString visualNonComparableReason;
    double visualSsim = 0.0;
    double visualDiffRatio = 0.0;
    int visualHamming = -1;
    QString screenshotAPath;
    QString screenshotBPath;
    QString diffImageRelPath;

    QJsonObject toJson() const;
};

struct ComparisonReport {
    QString schemaVersion = QStringLiteral("0.3");
    QString runIdA;
    QString runIdB;
    QString reportDirA;
    QString reportDirB;
    QString platformA;
    QString platformB;
    bool crossPlatformMode = false;
    QString envSummaryA;
    QString envSummaryB;

    bool functionalComparable = false;
    QString functionalNonComparableReason;
    bool visualComparable = false;
    QString visualNonComparableReason;
    bool performanceComparable = false;
    QString performanceNonComparableReason;

    QString firstDivergenceCaseId;
    QString firstDivergenceDetail;
    QString attributionNote; // Never auto-attributes single-side failure to Wine bug without verified comparability

    QStringList selectedCaseIds;
    QStringList unselectedCaseIds;
    QStringList missingSelectedCaseIds;
    QStringList commonFailCaseIds; // R2: Explicit list of MATCH_FAIL cases (separate from newly diverged regressions)
    QStringList approvedScopeCaseIds;      // Review-7 #7: Approved scope when Run A is a partial-scope baseline
    QStringList outOfApprovedScopeCaseIds; // Review-7 #7: Target cases outside approved_scope_case_ids
    QString schemaCompatibilityNotice;     // Non-empty when comparing legacy 0.2 vs 0.3 runs
    bool regressionGatePassed = false;
    QString regressionGateReason;

    QJsonObject performanceComparison;
    QJsonObject aiDiffAnalysis; // IP-5 advisory cross-platform diff analysis (read-only)
    QList<CaseComparisonItem> cases;

    QJsonObject toJson() const;
};

class ParityComparator {
public:
    static bool compareRuns(const QString &reportDirA,
                            const QString &reportDirB,
                            const QString &outputDir,
                            ComparisonReport *reportOut,
                            QString *errorOut,
                            bool allowLegacyUnmarked = false,
                            const QStringList &selectedCaseIds = {},
                            AiGateway *aiGateway = nullptr,
                            const std::atomic<bool> *cancelFlag = nullptr);

    static QString renderMarkdown(const ComparisonReport &report);
};

} // namespace wv
