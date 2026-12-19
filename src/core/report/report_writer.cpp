#include "report/report_writer.h"

#include "arch/arch_probe.h"
#include "regression/regression_pack.h"
#include "report/archive_validator.h"

#include <QAbstractTextDocumentLayout>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFont>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMarginsF>
#include <QPageLayout>
#include <QPageSize>
#include <QPdfWriter>
#include <QRegularExpression>
#include <QTextDocument>
#include <QUuid>

#include <cstdio>
#include <unistd.h>

namespace wv {

namespace {

class DefaultReportStorage final : public IReportStorage {
public:
    bool ensureDir(const QString &dirPath, QString *errorOut) override {
        if (errorOut) errorOut->clear();
        if (dirPath.isEmpty()) {
            if (errorOut) *errorOut = QStringLiteral("Report directory path is empty");
            return false;
        }
        const QFileInfo fi(dirPath);
        if (fi.exists() && !fi.isDir()) {
            if (errorOut) *errorOut = QStringLiteral("Path exists and is not a directory: %1").arg(dirPath);
            return false;
        }
        if (!QDir().mkpath(dirPath)) {
            if (errorOut) *errorOut = QStringLiteral("Failed to create directory: %1").arg(dirPath);
            return false;
        }
        if (!QFileInfo(dirPath).isDir() || !QFileInfo(dirPath).isWritable()) {
            if (errorOut) *errorOut = QStringLiteral("Directory is not writable: %1").arg(dirPath);
            return false;
        }
        return true;
    }

    bool appendBytes(const QString &filePath, const QByteArray &bytes, QString *errorOut) override {
        if (errorOut) errorOut->clear();
        QFile f(filePath);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Append)) {
            if (errorOut) *errorOut = QStringLiteral("Cannot open file for append: %1 (%2)").arg(filePath, f.errorString());
            return false;
        }
        if (f.write(bytes) != bytes.size() || !f.flush()) {
            const QString err = f.errorString();
            f.close();
            if (errorOut) *errorOut = QStringLiteral("Failed to append complete bytes to %1 (%2)").arg(filePath, err);
            return false;
        }
        f.close();
        return true;
    }

    bool writeAtomic(const QString &filePath, const QByteArray &bytes, QString *errorOut) override {
        if (errorOut) errorOut->clear();
        const QString tmpPath = filePath + QStringLiteral(".tmp.%1").arg(QUuid::createUuid().toString(QUuid::Id128).left(8));
        QFile f(tmpPath);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            if (errorOut) *errorOut = QStringLiteral("Cannot open temporary file for write: %1 (%2)").arg(tmpPath, f.errorString());
            return false;
        }
        if (f.write(bytes) != bytes.size() || !f.flush()) {
            const QString err = f.errorString();
            f.close();
            QFile::remove(tmpPath);
            if (errorOut) *errorOut = QStringLiteral("Failed to write complete content to: %1 (%2)").arg(tmpPath, err);
            return false;
        }
        f.close();
        if (!renameFile(tmpPath, filePath, errorOut)) {
            QFile::remove(tmpPath);
            return false;
        }
        return true;
    }

    bool renameFile(const QString &srcPath, const QString &dstPath, QString *errorOut) override {
        if (errorOut) errorOut->clear();
        const QByteArray srcNative = QFile::encodeName(srcPath);
        const QByteArray dstNative = QFile::encodeName(dstPath);
        if (std::rename(srcNative.constData(), dstNative.constData()) != 0) {
            if (errorOut) *errorOut = QStringLiteral("Atomic rename failed: %1 -> %2").arg(srcPath, dstPath);
            return false;
        }
        return true;
    }

    bool verifyNonEmptyFile(const QString &filePath, QString *errorOut) override {
        if (errorOut) errorOut->clear();
        const QFileInfo fi(filePath);
        if (!fi.isFile() || !fi.isReadable() || fi.size() <= 0) {
            if (errorOut) *errorOut = QStringLiteral("Staged artifact missing or empty: %1").arg(filePath);
            return false;
        }
        return true;
    }

    bool removeFile(const QString &filePath) override {
        if (!QFileInfo::exists(filePath)) return true;
        return QFile::remove(filePath);
    }

    bool removeDirRecursive(const QString &dirPath) override {
        if (!QFileInfo::exists(dirPath)) return true;
        return QDir(dirPath).removeRecursively();
    }
};

QString fmtMs(qint64 ms) {
    return (ms < 0) ? QStringLiteral("未采到") : QStringLiteral("%1 ms").arg(ms);
}

QString categoryLabelZh(CategoryId c) {
    switch (c) {
    case CategoryId::Lifecycle:   return QStringLiteral("生命周期与稳定性 (CAT_LIFECYCLE)");
    case CategoryId::Interaction: return QStringLiteral("操作交互 (CAT_INTERACTION)");
    case CategoryId::Network:     return QStringLiteral("网络连接 (CAT_NETWORK)");
    case CategoryId::Render:      return QStringLiteral("页面渲染 (CAT_RENDER)");
    case CategoryId::Service:     return QStringLiteral("服务与进程 (CAT_SERVICE)");
    case CategoryId::Stress:      return QStringLiteral("高频压力与异常恢复 (CAT_STRESS)");
    }
    return toString(c);
}

} // namespace

IReportStorage &ReportWriter::defaultStorage() {
    static DefaultReportStorage instance;
    return instance;
}

QString ReportWriter::generateRunId(const QString &slugHint) {
    QString slug = slugHint.toLower();
    slug.replace(QRegularExpression(QStringLiteral("[^a-z0-9_-]+")), QStringLiteral("-"));
    slug.remove(QRegularExpression(QStringLiteral("^-+|-+$")));
    if (slug.isEmpty()) slug = QStringLiteral("run");
    if (slug.size() > 32) slug = slug.left(32);

    const QString ts = QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyyMMddTHHmmsszzzZ"));
    const QString uniq = QUuid::createUuid().toString(QUuid::Id128).left(8);
    return QStringLiteral("%1_%2_%3").arg(slug, ts, uniq);
}

bool ReportWriter::ensureReportTree(const QString &reportDir,
                                    QString *errorOut,
                                    IReportStorage *storage) {
    if (errorOut) errorOut->clear();
    IReportStorage &st = storage ? *storage : defaultStorage();
    const QStringList dirs = {
        reportDir,
        reportDir + QStringLiteral("/replay_bundle"),
        reportDir + QStringLiteral("/replay_bundle/needles"),
        reportDir + QStringLiteral("/assets"),
        reportDir + QStringLiteral("/assets/screenshots"),
    };
    for (const QString &d : dirs) {
        if (!st.ensureDir(d, errorOut)) {
            return false;
        }
    }
    return true;
}

bool ReportWriter::appendEvent(const QString &reportDir,
                               const QJsonObject &eventObj,
                               QString *errorOut,
                               IReportStorage *storage) {
    if (errorOut) errorOut->clear();
    IReportStorage &st = storage ? *storage : defaultStorage();
    const QString path = reportDir + QStringLiteral("/events.jsonl");
    const QByteArray line = QJsonDocument(eventObj).toJson(QJsonDocument::Compact) + '\n';
    return st.appendBytes(path, line, errorOut);
}

