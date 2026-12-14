#include "pdfdocument.h"
#include "documentexport.h"
#include "objectinspector.h"
#include "viewerstyle.h"
#include "welcomepage.h"

#include <QtWidgets>
#include <QDragEnterEvent>
#include <QMimeData>
#include <QTimer>
#include <QSaveFile>
#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <utility>
#include <windows.h>

namespace {
constexpr int FitPage = 0;
constexpr int FitWidth = -1;
constexpr int ZoomLevels[] = {25, 50, 75, 100, 125, 150, 200, 300, 400};

QString uiText(const char *source)
{
    return QCoreApplication::translate("SolarPdf", source);
}

bool leftControlHeld(const QWheelEvent &event)
{
    return event.modifiers().testFlag(Qt::ControlModifier) && (GetKeyState(VK_LCONTROL) & 0x8000);
}

class DocumentView : public QAbstractScrollArea
{
public:
    explicit DocumentView(std::unique_ptr<PdfDocument> document, std::function<void()> pageChanged)
        : document_(std::move(document)), pageChanged_(std::move(pageChanged))
    {
        setFrameShape(QFrame::NoFrame);
        viewport()->setAutoFillBackground(true);
        viewport()->setBackgroundRole(QPalette::Mid);
        resizeTimer_.setSingleShot(true);
        connect(&resizeTimer_, &QTimer::timeout, this, [this] { layoutPages(true); });
        verticalScrollBar()->setSingleStep(40);
        horizontalScrollBar()->setSingleStep(40);
        viewport()->setMouseTracking(true);
        searchTimer_.setSingleShot(true);
        connect(&searchTimer_, &QTimer::timeout, this, [this] { searchMorePages(); });
        connect(&dragScroll_, &QTimer::timeout, this, [this] {
            if (!dragging_)
                return;
            const QPoint edge = clampedPointer(dragPoint_);
            auto *vertical = verticalScrollBar();
            auto *horizontal = horizontalScrollBar();
            vertical->setValue(scrollValue(scrollOffset() + qBound(-64, dragPoint_.y() - edge.y(), 64)));
            horizontal->setValue(horizontal->value() + qBound(-64, dragPoint_.x() - edge.x(), 64));
            extendSelection(edge);
        });
    }

    int page() const { return page_ + 1; }
    int count() const { return document_->pageCount(); }
    const PdfDocument &document() const { return *document_; }
    int zoom() const { return zoom_; }
    bool hasUnsavedEdits() const { return unsavedEdits_; }
    bool canUndoEdit() const { return bool(undoDocument_); }

    void setEditedDocument(std::unique_ptr<PdfDocument> edited)
    {
        undoUnsaved_ = unsavedEdits_;
        unsavedEdits_ = true;
        resetDocument(std::move(edited));
    }

    void undoEdit()
    {
        if (!undoDocument_)
            return;
        unsavedEdits_ = undoUnsaved_;
        resetDocument(std::move(undoDocument_));
        undoDocument_.reset();
        pageChanged_();
    }

    bool detachBeforeSave(QString &error)
    {
        return document_->detachBacking(error) && (!undoDocument_ || undoDocument_->detachBacking(error));
    }

    void markEditsSaved(const QString &path)
    {
        document_->setPath(path);
        if (undoDocument_)
            undoDocument_->setPath(path);
        unsavedEdits_ = false;
        undoUnsaved_ = true;
        pageChanged_();
    }

    void highlightObject(const QPolygonF &outline)
    {
        objectOutline_ = outline;
        objectPage_ = outline.isEmpty() ? -1 : page_;
        if (!outline.isEmpty() && !pages_.isEmpty()) {
            const int row = continuous_ ? page_ : 0;
            const QRect target = pageRect(row);
            const QRect box = objectPolygon(target).boundingRect().adjusted(-2, -2, 2, 2)
                                      .toAlignedRect().intersected(target);
            if (!box.isEmpty() && !viewport()->rect().intersects(box))
                revealRegion(box, row);
        }
        viewport()->update();
    }
    bool hasSelection() const { return selectionActive_; }
    QString searchQuery() const { return query_; }
    bool searching() const { return searchTimer_.isActive(); }
    qsizetype matchCount() const { return matches_.size(); }
    qsizetype matchNumber() const { return matchIndex_ + 1; }

    void setSearchHighlightVisible(bool visible)
    {
        if (searchHighlightVisible_ != visible) {
            searchHighlightVisible_ = visible;
            viewport()->update();
        }
    }

    void copySelection()
    {
        if (!hasSelection())
            return;
        QStringList parts;
        const auto [first, last] = orderedSelection();
        for (int page = first.first; page <= last.first; ++page) {
            const auto *content = textPage(page);
            const auto range = selectionOn(page, content->characterCount());
            if (range.count > 0)
                parts.append(content->text(range));
        }
        if (!parts.isEmpty())
            QApplication::clipboard()->setText(parts.join(QStringLiteral("\n\n")));
    }

    void setSearchQuery(const QString &query)
    {
        if (query == query_)
            return;
        query_ = query;
        searchTimer_.stop();
        matches_.clear();
        matchIndex_ = -1;
        nextSearchPage_ = 0;
        if (!query_.trimmed().isEmpty())
            searchTimer_.start(160);
        viewport()->update();
        pageChanged_();
    }

    void navigateMatches(int direction)
    {
        if (searching() || matches_.isEmpty())
            return;
        const int size = int(matches_.size());
        matchIndex_ = (matchIndex_ + direction + size) % size;
        revealMatch();
    }

    void setContinuous(bool continuous)
    {
        if (continuous_ == continuous)
            return;
        continuous_ = continuous;
        layoutPages();
    }

    void setPage(int page)
    {
        page_ = qBound(1, page, count()) - 1;
        if (continuous_ && pages_.size() == count()) {
            const QScopedValueRollback adjusting(adjusting_, true);
            verticalScrollBar()->setValue(scrollValue(pages_[page_].top - Margin));
        } else {
            layoutPages();
            horizontalScrollBar()->setValue(0);
        }
        viewport()->update();
    }

    void setZoom(int zoom)
    {
        zoom_ = zoom;
        layoutPages(true);
    }

protected:
    void mousePressEvent(QMouseEvent *event) override
    {
        if (event->button() != Qt::LeftButton) {
            QAbstractScrollArea::mousePressEvent(event);
            return;
        }
        setFocus();
        dragPoint_ = pressPoint_ = event->position().toPoint();
        anchor_ = textAt(pressPoint_, false);
        extent_ = anchor_;
        dragging_ = anchor_.second >= 0;
        selectionActive_ = false;
        viewport()->update();
        pageChanged_();
        event->accept();
    }

    void mouseMoveEvent(QMouseEvent *event) override
    {
        dragPoint_ = event->position().toPoint();
        if (dragging_ && event->buttons().testFlag(Qt::LeftButton)) {
            if (selectionActive_ || (pressPoint_ - dragPoint_).manhattanLength() >= QApplication::startDragDistance()) {
                extendSelection(clampedPointer(dragPoint_));
                if (!viewport()->rect().contains(dragPoint_)) {
                    if (!dragScroll_.isActive())
                        dragScroll_.start(35);
                } else {
                    dragScroll_.stop();
                }
            }
        } else {
            viewport()->setCursor(textAt(dragPoint_, false).second >= 0 ? Qt::IBeamCursor : Qt::ArrowCursor);
        }
        event->accept();
    }

