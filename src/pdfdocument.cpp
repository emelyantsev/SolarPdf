#include "pdfdocument.h"
#include "platformfont.h"
#include <QRawFont>

#include <QCoreApplication>
#include <limits>
#include <algorithm>
#include <cmath>
#include <vector>
#include <fpdf_edit.h>
#include <fpdf_annot.h>
#include <fpdf_save.h>
#include <fpdf_text.h>

namespace {
using Page = std::unique_ptr<std::remove_pointer_t<FPDF_PAGE>, decltype(&FPDF_ClosePage)>;

using PageObject = std::unique_ptr<std::remove_pointer_t<FPDF_PAGEOBJECT>, decltype(&FPDFPageObj_Destroy)>;

PdfObjectKind objectKind(int type)
{
    switch (type) {
    case FPDF_PAGEOBJ_TEXT: return PdfObjectKind::Text;
    case FPDF_PAGEOBJ_PATH: return PdfObjectKind::Path;
    case FPDF_PAGEOBJ_IMAGE: return PdfObjectKind::Image;
    case FPDF_PAGEOBJ_SHADING: return PdfObjectKind::Shading;
    case FPDF_PAGEOBJ_FORM: return PdfObjectKind::Form;
    default: return PdfObjectKind::Unknown;
    }
}

QPolygonF pageOutline(FPDF_PAGE page, const QPolygonF &points, const QTransform &parentTransform)
{
    constexpr int units = 65536;
    QPolygonF outline;
    for (const QPointF &point : points) {
        const QPointF absolute = parentTransform.map(point);
        int x, y;
        if (!std::isfinite(absolute.x()) || !std::isfinite(absolute.y()) ||
            !FPDF_PageToDevice(page, 0, 0, units, units, 0, absolute.x(), absolute.y(), &x, &y))
            return {};
        outline.append(QPointF(x / double(units), y / double(units)));
    }
    return outline;
}

QPolygonF rectangleOutline(float left, float bottom, float right, float top)
{
    return {{left, bottom}, {right, bottom}, {right, top}, {left, top}};
}

QPolygonF objectOutline(FPDF_PAGEOBJECT object, PdfObjectKind kind)
{
    FS_QUADPOINTSF quad;
    if ((kind == PdfObjectKind::Text || kind == PdfObjectKind::Image) &&
        FPDFPageObj_GetRotatedBounds(object, &quad))
        return {{quad.x1, quad.y1}, {quad.x2, quad.y2}, {quad.x3, quad.y3}, {quad.x4, quad.y4}};
    float left, bottom, right, top;
    if (FPDFPageObj_GetBounds(object, &left, &bottom, &right, &top))
        return rectangleOutline(left, bottom, right, top);
    return {};
}

PdfPageObject inspectObject(FPDF_PAGE page, FPDF_PAGEOBJECT object, const QTransform &parentTransform)
{
    PdfPageObject result;
    result.kind = objectKind(FPDFPageObj_GetType(object));
    result.outline = pageOutline(page, objectOutline(object, result.kind), parentTransform);
    if (result.kind == PdfObjectKind::Image) {
        unsigned int width, height;
        if (FPDFImageObj_GetImagePixelSize(object, &width, &height) &&
            width <= std::numeric_limits<int>::max() && height <= std::numeric_limits<int>::max())
            result.pixels = QSize(int(width), int(height));
    } else if (result.kind == PdfObjectKind::Text) {
        const auto mode = FPDFTextObj_GetTextRenderMode(object);
        result.invisibleText = mode == FPDF_TEXTRENDERMODE_INVISIBLE || mode == FPDF_TEXTRENDERMODE_CLIP;
    } else if (result.kind == PdfObjectKind::Form) {
        FS_MATRIX matrix;
        if (!FPDFPageObj_GetMatrix(object, &matrix))
            return result;
        // The child bounds already contain the child's own transform. Apply only its ancestors.
        const QTransform childTransform = QTransform(matrix.a, matrix.b, matrix.c, matrix.d, matrix.e, matrix.f)
                                        * parentTransform;
        const int count = FPDFFormObj_CountObjects(object);
        for (int i = 0; i < count; ++i) {
            if (auto child = FPDFFormObj_GetObject(object, i))
                result.children.append(inspectObject(page, child, childTransform));
        }
    }
    return result;
}

struct CopyWriter : FPDF_FILEWRITE {
    explicit CopyWriter(QIODevice &output) : FPDF_FILEWRITE{1, &write}, output(output) {}
    static int write(FPDF_FILEWRITE *writer, const void *data, unsigned long size)
    {
        return static_cast<CopyWriter *>(writer)->output.write(static_cast<const char *>(data), size) == size;
    }
    QIODevice &output;
};
}

