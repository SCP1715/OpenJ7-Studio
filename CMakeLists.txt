cmake_minimum_required(VERSION 3.16)
project(OpenJ7Studio VERSION 0.2.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Qt5 5.15 REQUIRED COMPONENTS Core Widgets)

set(CMAKE_AUTORCC ON)

set(OPENJ7_STUDIO_SOURCES
    src/main.cpp
    src/studio_resources.qrc
    src/mainwindow.cpp
    src/mainwindowclipboard.cpp
    src/mainwindowresample.cpp
    src/binarydocument.cpp
    src/calibrationmapreader.cpp
    src/calibrationresampler.cpp
    src/calibrationusagescanner.cpp
    src/calibrationplotwidget.cpp
    src/ctefile.cpp
    src/mainwindowcte.cpp
)

if(WIN32)
    enable_language(RC)
    function(openj7_short_path path output_variable)
        execute_process(
            COMMAND powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass
                    -File "${CMAKE_CURRENT_SOURCE_DIR}/src/get_short_path.ps1" "${path}"
            OUTPUT_VARIABLE short_path
            OUTPUT_STRIP_TRAILING_WHITESPACE
            RESULT_VARIABLE short_path_result
        )
        if(NOT short_path_result EQUAL 0 OR short_path STREQUAL "")
            message(FATAL_ERROR "Unable to resolve an ASCII path for Windows resources: ${path}")
        endif()
        set(${output_variable} "${short_path}" PARENT_SCOPE)
    endfunction()

    openj7_short_path("${CMAKE_CURRENT_SOURCE_DIR}" STUDIO_SOURCE_SHORT_PATH)
    openj7_short_path("${CMAKE_CURRENT_BINARY_DIR}" STUDIO_BINARY_SHORT_PATH)
    file(TO_CMAKE_PATH "${STUDIO_SOURCE_SHORT_PATH}/assets/openj7-studio.ico"
         STUDIO_ICON_RESOURCE_PATH)
    configure_file(src/openj7studio.rc.in
                   "${CMAKE_CURRENT_BINARY_DIR}/openj7studio.rc" @ONLY)
    list(APPEND OPENJ7_STUDIO_SOURCES
         "${STUDIO_BINARY_SHORT_PATH}/openj7studio.rc")
endif()

set(OPENJ7_STUDIO_HEADERS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/mainwindow.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/binarydocument.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/calibrationmapreader.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/calibrationresampler.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/calibrationusagescanner.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/calibrationplotwidget.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/calibration.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/ctefile.h"
)

add_executable(OpenJ7Studio WIN32
    ${OPENJ7_STUDIO_SOURCES}
    ${OPENJ7_STUDIO_HEADERS}
)

# Локализованный вывод MSVC /showIncludes может не распознаться Ninja.
set_source_files_properties(${OPENJ7_STUDIO_SOURCES}
    PROPERTIES OBJECT_DEPENDS "${OPENJ7_STUDIO_HEADERS}"
)

target_link_libraries(OpenJ7Studio PRIVATE Qt5::Core Qt5::Widgets Qt5::WinMain)

if(MSVC)
    target_compile_options(OpenJ7Studio PRIVATE /utf-8)
endif()
