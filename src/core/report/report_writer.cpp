#include "report/report_writer.h"

#include "arch/arch_probe.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QUuid>

#include <cstdio>

namespace wv {

namespace {

bool writeFileAtomic(const QString &path, const QByteArray &bytes, QString *errorOut) {
    const QString tmpPath = path + QStringLiteral(".tmp.%1").arg(QUuid::createUuid().toString(QUuid::Id128).left(8));
    QFile f(tmpPath);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (errorOut) *errorOut = QStringLiteral("Cannot open temporary file for write: %1").arg(tmpPath);
        return false;
    }
    if (f.write(bytes) != bytes.size() || !f.flush()) {
        f.close();
        QFile::remove(tmpPath);
        if (errorOut) *errorOut = QStringLiteral("Failed to write complete content to: %1").arg(tmpPath);
        return false;
    }
    f.close();
    const QByteArray srcNative = QFile::encodeName(tmpPath);
    const QByteArray dstNative = QFile::encodeName(path);
    if (std::rename(srcNative.constData(), dstNative.constData()) != 0) {
        QFile::remove(tmpPath);
        if (errorOut) *errorOut = QStringLiteral("Atomic rename failed: %1 -> %2").arg(tmpPath, path);
        return false;
    }
    return true;
}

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

bool ReportWriter::ensureReportTree(const QString &reportDir, QString *errorOut) {
    if (errorOut) errorOut->clear();
    const QDir dir(reportDir);
    const QStringList subdirs = {
        QStringLiteral("."),
        QStringLiteral("replay_bundle"),
        QStringLiteral("replay_bundle/needles"),
        QStringLiteral("assets"),
        QStringLiteral("assets/screenshots"),
    };
    for (const QString &s : subdirs) {
        if (!dir.mkpath(s)) {
            if (errorOut) *errorOut = QStringLiteral("Failed to create report directory: %1/%2").arg(reportDir, s);
            return false;
        }
    }
    return true;
}

bool ReportWriter::appendEvent(const QString &reportDir, const QJsonObject &eventObj, QString *errorOut) {
    if (errorOut) errorOut->clear();
    QFile f(reportDir + QStringLiteral("/events.jsonl"));
    if (!f.open(QIODevice::WriteOnly | QIODevice::Append)) {
        if (errorOut) *errorOut = QStringLiteral("Failed to open events.jsonl in %1").arg(reportDir);
        return false;
    }
    const QByteArray line = QJsonDocument(eventObj).toJson(QJsonDocument::Compact) + '\n';
    if (f.write(line) != line.size() || !f.flush()) {
        if (errorOut) *errorOut = QStringLiteral("Failed to append event to events.jsonl");
        return false;
    }
    return true;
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

    return md;
}

bool ReportWriter::publish(const QString &reportDir, const RunResult &run, QString *errorOut) {
    if (!ensureReportTree(reportDir, errorOut)) {
        return false;
    }

    // 1. Write replay_bundle/*
    QJsonObject recipe{
        {"schema_version", QStringLiteral("0.2")},
        {"run_id", run.runId},
        {"entry_id", run.entryId},
        {"app_profile", run.plan.appProfile},
        {"template_version", run.plan.templateVersion},
        {"intensity", toString(run.intensity)},
        {"cases", run.plan.toJson().value(QLatin1String("cases"))},
    };
    if (!writeFileAtomic(reportDir + QStringLiteral("/replay_bundle/replay_recipe.json"),
                         QJsonDocument(recipe).toJson(QJsonDocument::Indented),
                         errorOut)) {
        return false;
    }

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
    if (!writeFileAtomic(reportDir + QStringLiteral("/replay_bundle/payload_locator.json"),
                         QJsonDocument(locator).toJson(QJsonDocument::Indented),
                         errorOut)) {
        return false;
    }

    QJsonObject baselineMetrics{
        {"schema_version", QStringLiteral("0.2")},
        {"run_id", run.runId},
        {"telemetry", run.telemetry.toJson()},
        {"telemetry_csv", QStringLiteral("assets/telemetry.csv")},
    };
    if (!writeFileAtomic(reportDir + QStringLiteral("/replay_bundle/baseline_metrics.json"),
                         QJsonDocument(baselineMetrics).toJson(QJsonDocument::Indented),
                         errorOut)) {
        return false;
    }

    // 2. Write result.json atomically
    const QByteArray resJson = QJsonDocument(run.toJson()).toJson(QJsonDocument::Indented);
    if (!writeFileAtomic(reportDir + QStringLiteral("/result.json"), resJson, errorOut)) {
        return false;
    }

    // 3. Render & atomically write report.md
    const QByteArray mdBytes = renderMarkdown(run).toUtf8();
    if (!writeFileAtomic(reportDir + QStringLiteral("/report.md"), mdBytes, errorOut)) {
        return false;
    }

    return true;
}

ReplayCheckResult ReportWriter::verifyArchivedReplay(const QString &reportDir,
                                                     const QString &overrideSourcePath) {
    ReplayCheckResult res;
    const QString resultPath = reportDir + QStringLiteral("/result.json");
    const QString mdPath = reportDir + QStringLiteral("/report.md");
    const QString locatorPath = reportDir + QStringLiteral("/replay_bundle/payload_locator.json");

    if (!QFileInfo(resultPath).isFile() || !QFileInfo(mdPath).isFile()) {
        res.reasonCode = QStringLiteral("REPORT_ARCHIVE_INCOMPLETE");
        res.message = QStringLiteral("Missing archived result.json or report.md");
        return res;
    }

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

    res.actualSourceSha256 = ArchProbe::sha256File(checkPath);
    if (!res.recordedSourceSha256.isEmpty() && res.actualSourceSha256 != res.recordedSourceSha256) {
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