std::unique_ptr<PdfDocument> PdfDocument::open(const QString &path, const QByteArray &password,
                                               bool &passwordRequired, QString &error)
{
    passwordRequired = false;
    auto pdf = std::unique_ptr<PdfDocument>(new PdfDocument(path));
    if (!pdf->file_->open(QIODevice::ReadOnly)) {
        error = pdf->file_->errorString();
        return {};
    }
    const auto length = pdf->file_->size();
    if (length <= 0 || length > std::numeric_limits<unsigned long>::max()) {
        error = QCoreApplication::translate("SolarPdf", "The file is empty or exceeds the size limit.");
        return {};
    }
    pdf->access_.m_FileLen = static_cast<unsigned long>(length);
    pdf->access_.m_GetBlock = &PdfDocument::readBlock;
    pdf->access_.m_Param = pdf.get();
    pdf->document_ = FPDF_LoadCustomDocument(&pdf->access_, password.constData());
    if (!pdf->document_) {
        passwordRequired = FPDF_GetLastError() == FPDF_ERR_PASSWORD;
        error = QCoreApplication::translate("SolarPdf", "Could not read the PDF. The file may be damaged or use an unsupported format.");
        return {};
    }
    if (pdf->pageCount() < 1) {
        error = QCoreApplication::translate("SolarPdf", "The document has no pages.");
        return {};
    }
    pdf->password_ = password;
    return pdf;
}

PdfDocument::~PdfDocument()
{
    if (ocrFont_)
        FPDFFont_Close(ocrFont_);
    if (document_)
        FPDF_CloseDocument(document_);
}

int PdfDocument::readBlock(void *context, unsigned long offset, unsigned char *buffer,
                           unsigned long count)
{
    auto &file = *static_cast<PdfDocument *>(context)->file_;
    return file.seek(offset) && file.read(reinterpret_cast<char *>(buffer), count) == count;
}

int PdfDocument::pageCount() const
{
    return FPDF_GetPageCount(document_);
}

QSizeF PdfDocument::pageSize(int index) const
{
    FS_SIZEF size{};
    if (!FPDF_GetPageSizeByIndexF(document_, index, &size))
        return {};
    return {size.width, size.height};
}

QImage PdfDocument::render(int index, const QSize &pixelSize) const
{
    QImage image(pixelSize, QImage::Format_RGB32);
    if (image.isNull())
        return {};
    auto page = FPDF_LoadPage(document_, index);
    if (!page)
        return {};
    auto bitmap = FPDFBitmap_CreateEx(image.width(), image.height(), FPDFBitmap_BGRx,
                                      image.bits(), static_cast<int>(image.bytesPerLine()));
    if (!bitmap) {
        FPDF_ClosePage(page);
        return {};
    }
    image.fill(Qt::white);
    FPDF_RenderPageBitmap(bitmap, page, 0, 0, image.width(), image.height(), 0, FPDF_ANNOT);
    FPDFBitmap_Destroy(bitmap);
    FPDF_ClosePage(page);
    return image;
}

