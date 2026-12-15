# SolarPdf

SolarPdf is a cross-platform PDF editor and viewer for Windows, Linux, and macOS. It is built with C++17, Qt Widgets 6.8, and PDFium.

| Start page | Search after OCR |
| --- | --- |
| ![SolarPdf start tab with recent documents in the light theme](docs/screenshots/start.png) | ![Search highlights text recognized by Tesseract on a scanned page](docs/screenshots/ocr.png) |

| PDF object inspector | In-place text editing |
| --- | --- |
| ![The dark theme with a selected vector object highlighted on the page](docs/screenshots/inspector.png) | ![Text editing controls directly on the PDF page](docs/screenshots/text-editing.png) |

## Features

- **Viewing.** Open multiple PDFs in tabs, switch between single-page and continuous scrolling, and zoom from 25% to 400% or fit the page or width. Press `F11` for presentation mode and `Esc` to exit.
- **Search and copy.** Press `Ctrl+F` to search the current document. Select and copy both embedded and recognized text.
- **OCR and export.** **File → Recognize Text (OCR)…** runs Tesseract locally in English and Russian and adds an invisible text layer to pages without embedded text. **Export Text to TXT…** writes UTF-8 text.
- **PDF object inspector.** **View → PDF Object Inspector** lists objects on the current page and highlights the selected object. Expand nested forms to inspect their contents, or edit and delete top-level text objects.
- **Printing.** **File → Print…** opens the system print dialog and includes any unsaved edits in the current tab.
- **Interface.** Light, dark, and system themes, with English and Russian translations. SolarPdf remembers recent files and the window size and state.

### Editing text

Turn on **Text Editing** in the toolbar.

- Double-click text to edit it in place. SolarPdf keeps the original font when it supports the new text and looks for a compatible substitute when needed. Use the controls beside the text to change the font, style, size, or color. Press `Enter` to apply the edit or `Esc` to cancel.
- Drag a visible text object to move it. Double-click an empty area to add a line of text.
- Double-click invisible OCR text to correct what search and copy return. To replace a visible word in a scan, drag a rectangle around it, leaving a narrow margin of background. Review the result on the page and click **Apply**. Background restoration works best on solid colors and smooth gradients.

An asterisk on the tab marks unsaved changes. Press `Ctrl+Z` to undo the last edit, `Ctrl+S` to save, or `Ctrl+Shift+S` to save as a new file. On macOS, standard shortcuts use `⌘`.

## Building from source

You need CMake 3.22 or later, a C++17 compiler, Qt 6.8 with Widgets, Print Support, and Linguist Tools, the PDFium SDK, and Tesseract 5. Use Qt and PDFium builds that match the target architecture.

### Windows x64

Run these commands from a Visual Studio 2022 developer terminal in the repository root. Set `TESSERACT_ROOT` to a Tesseract SDK with compatible `g++` and `objdump` executables in its `bin` directory.

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64 -DTESSERACT_ROOT="<path-to-tesseract-sdk>"
cmake --build build --config Release
.\build\Release\SolarPdf.exe
```

Set `Qt6_DIR` and `PDFium_DIR` if CMake needs help finding Qt and PDFium. The build copies the runtime libraries, the OCR helper and its DLLs, and `tessdata/eng.traineddata` and `tessdata/rus.traineddata` beside the application. If the models live outside the SDK, pass their directory as `-DTESSDATA_DIR=...`. The application requires the Microsoft Visual C++ Redistributable for x64.

### Linux

This example uses Ubuntu with the Qt and PDFium SDKs installed separately.

```sh
sudo apt install build-essential cmake pkg-config libtesseract-dev tesseract-ocr-eng tesseract-ocr-rus libfontconfig1-dev fonts-liberation
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_PREFIX_PATH=/path/to/Qt/6.8/gcc_64 -DPDFium_DIR=/path/to/pdfium
cmake --build build --parallel
./build/SolarPdf
```

### macOS

Install the Xcode Command Line Tools, Qt, and PDFium before building.

```sh
brew install cmake pkgconf tesseract tesseract-lang
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_PREFIX_PATH=/path/to/Qt/6.8/macos -DPDFium_DIR=/path/to/pdfium
cmake --build build --parallel
open build/SolarPdf.app
```

The Linux and macOS commands build for the development machine using locally installed libraries. Distribution packages need to include or declare those dependencies. On all platforms, `TESSDATA_PREFIX` overrides the language data directory. When it is unset, SolarPdf looks for `tessdata` beside the application executable.

## Contact

[aleks.twin@gmail.com](mailto:aleks.twin@gmail.com)
