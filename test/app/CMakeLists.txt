cmake_minimum_required(VERSION 3.31)

# `Network` / `Svg` are required at this scope because logapp now
# PUBLIC-links both: `QHostAddress` validates the network-stream
# dialog's bind-address, and `QSvgRenderer` powers the themed-icon
# loader behind the primary toolbar. The Qt CMake auto-finalizer
# walks transitive dependencies and warns on missing targets
# otherwise; pulling the find_package up here keeps the warning
# silent without bloating the tests' own dependency surface.
find_package(
    Qt6
    6.8
    REQUIRED
    COMPONENTS Test Widgets Network Sql Svg
)

set(CMAKE_AUTOMOC ON)

qt_add_resources(RESOURCES
    ${CMAKE_CURRENT_SOURCE_DIR}/../../resources/resources.qrc
    ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/fixtures.qrc
)
# Shared fixtures and the AppTestBase QtTest base class for the GUI test executables. Every executable that drives a
# MainWindow links it.
qt_add_library(apptest_support STATIC src/apptest_support.cpp include/apptest_support.hpp include/test_window.hpp)
target_include_directories(apptest_support PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_SOURCE_DIR}/lib/include)
target_link_libraries(
    apptest_support
    PUBLIC Qt6::Test Qt6::Widgets logapp test_common ZLIB::ZLIB
)

# The MainWindow tests are split into one QtTest executable per area, so each stays quick and can be rerun on its own.
# The helper classes live in apptest_support. The tests only read the embedded fixtures, so every executable gets the
# resource file. WORKING_DIRECTORY is pinned to the binary directory so `MainWindow::InitializeTimezoneDatabase`
# (called from the QtTest `initTestCase` slot) resolves the staged `tzdata/` against the binary's directory.
foreach(
    AREA
    streaming
    files
    columns
    filters
    sessions
    recents
    main_window
)
    set(TARGET_NAME apptest_${AREA})
    qt_add_executable(${TARGET_NAME} src/${TARGET_NAME}_test.cpp ${RESOURCES})
    # The test translation units are large; MSVC's COFF object files hit the 65536-section limit without `/bigobj`.
    # GCC / clang cost nothing here.
    if(MSVC)
        target_compile_options(${TARGET_NAME} PRIVATE /bigobj)
    endif()
    target_link_libraries(${TARGET_NAME} PRIVATE apptest_support)
    add_test(NAME ${TARGET_NAME} COMMAND ${TARGET_NAME} WORKING_DIRECTORY $<TARGET_FILE_DIR:${TARGET_NAME}>)
endforeach()

# Separate executable for the GUI-path throughput benchmark. Kept out of
# the default ctest run via the `benchmark` label (mirrors the lib test
# tree's convention): `ctest -L benchmark` to include it,
# `ctest -LE benchmark` to skip it.
qt_add_executable(apptest_bench src/benchmark_main_window.cpp)

target_link_libraries(apptest_bench PRIVATE Qt6::Test logapp test_common apptest_support)

target_include_directories(apptest_bench PRIVATE include ${CMAKE_SOURCE_DIR}/lib/include)

add_test(NAME apptest_bench COMMAND apptest_bench WORKING_DIRECTORY $<TARGET_FILE_DIR:apptest_bench>)
set_tests_properties(apptest_bench PROPERTIES LABELS "benchmark")

# Tab-switch activation benchmark. Labelled `benchmark` so the ordinary
# `release` test preset skips it; `release-benchmark` runs it.
qt_add_executable(apptest_session_tabs_bench src/benchmark_session_tabs.cpp)

target_link_libraries(apptest_session_tabs_bench PRIVATE apptest_support)

add_test(
    NAME apptest_session_tabs_bench
    COMMAND apptest_session_tabs_bench
    WORKING_DIRECTORY $<TARGET_FILE_DIR:apptest_session_tabs_bench>
)
set_tests_properties(apptest_session_tabs_bench PROPERTIES LABELS "benchmark")
# Console subsystem so CTest captures QtTest and WARN-line output on Windows.
set_target_properties(apptest_session_tabs_bench PROPERTIES WIN32_EXECUTABLE FALSE)

