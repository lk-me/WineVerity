#include "theme/apple_theme.h"

#include <QColor>
#include <QFontDatabase>
#include <QGraphicsDropShadowEffect>

static void ensureWineVerityIconResourcesInitialized() {
    static bool s_inited = false;
    if (!s_inited) {
        Q_INIT_RESOURCE(icons);
        s_inited = true;
    }
}

namespace wv {

AppleTheme &AppleTheme::instance() {
    static AppleTheme s_inst;
    return s_inst;
}

AppleTheme::AppleTheme() {
    qRegisterMetaType<wv::AppleAppearance>("wv::AppleAppearance");
}

void AppleTheme::setAppearance(AppleAppearance mode) {
    if (m_appearance == mode) {
        return;
    }
    m_appearance = mode;
    emit appearanceChanged(m_appearance);
}

void AppleTheme::toggleAppearance() {
    setAppearance(m_appearance == AppleAppearance::Light ? AppleAppearance::Dark : AppleAppearance::Light);
}

QFont AppleTheme::preferredFont(int pointSize, QFont::Weight weight) {
    static QString s_cachedFamily;
    if (s_cachedFamily.isEmpty()) {
        const QStringList families = QFontDatabase().families();
        const QStringList preferred = {
            QStringLiteral("SF Pro Text"),
            QStringLiteral("SF Pro Display"),
            QStringLiteral("PingFang SC"),
            QStringLiteral("Noto Sans CJK SC"),
            QStringLiteral("Inter"),
            QStringLiteral("Noto Sans"),
            QStringLiteral("DejaVu Sans"),
        };
        for (const QString &cand : preferred) {
            if (families.contains(cand, Qt::CaseInsensitive)) {
                s_cachedFamily = cand;
                break;
            }
        }
        if (s_cachedFamily.isEmpty()) {
            s_cachedFamily = QStringLiteral("Sans Serif");
        }
    }
    QFont f(s_cachedFamily, pointSize);
    f.setWeight(weight);
    f.setStyleStrategy(QFont::PreferAntialias);
    return f;
}

QFont AppleTheme::preferredMonoFont(int pointSize) {
    QFont f = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    f.setPointSize(pointSize);
    f.setStyleStrategy(QFont::PreferAntialias);
    return f;
}

void AppleTheme::applyCardElevation(QWidget *card, AppleAppearance mode, int blurRadius, int yOffset) {
    if (!card) return;
    auto *effect = qobject_cast<QGraphicsDropShadowEffect *>(card->graphicsEffect());
    if (!effect) {
        effect = new QGraphicsDropShadowEffect(card);
        card->setGraphicsEffect(effect);
    }
    effect->setBlurRadius(blurRadius);
    effect->setOffset(0, yOffset);
    effect->setColor(mode == AppleAppearance::Dark
                         ? QColor(0, 0, 0, 95)
                         : QColor(15, 23, 42, 24));
}

QString AppleTheme::buildStyleSheet(AppleAppearance mode) {
    ensureWineVerityIconResourcesInitialized();
    const bool dark = (mode == AppleAppearance::Dark);

    const QString bgCanvas       = dark ? QStringLiteral("#1C1C1E") : QStringLiteral("#F5F5F7");
    const QString bgSidebar      = dark ? QStringLiteral("#232326") : QStringLiteral("#ECECF0");
    const QString bgCard         = dark ? QStringLiteral("#2C2C2E") : QStringLiteral("#FFFFFF");
    const QString bgInput        = dark ? QStringLiteral("#1E1E21") : QStringLiteral("#F9F9FB");
    const QString bgInputHover   = dark ? QStringLiteral("#26262A") : QStringLiteral("#FFFFFF");
    const QString bgSecondaryBtn = dark ? QStringLiteral("#3A3A3C") : QStringLiteral("#E9E9EE");
    const QString bgSecBtnHover  = dark ? QStringLiteral("#48484A") : QStringLiteral("#DDDDE3");
    const QString bgSecBtnPress  = dark ? QStringLiteral("#545458") : QStringLiteral("#D1D1D8");
    const QString bgAltRow       = dark ? QStringLiteral("#262629") : QStringLiteral("#FAFAFC");
    const QString bgHeaderCell   = dark ? QStringLiteral("#252528") : QStringLiteral("#F5F5F8");
    const QString borderHairline = dark ? QStringLiteral("#3D3D41") : QStringLiteral("#DFDFE5");
    const QString borderInput    = dark ? QStringLiteral("#46464A") : QStringLiteral("#D2D2DA");
    const QString textPrimary    = dark ? QStringLiteral("#F5F5F7") : QStringLiteral("#1D1D1F");
    const QString textSecondary  = dark ? QStringLiteral("#AEAEB2") : QStringLiteral("#6E6E73");
    const QString accent         = dark ? QStringLiteral("#0A84FF") : QStringLiteral("#007AFF");
    const QString accentHover    = dark ? QStringLiteral("#409CFF") : QStringLiteral("#0071E3");
    const QString accentPressed  = dark ? QStringLiteral("#0066D6") : QStringLiteral("#005EC4");
    const QString accentSoftBg   = dark ? QStringLiteral("rgba(10, 132, 255, 0.24)") : QStringLiteral("rgba(0, 122, 255, 0.12)");
    const QString accentSoftTxt  = dark ? QStringLiteral("#70B5FF") : QStringLiteral("#0055B3");
    const QString danger         = dark ? QStringLiteral("#FF453A") : QStringLiteral("#FF3B30");
    const QString dangerHover    = dark ? QStringLiteral("#FF6961") : QStringLiteral("#E03127");
    const QString summaryBg      = dark ? QStringLiteral("rgba(10, 132, 255, 0.16)") : QStringLiteral("#EDF5FF");
    const QString summaryBorder  = dark ? QStringLiteral("rgba(10, 132, 255, 0.42)") : QStringLiteral("#C5DFFF");
    const QString summaryText    = dark ? QStringLiteral("#B9DCFF") : QStringLiteral("#0A4D9B");
    const QString scrollThumb    = dark ? QStringLiteral("rgba(255, 255, 255, 0.24)") : QStringLiteral("rgba(0, 0, 0, 0.20)");
    const QString scrollHover    = dark ? QStringLiteral("rgba(255, 255, 255, 0.40)") : QStringLiteral("rgba(0, 0, 0, 0.34)");
    const QString disabledBg     = dark ? QStringLiteral("#333336") : QStringLiteral("#E5E5EA");
    const QString disabledTxt    = dark ? QStringLiteral("#98989D") : QStringLiteral("#8E8E93");
    const QString chevronUrl     = dark ? QStringLiteral(":/icons/chevron-down-dark.png")
                                        : QStringLiteral(":/icons/chevron-down-light.png");
    const QString chevronUpUrl   = dark ? QStringLiteral(":/icons/chevron-up-dark.png")
                                        : QStringLiteral(":/icons/chevron-up-light.png");

    return QStringLiteral(R"(
        QMainWindow, QDialog {
            background-color: %1;
            color: %12;
        }
        QWidget#AppleCentral {
            background-color: %1;
            color: %12;
        }
        QWidget#AppleSidebar {
            background-color: %2;
            border-right: 1px solid %10;
        }
        QFrame#AppleCard {
            background-color: %3;
            border: 1px solid %10;
            border-radius: 14px;
        }
        QLabel {
            color: %12;
            background: transparent;
        }
        QLabel#AppleSectionTitle {
            font-size: 13px;
            font-weight: 600;
            color: %12;
        }
        QLabel#AppleMutedLabel {
            color: %13;
            font-size: 11px;
        }
        QLabel#AppleVersionPill {
            background-color: %17;
            color: %18;
            border-radius: 9px;
            padding: 2px 9px;
            font-size: 11px;
            font-weight: 600;
        }
        QLabel#AppleSummaryBanner {
            background-color: %21;
            border: 1px solid %22;
            border-radius: 12px;
            padding: 9px 14px;
            font-weight: 600;
            color: %23;
        }
        QFrame#ApplePhase2Banner {
            background-color: %21;
            border: 2px solid %14;
            border-radius: 12px;
        }
        QLabel#ApplePhase2Title {
            color: %23;
            font-size: 13px;
            font-weight: 700;
        }
        QLabel#ApplePhase2Sub {
            color: %12;
            font-size: 11px;
        }
        QLabel#AppleConstraintHint {
            color: #FF9F0A;
            font-weight: 600;
            padding: 0 4px;
        }
        QLabel#AppleStatusPill {
            background-color: %3;
            border: 1px solid %10;
            border-radius: 10px;
            padding: 8px 10px;
            font-size: 11px;
            color: %13;
        }
        QWidget#AppleProgressStrip {
            background-color: %4;
            border: 1px solid %10;
            border-radius: 10px;
        }
        QLabel#AppleProgressLabel {
            color: %12;
            font-size: 12px;
            font-weight: 500;
        }
        QProgressBar#AppleProgressBar {
            background-color: %10;
            border: none;
            border-radius: 5px;
            min-height: 10px;
            max-height: 10px;
            text-align: center;
        }
        QProgressBar#AppleProgressBar::chunk {
            background-color: %14;
            border-radius: 5px;
        }

        /* Apple Inputs */
        QLineEdit, QComboBox, QSpinBox {
            background-color: %4;
            color: %12;
            border: 1px solid %11;
            border-radius: 8px;
            padding: 5px 10px;
            min-height: 22px;
            selection-background-color: %14;
            selection-color: #FFFFFF;
        }
        QLineEdit:hover, QComboBox:hover, QSpinBox:hover {
            background-color: %5;
            border-color: %14;
        }
        QLineEdit:focus, QComboBox:focus, QSpinBox:focus {
            background-color: %5;
            border: 2px solid %14;
        }
        QLineEdit:disabled, QComboBox:disabled, QSpinBox:disabled {
            background-color: %26;
            color: %27;
            border: 1px solid %10;
        }
        QSpinBox {
            padding-right: 22px;
        }
        QSpinBox::up-button, QSpinBox::down-button {
            subcontrol-origin: border;
            width: 20px;
            border-left: 1px solid %10;
            background: transparent;
        }
        QSpinBox::up-button {
            subcontrol-position: top right;
            border-top-right-radius: 7px;
            border-bottom: 1px solid %10;
        }
        QSpinBox::down-button {
            subcontrol-position: bottom right;
            border-bottom-right-radius: 7px;
        }
        QSpinBox::up-button:hover, QSpinBox::down-button:hover {
            background-color: %7;
        }
        QSpinBox::up-arrow {
            image: url(%30);
            width: 10px;
            height: 10px;
        }
        QSpinBox::down-arrow {
            image: url(%29);
            width: 10px;
            height: 10px;
        }
        QComboBox::drop-down {
            subcontrol-origin: padding;
            subcontrol-position: top right;
            width: 24px;
            border: none;
            background: transparent;
        }
        QComboBox::down-arrow {
            image: url(%29);
            width: 12px;
            height: 12px;
            margin-right: 6px;
        }
        QComboBox QAbstractItemView {
            background-color: %3;
            color: %12;
            border: 1px solid %10;
            border-radius: 10px;
            padding: 4px;
            selection-background-color: %14;
            selection-color: #FFFFFF;
            outline: 0;
        }

        /* Apple Pill Buttons */
        QPushButton {
            background-color: %6;
            color: %12;
            border: 1px solid %10;
            border-radius: 9px;
            padding: 5px 12px;
            font-weight: 500;
            min-height: 20px;
        }
        QPushButton::menu-indicator {
            image: url(%29);
            subcontrol-origin: padding;
            subcontrol-position: right center;
            width: 10px;
            height: 10px;
            right: 6px;
        }
        QPushButton:hover {
            background-color: %7;
        }
        QPushButton:pressed {
            background-color: %8;
        }
        QPushButton:disabled {
            background-color: %26;
            color: %27;
            border-color: transparent;
        }

        QPushButton#ApplePrimaryButton {
            background-color: %14;
            color: #FFFFFF;
            border: none;
            border-radius: 10px;
            padding: 7px 18px;
            font-weight: 600;
        }
        QPushButton#ApplePrimaryButton:hover {
            background-color: %15;
        }
        QPushButton#ApplePrimaryButton:pressed {
            background-color: %16;
        }
        QPushButton#ApplePrimaryButton:disabled {
            background-color: %26;
            color: %27;
            border: 1px solid %11;
        }

        QPushButton#AppleDangerButton {
            background-color: %19;
            color: #FFFFFF;
            border: none;
            border-radius: 10px;
            padding: 7px 16px;
            font-weight: 600;
        }
        QPushButton#AppleDangerButton:hover {
            background-color: %20;
        }
        QPushButton#AppleDangerButton:disabled {
            background-color: %26;
            color: %27;
        }

        QPushButton#AppleToolbarPill {
            background-color: %3;
            color: %12;
            border: 1px solid %10;
            border-radius: 15px;
            padding: 5px 13px;
            font-weight: 500;
        }
        QPushButton#AppleToolbarPill:hover {
            border-color: %14;
            color: %14;
        }

        /* macOS Sidebar Navigation Pills */
        QPushButton[appleNav="true"] {
            background-color: transparent;
            color: %12;
            border: none;
            border-radius: 10px;
            padding: 9px 12px;
            text-align: left;
            font-weight: 500;
            font-size: 13px;
        }
        QPushButton[appleNav="true"]:hover {
            background-color: %17;
        }
        QPushButton[appleNav="true"][active="true"] {
            background-color: %14;
            color: #FFFFFF;
            font-weight: 600;
        }

        /* Checkboxes (U4: integer pixel borders + crisp embedded checkmark icon) */
        QCheckBox {
            spacing: 7px;
            color: %12;
        }
        QCheckBox:disabled {
            color: %27;
        }
        QCheckBox::indicator {
            width: 16px;
            height: 16px;
            border-radius: 4px;
            border: 1px solid %11;
            background-color: %4;
        }
        QCheckBox::indicator:disabled {
            background-color: %26;
            border: 1px solid %10;
        }
        QCheckBox::indicator:hover {
            border-color: %14;
        }
        QCheckBox::indicator:checked {
            background-color: %14;
            border: 1px solid %14;
            image: url(:/icons/check-white.png);
        }
        QCheckBox::indicator:checked:disabled {
            background-color: %27;
            border: 1px solid %27;
            image: url(:/icons/check-white.png);
        }

        /* Tree, Tables & Report Views */
        QTreeView, QTableWidget, QPlainTextEdit, QTextBrowser {
            background-color: %3;
            alternate-background-color: %9;
            color: %12;
            border: 1px solid %10;
            border-radius: 12px;
            gridline-color: %10;
            outline: 0;
        }
        QMenu {
            background-color: %3;
            color: %12;
            border: 1px solid %10;
            border-radius: 10px;
            padding: 5px;
        }
        QMenu::item {
            padding: 6px 16px;
            border-radius: 7px;
        }
        QMenu::item:selected {
            background-color: %14;
            color: #FFFFFF;
        }
        QMenu::separator {
            height: 1px;
            background-color: %10;
            margin: 4px 8px;
        }
        QTreeView::item, QTableWidget::item {
            padding: 5px 6px;
        }
        QTreeView::item:selected, QTableWidget::item:selected {
            background-color: %17;
            color: %18;
        }
        QHeaderView::section {
            background-color: %28;
            color: %13;
            border: none;
            border-bottom: 1px solid %10;
            padding: 7px 10px;
            font-weight: 600;
            font-size: 11px;
        }

        /* Segmented Tab Bar */
        QTabWidget::pane {
            border: none;
            background: transparent;
        }
        QTabBar::tab {
            background: %6;
            color: %13;
            border-radius: 9px;
            padding: 7px 15px;
            margin-right: 6px;
            font-weight: 500;
        }
        QTabBar::tab:selected {
            background: %14;
            color: #FFFFFF;
            font-weight: 600;
        }
        QTabBar::tab:hover:!selected {
            background: %7;
            color: %12;
        }

        QSplitter::handle {
            background-color: %10;
            height: 1px;
            width: 1px;
        }

        QStatusBar {
            background-color: %2;
            color: %13;
            border-top: 1px solid %10;
            padding: 2px 10px;
            font-size: 11px;
        }

        /* macOS Thin Overlay Scrollbars */
        QScrollBar:vertical {
            background: transparent;
            width: 8px;
            margin: 3px 1px 3px 1px;
        }
        QScrollBar::handle:vertical {
            background: %24;
            border-radius: 4px;
            min-height: 28px;
        }
        QScrollBar::handle:vertical:hover {
            background: %25;
        }
        QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical,
        QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical {
            background: transparent;
            height: 0px;
        }
        QScrollBar:horizontal {
            background: transparent;
            height: 8px;
            margin: 1px 3px 1px 3px;
        }
        QScrollBar::handle:horizontal {
            background: %24;
            border-radius: 4px;
            min-width: 28px;
        }
        QScrollBar::handle:horizontal:hover {
            background: %25;
        }
        QScrollBar::add-line:horizontal, QScrollBar::sub-line:horizontal,
        QScrollBar::add-page:horizontal, QScrollBar::sub-page:horizontal {
            background: transparent;
            width: 0px;
        }
    )")
        .arg(bgCanvas, bgSidebar, bgCard, bgInput, bgInputHover,
             bgSecondaryBtn, bgSecBtnHover, bgSecBtnPress, bgAltRow)
        .arg(borderHairline, borderInput, textPrimary, textSecondary,
             accent, accentHover, accentPressed, accentSoftBg, accentSoftTxt)
        .arg(danger, dangerHover, summaryBg, summaryBorder, summaryText,
             scrollThumb, scrollHover, disabledBg, disabledTxt)
        .arg(bgHeaderCell, chevronUrl, chevronUpUrl);
}

} // namespace wv
