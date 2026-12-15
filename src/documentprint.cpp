#include "documentprint.h"
#include "pdfdocument.h"

#include <QCoreApplication>
#include <QFileInfo>
#include <QMessageBox>
#include <QPageRanges>
#include <QPainter>
#include <QPrintDialog>
#include <QPrinter>
#include <QPrinterInfo>
#include <QProgressDialog>
#include <algorithm>
#include <cmath>
#include <limits>

namespace {
QString label(const char *source)
{
    return QCoreApplication::translate("SolarPdf", source);
}

QList<int> selectedPages(const QPrinter &printer, int count, int currentPage)
{
    QList<int> pages;
    if (printer.printRange() == QPrinter::CurrentPage) {
        pages.append(qBound(1, currentPage, count));
    } else if (printer.printRange() == QPrinter::PageRange) {
        const auto ranges = printer.pageRanges();
        if (!ranges.isEmpty()) {
            for (const auto &range : ranges.toRangeList()) {
                for (int page = qMax(1, range.from); page <= qMin(count, range.to); ++page)
                    pages.append(page);
            }
        } else {
            const int first = printer.fromPage() > 0 ? printer.fromPage() : 1;
            const int last = printer.toPage() > 0 ? qMin(count, printer.toPage()) : count;
            for (int page = first; page <= last; ++page)
                pages.append(page);
        }
    } else {
        for (int page = 1; page <= count; ++page)
            pages.append(page);
    }
    if (printer.pageOrder() == QPrinter::LastPageFirst)
        std::reverse(pages.begin(), pages.end());
    return pages;
}

bool drawPage(QPainter &painter, const QPrinter &printer, const PdfDocument &document, int page)
{
    const QSizeF source = document.pageSize(page - 1);
    const QSizeF printable = printer.pageLayout().paintRectPixels(printer.resolution()).size();
    if (source.isEmpty() || printable.isEmpty() || !std::isfinite(source.width()) || !std::isfinite(source.height()))
        return false;

    // The painter origin is the printable area's top-left in standard page mode.
    const QSizeF fit = source.scaled(printable, Qt::KeepAspectRatio);
    const double rasterScale = std::min({1.0, 300.0 / qMax(1, printer.resolution()),
                                    6000.0 / qMax(fit.width(), fit.height())});
    const QSize pixels(qMax(1, qRound(fit.width() * rasterScale)), qMax(1, qRound(fit.height() * rasterScale)));
    QImage bitmap = document.render(page - 1, pixels);
    if (bitmap.isNull())
        return false;
    if (printer.colorMode() == QPrinter::GrayScale)
        bitmap = std::move(bitmap).convertToFormat(QImage::Format_Grayscale8);
    if (bitmap.isNull())
        return false;
    painter.drawImage(QRectF(QPointF((printable.width() - fit.width()) / 2,
                                     (printable.height() - fit.height()) / 2), fit), bitmap);
    return true;
}

bool runPrintJob(QPrinter &printer, const PdfDocument &document, const QList<int> &pages,
                 QProgressDialog &progress, QString &error)
{
    const int copies = printer.supportsMultipleCopies() ? 1 : qMax(1, printer.copyCount());
    const bool collated = printer.collateCopies();
    if (copies > 1)
        printer.setCopyCount(1);
    const qint64 total = qint64(pages.size()) * copies;
    const bool showCount = total <= std::numeric_limits<int>::max();
    progress.setRange(0, showCount ? int(total) : 0);
    progress.setValue(0);
    QCoreApplication::processEvents();
    if (progress.wasCanceled())
        return false;

    QPainter painter;
    if (!painter.begin(&printer)) {
        error = label("Could not start the print job.");
        return false;
    }
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    for (qint64 i = 0; i < total; ++i) {
        const int page = pages[collated ? i % pages.size() : i / copies];
        progress.setLabelText(label("Printing page %1…").arg(page));
        if (showCount)
            progress.setValue(int(i));
        QCoreApplication::processEvents();
        if (progress.wasCanceled()) {
            printer.abort();
            painter.end();
            return false;
        }
        if ((i > 0 && !printer.newPage()) || !drawPage(painter, printer, document, page)) {
            printer.abort();
            painter.end();
            error = label("Could not print page %1.").arg(page);
            return false;
        }
    }
    if (!painter.end() || printer.printerState() == QPrinter::Error) {
        error = label("Could not finish the print job.");
        return false;
    }
    if (showCount)
        progress.setValue(int(total));
    return true;
}
}

void printDocument(const PdfDocument &document, int currentPage, QWidget *parent)
{
    const QString title = label("Print…");
#ifndef Q_OS_LINUX
    if (QPrinterInfo::availablePrinterNames().isEmpty()) {
        QMessageBox::warning(parent, title, label("No printers are available."));
        return;
    }
#endif
    QPrinter printer(QPrinter::HighResolution);
    printer.setDocName(QFileInfo(document.path()).fileName());
    const QSizeF pageSize = document.pageSize(qBound(1, currentPage, document.pageCount()) - 1);
    if (pageSize.width() > pageSize.height())
        printer.setPageOrientation(QPageLayout::Landscape);
    QPrintDialog dialog(&printer, parent);
    dialog.setMinMax(1, document.pageCount());
    dialog.setOption(QAbstractPrintDialog::PrintPageRange);
    dialog.setOption(QAbstractPrintDialog::PrintCurrentPage);
#ifdef Q_OS_LINUX
    // Qt can generate a PDF without a CUPS printer queue.
    dialog.setOption(QAbstractPrintDialog::PrintToFile);
#endif
    if (dialog.exec() != QDialog::Accepted)
        return;

    const auto pages = selectedPages(printer, document.pageCount(), currentPage);
    if (pages.isEmpty()) {
        QMessageBox::warning(parent, title, label("No pages were selected for printing."));
        return;
    }
    printer.setFullPage(false);
    QString error;
    {
        QProgressDialog progress(QString(), label("Cancel"), 0, 0, parent);
        progress.setWindowTitle(title);
        progress.setWindowModality(Qt::ApplicationModal);
        progress.setMinimumDuration(500);
        runPrintJob(printer, document, pages, progress, error);
    }
    if (!error.isEmpty())
        QMessageBox::warning(parent, title, error);
}
