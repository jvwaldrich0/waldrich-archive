# SPDX-License-Identifier: GPL-3.0-or-later
cmake_minimum_required(VERSION 3.24)
project(vitro-archive VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(APP_ID io.github.jvwaldrich0.VitroArchive)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

find_package(Qt6 6.9 REQUIRED COMPONENTS Quick Svg DBus Concurrent Widgets LinguistTools)
find_package(Qt6 OPTIONAL_COMPONENTS Test)
find_package(KF6WindowSystem REQUIRED)
find_package(LibArchive 3.7 REQUIRED)
include(GNUInstallDirs)
qt_standard_project_setup(REQUIRES 6.9 I18N_TRANSLATED_LANGUAGES pt es)

file(GLOB QML_FILES RELATIVE ${CMAKE_SOURCE_DIR} CONFIGURE_DEPENDS qml/*.qml)
set_source_files_properties(qml/Theme.qml PROPERTIES QT_QML_SINGLETON_TYPE TRUE)
set(CORE src/wire.h src/request.h src/engine.h src/engine.cpp src/names.h src/names.cpp src/index.h src/index.cpp src/place.h src/place.cpp
    src/job.h src/job.cpp src/tracker.h src/tracker.cpp src/model.h src/model.cpp)
set(LIBS Qt6::Quick Qt6::Svg Qt6::DBus Qt6::Concurrent Qt6::Widgets KF6::WindowSystem LibArchive::LibArchive)

qt_add_executable(vitro-archive src/main.cpp)
qt_add_qml_module(vitro-archive URI VitroArchive
    SOURCES ${CORE} src/frame.h src/frame.cpp src/mark.h src/mark.cpp
    QML_FILES ${QML_FILES})
target_include_directories(vitro-archive PRIVATE src)
target_compile_definitions(vitro-archive PRIVATE APP_ID="${APP_ID}" APP_VERSION="${PROJECT_VERSION}")
target_compile_options(vitro-archive PRIVATE -Wall -Wextra -Wno-missing-field-initializers)
target_link_libraries(vitro-archive PRIVATE ${LIBS})
qt_add_resources(vitro-archive "icon" PREFIX "/" BASE data FILES data/icon.svg)
qt_add_translations(TARGETS vitro-archive PLURALS_TS_FILE i18n/vitro-archive_en.ts TS_FILES i18n/vitro-archive_pt.ts i18n/vitro-archive_es.ts RESOURCE_PREFIX /i18n)

if(TARGET Qt6::Test)
    enable_testing()
    qt_add_executable(tst_archive EXCLUDE_FROM_ALL tests/tst_archive.cpp ${CORE})
    target_include_directories(tst_archive PRIVATE src)
    target_compile_definitions(tst_archive PRIVATE APP_ID="${APP_ID}")
    target_compile_options(tst_archive PRIVATE -Wall -Wextra -Wno-missing-field-initializers)
    target_link_libraries(tst_archive PRIVATE ${LIBS} Qt6::Test z)
    add_test(NAME archive COMMAND tst_archive)
    set_tests_properties(archive PROPERTIES TIMEOUT 240 ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
endif()

configure_file(data/vitro-archive.desktop.in ${APP_ID}.desktop @ONLY)
configure_file(data/menu-extract.desktop.in menu-extract.desktop @ONLY)
configure_file(data/menu-compress.desktop.in menu-compress.desktop @ONLY)
install(TARGETS vitro-archive)
install(FILES ${CMAKE_BINARY_DIR}/${APP_ID}.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
install(PROGRAMS ${CMAKE_BINARY_DIR}/menu-extract.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/kio/servicemenus RENAME vitro-archive-extract.desktop)
install(PROGRAMS ${CMAKE_BINARY_DIR}/menu-compress.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/kio/servicemenus RENAME vitro-archive-compress.desktop)
install(FILES data/icon.svg DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps RENAME ${APP_ID}.svg)