# Loads a file into a whole main window. It runs in the normal benchmark run, and with a file of about 1 GB under the
# label of the gigabyte tier.
qt_add_executable(apptest_window_load_bench src/benchmark_window_load.cpp)

target_link_libraries(apptest_window_load_bench PRIVATE apptest_support)

add_test(
    NAME apptest_window_load_bench
    COMMAND apptest_window_load_bench
    WORKING_DIRECTORY $<TARGET_FILE_DIR:apptest_window_load_bench>
)
set_tests_properties(apptest_window_load_bench PROPERTIES LABELS "benchmark")
add_test(
    NAME apptest_window_load_bench_1gb
    COMMAND apptest_window_load_bench
    WORKING_DIRECTORY $<TARGET_FILE_DIR:apptest_window_load_bench>
)
set_tests_properties(
    apptest_window_load_bench_1gb
    PROPERTIES LABELS "benchmark-1gb" ENVIRONMENT "WINDOW_LOAD_BENCH_ROWS=2500000"
)
# Console subsystem so CTest captures the figures on Windows.
set_target_properties(apptest_window_load_bench PROPERTIES WIN32_EXECUTABLE FALSE)

# Unit tests for the BoundedBatchQueue primitive (pure C++; no Qt event
# loop needed). Kept in its own executable so the back-pressure tests do
# not pull in the GUI fixture loader.
qt_add_executable(apptest_queue src/test_bounded_batch_queue.cpp)

target_link_libraries(apptest_queue PRIVATE Qt6::Test logapp test_common)

target_include_directories(apptest_queue PRIVATE ${CMAKE_SOURCE_DIR}/lib/include)

add_test(NAME apptest_queue COMMAND apptest_queue WORKING_DIRECTORY $<TARGET_FILE_DIR:apptest_queue>)

qt_add_executable(apptest_color_math src/test_color_math.cpp)
target_link_libraries(apptest_color_math PRIVATE Qt6::Test Qt6::Widgets logapp)
add_test(NAME apptest_color_math COMMAND apptest_color_math WORKING_DIRECTORY $<TARGET_FILE_DIR:apptest_color_math>)

qt_add_resources(THEME_STYLE_RESOURCES ${CMAKE_CURRENT_SOURCE_DIR}/../../resources/resources.qrc)
qt_add_executable(apptest_theme_style src/test_theme_style.cpp ${THEME_STYLE_RESOURCES})
target_link_libraries(apptest_theme_style PRIVATE Qt6::Test Qt6::Widgets logapp)
target_include_directories(apptest_theme_style PRIVATE ${CMAKE_SOURCE_DIR}/lib/include)
add_test(NAME apptest_theme_style COMMAND apptest_theme_style WORKING_DIRECTORY $<TARGET_FILE_DIR:apptest_theme_style>)

qt_add_executable(apptest_user_file_library src/test_user_file_library.cpp)
target_link_libraries(apptest_user_file_library PRIVATE Qt6::Test Qt6::Widgets logapp)
target_include_directories(apptest_user_file_library PRIVATE ${CMAKE_SOURCE_DIR}/lib/include)
add_test(
    NAME apptest_user_file_library
    COMMAND apptest_user_file_library
    WORKING_DIRECTORY $<TARGET_FILE_DIR:apptest_user_file_library>
)

qt_add_resources(THEME_STORE_RESOURCES ${CMAKE_CURRENT_SOURCE_DIR}/../../resources/resources.qrc)
qt_add_executable(apptest_theme_store src/test_theme_store.cpp ${THEME_STORE_RESOURCES})
target_link_libraries(apptest_theme_store PRIVATE Qt6::Test Qt6::Widgets logapp)
target_include_directories(apptest_theme_store PRIVATE ${CMAKE_SOURCE_DIR}/lib/include)
add_test(NAME apptest_theme_store COMMAND apptest_theme_store WORKING_DIRECTORY $<TARGET_FILE_DIR:apptest_theme_store>)

