#include "welcomepage.h"

#include <QApplication>
#include <QDir>
#include <QFileInfo>
#include <QFontDatabase>
#include <QLabel>
#include <QListWidget>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QScrollArea>
#include <QStyledItemDelegate>
#include <QVBoxLayout>

namespace {
QString label(const char *source)
{
    return QCoreApplication::translate("SolarPdf", source);
}

constexpr int RowHeight = 57;

QFont styledFont(qreal size, QFont::Weight weight)
{
    QFont font = QApplication::font();
    font.setPointSizeF(size);
    font.setWeight(weight);
    return font;
}

class RecentFileDelegate final : public QStyledItemDelegate
{
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    QSize sizeHint(const QStyleOptionViewItem &, const QModelIndex &) const override
    {
        return {180, RowHeight};
    }

    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override
    {
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing);
        painter->setClipRect(option.rect);
        const QPalette &palette = option.palette;
        const QRect row = option.rect;
        const bool active = option.state.testFlag(QStyle::State_Selected) || option.state.testFlag(QStyle::State_MouseOver);
        if (active)
            painter->fillRect(row, palette.highlight());
        if (index.row() > 0) {
            painter->setPen(palette.shadow().color());
            painter->drawLine(row.left() + 10, row.top(), row.right() - 10, row.top());
        }