    void mouseReleaseEvent(QMouseEvent *event) override
    {
        if (event->button() == Qt::LeftButton) {
            if (dragging_ && (selectionActive_ ||
                (pressPoint_ - event->position().toPoint()).manhattanLength() >= QApplication::startDragDistance()))
                extendSelection(clampedPointer(event->position().toPoint()));
            dragging_ = false;
            dragScroll_.stop();
            event->accept();
            return;
        }
        QAbstractScrollArea::mouseReleaseEvent(event);
    }

    void contextMenuEvent(QContextMenuEvent *event) override
    {
        if (!hasSelection())
            return;
        QMenu menu(this);
        menu.addAction(uiText("Copy Text"), this, [this] { copySelection(); }, QKeySequence::Copy);
        menu.exec(event->globalPos());
    }

    void resizeEvent(QResizeEvent *event) override
    {
        QAbstractScrollArea::resizeEvent(event);
        resizeTimer_.start(70);
    }

    void scrollContentsBy(int, int) override
    {
        if (continuous_ && !adjusting_ && !pages_.isEmpty()) {
            const int index = pageAt(scrollOffset() + Margin);
            if (index != page_) {
                page_ = index;
                pageChanged_();
            }
        }
        viewport()->update();
    }

    void wheelEvent(QWheelEvent *event) override
    {
        if (leftControlHeld(*event)) {
            const int angle = event->angleDelta().y();
            const int step = angle ? 120 : 40;
            const int delta = angle ? angle : event->pixelDelta().y();
            if (event->phase() == Qt::ScrollBegin || step != zoomWheelStep_)
                zoomWheelDelta_ = 0;
            zoomWheelStep_ = step;
            zoomWheelDelta_ += delta;
            const int steps = zoomWheelDelta_ / step;
            zoomWheelDelta_ %= step;
            if (steps)
                zoomBy(steps);
            if (event->phase() == Qt::ScrollEnd)
                zoomWheelDelta_ = 0;
            event->accept();
            return;
        }
        zoomWheelDelta_ = 0;
        const auto *bar = verticalScrollBar();
        const int delta = event->angleDelta().y();
        if (!continuous_ && event->angleDelta().x() == 0 &&
            ((delta < 0 && bar->value() == bar->maximum() && page() < count()) ||
             (delta > 0 && bar->value() == bar->minimum() && page() > 1))) {
            setPage(page() + (delta < 0 ? 1 : -1));
            if (delta > 0)
                verticalScrollBar()->setValue(verticalScrollBar()->maximum());
            pageChanged_();
            event->accept();
            return;
        }
        QAbstractScrollArea::wheelEvent(event);
    }

    void paintEvent(QPaintEvent *) override
    {
        if (pages_.isEmpty())
            return;
        QPainter painter(viewport());
        const qint64 offset = scrollOffset();
        const int start = continuous_ ? pageAt(offset) : 0;
        for (int row = start; row < pages_.size(); ++row) {
            const auto &entry = pages_[row];
            const qint64 y = entry.top - offset;
            if (y >= viewport()->height())
                break;
            if (y + entry.size.height() <= 0)
                continue;
            const QRect target = pageRect(row);
            const int index = continuous_ ? row : page_;
            const auto pixmap = pagePixmap(index, entry.size);
            if (pixmap.isNull()) {
                painter.fillRect(target, palette().base());
                painter.setPen(palette().text().color());
                painter.drawText(target, Qt::AlignCenter, uiText("Could not display the page"));
            } else {
                painter.drawPixmap(target, pixmap);
                drawTextHighlights(painter, index, target);
                if (index == objectPage_)
                    paintObjectOutline(painter, target);
            }
        }
    }

private:
    void resetDocument(std::unique_ptr<PdfDocument> next)
    {
        textPages_.clear();
        cache_.clear();
        dragScroll_.stop();
        selectionActive_ = false;
        dragging_ = false;
        objectOutline_.clear();
        objectPage_ = -1;
        undoDocument_ = std::move(document_);
        document_ = std::move(next);
        const QString query = std::exchange(query_, QString());
        if (!query.isEmpty())
            setSearchQuery(query);
        viewport()->update();
        pageChanged_();
    }

    using TextPosition = std::pair<int, int>;

    struct SearchMatch {
        int page;
        PdfTextRange range;
    };

    QRect pageRect(int row) const
    {
        const auto &entry = pages_[row];
        const int center = qMax(viewport()->width(), contentWidth_) / 2;
        const int x = center - entry.size.width() / 2 - horizontalScrollBar()->value();
        const qint64 y = entry.top - scrollOffset();
        return QRect(QPoint(x, int(qBound<qint64>(-1000000000LL, y, 1000000000LL))), entry.size);
    }

    const PdfTextPage *textPage(int index)
    {
        if (const auto *page = textPages_.object(index))
            return page;
        textPages_.insert(index, document_->openTextPage(index).release());
        return textPages_.object(index);
    }

    QPoint clampedPointer(QPoint point) const
    {
        return {qBound(0, point.x(), qMax(0, viewport()->width() - 1)),
                qBound(0, point.y(), qMax(0, viewport()->height() - 1))};
    }

    TextPosition textAt(QPoint point, bool snap)
    {
        if (pages_.isEmpty())
            return {-1, -1};
        const int row = continuous_ ? pageAt(scrollOffset() + point.y()) : 0;
        const QRect target = pageRect(row);
        if (!snap && !target.contains(point))
            return {-1, -1};
        const int index = continuous_ ? row : page_;
        return {index, textPage(index)->characterAt(point - target.topLeft(), target.size(), snap)};
    }

    auto orderedSelection() const -> std::pair<TextPosition, TextPosition>
    {
        return {std::min(anchor_, extent_), std::max(anchor_, extent_)};
    }

    void extendSelection(QPoint point)
    {
        const auto position = textAt(point, true);
        if (position.second < 0 || (selectionActive_ && extent_ == position))
            return;
        const bool changed = !selectionActive_;
        extent_ = position;
        selectionActive_ = true;
        viewport()->update();
        if (changed)
            pageChanged_();
    }

    PdfTextRange selectionOn(int page, int count) const
    {
        const auto [first, last] = orderedSelection();
        if (!hasSelection() || page < first.first || page > last.first)
            return {0, 0};
        const int start = page == first.first ? first.second : 0;
        const int end = page == last.first ? last.second + 1 : count;
        return {start, qMax(0, end - start)};
    }

    QPolygonF objectPolygon(const QRect &target) const
    {
        return QTransform(target.width(), 0, 0, target.height(), target.x(), target.y()).map(objectOutline_);
    }

