#include "pdfdocument.h"
#include "platformfont.h"

#include <QCoreApplication>
#include <QRawFont>
#include <algorithm>
#include <cmath>
#include <fpdf_edit.h>
#include <fpdf_text.h>
#include <fpdf_transformpage.h>

namespace {
using Page = std::unique_ptr<std::remove_pointer_t<FPDF_PAGE>, decltype(&FPDF_ClosePage)>;
using TextPage = std::unique_ptr<std::remove_pointer_t<FPDF_TEXTPAGE>, decltype(&FPDFText_ClosePage)>;
using TextObject = std::unique_ptr<std::remove_pointer_t<FPDF_PAGEOBJECT>, decltype(&FPDFPageObj_Destroy)>;
using Font = std::unique_ptr<std::remove_pointer_t<FPDF_FONT>, decltype(&FPDFFont_Close)>;

constexpr int MaxFontBytes = 24 * 1024 * 1024;

QString message(const char *source)
{
    return QCoreApplication::translate("SolarPdf", source);
}

FPDF_PAGEOBJECT getTextObject(FPDF_PAGE page, int index)
{
    if (!page || index < 0 || index >= FPDFPage_CountObjects(page))
        return nullptr;
    auto object = FPDFPage_GetObject(page, index);
    return FPDFPageObj_GetType(object) == FPDF_PAGEOBJ_TEXT ? object : nullptr;
}

QString readText(FPDF_PAGE page, FPDF_PAGEOBJECT object)
{
    const TextPage layout(FPDFText_LoadPage(page), &FPDFText_ClosePage);
    if (!layout)
        return {};
    QString text;
    const int count = FPDFText_CountChars(layout.get());
    for (int i = 0; i < count; ++i) {
        if (FPDFText_GetTextObject(layout.get(), i) != object || FPDFText_IsGenerated(layout.get(), i) != 0)
            continue;
        const char32_t character = FPDFText_GetUnicode(layout.get(), i);
        if (character && character <= 0x10ffff) {
            if (QChar::requiresSurrogates(character)) {
                text += QChar(QChar::highSurrogate(character));
                text += QChar(QChar::lowSurrogate(character));
            } else {
                text += QChar(character);
            }
        }
    }
    return text;
}

using FontNameGetter = decltype(&FPDFFont_GetFamilyName);
QString fontName(FPDF_FONT font, FontNameGetter getter)
{
    if (!font)
        return {};
    const size_t size = getter(font, nullptr, 0);
    if (size < 2 || size > 4096)
        return {};
    QByteArray name(qsizetype(size), '\0');
    if (getter(font, name.data(), size) != size)
        return {};
    name.chop(1);
    if (name.size() > 7 && name[6] == '+' &&
        std::all_of(name.cbegin(), name.cbegin() + 6, [](char ch) { return ch >= 'A' && ch <= 'Z'; }))
        name.remove(0, 7);
    return QString::fromUtf8(name).trimmed();
}

QByteArray pdfFontData(FPDF_FONT font)
{
    uint8_t dummy = 0;
    size_t size = 0;
    if (!font || !FPDFFont_GetFontData(font, &dummy, 0, &size) || !size || size > MaxFontBytes)
        return {};
    QByteArray data(qsizetype(size), Qt::Uninitialized);
    if (!FPDFFont_GetFontData(font, reinterpret_cast<uint8_t *>(data.data()), size, &size))
        return {};
    return data;
}



bool covers(const QRawFont &font, const QString &text)
{
    const auto codepoints = text.toUcs4();
    return std::all_of(codepoints.cbegin(), codepoints.cend(),
                       [&font](uint point) { return font.supportsCharacter(point); });
}

bool embeddable(const QRawFont &font)
{
    const QByteArray os2 = font.fontTable("OS/2");
    if (os2.size() < 10)
        return true;
    const int flags = (uchar(os2[8]) << 8) | uchar(os2[9]);
    return !(flags & (0x0002 | 0x0200)) && (!(flags & 0x0004) || (flags & 0x0008));
}

bool copyStyle(FPDF_PAGEOBJECT from, FPDF_PAGEOBJECT to, const FS_MATRIX &matrix)
{
    if (!FPDFPageObj_SetMatrix(to, &matrix) ||
        !FPDFTextObj_SetTextRenderMode(to, FPDFTextObj_GetTextRenderMode(from)))
        return false;
    unsigned int r, g, b, a;
    if (FPDFPageObj_GetFillColor(from, &r, &g, &b, &a) &&
        !FPDFPageObj_SetFillColor(to, r, g, b, a))
        return false;
    if (FPDFPageObj_GetStrokeColor(from, &r, &g, &b, &a) &&
        !FPDFPageObj_SetStrokeColor(to, r, g, b, a))
        return false;
    float width;
    if (FPDFPageObj_GetStrokeWidth(from, &width) && !FPDFPageObj_SetStrokeWidth(to, width))
        return false;
    const int marks = FPDFPageObj_CountMarks(from);
    for (int i = 0; i < marks; ++i) {
        if (!FPDFPageObj_AddExistingMark(to, FPDFPageObj_GetMark(from, i)))
            return false;
    }
    return true;
}

bool usesStrokeColor(FPDF_TEXT_RENDERMODE mode)
{
    return mode == FPDF_TEXTRENDERMODE_STROKE || mode == FPDF_TEXTRENDERMODE_STROKE_CLIP;
}

bool applyColor(FPDF_PAGEOBJECT object, const QColor &color)
{
    if (!color.isValid())
        return true;
    const auto setColor = usesStrokeColor(FPDFTextObj_GetTextRenderMode(object))
        ? FPDFPageObj_SetStrokeColor : FPDFPageObj_SetFillColor;
    return setColor(object, color.red(), color.green(), color.blue(), color.alpha());
}

bool validText(const QString &text)
{
    return !text.trimmed().isEmpty() && !text.contains(QChar::Null) &&
           !text.contains('\n') && !text.contains('\r');
}

TextObject createWithFont(FPDF_DOCUMENT document, const QByteArray &bytes, const QString &text,
                          float size, QString &family)
{
    TextObject candidate(nullptr, &FPDFPageObj_Destroy);
    if (bytes.isEmpty() || bytes.startsWith("ttcf") || bytes.startsWith("OTTO"))
        return candidate;
    const QRawFont raw(bytes, 16, QFont::PreferNoHinting);
    if (!raw.isValid() || !covers(raw, text) || !embeddable(raw))
        return candidate;
    const Font font(FPDFText_LoadFont(document, reinterpret_cast<const uint8_t *>(bytes.constData()),
                                     uint32_t(bytes.size()), FPDF_FONT_TRUETYPE, true), &FPDFFont_Close);
    if (font)
        candidate.reset(FPDFPageObj_CreateTextObj(document, font.get(), size));
    if (!candidate || !FPDFText_SetText(candidate.get(), text.utf16()))
        return {nullptr, &FPDFPageObj_Destroy};
    family = raw.familyName();
    return candidate;
}

TextObject buildReplacement(FPDF_DOCUMENT document, FPDF_PAGEOBJECT source, const QString &text,
                            const FS_MATRIX &matrix, const QByteArray &sourceFontData, QString &familyOut,
                            const PdfTextStyle &style)
{
    const FPDF_FONT original = FPDFTextObj_GetFont(source);
    const QString family = fontName(original, &FPDFFont_GetFamilyName);
    const QString base = fontName(original, &FPDFFont_GetBaseFontName);
    const QString descriptor = (family + ' ' + base).toLower();
    const int flags = FPDFFont_GetFlags(original);
    const int weight = FPDFFont_GetWeight(original);
    const bool bold = weight >= 600 || descriptor.contains("bold") || descriptor.contains("black");
    int angle = 0;
    FPDFFont_GetItalicAngle(original, &angle);
    const bool italic = angle != 0 || descriptor.contains("italic") || descriptor.contains("oblique");
    const bool fixed = (flags >= 0 && (flags & 1)) || descriptor.contains("mono") || descriptor.contains("courier");
    const bool serif = (flags >= 0 && (flags & 2)) || descriptor.contains("times") ||
                       descriptor.contains("serif") || descriptor.contains("georgia");
    const FontFamily familyClass = fixed ? FontFamily::Monospace : serif ? FontFamily::Serif : FontFamily::Sans;
    float size;
    if (!FPDFTextObj_GetFontSize(source, &size) || size <= 0)
        return {nullptr, &FPDFPageObj_Destroy};

    if (style.pointSize > 0)
        size = float(style.pointSize);
    const auto tryFont = [&](const QByteArray &bytes) -> TextObject {
        auto candidate = createWithFont(document, bytes, text, size, familyOut);
        if (candidate && copyStyle(source, candidate.get(), matrix) && applyColor(candidate.get(), style.color))
            return candidate;
        return {nullptr, &FPDFPageObj_Destroy};
    };
    if (!style.family.isEmpty())
        return tryFont(systemFontData(style.family, style.bold, style.italic, familyClass));

    if (auto candidate = tryFont(sourceFontData))
        return candidate;
    QStringList families{family, base};
    families.append(fallbackFontFamilies(familyClass));
    families.removeDuplicates();
    for (const auto &name : families) {
        if (auto candidate = tryFont(systemFontData(name, bold, italic, familyClass)))
            return candidate;
    }
    return {nullptr, &FPDFPageObj_Destroy};
}
}

