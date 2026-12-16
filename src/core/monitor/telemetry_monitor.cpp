#include "monitor/telemetry_monitor.h"

#include <QDir>
#include <QFile>
#include <QRegularExpression>
#include <QSet>
#include <QThread>

#include <cmath>
#include <csignal>
#include <cstring>
#include <unistd.h>

namespace wv {

namespace {

ProcessRole classifyProcess(const QString &comm, const QString &cmdline) {
    const QString c = comm.toLower();
    const QString cmd = cmdline.toLower();

    if (c == QLatin1String("bwrap") || c == QLatin1String("bash") || c == QLatin1String("sh")
        || c == QLatin1String("dash") || c == QLatin1String("dbus-run-session")) {
        return ProcessRole::Wrapper;
    }

    static const QSet<QString> kWineInfra = {
        QStringLiteral("wineserver"),
        QStringLiteral("services.exe"),
        QStringLiteral("winedevice.exe"),
        QStringLiteral("plugplay.exe"),
        QStringLiteral("svchost.exe"),
        QStringLiteral("rpcss.exe"),
        QStringLiteral("explorer.exe"),
        QStringLiteral("conhost.exe"),
        QStringLiteral("tabtip.exe"),
        QStringLiteral("start.exe"),
        QStringLiteral("wineboot.exe"),
        QStringLiteral("winemenubuilder.exe"),
        QStringLiteral("rundll32.exe"),
        QStringLiteral("winedbg.exe"),
        QStringLiteral("control.exe"),
        QStringLiteral("iexplore.exe"),
        QStringLiteral("winebrowser.exe"),
    };
    if (kWineInfra.contains(c)) {
        return ProcessRole::WineInfra;
    }
    for (const QString &infra : kWineInfra) {
        if (cmd.contains(infra)) {
            return ProcessRole::WineInfra;
        }
    }
    return ProcessRole::Business;
}

bool envContainsRunId(const QString &pidDir, const QByteArray &needle) {
    QFile f(pidDir + QStringLiteral("/environ"));
    if (!f.open(QIODevice::ReadOnly)) return false;
    const QByteArray raw = f.readAll();
    int pos = 0;
    while (pos < raw.size()) {
        int end = raw.indexOf('\0', pos);
        if (end < 0) end = raw.size();
        if ((end - pos) == needle.size() && std::memcmp(raw.constData() + pos, needle.constData(), static_cast<size_t>(needle.size())) == 0) {
            return true;
        }
        pos = end + 1;
    }
    return false;
}

bool parseProcStat(const QString &pidDir, ProcessSnapshot *out) {
    if (!out) return false;
    QFile f(pidDir + QStringLiteral("/stat"));
    if (!f.open(QIODevice::ReadOnly)) return false;
    const QByteArray data = f.readAll();
    const int lpar = data.indexOf('(');
    const int rpar = data.lastIndexOf(')');
    if (lpar < 0 || rpar <= lpar || rpar + 2 >= data.size()) return false;

    out->comm = QString::fromUtf8(data.mid(lpar + 1, rpar - lpar - 1));
    const QList<QByteArray> fields = data.mid(rpar + 2).trimmed().split(' ');
    // fields[0]=state, fields[1]=ppid, fields[11]=utime, fields[12]=stime, fields[19]=starttime
    if (fields.size() < 20) return false;
    if (!fields[0].isEmpty()) out->state = fields[0][0];
    out->ppid = fields[1].toLongLong();
    const quint64 utime = fields[11].toULongLong();
    const quint64 stime = fields[12].toULongLong();
    out->cpuTicks = utime + stime;
    out->startTimeTicks = fields[19].toULongLong();
    return true;
}

void readProcMemory(const QString &pidDir, ProcessSnapshot *out) {
    if (!out) return;
    // RSS from /proc/<pid>/status
    {
        QFile sf(pidDir + QStringLiteral("/status"));
        if (sf.open(QIODevice::ReadOnly)) {
            static const QRegularExpression rx(QStringLiteral(R"(^VmRSS:\s+(\d+)\s+kB)"));
            const QString text = QString::fromUtf8(sf.readAll());
            for (const QString &line : text.split('\n')) {
                const auto m = rx.match(line);
                if (m.hasMatch()) {
                    out->hasRss = true;
                    out->rssMiB = static_cast<double>(m.captured(1).toULongLong()) / 1024.0;
                    break;
                }
            }
        }
    }
    // PSS from /proc/<pid>/smaps_rollup (never substitute RSS for PSS)
    {
        QFile pf(pidDir + QStringLiteral("/smaps_rollup"));
        if (pf.open(QIODevice::ReadOnly)) {
            static const QRegularExpression rx(QStringLiteral(R"(^Pss:\s+(\d+)\s+kB)"));
            const QString text = QString::fromUtf8(pf.readAll());
            for (const QString &line : text.split('\n')) {
                const auto m = rx.match(line);
                if (m.hasMatch()) {
                    out->hasPss = true;
                    out->pssMiB = static_cast<double>(m.captured(1).toULongLong()) / 1024.0;
                    break;
                }
            }
        }
    }
}

QString readProcCmdline(const QString &pidDir) {
    QFile f(pidDir + QStringLiteral("/cmdline"));
    if (!f.open(QIODevice::ReadOnly)) return {};
    QByteArray raw = f.readAll();
    raw.replace('\0', ' ');
    return QString::fromUtf8(raw).trimmed();
}

} // namespace

TelemetryMonitor::TelemetryMonitor(QString runId)
    : m_runId(std::move(runId)) {}

QList<ProcessSnapshot> TelemetryMonitor::scanTaskProcesses() const {
    QList<ProcessSnapshot> list;
    if (m_runId.isEmpty()) return list;

    const QByteArray needle = QStringLiteral("WV_TASK_RUN_ID=%1").arg(m_runId).toUtf8();
    const qint64 selfPid = static_cast<qint64>(::getpid());

    const QDir procDir(QStringLiteral("/proc"));
    const QStringList entries = procDir.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    for (const QString &name : entries) {
        bool ok = false;
        const qint64 pid = name.toLongLong(&ok);
        if (!ok || pid <= 1 || pid == selfPid) continue;

        const QString pidDir = QStringLiteral("/proc/") + name;
        if (!envContainsRunId(pidDir, needle)) continue;

        ProcessSnapshot snap;
        snap.pid = pid;
        if (!parseProcStat(pidDir, &snap)) continue;
        snap.cmdline = readProcCmdline(pidDir);
        snap.role = classifyProcess(snap.comm, snap.cmdline);
        if (snap.state != 'Z') {
            readProcMemory(pidDir, &snap);
        }
        list.append(snap);
    }
    return list;
}

TelemetrySample TelemetryMonitor::sampleNow(qint64 elapsedMs) {
    TelemetrySample sample;
    sample.elapsedMs = elapsedMs;

    const QList<ProcessSnapshot> procs = scanTaskProcesses();
    const long clkTck = ::sysconf(_SC_CLK_TCK);
    const double ticksPerSec = (clkTck > 0) ? static_cast<double>(clkTck) : 100.0;
    const double dtSec = (m_prevSampleMs >= 0 && elapsedMs > m_prevSampleMs)
        ? static_cast<double>(elapsedMs - m_prevSampleMs) / 1000.0
        : 0.0;

    QHash<qint64, quint64> nextCpu;
    bool allBusinessHavePss = true;
    int businessAliveForMem = 0;

    for (const auto &p : procs) {
        if (p.state == 'Z') {
            sample.zombieCount += 1;
            continue;
        }
        if (p.role == ProcessRole::Business) {
            sample.businessProcCount += 1;
            businessAliveForMem += 1;
            if (p.hasRss) {
                sample.hasRss = true;
                sample.totalRssMiB += p.rssMiB;
            }
            if (p.hasPss) {
                sample.totalPssMiB += p.pssMiB;
            } else {
                allBusinessHavePss = false;
            }
        } else if (p.role == ProcessRole::WineInfra) {
            sample.wineInfraProcCount += 1;
        }

        nextCpu.insert(p.pid, p.cpuTicks);
        if (dtSec > 0.0 && m_prevCpuTicks.contains(p.pid) && p.role == ProcessRole::Business) {
            const quint64 prev = m_prevCpuTicks.value(p.pid);
            if (p.cpuTicks >= prev) {
                const double deltaTicks = static_cast<double>(p.cpuTicks - prev);
                sample.hasCpu = true;
                sample.totalCpuPercent += (deltaTicks / (ticksPerSec * dtSec)) * 100.0;
            }
        }
    }

    sample.hasPss = (businessAliveForMem > 0 && allBusinessHavePss);
    m_prevCpuTicks = nextCpu;
    m_prevSampleMs = elapsedMs;
    m_samples.append(sample);
    return sample;
}

bool TelemetryMonitor::writeCsv(const QString &csvPath, QString *errorOut) const {
    if (errorOut) errorOut->clear();
    QFile f(csvPath);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (errorOut) *errorOut = QStringLiteral("Cannot open telemetry CSV: %1").arg(csvPath);
        return false;
    }
    f.write("elapsed_ms,business_procs,wine_infra_procs,zombies,rss_mib,pss_mib,cpu_percent\n");
    for (const auto &s : m_samples) {
        const QString line = QStringLiteral("%1,%2,%3,%4,%5,%6,%7\n")
                                 .arg(s.elapsedMs)
                                 .arg(s.businessProcCount)
                                 .arg(s.wineInfraProcCount)
                                 .arg(s.zombieCount)
                                 .arg(s.hasRss ? QString::number(s.totalRssMiB, 'f', 2) : QStringLiteral("null"))
                                 .arg(s.hasPss ? QString::number(s.totalPssMiB, 'f', 2) : QStringLiteral("null"))
                                 .arg(s.hasCpu ? QString::number(s.totalCpuPercent, 'f', 2) : QStringLiteral("null"));
        f.write(line.toUtf8());
    }
    return f.flush();
}