# Unit tests for ThemeControl. Needs a QApplication (palette + setStyle)
# and the built-in theme JSONs from resources.qrc, so it links the
# resources separately.
qt_add_resources(THEME_RESOURCES ${CMAKE_CURRENT_SOURCE_DIR}/../../resources/resources.qrc)
qt_add_executable(apptest_theme src/test_theme_control.cpp ${THEME_RESOURCES})

target_link_libraries(apptest_theme PRIVATE Qt6::Test Qt6::Widgets logapp apptest_support)

target_include_directories(apptest_theme PRIVATE ${CMAKE_SOURCE_DIR}/lib/include)

add_test(NAME apptest_theme COMMAND apptest_theme WORKING_DIRECTORY $<TARGET_FILE_DIR:apptest_theme>)

# How the application takes the look of a theme. Needs a QApplication and the built-in themes.
qt_add_resources(APPEARANCE_RESOURCES ${CMAKE_CURRENT_SOURCE_DIR}/../../resources/resources.qrc)
qt_add_executable(apptest_appearance src/test_application_appearance.cpp ${APPEARANCE_RESOURCES})

target_link_libraries(apptest_appearance PRIVATE Qt6::Test Qt6::Widgets logapp apptest_support)

target_include_directories(apptest_appearance PRIVATE ${CMAKE_SOURCE_DIR}/lib/include)

add_test(NAME apptest_appearance COMMAND apptest_appearance WORKING_DIRECTORY $<TARGET_FILE_DIR:apptest_appearance>)

# Unit tests for the histogram / activity-rate strip (ROADMAP item 2).
# Focused binary so the histogram concern doesn't inflate the
# other GUI test executables. Runs the same offscreen QPA pattern.
# It has the built-in themes, because the bars take their colors from them.
qt_add_resources(HISTOGRAM_TEST_RESOURCES ${CMAKE_CURRENT_SOURCE_DIR}/../../resources/resources.qrc)
qt_add_executable(apptest_histogram src/test_histogram_dock.cpp ${HISTOGRAM_TEST_RESOURCES})

target_link_libraries(apptest_histogram PRIVATE Qt6::Test Qt6::Widgets logapp apptest_support)

target_include_directories(apptest_histogram PRIVATE ${CMAKE_SOURCE_DIR}/lib/include)

add_test(NAME apptest_histogram COMMAND apptest_histogram WORKING_DIRECTORY $<TARGET_FILE_DIR:apptest_histogram>)

# Unit tests for the match overview rail (ROADMAP item 13). Same
# concern-per-binary pattern as `apptest_histogram`: keeps the
# other GUI test executables lean and lets `ctest -R apptest_overview_rail`
# rerun just this concern.
#
# Links the built-in theme JSONs from `resources.qrc` so the paint
# tests can load the real Dark / Light themes via
# `ThemeControl::SetActiveSelection` and assert contrast against a
# realistic palette (not the offscreen QPA's blank fallback).
qt_add_resources(RAIL_TEST_RESOURCES ${CMAKE_CURRENT_SOURCE_DIR}/../../resources/resources.qrc)
qt_add_executable(apptest_overview_rail src/test_overview_rail.cpp ${RAIL_TEST_RESOURCES})

target_link_libraries(apptest_overview_rail PRIVATE Qt6::Test Qt6::Widgets logapp apptest_support)

target_include_directories(apptest_overview_rail PRIVATE ${CMAKE_SOURCE_DIR}/lib/include)

add_test(
    NAME apptest_overview_rail
    COMMAND apptest_overview_rail
    WORKING_DIRECTORY $<TARGET_FILE_DIR:apptest_overview_rail>
)

# Focused tests for `HighlightRuleSet` (ROADMAP item 3). Kept out
# of the other GUI test executables so `ctest -R apptest_highlight_rules`
# reruns just this concern; mirrors the histogram / overview-rail
# split.
qt_add_executable(apptest_highlight_rules src/test_highlight_rule_set.cpp)

