cmake_minimum_required(VERSION 3.31)

set(CMAKE_AUTOUIC ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)

# Qt 6.8 is the first version that lets a program set the color scheme of the desktop and announce a change to
# screen readers.
find_package(
    Qt6
    6.8
    REQUIRED
    COMPONENTS Widgets Network Sql Svg LinguistTools
)

set(PROJECT_SOURCES
    src/application/application.cpp
    include/application/application.hpp
    src/application/cli_parser.cpp
    include/application/cli_parser.hpp
    src/application/data_folders.cpp
    include/application/data_folders.hpp
    src/application/diagnostics_log.cpp
    include/application/diagnostics_log.hpp
    src/application/file_open_events.cpp
    include/application/file_open_events.hpp
    src/application/single_instance_guard.cpp
    include/application/single_instance_guard.hpp
    src/application/window_registry.cpp
    include/application/window_registry.hpp
    src/dialogs/about_dialog.cpp
    include/dialogs/about_dialog.hpp
    src/dialogs/advanced_filter_editor.cpp
    include/dialogs/advanced_filter_editor.hpp
    src/dialogs/advanced_filter_highlighter.cpp
    include/dialogs/advanced_filter_highlighter.hpp
    src/dialogs/column_editor.cpp
    include/dialogs/column_editor.hpp
    src/dialogs/columns_manager_dialog.cpp
    include/dialogs/columns_manager_dialog.hpp
    src/dialogs/configuration_diagnostics_dialog.cpp
    include/dialogs/configuration_diagnostics_dialog.hpp
    src/dialogs/export_dialog.cpp
    include/dialogs/export_dialog.hpp
    src/dialogs/condition_form.cpp
    include/dialogs/condition_form.hpp
    src/dialogs/time_range_fields.cpp
    include/dialogs/time_range_fields.hpp
    src/dialogs/value_list_fields.cpp
    include/dialogs/value_list_fields.hpp
    src/dialogs/filter_editor.cpp
    include/dialogs/filter_editor.hpp
    src/dialogs/highlight_rules_editor.cpp
    include/dialogs/highlight_rules_editor.hpp
    include/dialogs/input_problem.hpp
    src/dialogs/network_regex_fields.cpp
    include/dialogs/network_regex_fields.hpp
    src/dialogs/network_tls_fields.cpp
    include/dialogs/network_tls_fields.hpp
    src/dialogs/network_stream_dialog.cpp
    include/dialogs/network_stream_dialog.hpp
    src/dialogs/log_font_picker.cpp
    include/dialogs/log_font_picker.hpp
    src/dialogs/theme_fields.cpp
    include/dialogs/theme_fields.hpp
    src/dialogs/preferences_editor.cpp
    include/dialogs/preferences_editor.hpp
    src/dialogs/record_details_window.cpp
    include/dialogs/record_details_window.hpp
    src/dialogs/regex_templates_editor.cpp
    include/dialogs/regex_templates_editor.hpp
    src/dialogs/session_bundle_dialog.cpp
    include/dialogs/session_bundle_dialog.hpp
    src/dialogs/shortcuts_dialog.cpp
    include/dialogs/shortcuts_dialog.hpp
    src/docks/anchors_dock.cpp
    include/docks/anchors_dock.hpp
    src/docks/histogram_dock.cpp
    include/docks/histogram_dock.hpp
    src/docks/parse_errors_dock.cpp
    include/docks/parse_errors_dock.hpp
    src/docks/record_details_dock.cpp
    include/docks/record_details_dock.hpp
    src/docks/session_bind_context.cpp
    include/docks/session_bind_context.hpp
    src/views/column_view.cpp
    include/views/column_view.hpp
    src/views/column_width_scaler.cpp
    include/views/column_width_scaler.hpp
    src/views/field_name_column.cpp
    include/views/field_name_column.hpp
    src/views/find_bar.cpp
    include/views/find_bar.hpp
    src/views/find_record_widget.cpp
    include/views/find_record_widget.hpp
    src/views/goto_dialogs.cpp
    include/views/goto_dialogs.hpp
    src/views/goto_navigator.cpp
    include/views/goto_navigator.hpp
    src/views/histogram_widget.cpp
    include/views/histogram_widget.hpp
    src/views/jump_to_tail_pill.cpp
    include/views/jump_to_tail_pill.hpp
    src/views/level_cell_delegate.cpp
    include/views/level_cell_delegate.hpp
    src/views/log_cell_delegate.cpp
    include/views/log_cell_delegate.hpp
    src/views/log_header_view.cpp
    include/views/log_header_view.hpp
    src/views/log_session_view.cpp
    include/views/log_session_view.hpp
    src/views/log_table_view.cpp
    include/views/log_table_view.hpp
    src/views/merged_logs_notice.cpp
    src/views/no_rows_notice.cpp
    src/views/open_failure_strip.cpp
    src/views/progress_strip.cpp
    src/views/tab_notice_area.cpp
    src/views/overview_rail_widget.cpp
    include/views/merged_logs_notice.hpp
    include/views/no_rows_notice.hpp
    include/views/open_failure_strip.hpp
    include/views/progress_strip.hpp
    include/views/tab_commands.hpp
    include/views/tab_notice_area.hpp
    include/views/overview_rail_widget.hpp
    src/views/record_details_widget.cpp
    include/views/record_details_widget.hpp
    src/views/start_page.cpp
    include/views/start_page.hpp
    include/views/tab_ui_state.hpp
    src/session/filter_title.cpp
    include/session/filter_title.hpp
    src/session/cell_filter.cpp
    src/session/column_merge.cpp
    include/session/cell_filter.hpp
    include/session/column_merge.hpp
    src/session/filter_validation.cpp
    include/session/filter_validation.hpp
    src/session/input_files.cpp
    include/session/input_files.hpp
    src/session/live_stream.cpp
    include/session/live_stream.hpp
    src/session/recent_session_list.cpp
    include/session/recent_session_list.hpp
    src/session/removed_anchors.cpp
    src/session/session_filter.cpp
    include/session/removed_anchors.hpp
    include/session/session_filter.hpp
    src/session/stream_pause_scope.cpp
    include/session/stream_pause_scope.hpp
    src/session/log_session.cpp
    include/session/log_session.hpp
    src/session/open_failure.cpp
    include/session/log_session_presentation.hpp
    include/session/open_failure.hpp
    src/session/session_exporter.cpp
    include/session/session_exporter.hpp
    src/session/session_description.cpp
    include/session/session_description.hpp
    src/session/session_filters.cpp
    include/session/session_filters.hpp
    src/session/find_matches.cpp
    include/session/find_matches.hpp
    src/session/highlight_delay.cpp
    include/session/highlight_delay.hpp
    src/session/session_source.cpp
    include/session/session_source.hpp
    include/session/saved_window.hpp
    src/session/session_database.cpp
    include/session/session_database.hpp
    src/session/session_loader.cpp
    include/session/session_loader.hpp
    src/session/session_store.cpp
    include/session/session_store.hpp
    src/session/source_label.cpp
    include/session/source_label.hpp
    src/models/anchor_manager.cpp
    include/models/anchor_manager.hpp
    include/models/bounded_batch_queue.hpp
    src/models/find_matcher.cpp
    include/models/find_matcher.hpp
    include/models/find_query.hpp
    src/models/header_appearance.cpp
    include/models/header_appearance.hpp
    src/models/highlight_rule_set.cpp
    include/models/highlight_rule_set.hpp
    src/models/histogram_model.cpp
    include/models/histogram_model.hpp
    src/models/level_column.cpp
    include/models/level_column.hpp
    src/models/log_filter_model.cpp
    include/models/log_filter_model.hpp
    src/models/log_model.cpp
    include/models/log_model.hpp
    src/models/parse_error_model.cpp
    include/models/parse_error_model.hpp
    src/models/overview_rail_model.cpp
    include/models/overview_rail_model.hpp
    src/models/qt_streaming_log_sink.cpp
    include/models/qt_streaming_log_sink.hpp
    src/models/row_anchors.cpp
    include/models/row_anchors.hpp
    src/models/column_alignment.cpp
    include/models/column_alignment.hpp
    src/models/row_appearance.cpp
    include/models/row_appearance.hpp
    include/models/row_batch_receiver.hpp
    src/models/row_order_proxy_model.cpp
    include/models/row_order_proxy_model.hpp
    src/theme/application_appearance.cpp
    include/theme/application_appearance.hpp
    src/theme/color_math.cpp
    include/theme/color_math.hpp
    src/theme/dark_outline_style.cpp
    include/theme/dark_outline_style.hpp
    src/theme/icon_loader.cpp
    include/theme/icon_loader.hpp
    src/theme/log_font.cpp
    include/theme/log_font.hpp
    src/theme/system_color_scheme.cpp
    include/theme/system_color_scheme.hpp
    src/theme/anchor_colors.cpp
    include/theme/anchor_colors.hpp
    src/theme/theme_control.cpp
    src/theme/theme_store.cpp
    include/theme/theme_control.hpp
    include/theme/theme_store.hpp
    src/theme/theme_palette.cpp
    include/theme/theme_palette.hpp
    src/theme/theme_style.cpp
    include/theme/theme_style.hpp
    src/theme/themed_icons.cpp
    include/theme/themed_icons.hpp
    src/settings/app_settings.cpp
    include/settings/app_settings.hpp
    src/settings/remembered_state.cpp
    include/settings/remembered_state.hpp
    src/settings/sync_store.cpp
    include/settings/sync_store.hpp
    include/support/close_on_escape.hpp
    include/support/content_window.hpp
    src/support/column_labels.cpp
    src/support/content_window.cpp
    include/support/column_labels.hpp
    include/support/column_type_mismatch.hpp
    include/support/column_type_name.hpp
    include/support/diagnostics_loggers.hpp
    include/support/log_warning.hpp
    src/support/keyboard_menu.cpp
    include/support/keyboard_menu.hpp
    include/support/menu_text.hpp
    src/support/muted_label.cpp
    include/support/muted_label.hpp
    include/support/qstring_path.hpp
    include/support/readable_amount.hpp
    src/support/similar_name.cpp
    include/support/similar_name.hpp
    include/support/scoped_connections.hpp
    src/support/time_zones.cpp
    include/support/time_zones.hpp
    src/support/translations.cpp
    include/support/translations.hpp
    include/support/user_file_library.hpp
    include/support/user_prompts.hpp
    src/support/user_file_library.cpp
    include/support/uuid_utils.hpp
    src/support/wrapping_layout.cpp
    include/support/wrapping_layout.hpp
    src/support/disabled_reason.cpp
    include/support/disabled_reason.hpp
    src/dialogs/dialog_prompts.cpp
    include/dialogs/dialog_prompts.hpp
    src/tabs/drop_areas.cpp
    include/tabs/drop_areas.hpp
    src/tabs/session_archive.cpp
    include/tabs/session_archive.hpp
    src/tabs/session_opener.cpp
    include/tabs/session_opener.hpp
    src/tabs/session_tabs.cpp
    include/tabs/session_tabs.hpp
    src/tabs/tab_menus.cpp
    include/tabs/tab_menus.hpp
    src/tabs/tab_notices.cpp
    include/tabs/tab_notices.hpp
    include/tabs/window_services.hpp
    src/commands/action_hints.cpp
    include/commands/action_hints.hpp
    src/commands/column_menus.cpp
    include/commands/column_menus.hpp
    src/commands/export_actions.cpp
    include/commands/export_actions.hpp
    src/commands/filter_controller.cpp
    include/commands/filter_controller.hpp
    src/commands/find_controller.cpp
    include/commands/find_controller.hpp
    src/commands/help_actions.cpp
    include/commands/help_actions.hpp
    src/commands/highlight_rules_controller.cpp
    include/commands/highlight_rules_controller.hpp
    src/commands/menu_roles.cpp
    include/commands/menu_roles.hpp
    src/commands/recent_sessions_menu.cpp
    include/commands/recent_sessions_menu.hpp
    src/commands/record_details_controller.cpp
    include/commands/record_details_controller.hpp
    src/commands/rotation_actions.cpp
    include/commands/rotation_actions.hpp
    src/commands/row_actions.cpp
    include/commands/row_actions.hpp
    src/commands/view_actions.cpp
    include/commands/view_actions.hpp
    src/window/main_toolbar.cpp
    include/window/main_toolbar.hpp
    src/window/main_window.cpp
    include/window/main_window.hpp
    src/window/pane_navigator.cpp
    include/window/pane_navigator.hpp
    src/window/progress_presenter.cpp
    include/window/progress_presenter.hpp
    src/window/status_panel.cpp
    include/window/status_panel.hpp
    src/window/stream_controls.cpp
    include/window/stream_controls.hpp
    src/window/window_docks.cpp
    include/window/window_docks.hpp
    src/window/window_title.cpp
    include/window/window_title.hpp
    src/settings/regex_template_registry.cpp
    include/settings/regex_template_registry.hpp
    src/settings/shortcut_catalog.cpp
    include/settings/shortcut_catalog.hpp
)

qt_add_library(logapp STATIC ${PROJECT_SOURCES})

target_include_directories(logapp PUBLIC ./include)

target_link_libraries(
    logapp
    PUBLIC Qt6::Widgets Qt6::Network Qt6::Sql Qt6::Svg loglib project_warnings
)

# The English plural forms. After a change of a text with `%n`, build the target `update_translations` and fill in the
# new entries of the file. The compiled file is a resource of the library.
qt_add_translations(
    logapp
    TS_FILES translations/structured_log_viewer_en.ts
    LUPDATE_OPTIONS -pluralonly -no-obsolete -locations none
)

qt_add_resources(RESOURCES ${CMAKE_CURRENT_SOURCE_DIR}/../resources/resources.qrc)
qt_add_executable(StructuredLogViewer MANUAL_FINALIZATION src/application/main.cpp ${RESOURCES})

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