QString ReportWriter::renderMarkdown(const RunResult &run) {
    QString md;
    md.reserve(8192);

    const QString titleApp = run.appName.isEmpty() ? run.entryId : run.appName;
    md += QStringLiteral("# WineVerity 自动化测试报告 · %1 %2\n\n").arg(titleApp, run.appVersion);

    md += QStringLiteral("## 1. 测试总览\n");
    if (run.isLegacyReport) {
        md += QStringLiteral("> **[历史报告兼容提示]** 本报告原始格式为 Schema `%1`（未区分动作派发与业务验证），已按 Schema `0.3` 只读口径重算实际执行率与阻塞根因。\n\n")
                  .arg(run.legacySchemaVersion.isEmpty() ? QStringLiteral("0.2") : run.legacySchemaVersion);
    }
    md += QStringLiteral("- **实际执行率**：**%1** · **有效验证率**：**%2** · 计划 %3 / 适用 %4 / 选中 %5（用户筛除 %6）\n")
              .arg(run.summary.actualExecutionRateText.isEmpty() ? QStringLiteral("N/A") : run.summary.actualExecutionRateText,
                   run.summary.effectiveVerificationRateText.isEmpty() ? QStringLiteral("N/A") : run.summary.effectiveVerificationRateText)
              .arg(run.summary.plannedCount)
              .arg(run.summary.applicableCount)
              .arg(run.summary.selectedCount)
              .arg(run.summary.userExcludedCount);
    if (!run.summary.topBlockReasons.isEmpty()) {
        QStringList topParts;
        for (const auto &br : run.summary.topBlockReasons) {
            QString item = QStringLiteral("`%1` × %2").arg(br.reasonCode).arg(br.count);
            if (br.attribution != FailureAttribution::None) {
                item += QStringLiteral(" [%1]").arg(toString(br.attribution));
            }
            if (!br.rootCauseCase.isEmpty()) {
                item += QStringLiteral(" (根因=%1)").arg(br.rootCauseCase);
            }
            topParts.append(item);
        }
        md += QStringLiteral("- **阻塞根因 Top3**：%1\n").arg(topParts.join(QStringLiteral(" · ")));
    }
    if (run.preflightBlocked) {
        md += QStringLiteral("- **预检阻断 (`PREFLIGHT_BLOCKED`, 归因=`%1`)**：%2（未展开执行用例）\n")
                  .arg(toString(run.preflightBlockAttribution == FailureAttribution::None
                                    ? FailureAttribution::Env
                                    : run.preflightBlockAttribution),
                       run.preflightBlockReason.isEmpty() ? QStringLiteral("AI 或环境预检失败") : run.preflightBlockReason);
    }
    if (run.fatalEnvBlocked) {
        md += QStringLiteral("- **环境/框架阻断 (`ENV_BLOCKED`)**：%1（未计入应用缺陷）\n")
                  .arg(run.fatalEnvReason.isEmpty() ? QStringLiteral("检测到环境阻断") : run.fatalEnvReason);
    }
    if (run.runAnomaly) {
        md += QStringLiteral("- **运行异常熔断 (`RUN_ANOMALY`)**：`%1`\n").arg(run.runAnomalyReason);
    }
    md += QStringLiteral("- **任务**：`%1` · **入口**：`%2` · **时间**：%3 至 %4 · **耗时**：%5 ms\n")
              .arg(run.runId,
                   run.entryId.isEmpty() ? QStringLiteral("<未确定>") : run.entryId,
                   run.startedAtIso,
                   run.finishedAtIso)
              .arg(run.durationMs);
    md += QStringLiteral("- **验证范围**：解包=`%1` / 原入口=`%2` / 功能=`%3` / 完整安装=`%4`\n")
              .arg(run.verificationScope.value(QLatin1String("unpack")).toString(QStringLiteral("not_run")),
                   run.verificationScope.value(QLatin1String("original_entry")).toString(QStringLiteral("not_run")),
                   run.verificationScope.value(QLatin1String("functional")).toString(QStringLiteral("not_run")),
                   run.verificationScope.value(QLatin1String("full_install")).toString(QStringLiteral("not_verified_in_l1")));
    md += QStringLiteral("- **结论**：`%1`（%2） · **运行**：`%3` · **清理**：`%4`%5\n")
              .arg(toString(run.summary.verdict),
                   run.summary.verdictReason,
                   toString(run.runStatus),
                   toString(run.cleanupStatus),
                   run.cleanupDetail.isEmpty() ? QString() : QStringLiteral("（%1）").arg(run.cleanupDetail));
    md += QStringLiteral("- **配置**：%1 · `%2` · AI=%3 · 登录策略=`%4`\n")
              .arg(run.displayMode,
                   toString(run.intensity),
                   run.aiEnabled ? QStringLiteral("启用 (%1)").arg(run.aiModel) : QStringLiteral("关闭"),
                   run.loginStrategy);
    // Review-7 Addendum #4: Explicit PrivacyGuard vision upload disclosure whenever vision is active
    if (run.aiEnabled && run.capabilityReport.value(QLatin1String("vision_model_available")).toBool(false)) {
        const QString vModel = run.capabilityReport.value(QLatin1String("vision_probe_model")).toString(run.aiModel);
        md += QStringLiteral("- **视觉隐私脱敏声明**：截图已经过 PrivacyGuard 脱敏，并上传给 %1\n")
                  .arg(vModel.isEmpty() ? run.aiModel : vModel);
    }
    // Review-7 A3 + Addendum #2/#3: CapabilityReport & Two-Stage Plan Summary (ai_parsed vs doc_derived split)
    if (!run.capabilityReport.isEmpty()) {
        const QString vStatus = run.capabilityReport.value(QLatin1String("vision_probe_status")).toString(QStringLiteral("NOT_PROBED"));
        const QString vModel = run.capabilityReport.value(QLatin1String("vision_probe_model")).toString();
        const qint64 vLat = static_cast<qint64>(run.capabilityReport.value(QLatin1String("vision_probe_latency_ms")).toDouble(-1));
        md += QStringLiteral("- **运行时能力预检 (`CapabilityReport`)**：控件树=%1（%2 控件 / %3 功能区） · KeyTips=%4 · 离线 OCR=%5（chi_sim=%6） · 视觉探测=`%7`%8 · Unicode=`%9`\n")
                  .arg(run.capabilityReport.value(QLatin1String("control_tree_usable")).toBool(false) ? QStringLiteral("可用") : QStringLiteral("不可用"))
                  .arg(run.capabilityReport.value(QLatin1String("control_tree_controls_count")).toInt(0))
                  .arg(run.capabilityReport.value(QLatin1String("ribbon_controls_count")).toInt(0))
                  .arg(run.capabilityReport.value(QLatin1String("keytips_available")).toBool(false) ? QStringLiteral("可用") : QStringLiteral("不可用"))
                  .arg(run.capabilityReport.value(QLatin1String("offline_ocr_available")).toBool(false) ? QStringLiteral("可用") : QStringLiteral("不可用"))
                  .arg(run.capabilityReport.value(QLatin1String("tesseract_chi_sim_available")).toBool(false) ? QStringLiteral("是") : QStringLiteral("否"))
                  .arg(vStatus)
                  .arg(vModel.isEmpty() ? QString() : QStringLiteral(" (%1, %2 ms)").arg(vModel).arg(vLat))
                  .arg(run.capabilityReport.value(QLatin1String("unicode_input_mode")).toString(QStringLiteral("unknown")));
    }
    if (!run.planPhases.isEmpty()) {
        const int aiParsed = run.planPhases.value(QLatin1String("ai_parsed_case_count")).toInt(0);
        const int docDerived = run.planPhases.value(QLatin1String("doc_derived_case_count")).toInt(0);
        const int notSup = run.planPhases.value(QLatin1String("not_supported_filtered_count")).toInt(0);
        const QString sSha = run.planPhases.value(QLatin1String("static_plan_sha256")).toString().left(12);
        const QString dSha = run.planPhases.value(QLatin1String("dynamic_plan_sha256")).toString().left(12);
        md += QStringLiteral("- **两段编排与用例来源拆分**：AI 实际返回 `%1` 条 · 内置清单派生 `%2` 条 · 编排期预过滤 `NOT_SUPPORTED` `%3` 条（`static=%4` / `dynamic=%5`）\n")
                  .arg(aiParsed).arg(docDerived).arg(notSup).arg(sSha, dSha);
    }
    md += QStringLiteral("- **固定计划（次级参考）**：适用 %1 项 · **执行通过率**：%2 · **计划覆盖率**：%3\n")
              .arg(run.summary.fixedTotal.applicable)
              .arg(run.summary.fixedExecPassRateText, run.summary.fixedCoverageRateText);
    md += QStringLiteral("- **动态新增**：适用 %1 项 · **执行通过率**：%2\n\n")
              .arg(run.summary.dynamicTotal.applicable)
              .arg(run.summary.dynamicExecPassRateText);

    // F12: Three-source breakdown table (FIXED / AI_PLANNED / DYNAMIC)
    md += QStringLiteral("| 用例来源 | 计划 | 适用 | 选中 | 筛除 | 实执 | 通过 | 失败 | 未验证 | 受阻 | 不支持 | 环境受阻 | 跳过 |\n");
    md += QStringLiteral("| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |\n");
    auto appendSrcRow = [&](const QString &label, const BucketCounts &b) {
        md += QStringLiteral("| %1 | %2 | %3 | %4 | %5 | %6 | %7 | %8 | %9 | %10 | %11 | %12 | %13 |\n")
                  .arg(label)
                  .arg(b.planned).arg(b.applicable).arg(b.selected).arg(b.userExcluded)
                  .arg(b.executed).arg(b.pass).arg(b.fail).arg(b.dispatchedUnverified)
                  .arg(b.blocked).arg(b.notSupported).arg(b.envBlocked).arg(b.skip);
    };
    appendSrcRow(QStringLiteral("固定模板 (`FIXED`)"), run.summary.fixedSourceTotal);
    appendSrcRow(QStringLiteral("AI 规划 (`AI_PLANNED`)"), run.summary.aiPlannedTotal);
    appendSrcRow(QStringLiteral("动态扩展 (`DYNAMIC`)"), run.summary.dynamicTotal);
    md += QLatin1Char('\n');

    md += QStringLiteral("## 2. 环境与软件指纹\n");
    md += QStringLiteral("| 维度 | 实际值 |\n| --- | --- |\n");
    md += QStringLiteral("| 宿主与转译 | %1 · 内核 `%2` · CPU `%3` · 架构 `%4` (`%5`) · 内存 %6 MiB · 转译器 `%7` |\n")
              .arg(run.hostEnv.osPrettyName,
                   run.hostEnv.kernelRelease,
                   run.hostEnv.cpuModel,
                   run.hostEnv.hostArch,
                   run.hostEnv.dpkgArch)
              .arg(run.hostEnv.totalMemoryMiB)
              .arg(run.hostEnv.translator);
    md += QStringLiteral("| 图形与显示 | GPU `%1` · 显示模式 `%2` |\n")
              .arg(run.hostEnv.gpuInfo.isEmpty() ? QStringLiteral("未采到") : run.hostEnv.gpuInfo,
                   run.displayMode);
    const QString effWineVer = run.hostEnv.effectiveWineVersion.isEmpty()
        ? (run.hostEnv.systemWineVersion.isEmpty() ? QStringLiteral("未采到") : run.hostEnv.systemWineVersion)
        : run.hostEnv.effectiveWineVersion;
    const QString effWinePath = run.hostEnv.effectiveWinePath.isEmpty()
        ? (run.hostEnv.systemWinePath.isEmpty() ? QStringLiteral("未采到") : run.hostEnv.systemWinePath)
        : run.hostEnv.effectiveWinePath;
    const QString effWineSrc = run.hostEnv.effectiveWineSource.isEmpty()
        ? QStringLiteral("system_default")
        : run.hostEnv.effectiveWineSource;
    md += QStringLiteral("| 运行时 Wine（实际生效） | `%1` (`%2`, 来源=`%3`) · 用户命名空间隔离 `%4` |\n")
              .arg(effWineVer, effWinePath, effWineSrc,
                   run.hostEnv.userNamespaceReady ? QStringLiteral("可用") : QStringLiteral("不可用"));
    md += QStringLiteral("| 系统默认 Wine（参考） | `%1` (`%2`) |\n")
              .arg(run.hostEnv.systemWineVersion.isEmpty() ? QStringLiteral("未采到") : run.hostEnv.systemWineVersion,
                   run.hostEnv.systemWinePath.isEmpty() ? QStringLiteral("未采到") : run.hostEnv.systemWinePath);
    md += QStringLiteral("| 应用 | 包 `%1` `%2` · 输入类型 `%3` · SHA-256 `%4` |\n")
              .arg(run.manifest.debPackage.isEmpty() ? titleApp : run.manifest.debPackage,
                   run.manifest.debVersion.isEmpty() ? run.appVersion : run.manifest.debVersion,
                   run.manifest.inputType,
                   run.manifest.inputSha256.left(16));
    md += QStringLiteral("| 用例与数据 | 分类 `%1` (`%2`) · 生命周期 `%3` · 模板版本 `%4` |\n\n")
              .arg(run.plan.appProfile, run.plan.profileDisplayName, toString(run.plan.lifecycle), run.plan.templateVersion);

    if (!run.plan.requirementsCoverage.isEmpty()) {
        const QJsonObject rc = run.plan.requirementsCoverage;
        md += QStringLiteral("### 产品说明与验收覆盖\n\n");
        if (rc.value(QLatin1String("spec_loaded")).toBool()) {
            md += QStringLiteral("- 规格文件：`%1` (SHA-256 `%2` · 版本核对=`%3`)\n")
                      .arg(rc.value(QLatin1String("spec_path")).toString(),
                           rc.value(QLatin1String("spec_sha256")).toString().left(16),
                           rc.value(QLatin1String("product_version_matched")).toBool()
                               ? QStringLiteral("匹配")
                               : QStringLiteral("不匹配: ") + rc.value(QLatin1String("version_mismatch_reason")).toString());
            md += QStringLiteral("- 计划关联：`%1` 项 · 已确认覆盖：`%2` 项 · 已执行通过：`%3` 项 · 已确认未覆盖：`%4` 项 · 待核实：`%5` 项 · 冲突：`%6` 项 · 推测待确认：`%7` 项\n")
                      .arg(rc.value(QLatin1String("planned_linked_ids")).toArray().size())
                      .arg(rc.value(QLatin1String("confirmed_covered_ids")).toArray().size())
                      .arg(rc.value(QLatin1String("executed_passed_ids")).toArray().size())
                      .arg(rc.value(QLatin1String("confirmed_uncovered_ids")).toArray().size())
                      .arg(rc.value(QLatin1String("pending_review_ids")).toArray().size())
                      .arg(rc.value(QLatin1String("conflict_ids")).toArray().size())
                      .arg(rc.value(QLatin1String("inferred_unconfirmed_ids")).toArray().size());
        } else {
            md += QStringLiteral("- 规格文件：未挂载已审核 `requirements.json`，本轮仅执行通用基线/领域模板。\n");
        }
        const QJsonArray uncov = rc.value(QLatin1String("uncovered_business_scope")).toArray();
        if (!uncov.isEmpty()) {
            md += QStringLiteral("- 未覆盖/待确认业务范围：\n");
            for (const QJsonValue &uv : uncov) {
                md += QStringLiteral("  - %1\n").arg(uv.toString());
            }
        }
        md += QStringLiteral("\n");
    }

    auto appendSummaryTables = [&](const QString &heading,
                                   const QMap<CategoryId, BucketCounts> &byCat,
                                   const QMap<Severity, BucketCounts> &bySev,
                                   const BucketCounts &tot) {
        md += QStringLiteral("### %1\n\n").arg(heading);
        md += QStringLiteral("| 功能分类 | 适用 | 通过 | 失败 | 受阻 | 跳过 | 不适用 | 执行通过率 |\n");
        md += QStringLiteral("| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |\n");
        for (auto it = byCat.constBegin(); it != byCat.constEnd(); ++it) {
            const auto &b = it.value();
            md += QStringLiteral("| %1 | %2 | %3 | %4 | %5 | %6 | %7 | %8 |\n")
                      .arg(categoryLabelZh(it.key()))
                      .arg(b.applicable).arg(b.pass).arg(b.fail).arg(b.blocked).arg(b.skip).arg(b.na)
                      .arg(b.execPassRateText());
        }
        md += QStringLiteral("| **合计** | **%1** | **%2** | **%3** | **%4** | **%5** | **%6** | **%7** |\n\n")
                  .arg(tot.applicable).arg(tot.pass).arg(tot.fail).arg(tot.blocked).arg(tot.skip).arg(tot.na)
                  .arg(tot.execPassRateText());

        md += QStringLiteral("| 用例严重程度 | 适用 | 通过 | 失败 | 受阻 | 跳过 | 不适用 | 执行通过率 |\n");
        md += QStringLiteral("| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |\n");
        for (auto it = bySev.constBegin(); it != bySev.constEnd(); ++it) {
            const auto &b = it.value();
            md += QStringLiteral("| %1 | %2 | %3 | %4 | %5 | %6 | %7 | %8 |\n")
                      .arg(severityLabelZh(it.key()))
                      .arg(b.applicable).arg(b.pass).arg(b.fail).arg(b.blocked).arg(b.skip).arg(b.na)
                      .arg(b.execPassRateText());
        }
        md += QStringLiteral("| **合计** | **%1** | **%2** | **%3** | **%4** | **%5** | **%6** | **%7** |\n\n")
                  .arg(tot.applicable).arg(tot.pass).arg(tot.fail).arg(tot.blocked).arg(tot.skip).arg(tot.na)
                  .arg(tot.execPassRateText());
    };

    md += QStringLiteral("## 3. 用例结果汇总\n\n");
    appendSummaryTables(QStringLiteral("固定计划统计"),
                        run.summary.fixedByCategory,
                        run.summary.fixedBySeverity,
                        run.summary.fixedTotal);
    if (run.summary.dynamicTotal.applicable > 0 || run.summary.dynamicTotal.na > 0) {
        appendSummaryTables(QStringLiteral("运行时动态新增统计"),
                            run.summary.dynamicByCategory,
                            run.summary.dynamicBySeverity,
                            run.summary.dynamicTotal);
    }

    md += QStringLiteral("## 4. L0 与性能\n");
    const int effReadyTimeout = (run.telemetry.effectiveReadyTimeoutMs > 0)
        ? run.telemetry.effectiveReadyTimeoutMs
        : run.plan.thresholds.readyTimeoutMs;
    const QString readyTimeoutSrc = run.telemetry.readyTimeoutSource.isEmpty()
        ? QStringLiteral("profile")
        : run.telemetry.readyTimeoutSource;
    md += QStringLiteral("- 模板释放：%1 · 首次映射：%2 · 首次就绪：%3 · 再次就绪：%4 · 实际就绪超时阈值：%5 ms (`%6`)\n")
              .arg(fmtMs(run.telemetry.templateSeedMs),
                   fmtMs(run.telemetry.firstWindowMapMs),
                   fmtMs(run.telemetry.firstReadyMs),
                   fmtMs(run.telemetry.secondReadyMs))
              .arg(effReadyTimeout)
              .arg(readyTimeoutSrc);
    const QString pssStr = run.telemetry.hasPss
        ? QStringLiteral("%1 MiB").arg(run.telemetry.peakPssMiB, 0, 'f', 1)
        : QStringLiteral("未采到 (%1)").arg(run.telemetry.pssUnavailableReason.isEmpty() ? QStringLiteral("不可读") : run.telemetry.pssUnavailableReason);
    const QString rssStr = run.telemetry.hasRss
        ? QStringLiteral("%1 MiB").arg(run.telemetry.peakRssMiB, 0, 'f', 1)
        : QStringLiteral("未采到");
    const QString cpuStr = run.telemetry.hasCpu
        ? QStringLiteral("峰值 %1%").arg(run.telemetry.peakCpuPercent, 0, 'f', 1)
        : QStringLiteral("未采到");
    md += QStringLiteral("- 内存：PSS=%1 · RSS=%2 · 趋势=`%3` · CPU：%4 · 高负载=%5 · ANR=%6\n")
              .arg(pssStr, rssStr, run.telemetry.memoryTrend, cpuStr,
                   run.telemetry.highCpuObserved ? QStringLiteral("是") : QStringLiteral("否"),
                   run.telemetry.anrDetected ? QStringLiteral("是") : QStringLiteral("否"));
    // F13: Two-stage telemetry breakdown (steady_baseline vs active_operation)
    auto formatPhaseLine = [](const QString &title, const TelemetryPhaseSummary &ph) -> QString {
        const QString pRss = ph.hasRss ? QStringLiteral("%1 MiB").arg(ph.peakRssMiB, 0, 'f', 1) : QStringLiteral("未采到");
        const QString pPss = ph.hasPss ? QStringLiteral("%1 MiB").arg(ph.peakPssMiB, 0, 'f', 1) : QStringLiteral("未采到");
        const QString pCpu = ph.hasCpu ? QStringLiteral("%1%").arg(ph.peakCpuPercent, 0, 'f', 1) : QStringLiteral("未采到");
        return QStringLiteral("- %1：样本 %2 次 · 峰值 PSS=%3 · 峰值 RSS=%4 · 峰值 CPU=%5 · 趋势=`%6`\n")
            .arg(title).arg(ph.samplesCollected).arg(pPss, pRss, pCpu,
                                                     ph.memoryTrend.isEmpty() ? QStringLiteral("insufficient_samples") : ph.memoryTrend);
    };
    md += formatPhaseLine(QStringLiteral("就绪后稳态基线 (`steady_baseline`)"), run.telemetry.steadyBaseline);
    md += formatPhaseLine(QStringLiteral("操作期全程观测 (`active_operation`)"), run.telemetry.activeOperation);
    md += QStringLiteral("- 正常退出：%1 · 回收前业务残留：%2 · 回收前僵尸进程：%3 · 框架清理：`%4`\n\n")
              .arg(fmtMs(run.telemetry.gracefulExitMs))
              .arg(run.telemetry.residualBusinessProcsBeforeCleanup)
              .arg(run.telemetry.zombieProcsBeforeCleanup)
              .arg(toString(run.cleanupStatus));

    md += QStringLiteral("## 5. 用例明细\n\n");
    if (!run.aiDocAuthoring.isEmpty()) {
        const QJsonObject recObj = run.aiDocAuthoring.value(QLatin1String("recognition")).toObject();
        const bool isKnown = recObj.value(QLatin1String("is_known_major_app")).toBool();
        const int authoredCnt = run.aiDocAuthoring.value(QLatin1String("authored_cases_count")).toInt();
        md += QStringLiteral("### 第一步：软件识别、产品使用文档与全量用例编排\n");
        md += QStringLiteral("- **目标识别**：%1（`%2` · `%3`） · **模式**：%4 · **自动生成用例**：%5 条\n")
                  .arg(recObj.value(QLatin1String("canonical_name")).toString(),
                       recObj.value(QLatin1String("software_family")).toString(),
                       recObj.value(QLatin1String("detected_version")).toString(),
                       isKnown ? QStringLiteral("已知大型软件 · 内置 AI 文档全量驱动") : QStringLiteral("未知软件 · 通用化测试框架"))
                  .arg(authoredCnt);
        const QString docRel = run.evidenceIndex.value(QLatin1String("ai_product_doc")).toString();
        const QString planCasesRel = run.evidenceIndex.value(QLatin1String("ai_planned_cases")).toString();
        if (!docRel.isEmpty() || !planCasesRel.isEmpty()) {
            md += QStringLiteral("- **文档与用例归档**：使用文档 `%1` · 全量规划用例 `%2`\n")
                      .arg(docRel.isEmpty() ? QStringLiteral("-") : docRel,
                           planCasesRel.isEmpty() ? QStringLiteral("-") : planCasesRel);
        }
        const QJsonObject byMod = run.aiDocAuthoring.value(QLatin1String("cases_by_module")).toObject();
        if (!byMod.isEmpty()) {
            QStringList parts;
            for (auto it = byMod.constBegin(); it != byMod.constEnd(); ++it) {
                parts.append(QStringLiteral("%1 (%2)").arg(it.key()).arg(it.value().toInt()));
            }
            md += QStringLiteral("- **模块分布**：%1\n").arg(parts.join(QStringLiteral(" · ")));
        }
        md += QLatin1Char('\n');
    }

    md += QStringLiteral("| 用例 ID / 名称 | 分类 | 预设等级 | 必测 | 来源 | 耗时 | 结果及原因 | 证据 |\n");
    md += QStringLiteral("| --- | --- | :---: | :---: | --- | ---: | --- | --- |\n");
    const int kInlineRowCap = 300;
    int emittedRows = 0;
    int omittedPassRows = 0;
    for (const auto &cr : run.cases) {
        const bool mustShow = (cr.status == CaseStatus::Fail || cr.status == CaseStatus::Blocked || cr.required || emittedRows < kInlineRowCap);
        if (!mustShow) {
            ++omittedPassRows;
            continue;
        }
        ++emittedRows;
        const QString resCell = cr.reasonCode.isEmpty()
            ? toString(cr.status)
            : QStringLiteral("%1 (%2)").arg(toString(cr.status), cr.reasonCode);
        const QString evCell = cr.evidencePaths.isEmpty()
            ? QStringLiteral("-")
            : cr.evidencePaths.join(QStringLiteral(", "));
        md += QStringLiteral("| `%1` %2 | `%3` | `%4` | %5 | `%6` | %7 ms | %8 | %9 |\n")
                  .arg(cr.caseId, cr.name, toString(cr.category), toString(cr.severity),
                       cr.required ? QStringLiteral("是") : QStringLiteral("否"),
                       toString(cr.source))
                  .arg(cr.durationMs)
                  .arg(resCell, evCell);
    }
    if (omittedPassRows > 0) {
        md += QStringLiteral("\n> 注：其余 %1 条非失败/非必测执行明细已归档至 `result.json`（总计 %2 条），以保持 HTML/PDF 报告轻量可读。\n")
                  .arg(omittedPassRows).arg(run.cases.size());
    }
    md += QLatin1Char('\n');

    bool hasFailedOrBlockedDetail = false;
    for (const auto &cr : run.cases) {
        if ((cr.status == CaseStatus::Fail || cr.status == CaseStatus::Blocked) && !cr.detail.trimmed().isEmpty()) {
            if (!hasFailedOrBlockedDetail) {
                md += QStringLiteral("### 失败 / 阻塞用例详情\n");
                hasFailedOrBlockedDetail = true;
            }
            const QString rc = cr.reasonCode.isEmpty() ? toString(cr.status) : cr.reasonCode;
            md += QStringLiteral("- **`%1`** (`%2`): %3\n").arg(cr.caseId, rc, cr.detail.trimmed());
        }
    }
    if (hasFailedOrBlockedDetail) {
        md += QLatin1Char('\n');
    }

    md += QStringLiteral("## 6. 确认缺陷、报错日志与待复核项\n");
    md += QStringLiteral("- 去重缺陷：%1 · P0=%2 · P1=%3 · P2=%4 · P3=%5\n")
              .arg(run.summary.totalUniqueDefects)
              .arg(run.summary.defectsBySeverity.value(Severity::P0, 0))
              .arg(run.summary.defectsBySeverity.value(Severity::P1, 0))
              .arg(run.summary.defectsBySeverity.value(Severity::P2, 0))
              .arg(run.summary.defectsBySeverity.value(Severity::P3, 0));
    for (const auto &d : run.defects) {
        if (d.attribution == FailureAttribution::Package) continue;
        md += QStringLiteral("- **%1** (`%2`, 归因=`%3`%4) · 关联用例：`%5` · 影响：%6\n")
                  .arg(d.defectId, toString(d.defectSeverity), toString(d.attribution),
                       d.reasonCode.isEmpty() ? QString() : QStringLiteral(", `%1`").arg(d.reasonCode),
                       d.caseIds.join(QStringLiteral(", ")), d.impact);
        if (!d.observed.trimmed().isEmpty() && d.observed.trimmed() != d.impact.trimmed()) {
            md += QStringLiteral("  - 观测现象：%1\n").arg(d.observed.trimmed());
        }
        if (!d.backtrace.trimmed().isEmpty()) {
            QString safeBt = d.backtrace.trimmed();
            safeBt.replace(QStringLiteral("```"), QStringLiteral("` ` `"));
            md += QStringLiteral("  - **崩溃回溯（AeDebug / winedbg --auto）**：\n```log\n%1\n```\n").arg(safeBt);
        }
    }
    // Item #9: List ExeHarbor packaging defects (PACKAGE) separately with concrete postinst xattr repair advice!
    QList<DefectRecord> pkgDefects;
    for (const auto &d : run.defects) {
        if (d.attribution == FailureAttribution::Package) pkgDefects.append(d);
    }
    if (!pkgDefects.isEmpty() || !run.packageDefectAdvice.trimmed().isEmpty()
        || run.capabilityReport.value(QLatin1String("xattr_health")).toString() == QLatin1String("PACKAGE_MISSING_XATTR")) {
        md += QStringLiteral("\n### ExeHarbor 打包缺陷（`PACKAGE`，不计入应用缺陷）\n");
        for (const auto &pd : pkgDefects) {
            md += QStringLiteral("- **%1** (`PACKAGE`, `%2`) · 关联用例：`%3` · %4\n")
                      .arg(pd.defectId,
                           pd.reasonCode.isEmpty() ? QStringLiteral("WINE_REPARSE_XATTR_MISSING") : pd.reasonCode,
                           pd.caseIds.join(QStringLiteral(", ")),
                           pd.impact);
        }
        const QString advice = !run.packageDefectAdvice.trimmed().isEmpty()
            ? run.packageDefectAdvice.trimmed()
            : QStringLiteral("建议在 ExeHarbor 打包阶段导出 template 内全部 user.WINEREPARSE 清单，并在 DEBIAN/postinst 中使用 setfattr -h -n user.WINEREPARSE 恢复，或直接实体化为标准 POSIX 相对符号链接。");
        md += QStringLiteral("- **postinst 修复建议**：%1\n").arg(advice);
    }
    if (!run.startupErrorLogExcerpt.trimmed().isEmpty()) {
        QString safeLog = run.startupErrorLogExcerpt.trimmed();
        safeLog.replace(QStringLiteral("```"), QStringLiteral("` ` `"));
        const QString srcRel = run.evidenceIndex.value(QLatin1String("wine_error_excerpt")).toString();
        md += QStringLiteral("\n### 启动与运行报错日志摘录（Wine / 启动脚本 stderr）\n");
        if (!srcRel.isEmpty()) {
            md += QStringLiteral("> 完整日志归档：`%1`（以下为自动提取并脱敏的关键报错日志）\n\n").arg(srcRel);
        }
        md += QStringLiteral("```log\n%1\n```\n").arg(safeLog);
    }
    if (!run.appStdoutExcerpt.trimmed().isEmpty()) {
        QString safeOut = run.appStdoutExcerpt.trimmed();
        safeOut.replace(QStringLiteral("```"), QStringLiteral("` ` `"));
        md += QStringLiteral("\n### 应用标准输出摘录（stdout）\n");
        md += QStringLiteral("```log\n%1\n```\n").arg(safeOut);
    }
    if (!run.warnings.isEmpty()) {
        md += QStringLiteral("\n### 告警与待复核项\n");
        for (const QString &w : run.warnings) {
            md += QStringLiteral("- %1\n").arg(w);
        }
    }
    md += QLatin1Char('\n');

    if (!run.aiExploration.isEmpty()) {
        md += QStringLiteral("## 7. AI 高强度探索、登录后深度控件发现与动态沉淀摘要（M2）\n");
        md += QStringLiteral("- 探索深度：%1 / %2 · 发现控件：%3（安全获准 %4） · 执行步骤：%5（拒绝/跳过 %6） · 视觉调用：%7\n")
                  .arg(run.aiExploration.value(QLatin1String("depth_reached")).toInt())
                  .arg(run.aiExploration.value(QLatin1String("max_depth")).toInt())
                  .arg(run.aiExploration.value(QLatin1String("controls_discovered")).toInt())
                  .arg(run.aiExploration.value(QLatin1String("controls_approved")).toInt())
                  .arg(run.aiExploration.value(QLatin1String("steps_executed")).toInt())
                  .arg(run.aiExploration.value(QLatin1String("steps_skipped_or_rejected")).toInt())
                  .arg(run.aiExploration.value(QLatin1String("vision_calls_used")).toInt());
        if (run.aiExploration.value(QLatin1String("deep_ui_crawl_ran")).toBool()) {
            md += QStringLiteral("- **登录后多级 UI 递归发现**：展开选项卡 %1 个 · 展开下拉/子菜单 %2 个 · 发现嵌套子项 %3 个 · **自动编写全量用例 %4 条**（本次实机执行抽样 %5 条；其余已编录为可回放目录，未伪造 PASS）\n")
                      .arg(run.aiExploration.value(QLatin1String("tabs_expanded")).toInt())
                      .arg(run.aiExploration.value(QLatin1String("dropdowns_expanded")).toInt())
                      .arg(run.aiExploration.value(QLatin1String("subitems_discovered")).toInt())
                      .arg(run.aiExploration.value(QLatin1String("authored_ui_cases_count")).toInt())
                      .arg(run.aiExploration.value(QLatin1String("steps_executed")).toInt());
            const QString treeRel = run.aiExploration.value(QLatin1String("discovered_tree_path")).toString();
            const QString catRel = run.aiExploration.value(QLatin1String("authored_cases_path")).toString();
            if (!treeRel.isEmpty() || !catRel.isEmpty()) {
                md += QStringLiteral("- **登录后控件树与全量用例目录归档**：控件树 `%1` · 全量用例库 `%2`\n")
                          .arg(treeRel.isEmpty() ? QStringLiteral("-") : treeRel,
                               catRel.isEmpty() ? QStringLiteral("-") : catRel);
            }
            const QJsonArray samplePaths = run.aiExploration.value(QLatin1String("sample_ui_paths")).toArray();
            if (!samplePaths.isEmpty()) {
                QStringList sp;
                for (int i = 0; i < samplePaths.size() && i < 12; ++i) sp.append(samplePaths[i].toString());
                md += QStringLiteral("- **已发现子菜单与按钮路径示例**：%1\n").arg(sp.join(QStringLiteral(" | ")));
            }
            const QJsonObject byMod = run.aiExploration.value(QLatin1String("authored_cases_by_module")).toObject();
            if (!byMod.isEmpty()) {
                md += QStringLiteral("\n| 功能区 / 菜单模块 | 自动编排用例数 |\n| --- | ---: |\n");
                for (auto it = byMod.constBegin(); it != byMod.constEnd(); ++it) {
                    md += QStringLiteral("| %1 | %2 |\n").arg(it.key()).arg(it.value().toInt());
                }
                md += QLatin1Char('\n');
            }
        }
        if (run.aiExploration.value(QLatin1String("stopped_early")).toBool()) {
            md += QStringLiteral("- 提前停止原因：`%1`\n")
                      .arg(run.aiExploration.value(QLatin1String("stopped_reason")).toString());
        }
        const QString exported = run.aiExploration.value(QLatin1String("exported_profile_path")).toString();
        if (!exported.isEmpty()) {
            md += QStringLiteral("- 沉淀用例模板（LOW 约束回放）：`%1`\n").arg(exported);
        }
        const QJsonArray vf = run.aiExploration.value(QLatin1String("visual_findings")).toArray();
        if (!vf.isEmpty()) {
            md += QStringLiteral("- IP-4 视觉疑点提示（仅供参考，不改写确定性断言）：\n");
            for (const QJsonValue &v : vf) {
                const QJsonObject fo = v.toObject();
                md += QStringLiteral("  - `[%1/%2]` %3\n")
                          .arg(fo.value(QLatin1String("kind")).toString(),
                               fo.value(QLatin1String("confidence")).toString(),
                               fo.value(QLatin1String("description")).toString());
            }
        }
        md += QLatin1Char('\n');
    }

    if (!run.aiDiagnostics.isEmpty() && run.aiDiagnostics.value(QLatin1String("ok")).toBool()) {
        md += QStringLiteral("## 8. AI 故障分析建议（IP-6，只读参考）\n");
        md += QStringLiteral("- **诊断概述**：%1\n").arg(run.aiDiagnostics.value(QLatin1String("summary")).toString());
        const QJsonArray causes = run.aiDiagnostics.value(QLatin1String("probable_causes")).toArray();
        if (!causes.isEmpty()) {
            md += QStringLiteral("- **可能根因**：\n");
            for (const QJsonValue &c : causes) {
                md += QStringLiteral("  - %1\n").arg(c.toString());
            }
        }
        const QJsonArray steps = run.aiDiagnostics.value(QLatin1String("troubleshooting_steps")).toArray();
        if (!steps.isEmpty()) {
            md += QStringLiteral("- **排查建议**：\n");
            for (const QJsonValue &s : steps) {
                md += QStringLiteral("  - %1\n").arg(s.toString());
            }
        }
        md += QLatin1Char('\n');
    }

    return md;
}