    void paintObjectOutline(QPainter &painter, const QRect &target) const
    {
        painter.save();
        painter.setClipRect(target);
        painter.setRenderHint(QPainter::Antialiasing);
        const auto polygon = objectPolygon(target);
        painter.setPen(QPen(QColor(255, 255, 255, 190), 4));
        painter.setBrush(QColor(133, 66, 232, 42));
        painter.drawPolygon(polygon);
        painter.setPen(QPen(QColor(120, 45, 225), 2));
        painter.setBrush(Qt::NoBrush);
        painter.drawPolygon(polygon);
        painter.restore();
    }

    void drawTextHighlights(QPainter &painter, int page, const QRect &target)
    {
        const auto [first, last] = orderedSelection();
        const bool selected = hasSelection() && first.first <= page && page <= last.first;
        const bool matched = searchHighlightVisible_ && matchIndex_ >= 0 && matches_[matchIndex_].page == page;
        if (!selected && !matched)
            return;
        const auto *content = textPage(page);
        const auto fill = [&](PdfTextRange range, const QColor &color) {
            for (const QRect &box : content->rectangles(range, target.size()))
                painter.fillRect(box.translated(target.topLeft()), color);
        };
        if (matched)
            fill(matches_[matchIndex_].range, QColor(255, 173, 38, 150));
        if (selected) {
            QColor color = palette().link().color();
            color.setAlpha(105);
            fill(selectionOn(page, content->characterCount()), color);
        }
    }

    void searchMorePages()
    {
        QElapsedTimer budget;
        budget.start();
        const QString needle = query_.trimmed();
        do {
            const int page = nextSearchPage_++;
            const auto content = document_->openTextPage(page);
            for (const auto range : content->find(needle))
                matches_.append({page, range});
        } while (nextSearchPage_ < count() && budget.elapsed() < 10);
        if (nextSearchPage_ < count()) {
            searchTimer_.start(0);
            return;
        }
        if (matches_.isEmpty()) {
            pageChanged_();
            return;
        }
        const auto first = std::lower_bound(matches_.cbegin(), matches_.cend(), page_,
            [](const SearchMatch &match, int page) { return match.page < page; });
        matchIndex_ = first == matches_.cend() ? 0 : int(first - matches_.cbegin());
        revealMatch();
    }

    void revealMatch()
    {
        const auto &match = matches_[matchIndex_];
        if (page_ != match.page || pages_.isEmpty())
            setPage(match.page + 1);
        const int row = continuous_ ? match.page : 0;
        const QRect target = pageRect(row);
        const auto boxes = textPage(match.page)->rectangles(match.range, target.size());
        if (!boxes.isEmpty())
            revealRegion(boxes.first().translated(target.topLeft()), row);
        viewport()->update();
        pageChanged_();
    }

    void revealRegion(const QRect &box, int row)
    {
        const QScopedValueRollback adjusting(adjusting_, true);
        if (box.top() < 0 || box.bottom() >= viewport()->height()) {
            const qint64 anchor = continuous_ ? pages_[row].top - Margin : 0;
            verticalScrollBar()->setValue(scrollValue(qMax(anchor, scrollOffset() + box.center().y()
                                                                      - viewport()->height() / 2)));
        }
        if (box.left() < 0 || box.right() >= viewport()->width())
            horizontalScrollBar()->setValue(horizontalScrollBar()->value() + box.center().x() - viewport()->width() / 2);
    }

    void zoomBy(int steps)
    {
        double effectiveZoom = zoom_;
        if (zoom_ <= FitPage) {
            const double width = document_->pageSize(page_).width();
            effectiveZoom = width > 0 && std::isfinite(width)
                ? displaySize(page_).width() / width * 75.0 : 100.0;
        }
        const auto first = std::begin(ZoomLevels);
        const auto last = std::end(ZoomLevels);
        const auto anchor = steps > 0 ? std::upper_bound(first, last, effectiveZoom + 0.5)
                                      : std::lower_bound(first, last, effectiveZoom - 0.5);
        const int index = int(anchor - first) + steps - (steps > 0 ? 1 : 0);
        const int level = ZoomLevels[qBound(0, index, int(last - first) - 1)];
        if (zoom_ != level) {
            setZoom(level);
            pageChanged_();
        }
    }

    static constexpr int Margin = 18;
    struct PageLayout {
        qint64 top;
        QSize size;
    };

    QSize displaySize(int index) const
    {
        const QSizeF size = document_->pageSize(index);
        if (!size.isValid() || size.isEmpty() ||
            !std::isfinite(size.width()) || !std::isfinite(size.height()))
            return {260, 64};
        const auto available = maximumViewportSize();
        const int scrollbar = style()->pixelMetric(QStyle::PM_ScrollBarExtent);
        const int width = qMax(1, available.width() - 2 * Margin - scrollbar);
        const int height = qMax(1, available.height() - 2 * Margin);
        double scale = zoom_ / 100.0 * 96.0 / 72.0;
        if (zoom_ <= FitPage) {
            scale = width / size.width();
            if (zoom_ == FitPage)
                scale = qMin(scale, height / size.height());
        }
        scale = qMin(scale, 6000.0 / (qMax(size.width(), size.height()) * devicePixelRatioF()));
        return {qMax(1, qRound(size.width() * scale)), qMax(1, qRound(size.height() * scale))};
    }

    void layoutPages(bool keepOffset = false)
    {
        const QScopedValueRollback adjusting(adjusting_, true);
        const int selected = page_;
        const qint64 oldOffset = scrollOffset();
        const qint64 withinPage = keepOffset && continuous_ && selected < pages_.size()
            ? qMax<qint64>(0, oldOffset - pages_[selected].top + Margin) : 0;
        pages_.clear();
        cache_.clear();
        int widest = 0;
        qint64 bottom = Margin;
        const int end = continuous_ ? count() : selected + 1;
        pages_.reserve(continuous_ ? count() : 1);
        for (int index = continuous_ ? 0 : selected; index < end; ++index) {
            const QSize size = displaySize(index);
            pages_.append({bottom, size});
            bottom += size.height() + Margin;
            widest = qMax(widest, size.width());
        }
        contentWidth_ = widest + 2 * Margin;
        const QSize available = maximumViewportSize();
        const int extent = style()->pixelMetric(QStyle::PM_ScrollBarExtent);
        const bool needsVertical = (continuous_ && count() > 1) || bottom > available.height()
            || (contentWidth_ > available.width() && bottom > available.height() - extent);
        const bool needsHorizontal = contentWidth_ > available.width() - (needsVertical ? extent : 0);
        const int height = qMax(1, available.height() - (needsHorizontal ? extent : 0));
        const int width = qMax(1, available.width() - (needsVertical ? extent : 0));
        if (!continuous_ && bottom < height)
            pages_.first().top += (height - bottom) / 2;
        maxOffset_ = qMax<qint64>(0, bottom - height);
        if (continuous_)
            maxOffset_ = qMax(maxOffset_, pages_.last().top - Margin);
        verticalScrollBar()->setRange(0, int(qMin<qint64>(maxOffset_, std::numeric_limits<int>::max())));
        verticalScrollBar()->setPageStep(qMax(1, scrollValue(height)));
        horizontalScrollBar()->setPageStep(width);
        horizontalScrollBar()->setRange(0, qMax(0, contentWidth_ - width));
        const qint64 offset = continuous_
            ? pages_[selected].top - Margin + qMin<qint64>(withinPage, pages_[selected].size.height() - 1)
            : (keepOffset ? oldOffset : 0);
        verticalScrollBar()->setValue(scrollValue(offset));
        viewport()->update();
    }

