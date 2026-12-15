#include "ocr.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QProcess>
#ifdef Q_OS_WIN
#include <windows.h>
#endif

bool recognizePage(const QImage &image, int dpi, const std::function<bool()> &cancelled,
                   OcrResult &result, QString &error)
{
    const auto tr = [](const char *source) { return QCoreApplication::translate("SolarPdf", source); };
    const auto appDir = QCoreApplication::applicationDirPath();
    const auto localData = appDir + QStringLiteral("/tessdata");
    const QString defaultData = QFileInfo(localData).isDir() ? localData : QStringLiteral(SOLARPDF_TESSDATA_DIR);
    const QString data = qEnvironmentVariable("TESSDATA_PREFIX", defaultData);
    if (!data.isEmpty() && (!QFileInfo::exists(data + QStringLiteral("/eng.traineddata")) ||
                           !QFileInfo::exists(data + QStringLiteral("/rus.traineddata")))) {
        error = tr("Tesseract language data for English and Russian was not found.");
        return false;
    }

    const QImage gray = image.convertToFormat(QImage::Format_Grayscale8);
    if (gray.isNull()) {
        error = tr("Could not prepare the page image for OCR.");
        return false;
    }
    QProcess worker;
    const QString workerPath = appDir + QStringLiteral("/" SOLARPDF_OCR_HELPER);
#ifdef Q_OS_WIN
    worker.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments *arguments) {
        arguments->flags |= CREATE_NO_WINDOW;
    });
#endif
    worker.start(workerPath,
                 {QString::number(gray.width()), QString::number(gray.height()),
                  QString::number(gray.bytesPerLine()), QString::number(dpi), data});
    if (!worker.waitForStarted(5000)) {
        error = tr("Could not start the Tesseract OCR helper.");
        return false;
    }
    QElapsedTimer timer;
    timer.start();
    worker.write(reinterpret_cast<const char *>(gray.constBits()), gray.sizeInBytes());
    worker.closeWriteChannel();
    while (worker.state() != QProcess::NotRunning) {
        worker.waitForFinished(50);
        if (cancelled() || timer.elapsed() > 300000) {
            worker.kill();
            worker.waitForFinished(2000);
            if (!cancelled())
                error = tr("Tesseract exceeded the time limit for this page.");
            return false;
        }
    }
    const QByteArray output = worker.readAllStandardOutput();
    if (worker.exitStatus() != QProcess::NormalExit || worker.exitCode() != 0 || output.isEmpty()) {
        error = worker.exitCode() == 3 ? tr("Tesseract language data for English and Russian was not found.")
                                       : tr("Tesseract could not recognize the page.");
        const QString details = QString::fromUtf8(worker.readAllStandardError()).trimmed();
        if (!details.isEmpty())
            error += QStringLiteral("\n\n") + details;
        return false;
    }

    const auto lines = output.split('\n');
    result.text = QString::fromUtf8(QByteArray::fromHex(lines.first().trimmed()));
    for (qsizetype index = 1; index < lines.size(); ++index) {
        const auto fields = lines[index].trimmed().split(' ');
        if (fields.size() != 5)
            continue;
        const int left = fields[0].toInt(), top = fields[1].toInt();
        const int right = fields[2].toInt(), bottom = fields[3].toInt();
        const QString word = QString::fromUtf8(QByteArray::fromHex(fields[4]));
        if (left >= 0 && top >= 0 && right <= gray.width() && bottom <= gray.height() &&
            right > left && bottom > top && !word.isEmpty()) {
            result.words.append({QRect(left, top, right - left, bottom - top), word});
        }
    }
    return true;
}

