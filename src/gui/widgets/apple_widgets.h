#pragma once

#include "theme/apple_theme.h"

#include <QFrame>
#include <QPushButton>
#include <QStackedWidget>
#include <QTimer>
#include <QWidget>

namespace wv {

// Elevated rounded Apple-style glass card with top specular rim and soft drop shadow.
class AppleCard : public QFrame {
    Q_OBJECT

public:
    explicit AppleCard(QWidget *parent = nullptr);

protected:
    void paintEvent(QPaintEvent *event) override;

private slots:
    void onAppearanceChanged(wv::AppleAppearance mode);
};

// Translucent frosted macOS-style top chrome header with traffic-light status dots,
// rendered Apple squircle emblem, and smooth live pulse indicator when tests run.
class AppleGlassHeader : public QWidget {
    Q_OBJECT

public:
    explicit AppleGlassHeader(QWidget *parent = nullptr);

    void setRunningPulse(bool running);

protected:
    void paintEvent(QPaintEvent *event) override;

private:
    bool m_running = false;
    qreal m_pulsePhase = 0.0;
    QTimer m_pulseTimer;
};

// Smooth macOS-style cross-fade QStackedWidget using short OutCubic opacity animation.
class AppleAnimatedStack : public QStackedWidget {
    Q_OBJECT

public:
    explicit AppleAnimatedStack(QWidget *parent = nullptr);

    void switchToIndex(int index, bool animate = true);
};

// Sidebar navigation pill button with active highlight property.
class AppleNavButton : public QPushButton {
    Q_OBJECT

public:
    explicit AppleNavButton(QWidget *parent = nullptr);
    void setActive(bool active);
};

} // namespace wv