target_link_libraries(apptest_highlight_rules PRIVATE Qt6::Test Qt6::Widgets logapp apptest_support)

target_include_directories(apptest_highlight_rules PRIVATE ${CMAKE_SOURCE_DIR}/lib/include)

add_test(
    NAME apptest_highlight_rules
    COMMAND apptest_highlight_rules
    WORKING_DIRECTORY $<TARGET_FILE_DIR:apptest_highlight_rules>
)

# ScopedConnections RAII helper (task 1.4). Pure QObject / signal
# plumbing so no widgets, tzdata, or resources are required.
qt_add_executable(apptest_scoped_connections src/test_scoped_connections.cpp)

target_link_libraries(apptest_scoped_connections PRIVATE Qt6::Test logapp)

target_include_directories(apptest_scoped_connections PRIVATE ${CMAKE_SOURCE_DIR}/lib/include)

add_test(
    NAME apptest_scoped_connections
    COMMAND apptest_scoped_connections
    WORKING_DIRECTORY $<TARGET_FILE_DIR:apptest_scoped_connections>
)

# Focused characterization + direct `LogSession` / `LogSessionView`
# / `SessionBindContext` / tab test targets
# for the MainWindow-architecture / multi-source-tabs feature (see
# `tasks/tasks-main-window-session-tabs.md` §1.9). Phase 1 seeds a
# minimal test per binary; later phases grow each file into the
# authoritative coverage venue for its concern instead of extending
# the `apptest_*` executables.
qt_add_executable(apptest_log_session_lifecycle src/log_session_lifecycle_test.cpp)
target_link_libraries(apptest_log_session_lifecycle PRIVATE Qt6::Test Qt6::Widgets logapp apptest_support)
target_include_directories(apptest_log_session_lifecycle PRIVATE ${CMAKE_SOURCE_DIR}/lib/include)
add_test(
    NAME apptest_log_session_lifecycle
    COMMAND apptest_log_session_lifecycle
    WORKING_DIRECTORY $<TARGET_FILE_DIR:apptest_log_session_lifecycle>
)

qt_add_executable(apptest_log_session src/log_session_test.cpp)
target_link_libraries(
    apptest_log_session
    PRIVATE Qt6::Test Qt6::Widgets logapp test_common apptest_support
)
target_include_directories(apptest_log_session PRIVATE ${CMAKE_SOURCE_DIR}/lib/include)
add_test(NAME apptest_log_session COMMAND apptest_log_session WORKING_DIRECTORY $<TARGET_FILE_DIR:apptest_log_session>)

# The loading, the export and the saving of a session, and the parts of a tab, without a window.
foreach(
    AREA
    input_files
    parse_error_model
    session_filters
    session_loader
    session_exporter
    session_source
    session_store
    tab_notices
)
    qt_add_executable(apptest_${AREA} src/${AREA}_test.cpp)
    target_link_libraries(
        apptest_${AREA}
        PRIVATE Qt6::Test logapp test_common apptest_support ZLIB::ZLIB
    )
    target_include_directories(apptest_${AREA} PRIVATE ${CMAKE_SOURCE_DIR}/lib/include)
    add_test(NAME apptest_${AREA} COMMAND apptest_${AREA} WORKING_DIRECTORY $<TARGET_FILE_DIR:apptest_${AREA}>)
endforeach()

qt_add_executable(apptest_log_session_view src/log_session_view_test.cpp)
target_link_libraries(apptest_log_session_view PRIVATE Qt6::Test Qt6::Widgets logapp apptest_support)
target_include_directories(apptest_log_session_view PRIVATE ${CMAKE_SOURCE_DIR}/lib/include)
add_test(
    NAME apptest_log_session_view
    COMMAND apptest_log_session_view
    WORKING_DIRECTORY $<TARGET_FILE_DIR:apptest_log_session_view>
)