namespace {

QString escapeHtmlText(const QString &s) {
    QString out;
    out.reserve(s.size() + 16);
    for (const QChar ch : s) {
        switch (ch.unicode()) {
        case '&': out += QStringLiteral("&amp;"); break;
        case '<': out += QStringLiteral("&lt;"); break;
        case '>': out += QStringLiteral("&gt;"); break;
        case '"': out += QStringLiteral("&quot;"); break;
        default: out += ch; break;
        }
    }
    return out;
}

bool isSafeLinkUrl(const QString &url) {
    const QString u = url.trimmed().toLower();
    if (u.isEmpty()) return false;
    if (u.startsWith(QLatin1String("javascript:")) || u.startsWith(QLatin1String("data:"))) {
        return false;
    }
    return true;
}

QString renderInlineMarkdown(const QString &raw) {
    // Process inline code spans first so markers inside `...` stay literal
    QString out;
    int i = 0;
    const int n = raw.size();
    while (i < n) {
        if (raw[i] == QLatin1Char('`')) {
            const int end = raw.indexOf(QLatin1Char('`'), i + 1);
            if (end > i) {
                out += QStringLiteral("<code>") + escapeHtmlText(raw.mid(i + 1, end - i - 1)) + QStringLiteral("</code>");
                i = end + 1;
                continue;
            }
        }
        // Markdown link [text](url)
        if (raw[i] == QLatin1Char('[')) {
            const int closeBracket = raw.indexOf(QLatin1Char(']'), i + 1);
            if (closeBracket > i && closeBracket + 1 < n && raw[closeBracket + 1] == QLatin1Char('(')) {
                const int closeParen = raw.indexOf(QLatin1Char(')'), closeBracket + 2);
                if (closeParen > closeBracket + 2) {
                    const QString label = raw.mid(i + 1, closeBracket - i - 1);
                    const QString url = raw.mid(closeBracket + 2, closeParen - closeBracket - 2).trimmed();
                    if (isSafeLinkUrl(url)) {
                        out += QStringLiteral("<a href=\"%1\">%2</a>")
                                   .arg(escapeHtmlText(url), escapeHtmlText(label));
                        i = closeParen + 1;
                        continue;
                    }
                }
            }
        }
        // Strong **...**
        if (i + 1 < n && raw[i] == QLatin1Char('*') && raw[i + 1] == QLatin1Char('*')) {
            const int end = raw.indexOf(QLatin1String("**"), i + 2);
            if (end > i + 2) {
                out += QStringLiteral("<strong>") + renderInlineMarkdown(raw.mid(i + 2, end - i - 2)) + QStringLiteral("</strong>");
                i = end + 2;
                continue;
            }
        }
        // Emphasis *...*
        if (raw[i] == QLatin1Char('*') && (i + 1 < n && raw[i + 1] != QLatin1Char(' '))) {
            const int end = raw.indexOf(QLatin1Char('*'), i + 1);
            if (end > i + 1) {
                out += QStringLiteral("<em>") + escapeHtmlText(raw.mid(i + 1, end - i - 1)) + QStringLiteral("</em>");
                i = end + 1;
                continue;
            }
        }
        out += escapeHtmlText(QString(raw[i]));
        ++i;
    }
    return out;
}

QString decorateTableCellHtml(const QString &rawCell) {
    const QString t = rawCell.trimmed();
    if (t == QLatin1String("PASS")) {
        return QStringLiteral("<span style=\"color:#15803D;font-weight:700;\">PASS</span>");
    }
    if (t == QLatin1String("FAIL")) {
        return QStringLiteral("<span style=\"color:#B91C1C;font-weight:700;\">FAIL</span>");
    }
    if (t == QLatin1String("BLOCKED") || t == QLatin1String("CONDITIONAL_PASS")) {
        return QStringLiteral("<span style=\"color:#B45309;font-weight:700;\">%1</span>").arg(escapeHtmlText(t));
    }
    if (t == QLatin1String("SKIP") || t == QLatin1String("NOT_EXECUTED")) {
        return QStringLiteral("<span style=\"color:#64748B;font-weight:600;\">%1</span>").arg(escapeHtmlText(t));
    }
    return renderInlineMarkdown(t);
}

QStringList splitPipeRow(const QString &line) {
    QString s = line.trimmed();
    if (s.startsWith(QLatin1Char('|'))) s = s.mid(1);
    if (s.endsWith(QLatin1Char('|'))) s.chop(1);
    QStringList cols;
    QString cur;
    for (int i = 0; i < s.size(); ++i) {
        if (s[i] == QLatin1Char('\\') && i + 1 < s.size() && s[i + 1] == QLatin1Char('|')) {
            cur += QLatin1Char('|');
            ++i;
        } else if (s[i] == QLatin1Char('|')) {
            cols.append(cur.trimmed());
            cur.clear();
        } else {
            cur += s[i];
        }
    }
    cols.append(cur.trimmed());
    return cols;
}

bool isTableSeparatorLine(const QString &line) {
    const QString t = line.trimmed();
    if (!t.contains(QLatin1Char('|')) || !t.contains(QLatin1Char('-'))) return false;
    const QStringList cols = splitPipeRow(t);
    if (cols.isEmpty()) return false;
    static const QRegularExpression sepRx(QStringLiteral(R"(^:?-{2,}:?$)"));
    for (const QString &c : cols) {
        if (!sepRx.match(c.trimmed()).hasMatch()) return false;
    }
    return true;
}

QString pickBestCjkFontFamily() {
    QFontDatabase db;
    const QStringList families = db.families();
    static const QStringList kPreferred = {
        QStringLiteral("Noto Sans CJK SC"),
        QStringLiteral("WenQuanYi Micro Hei"),
        QStringLiteral("WenQuanYi Zen Hei"),
        QStringLiteral("Droid Sans Fallback"),
        QStringLiteral("Source Han Sans SC"),
        QStringLiteral("PingFang SC"),
        QStringLiteral("Microsoft YaHei"),
        QStringLiteral("DejaVu Sans"),
    };
    for (const QString &want : kPreferred) {
        for (const QString &avail : families) {
            if (avail.compare(want, Qt::CaseInsensitive) == 0) {
                return avail;
            }
        }
    }
    return {};
}

} // namespace

