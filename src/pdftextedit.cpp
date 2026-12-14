#include "pdfdocument.h"

#include <QCoreApplication>
#include <QRawFont>
#include <algorithm>
#include <windows.h>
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

QByteArray systemFontData(const QString &family, int weight, bool italic, BYTE familyClass)
{
    if (family.isEmpty())
        return {};
    LOGFONTW request{};
    request.lfHeight = -24;
    request.lfWeight = weight;
    request.lfItalic = italic;
    request.lfCharSet = DEFAULT_CHARSET;
    request.lfOutPrecision = OUT_TT_ONLY_PRECIS;
    request.lfPitchAndFamily = familyClass;
    const auto nameLength = qMin<int>(family.size(), LF_FACESIZE - 1);
    family.left(nameLength).toWCharArray(request.lfFaceName);

    HDC dc = CreateCompatibleDC(nullptr);
    if (!dc)
        return {};
    HFONT font = CreateFontIndirectW(&request);
    QByteArray data;
    if (font) {
        const auto previous = SelectObject(dc, font);
        if (previous && previous != HGDI_ERROR) {
            wchar_t face[LF_FACESIZE]{};
            // GDI silently substitutes an arbitrary font for an unknown face.
            if (GetTextFaceW(dc, LF_FACESIZE, face) &&
                family.compare(QString::fromWCharArray(face), Qt::CaseInsensitive) == 0) {
                const DWORD bytes = GetFontData(dc, 0, 0, nullptr, 0);
                if (bytes != GDI_ERROR && bytes > 0 && bytes <= MaxFontBytes) {
                    data.resize(bytes);
                    if (GetFontData(dc, 0, 0, data.data(), bytes) != bytes)
                        data.clear();
                }
            }
            SelectObject(dc, previous);
        }
        DeleteObject(font);
    }
    DeleteDC(dc);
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

TextObject buildReplacement(FPDF_DOCUMENT document, FPDF_PAGEOBJECT source, const QString &text,
                            const FS_MATRIX &matrix, const QByteArray &sourceFontData, QString &familyOut)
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
    const QStringList similar = fixed ? QStringList{QStringLiteral("Courier New"), QStringLiteral("Consolas")}
        : serif ? QStringList{QStringLiteral("Times New Roman"), QStringLiteral("Georgia")}
                : QStringList{QStringLiteral("Arial"), QStringLiteral("Segoe UI"), QStringLiteral("Tahoma")};
    const BYTE familyClass = fixed ? FF_MODERN : serif ? FF_ROMAN : FF_SWISS;
    float size;
    if (!FPDFTextObj_GetFontSize(source, &size) || size <= 0)
        return {nullptr, &FPDFPageObj_Destroy};

    const auto tryFont = [&](const QByteArray &bytes) -> TextObject {
        TextObject candidate(nullptr, &FPDFPageObj_Destroy);
        if (bytes.isEmpty() || bytes.startsWith("ttcf") || bytes.startsWith("OTTO"))
            return candidate;
        const QRawFont raw(bytes, 16, QFont::PreferNoHinting);
        if (!raw.isValid() || !covers(raw, text) || !embeddable(raw))
            return candidate;
        const Font font(FPDFText_LoadFont(document, reinterpret_cast<const uint8_t *>(bytes.constData()),
                                         uint32_t(bytes.size()), FPDF_FONT_TRUETYPE, true), &FPDFFont_Close);
        if (!font)
            return candidate;
        candidate.reset(FPDFPageObj_CreateTextObj(document, font.get(), size));
        if (candidate && FPDFText_SetText(candidate.get(), text.utf16()) &&
            copyStyle(source, candidate.get(), matrix)) {
            familyOut = raw.familyName();
            return candidate;
        }
        return {nullptr, &FPDFPageObj_Destroy};
    };

    if (auto candidate = tryFont(sourceFontData))
        return candidate;
    QStringList families{family, base};
    families.append(similar);
    families.removeDuplicates();
    for (const auto &name : families) {
        if (auto candidate = tryFont(systemFontData(name, bold ? FW_BOLD : FW_NORMAL, italic, familyClass)))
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
    return PdfTextInfo{readText(page.get(), object), name};
}

bool PdfDocument::changeTextObject(int pageIndex, int objectIndex, const std::optional<QString> &replacement,
                                   QString &substituteFamily, QString &error)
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
        if (replacement->trimmed().isEmpty() || replacement->contains(QChar::Null) ||
            replacement->contains('\n') || replacement->contains('\r')) {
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
        const bool keptFont = usableFont && FPDFText_SetText(object, replacement->utf16())
            && readText(page.get(), object) == *replacement && FPDFPageObj_SetMatrix(object, &matrix);
        if (!keptFont) {
            auto clip = FPDFPageObj_GetClipPath(object);
            if ((clip && FPDFClipPath_CountPaths(clip) > 0)
                || FPDFTextObj_GetTextRenderMode(object) >= FPDF_TEXTRENDERMODE_FILL_CLIP) {
                error = message("This clipped text cannot be replaced with a different font.");
                return false;
            }
            QString selectedFamily;
            auto candidate = buildReplacement(document_, object, *replacement, matrix, data, selectedFamily);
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

