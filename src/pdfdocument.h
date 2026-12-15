#pragma once

#include "ocr.h"
#include <QColor>
#include <QFile>
#include <QImage>
#include <QSizeF>
#include <QRectF>
#include <QPolygonF>
#include <QTemporaryFile>
#include <optional>
#include <memory>
#include <fpdfview.h>

enum class PdfObjectKind { Unknown, Text, Path, Image, Shading, Form, Annotation };

struct PdfPageObject {
    PdfObjectKind kind = PdfObjectKind::Unknown;
    QPolygonF outline;  // Coordinates relative to the displayed page, including its rotation.
    QSize pixels;
    bool invisibleText = false;
    int pageObjectIndex = -1;
    QList<PdfPageObject> children;
};

struct PdfTextInfo {
    QString text;
    QString fontName;
    double pointSize = 0;
    bool invisible = false;
    QColor color;
};

struct PdfTextStyle {
    QString family;
    double pointSize = 0;
    bool bold = false;
    bool italic = false;
    QColor color;
};

struct PdfTextRange {
    int start;
    int count;
};

class PdfTextPage
{
public:
    ~PdfTextPage();
    PdfTextPage(const PdfTextPage &) = delete;
    PdfTextPage &operator=(const PdfTextPage &) = delete;

    int characterCount() const;
    int characterAt(QPoint point, const QSize &size, bool snap) const;
    QList<QRect> rectangles(PdfTextRange range, const QSize &size) const;
    QList<PdfTextRange> find(const QString &query) const;
    QString text(PdfTextRange range) const;

private:
    friend class PdfDocument;
    PdfTextPage(FPDF_DOCUMENT document, int index);
    QRect toDevice(const QRectF &bounds, const QSize &size) const;
    FPDF_PAGE page_;
    FPDF_TEXTPAGE text_;
};

class PdfDocument
{
public:
    static std::unique_ptr<PdfDocument> open(const QString &path, const QByteArray &password,
                                             bool &passwordRequired, QString &error);
    ~PdfDocument();

    std::unique_ptr<PdfDocument> reopen(QString &error) const;
    QString path() const { return sourcePath_; }
    void setPath(const QString &path) { sourcePath_ = path; }
    bool detachBacking(QString &error);
    bool hasModifiedContents() const { return modified_; }
    int pageCount() const;
    bool extractText(int index, QString &text) const;
    std::unique_ptr<PdfTextPage> openTextPage(int index) const;
    bool addTextLayer(int index, const QSize &imageSize, const QList<OcrWord> &words);
    bool saveCopy(QIODevice &output) const;
    QSizeF pageSize(int index) const;
    QList<PdfPageObject> pageObjects(int index) const;
    std::optional<PdfTextInfo> textObject(int pageIndex, int objectIndex) const;
    bool changeTextObject(int pageIndex, int objectIndex, const std::optional<QString> &replacement,
                          QString &substituteFamily, QString &error, const PdfTextStyle &style = {});
    bool addTextObject(int pageIndex, QPointF position, const QString &text, const PdfTextStyle &style,
                       QString &error, QRectF fitRegion = {});
    bool moveTextObject(int pageIndex, int index, QPointF delta, QString &error);
    bool replaceScanText(int pageIndex, const QRectF &region, const QString &text,
                         const PdfTextStyle &style, QString &error);
    QImage render(int index, const QSize &pixelSize) const;

private:
    explicit PdfDocument(const QString &path) : sourcePath_(path), file_(std::make_unique<QFile>(path)) {}
    static int readBlock(void *context, unsigned long offset, unsigned char *buffer,
                         unsigned long count);
    QString sourcePath_;
    std::shared_ptr<QTemporaryFile> temporary_;
    std::unique_ptr<QFile> file_;
    QByteArray password_;
    bool modified_ = false;
    FPDF_FILEACCESS access_{};
    FPDF_DOCUMENT document_ = nullptr;
    FPDF_FONT ocrFont_ = nullptr;
};
