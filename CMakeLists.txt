cmake_minimum_required(VERSION 3.22)
project(SolarPdf VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(WIN32)
    enable_language(RC)
    if(NOT DEFINED Qt6_DIR AND EXISTS "C:/SDK/QT_6.8.3.1599/x64-Release/lib/cmake/Qt6")
        set(Qt6_DIR "C:/SDK/QT_6.8.3.1599/x64-Release/lib/cmake/Qt6" CACHE PATH "Qt package directory")
    endif()
    if(NOT DEFINED PDFium_DIR AND EXISTS "C:/SDK/pdfium-v8-win-x64/PDFiumConfig.cmake")
        set(PDFium_DIR "C:/SDK/pdfium-v8-win-x64" CACHE PATH "PDFium package directory")
    endif()
endif()

find_package(Qt6 6.8 REQUIRED COMPONENTS Widgets PrintSupport LinguistTools)
find_package(PDFium CONFIG REQUIRED)
if(TARGET PDFium::pdfium)
    set(pdfium_target PDFium::pdfium)
else()
    set(pdfium_target pdfium)
endif()

add_executable(SolarPdf WIN32 MACOSX_BUNDLE
    src/main.cpp src/pdfdocument.cpp src/ocr.cpp src/documentexport.cpp src/documentprint.cpp
    src/pdftextedit.cpp src/platformfont.cpp src/objectinspector.cpp src/viewerstyle.cpp src/welcomepage.cpp)
target_link_libraries(SolarPdf PRIVATE Qt6::Widgets Qt6::PrintSupport ${pdfium_target})
target_compile_definitions(SolarPdf PRIVATE SOLARPDF_VERSION="${PROJECT_VERSION}")

if(WIN32)
    configure_file(assets/SolarPdf.rc "${CMAKE_CURRENT_BINARY_DIR}/SolarPdf.rc" @ONLY)
    target_sources(SolarPdf PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/SolarPdf.rc")
    target_include_directories(SolarPdf PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/assets")
    target_link_libraries(SolarPdf PRIVATE gdi32)
    target_compile_definitions(SolarPdf PRIVATE NOMINMAX)
    if(MSVC)
        target_compile_options(SolarPdf PRIVATE /utf-8)
    endif()
elseif(APPLE)
    find_library(CORETEXT_FRAMEWORK CoreText REQUIRED)
    find_library(COREFOUNDATION_FRAMEWORK CoreFoundation REQUIRED)
    target_link_libraries(SolarPdf PRIVATE "${CORETEXT_FRAMEWORK}" "${COREFOUNDATION_FRAMEWORK}")
    target_sources(SolarPdf PRIVATE assets/SolarPdf.icns)
    set_source_files_properties(assets/SolarPdf.icns PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
    set_target_properties(SolarPdf PROPERTIES
        MACOSX_BUNDLE_ICON_FILE SolarPdf.icns
        MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
        MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}"
        MACOSX_BUNDLE_GUI_IDENTIFIER com.solarpdf.viewer)
else()
    find_package(Fontconfig REQUIRED)
    target_link_libraries(SolarPdf PRIVATE Fontconfig::Fontconfig)
endif()

set(viewer_ts "${CMAKE_CURRENT_SOURCE_DIR}/translations/solarpdf_ru.ts")
set(viewer_qm "${CMAKE_CURRENT_BINARY_DIR}/solarpdf_ru.qm")
add_custom_command(OUTPUT "${viewer_qm}"
    COMMAND Qt6::lrelease "${viewer_ts}" -qm "${viewer_qm}"
    DEPENDS "${viewer_ts}"
    VERBATIM)
get_filename_component(qt_root "${Qt6_DIR}/../../.." ABSOLUTE)
find_file(QTBASE_RU_QM qtbase_ru.qm
    HINTS "${qt_root}/translations" "${qt_root}/share/qt6/translations"
    PATHS /usr/share/qt6/translations)
set(translation_files "${viewer_qm}")
set_source_files_properties("${viewer_qm}" PROPERTIES QT_RESOURCE_ALIAS solarpdf_ru.qm)
if(QTBASE_RU_QM)
    set_source_files_properties("${QTBASE_RU_QM}" PROPERTIES QT_RESOURCE_ALIAS qtbase_ru.qm)
    list(APPEND translation_files "${QTBASE_RU_QM}")
endif()
qt_add_resources(SolarPdf viewer_translations PREFIX "/translations" FILES ${translation_files})
qt_add_resources(SolarPdf branding PREFIX "/" FILES assets/SolarPdf.png)

if(WIN32)
    add_custom_command(TARGET SolarPdf POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_FILE:${pdfium_target}> $<TARGET_FILE:Qt6::Core> $<TARGET_FILE:Qt6::Gui>
            $<TARGET_FILE:Qt6::Widgets> $<TARGET_FILE:Qt6::PrintSupport> $<TARGET_FILE_DIR:SolarPdf>
        COMMAND ${CMAKE_COMMAND} -E make_directory $<TARGET_FILE_DIR:SolarPdf>/platforms
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_FILE:Qt6::QWindowsIntegrationPlugin> $<TARGET_FILE_DIR:SolarPdf>/platforms
        VERBATIM)
endif()

set(ocr_worker_name "SolarPdfOcr${CMAKE_EXECUTABLE_SUFFIX}")
set(ocr_worker "${CMAKE_CURRENT_BINARY_DIR}/ocr-worker/${ocr_worker_name}")
if(WIN32)
    # Keep the GCC-built MSYS2 C++ library outside the MSVC application process.
    set(TESSERACT_ROOT "" CACHE PATH "Tesseract SDK with a compatible GCC toolchain")
    if(NOT TESSERACT_ROOT)
        message(FATAL_ERROR "Set TESSERACT_ROOT to a Tesseract SDK containing bin/g++, bin/objdump and lib.")
    endif()
    set(TESSDATA_DIR "${TESSERACT_ROOT}/share/tessdata" CACHE PATH "Tesseract language data")
    find_program(TESSERACT_CXX g++ PATHS "${TESSERACT_ROOT}/bin" NO_DEFAULT_PATH REQUIRED)
    find_program(TESSERACT_OBJDUMP objdump PATHS "${TESSERACT_ROOT}/bin" NO_DEFAULT_PATH REQUIRED)
    set(ocr_runtime_commands
        COMMAND ${CMAKE_COMMAND}
            "-DWORKER=${ocr_worker}" "-DOBJDUMP=${TESSERACT_OBJDUMP}"
            "-DSDK_BIN=${TESSERACT_ROOT}/bin" "-DDESTINATION=$<TARGET_FILE_DIR:SolarPdf>"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/StageWindowsOcr.cmake"
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:SolarPdf>/tessdata"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${TESSDATA_DIR}/eng.traineddata"
            "${TESSDATA_DIR}/rus.traineddata" "$<TARGET_FILE_DIR:SolarPdf>/tessdata")
    add_custom_command(OUTPUT "${ocr_worker}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/ocr-worker"
        COMMAND "${TESSERACT_CXX}" -std=c++17 -O2
            "-I${TESSERACT_ROOT}/include" "${CMAKE_CURRENT_SOURCE_DIR}/src/ocrworker.cpp"
            "-L${TESSERACT_ROOT}/lib" -ltesseract -o "${ocr_worker}"
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/ocrworker.cpp"
        VERBATIM)
else()
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(Tesseract REQUIRED IMPORTED_TARGET tesseract>=5)
    set(TESSDATA_DIR "" CACHE PATH "Tesseract language data (empty uses the Tesseract default)")
    add_executable(SolarPdfOcr src/ocrworker.cpp)
    target_link_libraries(SolarPdfOcr PRIVATE PkgConfig::Tesseract)
    set(ocr_worker "$<TARGET_FILE:SolarPdfOcr>")
    set(ocr_runtime_tessdata "${TESSDATA_DIR}")
endif()
target_compile_definitions(SolarPdf PRIVATE
    SOLARPDF_OCR_HELPER="${ocr_worker_name}" SOLARPDF_TESSDATA_DIR="${ocr_runtime_tessdata}")
add_custom_target(StageSolarPdfOcr
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:SolarPdf>"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${ocr_worker}" "$<TARGET_FILE_DIR:SolarPdf>/${ocr_worker_name}"
    ${ocr_runtime_commands}
    DEPENDS "${ocr_worker}"
    VERBATIM)
if(NOT WIN32)
    add_dependencies(StageSolarPdfOcr SolarPdfOcr)
endif()
add_dependencies(SolarPdf StageSolarPdfOcr)

