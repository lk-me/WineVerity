#pragma once

#include <QFont>
#include <QObject>
#include <QString>
#include <QWidget>

namespace wv {

enum class AppleAppearance {
    Light,
    Dark
};

// Manages Apple macOS Sonoma/Sequoia-inspired visual styling (frosted cards,
// translucent vibrancy sidebar, pill controls, thin overlay scrollbars, Light/Dark modes).
class AppleTheme : public QObject {
    Q_OBJECT

public:
    static AppleTheme &instance();

    AppleAppearance appearance() const { return m_appearance; }
    bool isDark() const { return m_appearance == AppleAppearance::Dark; }
    void setAppearance(AppleAppearance mode);
    void toggleAppearance();

    static QString buildStyleSheet(AppleAppearance mode);
    static QFont preferredFont(int pointSize = 10, QFont::Weight weight = QFont::Normal);
    static QFont preferredMonoFont(int pointSize = 10);
    static void applyCardElevation(QWidget *card, AppleAppearance mode, int blurRadius = 22, int yOffset = 5);

signals:
    void appearanceChanged(wv::AppleAppearance mode);

private:
    AppleTheme();
    AppleAppearance m_appearance = AppleAppearance::Light;
};

} // namespace wv

Q_DECLARE_METATYPE(wv::AppleAppearance)
