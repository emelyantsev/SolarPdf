#include "platformfont.h"

#include <QFile>

#if defined(Q_OS_WIN)
#include <windows.h>
#elif defined(Q_OS_MACOS)
#include <CoreText/CoreText.h>
#else
#include <fontconfig/fontconfig.h>
#endif

namespace {
constexpr int MaxFontBytes = 24 * 1024 * 1024;

#ifndef Q_OS_WIN
QByteArray readFont(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() > MaxFontBytes)
        return {};
    const QByteArray bytes = file.readAll();
    // PDFium's TrueType embedding API needs a single face rather than a font collection.
    if (!bytes.startsWith(QByteArray("\0\x01\0\0", 4)) && !bytes.startsWith("true"))
        return {};
    return bytes;
}
#endif
}

QStringList fallbackFontFamilies(FontFamily family)
{
    switch (family) {
    case FontFamily::Monospace:
        return {"Courier New", "Liberation Mono", "Consolas", "DejaVu Sans Mono"};
    case FontFamily::Serif:
        return {"Times New Roman", "Liberation Serif", "Georgia", "DejaVu Serif"};
    case FontFamily::Sans:
        return {"Arial", "Liberation Sans", "Segoe UI", "DejaVu Sans", "Noto Sans", "Tahoma"};
    }
    return {};
}

QByteArray systemFontData(const QString &family, bool bold, bool italic, FontFamily category)
{
    if (family.isEmpty())
        return {};
#if defined(Q_OS_WIN)
    LOGFONTW request{};
    request.lfHeight = -24;
    request.lfWeight = bold ? FW_BOLD : FW_NORMAL;
    request.lfItalic = italic;
    request.lfCharSet = DEFAULT_CHARSET;
    request.lfOutPrecision = OUT_TT_ONLY_PRECIS;
    request.lfPitchAndFamily = category == FontFamily::Monospace ? FF_MODERN
                             : category == FontFamily::Serif ? FF_ROMAN : FF_SWISS;
    family.left(LF_FACESIZE - 1).toWCharArray(request.lfFaceName);

    HDC dc = CreateCompatibleDC(nullptr);
    if (!dc)
        return {};
    HFONT font = CreateFontIndirectW(&request);
    QByteArray data;
    if (font) {
        const auto previous = SelectObject(dc, font);
        if (previous && previous != HGDI_ERROR) {
            wchar_t face[LF_FACESIZE]{};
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
#elif defined(Q_OS_MACOS)
    Q_UNUSED(category);
    const auto name = family.toCFString();
    auto font = CTFontCreateWithName(name, 16, nullptr);
    CFRelease(name);
    if (!font)
        return {};
    const CTFontSymbolicTraits mask = kCTFontBoldTrait | kCTFontItalicTrait;
    const CTFontSymbolicTraits traits = (bold ? kCTFontBoldTrait : 0) | (italic ? kCTFontItalicTrait : 0);
    if ((CTFontGetSymbolicTraits(font) & mask) != traits) {
        const auto styled = CTFontCreateCopyWithSymbolicTraits(font, 16, nullptr, traits, mask);
        CFRelease(font);
        font = styled;
        if (!font)
            return {};
    }
    const auto matchedName = CTFontCopyFamilyName(font);
    const bool matches = matchedName && family.compare(QString::fromCFString(matchedName), Qt::CaseInsensitive) == 0;
    if (matchedName)
        CFRelease(matchedName);
    const auto url = matches ? CTFontCopyAttribute(font, kCTFontURLAttribute) : nullptr;
    CFRelease(font);
    if (!url)
        return {};
    QString path;
    if (CFGetTypeID(url) == CFURLGetTypeID()) {
        if (const auto name = CFURLCopyFileSystemPath(static_cast<CFURLRef>(url), kCFURLPOSIXPathStyle)) {
            path = QString::fromCFString(name);
            CFRelease(name);
        }
    }
    CFRelease(url);
    return readFont(path);
#else
    Q_UNUSED(category);
    const QByteArray utf8 = family.toUtf8();
    FcPattern *request = FcPatternCreate();
    if (!request)
        return {};
    FcPatternAddString(request, FC_FAMILY, reinterpret_cast<const FcChar8 *>(utf8.constData()));
    FcPatternAddInteger(request, FC_WEIGHT, bold ? FC_WEIGHT_BOLD : FC_WEIGHT_REGULAR);
    FcPatternAddInteger(request, FC_SLANT, italic ? FC_SLANT_ITALIC : FC_SLANT_ROMAN);
    FcConfigSubstitute(nullptr, request, FcMatchPattern);
    FcDefaultSubstitute(request);
    FcResult result;
    FcPattern *match = FcFontMatch(nullptr, request, &result);
    FcPatternDestroy(request);
    if (!match)
        return {};
    FcChar8 *matchedName = nullptr;
    FcChar8 *file = nullptr;
    QByteArray data;
    for (int i = 0; FcPatternGetString(match, FC_FAMILY, i, &matchedName) == FcResultMatch; ++i) {
        if (family.compare(QString::fromUtf8(reinterpret_cast<const char *>(matchedName)), Qt::CaseInsensitive) == 0 &&
            FcPatternGetString(match, FC_FILE, 0, &file) == FcResultMatch) {
            data = readFont(QFile::decodeName(reinterpret_cast<const char *>(file)));
            break;
        }
    }
    FcPatternDestroy(match);
    return data;
#endif
}
