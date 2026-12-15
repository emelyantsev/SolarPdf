#include "viewerstyle.h"

#include <QApplication>
#include <QPainter>
#include <QPainterPath>
#include <QPalette>
#include <QWidget>

namespace {
struct Colors {
    const char *surface;
    const char *base;
    const char *canvas;
    const char *input;
    const char *hover;
    const char *line;
    const char *text;
    const char *secondary;
    const char *disabled;
    const char *accent;
    const char *selection;
};

constexpr Colors Light{"#f6f8fb", "#ffffff", "#e5ebf2", "#ffffff", "#eaf0f6", "#d6dfe9",
                       "#192738", "#536579", "#6e7c8b", "#245d91", "#e0ecf8"};
constexpr Colors Dark{"#1b2734", "#202e3d", "#111b27", "#15212d", "#29394a", "#37495c",
                      "#edf2f8", "#a8bacb", "#8b9aac", "#8ec6f3", "#304a63"};

QPixmap iconPixmap(ViewerIcon shape, const QColor &color)
{
    QPixmap pixmap(36, 36);
    pixmap.fill(Qt::transparent);
    pixmap.setDevicePixelRatio(2);
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(QPen(color, 1.55, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    switch (shape) {
    case ViewerIcon::Open: {
        QPainterPath folder;
        folder.moveTo(2, 14.6);
        folder.lineTo(2, 4.6);
        folder.quadTo(2, 3.55, 3.1, 3.55);
        folder.lineTo(6.7, 3.55);
        folder.lineTo(8.6, 5.5);
        folder.lineTo(14.1, 5.5);
        folder.quadTo(15, 5.5, 15, 6.5);
        folder.lineTo(15, 7.2);
        folder.moveTo(2, 14.6);
        folder.lineTo(4.7, 8.5);
        folder.lineTo(16.2, 8.5);
        folder.lineTo(13.7, 14.6);
        folder.closeSubpath();
        painter.drawPath(folder);
        break;
    }
    case ViewerIcon::Back:
        painter.drawPolyline(QPolygonF{{10.8, 4.5}, {6.3, 9}, {10.8, 13.5}});
        break;
    case ViewerIcon::Forward:
        painter.drawPolyline(QPolygonF{{7.2, 4.5}, {11.7, 9}, {7.2, 13.5}});
        break;
    case ViewerIcon::Search:
        painter.drawEllipse(QRectF(3.25, 3.25, 8.65, 8.65));
        painter.drawLine(QPointF(10.8, 10.8), QPointF(15, 15));
        break;
    case ViewerIcon::Inspector:
        painter.drawRoundedRect(QRectF(2.3, 3.5, 13.4, 11), 1.6, 1.6);
        painter.drawLine(QPointF(10.8, 4), QPointF(10.8, 14));
        painter.drawLine(QPointF(12.8, 6.9), QPointF(14, 6.9));
        painter.drawLine(QPointF(12.8, 9.6), QPointF(14, 9.6));
        break;
    case ViewerIcon::Close:
        painter.drawLine(QPointF(5, 5), QPointF(13, 13));
        painter.drawLine(QPointF(13, 5), QPointF(5, 13));
        break;
    }
    painter.end();
    return pixmap;
}
}

QIcon viewerIcon(ViewerIcon shape, bool dark)
{
    const auto &colors = dark ? Dark : Light;
    const QPixmap normal = iconPixmap(shape, QColor(shape == ViewerIcon::Close ? colors.secondary : colors.text));
    QIcon icon(normal);
    icon.addPixmap(normal, QIcon::Active);
    icon.addPixmap(normal, QIcon::Selected);
    icon.addPixmap(iconPixmap(shape, QColor(colors.disabled)), QIcon::Disabled);
    return icon;
}

void applyViewerStyle(QWidget &window, bool dark)
{
    const auto &c = dark ? Dark : Light;
    QPalette palette{QColor(c.surface)};
    palette.setColor(QPalette::Window, QColor(c.surface));
    palette.setColor(QPalette::Base, QColor(c.base));
    palette.setColor(QPalette::AlternateBase, QColor(c.surface));
    palette.setColor(QPalette::Button, QColor(c.base));
    palette.setColor(QPalette::Mid, QColor(c.canvas));
    palette.setColor(QPalette::Shadow, QColor(c.line));
    palette.setColor(QPalette::PlaceholderText, QColor(c.secondary));
    palette.setColor(QPalette::Highlight, QColor(c.selection));
    palette.setColor(QPalette::HighlightedText, QColor(c.text));
    palette.setColor(QPalette::Link, QColor(c.accent));
    palette.setColor(QPalette::ToolTipBase, QColor(c.base));
    palette.setColor(QPalette::ToolTipText, QColor(c.text));
    for (const auto role : {QPalette::Text, QPalette::WindowText, QPalette::ButtonText}) {
        palette.setColor(role, QColor(c.text));
        palette.setColor(QPalette::Disabled, role, QColor(c.disabled));
    }
    QApplication::setPalette(palette);
    window.setPalette(palette);
    QString style = QStringLiteral(R"(
        QMainWindow { background: @surface; }
        QMainWindow::separator { background: @line; width: 1px; height: 1px; }
        QMenuBar { background: @surface; color: @text; padding: 3px 9px; border-bottom: 1px solid @line; }
        QMenuBar::item { padding: 6px 11px; border-radius: 4px; }
        QMenuBar::item:selected, QMenuBar::item:pressed { background: @hover; }
        QMenu { background: @base; border: 1px solid @line; padding: 5px; }
        QMenu::item { padding: 7px 27px 7px 25px; border-radius: 4px; }
        QMenu::item:selected { background: @selection; color: @text; }
        QMenu::separator { height: 1px; background: @line; margin: 4px 9px; }
        QToolBar { background: @surface; border: 0; border-bottom: 1px solid @line; padding: 7px 12px; spacing: 5px; }
        QToolBar::separator { width: 1px; background: @line; margin: 4px 5px; }
        QToolButton { padding: 5px 8px; min-height: 22px; border: 1px solid transparent; border-radius: 5px; }
        QToolButton:hover { background: @hover; border-color: @line; }
        QToolButton:checked, QToolButton:pressed { background: @selection; border-color: @line; }
        QToolButton:focus, QPushButton:focus, QLineEdit:focus, QSpinBox:focus, QComboBox:focus { border-color: @accent; }
        QToolButton:disabled, QPushButton:disabled { color: @disabled; }
        QLineEdit, QSpinBox, QComboBox {
            min-height: 24px; padding: 2px 7px; background: @input; color: @text;
            border: 1px solid @line; border-radius: 5px;
        }
        QComboBox QAbstractItemView { background: @base; selection-background-color: @selection; }
        QTabWidget::pane { border: 0; }
        QTabBar::tab {
            color: @secondary; background: @surface; padding: 7px 12px;
            min-height: 21px; border-bottom: 2px solid @line;
        }
        QTabBar::tab:hover { background: @hover; color: @text; }
        QTabBar::tab:selected { background: @base; color: @text; border-bottom-color: @accent; }
        QTabBar::tab:first { min-width: 52px; }
        #documentTabClose { padding: 0; min-height: 0; border-radius: 4px; }
        #documentTabClose:hover { background: @selection; border-color: transparent; }
        QPushButton { color: @text; background: @base; border: 1px solid @line; border-radius: 6px; padding: 7px 12px; }
        QPushButton:hover { background: @hover; }
        QPushButton:pressed { background: @selection; }
        QStatusBar { color: @secondary; background: @surface; border-top: 1px solid @line; }
        QDockWidget::title { background: @surface; color: @text; border-bottom: 1px solid @line; padding: 8px 6px; }
        QTreeView { border: 1px solid @line; background: @base; alternate-background-color: @surface; }
        QTreeView::item { padding: 4px; }
        QHeaderView::section { padding: 6px 8px; background: @surface; color: @secondary; border: 0; border-bottom: 1px solid @line; }
        #welcomeViewport { background: @canvas; border: 0; }
        #welcomeBody { background: @canvas; }
        #welcomeHero {
            background: qlineargradient(x1:0, y1:0, x2:1, y2:1, stop:0 #122538, stop:1 #213e52);
            border: 1px solid #30485d; border-radius: 12px;
        }
        #welcomeTitle { color: #f3f7fc; background: transparent; }
        #welcomeHint { color: #bacbda; background: transparent; }
        #welcomeShortcut { color: #c2d3e4; background: #263e54; border: 1px solid #4a6278; border-radius: 5px; padding: 5px 7px; }
        #welcomeOpen { background: #dbeaf8; color: #182e44; border: 1px solid #dbeaf8; padding: 8px 16px; }
        #welcomeOpen:hover { background: #f5faff; }
        #welcomeOpen:pressed { background: #bcd6ee; }
        #welcomeOpen:focus { border-color: #77b9ed; }
        #recentCard { background: @base; border: 1px solid @line; border-radius: 10px; }
        #recentEmpty { color: @secondary; padding: 9px 0 16px; }
        #recentList { background: @base; border: 1px solid @line; border-radius: 6px; outline: 0; }
        #recentList:focus { border-color: @accent; }
        #recentClear { background: transparent; color: @secondary; }
        #recentClear:hover { background: @hover; color: @text; }
    )");
    if (!dark) {
        style += QStringLiteral(R"(
            #welcomeHero { background: @base; border-color: @line; }
            #welcomeTitle { color: @text; }
            #welcomeHint { color: @secondary; }
            #welcomeShortcut { color: @secondary; background: @surface; border-color: @line; }
            #welcomeOpen { background: @selection; color: @text; border-color: @line; }
            #welcomeOpen:hover { background: @hover; }
            #welcomeOpen:pressed { background: @surface; }
            #welcomeOpen:focus { border-color: @accent; }
        )");
    }
    style.replace("@surface", QLatin1String(c.surface)).replace("@base", QLatin1String(c.base))
         .replace("@canvas", QLatin1String(c.canvas)).replace("@input", QLatin1String(c.input))
         .replace("@hover", QLatin1String(c.hover)).replace("@line", QLatin1String(c.line))
         .replace("@text", QLatin1String(c.text)).replace("@secondary", QLatin1String(c.secondary))
         .replace("@disabled", QLatin1String(c.disabled)).replace("@accent", QLatin1String(c.accent))
         .replace("@selection", QLatin1String(c.selection));
    window.setStyleSheet(style);
}

