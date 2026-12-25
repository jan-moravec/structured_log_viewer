cmake_minimum_required(VERSION 3.31)

set(CMAKE_AUTOUIC ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)

# Qt 6.1+ is required: `QHeaderView::initStyleOptionForIndex` (used by
# `LogHeaderView` to centre icon-only sections) is Qt 6.0+, and the
# project relies on Qt6 idioms throughout (`qt_add_library`,
# `qt_add_executable`, MOC's `Q_OBJECT` private-signal contract, etc.).
find_package(Qt6 6.1 REQUIRED COMPONENTS Widgets Network Svg)

set(PROJECT_SOURCES
    src/main_window.cpp
    include/main_window.hpp
    src/log_model.cpp
    include/log_model.hpp
    src/anchor_manager.cpp
    include/anchor_manager.hpp
    src/anchors_dock.cpp
    include/anchors_dock.hpp
    include/row_batch_receiver.hpp
    include/column_type_name.hpp
    src/qt_streaming_log_sink.cpp
    include/qt_streaming_log_sink.hpp
    include/bounded_batch_queue.hpp
    src/log_table_view.cpp
    include/log_table_view.hpp
    src/find_record_widget.cpp
    include/find_record_widget.hpp
    src/find_dock.cpp
    include/find_dock.hpp
    src/histogram_dock.cpp
    include/histogram_dock.hpp
    src/histogram_model.cpp
    include/histogram_model.hpp
    src/histogram_widget.cpp
    include/histogram_widget.hpp
    src/overview_rail_model.cpp
    include/overview_rail_model.hpp
    src/overview_rail_widget.cpp
    include/overview_rail_widget.hpp
    src/icon_loader.cpp
    include/icon_loader.hpp
    src/jump_to_tail_pill.cpp
    include/jump_to_tail_pill.hpp
    src/log_cell_delegate.cpp
    include/log_cell_delegate.hpp
    src/level_cell_delegate.cpp
    include/level_cell_delegate.hpp
    src/highlight_rule_set.cpp
    include/highlight_rule_set.hpp
    src/highlight_rules_editor.cpp
    include/highlight_rules_editor.hpp
    src/parse_errors_dock.cpp
    include/parse_errors_dock.hpp
    src/log_filter_model.cpp
    include/log_filter_model.hpp
    src/row_order_proxy_model.cpp
    include/row_order_proxy_model.hpp
    src/filter_editor.cpp
    include/filter_editor.hpp
    src/advanced_filter_editor.cpp
    include/advanced_filter_editor.hpp
    src/advanced_filter_highlighter.cpp
    include/advanced_filter_highlighter.hpp
    src/preferences_editor.cpp
    include/preferences_editor.hpp
    src/dark_outline_style.cpp
    include/dark_outline_style.hpp
    src/theme_control.cpp
    include/theme_control.hpp
    src/streaming_control.cpp
    include/streaming_control.hpp
    src/network_stream_dialog.cpp
    include/network_stream_dialog.hpp
    src/regex_template_registry.cpp
    include/regex_template_registry.hpp
    src/regex_templates_editor.cpp
    include/regex_templates_editor.hpp
    src/configuration_diagnostics_dialog.cpp
    include/configuration_diagnostics_dialog.hpp
    src/column_editor.cpp
    include/column_editor.hpp
    src/columns_manager_dialog.cpp
    include/columns_manager_dialog.hpp
    src/export_dialog.cpp
    include/export_dialog.hpp
    src/session_bundle_dialog.cpp
    include/session_bundle_dialog.hpp
    src/record_detail_widget.cpp
    include/record_detail_widget.hpp
    src/record_detail_dock.cpp
    include/record_detail_dock.hpp
    src/record_detail_window.cpp
    include/record_detail_window.hpp
    src/session_history_manager.cpp
    include/session_history_manager.hpp
    src/workspace_persistence.cpp
    include/workspace_persistence.hpp
    src/window_registry.cpp
    include/window_registry.hpp
    src/single_instance_guard.cpp
    include/single_instance_guard.hpp
    src/shortcut_catalog.cpp
    include/shortcut_catalog.hpp
    src/shortcuts_dialog.cpp
    include/shortcuts_dialog.hpp
    src/log_session.cpp
    include/log_session.hpp
    include/log_session_presentation.hpp
    src/session_operation_controller.cpp
    include/session_operation_controller.hpp
    src/log_session_view.cpp
    include/log_session_view.hpp
    include/scoped_connections.hpp
    include/diagnostics_loggers.hpp
    src/session_bind_context.cpp
    include/session_bind_context.hpp
    include/uuid_utils.hpp
    include/close_on_escape.hpp
    include/qstring_path.hpp
    include/log_warning.hpp
    include/menu_text.hpp
    include/cli_parser.hpp
)

qt_add_library(logapp STATIC ${PROJECT_SOURCES})

target_include_directories(logapp PUBLIC ./include)

target_link_libraries(
    logapp
    PUBLIC Qt6::Widgets Qt6::Network Qt6::Svg loglib project_warnings
)

qt_add_resources(RESOURCES ${CMAKE_CURRENT_SOURCE_DIR}/../resources/resources.qrc)
qt_add_executable(StructuredLogViewer MANUAL_FINALIZATION src/main.cpp ${RESOURCES})

target_link_libraries(StructuredLogViewer PUBLIC logapp)
target_compile_definitions(StructuredLogViewer PRIVATE "SLV_VERSION_STRING=\"${PROJECT_VERSION}\"")

