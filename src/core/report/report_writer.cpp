#include "report/report_writer.h"

#include "arch/arch_probe.h"
#include "report/archive_validator.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QUuid>

#include <cstdio>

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
    md += QStringLiteral("- **固定计划**：适用 %1 项 · **执行通过率**：%2 · **计划覆盖率**：%3\n")
              .arg(run.summary.fixedTotal.applicable)
              .arg(run.summary.fixedExecPassRateText, run.summary.fixedCoverageRateText);
    md += QStringLiteral("- **动态新增**：适用 %1 项 · **执行通过率**：%2\n\n")
              .arg(run.summary.dynamicTotal.applicable)
              .arg(run.summary.dynamicExecPassRateText);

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
    md += QStringLiteral("| 运行时 | 系统 Wine `%1` (`%2`) · 用户命名空间隔离 `%3` |\n")
              .arg(run.hostEnv.systemWineVersion.isEmpty() ? QStringLiteral("未采到") : run.hostEnv.systemWineVersion,
                   run.hostEnv.systemWinePath.isEmpty() ? QStringLiteral("未采到") : run.hostEnv.systemWinePath,
                   run.hostEnv.userNamespaceReady ? QStringLiteral("可用") : QStringLiteral("不可用"));
    md += QStringLiteral("| 应用 | 包 `%1` `%2` · 输入类型 `%3` · SHA-256 `%4` |\n")
              .arg(run.manifest.debPackage.isEmpty() ? titleApp : run.manifest.debPackage,
                   run.manifest.debVersion.isEmpty() ? run.appVersion : run.manifest.debVersion,
                   run.manifest.inputType,
                   run.manifest.inputSha256.left(16));
    md += QStringLiteral("| 用例与数据 | 分类 `%1` (`%2`) · 生命周期 `%3` · 模板版本 `%4` |\n\n")
              .arg(run.plan.appProfile, run.plan.profileDisplayName, toString(run.plan.lifecycle), run.plan.templateVersion);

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
    md += QStringLiteral("- 模板释放：%1 · 首次映射：%2 · 首次就绪：%3 · 再次就绪：%4\n")
              .arg(fmtMs(run.telemetry.templateSeedMs),
                   fmtMs(run.telemetry.firstWindowMapMs),
                   fmtMs(run.telemetry.firstReadyMs),
                   fmtMs(run.telemetry.secondReadyMs));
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
    md += QStringLiteral("- 正常退出：%1 · 回收前业务残留：%2 · 回收前僵尸进程：%3 · 框架清理：`%4`\n\n")
              .arg(fmtMs(run.telemetry.gracefulExitMs))
              .arg(run.telemetry.residualBusinessProcsBeforeCleanup)
              .arg(run.telemetry.zombieProcsBeforeCleanup)
              .arg(toString(run.cleanupStatus));

    md += QStringLiteral("## 5. 用例明细\n\n");
    md += QStringLiteral("| 用例 ID / 名称 | 分类 | 预设等级 | 必测 | 来源 | 耗时 | 结果及原因 | 证据 |\n");
    md += QStringLiteral("| --- | --- | :---: | :---: | --- | ---: | --- | --- |\n");
    for (const auto &cr : run.cases) {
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
    md += QLatin1Char('\n');

    md += QStringLiteral("## 6. 确认缺陷与待复核项\n");
    md += QStringLiteral("- 去重缺陷：%1 · P0=%2 · P1=%3 · P2=%4 · P3=%5\n")
              .arg(run.summary.totalUniqueDefects)
              .arg(run.summary.defectsBySeverity.value(Severity::P0, 0))
              .arg(run.summary.defectsBySeverity.value(Severity::P1, 0))
              .arg(run.summary.defectsBySeverity.value(Severity::P2, 0))
              .arg(run.summary.defectsBySeverity.value(Severity::P3, 0));
    for (const auto &d : run.defects) {
        md += QStringLiteral("- **%1** (`%2`) · 关联用例：`%3` · 影响：%4\n")
                  .arg(d.defectId, toString(d.defectSeverity), d.caseIds.join(QStringLiteral(", ")), d.impact);
    }
    if (!run.warnings.isEmpty()) {
        md += QStringLiteral("\n### 告警与待复核项\n");
        for (const QString &w : run.warnings) {
            md += QStringLiteral("- %1\n").arg(w);
        }
    }
    md += QLatin1Char('\n');

    if (!run.aiExploration.isEmpty()) {
        md += QStringLiteral("## 7. AI 高强度探索与动态沉淀摘要（M2）\n");
        md += QStringLiteral("- 探索深度：%1 / %2 · 发现控件：%3（安全获准 %4） · 执行步骤：%5（拒绝/跳过 %6） · 视觉调用：%7\n")
                  .arg(run.aiExploration.value(QLatin1String("depth_reached")).toInt())
                  .arg(run.aiExploration.value(QLatin1String("max_depth")).toInt())
                  .arg(run.aiExploration.value(QLatin1String("controls_discovered")).toInt())
                  .arg(run.aiExploration.value(QLatin1String("controls_approved")).toInt())
                  .arg(run.aiExploration.value(QLatin1String("steps_executed")).toInt())
                  .arg(run.aiExploration.value(QLatin1String("steps_skipped_or_rejected")).toInt())
                  .arg(run.aiExploration.value(QLatin1String("vision_calls_used")).toInt());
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

    QJsonObject baselineMetrics{
        {"schema_version", QStringLiteral("0.2")},
        {"run_id", run.runId},
        {"telemetry", run.telemetry.toJson()},
        {"telemetry_csv", QStringLiteral("assets/telemetry.csv")},
    };

    const QByteArray recipeBytes = QJsonDocument(recipe).toJson(QJsonDocument::Indented);
    const QByteArray locatorBytes = QJsonDocument(locator).toJson(QJsonDocument::Indented);
    const QByteArray baselineBytes = QJsonDocument(baselineMetrics).toJson(QJsonDocument::Indented);
    const QByteArray resJsonBytes = QJsonDocument(run.toJson()).toJson(QJsonDocument::Indented);
    const QByteArray mdBytes = renderMarkdown(run).toUtf8();

    struct ArtifactItem {
        QString relPath;
        QByteArray bytes;
    };
    const QList<ArtifactItem> artifacts = {
        {QStringLiteral("replay_bundle/replay_recipe.json"), recipeBytes},
        {QStringLiteral("replay_bundle/payload_locator.json"), locatorBytes},
        {QStringLiteral("replay_bundle/baseline_metrics.json"), baselineBytes},
        {QStringLiteral("result.json"), resJsonBytes},
        {QStringLiteral("report.md"), mdBytes},
    };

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
    const QStringList publishOrder = {
        QStringLiteral("replay_bundle/replay_recipe.json"),
        QStringLiteral("replay_bundle/payload_locator.json"),
        QStringLiteral("replay_bundle/baseline_metrics.json"),
        QStringLiteral("report.md"),
        QStringLiteral("result.json"),
    };
    for (const QString &rel : publishOrder) {
        const QString src = stageDir + QLatin1Char('/') + rel;
        const QString dst = reportDir + QLatin1Char('/') + rel;
        if (!st.renameFile(src, dst, errorOut)) {
            rollbackFailedPublish();
            return false;
        }
    }

    // 4. Write completion marker LAST so readers can distinguish a complete publish from partial state
    QJsonArray fileList;
    for (const QString &rel : publishOrder) fileList.append(rel);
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