QString ReportWriter::markdownToHtml(const QString &markdown, const QString &title) {
    QString docTitle = title.trimmed();
    const QStringList lines = markdown.split(QRegularExpression(QStringLiteral("\r?\n")));
    if (docTitle.isEmpty()) {
        for (const QString &l : lines) {
            const QString t = l.trimmed();
            if (t.startsWith(QLatin1String("# "))) {
                docTitle = t.mid(2).trimmed();
                break;
            }
        }
    }
    if (docTitle.isEmpty()) {
        docTitle = QStringLiteral("WineVerity Verification Report");
    }

    QString body;
    bool inCode = false;
    QString codeBuf;
    bool inUl = false;
    bool inOl = false;
    bool inQuote = false;
    QStringList quoteLines;

    auto closeLists = [&]() {
        if (inUl) { body += QStringLiteral("</ul>\n"); inUl = false; }
        if (inOl) { body += QStringLiteral("</ol>\n"); inOl = false; }
    };
    auto flushQuote = [&]() {
        if (!inQuote) return;
        body += QStringLiteral("<blockquote>");
        for (int qi = 0; qi < quoteLines.size(); ++qi) {
            if (qi > 0) body += QStringLiteral("<br/>");
            body += renderInlineMarkdown(quoteLines[qi]);
        }
        body += QStringLiteral("</blockquote>\n");
        quoteLines.clear();
        inQuote = false;
    };

    static const QRegularExpression headingRx(QStringLiteral(R"(^(#{1,6})\s+(.+)$)"));
    static const QRegularExpression hrRx(QStringLiteral(R"(^\s*(?:---+|\*\*\*+|___+)\s*$)"));
    static const QRegularExpression ulRx(QStringLiteral(R"(^(\s*)[-*+]\s+(.+)$)"));
    static const QRegularExpression olRx(QStringLiteral(R"(^(\s*)\d+\.\s+(.+)$)"));

    for (int idx = 0; idx < lines.size(); ++idx) {
        const QString &line = lines[idx];
        const QString trimmed = line.trimmed();

        // Fenced code blocks ```
        if (trimmed.startsWith(QLatin1String("```"))) {
            flushQuote();
            closeLists();
            if (!inCode) {
                inCode = true;
                codeBuf.clear();
            } else {
                body += QStringLiteral("<pre><code>") + escapeHtmlText(codeBuf) + QStringLiteral("</code></pre>\n");
                codeBuf.clear();
                inCode = false;
            }
            continue;
        }
        if (inCode) {
            codeBuf += line + QLatin1Char('\n');
            continue;
        }

        if (trimmed.isEmpty()) {
            flushQuote();
            closeLists();
            continue;
        }

        // Blockquotes > ...
        if (trimmed.startsWith(QLatin1Char('>'))) {
            closeLists();
            inQuote = true;
            QString q = trimmed.mid(1);
            if (q.startsWith(QLatin1Char(' '))) q = q.mid(1);
            quoteLines.append(q);
            continue;
        } else {
            flushQuote();
        }

        // Headings # .. ######
        const auto hm = headingRx.match(trimmed);
        if (hm.hasMatch()) {
            closeLists();
            const int level = hm.captured(1).size();
            body += QStringLiteral("<h%1>%2</h%1>\n").arg(level).arg(renderInlineMarkdown(hm.captured(2).trimmed()));
            continue;
        }

        // Horizontal rule
        if (hrRx.match(trimmed).hasMatch()) {
            closeLists();
            body += QStringLiteral("<hr/>\n");
            continue;
        }

        // GFM Pipe Table (header row + separator row)
        if (trimmed.contains(QLatin1Char('|'))
            && idx + 1 < lines.size()
            && isTableSeparatorLine(lines[idx + 1])) {
            closeLists();
            const QStringList headers = splitPipeRow(trimmed);
            body += QStringLiteral("<table cellspacing=\"0\" cellpadding=\"6\" width=\"100%\">\n<thead><tr>");
            for (const QString &h : headers) {
                body += QStringLiteral("<th>%1</th>").arg(renderInlineMarkdown(h));
            }
            body += QStringLiteral("</tr></thead>\n<tbody>\n");
            idx += 2;
            int rowNum = 0;
            while (idx < lines.size() && lines[idx].trimmed().contains(QLatin1Char('|'))
                   && !lines[idx].trimmed().isEmpty()) {
                const QStringList cells = splitPipeRow(lines[idx]);
                const QString rowBg = (rowNum % 2 == 1)
                                          ? QStringLiteral(" style=\"background-color:#F8FAFC;\"")
                                          : QString();
                body += QStringLiteral("<tr%1>").arg(rowBg);
                for (int c = 0; c < headers.size(); ++c) {
                    const QString val = (c < cells.size()) ? cells[c] : QString();
                    body += QStringLiteral("<td>%1</td>").arg(decorateTableCellHtml(val));
                }
                body += QStringLiteral("</tr>\n");
                ++rowNum;
                ++idx;
            }
            --idx; // compensate loop increment
            body += QStringLiteral("</tbody></table>\n");
            continue;
        }

        // Unordered list
        const auto um = ulRx.match(line);
        if (um.hasMatch()) {
            if (inOl) { body += QStringLiteral("</ol>\n"); inOl = false; }
            if (!inUl) { body += QStringLiteral("<ul>\n"); inUl = true; }
            const int indent = um.captured(1).size();
            const QString padStyle = (indent >= 2) ? QStringLiteral(" style=\"margin-left:16px;\"") : QString();
            body += QStringLiteral("<li%1>%2</li>\n").arg(padStyle, renderInlineMarkdown(um.captured(2).trimmed()));
            continue;
        }

        // Ordered list
        const auto om = olRx.match(line);
        if (om.hasMatch()) {
            if (inUl) { body += QStringLiteral("</ul>\n"); inUl = false; }
            if (!inOl) { body += QStringLiteral("<ol>\n"); inOl = true; }
            body += QStringLiteral("<li>%1</li>\n").arg(renderInlineMarkdown(om.captured(2).trimmed()));
            continue;
        }

        closeLists();
        body += QStringLiteral("<p>%1</p>\n").arg(renderInlineMarkdown(trimmed));
    }

    if (inCode) {
        body += QStringLiteral("<pre><code>") + escapeHtmlText(codeBuf) + QStringLiteral("</code></pre>\n");
    }
    flushQuote();
    closeLists();

    const QString html = QStringLiteral(R"(<!DOCTYPE html>
<html lang="zh-CN">
<head>
<meta charset="utf-8"/>
<meta name="viewport" content="width=device-width, initial-scale=1.0"/>
<title>%1</title>
<style>
  body {
    font-family: "Noto Sans CJK SC", "WenQuanYi Micro Hei", "Droid Sans Fallback", "PingFang SC", "Microsoft YaHei", "DejaVu Sans", sans-serif;
    font-size: 13px;
    line-height: 1.65;
    color: #1D1D1F;
    background-color: #F5F5F7;
    margin: 0;
    padding: 24px;
  }
  .wv-doc {
    max-width: 980px;
    margin: 0 auto;
    background-color: #FFFFFF;
    border: 1px solid #E5E7EB;
    border-radius: 14px;
    padding: 28px 34px;
  }
  h1 {
    font-size: 22px;
    font-weight: 700;
    color: #0F172A;
    margin-top: 0;
    margin-bottom: 14px;
    padding-bottom: 10px;
    border-bottom: 2px solid #007AFF;
  }
  h2 {
    font-size: 16px;
    font-weight: 700;
    color: #1E293B;
    margin-top: 22px;
    margin-bottom: 10px;
    padding-bottom: 4px;
    border-bottom: 1px solid #E2E8F0;
  }
  h3, h4 {
    font-size: 14px;
    font-weight: 600;
    color: #334155;
    margin-top: 16px;
    margin-bottom: 8px;
  }
  p { margin: 8px 0; }
  ul, ol { margin: 8px 0 12px 22px; padding: 0; }
  li { margin: 4px 0; }
  blockquote {
    margin: 12px 0;
    padding: 10px 14px;
    background-color: #FFF7ED;
    border-left: 4px solid #F59E0B;
    color: #78350F;
  }
  code {
    font-family: "Noto Sans Mono", "DejaVu Sans Mono", monospace;
    font-size: 12px;
    background-color: #F1F5F9;
    color: #0F172A;
    padding: 1px 4px;
  }
  pre {
    background-color: #F8FAFC;
    border: 1px solid #E2E8F0;
    padding: 10px 12px;
    overflow-x: auto;
    font-size: 12px;
    line-height: 1.5;
  }
  table {
    width: 100%;
    border-collapse: collapse;
    margin: 12px 0 16px 0;
    font-size: 12px;
  }
  th {
    background-color: #EEF2FF;
    color: #1E293B;
    font-weight: 700;
    text-align: left;
    border: 1px solid #CBD5E1;
    padding: 7px 8px;
  }
  td {
    border: 1px solid #E2E8F0;
    padding: 6px 8px;
    vertical-align: top;
    word-break: break-word;
  }
  hr {
    border: none;
    border-top: 1px solid #E2E8F0;
    margin: 16px 0;
  }
  a { color: #007AFF; text-decoration: none; }
  @media print {
    body { background-color: #FFFFFF; padding: 0; }
    .wv-doc { border: none; padding: 0; max-width: none; }
    tr, blockquote, pre { page-break-inside: avoid; }
  }
</style>
</head>
<body>
<div class="wv-doc">
%2
</div>
</body>
</html>
)").arg(escapeHtmlText(docTitle), body);

    return html;
}

QString ReportWriter::renderHtml(const RunResult &run) {
    const QString title = QStringLiteral("WineVerity 测试报告 - %1 (%2)")
                              .arg(run.appName.isEmpty() ? QStringLiteral("Application") : run.appName,
                                   run.runId);
    return markdownToHtml(renderMarkdown(run), title);
}

bool ReportWriter::exportHtml(const QString &markdown,
                              const QString &destHtmlPath,
                              const QString &title,
                              QString *errorOut) {
    if (errorOut) errorOut->clear();
    if (destHtmlPath.trimmed().isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("Destination HTML path is empty");
        return false;
    }
    const QFileInfo fi(destHtmlPath);
    if (!QDir().mkpath(fi.absolutePath())) {
        if (errorOut) *errorOut = QStringLiteral("Failed to create output directory: %1").arg(fi.absolutePath());
        return false;
    }
    const QByteArray bytes = markdownToHtml(markdown, title).toUtf8();
    return defaultStorage().writeAtomic(destHtmlPath, bytes, errorOut);
}

bool ReportWriter::markdownToPdf(const QString &markdown,
                                 const QString &destPdfPath,
                                 const QString &title,
                                 QString *errorOut) {
    if (errorOut) errorOut->clear();
    if (destPdfPath.trimmed().isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("Destination PDF path is empty");
        return false;
    }
    if (!qobject_cast<QGuiApplication *>(QCoreApplication::instance())) {
        if (errorOut) {
            *errorOut = QStringLiteral("PDF export requires an initialized QGuiApplication (use QT_QPA_PLATFORM=offscreen in headless CLI)");
        }
        return false;
    }

    const QFileInfo fi(destPdfPath);
    if (!QDir().mkpath(fi.absolutePath())) {
        if (errorOut) *errorOut = QStringLiteral("Failed to create output directory: %1").arg(fi.absolutePath());
        return false;
    }

    const QString tmpPdf = destPdfPath + QStringLiteral(".tmp.%1").arg(::getpid());
    QFile::remove(tmpPdf);

    const QString html = markdownToHtml(markdown, title);
    {
        QPdfWriter writer(tmpPdf);
        writer.setCreator(QStringLiteral("WineVerity 0.2.0"));
        writer.setTitle(title.trimmed().isEmpty() ? QStringLiteral("WineVerity Report") : title.trimmed());
        writer.setPageSize(QPageSize(QPageSize::A4));
        writer.setPageMargins(QMarginsF(12.0, 12.0, 12.0, 12.0), QPageLayout::Millimeter);
        writer.setResolution(150);

        QTextDocument doc;
        const QString cjkFont = pickBestCjkFontFamily();
        if (!cjkFont.isEmpty()) {
            doc.setDefaultFont(QFont(cjkFont, 9));
        } else {
            doc.setDefaultFont(QFont(QStringLiteral("Sans Serif"), 9));
        }
        doc.setHtml(html);
        doc.documentLayout()->setPaintDevice(&writer);
        doc.setPageSize(QSizeF(writer.width(), writer.height()));
        doc.print(&writer);
    }

    // Verify generated PDF is non-empty and starts with %PDF- magic
    QFile verify(tmpPdf);
    if (!verify.exists() || verify.size() < 128 || !verify.open(QIODevice::ReadOnly)) {
        QFile::remove(tmpPdf);
        if (errorOut) *errorOut = QStringLiteral("Generated PDF file is empty or unreadable: %1").arg(destPdfPath);
        return false;
    }
    const QByteArray magic = verify.read(5);
    verify.close();
    if (magic != "%PDF-") {
        QFile::remove(tmpPdf);
        if (errorOut) *errorOut = QStringLiteral("Generated file is not a valid PDF document");
        return false;
    }

    if (QFile::exists(destPdfPath) && !QFile::remove(destPdfPath)) {
        QFile::remove(tmpPdf);
        if (errorOut) *errorOut = QStringLiteral("Cannot overwrite existing PDF file: %1").arg(destPdfPath);
        return false;
    }
    if (!QFile::rename(tmpPdf, destPdfPath)) {
        QFile::remove(tmpPdf);
        if (errorOut) *errorOut = QStringLiteral("Failed to move PDF into destination: %1").arg(destPdfPath);
        return false;
    }
    return true;
}

bool ReportWriter::exportPdf(const RunResult &run,
                             const QString &destPdfPath,
                             QString *errorOut) {
    const QString title = QStringLiteral("WineVerity 测试报告 - %1 (%2)")
                              .arg(run.appName.isEmpty() ? QStringLiteral("Application") : run.appName,
                                   run.runId);
    return markdownToPdf(renderMarkdown(run), destPdfPath, title, errorOut);
}

bool ReportWriter::publish(const QString &reportDir,
                           const RunResult &run,
                           QString *errorOut,
                           IReportStorage *storage) {
    if (errorOut) errorOut->clear();
    IReportStorage &st = storage ? *storage : defaultStorage();

    if (!ensureReportTree(reportDir, errorOut, &st)) {
        return false;
    }

    // Remove any pre-existing completion marker and stale final files before staging
    const QString markerPath = reportDir + QStringLiteral("/.published");
    (void)st.removeFile(markerPath);

    // 1. Stage all report files inside a same-filesystem staging directory
    const QString stageDir = reportDir + QStringLiteral("/.stage.")
                             + QUuid::createUuid().toString(QUuid::Id128).left(8);
    const QString stageBundleDir = stageDir + QStringLiteral("/replay_bundle");
    if (!st.ensureDir(stageDir, errorOut) || !st.ensureDir(stageBundleDir, errorOut)) {
        (void)st.removeDirRecursive(stageDir);
        return false;
    }

    auto rollbackFailedPublish = [&]() {
        (void)st.removeDirRecursive(stageDir);
        (void)st.removeFile(markerPath);
        (void)st.removeFile(reportDir + QStringLiteral("/result.json"));
        (void)st.removeFile(reportDir + QStringLiteral("/report.md"));
        (void)st.removeFile(reportDir + QStringLiteral("/report.html"));
    };

    QJsonObject recipe{
        {"schema_version", QStringLiteral("0.2")},
        {"run_id", run.runId},
        {"entry_id", run.entryId},
        {"app_profile", run.plan.appProfile},
        {"template_version", run.plan.templateVersion},
        {"intensity", toString(run.intensity)},
        {"cases", run.plan.toJson().value(QLatin1String("cases"))},
    };

    QString peSha;
    QString targetRel;
    for (const auto &e : run.manifest.entries) {
        if (e.entryId == run.entryId) {
            peSha = e.pe.sha256;
            targetRel = e.targetExeRel;
            break;
        }
    }
    QJsonObject locator{
        {"schema_version", QStringLiteral("0.2")},
        {"source_path", run.manifest.inputPath},
        {"source_type", run.manifest.inputType},
        {"source_sha256", run.manifest.inputSha256},
        {"target_pe_sha256", peSha},
        {"target_exe_rel", targetRel},
        {"payload_availability", run.manifest.inputSha256.isEmpty() ? QStringLiteral("missing") : QStringLiteral("source_referenced")},
    };

    const QString recordedTelemetryCsv = run.evidenceIndex.value(QLatin1String("telemetry_csv")).toString();
    QJsonObject baselineMetrics{
        {"schema_version", QStringLiteral("0.2")},
        {"run_id", run.runId},
        {"telemetry", run.telemetry.toJson()},
        {"telemetry_csv", recordedTelemetryCsv},
    };

    const QByteArray recipeBytes = QJsonDocument(recipe).toJson(QJsonDocument::Indented);
    const QByteArray locatorBytes = QJsonDocument(locator).toJson(QJsonDocument::Indented);
    const QByteArray baselineBytes = QJsonDocument(baselineMetrics).toJson(QJsonDocument::Indented);
    const QByteArray regManifestBytes = QJsonDocument(RegressionPack::buildRegressionManifest(run)).toJson(QJsonDocument::Indented);

    StressRecipe builtStressRecipe;
    const bool hasStressRecipe = RegressionPack::buildStressRecipe(run, &builtStressRecipe);
    const QByteArray stressRecipeBytes = hasStressRecipe
        ? QJsonDocument(builtStressRecipe.toJson()).toJson(QJsonDocument::Indented)
        : QByteArray();
    const bool hasStressResult = !run.stressStepResults.isEmpty();
    const QByteArray stressResultBytes = hasStressResult
        ? QJsonDocument(RegressionPack::buildStressResult(run)).toJson(QJsonDocument::Indented)
        : QByteArray();

    const QByteArray resJsonBytes = QJsonDocument(run.toJson()).toJson(QJsonDocument::Indented);
    const QString mdText = renderMarkdown(run);
    const QByteArray mdBytes = mdText.toUtf8();
    const QString htmlTitle = QStringLiteral("WineVerity 测试报告 - %1 (%2)")
                                  .arg(run.appName.isEmpty() ? QStringLiteral("Application") : run.appName,
                                       run.runId);
    const QByteArray htmlBytes = markdownToHtml(mdText, htmlTitle).toUtf8();

    struct ArtifactItem {
        QString relPath;
        QByteArray bytes;
    };
    QList<ArtifactItem> artifacts = {
        {QStringLiteral("replay_bundle/replay_recipe.json"), recipeBytes},
        {QStringLiteral("replay_bundle/payload_locator.json"), locatorBytes},
        {QStringLiteral("replay_bundle/baseline_metrics.json"), baselineBytes},
        {QStringLiteral("replay_bundle/regression_manifest.json"), regManifestBytes},
    };
    if (hasStressRecipe) {
        artifacts.append({QStringLiteral("replay_bundle/stress_recipe.json"), stressRecipeBytes});
    }
    if (hasStressResult) {
        artifacts.append({QStringLiteral("replay_bundle/stress_result.json"), stressResultBytes});
    }
    if (!run.wineCallsJsonlBytes.isEmpty()) {
        artifacts.append({QStringLiteral("replay_bundle/wine_calls.jsonl"), run.wineCallsJsonlBytes});
    }
    if (!run.wineTestsDocument.isEmpty()) {
        artifacts.append({QStringLiteral("replay_bundle/wine_tests.json"),
                          QJsonDocument(run.wineTestsDocument).toJson(QJsonDocument::Indented)});
    }
    if (!run.executedDynamicCases.isEmpty()) {
        const QJsonObject dynDoc{
            {"schema_version", QStringLiteral("0.2")},
            {"profile_id", run.plan.appProfile + QStringLiteral("_DYNAMIC_EXPORT")},
            {"extends", run.plan.appProfile},
            {"display_name", QStringLiteral("AI 探索沉淀用例（LOW 安全回放）")},
            {"default_lifecycle", toString(run.plan.lifecycle)},
            {"run_id", run.runId},
            {"cases", run.executedDynamicCases},
        };
        artifacts.append({QStringLiteral("replay_bundle/dynamic_cases.json"),
                          QJsonDocument(dynDoc).toJson(QJsonDocument::Indented)});
    }
    artifacts.append({QStringLiteral("report.md"), mdBytes});
    artifacts.append({QStringLiteral("report.html"), htmlBytes});
    artifacts.append({QStringLiteral("result.json"), resJsonBytes});

    // 2. Write every artifact into staging directory and verify non-empty
    for (const auto &art : artifacts) {
        const QString stagedPath = stageDir + QLatin1Char('/') + art.relPath;
        if (!st.writeAtomic(stagedPath, art.bytes, errorOut)) {
            rollbackFailedPublish();
            return false;
        }
        if (!st.verifyNonEmptyFile(stagedPath, errorOut)) {
            rollbackFailedPublish();
            return false;
        }
    }

    // 3. Publish staged artifacts atomically into final reportDir (report.md before result.json)
    QStringList publishOrder;
    for (const auto &art : artifacts) {
        publishOrder.append(art.relPath);
    }
    for (const QString &rel : publishOrder) {
        const QString src = stageDir + QLatin1Char('/') + rel;
        const QString dst = reportDir + QLatin1Char('/') + rel;
        if (!st.renameFile(src, dst, errorOut)) {
            rollbackFailedPublish();
            return false;
        }
    }

    // 4. Write completion marker LAST so readers can distinguish a complete publish from partial state (T7)
    QJsonArray fileList;
    QSet<QString> listedSet;
    auto addMarkerFile = [&](const QString &rel) {
        if (!rel.isEmpty() && !listedSet.contains(rel)) {
            listedSet.insert(rel);
            fileList.append(rel);
        }
    };
    for (const QString &rel : publishOrder) addMarkerFile(rel);

    // Record events.jsonl & all actually generated evidence artifacts into .published so tampering/deletion is caught
    const QFileInfo evFi(reportDir + QStringLiteral("/events.jsonl"));
    if (evFi.isFile() && evFi.size() > 0) {
        addMarkerFile(QStringLiteral("events.jsonl"));
    }
    for (auto it = run.evidenceIndex.constBegin(); it != run.evidenceIndex.constEnd(); ++it) {
        const QString rel = it.value().toString();
        const QFileInfo efi(reportDir + QLatin1Char('/') + rel);
        if (!rel.isEmpty() && efi.isFile() && efi.size() > 0) addMarkerFile(rel);
    }
    for (const auto &c : run.cases) {
        for (const QString &rel : c.evidencePaths) {
            const QFileInfo efi(reportDir + QLatin1Char('/') + rel);
            if (!rel.isEmpty() && efi.isFile() && efi.size() > 0) addMarkerFile(rel);
        }
    }
    for (const auto &d : run.defects) {
        for (const QString &rel : d.evidencePaths) {
            const QFileInfo efi(reportDir + QLatin1Char('/') + rel);
            if (!rel.isEmpty() && efi.isFile() && efi.size() > 0) addMarkerFile(rel);
        }
    }
    const QString dynExp = run.aiExploration.value(QLatin1String("exported_profile_path")).toString();
    if (!dynExp.isEmpty()) {
        const QFileInfo efi(reportDir + QLatin1Char('/') + dynExp);
        if (efi.isFile() && efi.size() > 0) addMarkerFile(dynExp);
    }

    const QJsonObject markerObj{
        {"schema_version", QStringLiteral("0.2")},
        {"run_id", run.runId},
        {"verdict", toString(run.summary.verdict)},
        {"published_at", QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},
        {"files", fileList},
    };
    if (!st.writeAtomic(markerPath, QJsonDocument(markerObj).toJson(QJsonDocument::Compact) + '\n', errorOut)) {
        rollbackFailedPublish();
        return false;
    }

    (void)st.removeDirRecursive(stageDir);
    return true;
}

ReplayCheckResult ReportWriter::verifyArchivedReplay(const QString &reportDir,
                                                     const QString &overrideSourcePath) {
    ReplayCheckResult res;
    const ArchiveValidationResult arch =
        ArchiveValidator::validateReportDir(reportDir, ArchivePolicy::StrictPublished);
    if (!arch.ok) {
        res.reasonCode = arch.reasonCode;
        res.message = arch.message;
        return res;
    }

    const QString locatorPath = reportDir + QStringLiteral("/replay_bundle/payload_locator.json");
    QFile lf(locatorPath);
    if (!lf.open(QIODevice::ReadOnly)) {
        res.reasonCode = QStringLiteral("REPLAY_BUNDLE_MISSING");
        res.message = QStringLiteral("Missing replay_bundle/payload_locator.json");
        return res;
    }
    const QJsonObject loc = QJsonDocument::fromJson(lf.readAll()).object();
    res.recordedSourceSha256 = loc.value(QLatin1String("source_sha256")).toString();
    const QString checkPath = overrideSourcePath.isEmpty()
        ? loc.value(QLatin1String("source_path")).toString()
        : overrideSourcePath;

    if (checkPath.isEmpty() || !QFileInfo(checkPath).isFile()) {
        res.reasonCode = QStringLiteral("SOURCE_PAYLOAD_MISSING");
        res.message = QStringLiteral("Source payload is missing for replay: %1").arg(checkPath);
        return res;
    }

    // T7: Require a valid 64-hex SHA-256 digest in archived payload_locator.json before approving replay!
    auto isValidSha256Hex = [](const QString &hex) -> bool {
        if (hex.size() != 64) return false;
        for (const QChar ch : hex) {
            const bool isHex = (ch >= QLatin1Char('0') && ch <= QLatin1Char('9'))
                            || (ch >= QLatin1Char('a') && ch <= QLatin1Char('f'))
                            || (ch >= QLatin1Char('A') && ch <= QLatin1Char('F'));
            if (!isHex) return false;
        }
        return true;
    };
    if (!isValidSha256Hex(res.recordedSourceSha256)) {
        res.reasonCode = QStringLiteral("SOURCE_PAYLOAD_HASH_MISSING");
        res.message = QStringLiteral("Archived payload_locator.json is missing a valid SHA-256 digest; cannot verify source payload");
        return res;
    }

    res.actualSourceSha256 = ArchProbe::sha256File(checkPath);
    if (res.actualSourceSha256.isEmpty()
        || res.actualSourceSha256.compare(res.recordedSourceSha256, Qt::CaseInsensitive) != 0) {
        res.reasonCode = QStringLiteral("SOURCE_PAYLOAD_HASH_MISMATCH");
        res.message = QStringLiteral("Source payload SHA-256 mismatch (recorded=%1, actual=%2)")
                          .arg(res.recordedSourceSha256.left(16), res.actualSourceSha256.left(16));
        return res;
    }

    res.ok = true;
    res.reasonCode = QStringLiteral("OK");
    res.message = QStringLiteral("Archived report and source payload verified");
    return res;
}

} // namespace wv
