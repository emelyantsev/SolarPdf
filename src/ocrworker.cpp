#include <tesseract/baseapi.h>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace {
void writeHex(const char *value)
{
    constexpr char digits[] = "0123456789abcdef";
    if (value) {
        for (; *value; ++value) {
            const auto byte = static_cast<unsigned char>(*value);
            std::cout << digits[byte >> 4] << digits[byte & 15];
        }
    }
    std::cout << '\n';
}
}

int main(int argc, char **argv)
{
    if (argc != 6)
        return 2;
    const int width = std::stoi(argv[1]);
    const int height = std::stoi(argv[2]);
    const int stride = std::stoi(argv[3]);
    const int dpi = std::stoi(argv[4]);
    if (width < 1 || width > 5000 || height < 1 || height > 5000 ||
        stride < width || stride > width + 3 || dpi < 1 || dpi > 300)
        return 2;

#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
#endif
    std::vector<unsigned char> pixels(stride * height);
    if (!std::cin.read(reinterpret_cast<char *>(pixels.data()), pixels.size()))
        return 2;

    tesseract::TessBaseAPI api;
    if (api.Init(argv[5][0] ? argv[5] : nullptr, "eng+rus", tesseract::OEM_LSTM_ONLY) != 0)
        return 3;
    std::vector<std::string> languages;
    api.GetLoadedLanguagesAsVector(&languages);
    if (languages.size() != 2)
        return 3;
    api.SetPageSegMode(tesseract::PSM_AUTO);
    api.SetImage(pixels.data(), width, height, 1, stride);
    api.SetSourceResolution(dpi);
    if (api.Recognize(nullptr) != 0)
        return 4;

    const std::unique_ptr<char[]> text(api.GetUTF8Text());
    writeHex(text.get());
    const std::unique_ptr<tesseract::ResultIterator> words(api.GetIterator());
    if (!words)
        return 0;
    do {
        constexpr auto level = tesseract::RIL_WORD;
        const std::unique_ptr<char[]> word(words->GetUTF8Text(level));
        int left, top, right, bottom;
        if (word && word[0] && words->BoundingBox(level, &left, &top, &right, &bottom) &&
            right > left && bottom > top) {
            std::cout << left << ' ' << top << ' ' << right << ' ' << bottom << ' ';
            writeHex(word.get());
        }
    } while (words->Next(tesseract::RIL_WORD));
    return std::cout.good() ? 0 : 5;
}