qt_add_executable(apptest_goto_navigator src/goto_navigator_test.cpp)
target_link_libraries(apptest_goto_navigator PRIVATE Qt6::Test Qt6::Widgets logapp apptest_support)
target_include_directories(apptest_goto_navigator PRIVATE ${CMAKE_SOURCE_DIR}/lib/include)
add_test(
    NAME apptest_goto_navigator
    COMMAND apptest_goto_navigator
    WORKING_DIRECTORY $<TARGET_FILE_DIR:apptest_goto_navigator>
)

qt_add_executable(apptest_column_view src/column_view_test.cpp)
target_link_libraries(apptest_column_view PRIVATE Qt6::Test Qt6::Widgets logapp apptest_support)
target_include_directories(apptest_column_view PRIVATE ${CMAKE_SOURCE_DIR}/lib/include)
add_test(
    NAME apptest_column_view
    COMMAND apptest_column_view
    WORKING_DIRECTORY $<TARGET_FILE_DIR:apptest_column_view>
)

qt_add_executable(apptest_tab_notice_area src/tab_notice_area_test.cpp)
target_link_libraries(apptest_tab_notice_area PRIVATE Qt6::Test Qt6::Widgets logapp apptest_support)
target_include_directories(apptest_tab_notice_area PRIVATE ${CMAKE_SOURCE_DIR}/lib/include)
add_test(
    NAME apptest_tab_notice_area
    COMMAND apptest_tab_notice_area
    WORKING_DIRECTORY $<TARGET_FILE_DIR:apptest_tab_notice_area>
)

qt_add_executable(apptest_condition_form src/condition_form_test.cpp)
target_link_libraries(apptest_condition_form PRIVATE Qt6::Test Qt6::Widgets logapp apptest_support)
target_include_directories(apptest_condition_form PRIVATE ${CMAKE_SOURCE_DIR}/lib/include)
add_test(
    NAME apptest_condition_form
    COMMAND apptest_condition_form
    WORKING_DIRECTORY $<TARGET_FILE_DIR:apptest_condition_form>
)

qt_add_executable(apptest_app_settings src/app_settings_test.cpp)
target_link_libraries(apptest_app_settings PRIVATE Qt6::Test Qt6::Widgets logapp apptest_support)
target_include_directories(apptest_app_settings PRIVATE ${CMAKE_SOURCE_DIR}/lib/include)
add_test(
    NAME apptest_app_settings
    COMMAND apptest_app_settings
    WORKING_DIRECTORY $<TARGET_FILE_DIR:apptest_app_settings>
)

qt_add_executable(apptest_dialog_prompts src/dialog_prompts_test.cpp)
target_link_libraries(apptest_dialog_prompts PRIVATE Qt6::Test Qt6::Widgets logapp apptest_support)
target_include_directories(apptest_dialog_prompts PRIVATE ${CMAKE_SOURCE_DIR}/lib/include)
add_test(
    NAME apptest_dialog_prompts
    COMMAND apptest_dialog_prompts
    WORKING_DIRECTORY $<TARGET_FILE_DIR:apptest_dialog_prompts>
)

qt_add_executable(apptest_progress_presenter src/progress_presenter_test.cpp)
target_link_libraries(apptest_progress_presenter PRIVATE Qt6::Test Qt6::Widgets logapp apptest_support)
target_include_directories(apptest_progress_presenter PRIVATE ${CMAKE_SOURCE_DIR}/lib/include)
add_test(
    NAME apptest_progress_presenter
    COMMAND apptest_progress_presenter
    WORKING_DIRECTORY $<TARGET_FILE_DIR:apptest_progress_presenter>
)

# The parts of a main window. Each is tested with a tab of its own, so these programs create no MainWindow.
set(WINDOW_PARTS
    column_menus
    export_actions
    filter_controller
    find_controller
    find_matcher
    highlight_rules_controller
    live_sessions
    recent_sessions_menu
    removed_anchors
    rotation_actions
    row_actions
    session_archive
    session_opener
    status_panel
    stream_controls
    window_docks
)
foreach(part IN LISTS WINDOW_PARTS)
    qt_add_executable(apptest_${part} src/${part}_test.cpp)
    target_link_libraries(apptest_${part} PRIVATE Qt6::Test Qt6::Widgets logapp apptest_support)
    target_include_directories(apptest_${part} PRIVATE ${CMAKE_SOURCE_DIR}/lib/include)
    add_test(NAME apptest_${part} COMMAND apptest_${part} WORKING_DIRECTORY $<TARGET_FILE_DIR:apptest_${part}>)