std::optional<PdfTextInfo> PdfDocument::textObject(int pageIndex, int objectIndex) const
{
    const Page page(FPDF_LoadPage(document_, pageIndex), &FPDF_ClosePage);
    auto object = getTextObject(page.get(), objectIndex);
    if (!object)
        return std::nullopt;
    const auto font = FPDFTextObj_GetFont(object);
    QString name = fontName(font, &FPDFFont_GetFamilyName);
    if (name.isEmpty())
        name = fontName(font, &FPDFFont_GetBaseFontName);
    float size = 0;
    FPDFTextObj_GetFontSize(object, &size);
    const auto mode = FPDFTextObj_GetTextRenderMode(object);
    const bool invisible = mode == FPDF_TEXTRENDERMODE_INVISIBLE || mode == FPDF_TEXTRENDERMODE_CLIP;
    QColor color;
    unsigned int red, green, blue, alpha;
    const auto getColor = usesStrokeColor(mode) ? FPDFPageObj_GetStrokeColor : FPDFPageObj_GetFillColor;
    if (!invisible && getColor(object, &red, &green, &blue, &alpha))
        color.setRgb(int(red), int(green), int(blue), int(alpha));
    return PdfTextInfo{readText(page.get(), object), name, size, invisible, color};
}

bool PdfDocument::changeTextObject(int pageIndex, int objectIndex, const std::optional<QString> &replacement,
                                   QString &substituteFamily, QString &error, const PdfTextStyle &style)
{
    substituteFamily.clear();
    const Page page(FPDF_LoadPage(document_, pageIndex), &FPDF_ClosePage);
    auto object = getTextObject(page.get(), objectIndex);
    if (!object) {
        error = message("The selected object is no longer editable.");
        return false;
    }
    const int originalCount = FPDFPage_CountObjects(page.get());
    const auto remove = [&] {
        if (!FPDFPage_RemoveObject(page.get(), object))
            return false;
        FPDFPageObj_Destroy(object);
        return true;
    };

    if (replacement) {
        if (!validText(*replacement)) {
            error = message("Enter a single line of text or use Delete Text.");
            return false;
        }
        FS_MATRIX matrix;
        if (!FPDFPageObj_GetMatrix(object, &matrix)) {
            error = message("Could not read the position of the selected text.");
            return false;
        }
        const auto originalFont = FPDFTextObj_GetFont(object);
        const QByteArray data = pdfFontData(originalFont);
        const QRawFont raw(data, 16, QFont::PreferNoHinting);
        const bool usableFont = !raw.isValid() || covers(raw, *replacement);
        const bool keptFont = style.family.isEmpty() && style.pointSize <= 0 && usableFont &&
            FPDFText_SetText(object, replacement->utf16()) && readText(page.get(), object) == *replacement &&
            FPDFPageObj_SetMatrix(object, &matrix) && applyColor(object, style.color);
        if (!keptFont) {
            auto clip = FPDFPageObj_GetClipPath(object);
            if ((clip && FPDFClipPath_CountPaths(clip) > 0)
                || FPDFTextObj_GetTextRenderMode(object) >= FPDF_TEXTRENDERMODE_FILL_CLIP) {
                error = message("This clipped text cannot be replaced with a different font.");
                return false;
            }
            QString selectedFamily;
            auto candidate = buildReplacement(document_, object, *replacement, matrix, data, selectedFamily, style);
            if (!candidate) {
                error = message("No compatible font could represent all the new characters.");
                return false;
            }
            // Insert before the original so PDFium can reuse its content stream and stacking position.
            if (!FPDFPage_InsertObjectAtIndex(page.get(), candidate.release(), objectIndex) || !remove()) {
                error = message("Could not replace the selected text object.");
                return false;
            }
            substituteFamily = selectedFamily;
        }
    } else if (!remove()) {
        error = message("Could not remove the selected text object.");
        return false;
    }

    if (!FPDFPage_GenerateContent(page.get())) {
        error = message("Could not save the edited page.");
        return false;
    }
    const Page check(FPDF_LoadPage(document_, pageIndex), &FPDF_ClosePage);
    if (!check || FPDFPage_CountObjects(check.get()) != originalCount - (replacement ? 0 : 1)) {
        error = message("The page could not be regenerated without changing other objects.");
        return false;
    }
    if (replacement) {
        const auto result = getTextObject(check.get(), objectIndex);
        if (!result || readText(check.get(), result) != *replacement) {
            error = message("The saved page could not reproduce the new text.");
            return false;
        }
    }
    modified_ = true;
    return true;
}