    int scrollValue(qint64 offset) const
    {
        if (!maxOffset_)
            return 0;
        const qint64 maximum = verticalScrollBar()->maximum();
        return int(qBound(qint64(0), qRound64(double(offset) * maximum / maxOffset_), maximum));
    }

    qint64 scrollOffset() const
    {
        const auto *bar = verticalScrollBar();
        return bar->maximum() ? qRound64(double(bar->value()) * maxOffset_ / bar->maximum()) : 0;
    }

    int pageAt(qint64 coordinate) const
    {
        const auto next = std::upper_bound(pages_.begin(), pages_.end(), coordinate,
            [](qint64 value, const PageLayout &entry) { return value < entry.top; });
        return qMax(0, int(next - pages_.begin()) - 1);
    }

    QPixmap pagePixmap(int page, const QSize &size)
    {
        const double dpr = devicePixelRatioF();
        if (cacheDpr_ != dpr) {
            cache_.clear();
            cacheDpr_ = dpr;
        }
        if (const auto *cached = cache_.object(page))
            return *cached;
        const QSize pixels(qMax(1, qRound(size.width() * dpr)), qMax(1, qRound(size.height() * dpr)));
        QImage image = document_->render(page, pixels);
        image.setDevicePixelRatio(dpr);
        const int cost = qMax(1, int(image.sizeInBytes() / 1024));
        const QPixmap pixmap = QPixmap::fromImage(std::move(image));
        cache_.insert(page, new QPixmap(pixmap), cost);
        return pixmap;
    }