endforeach()

# The translations of a file that is made for the test.
qt_add_executable(apptest_translations src/translations_test.cpp)
target_link_libraries(apptest_translations PRIVATE Qt6::Test Qt6::Widgets logapp apptest_support)
target_include_directories(apptest_translations PRIVATE ${CMAKE_SOURCE_DIR}/lib/include)
qt_add_lrelease(
    TS_FILES translations/test_contexts.ts
    LRELEASE_TARGET apptest_translations_lrelease
    QM_FILES_OUTPUT_VARIABLE TEST_QM_FILES
)
qt_add_resources(
    apptest_translations
    test_translations
    PREFIX /test_translations
    BASE ${CMAKE_CURRENT_BINARY_DIR}
    FILES ${TEST_QM_FILES}
)
add_test(
    NAME apptest_translations
    COMMAND apptest_translations
    WORKING_DIRECTORY $<TARGET_FILE_DIR:apptest_translations>
)

# The icons and the built-in themes, for the tests that look at them.
qt_add_resources(ICON_RESOURCES ${CMAKE_CURRENT_SOURCE_DIR}/../../resources/resources.qrc)

qt_add_executable(apptest_application src/application_test.cpp ${ICON_RESOURCES})
target_link_libraries(apptest_application PRIVATE Qt6::Test Qt6::Widgets logapp apptest_support)
target_include_directories(apptest_application PRIVATE ${CMAKE_SOURCE_DIR}/lib/include)
add_test(NAME apptest_application COMMAND apptest_application WORKING_DIRECTORY $<TARGET_FILE_DIR:apptest_application>)

qt_add_executable(apptest_log_appearance src/log_appearance_test.cpp ${ICON_RESOURCES})
target_link_libraries(apptest_log_appearance PRIVATE Qt6::Test Qt6::Widgets logapp apptest_support)
target_include_directories(apptest_log_appearance PRIVATE ${CMAKE_SOURCE_DIR}/lib/include)
add_test(
    NAME apptest_log_appearance
    COMMAND apptest_log_appearance
    WORKING_DIRECTORY $<TARGET_FILE_DIR:apptest_log_appearance>
)

qt_add_executable(apptest_log_font src/log_font_test.cpp ${ICON_RESOURCES})
target_link_libraries(apptest_log_font PRIVATE Qt6::Test Qt6::Widgets logapp apptest_support)
target_include_directories(apptest_log_font PRIVATE ${CMAKE_SOURCE_DIR}/lib/include)
add_test(NAME apptest_log_font COMMAND apptest_log_font WORKING_DIRECTORY $<TARGET_FILE_DIR:apptest_log_font>)

qt_add_executable(apptest_dock_binding src/dock_binding_test.cpp)
target_link_libraries(apptest_dock_binding PRIVATE Qt6::Test Qt6::Widgets logapp apptest_support)
target_include_directories(apptest_dock_binding PRIVATE ${CMAKE_SOURCE_DIR}/lib/include)
add_test(
    NAME apptest_dock_binding
    COMMAND apptest_dock_binding
    WORKING_DIRECTORY $<TARGET_FILE_DIR:apptest_dock_binding>
)

qt_add_executable(apptest_session_tabs src/session_tabs_test.cpp ${ICON_RESOURCES})
target_link_libraries(
    apptest_session_tabs
    PRIVATE Qt6::Test Qt6::Widgets logapp apptest_support ZLIB::ZLIB
)
target_include_directories(apptest_session_tabs PRIVATE ${CMAKE_SOURCE_DIR}/lib/include)
add_test(
    NAME apptest_session_tabs
    COMMAND apptest_session_tabs
    WORKING_DIRECTORY $<TARGET_FILE_DIR:apptest_session_tabs>
)