bool PdfDocument::addTextObject(int pageIndex, QPointF position, const QString &text,
                                const PdfTextStyle &style, QString &error, QRectF fitRegion)
{
    if (!validText(text)) {
        error = message("Enter a single line of text.");
        return false;
    }
    const Page page(FPDF_LoadPage(document_, pageIndex), &FPDF_ClosePage);
    if (!page || position.x() < 0 || position.x() > 1 || position.y() < 0 || position.y() > 1) {
        error = message("Could not read the position of the selected text.");
        return false;
    }
    QString family;
    auto object = createWithFont(document_, systemFontData(style.family, style.bold, style.italic, FontFamily::Sans),
                                 text, float(style.pointSize), family);
    if (!object) {
        error = message("No compatible font could represent all the new characters.");
        return false;
    }
    constexpr int units = 100000;
    const int px = qRound(position.x() * units);
    const int py = qRound(position.y() * units);
    double x, y, rightX, rightY;
    if (!FPDF_DeviceToPage(page.get(), 0, 0, units, units, 0, px, py, &x, &y) ||
        !FPDF_DeviceToPage(page.get(), 0, 0, units, units, 0, px + units, py, &rightX, &rightY)) {
        error = message("Could not read the position of the selected text.");
        return false;
    }
    const double length = std::hypot(rightX - x, rightY - y);
    if (length <= 0) {
        error = message("Could not read the position of the selected text.");
        return false;
    }
    const float a = float((rightX - x) / length);
    const float b = float((rightY - y) / length);
    FS_MATRIX matrix{a, b, -b, a, float(x), float(y)};
    if (!fitRegion.isEmpty()) {
        float left, bottom, right, top;
        if (!FPDFPageObj_GetBounds(object.get(), &left, &bottom, &right, &top) || right <= left || top <= bottom) {
            error = message("Could not read the position of the selected text.");
            return false;
        }
        const QSizeF pageDimensions = pageSize(pageIndex);
        const float roomX = float(fitRegion.width() * pageDimensions.width());
        const float roomY = float(fitRegion.height() * pageDimensions.height());
        const float scale = qMin(1.0f, qMin(roomX * 0.96f / (right - left), roomY * 0.90f / (top - bottom)));
        const float dx = roomX * 0.02f - left * scale;
        const float dy = -(roomY + (top + bottom) * scale) / 2;
        matrix = {a * scale, b * scale, -b * scale, a * scale,
                  float(x) + a * dx - b * dy, float(y) + b * dx + a * dy};
    }
    const int index = FPDFPage_CountObjects(page.get());
    if (!FPDFPageObj_SetMatrix(object.get(), &matrix) || !applyColor(object.get(), style.color) ||
        !FPDFPage_InsertObject(page.get(), object.release()) || !FPDFPage_GenerateContent(page.get())) {
        error = message("Could not save the edited page.");
        return false;
    }
    const Page check(FPDF_LoadPage(document_, pageIndex), &FPDF_ClosePage);
    const auto result = getTextObject(check.get(), index);
    if (!result || readText(check.get(), result) != text) {
        error = message("The saved page could not reproduce the new text.");
        return false;
    }
    modified_ = true;
    return true;
}