    std::unique_ptr<PdfDocument> document_;
    std::unique_ptr<PdfDocument> undoDocument_;
    bool unsavedEdits_ = false;
    bool undoUnsaved_ = false;
    std::function<void()> pageChanged_;
    QTimer resizeTimer_;
    QTimer searchTimer_;
    QTimer dragScroll_;
    QCache<int, PdfTextPage> textPages_{5};
    QList<SearchMatch> matches_;
    QString query_;
    QPoint pressPoint_;
    QPoint dragPoint_;
    TextPosition anchor_{-1, -1};
    TextPosition extent_{-1, -1};
    int nextSearchPage_ = 0;
    int matchIndex_ = -1;
    bool dragging_ = false;
    bool selectionActive_ = false;
    bool searchHighlightVisible_ = false;
    QPolygonF objectOutline_;
    int objectPage_ = -1;
    QList<PageLayout> pages_;
    QCache<int, QPixmap> cache_{96 * 1024};
    qint64 maxOffset_ = 0;
    double cacheDpr_ = 0;
    int contentWidth_ = 0;
    int page_ = 0;
    int zoom_ = FitPage;
    int zoomWheelDelta_ = 0;
    int zoomWheelStep_ = 0;
    bool continuous_ = false;
    bool adjusting_ = false;
};

class Viewer : public QMainWindow
{
public:
    Viewer()
    {
        setWindowTitle(QCoreApplication::applicationName() + QStringLiteral("[*]"));
        resize(1120, 780);
        setMinimumSize(680, 440);
        setAcceptDrops(true);

        auto *fileMenu = menuBar()->addMenu(QString());
        localize(fileMenu, &QMenu::setTitle, "File");
        auto *open = fileMenu->addAction(QString(), this, [this] {
            for (const auto &path : QFileDialog::getOpenFileNames(
                     this, uiText("Open PDF"), {}, uiText("PDF documents (*.pdf);;All files (*)")))
                openPath(path);
        }, QKeySequence::Open);
        localize(open, &QAction::setText, "Open PDF…");
        openAction_ = open;
        recentFiles_ = settings_.value("recentFiles").toStringList().mid(0, RecentLimit);
        recentMenu_ = fileMenu->addMenu(QString());
        recentMenu_->setToolTipsVisible(true);
        localize(recentMenu_, &QMenu::setTitle, "Recent Files");
        connect(recentMenu_, &QMenu::aboutToShow, this, [this] { populateRecentMenu(); });
        close_ = fileMenu->addAction(QString(), this,
                                     [this] { closeTab(tabs_->currentIndex()); }, QKeySequence::Close);
        localize(close_, &QAction::setText, "Close Tab");
        fileMenu->addSeparator();
        exportText_ = fileMenu->addAction(QString(), this, [this] {
            if (const auto *view = current())
                exportText(view->document(), this);
        });
        localize(exportText_, &QAction::setText, "Export Text to TXT…");
        recognize_ = fileMenu->addAction(QString(), this, [this] {
            if (auto *view = current()) {
                if (auto recognized = recognizeDocumentText(view->document(), this)) {
                    inspectedPage_ = -1;
                    view->setEditedDocument(std::move(recognized));
                    statusBar()->showMessage(uiText("Text recognized. Save the PDF to keep the changes."), 5000);
                }
            }
        });
        localize(recognize_, &QAction::setText, "Recognize Text (OCR)…");
        fileMenu->addSeparator();
        save_ = fileMenu->addAction(QString(), this, [this] {
            if (auto *view = current())
                saveDocument(*view, false);
        }, QKeySequence::Save);
        localize(save_, &QAction::setText, "Save");
        saveAs_ = fileMenu->addAction(QString(), this, [this] {
            if (auto *view = current())
                saveDocument(*view, true);
        }, QKeySequence::SaveAs);
        localize(saveAs_, &QAction::setText, "Save As…");
        auto *editMenu = menuBar()->addMenu(QString());
        localize(editMenu, &QMenu::setTitle, "Edit");
        undoEdit_ = editMenu->addAction(QString(), this, [this] {
            if (auto *view = current()) {
                inspectedPage_ = -1;
                view->undoEdit();
            }
        }, QKeySequence::Undo);
        localize(undoEdit_, &QAction::setText, "Undo Last Change");
        copyText_ = editMenu->addAction(QString(), this, [this] {
            if (auto *view = current())
                view->copySelection();
        }, QKeySequence::Copy);
        localize(copyText_, &QAction::setText, "Copy Text");
        findText_ = editMenu->addAction(QString(), this, [this] {
            if (!current())
                return;
            searchOpen_ = true;
            syncSearch();
            searchField_->setFocus(Qt::ShortcutFocusReason);
            searchField_->selectAll();
        }, QKeySequence::Find);
        localize(findText_, &QAction::setText, "Find in Document…");

        auto *viewMenu = menuBar()->addMenu(QString());
        localize(viewMenu, &QMenu::setTitle, "View");
        auto *scrollMenu = viewMenu->addMenu(QString());
        localize(scrollMenu, &QMenu::setTitle, "Scrolling");
        auto *scrollModes = new QActionGroup(this);
        continuous_ = settings_.value("continuousScroll", false).toBool();
        for (const bool continuous : {false, true}) {
            auto *action = scrollMenu->addAction(QString());
            localize(action, &QAction::setText, continuous ? "Continuous" : "Single Page");
            scrollModes->addAction(action);
            action->setCheckable(true);
            action->setChecked(continuous_ == continuous);
            connect(action, &QAction::triggered, this, [this, continuous] {
                continuous_ = continuous;
                settings_.setValue("continuousScroll", continuous);
                sync();
            });
        }
        auto *themeMenu = viewMenu->addMenu(QString());
        localize(themeMenu, &QMenu::setTitle, "Theme");
        auto *themes = new QActionGroup(this);
        const char *themeNames[] = {"System", "Light", "Dark"};
        const int selectedTheme = qBound(0, settings_.value("theme", 0).toInt(), 2);
        for (int index = 0; index < int(std::size(themeNames)); ++index) {
            auto *action = themeMenu->addAction(QString(), this, [this, index] {
                settings_.setValue("theme", index);
                applyTheme(index);
            });
            localize(action, &QAction::setText, themeNames[index]);
            themes->addAction(action);
            action->setCheckable(true);
            action->setChecked(index == selectedTheme);
        }

        auto *languageMenu = viewMenu->addMenu(QString());
        localize(languageMenu, &QMenu::setTitle, "Language");
        auto *languages = new QActionGroup(this);
        const bool russian = settings_.value("language", "ru").toString() != QStringLiteral("en");
        for (const bool useRussian : {true, false}) {
            auto *action = languageMenu->addAction(useRussian ? QStringLiteral("Русский") : QStringLiteral("English"));
            languages->addAction(action);
            action->setCheckable(true);
            action->setChecked(russian == useRussian);
            connect(action, &QAction::triggered, this, [this, useRussian] {
                settings_.setValue("language", useRussian ? "ru" : "en");
                applyLanguage(useRussian);
            });
        }

        inspector_ = new ObjectInspector([this](const QPolygonF &outline) {
            if (auto *view = inspectedView_.data())
                view->highlightObject(outline);
        }, [this](int index, bool remove) { editPdfText(index, remove); }, this);
        addDockWidget(Qt::RightDockWidgetArea, inspector_);
        inspector_->hide();
        auto *toggleInspector = inspector_->toggleViewAction();
        toggleInspector->setShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+I")));
        inspectorAction_ = toggleInspector;
        viewMenu->addSeparator();
        viewMenu->addAction(toggleInspector);
        connect(inspector_, &QDockWidget::visibilityChanged, this, [this](bool visible) {
            syncInspector();
            if (visible && !inspectorSized_ && !inspector_->isFloating()) {
                inspectorSized_ = true;
                QTimer::singleShot(0, this, [this] {
                    if (inspector_->isVisible() && !inspector_->isFloating())
                        resizeDocks({inspector_}, {315}, Qt::Horizontal);
                });
            }
        });

        auto *helpMenu = menuBar()->addMenu(QString());
        localize(helpMenu, &QMenu::setTitle, "Help");
        auto *about = helpMenu->addAction(QString(), this, [this] { showAbout(); });
        localize(about, &QAction::setText, "About");

        auto *toolbar = addToolBar(QString());
        documentBar_ = toolbar;
        toolbar->setObjectName(QStringLiteral("documentToolbar"));
        toolbar->setIconSize(QSize(18, 18));
        toolbar->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        toolbar->setFloatable(false);
        localize(toolbar, &QWidget::setWindowTitle, "Document");
        toolbar->setMovable(false);
        toolbar->addAction(open);
        toolbar->addAction(save_);
        toolbar->addAction(saveAs_);
        toolbar->addSeparator();
        previous_ = toolbar->addAction(QString(), this, [this] { step(-1); });
        next_ = toolbar->addAction(QString(), this, [this] { step(1); });
        localize(previous_, &QAction::setText, "‹ Previous");
        localize(next_, &QAction::setText, "Next ›");
        previous_->setShortcut(QKeySequence(QStringLiteral("Ctrl+PgUp")));
        next_->setShortcut(QKeySequence(QStringLiteral("Ctrl+PgDown")));
        auto *pageLabel = new QLabel;
        pageLabel->setContentsMargins(6, 0, 6, 0);
        localize(pageLabel, &QLabel::setText, "Page");
        toolbar->addWidget(pageLabel);
        page_ = new QSpinBox;
        localize(page_, &QWidget::setAccessibleName, "Page number");
        page_->setKeyboardTracking(false);
        page_->setButtonSymbols(QAbstractSpinBox::NoButtons);
        page_->setMinimumWidth(66);
        toolbar->addWidget(page_);
        count_ = new QLabel;
        toolbar->addWidget(count_);
        toolbar->addSeparator();
        zoom_ = new QComboBox;
        localize(zoom_, &QWidget::setAccessibleName, "Zoom");
        zoom_->addItem(QString(), FitPage);
        zoom_->addItem(QString(), FitWidth);
        translations_.append([this] {
            zoom_->setItemText(zoom_->findData(FitPage), uiText("Fit Page"));
            zoom_->setItemText(zoom_->findData(FitWidth), uiText("Fit Width"));
        });
        for (const int value : ZoomLevels)
            zoom_->addItem(QString::number(value) + '%', value);
        toolbar->addWidget(zoom_);
        toolbar->addSeparator();
        toolbar->addAction(findText_);
        toolbar->addAction(inspectorAction_);
        for (auto *action : {previous_, next_, findText_, inspectorAction_}) {
            if (auto *button = qobject_cast<QToolButton *>(toolbar->widgetForAction(action)))
                button->setToolButtonStyle(Qt::ToolButtonIconOnly);
        }

        addToolBarBreak();
        searchBar_ = addToolBar(QString());
        localize(searchBar_, &QWidget::setWindowTitle, "Search");
        searchBar_->setMovable(false);
        searchBar_->setFloatable(false);
        searchBar_->hide();
        searchField_ = new QLineEdit;
        searchField_->setClearButtonEnabled(true);
        searchField_->setMaximumWidth(260);
        localize(searchField_, &QLineEdit::setPlaceholderText, "Find in document");
        localize(searchField_, &QWidget::setAccessibleName, "Find in document");
        searchBar_->addWidget(searchField_);
        searchStatus_ = new QLabel;
        searchBar_->addWidget(searchStatus_);
        previousMatch_ = searchBar_->addAction(QString(), this, [this] { moveMatch(-1); });
        nextMatch_ = searchBar_->addAction(QString(), this, [this] { moveMatch(1); });
        localize(previousMatch_, &QAction::setText, "Previous Match");
        localize(nextMatch_, &QAction::setText, "Next Match");
        previousMatch_->setShortcut(QKeySequence(QStringLiteral("Shift+F3")));
        nextMatch_->setShortcut(QKeySequence(QStringLiteral("F3")));
        auto *closeSearch = searchBar_->addAction(QString(), this, [this] {
            searchOpen_ = false;
            if (auto *view = current()) {
                view->setSearchQuery({});
                view->setFocus();
            }
            syncSearch();
        });
        localize(closeSearch, &QAction::setText, "Close Search");
        closeSearch->setShortcut(QKeySequence(Qt::Key_Escape));
        connect(searchField_, &QLineEdit::textChanged, this, [this](const QString &query) {
            if (auto *view = current())
                view->setSearchQuery(query);
        });
        connect(searchField_, &QLineEdit::returnPressed, this, [this] { moveMatch(1); });
        auto *reverseSearch = new QShortcut(QKeySequence(QStringLiteral("Shift+Return")), searchField_);
        reverseSearch->setContext(Qt::WidgetShortcut);
        connect(reverseSearch, &QShortcut::activated, this, [this] { moveMatch(-1); });

        tabs_ = new QTabWidget;
        tabs_->setDocumentMode(true);
        tabs_->setTabsClosable(true);
        tabs_->setMovable(true);
        tabs_->setElideMode(Qt::ElideMiddle);
        welcome_ = new WelcomePage([open] { open->trigger(); },
            [this](const QString &path) { openRecentFile(path); }, [this] { clearRecentFiles(); });
        const int home = tabs_->addTab(welcome_, QString());
        tabs_->tabBar()->setTabButton(home, QTabBar::LeftSide, nullptr);
        tabs_->tabBar()->setTabButton(home, QTabBar::RightSide, nullptr);
        connect(tabs_->tabBar(), &QTabBar::tabMoved, this, [this] {
            const int position = tabs_->indexOf(welcome_);
            if (position > 0)
                tabs_->tabBar()->moveTab(position, 0);
        });
        setCentralWidget(tabs_);
        refreshRecentFiles();
        statusBar()->setSizeGripEnabled(false);
        connect(tabs_, &QTabWidget::currentChanged, this, [this] { sync(); });
        connect(tabs_, &QTabWidget::tabCloseRequested, this, [this](int index) { closeTab(index); });
        connect(page_, &QSpinBox::valueChanged, this, [this](int page) { goTo(page); });
        connect(zoom_, &QComboBox::currentIndexChanged, this, [this](int) {
            if (auto *view = current())
                view->setZoom(zoom_->currentData().toInt());
        });
        applyTheme(selectedTheme);
        connect(qApp->styleHints(), &QStyleHints::colorSchemeChanged, this, [this] {
            if (activeTheme_ == 0)
                applyTheme(0);
        });
        applyLanguage(russian);
    }