qt_add_executable(apptest_histogram_filter src/histogram_filter_test.cpp)
target_link_libraries(apptest_histogram_filter PRIVATE Qt6::Test Qt6::Widgets logapp apptest_support)
target_include_directories(apptest_histogram_filter PRIVATE ${CMAKE_SOURCE_DIR}/lib/include)
add_test(
    NAME apptest_histogram_filter
    COMMAND apptest_histogram_filter
    WORKING_DIRECTORY $<TARGET_FILE_DIR:apptest_histogram_filter>
)

qt_add_executable(apptest_log_cell_delegate src/log_cell_delegate_test.cpp)
target_link_libraries(apptest_log_cell_delegate PRIVATE Qt6::Test Qt6::Widgets logapp)
add_test(
    NAME apptest_log_cell_delegate
    COMMAND apptest_log_cell_delegate
    WORKING_DIRECTORY $<TARGET_FILE_DIR:apptest_log_cell_delegate>
)

qt_add_executable(apptest_window_keyboard src/window_keyboard_test.cpp ${ICON_RESOURCES})
target_link_libraries(apptest_window_keyboard PRIVATE Qt6::Test Qt6::Widgets logapp apptest_support)
target_include_directories(apptest_window_keyboard PRIVATE ${CMAKE_SOURCE_DIR}/lib/include)
add_test(
    NAME apptest_window_keyboard
    COMMAND apptest_window_keyboard
    WORKING_DIRECTORY $<TARGET_FILE_DIR:apptest_window_keyboard>
)

qt_add_executable(apptest_window_commands src/window_commands_test.cpp ${ICON_RESOURCES})
target_link_libraries(apptest_window_commands PRIVATE Qt6::Test Qt6::Widgets logapp apptest_support)
target_include_directories(apptest_window_commands PRIVATE ${CMAKE_SOURCE_DIR}/lib/include)
add_test(
    NAME apptest_window_commands
    COMMAND apptest_window_commands
    WORKING_DIRECTORY $<TARGET_FILE_DIR:apptest_window_commands>
)

qt_add_executable(apptest_dialog_layout src/dialog_layout_test.cpp ${ICON_RESOURCES})
target_link_libraries(apptest_dialog_layout PRIVATE Qt6::Test Qt6::Widgets logapp apptest_support)
target_include_directories(apptest_dialog_layout PRIVATE ${CMAKE_SOURCE_DIR}/lib/include)
add_test(
    NAME apptest_dialog_layout
    COMMAND apptest_dialog_layout
    WORKING_DIRECTORY $<TARGET_FILE_DIR:apptest_dialog_layout>
)

qt_add_executable(apptest_drop_areas src/drop_areas_test.cpp ${ICON_RESOURCES})
target_link_libraries(apptest_drop_areas PRIVATE Qt6::Test Qt6::Widgets logapp apptest_support)
target_include_directories(apptest_drop_areas PRIVATE ${CMAKE_SOURCE_DIR}/lib/include)
add_test(NAME apptest_drop_areas COMMAND apptest_drop_areas WORKING_DIRECTORY $<TARGET_FILE_DIR:apptest_drop_areas>)

qt_add_executable(apptest_start_page src/start_page_test.cpp ${ICON_RESOURCES})
target_link_libraries(apptest_start_page PRIVATE Qt6::Test Qt6::Widgets logapp apptest_support)
target_include_directories(apptest_start_page PRIVATE ${CMAKE_SOURCE_DIR}/lib/include)
add_test(NAME apptest_start_page COMMAND apptest_start_page WORKING_DIRECTORY $<TARGET_FILE_DIR:apptest_start_page>)

qt_add_executable(apptest_similar_name src/similar_name_test.cpp)
target_link_libraries(apptest_similar_name PRIVATE Qt6::Test Qt6::Widgets logapp)
add_test(
    NAME apptest_similar_name
    COMMAND apptest_similar_name
    WORKING_DIRECTORY $<TARGET_FILE_DIR:apptest_similar_name>
)