namespace {
constexpr int PageUnits = 100000;

bool toPdfPoint(FPDF_PAGE page, QPointF point, double &x, double &y)
{
    return FPDF_DeviceToPage(page, 0, 0, PageUnits, PageUnits, 0,
                             qRound(point.x() * PageUnits), qRound(point.y() * PageUnits), &x, &y);
}
}

bool PdfDocument::moveTextObject(int pageIndex, int index, QPointF delta, QString &error)
{
    const Page page(FPDF_LoadPage(document_, pageIndex), &FPDF_ClosePage);
    auto object = getTextObject(page.get(), index);
    double x, y, originX, originY;
    FS_MATRIX matrix;
    if (!object || !FPDFPageObj_GetMatrix(object, &matrix) ||
        !toPdfPoint(page.get(), {}, originX, originY) || !toPdfPoint(page.get(), delta, x, y)) {
        error = message("Could not read the position of the selected text.");
        return false;
    }
    const auto clip = FPDFPageObj_GetClipPath(object);
    if ((clip && FPDFClipPath_CountPaths(clip) > 0) ||
        FPDFTextObj_GetTextRenderMode(object) >= FPDF_TEXTRENDERMODE_FILL_CLIP) {
        error = message("Text used for clipping cannot be moved.");
        return false;
    }
    matrix.e += float(x - originX);
    matrix.f += float(y - originY);
    if (!FPDFPageObj_SetMatrix(object, &matrix) || !FPDFPage_GenerateContent(page.get())) {
        error = message("Could not save the edited page.");
        return false;
    }
    modified_ = true;
    return true;
}

