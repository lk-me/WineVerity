#include "analyzer/pe_inspector.h"
#include "arch/arch_probe.h"

#include <QFile>
#include <QSet>
#include <QtEndian>

#include <algorithm>
#include <cstring>

namespace wv {

namespace {

template <typename T>
bool readLe(const QByteArray &buf, quint64 offset, quint64 end, T *out) {
    if (!out) return false;
    *out = T{};
    const quint64 limit = std::min<quint64>(end, static_cast<quint64>(buf.size()));
    if (offset > limit || sizeof(T) > limit - offset) {
        return false;
    }
    T raw{};
    std::memcpy(&raw, buf.constData() + offset, sizeof(T));
    *out = qFromLittleEndian(raw);
    return true;
}

quint64 align4(quint64 v) {
    if (v > UINT64_MAX - 3u) return v;
    return (v + 3u) & ~quint64(3u);
}

QString readUtf16Z(const QByteArray &buf, quint64 offset, quint64 end, quint64 *nextOut) {
    if (nextOut) *nextOut = offset;
    const quint64 limit = std::min<quint64>(end, static_cast<quint64>(buf.size()));
    QString out;
    quint64 pos = offset;
    while (pos <= limit && (limit - pos) >= 2u) {
        quint16 ch = 0;
        if (!readLe(buf, pos, limit, &ch)) break;
        pos += 2u;
        if (ch == 0) break;
        out.append(QChar(ch));
        if (out.size() >= 512) break;
    }
    if (nextOut) *nextOut = pos;
    return out;
}

void parseVersionBlock(const QByteArray &blob, quint64 start, quint64 end, PeInfo *info, int depth) {
    if (!info || depth > 8) return;
    const quint64 limit = std::min<quint64>(end, static_cast<quint64>(blob.size()));
    if (start > limit || (limit - start) < 6u) return;

    quint16 wLength = 0, wValueLength = 0, wType = 0;
    if (!readLe(blob, start, limit, &wLength)
        || !readLe(blob, start + 2u, limit, &wValueLength)
        || !readLe(blob, start + 4u, limit, &wType)) {
        return;
    }
    if (wLength < 6u) return;

    const quint64 blockEnd = (wLength <= (limit - start)) ? (start + wLength) : limit;
    quint64 pos = start + 6u;
    const QString key = readUtf16Z(blob, pos, blockEnd, &pos);
    pos = align4(pos);
    if (pos > blockEnd) return;

    const quint64 valueBytes = (wType == 1u)
        ? (static_cast<quint64>(wValueLength) * 2u)
        : static_cast<quint64>(wValueLength);

    if (key == QLatin1String("VS_VERSION_INFO") && valueBytes >= 52u && (blockEnd - pos) >= 52u) {
        quint32 sig = 0;
        if (readLe(blob, pos, blockEnd, &sig) && sig == 0xFEEF04BDu) {
            quint32 fileMs = 0, fileLs = 0, prodMs = 0, prodLs = 0;
            if (readLe(blob, pos + 8u, blockEnd, &fileMs)
                && readLe(blob, pos + 12u, blockEnd, &fileLs)
                && readLe(blob, pos + 16u, blockEnd, &prodMs)
                && readLe(blob, pos + 20u, blockEnd, &prodLs)) {
                auto fmt = [](quint32 ms, quint32 ls) -> QString {
                    const quint16 a = static_cast<quint16>(ms >> 16);
                    const quint16 b = static_cast<quint16>(ms & 0xffffu);
                    const quint16 c = static_cast<quint16>(ls >> 16);
                    const quint16 d = static_cast<quint16>(ls & 0xffffu);
                    if (a == 0 && b == 0 && c == 0 && d == 0) return {};
                    if (d != 0) return QStringLiteral("%1.%2.%3.%4").arg(a).arg(b).arg(c).arg(d);
                    if (c != 0) return QStringLiteral("%1.%2.%3").arg(a).arg(b).arg(c);
                    return QStringLiteral("%1.%2").arg(a).arg(b);
                };
                if (info->productVersion.isEmpty()) info->productVersion = fmt(prodMs, prodLs);
                if (info->fileVersion.isEmpty()) info->fileVersion = fmt(fileMs, fileLs);
            }
        }
    } else if (wType == 1u && wValueLength > 0u && pos < blockEnd) {
        const quint64 valEnd = (valueBytes <= (blockEnd - pos)) ? (pos + valueBytes) : blockEnd;
        const QString val = readUtf16Z(blob, pos, valEnd, nullptr).trimmed();
        if (!val.isEmpty()) {
            auto assignIfEmpty = [&](QString &dst) {
                if (dst.isEmpty()) dst = val;
            };
            if (key.compare(QLatin1String("ProductName"), Qt::CaseInsensitive) == 0) assignIfEmpty(info->productName);
            else if (key.compare(QLatin1String("FileDescription"), Qt::CaseInsensitive) == 0) assignIfEmpty(info->fileDescription);
            else if (key.compare(QLatin1String("CompanyName"), Qt::CaseInsensitive) == 0) assignIfEmpty(info->companyName);
            else if (key.compare(QLatin1String("ProductVersion"), Qt::CaseInsensitive) == 0) info->productVersion = val;
            else if (key.compare(QLatin1String("FileVersion"), Qt::CaseInsensitive) == 0) info->fileVersion = val;
            else if (key.compare(QLatin1String("OriginalFilename"), Qt::CaseInsensitive) == 0) assignIfEmpty(info->originalFilename);
        }
        return;
    }

    const quint64 valClamped = (valueBytes <= (blockEnd - pos)) ? (pos + valueBytes) : blockEnd;
    quint64 child = align4(valClamped);
    while (child < blockEnd && (blockEnd - child) >= 6u) {
        quint16 childLen = 0;
        if (!readLe(blob, child, blockEnd, &childLen) || childLen < 6u) break;
        parseVersionBlock(blob, child, blockEnd, info, depth + 1);
        if (childLen > blockEnd - child) break;
        const quint64 next = align4(child + childLen);
        if (next <= child || next > blockEnd) break;
        child = next;
    }
}

struct PeSection {
    quint32 va = 0;
    quint32 rawSize = 0;
    quint32 rawOff = 0;
};

bool rvaToFileOffset(const QList<PeSection> &sections, quint32 rva, quint64 fileSize, quint64 *outOff) {
    if (!outOff) return false;
    *outOff = 0;
    for (const auto &s : sections) {
        if (rva >= s.va) {
            const quint32 delta = rva - s.va;
            if (delta < s.rawSize && static_cast<quint64>(s.rawOff) <= fileSize
                && static_cast<quint64>(delta) < fileSize - static_cast<quint64>(s.rawOff)) {
                *outOff = static_cast<quint64>(s.rawOff) + static_cast<quint64>(delta);
                return true;
            }
        }
    }
    return false;
}

QString readAsciiZFromFile(QFile &file, quint64 offset, quint64 fileSize, int maxLen = 128) {
    if (offset >= fileSize || !file.seek(static_cast<qint64>(offset))) {
        return {};
    }
    const qint64 toRead = static_cast<qint64>(std::min<quint64>(static_cast<quint64>(maxLen), fileSize - offset));
    const QByteArray raw = file.read(toRead);
    const int nul = raw.indexOf('\0');
    const QByteArray slice = (nul >= 0) ? raw.left(nul) : raw;
    return QString::fromLatin1(slice).trimmed();
}

} // namespace

PeInfo PeInspector::inspect(const QString &pePath) {
    PeInfo info;
    QFile file(pePath);
    if (!file.open(QIODevice::ReadOnly)) {
        return info;
    }
    const qint64 rawSize = file.size();
    if (rawSize < 128) {
        return info;
    }
    const quint64 fileSize = static_cast<quint64>(rawSize);
    const QByteArray head = file.read(static_cast<qint64>(std::min<quint64>(fileSize, 65536u)));
    const quint64 headEnd = static_cast<quint64>(head.size());
    if (headEnd < 64u || head[0] != 'M' || head[1] != 'Z') {
        return info;
    }

    quint32 peOff = 0;
    if (!readLe(head, 0x3cu, headEnd, &peOff) || peOff > headEnd || (headEnd - peOff) < 24u) {
        return info;
    }
    if (head.mid(static_cast<int>(peOff), 4) != QByteArray("PE\0\0", 4)) {
        return info;
    }

    quint16 machine = 0, secCount = 0, optSize = 0;
    if (!readLe(head, peOff + 4u, headEnd, &machine)
        || !readLe(head, peOff + 6u, headEnd, &secCount)
        || !readLe(head, peOff + 20u, headEnd, &optSize)) {
        return info;
    }

    switch (machine) {
    case 0x014cu: info.machine = QStringLiteral("i386"); break;
    case 0x8664u: info.machine = QStringLiteral("amd64"); break;
    case 0xaa64u: info.machine = QStringLiteral("arm64"); break;
    default:      info.machine = QStringLiteral("unknown"); break;
    }

    const quint64 optOff = static_cast<quint64>(peOff) + 24u;
    quint16 magic = 0;
    if (!readLe(head, optOff, headEnd, &magic) || (magic != 0x10bu && magic != 0x20bu)) {
        return info;
    }
    info.isPe32Plus = (magic == 0x20bu);
    info.valid = true;
    info.sha256 = ArchProbe::sha256File(pePath);

    quint16 subsystem = 0;
    if (readLe(head, optOff + 68u, headEnd, &subsystem)) {
        if (subsystem == 2u) info.subsystem = QStringLiteral("gui");
        else if (subsystem == 3u) info.subsystem = QStringLiteral("cui");
        else info.subsystem = QStringLiteral("unknown");
    } else {
        info.subsystem = QStringLiteral("unknown");
    }

    const quint64 ddOff = optOff + (info.isPe32Plus ? 112u : 96u);
    quint32 numRva = 0;
    if (!readLe(head, ddOff - 4u, headEnd, &numRva)) {
        return info;
    }

    QList<PeSection> sections;
    const quint64 secTable = optOff + static_cast<quint64>(optSize);
    const int cappedSecs = std::min<int>(secCount, 128);
    for (int i = 0; i < cappedSecs; ++i) {
        const quint64 off = secTable + static_cast<quint64>(i) * 40u;
        if (off > headEnd || (headEnd - off) < 40u) break;
        PeSection sec;
        if (!readLe(head, off + 12u, headEnd, &sec.va)
            || !readLe(head, off + 16u, headEnd, &sec.rawSize)
            || !readLe(head, off + 20u, headEnd, &sec.rawOff)) {
            break;
        }
        sections.append(sec);
    }

    // 1. Parse Import Table (DataDirectory[1]) for classification hints
    if (numRva >= 2u) {
        quint32 impRva = 0, impSize = 0;
        if (readLe(head, ddOff + 8u, headEnd, &impRva)
            && readLe(head, ddOff + 12u, headEnd, &impSize)
            && impRva != 0u) {
            quint64 impOff = 0;
            if (rvaToFileOffset(sections, impRva, fileSize, &impOff)) {
                const quint64 readBytes = std::min<quint64>(fileSize - impOff, std::max<quint64>(impSize, 4096u));
                const quint64 bounded = std::min<quint64>(readBytes, 512u * 1024u);
                if (file.seek(static_cast<qint64>(impOff))) {
                    const QByteArray impBuf = file.read(static_cast<qint64>(bounded));
                    const quint64 impEnd = static_cast<quint64>(impBuf.size());
                    QSet<QString> seen;
                    for (quint64 off = 0; off <= impEnd && (impEnd - off) >= 20u && seen.size() < 256; off += 20u) {
                        quint32 origThunk = 0, nameRva = 0, firstThunk = 0;
                        if (!readLe(impBuf, off, impEnd, &origThunk)
                            || !readLe(impBuf, off + 12u, impEnd, &nameRva)
                            || !readLe(impBuf, off + 16u, impEnd, &firstThunk)) {
                            break;
                        }
                        if (origThunk == 0u && nameRva == 0u && firstThunk == 0u) {
                            break;
                        }
                        quint64 nameOff = 0;
                        if (nameRva != 0u && rvaToFileOffset(sections, nameRva, fileSize, &nameOff)) {
                            const QString dll = readAsciiZFromFile(file, nameOff, fileSize).toLower();
                            if (!dll.isEmpty() && !seen.contains(dll)) {
                                seen.insert(dll);
                                info.importedDlls.append(dll);
                            }
                        }
                    }
                    info.importedDlls.sort();
                }
            }
        }
    }

    // 2. Parse Resource Directory (DataDirectory[2]) -> RT_VERSION (Type=16)
    if (numRva >= 3u) {
        quint32 rsrcRva = 0, rsrcSize = 0;
        if (readLe(head, ddOff + 16u, headEnd, &rsrcRva)
            && readLe(head, ddOff + 20u, headEnd, &rsrcSize)
            && rsrcRva != 0u) {
            quint64 rsrcOff = 0;
            if (rvaToFileOffset(sections, rsrcRva, fileSize, &rsrcOff)) {
                const quint64 cap = std::min<quint64>(fileSize - rsrcOff, std::max<quint64>(rsrcSize, 64u * 1024u));
                const quint64 bounded = std::min<quint64>(cap, 16u * 1024u * 1024u);
                if (file.seek(static_cast<qint64>(rsrcOff))) {
                    const QByteArray rsrc = file.read(static_cast<qint64>(bounded));
                    const quint64 rsrcEnd = static_cast<quint64>(rsrc.size());

                    auto findEntry = [&](quint64 dirOff, bool matchId, quint32 wantedId, bool *isSub, quint32 *target) -> bool {
                        if (!isSub || !target) return false;
                        *isSub = false;
                        *target = 0;
                        if (dirOff > rsrcEnd || (rsrcEnd - dirOff) < 16u) return false;
                        quint16 namedCount = 0, idCount = 0;
                        if (!readLe(rsrc, dirOff + 12u, rsrcEnd, &namedCount)
                            || !readLe(rsrc, dirOff + 14u, rsrcEnd, &idCount)) {
                            return false;
                        }
                        const quint32 total = std::min<quint32>(static_cast<quint32>(namedCount) + static_cast<quint32>(idCount), 1024u);
                        for (quint32 i = 0; i < total; ++i) {
                            const quint64 eOff = dirOff + 16u + static_cast<quint64>(i) * 8u;
                            if (eOff > rsrcEnd || (rsrcEnd - eOff) < 8u) return false;
                            quint32 nameOrId = 0, dataOrDir = 0;
                            if (!readLe(rsrc, eOff, rsrcEnd, &nameOrId)
                                || !readLe(rsrc, eOff + 4u, rsrcEnd, &dataOrDir)) {
                                return false;
                            }
                            if (matchId && ((nameOrId & 0x80000000u) != 0u || nameOrId != wantedId)) {
                                continue;
                            }
                            *isSub = (dataOrDir & 0x80000000u) != 0u;
                            *target = dataOrDir & 0x7fffffffu;
                            return true;
                        }
                        return false;
                    };

                    bool sub1 = false, sub2 = false, sub3 = false;
                    quint32 off1 = 0, off2 = 0, off3 = 0;
                    if (findEntry(0u, true, 16u, &sub1, &off1) && sub1
                        && findEntry(off1, false, 0u, &sub2, &off2) && sub2
                        && findEntry(off2, false, 0u, &sub3, &off3) && !sub3) {
                        quint32 dataRva = 0, dataSize = 0;
                        if (readLe(rsrc, off3, rsrcEnd, &dataRva)
                            && readLe(rsrc, off3 + 4u, rsrcEnd, &dataSize)
                            && dataSize >= 6u && dataSize <= 512u * 1024u) {
                            quint64 dataOff = 0;
                            if (rvaToFileOffset(sections, dataRva, fileSize, &dataOff)
                                && dataSize <= fileSize - dataOff
                                && file.seek(static_cast<qint64>(dataOff))) {
                                const QByteArray verBlob = file.read(static_cast<qint64>(dataSize));
                                parseVersionBlock(verBlob, 0u, static_cast<quint64>(verBlob.size()), &info, 0);
                            }
                        }
                    }
                }
            }
        }
    }

    return info;
}

} // namespace wv