std::unique_ptr<PdfDocument> PdfDocument::reopen(QString &error) const
{
    auto backing = temporary_;
    QString backingPath = file_->fileName();
    if (modified_) {
        backing = std::make_shared<QTemporaryFile>();
        if (!backing->open()) {
            error = backing->errorString();
            return {};
        }
        if (!saveCopy(*backing) || !backing->flush()) {
            error = QCoreApplication::translate("SolarPdf", "Could not prepare a working copy of the PDF.");
            return {};
        }
        backingPath = backing->fileName();
        backing->close();
    }
    bool passwordRequired = false;
    auto copy = open(backingPath, password_, passwordRequired, error);
    if (copy) {
        copy->sourcePath_ = sourcePath_;
        copy->temporary_ = std::move(backing);
    }
    return copy;
}

bool PdfDocument::detachBacking(QString &error)
{
    if (temporary_)
        return true;
    auto backing = std::make_shared<QTemporaryFile>();
    if (!backing->open() || !file_->seek(0)) {
        error = backing->isOpen() ? file_->errorString() : backing->errorString();
        return false;
    }
    while (!file_->atEnd()) {
        const auto chunk = file_->read(1024 * 1024);
        if (chunk.isEmpty() || backing->write(chunk) != chunk.size()) {
            error = chunk.isEmpty() ? file_->errorString() : backing->errorString();
            return false;
        }
    }
    if (!backing->flush()) {
        error = backing->errorString();
        return false;
    }
    const QString path = backing->fileName();
    backing->close();
    auto file = std::make_unique<QFile>(path);
    if (!file->open(QIODevice::ReadOnly)) {
        error = file->errorString();
        return false;
    }
    // PDFium's read callback keeps the same document and offsets, but now reads the snapshot.
    file_ = std::move(file);
    temporary_ = std::move(backing);
    return true;
}

bool PdfDocument::extractText(int index, QString &text) const
{
    const auto content = openTextPage(index);
    if (content->characterCount() < 0)
        return false;
    text = content->text({0, content->characterCount()});
    return true;
}

bool PdfDocument::addTextLayer(int index, const QSize &imageSize, const QList<OcrWord> &words)
{
    if (words.isEmpty())
        return true;
    const Page page(FPDF_LoadPage(document_, index), &FPDF_ClosePage);
    if (!page)
        return false;

    // The selected OCR languages use Latin and Cyrillic.
    if (!ocrFont_) {
        for (const auto &family : fallbackFontFamilies(FontFamily::Sans)) {
            const QByteArray data = systemFontData(family, false, false, FontFamily::Sans);
            if (data.isEmpty())
                continue;
            const QRawFont raw(data, 16, QFont::PreferNoHinting);
            if (!raw.isValid() || !raw.supportsCharacter('A') || !raw.supportsCharacter(U'Я'))
                continue;
            ocrFont_ = FPDFText_LoadFont(document_, reinterpret_cast<const uint8_t *>(data.constData()),
                                         data.size(), FPDF_FONT_TRUETYPE, true);
            if (ocrFont_)
                break;
        }
        if (!ocrFont_)
            return false;
    }

    const auto map = [&](int x, int y, double &pdfX, double &pdfY) {
        return FPDF_DeviceToPage(page.get(), 0, 0, imageSize.width(), imageSize.height(),
                                 0, x, y, &pdfX, &pdfY);
    };
    bool inserted = false;
    for (const auto &word : words) {
        // Tesseract can emit a whitespace-only word with a nonempty image box.
        const QString text = word.text.trimmed();
        if (text.isEmpty())
            continue;
        PageObject object(FPDFPageObj_CreateTextObj(document_, ocrFont_, 12), &FPDFPageObj_Destroy);
        if (!object || !FPDFText_SetText(object.get(), text.utf16()) ||
            !FPDFTextObj_SetTextRenderMode(object.get(), FPDF_TEXTRENDERMODE_INVISIBLE))
            return false;
        float left, bottom, right, top;
        if (!FPDFPageObj_GetBounds(object.get(), &left, &bottom, &right, &top) ||
            right <= left || top <= bottom)
            return false;
        const auto &rect = word.pixels;
        double x, y, rightX, rightY, topX, topY;
        if (!map(rect.x(), rect.y() + rect.height(), x, y) ||
            !map(rect.x() + rect.width(), rect.y() + rect.height(), rightX, rightY) ||
            !map(rect.x(), rect.y(), topX, topY))
            return false;
        const double a = (rightX - x) / (right - left);
        const double b = (rightY - y) / (right - left);
        const double c = (topX - x) / (top - bottom);
        const double d = (topY - y) / (top - bottom);
        FPDFPageObj_Transform(object.get(), a, b, c, d, x - a * left - c * bottom, y - b * left - d * bottom);
        if (!FPDFPage_InsertObject(page.get(), object.release()))
            return false;
        inserted = true;
    }
    if (inserted && !FPDFPage_GenerateContent(page.get()))
        return false;
    modified_ |= inserted;
    return true;
}