bool PdfDocument::replaceScanText(int pageIndex, const QRectF &region, const QString &text,
                                  const PdfTextStyle &style, QString &error)
{
    const Page page(FPDF_LoadPage(document_, pageIndex), &FPDF_ClosePage);
    if (!page || region.isEmpty())
        return false;
    error = message("Select a region inside one opaque scan image, with some background around the text.");
    const auto entries = pageObjects(pageIndex);
    FPDF_PAGEOBJECT imageObject = nullptr;
    QList<FPDF_PAGEOBJECT> oldWords;
    for (const auto &entry : entries) {
        if (entry.pageObjectIndex < 0)
            continue;
        const auto bounds = entry.outline.boundingRect();
        if (!bounds.intersects(region))
            continue;
        auto object = FPDFPage_GetObject(page.get(), entry.pageObjectIndex);
        if (entry.kind == PdfObjectKind::Image && bounds.contains(region)) {
            if (imageObject)
                return false;
            imageObject = object;
        } else if (entry.kind == PdfObjectKind::Text && entry.invisibleText) {
            // Keep adjacent OCR words intact when the selection crosses their bounding boxes.
            if (!region.contains(bounds.center())) {
                error = message("Select whole OCR words before replacing the scan text.");
                return false;
            }
            if (FPDFTextObj_GetTextRenderMode(object) != FPDF_TEXTRENDERMODE_INVISIBLE)
                return false;
            oldWords.append(object);
        }
    }
    if (!imageObject || FPDFPageObj_HasTransparency(imageObject))
        return false;
    FS_MATRIX matrix;
    if (!FPDFPageObj_GetMatrix(imageObject, &matrix))
        return false;
    bool invertible;
    const auto inverse = QTransform(matrix.a, matrix.b, matrix.c, matrix.d, matrix.e, matrix.f).inverted(&invertible);
    if (!invertible)
        return false;
    QPolygonF normalized;
    for (const auto &point : {region.topLeft(), region.topRight(), region.bottomRight(), region.bottomLeft()}) {
        double x, y;
        if (!toPdfPoint(page.get(), point, x, y))
            return false;
        const auto local = inverse.map(QPointF(x, y));
        normalized.append(QPointF(local.x(), 1 - local.y()));
    }
    const QRectF box = normalized.boundingRect();
    const QPointF along = normalized[1] - normalized[0];
    const QPointF across = normalized[3] - normalized[0];
    constexpr double tolerance = 0.0001;
    const bool aligned = (std::abs(along.x()) < tolerance && std::abs(across.y()) < tolerance) ||
                         (std::abs(along.y()) < tolerance && std::abs(across.x()) < tolerance);
    if (!QRectF(0, 0, 1, 1).contains(box) || !aligned)
        return false;
    unsigned width = 0, height = 0;
    if (!FPDFImageObj_GetImagePixelSize(imageObject, &width, &height) || !width || !height ||
        quint64(width) * height > 40000000)
        return false;
    using Bitmap = std::unique_ptr<std::remove_pointer_t<FPDF_BITMAP>, decltype(&FPDFBitmap_Destroy)>;
    Bitmap bitmap(FPDFImageObj_GetBitmap(imageObject), &FPDFBitmap_Destroy);
    if (!bitmap)
        return false;
    const int format = FPDFBitmap_GetFormat(bitmap.get());
    QImage::Format qtFormat = QImage::Format_Invalid;
    if (format == FPDFBitmap_Gray)
        qtFormat = QImage::Format_Grayscale8;
    else if (format == FPDFBitmap_BGR)
        qtFormat = QImage::Format_BGR888;
    else if (format == FPDFBitmap_BGRx)
        qtFormat = QImage::Format_RGB32;
    else if (format == FPDFBitmap_BGRA)
        qtFormat = QImage::Format_ARGB32;
    if (qtFormat == QImage::Format_Invalid)
        return false;
    const QImage pixels(static_cast<const uchar *>(FPDFBitmap_GetBuffer(bitmap.get())),
                        FPDFBitmap_GetWidth(bitmap.get()), FPDFBitmap_GetHeight(bitmap.get()),
                        FPDFBitmap_GetStride(bitmap.get()), qtFormat);
    QImage restored = pixels.convertToFormat(QImage::Format_RGB32);
    const QRect patch = QRectF(box.x() * restored.width(), box.y() * restored.height(),
                               box.width() * restored.width(), box.height() * restored.height()).toAlignedRect();
    if (restored.isNull() || patch.width() < 3 || patch.height() < 3 ||
        !restored.rect().adjusted(1, 1, -1, -1).contains(patch))
        return false;
    // Interpolate between the nearest background on both sides of the selection.
    for (int y = patch.top(); y <= patch.bottom(); ++y) {
        auto *line = reinterpret_cast<QRgb *>(restored.scanLine(y));
        const QRgb left = line[patch.left() - 1];
        const QRgb right = line[patch.right() + 1];
        for (int x = patch.left(); x <= patch.right(); ++x) {
            const double t = double(x - patch.left() + 1) / (patch.width() + 1);
            const auto mix = [t](int a, int b) { return qRound(a + t * (b - a)); };
            line[x] = qRgb(mix(qRed(left), qRed(right)), mix(qGreen(left), qGreen(right)),
                           mix(qBlue(left), qBlue(right)));
        }
    }
    Bitmap replacement(FPDFBitmap_CreateEx(restored.width(), restored.height(), FPDFBitmap_BGRx,
                                          restored.bits(), restored.bytesPerLine()), &FPDFBitmap_Destroy);
    auto loaded = page.get();
    if (!replacement || !FPDFImageObj_SetBitmap(&loaded, 1, imageObject, replacement.get()))
        return false;
    for (auto word : oldWords) {
        if (!FPDFPage_RemoveObject(page.get(), word))
            return false;
        FPDFPageObj_Destroy(word);
    }
    if (!FPDFPage_GenerateContent(page.get()))
        return false;
    if (!addTextObject(pageIndex, region.topLeft(), text, style, error, region))
        return false;
    error.clear();
    return true;
}

