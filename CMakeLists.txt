cmake_minimum_required(VERSION 3.16)
project(OpenJ7Studio VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Qt5 5.15 REQUIRED COMPONENTS Core Widgets)

set(OPENJ7_STUDIO_SOURCES
    src/main.cpp
    src/mainwindow.cpp
    src/binarydocument.cpp
    src/calibrationmapreader.cpp
    src/calibrationusagescanner.cpp
    src/calibrationplotwidget.cpp
)

set(OPENJ7_STUDIO_HEADERS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/mainwindow.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/binarydocument.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/calibrationmapreader.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/calibrationusagescanner.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/calibrationplotwidget.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/calibration.h"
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