    void openPath(const QString &path)
    {
        const QFileInfo info(path);
        const QString canonical = info.canonicalFilePath();
        const QString absolute = canonical.isEmpty() ? info.absoluteFilePath() : canonical;
        for (int index = 0; index < tabs_->count(); ++index) {
            if (tabs_->tabToolTip(index).compare(absolute, Qt::CaseInsensitive) == 0) {
                tabs_->setCurrentIndex(index);
                rememberFile(absolute);
                return;
            }
        }
        bool passwordRequired = false;
        QString error;
        auto document = PdfDocument::open(absolute, {}, passwordRequired, error);
        while (passwordRequired) {
            bool accepted = false;
            const QString password = QInputDialog::getText(
                this, uiText("Password-protected PDF"),
                uiText("Enter the password for “%1”").arg(info.fileName()),
                QLineEdit::Password, {}, &accepted);
            if (!accepted)
                return;
            document = PdfDocument::open(absolute, password.toUtf8(), passwordRequired, error);
        }
        if (!document) {
            QMessageBox::warning(this, info.fileName(), error);
            return;
        }
        auto *view = new DocumentView(std::move(document), [this] { sync(); });
        QString label = info.fileName();
        label.replace('&', QStringLiteral("&&"));
        const int index = tabs_->addTab(view, label);
        auto *closeButton = new QToolButton;
        closeButton->setObjectName(QStringLiteral("documentTabClose"));
        closeButton->setFixedSize(22, 22);
        closeButton->setIconSize(QSize(14, 14));
        closeButton->setFocusPolicy(Qt::NoFocus);
        configureTabClose(*closeButton);
        connect(closeButton, &QToolButton::clicked, this, [this, view] { closeTab(tabs_->indexOf(view)); });
        tabs_->tabBar()->setTabButton(index, QTabBar::LeftSide, nullptr);
        tabs_->tabBar()->setTabButton(index, QTabBar::RightSide, closeButton);
        tabs_->setTabToolTip(index, absolute);
        tabs_->setCurrentIndex(index);
        rememberFile(absolute);
        sync();
    }

protected:
    void closeEvent(QCloseEvent *event) override
    {
        for (int i = 0; i < tabs_->count(); ++i) {
            if (auto *view = documentAt(i); view && !canCloseDocument(*view)) {
                event->ignore();
                return;
            }
        }
        QMainWindow::closeEvent(event);
    }

    void dragEnterEvent(QDragEnterEvent *event) override
    {
        if (!pdfPaths(event->mimeData()).isEmpty())
            event->acceptProposedAction();
    }

    void dropEvent(QDropEvent *event) override
    {
        const auto paths = pdfPaths(event->mimeData());
        if (paths.isEmpty())
            return;
        event->acceptProposedAction();
        for (const auto &path : paths)
            openPath(path);
    }

private:
    void editPdfText(int objectIndex, bool remove)
    {
        auto *view = inspectedView_.data();
        if (!view || objectIndex < 0 || inspectedPage_ != view->page() - 1)
            return;
        const int page = inspectedPage_;
        const QString title = remove ? uiText("Delete Text") : uiText("Edit Text…");
        std::optional<QString> replacement;
        if (!remove) {
            const auto info = view->document().textObject(page, objectIndex);
            if (!info)
                return;
            bool accepted = false;
            const QString label = info->fontName.isEmpty()
                ? uiText("Text") : uiText("Text in %1").arg(info->fontName);
            const QString edited = QInputDialog::getText(this, title, label, QLineEdit::Normal,
                                                         info->text, &accepted);
            if (!accepted || edited == info->text)
                return;
            replacement = edited;
        }

        QString error, substitute;
        auto working = view->document().reopen(error);
        if (!working || !working->changeTextObject(page, objectIndex, replacement, substitute, error)) {
            QMessageBox::warning(this, title, error);
            return;
        }
        inspectedPage_ = -1;
        view->setEditedDocument(std::move(working));
        if (replacement)
            inspector_->selectObject(objectIndex);
        const QString status = remove ? uiText("Text object deleted")
            : substitute.isEmpty() ? uiText("Text edited with the original font")
                                   : uiText("Text edited using %1").arg(substitute);
        statusBar()->showMessage(status, 5000);
    }