qt_add_executable(apptest_user_data_directory src/test_user_data_directory.cpp)
target_link_libraries(apptest_user_data_directory PRIVATE Qt6::Test loglib)
target_include_directories(apptest_user_data_directory PRIVATE ${CMAKE_SOURCE_DIR}/lib/include)
add_test(
    NAME apptest_user_data_directory
    COMMAND apptest_user_data_directory
    WORKING_DIRECTORY $<TARGET_FILE_DIR:apptest_user_data_directory>
)

# GUI Export Filtered Rows vs `slp query` byte parity (tasks-slp-cli 7.17).
# Loads the shared CLI fixture through LogModel's streaming sink, builds the
# same ExportRequest the GUI would, and compares bytes with a real `slp` run.
if(SLV_BUILD_CLI)
    qt_add_executable(apptest_cli_export_parity src/test_cli_export_parity.cpp)
    target_link_libraries(apptest_cli_export_parity PRIVATE Qt6::Test Qt6::Widgets logapp apptest_support)
    target_include_directories(apptest_cli_export_parity PRIVATE ${CMAKE_SOURCE_DIR}/lib/include)
    add_dependencies(apptest_cli_export_parity slp)
    target_compile_definitions(
        apptest_cli_export_parity
        PRIVATE "SLP_EXECUTABLE=\"$<TARGET_FILE:slp>\"" "SLP_FIXTURES_DIR=\"${CMAKE_SOURCE_DIR}/test/cli/fixtures\""
    )
    add_test(
        NAME apptest_cli_export_parity
        COMMAND apptest_cli_export_parity
        WORKING_DIRECTORY $<TARGET_FILE_DIR:apptest_cli_export_parity>
    )
    set_tests_properties(apptest_cli_export_parity PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

    # `slp --save-session` / `--save-columns` / `--config` against a real MainWindow
    # (tasks-slp-cli 11.6). MainWindow needs the built-in themes from resources.qrc.
    qt_add_resources(SESSION_ROUNDTRIP_RESOURCES ${CMAKE_CURRENT_SOURCE_DIR}/../../resources/resources.qrc)
    qt_add_executable(apptest_cli_session_roundtrip src/test_cli_session_roundtrip.cpp ${SESSION_ROUNDTRIP_RESOURCES})
    target_link_libraries(apptest_cli_session_roundtrip PRIVATE Qt6::Test Qt6::Widgets logapp apptest_support)
    target_include_directories(apptest_cli_session_roundtrip PRIVATE ${CMAKE_SOURCE_DIR}/lib/include)
    add_dependencies(apptest_cli_session_roundtrip slp)
    target_compile_definitions(
        apptest_cli_session_roundtrip
        PRIVATE "SLP_EXECUTABLE=\"$<TARGET_FILE:slp>\"" "SLP_FIXTURES_DIR=\"${CMAKE_SOURCE_DIR}/test/cli/fixtures\""
    )
    add_test(
        NAME apptest_cli_session_roundtrip
        COMMAND apptest_cli_session_roundtrip
        WORKING_DIRECTORY $<TARGET_FILE_DIR:apptest_cli_session_roundtrip>
    )
    set_tests_properties(apptest_cli_session_roundtrip PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    # Console subsystem so CTest captures QtTest output on Windows.
    set_target_properties(apptest_cli_session_roundtrip PROPERTIES WIN32_EXECUTABLE FALSE)
endif()

# The bundled zlib and similar libraries must stay private to the program, or Qt uses them in place of those of the
# system. This fails also in a build without LTO, where it does not crash.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_test(
        NAME exported_symbols
        COMMAND
            ${CMAKE_COMMAND} -DNM=${CMAKE_NM} -DPROGRAM=$<TARGET_FILE:StructuredLogViewer> -P
            ${PROJECT_SOURCE_DIR}/scripts/check-exported-symbols.cmake
    )
endif()