bool PdfDocument::saveCopy(QIODevice &output) const
{
    if (!modified_) {
        QFile original(file_->fileName());
        if (!original.open(QIODevice::ReadOnly))
            return false;
        while (!original.atEnd()) {
            const auto block = original.read(1024 * 1024);
            if (block.isEmpty() || output.write(block) != block.size())
                return false;
        }
        return true;
    }
    CopyWriter writer(output);
    return FPDF_SaveAsCopy(document_, &writer, FPDF_NO_INCREMENTAL);
}


std::unique_ptr<PdfTextPage> PdfDocument::openTextPage(int index) const
{
    return std::unique_ptr<PdfTextPage>(new PdfTextPage(document_, index));
}

PdfTextPage::PdfTextPage(FPDF_DOCUMENT document, int index)
    : page_(FPDF_LoadPage(document, index)), text_(page_ ? FPDFText_LoadPage(page_) : nullptr)
{
}

PdfTextPage::~PdfTextPage()
{
    if (text_)
        FPDFText_ClosePage(text_);
    if (page_)
        FPDF_ClosePage(page_);
}

int PdfTextPage::characterCount() const
{
    return text_ ? FPDFText_CountChars(text_) : -1;
}

QString PdfTextPage::text(PdfTextRange range) const
{
    if (!text_ || range.count <= 0)
        return {};
    std::vector<unsigned short> units(size_t(range.count) * 2 + 1);
    const int length = FPDFText_GetText(text_, range.start, range.count, units.data());
    return length > 0 ? QString::fromUtf16(reinterpret_cast<const char16_t *>(units.data()), length - 1)
                      : QString();
}

int PdfTextPage::characterAt(QPoint point, const QSize &size, bool snap) const
{
    if (!text_)
        return -1;
    const auto toPage = [&](QPoint device, double &x, double &y) {
        return FPDF_DeviceToPage(page_, 0, 0, size.width(), size.height(), 0, device.x(), device.y(), &x, &y);
    };
    double x, y, edgeX, edgeY;
    if (!toPage(point, x, y) || !toPage(point + QPoint(4, 4), edgeX, edgeY))
        return -1;
    int index = FPDFText_GetCharIndexAtPos(text_, x, y, 0, 0);
    if (index < 0)
        index = FPDFText_GetCharIndexAtPos(text_, x, y, std::abs(edgeX - x), std::abs(edgeY - y));
    if (index >= 0 || !snap)
        return index;

    // Prefer the nearest visual line when the pointer moves into whitespace.
    double closest = std::numeric_limits<double>::max();
    const int count = characterCount();
    const QRect clip(QPoint(0, 0), size);
    for (int i = 0; i < count; ++i) {
        double left, right, bottom, top;
        if (!FPDFText_GetCharBox(text_, i, &left, &right, &bottom, &top) || left >= right || bottom >= top)
            continue;
        const auto box = toDevice(QRectF(QPointF(left, bottom), QPointF(right, top)), size);
        if (!box.intersects(clip))
            continue;
        const double dx = std::max({0, box.left() - point.x(), point.x() - box.right()});
        const double dy = std::max({0, box.top() - point.y(), point.y() - box.bottom()});
        const double distance = dy * (size.width() + 1.0) + dx;
        if (distance < closest) {
            index = i;
            closest = distance;
        }
    }
    return index;
}