    bool saveDocument(DocumentView &view, bool saveAs)
    {
        const QString title = saveAs ? uiText("Save As…") : uiText("Save");
        const QString original = view.document().path();
        QString path = original;
        if (saveAs) {
            QFileDialog dialog(this, title, QFileInfo(original).absolutePath(), uiText("PDF documents (*.pdf)"));
            dialog.setAcceptMode(QFileDialog::AcceptSave);
            dialog.setDefaultSuffix(QStringLiteral("pdf"));
            dialog.selectFile(original);
            if (dialog.exec() != QDialog::Accepted)
                return false;
            path = dialog.selectedFiles().value(0);
            if (path.isEmpty())
                return false;
            const QFileInfo target(path);
            const QString canonical = target.canonicalFilePath();
            path = canonical.isEmpty() ? target.absoluteFilePath() : canonical;
        }

        for (int i = 0; i < tabs_->count(); ++i) {
            const auto *other = documentAt(i);
            if (other && other != &view && other->document().path().compare(path, Qt::CaseInsensitive) == 0) {
                QMessageBox::warning(this, title, uiText("This PDF is already open in another tab."));
                return false;
            }
        }

        QString error;
        if (!view.detachBeforeSave(error)) {
            QMessageBox::warning(this, title, error);
            return false;
        }
        QSaveFile output(path);
        if (!output.open(QIODevice::WriteOnly) || !view.document().saveCopy(output) || !output.commit()) {
            const QString message = uiText("Could not save the PDF.");
            QMessageBox::warning(this, title, output.error() == QFileDevice::NoError
                ? message : message + QStringLiteral("\n\n") + output.errorString());
            return false;
        }
        view.markEditsSaved(path);
        updateTabName(view);
        if (path.compare(original, Qt::CaseInsensitive) != 0)
            rememberFile(path);
        statusBar()->showMessage(uiText("Saved to %1").arg(QDir::toNativeSeparators(path)), 5000);
        return true;
    }

    void updateTabName(DocumentView &view)
    {
        const int index = tabs_->indexOf(&view);
        const QString path = view.document().path();
        QString label = QFileInfo(path).fileName();
        label.replace('&', QStringLiteral("&&"));
        if (view.hasUnsavedEdits())
            label += QStringLiteral(" *");
        if (tabs_->tabText(index) != label)
            tabs_->setTabText(index, label);
        if (tabs_->tabToolTip(index) != path)
            tabs_->setTabToolTip(index, path);
    }

    bool canCloseDocument(DocumentView &view)
    {
        if (!view.hasUnsavedEdits())
            return true;
        const auto answer = QMessageBox::question(this, uiText("Unsaved Changes"),
            uiText("Save changes to “%1” before closing?").arg(QFileInfo(view.document().path()).fileName()),
            QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel, QMessageBox::Save);
        return answer == QMessageBox::Discard || (answer == QMessageBox::Save && saveDocument(view, false));
    }

    void showAbout()
    {
        const QString name = QCoreApplication::applicationName();
        const QString email = QStringLiteral("aleks.twin@gmail.com");
        QMessageBox dialog(this);
        dialog.setWindowTitle(uiText("About %1").arg(name));
        dialog.setIconPixmap(QApplication::windowIcon().pixmap(QSize(64, 64), devicePixelRatioF()));
        dialog.setTextFormat(Qt::RichText);
        dialog.setText(QStringLiteral("<b>%1</b><br>%2").arg(name, uiText("PDF document viewer")));
        dialog.setInformativeText(QStringLiteral("%1 <a href=\"mailto:%2\">%2</a>")
                                  .arg(uiText("Contact"), email));
        dialog.setTextInteractionFlags(Qt::TextBrowserInteraction | Qt::TextSelectableByMouse);
        dialog.setStandardButtons(QMessageBox::Ok);
        dialog.exec();
    }

    template <class Widget, class Base>
    void localize(Widget *widget, void (Base::*setter)(const QString &), const char *source)
    {
        translations_.append([widget, setter, source] { (widget->*setter)(uiText(source)); });
    }

    void applyLanguage(bool russian)
    {
        if (russian) {
            const QString directory = QStringLiteral(":/translations");
            if (!qtTranslation_.isEmpty() || qtTranslation_.load(QStringLiteral("qtbase_ru"), directory))
                qApp->installTranslator(&qtTranslation_);
            if (!viewerTranslation_.isEmpty() || viewerTranslation_.load(QStringLiteral("solarpdf_ru"), directory))
                qApp->installTranslator(&viewerTranslation_);
        } else {
            qApp->removeTranslator(&viewerTranslation_);
            qApp->removeTranslator(&qtTranslation_);
        }
        for (const auto &translate : translations_)
            translate();
        inspector_->retranslate();
        welcome_->retranslate();
        tabs_->setTabText(tabs_->indexOf(welcome_), uiText("Start"));
        updateTabCloseButtons();
        sync();
        if (auto *view = current())
            view->viewport()->update();
    }

    static QStringList pdfPaths(const QMimeData *data)
    {
        QStringList paths;
        for (const auto &url : data->urls()) {
            const QString path = url.toLocalFile();
            if (path.endsWith(QStringLiteral(".pdf"), Qt::CaseInsensitive))
                paths.append(path);
        }
        return paths;
    }

    DocumentView *documentAt(int index) const
    {
        auto *widget = tabs_->widget(index);
        return widget == welcome_ ? nullptr : static_cast<DocumentView *>(widget);
    }

    DocumentView *current() const { return documentAt(tabs_->currentIndex()); }

    void openRecentFile(const QString &path)
    {
        if (!QFileInfo(path).isFile()) {
            QMessageBox::warning(this, uiText("Recent Files"),
                                 uiText("The file is currently unavailable.\n\n%1").arg(QDir::toNativeSeparators(path)));
            return;
        }
        openPath(path);
    }

    void rememberFile(const QString &path)
    {
        recentFiles_.removeIf([&path](const QString &entry) { return entry.compare(path, Qt::CaseInsensitive) == 0; });
        recentFiles_.prepend(path);
        if (recentFiles_.size() > RecentLimit)
            recentFiles_.removeLast();
        settings_.setValue("recentFiles", recentFiles_);
        refreshRecentFiles();
    }

    void clearRecentFiles()
    {
        recentFiles_.clear();
        settings_.remove("recentFiles");
        refreshRecentFiles();
    }

    void refreshRecentFiles()
    {
        recentMenu_->setEnabled(!recentFiles_.isEmpty());
        welcome_->setRecentFiles(recentFiles_);
    }

    void populateRecentMenu()
    {
        recentMenu_->clear();
        for (const auto &path : recentFiles_) {
            QString name = QFileInfo(path).fileName();
            name.replace('&', QStringLiteral("&&"));
            auto *item = recentMenu_->addAction(name, this, [this, path] { openRecentFile(path); });
            item->setToolTip(QDir::toNativeSeparators(path));
            item->setStatusTip(QDir::toNativeSeparators(path));
        }
        recentMenu_->addSeparator();
        recentMenu_->addAction(uiText("Clear List"), this, [this] { clearRecentFiles(); });
    }

    void closeTab(int index)
    {
        if (auto *view = documentAt(index); view && canCloseDocument(*view)) {
            tabs_->removeTab(index);
            delete view;
        }
    }

    void goTo(int page)
    {
        if (auto *view = current()) {
            view->setPage(page);
            sync();
        }
    }

    void step(int amount)
    {
        if (auto *view = current())
            goTo(view->page() + amount);
    }

    void moveMatch(int direction)
    {
        if (auto *view = current())
            view->navigateMatches(direction);
    }