        const QPoint icon(row.left() + 15, row.top() + 16);
        QPainterPath document;
        document.moveTo(icon + QPoint(3, 0));
        document.lineTo(icon + QPoint(12, 0));
        document.lineTo(icon + QPoint(18, 6));
        document.lineTo(icon + QPoint(18, 23));
        document.lineTo(icon + QPoint(3, 23));
        document.closeSubpath();
        document.moveTo(icon + QPoint(12, 0));
        document.lineTo(icon + QPoint(12, 6));
        document.lineTo(icon + QPoint(18, 6));
        document.moveTo(icon + QPoint(7, 12));
        document.lineTo(icon + QPoint(14, 12));
        document.moveTo(icon + QPoint(7, 17));
        document.lineTo(icon + QPoint(14, 17));
        painter->setPen(QPen(palette.link().color(), 1.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter->drawPath(document);
        const int edge = row.right() - 21;
        const int middle = row.center().y();
        painter->drawPolyline(QPolygonF{{qreal(edge - 3), qreal(middle - 4)}, {qreal(edge + 1), qreal(middle)},
                                        {qreal(edge - 3), qreal(middle + 4)}});

        const int left = row.left() + 47;
        const int width = qMax(0, row.right() - left - 42);
        const QFileInfo file(index.data(Qt::UserRole).toString());
        painter->setFont(styledFont(10.5, QFont::DemiBold));
        painter->setPen(palette.text().color());
        painter->drawText(QRect(left, row.top() + 8, width, 21), Qt::AlignVCenter,
            painter->fontMetrics().elidedText(file.fileName(), Qt::ElideMiddle, width));
        painter->setFont(styledFont(9, QFont::Normal));
        painter->setPen(palette.placeholderText().color());
        painter->drawText(QRect(left, row.top() + 29, width, 18), Qt::AlignVCenter,
            painter->fontMetrics().elidedText(QDir::toNativeSeparators(file.absolutePath()), Qt::ElideMiddle, width));
        painter->restore();
    }
};
}

WelcomePage::WelcomePage(std::function<void()> open, std::function<void(const QString &)> openRecent,
                         std::function<void()> clear, QWidget *parent)
    : QWidget(parent)
{
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    auto *scroll = new QScrollArea;
    scroll->setObjectName(QStringLiteral("welcomeViewport"));
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    root->addWidget(scroll);
    auto *body = new QWidget;
    body->setObjectName(QStringLiteral("welcomeBody"));
    scroll->setWidget(body);
    auto *outer = new QHBoxLayout(body);
    outer->setContentsMargins(30, 23, 30, 23);
    outer->setAlignment(Qt::AlignTop);
    auto *content = new QWidget;
    content->setMaximumWidth(1010);
    outer->addStretch(1);
    outer->addWidget(content, 50, Qt::AlignTop);
    outer->addStretch(1);
    auto *sections = new QVBoxLayout(content);
    sections->setContentsMargins(0, 0, 0, 0);
    sections->setSpacing(16);

    auto *hero = new QFrame;
    hero->setObjectName(QStringLiteral("welcomeHero"));
    auto *heroRow = new QHBoxLayout(hero);
    heroRow->setContentsMargins(27, 18, 28, 20);
    heroRow->setSpacing(23);
    auto *introduction = new QVBoxLayout;
    introduction->setSpacing(6);
    auto *title = new QLabel(QCoreApplication::applicationName());
    title->setFont(styledFont(30, QFont::DemiBold));
    title->setObjectName(QStringLiteral("welcomeTitle"));
    hint_ = new QLabel;
    hint_->setWordWrap(true);
    hint_->setObjectName(QStringLiteral("welcomeHint"));
    hint_->setFont(styledFont(10.5, QFont::Normal));
    introduction->addWidget(title);
    introduction->addWidget(hint_);
    introduction->addSpacing(12);
    auto *openRow = new QHBoxLayout;
    openRow->setSpacing(9);
    open_ = new QPushButton;
    open_->setObjectName(QStringLiteral("welcomeOpen"));
    open_->setFont(styledFont(10.5, QFont::DemiBold));
    shortcut_ = new QLabel(QKeySequence(QKeySequence::Open).toString(QKeySequence::NativeText));
    shortcut_->setObjectName(QStringLiteral("welcomeShortcut"));
    QFont mono = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    if (QFontDatabase::families().contains(QStringLiteral("Cascadia Mono")))
        mono.setFamily(QStringLiteral("Cascadia Mono"));
    mono.setPointSize(9);
    shortcut_->setFont(mono);
    openRow->addWidget(open_);
    openRow->addWidget(shortcut_);
    openRow->addStretch();
    introduction->addLayout(openRow);
    heroRow->addLayout(introduction, 1);
    auto *mark = new QLabel;
    mark->setPixmap(QApplication::windowIcon().pixmap(QSize(92, 92), devicePixelRatioF()));
    heroRow->addWidget(mark, 0, Qt::AlignVCenter);
    sections->addWidget(hero);

    auto *card = new QFrame;
    card->setObjectName(QStringLiteral("recentCard"));
    auto *cardLayout = new QVBoxLayout(card);
    cardLayout->setSpacing(10);
    cardLayout->setContentsMargins(17, 13, 17, 16);
    auto *heading = new QHBoxLayout;
    recentTitle_ = new QLabel;
    recentTitle_->setFont(styledFont(13, QFont::DemiBold));
    clear_ = new QPushButton;
    clear_->setObjectName(QStringLiteral("recentClear"));
    heading->addWidget(recentTitle_);
    heading->addStretch();
    heading->addWidget(clear_);
    cardLayout->addLayout(heading);

    empty_ = new QLabel;
    empty_->setObjectName(QStringLiteral("recentEmpty"));
    empty_->setWordWrap(true);
    cardLayout->addWidget(empty_);
    recent_ = new QListWidget;
    recent_->setObjectName(QStringLiteral("recentList"));
    recent_->setItemDelegate(new RecentFileDelegate(recent_));
    recent_->setMouseTracking(true);
    recent_->viewport()->setCursor(Qt::PointingHandCursor);
    recent_->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    recent_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    recent_->setUniformItemSizes(true);
    cardLayout->addWidget(recent_);
    sections->addWidget(card);

    connect(open_, &QPushButton::clicked, this, [open = std::move(open)] { open(); });
    connect(clear_, &QPushButton::clicked, this, [clear = std::move(clear)] { clear(); });
    const auto activate = [openRecent = std::move(openRecent)](QListWidgetItem *item) {
        const QString path = item->data(Qt::UserRole).toString();
        openRecent(path);
    };
    connect(recent_, &QListWidget::itemClicked, this, activate);
    connect(recent_, &QListWidget::itemActivated, this, activate);
    retranslate();
    setRecentFiles({});
}

void WelcomePage::setRecentFiles(const QStringList &paths)
{
    const QString previous = recent_->currentItem() ? recent_->currentItem()->data(Qt::UserRole).toString() : QString();
    recent_->clear();
    for (const QString &path : paths) {
        auto *item = new QListWidgetItem(QFileInfo(path).fileName(), recent_);
        item->setData(Qt::UserRole, path);
        item->setData(Qt::AccessibleTextRole, QDir::toNativeSeparators(path));
        item->setToolTip(QDir::toNativeSeparators(path));
        if (path == previous)
            recent_->setCurrentItem(item);
    }
    const bool hasFiles = !paths.isEmpty();
    clear_->setVisible(hasFiles);
    empty_->setVisible(!hasFiles);
    recent_->setVisible(hasFiles);
    recent_->setFixedHeight(qMin(6, int(paths.size())) * RowHeight + 2);
}

void WelcomePage::retranslate()
{
    hint_->setText(label("Open a PDF or drag it into the window."));
    open_->setText(label("Open PDF…"));
    recentTitle_->setText(label("Recent Files"));
    recent_->setAccessibleName(label("Recent Files"));
    empty_->setText(label("PDFs you open will appear here."));
    clear_->setText(label("Clear List"));
}