QRect PdfTextPage::toDevice(const QRectF &bounds, const QSize &size) const
{
    int x1, y1, x2, y2;
    if (!FPDF_PageToDevice(page_, 0, 0, size.width(), size.height(), 0,
                           bounds.left(), bounds.top(), &x1, &y1) ||
        !FPDF_PageToDevice(page_, 0, 0, size.width(), size.height(), 0,
                           bounds.right(), bounds.bottom(), &x2, &y2))
        return {};
    return QRect(QPoint(x1, y1), QPoint(x2, y2)).normalized();
}

QList<QRect> PdfTextPage::rectangles(PdfTextRange range, const QSize &size) const
{
    QList<QRect> boxes;
    if (!text_ || range.count == 0)
        return boxes;
    const int count = FPDFText_CountRects(text_, range.start, range.count);
    const QRect clip(QPoint(0, 0), size);
    for (int i = 0; i < count; ++i) {
        double left, top, right, bottom;
        if (FPDFText_GetRect(text_, i, &left, &top, &right, &bottom) && left < right && bottom < top) {
            const QRect box = toDevice(QRectF(QPointF(left, bottom), QPointF(right, top)), size).intersected(clip);
            if (!box.isEmpty())
                boxes.append(box);
        }
    }
    return boxes;
}

QList<PdfTextRange> PdfTextPage::find(const QString &query) const
{
    QList<PdfTextRange> matches;
    const QString needle = query.simplified();
    const int count = characterCount();
    if (count <= 0 || needle.isEmpty())
        return matches;

    // Keep PDF character indexes while normalizing line breaks and matching Cyrillic case.
    QString haystack;
    QList<int> characterIndexes;
    haystack.reserve(count);
    characterIndexes.reserve(count);
    for (int i = 0; i < count; ++i) {
        const char32_t codepoint = FPDFText_GetUnicode(text_, i);
        if (!codepoint || codepoint > 0x10ffff)
            continue;
        if (QChar::isSpace(codepoint)) {
            if (haystack.isEmpty() || haystack.back() == QChar(' '))
                continue;
            haystack += QChar(' ');
        } else if (QChar::requiresSurrogates(codepoint)) {
            haystack += QChar(QChar::highSurrogate(codepoint));
            characterIndexes.append(i);
            haystack += QChar(QChar::lowSurrogate(codepoint));
        } else {
            haystack += QChar(codepoint);
        }
        characterIndexes.append(i);
    }
    for (qsizetype offset = 0; (offset = haystack.indexOf(needle, offset, Qt::CaseInsensitive)) >= 0;
         offset += needle.size()) {
        const int first = characterIndexes[offset];
        const int last = characterIndexes[offset + needle.size() - 1];
        matches.append({first, last - first + 1});
    }
    return matches;
}


QList<PdfPageObject> PdfDocument::pageObjects(int index) const
{
    QList<PdfPageObject> objects;
    const Page page(FPDF_LoadPage(document_, index), &FPDF_ClosePage);
    if (!page)
        return objects;
    const int count = FPDFPage_CountObjects(page.get());
    for (int i = 0; i < count; ++i) {
        if (auto object = FPDFPage_GetObject(page.get(), i)) {
            auto entry = inspectObject(page.get(), object, QTransform());
            entry.pageObjectIndex = i;
            objects.append(std::move(entry));
        }
    }

    using Annotation = std::unique_ptr<std::remove_pointer_t<FPDF_ANNOTATION>, decltype(&FPDFPage_CloseAnnot)>;
    const int annotationCount = FPDFPage_GetAnnotCount(page.get());
    for (int i = 0; i < annotationCount; ++i) {
        const Annotation annotation(FPDFPage_GetAnnot(page.get(), i), &FPDFPage_CloseAnnot);
        if (annotation) {
            PdfPageObject entry;
            entry.kind = PdfObjectKind::Annotation;
            FS_RECTF rect;
            if (FPDFAnnot_GetRect(annotation.get(), &rect))
                entry.outline = pageOutline(page.get(), rectangleOutline(rect.left, rect.bottom, rect.right, rect.top),
                                            QTransform());
            objects.append(std::move(entry));
        }
    }
    return objects;
}

