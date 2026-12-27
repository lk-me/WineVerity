#include "xvfb_display_driver.h"

#if !defined(WINEVERITY_HAS_XCB) || WINEVERITY_HAS_XCB

#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QPair>
#include <QRandomGenerator>
#include <QSet>
#include <QStandardPaths>
#include <QThread>
#include <QVector>

#include <xcb/xcb.h>
#include <xcb/xcb_ewmh.h>
#include <xcb/xcb_image.h>
#include <xcb/xtest.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>

namespace wv {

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

bool XvfbDisplayDriver::prepareXauthAndPipe(int pipeFds[2], QString *errorOut) {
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

    if (::pipe(pipeFds) != 0) {
        if (errorOut) *errorOut = QStringLiteral("pipe() failed for X server -displayfd");
        return false;
    }
    ::fcntl(pipeFds[0], F_SETFD, FD_CLOEXEC);
    ::fcntl(pipeFds[1], F_SETFD, 0);
    return true;
}

bool XvfbDisplayDriver::finishServerStartup(int pipeReadFd, QString *errorOut) {
    char dispBuf[32] = {};
    QElapsedTimer timer;
    timer.start();
    ssize_t nread = 0;
    ::fcntl(pipeReadFd, F_SETFL, O_NONBLOCK);
    while (timer.elapsed() < 8000 && nread <= 0) {
        nread = ::read(pipeReadFd, dispBuf, sizeof(dispBuf) - 1);
        if (nread <= 0) {
            if (m_xvfb.state() != QProcess::Running) break;
            QThread::msleep(30);
        }
    }
    ::close(pipeReadFd);

    const QString dispNum = QString::fromLatin1(dispBuf, nread > 0 ? static_cast<int>(nread) : 0).trimmed();
    bool okNum = false;
    (void)dispNum.toInt(&okNum);
    if (!okNum) {
        stop();
        if (errorOut) *errorOut = QStringLiteral("X server failed to report display number via -displayfd");
        return false;
    }
    m_display = QStringLiteral(":") + dispNum;

    const QString xauthBin = QStandardPaths::findExecutable(QStringLiteral("xauth"));
    if (!xauthBin.isEmpty() && dispNum.toInt() >= 128) {
        (void)createXauthCookie(dispNum, nullptr);
    }

    if (!connectXcb(errorOut)) {
        stop();
        return false;
    }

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

    int pipeFds[2] = {-1, -1};
    if (!prepareXauthAndPipe(pipeFds, errorOut)) {
        return false;
    }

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

    return finishServerStartup(pipeFds[0], errorOut);
}

void XvfbDisplayDriver::stop() {
    releaseAllKeys();
    if (m_clipboardOwner.state() != QProcess::NotRunning) {
        m_clipboardOwner.terminate();
        if (!m_clipboardOwner.waitForFinished(1000)) {
            m_clipboardOwner.kill();
            m_clipboardOwner.waitForFinished(500);
        }
    }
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
    bool wmActive = false;
    xcb_window_t wmWin = XCB_NONE;
    if (xcb_ewmh_get_supporting_wm_check_reply(
            ewmh, xcb_ewmh_get_supporting_wm_check(ewmh, m_rootWin), &wmWin, nullptr)
        && wmWin != XCB_NONE) {
        wmActive = true;
    }

    xcb_ewmh_get_windows_reply_t listRep{};
    if (xcb_ewmh_get_client_list_reply(ewmh, xcb_ewmh_get_client_list(ewmh, 0), &listRep, nullptr)) {
        for (uint32_t i = 0; i < listRep.windows_len; ++i) {
            ids.append(listRep.windows[i]);
        }
        xcb_ewmh_get_windows_reply_wipe(&listRep);
    }

    // Only fall back to root children when no EWMH window manager is running
    if (ids.isEmpty() && !wmActive) {
        xcb_query_tree_cookie_t tck = xcb_query_tree(m_conn, m_rootWin);
        xcb_query_tree_reply_t *trep = xcb_query_tree_reply(m_conn, tck, nullptr);
        if (trep) {
            const int n = xcb_query_tree_children_length(trep);
            const xcb_window_t *ch = xcb_query_tree_children(trep);
            for (int i = 0; i < n; ++i) {
                xcb_get_window_attributes_reply_t *attr =
                    xcb_get_window_attributes_reply(m_conn, xcb_get_window_attributes(m_conn, ch[i]), nullptr);
                if (attr) {
                    if (attr->map_state == XCB_MAP_STATE_VIEWABLE && !attr->override_redirect) {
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

        xcb_ewmh_get_atoms_reply_t wt{};
        if (xcb_ewmh_get_wm_window_type_reply(ewmh, xcb_ewmh_get_wm_window_type(ewmh, win), &wt, nullptr)) {
            for (uint32_t k = 0; k < wt.atoms_len; ++k) {
                const xcb_atom_t a = wt.atoms[k];
                if (a == ewmh->_NET_WM_WINDOW_TYPE_DIALOG) {
                    info.windowType = QStringLiteral("dialog");
                    break;
                }
                if (a == ewmh->_NET_WM_WINDOW_TYPE_UTILITY) {
                    info.windowType = QStringLiteral("utility");
                    break;
                }
                if (a == ewmh->_NET_WM_WINDOW_TYPE_SPLASH) {
                    info.windowType = QStringLiteral("splash");
                    break;
                }
                if (a == ewmh->_NET_WM_WINDOW_TYPE_TOOLBAR) {
                    info.windowType = QStringLiteral("toolbar");
                    break;
                }
                if (a == ewmh->_NET_WM_WINDOW_TYPE_NORMAL) {
                    info.windowType = QStringLiteral("normal");
                }
            }
            xcb_ewmh_get_atoms_reply_wipe(&wt);
        }

        xcb_get_property_reply_t *trProp = xcb_get_property_reply(
            m_conn,
            xcb_get_property(m_conn, 0, win, XCB_ATOM_WM_TRANSIENT_FOR, XCB_ATOM_WINDOW, 0, 1),
            nullptr);
        if (trProp) {
            if (xcb_get_property_value_length(trProp) >= static_cast<int>(sizeof(xcb_window_t))) {
                const auto *val = reinterpret_cast<const xcb_window_t *>(xcb_get_property_value(trProp));
                info.transientFor = static_cast<quint64>(*val);
            }
            std::free(trProp);
        }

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
    if (!img) {
        // Fallback when window extends partially outside root screen (X11 GetImage returns BadMatch)
        if (win != m_rootWin && m_rootWin != 0) {
            xcb_translate_coordinates_reply_t *tr = xcb_translate_coordinates_reply(
                m_conn, xcb_translate_coordinates(m_conn, win, m_rootWin, 0, 0), nullptr);
            if (tr) {
                const QRect rootBox(tr->dst_x, tr->dst_y, static_cast<int>(w), static_cast<int>(h));
                std::free(tr);
                return captureRegion(rootBox);
            }
        }
        return {};
    }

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

QImage XvfbDisplayDriver::captureRegion(const QRect &rect) {
    if (!m_conn || m_rootWin == 0 || !rect.isValid()) return {};
    xcb_get_geometry_reply_t *geom =
        xcb_get_geometry_reply(m_conn, xcb_get_geometry(m_conn, m_rootWin), nullptr);
    if (!geom) return {};
    const QRect rootRect(0, 0, static_cast<int>(geom->width), static_cast<int>(geom->height));
    std::free(geom);

    const QRect clamped = rect.intersected(rootRect);
    if (clamped.x() < 0 || clamped.y() < 0 || clamped.x() > 32767 || clamped.y() > 32767
        || clamped.width() <= 0 || clamped.height() <= 0
        || clamped.width() > 65535 || clamped.height() > 65535) {
        return {};
    }

    xcb_image_t *img = xcb_image_get(m_conn,
                                     m_rootWin,
                                     static_cast<int16_t>(clamped.x()),
                                     static_cast<int16_t>(clamped.y()),
                                     static_cast<uint16_t>(clamped.width()),
                                     static_cast<uint16_t>(clamped.height()),
                                     ~0u,
                                     XCB_IMAGE_FORMAT_Z_PIXMAP);
    if (!img) return {};

    const int w = std::min<int>(clamped.width(), static_cast<int>(img->width));
    const int h = std::min<int>(clamped.height(), static_cast<int>(img->height));
    if (w <= 0 || h <= 0) {
        xcb_image_destroy(img);
        return {};
    }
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

QList<PopupWindowInfo> XvfbDisplayDriver::listOverrideRedirectPopups() {
    QList<PopupWindowInfo> popups;
    if (!m_conn || m_rootWin == 0) return popups;

    xcb_query_tree_reply_t *trep = xcb_query_tree_reply(m_conn, xcb_query_tree(m_conn, m_rootWin), nullptr);
    if (!trep) return popups;

    const int n = xcb_query_tree_children_length(trep);
    const xcb_window_t *ch = xcb_query_tree_children(trep);
    for (int i = 0; i < n; ++i) {
        xcb_get_window_attributes_reply_t *attr =
            xcb_get_window_attributes_reply(m_conn, xcb_get_window_attributes(m_conn, ch[i]), nullptr);
        if (!attr) continue;
        const bool isPopup = (attr->map_state == XCB_MAP_STATE_VIEWABLE && attr->override_redirect != 0);
        std::free(attr);
        if (!isPopup) continue;

        xcb_get_geometry_reply_t *geom =
            xcb_get_geometry_reply(m_conn, xcb_get_geometry(m_conn, ch[i]), nullptr);
        if (!geom) continue;
        const int gx = geom->x;
        const int gy = geom->y;
        const int gw = geom->width;
        const int gh = geom->height;
        std::free(geom);

        if (gw < 20 || gh < 16) continue;
        PopupWindowInfo info;
        info.windowId = ch[i];
        info.geometry = QRect(gx, gy, gw, gh);
        info.wmClass = queryWindowClass(ch[i]);
        info.title = queryWindowTitle(ch[i]);

        if (m_ewmh) {
            auto *ewmh = static_cast<xcb_ewmh_connection_t *>(m_ewmh);
            uint32_t pidVal = 0;
            if (xcb_ewmh_get_wm_pid_reply(ewmh, xcb_ewmh_get_wm_pid(ewmh, ch[i]), &pidVal, nullptr)) {
                info.pid = static_cast<qint64>(pidVal);
            }
            xcb_ewmh_get_atoms_reply_t wt{};
            if (xcb_ewmh_get_wm_window_type_reply(ewmh, xcb_ewmh_get_wm_window_type(ewmh, ch[i]), &wt, nullptr)) {
                for (uint32_t k = 0; k < wt.atoms_len; ++k) {
                    const xcb_atom_t a = wt.atoms[k];
                    if (a == ewmh->_NET_WM_WINDOW_TYPE_TOOLTIP) {
                        info.windowType = QStringLiteral("tooltip");
                        break;
                    }
                    if (a == ewmh->_NET_WM_WINDOW_TYPE_NOTIFICATION) {
                        info.windowType = QStringLiteral("notification");
                        break;
                    }
                    if (a == ewmh->_NET_WM_WINDOW_TYPE_SPLASH) {
                        info.windowType = QStringLiteral("splash");
                        break;
                    }
                    if (a == ewmh->_NET_WM_WINDOW_TYPE_DND) {
                        info.windowType = QStringLiteral("dnd");
                        break;
                    }
                    if (a == ewmh->_NET_WM_WINDOW_TYPE_POPUP_MENU) {
                        info.windowType = QStringLiteral("popup_menu");
                        break;
                    }
                    if (a == ewmh->_NET_WM_WINDOW_TYPE_DROPDOWN_MENU) {
                        info.windowType = QStringLiteral("dropdown_menu");
                        break;
                    }
                    if (a == ewmh->_NET_WM_WINDOW_TYPE_MENU) {
                        info.windowType = QStringLiteral("menu");
                        break;
                    }
                    if (a == ewmh->_NET_WM_WINDOW_TYPE_COMBO) {
                        info.windowType = QStringLiteral("combo");
                        break;
                    }
                    if (a == ewmh->_NET_WM_WINDOW_TYPE_UTILITY) {
                        info.windowType = QStringLiteral("utility");
                    } else if (a == ewmh->_NET_WM_WINDOW_TYPE_DIALOG) {
                        info.windowType = QStringLiteral("dialog");
                    } else if (a == ewmh->_NET_WM_WINDOW_TYPE_NORMAL) {
                        info.windowType = QStringLiteral("normal");
                    }
                }
                xcb_ewmh_get_atoms_reply_wipe(&wt);
            }
        }

        xcb_get_property_reply_t *trProp = xcb_get_property_reply(
            m_conn,
            xcb_get_property(m_conn, 0, ch[i], XCB_ATOM_WM_TRANSIENT_FOR, XCB_ATOM_WINDOW, 0, 1),
            nullptr);
        if (trProp) {
            if (xcb_get_property_value_length(trProp) >= static_cast<int>(sizeof(xcb_window_t))) {
                const auto *val = reinterpret_cast<const xcb_window_t *>(xcb_get_property_value(trProp));
                info.transientFor = static_cast<quint64>(*val);
            }
            std::free(trProp);
        }

        popups.append(info);
    }
    std::free(trep);
    return popups;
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

quint64 XvfbDisplayDriver::activeWindow() {
    if (!m_conn || !m_ewmh || xcb_connection_has_error(m_conn)) return 0;
    auto *ewmh = static_cast<xcb_ewmh_connection_t *>(m_ewmh);
    xcb_window_t activeWin = XCB_NONE;
    if (xcb_ewmh_get_active_window_reply(ewmh, xcb_ewmh_get_active_window(ewmh, 0), &activeWin, nullptr)
        && activeWin != XCB_NONE) {
        return static_cast<quint64>(activeWin);
    }
    xcb_get_input_focus_reply_t *frep =
        xcb_get_input_focus_reply(m_conn, xcb_get_input_focus(m_conn), nullptr);
    if (!frep) return 0;
    const xcb_window_t focusWin = frep->focus;
    std::free(frep);
    if (focusWin == XCB_NONE || focusWin == XCB_INPUT_FOCUS_POINTER_ROOT || focusWin == m_rootWin) {
        return 0;
    }
    return static_cast<quint64>(focusWin);
}

bool XvfbDisplayDriver::activateWindow(quint64 windowId) {
    if (!m_conn || !m_ewmh || windowId == 0 || xcb_connection_has_error(m_conn)) return false;
    const xcb_window_t win = static_cast<xcb_window_t>(windowId);

    // Verify target window exists before requesting focus
    xcb_get_geometry_reply_t *geom = xcb_get_geometry_reply(m_conn, xcb_get_geometry(m_conn, win), nullptr);
    if (!geom) return false;
    std::free(geom);

    // Preserve active window's existing popup menu focus grab if already active
    if (activeWindow() == windowId) {
        return true;
    }

    auto *ewmh = static_cast<xcb_ewmh_connection_t *>(m_ewmh);
    xcb_ewmh_request_change_active_window(ewmh, 0, win, XCB_EWMH_CLIENT_SOURCE_TYPE_NORMAL, XCB_CURRENT_TIME, XCB_NONE);
    xcb_set_input_focus(m_conn, XCB_INPUT_FOCUS_POINTER_ROOT, win, XCB_CURRENT_TIME);
    xcb_flush(m_conn);
    return !xcb_connection_has_error(m_conn);
}

bool XvfbDisplayDriver::resizeWindow(quint64 windowId, int width, int height) {
    if (!m_conn || windowId == 0 || width <= 0 || height <= 0 || xcb_connection_has_error(m_conn)) {
        return false;
    }
    const xcb_window_t win = static_cast<xcb_window_t>(windowId);
    // Openbox/EWMH window managers ignore xcb_configure_window on maximized/fullscreen windows
    // (e.g. after resizing to full screen 1280x800). Explicitly remove _NET_WM_STATE_MAXIMIZED_*
    // and _NET_WM_STATE_FULLSCREEN first when resizing to a non-fullscreen target!
    if (m_ewmh && m_rootWin != 0 && (width < m_width || height < m_height)) {
        auto *ewmh = static_cast<xcb_ewmh_connection_t *>(m_ewmh);
        auto sendRemoveState = [&](xcb_atom_t prop1, xcb_atom_t prop2) {
            if (prop1 == XCB_ATOM_NONE) return;
            xcb_client_message_event_t ev{};
            ev.response_type = XCB_CLIENT_MESSAGE;
            ev.format = 32;
            ev.window = win;
            ev.type = ewmh->_NET_WM_STATE;
            ev.data.data32[0] = 0; // _NET_WM_STATE_REMOVE
            ev.data.data32[1] = prop1;
            ev.data.data32[2] = prop2;
            ev.data.data32[3] = 2; // source indication: pager/automation
            xcb_send_event(m_conn, 0, m_rootWin,
                           XCB_EVENT_MASK_SUBSTRUCTURE_REDIRECT | XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY,
                           reinterpret_cast<const char *>(&ev));
        };
        sendRemoveState(ewmh->_NET_WM_STATE_MAXIMIZED_HORZ, ewmh->_NET_WM_STATE_MAXIMIZED_VERT);
        sendRemoveState(ewmh->_NET_WM_STATE_FULLSCREEN, XCB_ATOM_NONE);
        xcb_flush(m_conn);
        QThread::msleep(90);
    }
    int targetX = 0;
    int targetY = 0;
    if (m_rootWin != 0) {
        xcb_translate_coordinates_reply_t *tr = xcb_translate_coordinates_reply(
            m_conn, xcb_translate_coordinates(m_conn, win, m_rootWin, 0, 0), nullptr);
        if (tr) {
            targetX = tr->dst_x;
            targetY = tr->dst_y;
            std::free(tr);
        }
    }
    const int maxX = std::max(0, m_width - width);
    const int maxY = std::max(0, m_height - height);
    const int clampedX = std::clamp(targetX, 0, maxX);
    const int clampedY = std::clamp(targetY, 0, maxY);

    const uint32_t values[4] = {
        static_cast<uint32_t>(clampedX),
        static_cast<uint32_t>(clampedY),
        static_cast<uint32_t>(width),
        static_cast<uint32_t>(height),
    };
    xcb_void_cookie_t ck = xcb_configure_window_checked(
        m_conn, win,
        XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y | XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT,
        values);
    xcb_generic_error_t *err = xcb_request_check(m_conn, ck);
    if (err) {
        std::free(err);
        return false;
    }
    xcb_flush(m_conn);
    return !xcb_connection_has_error(m_conn);
}

quint8 XvfbDisplayDriver::keysymToKeycodeWithShift(quint32 keysym, bool *needShiftOut) {
    if (needShiftOut) *needShiftOut = false;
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
    bool needShift = false;

    if (symsPerCode > 0) {
        // First pass: check column 0 (unshifted)
        for (int i = 0; i < count; ++i) {
            const int base = i * symsPerCode;
            if (base < totalLen && syms[base] == keysym) {
                found = static_cast<quint8>(minKc + i);
                needShift = false;
                break;
            }
        }
        // Second pass: check column 1 (Shift modifier)
        if (found == 0 && symsPerCode >= 2) {
            for (int i = 0; i < count; ++i) {
                const int base = i * symsPerCode;
                if ((base + 1) < totalLen && syms[base + 1] == keysym) {
                    found = static_cast<quint8>(minKc + i);
                    needShift = true;
                    break;
                }
            }
        }
        // Third pass: any remaining column
        if (found == 0) {
            for (int i = 0; i < count; ++i) {
                const int base = i * symsPerCode;
                for (int col = 2; col < symsPerCode && (base + col) < totalLen; ++col) {
                    if (syms[base + col] == keysym) {
                        found = static_cast<quint8>(minKc + i);
                        needShift = (col % 2 == 1);
                        break;
                    }
                }
                if (found != 0) break;
            }
        }
    }
    std::free(rep);
    if (needShiftOut) *needShiftOut = needShift;
    return found;
}

quint8 XvfbDisplayDriver::keysymToKeycode(quint32 keysym) {
    return keysymToKeycodeWithShift(keysym, nullptr);
}

bool XvfbDisplayDriver::sendKeyDown(quint32 keysym) {
    if (!m_conn || xcb_connection_has_error(m_conn)) return false;
    const quint8 kc = keysymToKeycode(keysym);
    if (kc == 0) return false;

    xcb_void_cookie_t ck = xcb_test_fake_input_checked(
        m_conn, XCB_KEY_PRESS, kc, XCB_CURRENT_TIME, m_rootWin, 0, 0, 0);
    xcb_generic_error_t *err = xcb_request_check(m_conn, ck);
    if (err) {
        std::free(err);
        return false;
    }
    if (!m_pressedKeycodes.contains(kc)) {
        m_pressedKeycodes.append(kc);
    }
    return true;
}

bool XvfbDisplayDriver::sendKeyUp(quint32 keysym) {
    if (!m_conn || xcb_connection_has_error(m_conn)) return false;
    const quint8 kc = keysymToKeycode(keysym);
    if (kc == 0) return false;

    xcb_void_cookie_t ck = xcb_test_fake_input_checked(
        m_conn, XCB_KEY_RELEASE, kc, XCB_CURRENT_TIME, m_rootWin, 0, 0, 0);
    xcb_generic_error_t *err = xcb_request_check(m_conn, ck);
    m_pressedKeycodes.removeAll(kc);
    if (err) {
        std::free(err);
        return false;
    }
    return true;
}

bool XvfbDisplayDriver::sendKeySym(quint32 keysym) {
    if (!sendKeyDown(keysym)) return false;
    QThread::msleep(30);
    return sendKeyUp(keysym);
}

bool XvfbDisplayDriver::sendAsciiChar(QChar ch) {
    if (!m_conn || xcb_connection_has_error(m_conn)) return false;
    const ushort u = ch.unicode();
    if (u < 0x20 || u > 0x7e) return false;
    bool needShift = false;
    const quint8 kc = keysymToKeycodeWithShift(static_cast<quint32>(u), &needShift);
    if (kc == 0) return false;

    static constexpr quint32 kShiftL = 0xffe1u;
    if (needShift && !sendKeyDown(kShiftL)) {
        return false;
    }

    xcb_void_cookie_t downCk = xcb_test_fake_input_checked(
        m_conn, XCB_KEY_PRESS, kc, XCB_CURRENT_TIME, m_rootWin, 0, 0, 0);
    xcb_generic_error_t *downErr = xcb_request_check(m_conn, downCk);
    if (downErr) {
        std::free(downErr);
        if (needShift) (void)sendKeyUp(kShiftL);
        return false;
    }
    if (!m_pressedKeycodes.contains(kc)) {
        m_pressedKeycodes.append(kc);
    }
    QThread::msleep(15);

    xcb_void_cookie_t upCk = xcb_test_fake_input_checked(
        m_conn, XCB_KEY_RELEASE, kc, XCB_CURRENT_TIME, m_rootWin, 0, 0, 0);
    xcb_generic_error_t *upErr = xcb_request_check(m_conn, upCk);
    m_pressedKeycodes.removeAll(kc);
    const bool shiftUpOk = needShift ? sendKeyUp(kShiftL) : true;
    if (upErr) {
        std::free(upErr);
        return false;
    }
    return shiftUpOk;
}

bool XvfbDisplayDriver::sendUnicodeText(const QString &text,
                                        quint64 targetWindowId,
                                        const std::atomic<bool> *cancelFlag) {
    if (text.isEmpty()) return true;
    if (!m_conn || xcb_connection_has_error(m_conn)) return false;

    auto cancelled = [&]() -> bool {
        return cancelFlag != nullptr && cancelFlag->load();
    };
    if (cancelled()) return false;

    const xcb_setup_t *setup = xcb_get_setup(m_conn);
    if (!setup || setup->max_keycode < setup->min_keycode) return false;
    const int minKc = static_cast<int>(setup->min_keycode);
    const int maxKc = static_cast<int>(setup->max_keycode);
    const int totalKc = maxKc - minKc + 1;
    if (totalKc <= 0 || totalKc > 255) return false;

    // 1. Collect modifier keycodes so we NEVER overwrite Shift/Ctrl/Alt/Super/Lock
    QSet<int> modKeycodes;
    xcb_get_modifier_mapping_reply_t *modRep = xcb_get_modifier_mapping_reply(
        m_conn, xcb_get_modifier_mapping(m_conn), nullptr);
    if (modRep) {
        const xcb_keycode_t *modKcs = xcb_get_modifier_mapping_keycodes(modRep);
        const int modLen = xcb_get_modifier_mapping_keycodes_length(modRep);
        for (int i = 0; i < modLen; ++i) {
            if (modKcs[i] != 0) modKeycodes.insert(static_cast<int>(modKcs[i]));
        }
        std::free(modRep);
    }

    // 2. Inspect full keyboard mapping and find genuinely empty/unused keycodes
    xcb_get_keyboard_mapping_reply_t *mapRep = xcb_get_keyboard_mapping_reply(
        m_conn, xcb_get_keyboard_mapping(m_conn, static_cast<xcb_keycode_t>(minKc), static_cast<uint8_t>(totalKc)),
        nullptr);
    if (!mapRep) return false;

    const int symsPerCode = mapRep->keysyms_per_keycode;
    const xcb_keysym_t *syms = xcb_get_keyboard_mapping_keysyms(mapRep);
    const int totalSyms = xcb_get_keyboard_mapping_keysyms_length(mapRep);

    QList<quint8> allFreeKcs;
    if (symsPerCode > 0) {
        for (int i = 0; i < totalKc; ++i) {
            const int kc = minKc + i;
            if (modKeycodes.contains(kc)) continue;
            const int base = i * symsPerCode;
            bool empty = true;
            for (int col = 0; col < symsPerCode && (base + col) < totalSyms; ++col) {
                if (syms[base + col] != XCB_NO_SYMBOL) {
                    empty = false;
                    break;
                }
            }
            if (empty) {
                allFreeKcs.append(static_cast<quint8>(kc));
            }
        }
    }
    std::free(mapRep);

    if (allFreeKcs.isEmpty()) {
        return false;
    }

    // Prefer the longest contiguous run of free keycodes so an entire chunk maps in ONE
    // xcb_change_keyboard_mapping call (minimizing Wine x11drv MappingNotify reloads!).
    int bestStart = 0;
    int bestLen = 1;
    int curStart = 0;
    for (int i = 1; i <= allFreeKcs.size(); ++i) {
        const bool contig = (i < allFreeKcs.size()
                             && static_cast<int>(allFreeKcs[i]) == static_cast<int>(allFreeKcs[i - 1]) + 1);
        if (!contig) {
            const int runLen = i - curStart;
            if (runLen > bestLen) {
                bestLen = runLen;
                bestStart = curStart;
            }
            curStart = i;
        }
    }

    QList<quint8> batchKcs;
    const bool singleContiguousBlock = (bestLen >= 8 || bestLen == allFreeKcs.size());
    if (singleContiguousBlock) {
        const int take = std::min(bestLen, 48);
        for (int i = 0; i < take; ++i) {
            batchKcs.append(allFreeKcs[bestStart + i]);
        }
    } else {
        const int take = std::min(allFreeKcs.size(), 48);
        for (int i = 0; i < take; ++i) {
            batchKcs.append(allFreeKcs[i]);
        }
    }
    const int maxUniquePerChunk = batchKcs.size();

    auto applyMappingRuns = [&](const QList<QPair<quint8, xcb_keysym_t>> &pairs) -> bool {
        if (pairs.isEmpty()) return true;
        int idx = 0;
        while (idx < pairs.size()) {
            int end = idx + 1;
            while (end < pairs.size()
                   && static_cast<int>(pairs[end].first) == static_cast<int>(pairs[end - 1].first) + 1) {
                ++end;
            }
            const int runLen = end - idx;
            QVector<xcb_keysym_t> vec(runLen);
            for (int k = 0; k < runLen; ++k) {
                vec[k] = pairs[idx + k].second;
            }
            xcb_void_cookie_t ck = xcb_change_keyboard_mapping_checked(
                m_conn,
                static_cast<uint8_t>(runLen),
                pairs[idx].first,
                1,
                vec.constData());
            xcb_generic_error_t *err = xcb_request_check(m_conn, ck);
            if (err) {
                std::free(err);
                return false;
            }
            idx = end;
        }
        xcb_flush(m_conn);
        // Round-trip sync + single settle wait so Wine x11drv finishes reloading keyboard mapping once per chunk
        xcb_get_input_focus_reply_t *syncRep = xcb_get_input_focus_reply(
            m_conn, xcb_get_input_focus(m_conn), nullptr);
        if (syncRep) std::free(syncRep);
        QThread::msleep(35);
        return !xcb_connection_has_error(m_conn);
    };

    const QVector<uint> cps = text.toUcs4();
    int pos = 0;
    while (pos < cps.size()) {
        if (cancelled()) {
            releaseAllKeys();
            return false;
        }

        // Collect the largest segment starting at `pos` using <= maxUniquePerChunk unique non-ASCII codepoints
        QHash<uint, quint8> cpToKc;
        QList<QPair<quint8, xcb_keysym_t>> mapPairs;
        QList<QPair<quint8, xcb_keysym_t>> restorePairs;
        int segEnd = pos;
        while (segEnd < cps.size()) {
            const uint cp = cps[segEnd];
            const bool isDirect = (cp == '\n' || cp == '\r' || cp == '\t' || (cp >= 0x20u && cp <= 0x7eu));
            if (!isDirect && !cpToKc.contains(cp)) {
                if (cpToKc.size() >= maxUniquePerChunk) {
                    break;
                }
                const quint8 kc = batchKcs[cpToKc.size()];
                const xcb_keysym_t uniSym = static_cast<xcb_keysym_t>(0x01000000u | (cp & 0x00ffffffu));
                cpToKc.insert(cp, kc);
                mapPairs.append(qMakePair(kc, uniSym));
                restorePairs.append(qMakePair(kc, static_cast<xcb_keysym_t>(XCB_NO_SYMBOL)));
            }
            ++segEnd;
        }

        if (!mapPairs.isEmpty()) {
            if (!applyMappingRuns(mapPairs)) {
                (void)applyMappingRuns(restorePairs);
                return false;
            }
        }

        bool segOk = true;
        for (int i = pos; i < segEnd; ++i) {
            if (cancelled() || (targetWindowId != 0 && activeWindow() != targetWindowId)) {
                releaseAllKeys();
                segOk = false;
                break;
            }
            const uint cp = cps[i];
            if (cp == '\r') {
                continue;
            } else if (cp == '\n') {
                if (!sendKeySym(0xff0du)) { segOk = false; break; }
            } else if (cp == '\t') {
                if (!sendKeySym(0xff09u)) { segOk = false; break; }
            } else if (cp >= 0x20u && cp <= 0x7eu) {
                if (!sendAsciiChar(QChar(static_cast<ushort>(cp)))) { segOk = false; break; }
            } else {
                const quint8 kc = cpToKc.value(cp, 0);
                if (kc == 0) { segOk = false; break; }
                xcb_void_cookie_t downCk = xcb_test_fake_input_checked(
                    m_conn, XCB_KEY_PRESS, kc, XCB_CURRENT_TIME, m_rootWin, 0, 0, 0);
                xcb_generic_error_t *downErr = xcb_request_check(m_conn, downCk);
                if (downErr) {
                    std::free(downErr);
                    segOk = false;
                    break;
                }
                if (!m_pressedKeycodes.contains(kc)) m_pressedKeycodes.append(kc);
                QThread::msleep(10);

                xcb_void_cookie_t upCk = xcb_test_fake_input_checked(
                    m_conn, XCB_KEY_RELEASE, kc, XCB_CURRENT_TIME, m_rootWin, 0, 0, 0);
                xcb_generic_error_t *upErr = xcb_request_check(m_conn, upCk);
                m_pressedKeycodes.removeAll(kc);
                if (upErr) {
                    std::free(upErr);
                    segOk = false;
                    break;
                }
            }
            QThread::msleep(8);
        }

        if (!restorePairs.isEmpty()) {
            // Brief grace so the target app's XLookupString processes the last KeyPress before unmapping
            QThread::msleep(25);
            (void)applyMappingRuns(restorePairs);
        }

        if (!segOk) {
            return false;
        }
        pos = segEnd;
    }

    m_lastTextInputMode = QStringLiteral("xtest_keysym_batched");
    return true;
}

bool XvfbDisplayDriver::supportsClipboard() const {
    return !QStandardPaths::findExecutable(QStringLiteral("xclip")).isEmpty();
}

bool XvfbDisplayDriver::setClipboardText(const QString &text) {
    if (!isRunning() || m_display.isEmpty()) return false;
    const QString xclipBin = QStandardPaths::findExecutable(QStringLiteral("xclip"));
    if (xclipBin.isEmpty()) return false;

    if (m_clipboardOwner.state() != QProcess::NotRunning) {
        m_clipboardOwner.terminate();
        if (!m_clipboardOwner.waitForFinished(500)) {
            m_clipboardOwner.kill();
            m_clipboardOwner.waitForFinished(300);
        }
    }

    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("DISPLAY"), m_display);
    if (QFileInfo::exists(m_xauthPath)) {
        env.insert(QStringLiteral("XAUTHORITY"), m_xauthPath);
    }
    m_clipboardOwner.setProcessEnvironment(env);
    m_clipboardOwner.setStandardOutputFile(QProcess::nullDevice());
    m_clipboardOwner.setStandardErrorFile(QProcess::nullDevice());
    m_clipboardOwner.start(xclipBin, {
        QStringLiteral("-selection"), QStringLiteral("clipboard"),
        QStringLiteral("-i"), QStringLiteral("-quiet")
    });
    if (!m_clipboardOwner.waitForStarted(2000)) {
        return false;
    }
    const QByteArray utf8 = text.toUtf8();
    if (m_clipboardOwner.write(utf8) != utf8.size() || !m_clipboardOwner.waitForBytesWritten(2000)) {
        m_clipboardOwner.kill();
        m_clipboardOwner.waitForFinished(300);
        return false;
    }
    m_clipboardOwner.closeWriteChannel();
    // Wait for xclip to claim CLIPBOARD and for Wine/XFixes clipboard thread to import TARGETS
    QThread::msleep(180);
    return m_clipboardOwner.state() == QProcess::Running;
}

QString XvfbDisplayDriver::getClipboardText() {
    if (!isRunning() || m_display.isEmpty()) return {};
    const QString xclipBin = QStandardPaths::findExecutable(QStringLiteral("xclip"));
    if (xclipBin.isEmpty()) return {};

    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("DISPLAY"), m_display);
    if (QFileInfo::exists(m_xauthPath)) {
        env.insert(QStringLiteral("XAUTHORITY"), m_xauthPath);
    }

    auto readTarget = [&](const QStringList &args) -> QString {
        QProcess p;
        p.setProcessEnvironment(env);
        p.start(xclipBin, args);
        if (!p.waitForStarted(2000) || !p.waitForFinished(3000) || p.exitCode() != 0) {
            return {};
        }
        return QString::fromUtf8(p.readAllStandardOutput());
    };

    QString out = readTarget({
        QStringLiteral("-selection"), QStringLiteral("clipboard"),
        QStringLiteral("-o"), QStringLiteral("-target"), QStringLiteral("UTF8_STRING")
    });
    if (out.isEmpty()) {
        out = readTarget({QStringLiteral("-selection"), QStringLiteral("clipboard"), QStringLiteral("-o")});
    }
    return out;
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

bool XvfbDisplayDriver::movePointer(int x, int y) {
    if (!m_conn) return false;
    xcb_test_fake_input(m_conn, XCB_MOTION_NOTIFY, 0, XCB_CURRENT_TIME, m_rootWin,
                        static_cast<int16_t>(x), static_cast<int16_t>(y), 0);
    xcb_flush(m_conn);
    return true;
}

void XvfbDisplayDriver::releaseAllKeys() {
    if (!m_conn) {
        m_pressedKeycodes.clear();
        return;
    }
    for (int i = m_pressedKeycodes.size() - 1; i >= 0; --i) {
        xcb_test_fake_input(m_conn, XCB_KEY_RELEASE, m_pressedKeycodes[i], XCB_CURRENT_TIME, m_rootWin, 0, 0, 0);
    }
    xcb_flush(m_conn);
    m_pressedKeycodes.clear();
}

} // namespace wv

#else // WINEVERITY_HAS_XCB == 0

namespace wv {

XvfbDisplayDriver::XvfbDisplayDriver(QString workDir)
    : m_workDir(std::move(workDir)) {}

XvfbDisplayDriver::~XvfbDisplayDriver() {
    stop();
}

QStringList XvfbDisplayDriver::capabilities() const { return {}; }

bool XvfbDisplayDriver::start(int, int, QString *errorOut) {
    if (errorOut) {
        *errorOut = QStringLiteral("XCB display backend disabled at build time (WINEVERITY_ENABLE_XCB=OFF)");
    }
    return false;
}

void XvfbDisplayDriver::stop() {}
bool XvfbDisplayDriver::isRunning() const { return false; }
QList<WindowInfo> XvfbDisplayDriver::listWindows() { return {}; }
QImage XvfbDisplayDriver::captureWindow(quint64) { return {}; }
QImage XvfbDisplayDriver::captureScreen() { return {}; }
QImage XvfbDisplayDriver::captureRegion(const QRect &) { return {}; }
bool XvfbDisplayDriver::pingWindow(quint64, int, int *elapsedMsOut) {
    if (elapsedMsOut) *elapsedMsOut = -1;
    return false;
}
bool XvfbDisplayDriver::closeWindow(quint64) { return false; }
bool XvfbDisplayDriver::activateWindow(quint64) { return false; }
quint64 XvfbDisplayDriver::activeWindow() { return 0; }
bool XvfbDisplayDriver::resizeWindow(quint64, int, int) { return false; }
bool XvfbDisplayDriver::sendKeySym(quint32) { return false; }
bool XvfbDisplayDriver::sendKeyDown(quint32) { return false; }
bool XvfbDisplayDriver::sendKeyUp(quint32) { return false; }
bool XvfbDisplayDriver::sendAsciiChar(QChar) { return false; }
bool XvfbDisplayDriver::sendUnicodeText(const QString &, quint64, const std::atomic<bool> *) { return false; }
bool XvfbDisplayDriver::supportsClipboard() const { return false; }
bool XvfbDisplayDriver::setClipboardText(const QString &) { return false; }
QString XvfbDisplayDriver::getClipboardText() { return {}; }
bool XvfbDisplayDriver::sendClick(int, int, int) { return false; }
bool XvfbDisplayDriver::movePointer(int, int) { return false; }
void XvfbDisplayDriver::releaseAllKeys() { m_pressedKeycodes.clear(); }
QList<PopupWindowInfo> XvfbDisplayDriver::listOverrideRedirectPopups() { return {}; }
bool XvfbDisplayDriver::prepareXauthAndPipe(int[2], QString *errorOut) {
    if (errorOut) *errorOut = QStringLiteral("XCB disabled");
    return false;
}
bool XvfbDisplayDriver::finishServerStartup(int, QString *errorOut) {
    if (errorOut) *errorOut = QStringLiteral("XCB disabled");
    return false;
}
bool XvfbDisplayDriver::createXauthCookie(const QString &, QString *) { return false; }
bool XvfbDisplayDriver::connectXcb(QString *) { return false; }
QString XvfbDisplayDriver::queryWindowTitle(quint32) { return {}; }
QString XvfbDisplayDriver::queryWindowClass(quint32) { return {}; }
void XvfbDisplayDriver::queryWindowProtocols(quint32, bool *p, bool *d) {
    if (p) *p = false;
    if (d) *d = false;
}
quint32 XvfbDisplayDriver::internAtom(const char *) { return 0; }
quint8 XvfbDisplayDriver::keysymToKeycode(quint32) { return 0; }
quint8 XvfbDisplayDriver::keysymToKeycodeWithShift(quint32, bool *needShiftOut) {
    if (needShiftOut) *needShiftOut = false;
    return 0;
}

} // namespace wv

#endif