set_target_properties(
    StructuredLogViewer
    PROPERTIES
        ${BUNDLE_ID_OPTION} MACOSX_BUNDLE_BUNDLE_VERSION
        ${PROJECT_VERSION} MACOSX_BUNDLE_SHORT_VERSION_STRING
        ${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR} MACOSX_BUNDLE
        TRUE WIN32_EXECUTABLE
        TRUE
)

# On macOS the executable runs from <App>.app/Contents/MacOS/, so the tzdata
# directory that FetchDependencies.cmake copies next to the build output is not
# reachable at runtime. Mirror it into the bundle's Contents/Resources so the
# application can find it via QCoreApplication::applicationDirPath().
if(APPLE)
    add_custom_command(
        TARGET StructuredLogViewer
        POST_BUILD
        COMMAND
            ${CMAKE_COMMAND} -E copy_directory ${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/tzdata
            $<TARGET_BUNDLE_CONTENT_DIR:StructuredLogViewer>/Resources/tzdata
        COMMENT "Copying tzdata into macOS app bundle Resources"
        VERBATIM
    )
endif()

include(GNUInstallDirs)
install(
    TARGETS StructuredLogViewer
    BUNDLE DESTINATION .
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)

# On Windows the TBB runtime DLL (tbb12.dll) is loaded from the directory next to the
# executable. Copy it into the build tree so the binary can be launched directly from
# build/, and install it next to the binary so the packaged release works too. On
# non-Windows platforms TBB::tbb is resolved via rpath (FetchContent build) or distro
# library paths (USE_SYSTEM_TBB=ON), so no copy step is needed.
if(WIN32)
    add_custom_command(
        TARGET StructuredLogViewer
        POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:TBB::tbb> $<TARGET_FILE_DIR:StructuredLogViewer>
        COMMENT "Copying TBB runtime DLL next to StructuredLogViewer.exe"
        VERBATIM
    )

    install(FILES $<TARGET_FILE:TBB::tbb> DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

# Ship the MSVC runtime DLLs (msvcp140*, vcruntime140*, concrt140*)
# app-locally so the zip is portable without the user installing the
# VC++ redist. `_LIBS_SKIP=TRUE` suppresses the module's own install
# rule — we stage via POST_BUILD and install ourselves so the layout
# matches the other runtime DLLs (TBB, OpenSSL).
if(WIN32 AND MSVC)
    set(CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS_SKIP TRUE)
    set(CMAKE_INSTALL_DEBUG_LIBRARIES FALSE)
    include(InstallRequiredSystemLibraries)
    if(CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS)
        message(STATUS "MSVC runtime DLLs (staged next to ${PROJECT_NAME}): ${CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS}")
        add_custom_command(
            TARGET StructuredLogViewer
            POST_BUILD
            COMMAND
                ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS}
                $<TARGET_FILE_DIR:StructuredLogViewer>
            COMMENT "Copying MSVC runtime DLLs next to StructuredLogViewer.exe"
            VERBATIM
        )
        install(PROGRAMS ${CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS} DESTINATION ${CMAKE_INSTALL_BINDIR})
    else()
        message(
            WARNING
            "InstallRequiredSystemLibraries resolved no MSVC runtime DLLs; binary will require system VC++ redist."
        )
    endif()
endif()

# With LOGLIB_NETWORK_TLS=ON, ship libssl/libcrypto next to the exe.
# find_package(OpenSSL) only locates the import libraries; the
# runtime DLLs live in `<root>/bin`, derived from OPENSSL_INCLUDE_DIR.
if(WIN32 AND LOGLIB_NETWORK_TLS)
    get_filename_component(OPENSSL_BIN_HINT "${OPENSSL_INCLUDE_DIR}/../bin" ABSOLUTE)
    find_file(
        OPENSSL_DLL_LIBSSL
        NAMES libssl-3-x64.dll libssl-3.dll libssl.dll
        PATHS "${OPENSSL_BIN_HINT}"
        NO_DEFAULT_PATH
    )
    find_file(
        OPENSSL_DLL_LIBCRYPTO
        NAMES libcrypto-3-x64.dll libcrypto-3.dll libcrypto.dll
        PATHS "${OPENSSL_BIN_HINT}"
        NO_DEFAULT_PATH
    )
    if(OPENSSL_DLL_LIBSSL AND OPENSSL_DLL_LIBCRYPTO)
        message(STATUS "OpenSSL runtime DLLs: ${OPENSSL_DLL_LIBSSL}, ${OPENSSL_DLL_LIBCRYPTO}")
        add_custom_command(
            TARGET StructuredLogViewer
            POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${OPENSSL_DLL_LIBSSL}" $<TARGET_FILE_DIR:StructuredLogViewer>
            COMMAND
                ${CMAKE_COMMAND} -E copy_if_different "${OPENSSL_DLL_LIBCRYPTO}" $<TARGET_FILE_DIR:StructuredLogViewer>
            COMMENT "Copying OpenSSL runtime DLLs next to StructuredLogViewer.exe"
            VERBATIM
        )
        install(FILES "${OPENSSL_DLL_LIBSSL}" "${OPENSSL_DLL_LIBCRYPTO}" DESTINATION ${CMAKE_INSTALL_BINDIR})
    else()
        message(
            WARNING
            "LOGLIB_NETWORK_TLS=ON but OpenSSL runtime DLLs not found under ${OPENSSL_BIN_HINT}; "
            "binary will fail at startup with STATUS_DLL_NOT_FOUND. Set OPENSSL_ROOT_DIR or rebuild "
            "with -DLOGLIB_NETWORK_TLS=OFF."
        )
    endif()
endif()

# Aggregate third-party license texts + project LICENSE next to the
# binary. See cmake/BundleLicenses.cmake for the dep list.
bundle_third_party_licenses(StructuredLogViewer)

qt_finalize_executable(StructuredLogViewer)
