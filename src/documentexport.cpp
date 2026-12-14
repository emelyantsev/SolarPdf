#include "documentexport.h"
#include "pdfdocument.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QMessageBox>
#include <QProgressDialog>
#include <QSaveFile>
#include <algorithm>
#include <cmath>

namespace {
QString tr(const char *source)
{
    return QCoreApplication::translate("SolarPdf", source);
}

bool needsOcr(const QString &text)
{
    return std::none_of(text.begin(), text.end(), [](QChar character) {
        return character.isLetterOrNumber() && character.category() != QChar::Other_PrivateUse;
    });
}

bool scanPage(const PdfDocument &document, int index, const std::function<bool()> &cancelled,
              OcrResult &result, QSize &imageSize, QString &error)
{
    const QSizeF size = document.pageSize(index);
    if (size.isEmpty() || !std::isfinite(size.width()) || !std::isfinite(size.height())) {
        error = tr("Could not render the page for OCR.");
        return false;
    }
    const double scale = qMin(300.0 / 72.0, 4600.0 / qMax(size.width(), size.height()));
    imageSize = QSize(qMax(1, qRound(size.width() * scale)), qMax(1, qRound(size.height() * scale)));
    const QImage image = document.render(index, imageSize);
    if (image.isNull()) {
        error = tr("Could not render the page for OCR.");
        return false;
    }
    return recognizePage(image, qBound(1, qRound(scale * 72), 300), cancelled, result, error);
}

bool writeText(QSaveFile &output, const QString &text, bool separator, QString &error)
{
    const QByteArray utf8 = text.trimmed().toUtf8();
    if ((!separator || output.write("\n\n", 2) == 2) && output.write(utf8) == utf8.size())
        return true;
    error = output.errorString();
    return false;
}

bool processPages(PdfDocument &document, QSaveFile *textOutput, const QString &title,
                  QWidget *parent, QString &error)
{
    QProgressDialog progress(QString(), tr("Cancel"), 0, document.pageCount(), parent);
    progress.setWindowTitle(title);
    progress.setWindowModality(Qt::ApplicationModal);
    progress.setMinimumDuration(0);
    progress.show();
    const auto cancelled = [&progress] {
        QCoreApplication::processEvents();
        return progress.wasCanceled();
    };

    for (int index = 0; index < document.pageCount(); ++index) {
        progress.setLabelText(tr("Processing page %1 of %2…").arg(index + 1).arg(document.pageCount()));
        progress.setValue(index);
        if (cancelled())
            return false;
        QString text;
        if (!document.extractText(index, text)) {
            error = tr("Could not read the text on page %1.").arg(index + 1);
            return false;
        }
        if (needsOcr(text)) {
            OcrResult result;
            QSize imageSize;
            if (!scanPage(document, index, cancelled, result, imageSize, error)) {
                if (!error.isEmpty())
                    error = tr("Page %1").arg(index + 1) + QStringLiteral("\n\n") + error;
                return false;
            }
            text = result.text;
            if (!textOutput && !document.addTextLayer(index, imageSize, result.words)) {
                error = tr("Could not add the invisible text layer on page %1.").arg(index + 1);
                return false;
            }
        }
        if (textOutput && !writeText(*textOutput, text, index != 0, error))
            return false;
    }

    if (cancelled())
        return false;
    if (textOutput && !textOutput->commit()) {
        error = textOutput->errorString();
        return false;
    }
    progress.setValue(document.pageCount());
    return true;
}
}

void exportText(const PdfDocument &source, QWidget *parent)
{
    const QString title = tr("Export Text to TXT…");
    const QFileInfo sourceFile(source.path());
    const QString suggested = sourceFile.absolutePath() + '/' + sourceFile.completeBaseName() + QStringLiteral(".txt");
    QFileDialog dialog(parent, title, sourceFile.absolutePath(), tr("Text files (*.txt)"));
    dialog.setAcceptMode(QFileDialog::AcceptSave);
    dialog.setDefaultSuffix(QStringLiteral("txt"));
    dialog.selectFile(suggested);
    if (dialog.exec() != QDialog::Accepted)
        return;
    const QString path = dialog.selectedFiles().value(0);
    if (path.isEmpty())
        return;
    const QFileInfo target(path);
    if (target.absoluteFilePath().compare(sourceFile.absoluteFilePath(), Qt::CaseInsensitive) == 0 ||
        (target.exists() && target.canonicalFilePath().compare(sourceFile.canonicalFilePath(), Qt::CaseInsensitive) == 0)) {
        QMessageBox::warning(parent, title, tr("Choose a different name to preserve the original PDF."));
        return;
    }

    QString error;
    // PDFium works on a separate handle so the open tab keeps showing the original document.
    auto copy = source.reopen(error);
    if (!copy) {
        QMessageBox::warning(parent, title, error);
        return;
    }

    QSaveFile output(path);
    if (!output.open(QIODevice::WriteOnly)) {
        QMessageBox::warning(parent, title, output.errorString());
        return;
    }
    if (processPages(*copy, &output, title, parent, error))
        QMessageBox::information(parent, title, tr("Saved to %1").arg(QDir::toNativeSeparators(path)));
    else if (!error.isEmpty())
        QMessageBox::warning(parent, title, error);
}


std::unique_ptr<PdfDocument> recognizeDocumentText(const PdfDocument &source, QWidget *parent)
{
    const QString title = tr("Recognize Text (OCR)…");
    QString error;
    auto copy = source.reopen(error);
    if (!copy || !processPages(*copy, nullptr, title, parent, error)) {
        if (!error.isEmpty())
            QMessageBox::warning(parent, title, error);
        return {};
    }
    if (!copy->hasModifiedContents()) {
        QMessageBox::information(parent, title, tr("No new text was found."));
        return {};
    }
    return copy;
}

