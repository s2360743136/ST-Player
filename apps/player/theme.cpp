#include "theme.h"

#include <QApplication>
#include <QPalette>
#include <QStyleFactory>
#include <QStyleHints>

#include <initializer_list>
#include <utility>

namespace mp::ui::theme {

namespace {

QString css(const QColor& color) { return color.name(QColor::HexArgb); }

QString rgba(const QColor& color, int alpha) {
    return QStringLiteral("rgba(%1, %2, %3, %4)").arg(color.red()).arg(color.green()).arg(color.blue()).arg(alpha);
}

// 全局样式表：只管调色板管不到的部分（圆角、悬停效果、滚动条、控制栏），其余交给 Fusion。
// 颜色写成 {名字}，最后统一换成主题色（比 %1…%9 好认，加颜色也不用数第几个参数）
QString style_sheet() {
    QString sheet = QStringLiteral(R"(
QToolTip {
    background: {raised}; color: {text}; border: 1px solid {border}; padding: 5px 9px; border-radius: 6px;
}
QPushButton {
    background: {raised}; color: {text}; border: 1px solid {border}; border-radius: 8px; padding: 7px 16px;
}
QPushButton:hover { background: #2e2b27; border-color: #4a4540; }
QPushButton:pressed { background: {surface}; }
QPushButton:checked { background: {accent24}; border-color: {accent}; color: {accent_hover}; }
QPushButton:disabled { color: {disabled}; border-color: #2a2825; background: {surface}; }
QPushButton[primary="true"] { background: {gradient}; border: none; color: {on_accent}; font-weight: 600; }
QPushButton[primary="true"]:hover { background: {gradient_hover}; }
QPushButton[primary="true"]:disabled { background: {border}; color: {disabled}; }
QPushButton[flat="true"] {
    background: transparent; border: none; border-radius: 8px; padding: 6px 10px; text-align: left; color: {text};
}
QPushButton[flat="true"]:hover { background: rgba(255, 255, 255, 16); }
QLineEdit, QComboBox, QSpinBox, QDoubleSpinBox, QTimeEdit {
    background: {surface}; color: {text}; border: 1px solid {border}; border-radius: 8px;
    padding: 4px 10px; min-height: 22px;
    selection-background-color: {accent}; selection-color: {on_accent};
}
QLineEdit:hover, QComboBox:hover, QSpinBox:hover, QDoubleSpinBox:hover, QTimeEdit:hover { border-color: #4a4540; }
QLineEdit:focus, QComboBox:focus, QSpinBox:focus, QDoubleSpinBox:focus, QTimeEdit:focus { border-color: {accent}; }
QSpinBox::up-button, QSpinBox::down-button, QDoubleSpinBox::up-button, QDoubleSpinBox::down-button {
    width: 18px; border: none; background: transparent;
}
QCheckBox { spacing: 7px; color: {text}; }
QCheckBox::indicator {
    width: 15px; height: 15px; border-radius: 4px;
    border: 1px solid #5c5650; background: {surface};
}
QCheckBox::indicator:hover { border-color: {accent}; }
QCheckBox::indicator:checked { background: {accent}; border-color: {accent}; }
QCheckBox::indicator:disabled { border-color: #2f2c29; background: #181715; }
QComboBox::drop-down { border: none; width: 26px; }
QComboBox QAbstractItemView {
    background: {raised}; color: {text}; border: 1px solid {border}; outline: none; padding: 4px;
    selection-background-color: {accent30}; selection-color: {text};
}
QLineEdit#searchBox { border-radius: 17px; padding: 7px 14px; background: {raised}; border-color: transparent; }
QLineEdit#searchBox:hover { border-color: #4a4540; }
QLineEdit#searchBox:focus { border-color: {accent}; background: {surface}; }
QComboBox#sourceCombo { border-radius: 17px; padding: 7px 14px; background: {raised}; border-color: transparent; }
QComboBox#sourceCombo:hover { border-color: #4a4540; }
QPushButton[pill="true"] { border-radius: 17px; padding: 0 16px; min-height: 34px; max-height: 34px; }
QPushButton[pill="true"]::menu-indicator { image: none; width: 0px; }
QLabel[secondary="true"] { color: {secondary}; }
QLabel[error="true"] { color: {danger}; }
QLabel[heading="true"] { font-size: 22px; font-weight: 700; color: {text}; }
QLabel[section="true"] { font-size: 16px; font-weight: 700; color: {text}; }

QScrollBar:vertical { background: transparent; width: 10px; margin: 2px 1px; }
QScrollBar::handle:vertical { background: rgba(255, 255, 255, 38); border-radius: 3px; min-height: 36px; margin: 0 2px; }
QScrollBar::handle:vertical:hover, QScrollBar::handle:vertical:pressed { background: rgba(255, 255, 255, 90); }
QScrollBar:horizontal { background: transparent; height: 10px; margin: 1px 2px; }
QScrollBar::handle:horizontal { background: rgba(255, 255, 255, 38); border-radius: 3px; min-width: 36px; margin: 2px 0; }
QScrollBar::handle:horizontal:hover, QScrollBar::handle:horizontal:pressed { background: rgba(255, 255, 255, 90); }
QScrollBar::add-line, QScrollBar::sub-line { width: 0; height: 0; border: none; background: none; }
QScrollBar::add-page, QScrollBar::sub-page { background: none; }
QAbstractScrollArea::corner { background: transparent; }

QMenuBar { background: {window}; color: {secondary}; padding: 2px 6px; }
QMenuBar::item { background: transparent; padding: 5px 10px; border-radius: 6px; }
QMenuBar::item:selected, QMenuBar::item:pressed { background: rgba(255, 255, 255, 16); color: {text}; }
QMenu { background: {raised}; color: {text}; border: 1px solid {border}; padding: 6px; }
QMenu::item { padding: 6px 28px 6px 12px; border-radius: 6px; }
QMenu::item:selected { background: {accent24}; color: {text}; }
QMenu::item:disabled { color: {disabled}; }
QMenu::separator { height: 1px; background: {border}; margin: 5px 8px; }

#controlBar { background: {surface}; border-top: 1px solid #262320; }
#controlBar[overlay="true"] { background: rgba(14, 13, 12, 215); border-top: none; }
#controlBar QToolButton {
    border: none; border-radius: 8px; padding: 5px; background: transparent;
}
#controlBar QToolButton:hover { background: rgba(255, 255, 255, 24); }
#controlBar QToolButton:pressed { background: rgba(255, 255, 255, 38); }
#controlBar QToolButton:checked { background: {accent30}; }
#controlBar QToolButton#playButton { background: {gradient}; border-radius: 19px; }
#controlBar QToolButton#playButton:hover { background: {gradient_hover}; }
#controlBar QToolButton#playButton:disabled { background: rgba(255, 255, 255, 60); }
#timeLabel { color: {text}; }
#volumeLabel { color: {secondary}; }

#videoArea[mini="true"] { border: 1px solid rgba(255, 255, 255, 36); }
#videoArea[mini="true"][miniHover="true"] { border: 1px solid rgba(255, 255, 255, 52); }
#miniTopBar {
    background: qlineargradient(x1:0, y1:0, x2:0, y2:1,
        stop:0 rgba(10, 9, 8, 200),
        stop:0.7 rgba(10, 9, 8, 120),
        stop:1 rgba(10, 9, 8, 0));
}
#miniBottomBar {
    background: qlineargradient(x1:0, y1:0, x2:0, y2:1,
        stop:0 rgba(10, 9, 8, 0),
        stop:0.35 rgba(10, 9, 8, 135),
        stop:1 rgba(10, 9, 8, 210));
}
#miniTopBar QLabel { color: rgba(255, 255, 255, 235); font-size: 11px; }
#miniBottomBar QLabel { color: rgba(255, 255, 255, 210); font-size: 11px; }
#miniTopBar QToolButton, #miniBottomBar QToolButton {
    border: none; border-radius: 5px; padding: 2px; background: transparent;
}
#miniTopBar QToolButton:hover, #miniBottomBar QToolButton:hover { background: rgba(255, 255, 255, 36); }
#miniTopBar QToolButton:pressed, #miniBottomBar QToolButton:pressed { background: rgba(255, 255, 255, 56); }

#recordingBar { background: #2b1517; border-bottom: 1px solid #4c1d22; }
#recordingBar QLabel[secondary="true"] { color: #fca5a5; }
QPushButton#stopRecordButton { background: #dc2626; border-color: #dc2626; color: white; padding: 5px 14px; }
QPushButton#stopRecordButton:hover { background: #ef4444; border-color: #ef4444; }

#snipToolbar { background: {raised}; border: 1px solid {border}; border-radius: 10px; }
#snipToolbar QToolButton { border: none; border-radius: 6px; background: transparent; }
#snipToolbar QToolButton:hover { background: rgba(255, 255, 255, 26); }
#snipToolbar QToolButton:pressed { background: rgba(255, 255, 255, 40); }
#snipToolbar QToolButton:checked { background: {accent45}; }
#snipToolbar QToolButton[swatch="true"]:checked { background: rgba(255, 255, 255, 36); border: 1px solid {text}; }
#snipToolbar QToolButton#snipDone { background: {accent}; }
#snipToolbar QToolButton#snipDone:hover { background: {accent_hover}; }
#snipSeparator { background: {border}; }
QLabel#toast {
    background: rgba(28, 26, 24, 235); color: white; border: 1px solid {border}; border-radius: 8px; padding: 8px 14px;
}
QPlainTextEdit#ocrText {
    background: {surface}; color: {text}; border: 1px solid {border}; border-radius: 8px; padding: 6px;
    selection-background-color: {accent}; selection-color: {on_accent};
}
QPlainTextEdit#ocrText:focus { border-color: {accent}; }
#capturePanel { background: {raised}; border: 1px solid {border}; border-radius: 10px; }
#capturePreview { background: #0e0d0c; border: 1px solid {border}; }

QTabWidget::pane { border: 1px solid {border}; border-radius: 10px; top: -1px; background: {surface}; }
QTabBar::tab {
    background: transparent; color: {secondary}; padding: 8px 16px; border: none;
    border-bottom: 2px solid transparent; margin-right: 2px;
}
QTabBar::tab:selected { color: {text}; border-bottom: 2px solid {accent}; }
QTabBar::tab:hover:!selected { color: {text}; }
QListWidget, QListView, QTreeView {
    background: {surface}; border: 1px solid {border}; border-radius: 10px; color: {text}; outline: none;
}
QListWidget::item, QListView::item { border-radius: 6px; padding: 4px; }
QListWidget::item:selected, QListView::item:selected { background: {accent30}; color: {text}; }
QListWidget::item:hover:!selected, QListView::item:hover:!selected { background: rgba(255, 255, 255, 12); }
QListWidget#posterWall { background: transparent; border: none; }
QTreeView { alternate-background-color: #1d1c1a; }
QTreeView::item { padding: 5px 4px; }
QTreeView::item:selected { background: {accent30}; color: {text}; }
QHeaderView::section {
    background: {raised}; color: {secondary}; border: none; border-right: 1px solid {border};
    border-bottom: 1px solid {border}; padding: 6px 8px;
}
QProgressBar {
    background: {raised}; border: none; border-radius: 4px; text-align: center; color: {text}; min-height: 8px;
}
QProgressBar::chunk { background: {gradient}; border-radius: 4px; }
QGroupBox { border: 1px solid {border}; border-radius: 10px; margin-top: 16px; padding: 12px 10px 10px 10px; }
QGroupBox::title { subcontrol-origin: margin; left: 12px; padding: 0 4px; color: {secondary}; }
)");
    const QColor hover_end = kAccentEnd.lighter(112);
    const std::initializer_list<std::pair<const char*, QString>> colors = {
        {"{raised}", css(kSurfaceRaised)},
        {"{surface}", css(kSurface)},
        {"{window}", css(kWindow)},
        {"{text}", css(kText)},
        {"{secondary}", css(kTextSecondary)},
        {"{disabled}", css(kTextDisabled)},
        {"{border}", css(kBorder)},
        {"{danger}", css(kDanger)},
        {"{accent}", css(kAccent)},
        {"{accent_hover}", css(kAccentHover)},
        {"{on_accent}", css(kOnAccent)},
        {"{accent24}", rgba(kAccent, 60)},
        {"{accent30}", rgba(kAccent, 76)},
        {"{accent45}", rgba(kAccent, 115)},
        {"{gradient}", accent_gradient()},
        {"{gradient_hover}", QStringLiteral("qlineargradient(x1:0, y1:0, x2:1, y2:0, stop:0 %1, stop:1 %2)")
                                 .arg(css(kAccentHover), css(hover_end))},
    };
    for (const auto& [name, value] : colors) {
        sheet.replace(QLatin1String(name), value);
    }
    return sheet;
}

QPalette dark_palette() {
    QPalette p;
    p.setColor(QPalette::Window, kWindow);
    p.setColor(QPalette::WindowText, kText);
    p.setColor(QPalette::Base, kSurface);
    p.setColor(QPalette::AlternateBase, kSurfaceRaised);
    p.setColor(QPalette::ToolTipBase, kSurfaceRaised);
    p.setColor(QPalette::ToolTipText, kText);
    p.setColor(QPalette::PlaceholderText, kTextSecondary);
    p.setColor(QPalette::Text, kText);
    p.setColor(QPalette::Button, kSurfaceRaised);
    p.setColor(QPalette::ButtonText, kText);
    p.setColor(QPalette::BrightText, Qt::white);
    p.setColor(QPalette::Highlight, kAccent);
    p.setColor(QPalette::HighlightedText, kOnAccent);
    p.setColor(QPalette::Link, kAccentHover);
    p.setColor(QPalette::Light, QColor(62, 58, 53));
    p.setColor(QPalette::Midlight, QColor(48, 45, 41));
    p.setColor(QPalette::Mid, QColor(36, 34, 31));
    p.setColor(QPalette::Dark, QColor(14, 13, 12));
    p.setColor(QPalette::Shadow, Qt::black);
    for (const auto role : {QPalette::WindowText, QPalette::Text, QPalette::ButtonText}) {
        p.setColor(QPalette::Disabled, role, kTextDisabled);
    }
    p.setColor(QPalette::Disabled, QPalette::Highlight, kBorder);
    return p;
}

}  // namespace

QString accent_rgba(int alpha) { return rgba(kAccent, alpha); }

QString accent_gradient() {
    return QStringLiteral("qlineargradient(x1:0, y1:0, x2:1, y2:0, stop:0 %1, stop:1 %2)").arg(css(kAccent), css(kAccentEnd));
}

void apply(QApplication& app) {
    // 告诉 Qt 应用是深色的：Windows 10/11 的标题栏也会跟着变深色，不再一条白边
    QGuiApplication::styleHints()->setColorScheme(Qt::ColorScheme::Dark);
    // Fusion 风格在各系统上外观一致，且完全听调色板的
    app.setStyle(QStyleFactory::create(QStringLiteral("Fusion")));
    app.setPalette(dark_palette());
    app.setStyleSheet(style_sheet());
}

}  // namespace mp::ui::theme