MemoryTrendEvaluation TelemetryMonitor::evaluateMemoryTrend(const QList<TelemetrySample> &samples,
                                                            qint64 warmupMs,
                                                            int minSamples,
                                                            double slopeThresholdMiBPerMin) {
    MemoryTrendEvaluation eval;
    eval.trend = QStringLiteral("insufficient_samples");
    eval.metricUsed = QStringLiteral("none");

    // Prefer PSS if consistently available; never mix PSS and RSS in the same regression
    QList<QPair<double, double>> pssPts;
    QList<QPair<double, double>> rssPts;
    for (const auto &s : samples) {
        if (s.elapsedMs < warmupMs) continue;
        const double tMin = static_cast<double>(s.elapsedMs) / 60000.0;
        if (s.hasPss) pssPts.append({tMin, s.totalPssMiB});
        if (s.hasRss) rssPts.append({tMin, s.totalRssMiB});
    }

    const QList<QPair<double, double>> *pts = nullptr;
    if (pssPts.size() >= minSamples) {
        pts = &pssPts;
        eval.metricUsed = QStringLiteral("pss");
        eval.postWarmupSamples = pssPts.size();
    } else if (rssPts.size() >= minSamples) {
        pts = &rssPts;
        eval.metricUsed = QStringLiteral("rss");
        eval.postWarmupSamples = rssPts.size();
    } else {
        eval.postWarmupSamples = std::max(pssPts.size(), rssPts.size());
        return eval;
    }

    // Ordinary least squares slope (MiB / min)
    const int n = pts->size();
    double sumX = 0.0, sumY = 0.0, sumXX = 0.0, sumXY = 0.0;
    for (const auto &pt : *pts) {
        sumX += pt.first;
        sumY += pt.second;
        sumXX += pt.first * pt.first;
        sumXY += pt.first * pt.second;
    }
    const double denom = static_cast<double>(n) * sumXX - sumX * sumX;
    if (std::fabs(denom) < 1e-12) {
        return eval;
    }

    const double slope = (static_cast<double>(n) * sumXY - sumX * sumY) / denom;
    eval.hasSlope = true;
    eval.slopeMiBPerMin = slope;
    eval.trend = (slope >= slopeThresholdMiBPerMin)
        ? QStringLiteral("suspected_growth")
        : QStringLiteral("stable");
    return eval;
}