    void syncSearch()
    {
        const QSignalBlocker blocker(searchField_);
        auto *view = current();
        const bool visible = searchOpen_ && view;
        if (view)
            view->setSearchHighlightVisible(visible);
        searchBar_->setVisible(visible);
        if (!visible)
            return;
        if (searchField_->text() != view->searchQuery())
            searchField_->setText(view->searchQuery());
        const bool ready = !view->searching() && view->matchCount() > 0;
        previousMatch_->setEnabled(ready);
        nextMatch_->setEnabled(ready);
        if (view->searching())
            searchStatus_->setText(uiText("Searching…"));
        else if (ready)
            searchStatus_->setText(uiText("%1 of %2").arg(view->matchNumber()).arg(view->matchCount()));
        else
            searchStatus_->setText(view->searchQuery().trimmed().isEmpty() ? QString() : uiText("No matches"));
    }

    void syncInspector()
    {
        auto *view = inspector_->isVisible() ? current() : nullptr;
        const int page = view ? view->page() - 1 : -1;
        if (inspectedView_ == view && inspectedPage_ == page)
            return;
        if (inspectedView_)
            inspectedView_->highlightObject({});
        inspectedView_ = view;
        inspectedPage_ = page;
        inspector_->showPage(view ? &view->document() : nullptr, page);
    }

    void sync()
    {
        auto *view = current();
        const QSignalBlocker pageBlocker(page_);
        const QSignalBlocker zoomBlocker(zoom_);
        documentBar_->setVisible(view != nullptr);
        statusBar()->setVisible(view != nullptr);
        if (view)
            view->setContinuous(continuous_);
        close_->setEnabled(view);
        copyText_->setEnabled(view && view->hasSelection());
        findText_->setEnabled(view);
        exportText_->setEnabled(view);
        recognize_->setEnabled(view);
        undoEdit_->setEnabled(view && view->canUndoEdit());
        save_->setEnabled(view && view->hasUnsavedEdits());
        saveAs_->setEnabled(view);
        if (view) {
            updateTabName(*view);
            tabs_->tabBar()->setTabTextColor(tabs_->currentIndex(),
                view->hasUnsavedEdits() ? palette().link().color() : QColor());
        }
        setWindowTitle(view ? QFileInfo(view->document().path()).fileName() + QStringLiteral("[*] — SolarPdf")
                            : QCoreApplication::applicationName() + QStringLiteral("[*]"));
        setWindowModified(view && view->hasUnsavedEdits());
        page_->setEnabled(view);
        zoom_->setEnabled(view);
        previous_->setEnabled(view && view->page() > 1);
        next_->setEnabled(view && view->page() < view->count());
        page_->setRange(1, view ? view->count() : 1);
        page_->setValue(view ? view->page() : 1);
        count_->setText(view ? uiText("  of %1  ").arg(view->count()) : QStringLiteral("        "));
        zoom_->setCurrentIndex(zoom_->findData(view ? view->zoom() : FitPage));
        statusBar()->showMessage(view ? tabs_->tabToolTip(tabs_->currentIndex()) : QString());
        syncSearch();
        syncInspector();
    }

    void configureTabClose(QToolButton &button) const
    {
        const QString label = uiText("Close Tab");
        button.setIcon(viewerIcon(ViewerIcon::Close, darkStyle_));
        button.setToolTip(label);
        button.setAccessibleName(label);
    }

    void updateTabCloseButtons()
    {
        for (int index = 0; index < tabs_->count(); ++index) {
            if (auto *button = qobject_cast<QToolButton *>(tabs_->tabBar()->tabButton(index, QTabBar::RightSide)))
                configureTabClose(*button);
        }
    }

    void applyTheme(int theme)
    {
        activeTheme_ = theme;
        const auto scheme = qApp->styleHints()->colorScheme();
        const bool systemDark = scheme == Qt::ColorScheme::Dark ||
                               (scheme == Qt::ColorScheme::Unknown && systemStartsDark_);
        darkStyle_ = theme == 2 || (theme == 0 && systemDark);
        applyViewerStyle(*this, darkStyle_);
        openAction_->setIcon(viewerIcon(ViewerIcon::Open, darkStyle_));
        previous_->setIcon(viewerIcon(ViewerIcon::Back, darkStyle_));
        next_->setIcon(viewerIcon(ViewerIcon::Forward, darkStyle_));
        findText_->setIcon(viewerIcon(ViewerIcon::Search, darkStyle_));
        inspectorAction_->setIcon(viewerIcon(ViewerIcon::Inspector, darkStyle_));
        updateTabCloseButtons();
    }

    QSettings settings_;
    QTranslator qtTranslation_;
    QTranslator viewerTranslation_;
    QList<std::function<void()>> translations_;
    static constexpr int RecentLimit = 12;
    const bool systemStartsDark_ = qApp->palette().color(QPalette::Window).lightness() < 128;
    int activeTheme_ = 0;
    bool darkStyle_ = false;
    QStringList recentFiles_;
    QMenu *recentMenu_;
    WelcomePage *welcome_;
    QToolBar *documentBar_;
    QAction *openAction_;
    QAction *inspectorAction_;
    QTabWidget *tabs_;
    QAction *close_;
    QAction *exportText_;
    QAction *recognize_;
    QAction *save_;
    QAction *saveAs_;
    QAction *undoEdit_;
    QAction *previous_;
    QAction *next_;
    QSpinBox *page_;
    QLabel *count_;
    QComboBox *zoom_;
    QAction *copyText_;
    QAction *findText_;
    QAction *previousMatch_;
    QAction *nextMatch_;
    ObjectInspector *inspector_;
    bool inspectorSized_ = false;
    QPointer<DocumentView> inspectedView_;
    int inspectedPage_ = -1;
    QToolBar *searchBar_;
    QLineEdit *searchField_;
    QLabel *searchStatus_;
    bool searchOpen_ = false;
    bool continuous_ = false;
};

struct PdfiumLibrary
{
    PdfiumLibrary() { FPDF_InitLibrary(); }
    ~PdfiumLibrary() { FPDF_DestroyLibrary(); }
};
}

int main(int argc, char *argv[])
{
    QApplication app(argc, argv);
    app.setOrganizationName(QStringLiteral("SolarPdf"));
    app.setApplicationName(QStringLiteral("SolarPdf"));
    app.setWindowIcon(QIcon(QStringLiteral(":/assets/SolarPdf.png")));
    QSettings settings;
    const QSettings previous(QStringLiteral("QtPdfViewer"), QStringLiteral("PdfViewer"));
    for (const auto *key : {"theme", "language", "continuousScroll"}) {
        if (!settings.contains(key) && previous.contains(key))
            settings.setValue(key, previous.value(key));
    }
    app.setStyle(QStringLiteral("Fusion"));
    QFont interfaceFont = app.font();
    const QStringList installed = QFontDatabase::families();
    for (const auto &family : {QStringLiteral("Segoe UI Variable Text"), QStringLiteral("Segoe UI Variable"),
                               QStringLiteral("Segoe UI")}) {
        if (installed.contains(family, Qt::CaseInsensitive)) {
            interfaceFont.setFamily(family);
            break;
        }
    }
    interfaceFont.setPointSizeF(10);
    app.setFont(interfaceFont);
    PdfiumLibrary library;
    Viewer viewer;
    viewer.show();
    for (const auto &path : app.arguments().mid(1))
        viewer.openPath(path);
    return app.exec();
}
