cmake_minimum_required(VERSION 3.22)
project(SolarPdf LANGUAGES CXX RC)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(Qt6_DIR "C:/SDK/QT_6.8.3.1599/x64-Release/lib/cmake/Qt6" CACHE PATH "Qt package directory")
set(PDFium_DIR "C:/SDK/pdfium-v8-win-x64" CACHE PATH "PDFium package directory")
find_package(Qt6 6.8 REQUIRED COMPONENTS Widgets LinguistTools)
find_package(PDFium CONFIG REQUIRED)

add_executable(SolarPdf WIN32 src/main.cpp src/pdfdocument.cpp src/ocr.cpp src/documentexport.cpp src/pdftextedit.cpp src/objectinspector.cpp src/viewerstyle.cpp src/welcomepage.cpp assets/SolarPdf.rc)
target_include_directories(SolarPdf PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/assets")
target_link_libraries(SolarPdf PRIVATE Qt6::Widgets pdfium gdi32)
target_compile_definitions(SolarPdf PRIVATE NOMINMAX)
set(viewer_ts "${CMAKE_CURRENT_SOURCE_DIR}/translations/solarpdf_ru.ts")
set(viewer_qm "${CMAKE_CURRENT_BINARY_DIR}/solarpdf_ru.qm")
get_filename_component(qt_root "${Qt6_DIR}/../../.." ABSOLUTE)
set(qt_qm "${qt_root}/translations/qtbase_ru.qm")
add_custom_command(OUTPUT "${viewer_qm}"
    COMMAND Qt6::lrelease "${viewer_ts}" -qm "${viewer_qm}"
    DEPENDS "${viewer_ts}"
    VERBATIM)
set_source_files_properties("${viewer_qm}" PROPERTIES QT_RESOURCE_ALIAS solarpdf_ru.qm)
set_source_files_properties("${qt_qm}" PROPERTIES QT_RESOURCE_ALIAS qtbase_ru.qm)
qt_add_resources(SolarPdf viewer_translations PREFIX "/translations" FILES "${viewer_qm}" "${qt_qm}")
qt_add_resources(SolarPdf branding PREFIX "/" FILES assets/SolarPdf.png)
if(MSVC)
    target_compile_options(SolarPdf PRIVATE /utf-8)
endif()

add_custom_command(TARGET SolarPdf POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        $<TARGET_FILE:pdfium> $<TARGET_FILE:Qt6::Core> $<TARGET_FILE:Qt6::Gui>
        $<TARGET_FILE:Qt6::Widgets> $<TARGET_FILE_DIR:SolarPdf>
    COMMAND ${CMAKE_COMMAND} -E make_directory $<TARGET_FILE_DIR:SolarPdf>/platforms
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        $<TARGET_FILE:Qt6::QWindowsIntegrationPlugin> $<TARGET_FILE_DIR:SolarPdf>/platforms
    VERBATIM)

set(TESSERACT_ROOT "C:/msys64/ucrt64" CACHE PATH "MSYS2 UCRT64 Tesseract SDK")
find_program(TESSERACT_CXX g++ PATHS "${TESSERACT_ROOT}/bin" NO_DEFAULT_PATH REQUIRED)
target_compile_definitions(SolarPdf PRIVATE SOLARPDF_TESSERACT_ROOT="${TESSERACT_ROOT}")
set(ocr_worker "${CMAKE_CURRENT_BINARY_DIR}/ocr-worker/SolarPdfOcr.exe")
add_custom_command(OUTPUT "${ocr_worker}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/ocr-worker"
    COMMAND "${TESSERACT_CXX}" -std=c++17 -O2
        "-I${TESSERACT_ROOT}/include" "${CMAKE_CURRENT_SOURCE_DIR}/src/ocrworker.cpp"
        "-L${TESSERACT_ROOT}/lib" -ltesseract -o "${ocr_worker}"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/ocrworker.cpp"
    VERBATIM)
add_custom_target(SolarPdfOcr
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:SolarPdf>"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${ocr_worker}" "$<TARGET_FILE_DIR:SolarPdf>/SolarPdfOcr.exe"
    DEPENDS "${ocr_worker}"
    VERBATIM)
add_dependencies(SolarPdf SolarPdfOcr)