SustainedCpuEvaluation TelemetryMonitor::evaluateSustainedHighCpu(const QList<TelemetrySample> &samples,
                                                                  qint64 windowStartElapsedMs,
                                                                  double thresholdPercent,
                                                                  qint64 requiredDurationMs) {
    SustainedCpuEvaluation out;
    qint64 firstCpuMs = -1;
    qint64 lastCpuMs = -1;
    bool inHighStreak = false;
    qint64 streakStartMs = -1;

    for (const TelemetrySample &s : samples) {
        if (s.elapsedMs < windowStartElapsedMs || !s.hasCpu) continue;
        out.cpuSamples += 1;
        if (firstCpuMs < 0) firstCpuMs = s.elapsedMs;
        lastCpuMs = s.elapsedMs;
        if (s.totalCpuPercent > out.peakCpuPercent) {
            out.peakCpuPercent = s.totalCpuPercent;
        }
        if (s.totalCpuPercent >= thresholdPercent) {
            if (!inHighStreak) {
                inHighStreak = true;
                streakStartMs = s.elapsedMs;
            } else {
                const qint64 dur = s.elapsedMs - streakStartMs;
                if (dur > out.maxSustainedHighMs) {
                    out.maxSustainedHighMs = dur;
                }
            }
        } else {
            inHighStreak = false;
            streakStartMs = -1;
        }
    }

    if (firstCpuMs >= 0 && lastCpuMs >= firstCpuMs) {
        out.observedWindowMs = lastCpuMs - firstCpuMs;
    }
    out.windowSufficient = (requiredDurationMs <= 0) || (out.observedWindowMs >= requiredDurationMs);
    out.highCpuSustained = (requiredDurationMs > 0) && (out.maxSustainedHighMs >= requiredDurationMs);
    return out;
}

int TelemetryMonitor::terminateTaskProcesses(const QString &runId, int graceMs) {
    if (runId.isEmpty()) return 0;
    TelemetryMonitor mon(runId);

    auto collectAlivePids = [&]() -> QList<qint64> {
        QList<qint64> pids;
        for (const auto &p : mon.scanTaskProcesses()) {
            if (p.state != 'Z') pids.append(p.pid);
        }
        return pids;
    };

    const QList<qint64> initial = collectAlivePids();
    if (initial.isEmpty()) return 0;

    for (qint64 pid : initial) {
        ::kill(static_cast<pid_t>(pid), SIGTERM);
    }

    const int stepMs = 100;
    for (int waited = 0; waited < graceMs; waited += stepMs) {
        if (collectAlivePids().isEmpty()) {
            return initial.size();
        }
        QThread::msleep(stepMs);
    }

    const QList<qint64> stubborn = collectAlivePids();
    for (qint64 pid : stubborn) {
        ::kill(static_cast<pid_t>(pid), SIGKILL);
    }
    QThread::msleep(150);
    return initial.size();
}

} // namespace wv
