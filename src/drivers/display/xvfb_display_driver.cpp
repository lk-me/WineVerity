#include "xvfb_display_driver.h"

#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QRandomGenerator>
#include <QStandardPaths>
#include <QThread>

#include <xcb/xcb.h>
#include <xcb/xcb_ewmh.h>
#include <xcb/xcb_image.h>
#include <xcb/xtest.h>

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>

namespace wv {

FrameBlankAnalysis IDisplayDriver::analyzeBlankness(const QImage &image) {
    FrameBlankAnalysis out;
    if (image.isNull() || image.width() <= 0 || image.height() <= 0) {
        return out;
    }
    const QImage rgb = image.convertToFormat(QImage::Format_RGB32);
    const int w = rgb.width();
    const int h = rgb.height();
    // Sample grid to keep fast even at 1080p
    const int stepX = std::max(1, w / 160);
    const int stepY = std::max(1, h / 120);

    QHash<quint32, int> hist;
    int total = 0;
    int whiteCount = 0;
    int blackCount = 0;
    double sumLuma = 0.0;
    double sumLumaSq = 0.0;

    for (int y = 0; y < h; y += stepY) {
        const QRgb *line = reinterpret_cast<const QRgb *>(rgb.constScanLine(y));
        for (int x = 0; x < w; x += stepX) {
            const QRgb px = line[x];
            const int r = qRed(px);
            const int g = qGreen(px);
            const int b = qBlue(px);
            if (r >= 245 && g >= 245 && b >= 245) whiteCount += 1;
            if (r <= 10 && g <= 10 && b <= 10) blackCount += 1;
            const double luma = 0.299 * r + 0.587 * g + 0.114 * b;
            sumLuma += luma;
            sumLumaSq += luma * luma;
            // Quantize to 4 bits per channel to measure dominant flat color
            const quint32 bucket = ((static_cast<quint32>(r) >> 4) << 8)
                                   | ((static_cast<quint32>(g) >> 4) << 4)
                                   | (static_cast<quint32>(b) >> 4);
            hist[bucket] += 1;
            total += 1;
        }
    }

    if (total <= 0) return out;

    int maxBucket = 0;
    for (auto it = hist.constBegin(); it != hist.constEnd(); ++it) {
        if (it.value() > maxBucket) maxBucket = it.value();
    }

    const double mean = sumLuma / static_cast<double>(total);
    const double var = std::max(0.0, (sumLumaSq / static_cast<double>(total)) - mean * mean);

    out.valid = true;
    out.dominantColorRatio = static_cast<double>(maxBucket) / static_cast<double>(total);
    out.lumaStdDev = std::sqrt(var);
    out.mostlyWhite = (static_cast<double>(whiteCount) / static_cast<double>(total)) >= 0.985;
    out.mostlyBlack = (static_cast<double>(blackCount) / static_cast<double>(total)) >= 0.985;
    out.isBlank = (out.dominantColorRatio >= 0.985 && out.lumaStdDev < 4.0) || out.mostlyWhite || out.mostlyBlack;
    return out;
}

XvfbDisplayDriver::XvfbDisplayDriver(QString workDir)
    : m_workDir(std::move(workDir)) {}

XvfbDisplayDriver::~XvfbDisplayDriver() {
    stop();
}

QStringList XvfbDisplayDriver::capabilities() const {
    return QStringList{
        QStringLiteral("display_capture"),
        QStringLiteral("window_match"),
        QStringLiteral("window_control"),
        QStringLiteral("window_ping"),
        QStringLiteral("keyboard"),
        QStringLiteral("pointer"),
        QStringLiteral("visual_match"),
    };
}

bool XvfbDisplayDriver::createXauthCookie(const QString &dispNum, QString *errorOut) {
    QDir().mkpath(m_workDir);
    m_xauthPath = m_workDir + QStringLiteral("/Xauthority");
    QFile::remove(m_xauthPath);

    QString hexCookie;
    hexCookie.reserve(32);
    auto *rng = QRandomGenerator::system();
    for (int i = 0; i < 4; ++i) {
        hexCookie += QStringLiteral("%1").arg(rng->generate(), 8, 16, QLatin1Char('0'));
    }

    const QString xauth = QStandardPaths::findExecutable(QStringLiteral("xauth"));
    if (xauth.isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("xauth executable not found");
        return false;
    }

    QProcess p;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("XAUTHORITY"), m_xauthPath);
    p.setProcessEnvironment(env);
    p.start(xauth, {QStringLiteral("-f"), m_xauthPath, QStringLiteral("add"),
                    QStringLiteral(":") + dispNum, QStringLiteral("."), hexCookie});
    if (!p.waitForStarted(3000) || !p.waitForFinished(3000) || p.exitCode() != 0) {
        if (errorOut) *errorOut = QStringLiteral("xauth add failed");
        return false;
    }
    QFile::setPermissions(m_xauthPath, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    return true;
}

bool XvfbDisplayDriver::connectXcb(QString *errorOut) {
    // Temporarily scope XAUTHORITY for xcb_connect
    const QByteArray oldAuth = qgetenv("XAUTHORITY");
    qputenv("XAUTHORITY", QFile::encodeName(m_xauthPath));

    int screenNum = 0;
    m_conn = xcb_connect(m_display.toLatin1().constData(), &screenNum);

    if (oldAuth.isNull()) qunsetenv("XAUTHORITY");
    else qputenv("XAUTHORITY", oldAuth);

    if (!m_conn || xcb_connection_has_error(m_conn)) {
        if (m_conn) {
            xcb_disconnect(m_conn);
            m_conn = nullptr;
        }
        if (errorOut) *errorOut = QStringLiteral("xcb_connect failed for %1").arg(m_display);
        return false;
    }

    const xcb_setup_t *setup = xcb_get_setup(m_conn);
    xcb_screen_iterator_t iter = xcb_setup_roots_iterator(setup);
    for (int i = 0; i < screenNum; ++i) xcb_screen_next(&iter);
    if (!iter.data) {
        if (errorOut) *errorOut = QStringLiteral("Failed to locate X11 root screen");
        return false;
    }
    m_rootWin = iter.data->root;

    auto *ewmh = static_cast<xcb_ewmh_connection_t *>(std::calloc(1, sizeof(xcb_ewmh_connection_t)));
    if (!ewmh) {
        if (errorOut) *errorOut = QStringLiteral("Out of memory allocating xcb_ewmh_connection_t");
        return false;
    }
    xcb_intern_atom_cookie_t *cookies = xcb_ewmh_init_atoms(m_conn, ewmh);
    if (!xcb_ewmh_init_atoms_replies(ewmh, cookies, nullptr)) {
        std::free(ewmh);
        if (errorOut) *errorOut = QStringLiteral("xcb_ewmh_init_atoms failed");
        return false;
    }
    m_ewmh = ewmh;
    return true;
}

bool XvfbDisplayDriver::start(int width, int height, QString *errorOut) {
    if (errorOut) errorOut->clear();
    stop();

    m_width = width;
    m_height = height;

    const QString xvfbBin = QStandardPaths::findExecutable(QStringLiteral("Xvfb"));
    if (xvfbBin.isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("Xvfb not found in PATH");
        return false;
    }

    // Create auth file before starting Xvfb? We need display number from -displayfd first,
    // OR pick a free display via a probe pipe and pass -auth. Since Xvfb writes displayfd after
    // binding, we can create a generic wildcard cookie (or use xauth with display after picking
    // an unused /tmp/.X11-unix/X<N> slot, or launch Xvfb with -auth and -displayfd after pre-populating).
    // Best practice with -displayfd + -auth: probe an unused display slot or use a temporary auth.
    // Even cleaner: generate xauth entry for display numbers 100..250 in task-private Xauthority,
    // then let Xvfb pick display dynamically via -displayfd? Wait: Xvfb -displayfd picks lowest free
    // display starting at 0! So pre-populating entries 0..99 in our task-private m_xauthPath lets
    // Xvfb -displayfd AND -auth work seamlessly together without race conditions!
    QDir().mkpath(m_workDir);
    m_xauthPath = m_workDir + QStringLiteral("/Xauthority");
    QFile::remove(m_xauthPath);
    QString hexCookie;
    hexCookie.reserve(32);
    auto *rng = QRandomGenerator::system();
    for (int i = 0; i < 4; ++i) {
        hexCookie += QStringLiteral("%1").arg(rng->generate(), 8, 16, QLatin1Char('0'));
    }

    const QString xauthBin = QStandardPaths::findExecutable(QStringLiteral("xauth"));
    if (!xauthBin.isEmpty()) {
        QProcess xa;
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.insert(QStringLiteral("XAUTHORITY"), m_xauthPath);
        xa.setProcessEnvironment(env);
        xa.start(xauthBin, {QStringLiteral("-q"), QStringLiteral("-f"), m_xauthPath, QStringLiteral("source"), QStringLiteral("-")});
        if (xa.waitForStarted(3000)) {
            QByteArray cmds;
            for (int d = 0; d < 128; ++d) {
                cmds += QStringLiteral("add :%1 . %2\n").arg(d).arg(hexCookie).toLatin1();
            }
            xa.write(cmds);
            xa.closeWriteChannel();
            xa.waitForFinished(5000);
        }
        QFile::setPermissions(m_xauthPath, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    }

    int pipeFds[2] = {-1, -1};
    if (::pipe(pipeFds) != 0) {
        if (errorOut) *errorOut = QStringLiteral("pipe() failed for Xvfb -displayfd");
        return false;
    }
    // Keep write end inheritable by child Xvfb, mark read end CLOEXEC
    ::fcntl(pipeFds[0], F_SETFD, FD_CLOEXEC);
    ::fcntl(pipeFds[1], F_SETFD, 0);

    QStringList args{
        QStringLiteral("-displayfd"), QString::number(pipeFds[1]),
        QStringLiteral("-screen"), QStringLiteral("0"), QStringLiteral("%1x%2x24").arg(m_width).arg(m_height),
        QStringLiteral("-nolisten"), QStringLiteral("tcp"),
    };
    if (QFileInfo::exists(m_xauthPath)) {
        args << QStringLiteral("-auth") << m_xauthPath;
    }

    m_xvfb.setProgram(xvfbBin);
    m_xvfb.setArguments(args);
    m_xvfb.start();
    ::close(pipeFds[1]);

    if (!m_xvfb.waitForStarted(5000)) {
        ::close(pipeFds[0]);
        if (errorOut) *errorOut = QStringLiteral("Failed to start Xvfb");
        return false;
    }

    // Read display number with timeout using poll
    char dispBuf[32] = {};
    QElapsedTimer timer;
    timer.start();
    ssize_t nread = 0;
    ::fcntl(pipeFds[0], F_SETFL, O_NONBLOCK);
    while (timer.elapsed() < 8000 && nread <= 0) {
        nread = ::read(pipeFds[0], dispBuf, sizeof(dispBuf) - 1);
        if (nread <= 0) {
            if (m_xvfb.state() != QProcess::Running) break;
            QThread::msleep(30);
        }
    }
    ::close(pipeFds[0]);

    const QString dispNum = QString::fromLatin1(dispBuf, nread > 0 ? static_cast<int>(nread) : 0).trimmed();
    bool okNum = false;
    (void)dispNum.toInt(&okNum);
    if (!okNum) {
        stop();
        if (errorOut) *errorOut = QStringLiteral("Xvfb failed to report display number via -displayfd");
        return false;
    }
    m_display = QStringLiteral(":") + dispNum;

    // Ensure auth entry exists for dispNum if >= 128
    if (!xauthBin.isEmpty() && dispNum.toInt() >= 128) {
        (void)createXauthCookie(dispNum, nullptr);
    }

    if (!connectXcb(errorOut)) {
        stop();
        return false;
    }

    // Start independent lightweight window manager (openbox) inside this Xvfb display
    const QString obBin = QStandardPaths::findExecutable(QStringLiteral("openbox"));
    if (!obBin.isEmpty()) {
        QProcessEnvironment obEnv = QProcessEnvironment::systemEnvironment();
        obEnv.insert(QStringLiteral("DISPLAY"), m_display);
        if (QFileInfo::exists(m_xauthPath)) {
            obEnv.insert(QStringLiteral("XAUTHORITY"), m_xauthPath);
        }
        obEnv.insert(QStringLiteral("HOME"), m_workDir);
        m_openbox.setProcessEnvironment(obEnv);
        m_openbox.start(obBin, QStringList());
        if (m_openbox.waitForStarted(3000)) {
            // Wait up to 3s for EWMH _NET_SUPPORTING_WM_CHECK readiness
            QElapsedTimer wmTimer;
            wmTimer.start();
            auto *ewmh = static_cast<xcb_ewmh_connection_t *>(m_ewmh);
            while (wmTimer.elapsed() < 3000) {
                xcb_window_t wmWin = XCB_NONE;
                if (xcb_ewmh_get_supporting_wm_check_reply(
                        ewmh, xcb_ewmh_get_supporting_wm_check(ewmh, m_rootWin), &wmWin, nullptr)
                    && wmWin != XCB_NONE) {
                    break;
                }
                QThread::msleep(50);
            }
        }
    }

    return true;
}

void XvfbDisplayDriver::stop() {
    releaseAllKeys();
    if (m_ewmh) {
        auto *ewmh = static_cast<xcb_ewmh_connection_t *>(m_ewmh);
        xcb_ewmh_connection_wipe(ewmh);
        std::free(ewmh);
        m_ewmh = nullptr;
    }
    if (m_conn) {
        xcb_disconnect(m_conn);
        m_conn = nullptr;
    }
    if (m_openbox.state() != QProcess::NotRunning) {
        m_openbox.terminate();
        if (!m_openbox.waitForFinished(2000)) {
            m_openbox.kill();
            m_openbox.waitForFinished(1000);
        }
    }
    if (m_xvfb.state() != QProcess::NotRunning) {
        m_xvfb.terminate();
        if (!m_xvfb.waitForFinished(3000)) {
            m_xvfb.kill();
            m_xvfb.waitForFinished(1000);
        }
    }
    if (!m_xauthPath.isEmpty()) {
        QFile::remove(m_xauthPath);
        m_xauthPath.clear();
    }
    m_display.clear();
    m_rootWin = 0;
}

bool XvfbDisplayDriver::isRunning() const {
    return m_conn != nullptr && m_xvfb.state() == QProcess::Running;
}

quint32 XvfbDisplayDriver::internAtom(const char *name) {
    if (!m_conn || !name) return XCB_ATOM_NONE;
    xcb_intern_atom_cookie_t ck = xcb_intern_atom(m_conn, 0, static_cast<uint16_t>(std::strlen(name)), name);
    xcb_intern_atom_reply_t *rep = xcb_intern_atom_reply(m_conn, ck, nullptr);
    if (!rep) return XCB_ATOM_NONE;
    const quint32 atom = rep->atom;
    std::free(rep);
    return atom;
}

QString XvfbDisplayDriver::queryWindowTitle(quint32 win) {
    if (!m_conn || !m_ewmh) return {};
    auto *ewmh = static_cast<xcb_ewmh_connection_t *>(m_ewmh);
    xcb_ewmh_get_utf8_strings_reply_t utf8Rep{};
    if (xcb_ewmh_get_wm_name_reply(ewmh, xcb_ewmh_get_wm_name(ewmh, win), &utf8Rep, nullptr)) {
        const QString title = QString::fromUtf8(utf8Rep.strings, static_cast<int>(utf8Rep.strings_len));
        xcb_ewmh_get_utf8_strings_reply_wipe(&utf8Rep);
        if (!title.isEmpty()) return title;
    }
    xcb_get_property_cookie_t ck = xcb_get_property(m_conn, 0, win, XCB_ATOM_WM_NAME, XCB_ATOM_STRING, 0, 256);
    xcb_get_property_reply_t *rep = xcb_get_property_reply(m_conn, ck, nullptr);
    if (!rep) return {};
    const QString fallback = QString::fromLatin1(
        static_cast<const char *>(xcb_get_property_value(rep)),
        xcb_get_property_value_length(rep));
    std::free(rep);
    return fallback;
}

QString XvfbDisplayDriver::queryWindowClass(quint32 win) {
    if (!m_conn) return {};
    xcb_get_property_cookie_t ck = xcb_get_property(m_conn, 0, win, XCB_ATOM_WM_CLASS, XCB_ATOM_STRING, 0, 256);
    xcb_get_property_reply_t *rep = xcb_get_property_reply(m_conn, ck, nullptr);
    if (!rep) return {};
    QByteArray raw(static_cast<const char *>(xcb_get_property_value(rep)), xcb_get_property_value_length(rep));
    std::free(rep);
    raw.replace('\0', ' ');
    return QString::fromLatin1(raw).trimmed();
}

void XvfbDisplayDriver::queryWindowProtocols(quint32 win, bool *supportsPing, bool *supportsDelete) {
    if (supportsPing) *supportsPing = false;
    if (supportsDelete) *supportsDelete = false;
    if (!m_conn || !m_ewmh) return;

    const quint32 wmProtocols = internAtom("WM_PROTOCOLS");
    const quint32 wmDelete = internAtom("WM_DELETE_WINDOW");
    if (wmProtocols == XCB_ATOM_NONE) return;

    xcb_get_property_cookie_t ck = xcb_get_property(m_conn, 0, win, wmProtocols, XCB_ATOM_ATOM, 0, 64);
    xcb_get_property_reply_t *rep = xcb_get_property_reply(m_conn, ck, nullptr);
    if (!rep) return;

    auto *ewmh = static_cast<xcb_ewmh_connection_t *>(m_ewmh);
    const int count = xcb_get_property_value_length(rep) / static_cast<int>(sizeof(xcb_atom_t));
    const auto *atoms = static_cast<const xcb_atom_t *>(xcb_get_property_value(rep));
    for (int i = 0; i < count; ++i) {
        if (atoms[i] == ewmh->_NET_WM_PING && supportsPing) *supportsPing = true;
        if (atoms[i] == wmDelete && supportsDelete) *supportsDelete = true;
    }
    std::free(rep);
}

QList<WindowInfo> XvfbDisplayDriver::listWindows() {
    QList<WindowInfo> result;
    if (!m_conn || !m_ewmh) return result;

    auto *ewmh = static_cast<xcb_ewmh_connection_t *>(m_ewmh);
    QList<xcb_window_t> ids;
    xcb_ewmh_get_windows_reply_t listRep{};
    if (xcb_ewmh_get_client_list_reply(ewmh, xcb_ewmh_get_client_list(ewmh, 0), &listRep, nullptr)) {
        for (uint32_t i = 0; i < listRep.windows_len; ++i) {
            ids.append(listRep.windows[i]);
        }
        xcb_ewmh_get_windows_reply_wipe(&listRep);
    }

    // Fallback: query root children if WM has not yet populated _NET_CLIENT_LIST
    if (ids.isEmpty()) {
        xcb_query_tree_cookie_t tck = xcb_query_tree(m_conn, m_rootWin);
        xcb_query_tree_reply_t *trep = xcb_query_tree_reply(m_conn, tck, nullptr);
        if (trep) {
            const int n = xcb_query_tree_children_length(trep);
            const xcb_window_t *ch = xcb_query_tree_children(trep);
            for (int i = 0; i < n; ++i) {
                xcb_get_window_attributes_reply_t *attr =
                    xcb_get_window_attributes_reply(m_conn, xcb_get_window_attributes(m_conn, ch[i]), nullptr);
                if (attr) {
                    if (attr->map_state == XCB_MAP_STATE_VIEWABLE) {
                        ids.append(ch[i]);
                    }
                    std::free(attr);
                }
            }
            std::free(trep);
        }
    }

    for (xcb_window_t win : ids) {
        WindowInfo info;
        info.windowId = win;
        info.title = queryWindowTitle(win);
        info.wmClass = queryWindowClass(win);

        uint32_t pidVal = 0;
        if (xcb_ewmh_get_wm_pid_reply(ewmh, xcb_ewmh_get_wm_pid(ewmh, win), &pidVal, nullptr)) {
            info.pid = static_cast<qint64>(pidVal);
        }

        xcb_get_geometry_reply_t *geom =
            xcb_get_geometry_reply(m_conn, xcb_get_geometry(m_conn, win), nullptr);
        if (geom) {
            int gx = geom->x;
            int gy = geom->y;
            xcb_translate_coordinates_reply_t *tr = xcb_translate_coordinates_reply(
                m_conn, xcb_translate_coordinates(m_conn, win, m_rootWin, 0, 0), nullptr);
            if (tr) {
                gx = tr->dst_x;
                gy = tr->dst_y;
                std::free(tr);
            }
            info.geometry = QRect(gx, gy, geom->width, geom->height);
            std::free(geom);
        }

        queryWindowProtocols(win, &info.supportsPing, &info.supportsDelete);
        result.append(info);
    }

    return result;
}

QImage XvfbDisplayDriver::captureWindow(quint64 windowId) {
    if (!m_conn || windowId == 0) return {};
    const xcb_window_t win = static_cast<xcb_window_t>(windowId);
    xcb_get_geometry_reply_t *geom = xcb_get_geometry_reply(m_conn, xcb_get_geometry(m_conn, win), nullptr);
    if (!geom) return {};
    const uint16_t w = geom->width;
    const uint16_t h = geom->height;
    std::free(geom);
    if (w == 0 || h == 0) return {};

    xcb_image_t *img = xcb_image_get(m_conn, win, 0, 0, w, h, ~0u, XCB_IMAGE_FORMAT_Z_PIXMAP);
    if (!img) return {};

    QImage qimg(w, h, QImage::Format_RGB32);
    for (int y = 0; y < h; ++y) {
        QRgb *dst = reinterpret_cast<QRgb *>(qimg.scanLine(y));
        for (int x = 0; x < w; ++x) {
            const uint32_t px = xcb_image_get_pixel(img, x, y);
            dst[x] = qRgb((px >> 16) & 0xffu, (px >> 8) & 0xffu, px & 0xffu);
        }
    }
    xcb_image_destroy(img);
    return qimg;
}

QImage XvfbDisplayDriver::captureScreen() {
    return captureWindow(m_rootWin);
}

bool XvfbDisplayDriver::pingWindow(quint64 windowId, int timeoutMs, int *elapsedMsOut) {
    if (elapsedMsOut) *elapsedMsOut = -1;
    if (!m_conn || !m_ewmh || windowId == 0) return false;

    const xcb_window_t win = static_cast<xcb_window_t>(windowId);
    bool supportsPing = false;
    queryWindowProtocols(win, &supportsPing, nullptr);
    if (!supportsPing) {
        return false;
    }

    // Listen for StructureNotify/SubstructureRedirect replies on root? EWMH _NET_WM_PING
    // requires client to forward the event back to root with SubstructureRedirect | SubstructureNotify.
    // Register SubstructureNotify on root to receive ping replies, and drain stale events first.
    const uint32_t mask = XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY;
    xcb_change_window_attributes(m_conn, m_rootWin, XCB_CW_EVENT_MASK, &mask);
    xcb_flush(m_conn);
    while (xcb_generic_event_t *ev = xcb_poll_for_event(m_conn)) {
        std::free(ev);
    }

    auto *ewmh = static_cast<xcb_ewmh_connection_t *>(m_ewmh);
    const uint32_t stamp = static_cast<uint32_t>(QDateTime::currentMSecsSinceEpoch() & 0xffffffffu);
    xcb_client_message_event_t cm{};
    cm.response_type = XCB_CLIENT_MESSAGE;
    cm.format = 32;
    cm.window = win;
    cm.type = internAtom("WM_PROTOCOLS");
    cm.data.data32[0] = ewmh->_NET_WM_PING;
    cm.data.data32[1] = stamp;
    cm.data.data32[2] = win;

    QElapsedTimer timer;
    timer.start();
    xcb_send_event(m_conn, 0, win, XCB_EVENT_MASK_NO_EVENT, reinterpret_cast<const char *>(&cm));
    xcb_flush(m_conn);

    while (timer.elapsed() < timeoutMs) {
        xcb_generic_event_t *ev = xcb_poll_for_event(m_conn);
        if (ev) {
            const uint8_t rtype = ev->response_type & ~0x80u;
            if (rtype == XCB_CLIENT_MESSAGE) {
                const auto *rep = reinterpret_cast<const xcb_client_message_event_t *>(ev);
                if (rep->data.data32[0] == ewmh->_NET_WM_PING
                    && rep->data.data32[1] == stamp
                    && rep->data.data32[2] == win) {
                    std::free(ev);
                    if (elapsedMsOut) *elapsedMsOut = static_cast<int>(timer.elapsed());
                    return true;
                }
            }
            std::free(ev);
        } else {
            QThread::msleep(20);
        }
    }
    return false;
}

bool XvfbDisplayDriver::closeWindow(quint64 windowId) {
    if (!m_conn || windowId == 0) return false;
    const xcb_window_t win = static_cast<xcb_window_t>(windowId);
    const quint32 wmProtocols = internAtom("WM_PROTOCOLS");
    const quint32 wmDelete = internAtom("WM_DELETE_WINDOW");
    if (wmProtocols == XCB_ATOM_NONE || wmDelete == XCB_ATOM_NONE) return false;

    xcb_client_message_event_t cm{};
    cm.response_type = XCB_CLIENT_MESSAGE;
    cm.format = 32;
    cm.window = win;
    cm.type = wmProtocols;
    cm.data.data32[0] = wmDelete;
    cm.data.data32[1] = XCB_CURRENT_TIME;

    xcb_send_event(m_conn, 0, win, XCB_EVENT_MASK_NO_EVENT, reinterpret_cast<const char *>(&cm));
    xcb_flush(m_conn);
    return true;
}

bool XvfbDisplayDriver::activateWindow(quint64 windowId) {
    if (!m_conn || !m_ewmh || windowId == 0) return false;
    auto *ewmh = static_cast<xcb_ewmh_connection_t *>(m_ewmh);
    const xcb_window_t win = static_cast<xcb_window_t>(windowId);
    xcb_ewmh_request_change_active_window(ewmh, 0, win, XCB_EWMH_CLIENT_SOURCE_TYPE_NORMAL, XCB_CURRENT_TIME, XCB_NONE);
    xcb_set_input_focus(m_conn, XCB_INPUT_FOCUS_POINTER_ROOT, win, XCB_CURRENT_TIME);
    xcb_flush(m_conn);
    return true;
}

quint8 XvfbDisplayDriver::keysymToKeycode(quint32 keysym) {
    if (!m_conn) return 0;
    const xcb_setup_t *setup = xcb_get_setup(m_conn);
    const xcb_keycode_t minKc = setup->min_keycode;
    const xcb_keycode_t maxKc = setup->max_keycode;
    const uint8_t count = static_cast<uint8_t>(maxKc - minKc + 1);
    xcb_get_keyboard_mapping_reply_t *rep = xcb_get_keyboard_mapping_reply(
        m_conn, xcb_get_keyboard_mapping(m_conn, minKc, count), nullptr);
    if (!rep) return 0;

    const int symsPerCode = rep->keysyms_per_keycode;
    const xcb_keysym_t *syms = xcb_get_keyboard_mapping_keysyms(rep);
    const int totalLen = xcb_get_keyboard_mapping_keysyms_length(rep);
    quint8 found = 0;
    if (symsPerCode > 0) {
        for (int i = 0; i < count; ++i) {
            const int base = i * symsPerCode;
            for (int col = 0; col < symsPerCode && (base + col) < totalLen; ++col) {
                if (syms[base + col] == keysym) {
                    found = static_cast<quint8>(minKc + i);
                    break;
                }
            }
            if (found != 0) break;
        }
    }
    std::free(rep);
    return found;
}

bool XvfbDisplayDriver::sendKeySym(quint32 keysym) {
    if (!m_conn) return false;
    const quint8 kc = keysymToKeycode(keysym);
    if (kc == 0) return false;

    m_pressedKeycodes.append(kc);
    xcb_test_fake_input(m_conn, XCB_KEY_PRESS, kc, XCB_CURRENT_TIME, m_rootWin, 0, 0, 0);
    xcb_flush(m_conn);
    QThread::msleep(30);
    xcb_test_fake_input(m_conn, XCB_KEY_RELEASE, kc, XCB_CURRENT_TIME, m_rootWin, 0, 0, 0);
    xcb_flush(m_conn);
    m_pressedKeycodes.removeAll(kc);
    return true;
}

bool XvfbDisplayDriver::sendClick(int x, int y, int button) {
    if (!m_conn) return false;
    xcb_test_fake_input(m_conn, XCB_MOTION_NOTIFY, 0, XCB_CURRENT_TIME, m_rootWin,
                        static_cast<int16_t>(x), static_cast<int16_t>(y), 0);
    xcb_test_fake_input(m_conn, XCB_BUTTON_PRESS, static_cast<uint8_t>(button),
                        XCB_CURRENT_TIME, m_rootWin, 0, 0, 0);
    xcb_flush(m_conn);
    QThread::msleep(30);
    xcb_test_fake_input(m_conn, XCB_BUTTON_RELEASE, static_cast<uint8_t>(button),
                        XCB_CURRENT_TIME, m_rootWin, 0, 0, 0);
    xcb_flush(m_conn);
    return true;
}

void XvfbDisplayDriver::releaseAllKeys() {
    if (!m_conn) {
        m_pressedKeycodes.clear();
        return;
    }
    for (quint8 kc : m_pressedKeycodes) {
        xcb_test_fake_input(m_conn, XCB_KEY_RELEASE, kc, XCB_CURRENT_TIME, m_rootWin, 0, 0, 0);
    }
    xcb_flush(m_conn);
    m_pressedKeycodes.clear();
}

} // namespace wv
