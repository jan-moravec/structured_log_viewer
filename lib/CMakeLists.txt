cmake_minimum_required(VERSION 3.31)

# Generate regex_templates_embedded.cpp from every JSON file under data/regex_templates/ at configure time. The
# generated source plays the role of a Qt resource file for the library: it lets RegexTemplateCatalog::Builtin() ship
# the built-in templates without a dependency on Qt. The generator (cmake/EmbedRegexTemplates.cmake) registers each JSON
# file as a configure-step dependency, so editing a template runs the embed step again.
include(${CMAKE_SOURCE_DIR}/cmake/EmbedRegexTemplates.cmake)
set(REGEX_TEMPLATES_EMBEDDED_SRC ${CMAKE_CURRENT_BINARY_DIR}/regex_templates_embedded.cpp)
embed_regex_templates(
    INPUT_DIR ${CMAKE_CURRENT_SOURCE_DIR}/data/regex_templates
    OUTPUT_FILE ${REGEX_TEMPLATES_EMBEDDED_SRC}
)

add_library(
    loglib
    STATIC
    # core
    src/core/bytes_producer.cpp
    src/core/c_locale_strtod.cpp
    src/core/compact_log_value.cpp
    src/core/enum_dictionary.cpp
    src/core/file_line_source.cpp
    src/core/key_index.cpp
    src/core/log_data.cpp
    src/core/log_level.cpp
    src/core/log_line.cpp
    src/core/log_value.cpp
    src/core/path_key.cpp
    src/core/row_batch.cpp
    src/core/stable_byte_arena.cpp
    src/core/stream_line_source.cpp
    src/core/version.cpp
    src/core/worker_threads.cpp
    # config
    src/config/column.cpp
    src/config/column_layout.cpp
    src/config/format_spec.cpp
    src/config/log_configuration.cpp
    src/config/session_bundle_format.cpp
    # time
    src/time/time_input.cpp
    src/time/time_zone_context.cpp
    src/time/timestamp_formatter.cpp
    src/time/timestamp_parsing.cpp
    src/time/timestamp_promotion.cpp
    # input
    src/input/decompress.cpp
    src/input/decompressed_file.cpp
    src/input/file_identity.cpp
    src/input/file_loading.cpp
    src/input/rotation_siblings.cpp
    src/input/session_bundle_reader.cpp
    src/input/source_plan.cpp
    src/input/stdin_bytes_producer.cpp
    src/input/table_loader.cpp
    src/input/tailing_bytes_producer.cpp
    src/input/tcp_server_producer.cpp
    src/core/temp_file.cpp
    src/input/udp_server_producer.cpp
    # parse
    src/parse/batch_coalescer.cpp
    src/parse/format_detection.cpp
    src/parse/formats/csv_format.cpp
    src/parse/formats/json_format.cpp
    src/parse/formats/logfmt_format.cpp
    src/parse/formats/regex_format.cpp
    src/parse/parse.cpp
    src/parse/parse_runtime.cpp
    src/parse/record_assembler.cpp
    src/parse/regex_pattern_checks.cpp
    src/parse/regex_probe.cpp
    src/parse/regex_setup.cpp
    src/parse/regex_template_catalog.cpp
    src/parse/regex_templates.cpp
    src/parse/static_parser_pipeline.cpp
    src/parse/stream_line_cutter.cpp
    src/parse/stream_record_writer.cpp
    ${REGEX_TEMPLATES_EMBEDDED_SRC}
    # table
    src/table/column_key_id_cache.cpp
    src/table/column_type_health.cpp
    src/table/column_type_inference.cpp
    src/table/enum_encoding.cpp
    src/table/level_detection.cpp
    src/table/log_table.cpp
    src/table/timestamp_backfill.cpp
    # query
    src/query/filter_compile.cpp
    src/query/level_counts.cpp
    src/query/log_string_matcher.cpp
    src/query/query_format.cpp
    src/query/query_lexer.cpp
    src/query/query_parser.cpp
    src/query/row_compare.cpp
    src/query/row_filter.cpp
    src/query/row_filter_cost.cpp
    src/query/row_filter_evaluation.cpp
    src/query/row_ordering.cpp
    src/query/time_histogram.cpp
    # output
    src/output/exports/export_sink.cpp
    src/output/exports/row_exporter.cpp
    src/output/normalized_json_row.cpp
    src/output/session_bundle.cpp
    # support
    src/support/theme.cpp
    src/support/tzdata_search.cpp
    src/support/user_paths.cpp
)

# Supported v1 headers, grouped by module. This file set is the machine-readable public API: CMake install and export
# rules consume it, and a configure-time check below fails if it drifts from the non-internal headers on disk. Internal
# headers live in an internal/ folder of each module (include/loglib/<module>/internal/). In-tree library and test/lib
# sources can include them through BASE_DIRS. They are not members of this set and must not be installed.
set(LOGLIB_PUBLIC_HEADERS
    # core
    include/loglib/core/ascii_case.hpp
    include/loglib/core/bytes_producer.hpp
    include/loglib/core/compact_log_value.hpp
    include/loglib/core/diagnostic_fields.hpp
    include/loglib/core/enum_dictionary.hpp
    include/loglib/core/error.hpp
    include/loglib/core/file_line_source.hpp
    include/loglib/core/key_index.hpp
    include/loglib/core/line_source.hpp
    include/loglib/core/log_data.hpp
    include/loglib/core/log_level.hpp
    include/loglib/core/log_line.hpp
    include/loglib/core/log_value.hpp
    include/loglib/core/path_key.hpp
    include/loglib/core/row_batch.hpp
    include/loglib/core/stop_token.hpp
    include/loglib/core/stream_line_source.hpp
    include/loglib/core/transparent_string_hash.hpp
    include/loglib/core/version.hpp
    include/loglib/core/worker_threads.hpp
    # config
    include/loglib/config/anchor_entry.hpp
    include/loglib/config/column.hpp
    include/loglib/config/column_layout.hpp
    include/loglib/config/filter_expression.hpp
    include/loglib/config/format_spec.hpp
    include/loglib/config/highlight_rule.hpp
    include/loglib/config/log_configuration.hpp
    include/loglib/config/session_bundle_format.hpp
    include/loglib/config/session_view.hpp
    include/loglib/config/source_descriptor.hpp
    # time
    include/loglib/time/source_time.hpp
    include/loglib/time/time_input.hpp
    include/loglib/time/time_zone_context.hpp
    # input
    include/loglib/input/decompressed_file.hpp
    include/loglib/input/file_loading.hpp
    include/loglib/input/source_plan.hpp
    include/loglib/input/stdin_bytes_producer.hpp
    include/loglib/input/table_loader.hpp
    include/loglib/input/tailing_bytes_producer.hpp
    include/loglib/input/tcp_server_producer.hpp
    include/loglib/input/udp_server_producer.hpp
    # parse
    include/loglib/parse/format_detection.hpp
    include/loglib/parse/parse.hpp
    include/loglib/parse/parse_sink.hpp
    include/loglib/parse/parser_options.hpp
    include/loglib/parse/regex_pattern_checks.hpp
    include/loglib/parse/regex_template_catalog.hpp
    include/loglib/parse/regex_templates.hpp
    # table
    include/loglib/table/column_type_health.hpp
    include/loglib/table/log_table.hpp
    # query
    include/loglib/query/filter_compile.hpp
    include/loglib/query/level_counts.hpp
    include/loglib/query/query_format.hpp
    include/loglib/query/query_parser.hpp
    include/loglib/query/row_filter.hpp
    include/loglib/query/row_ordering.hpp
    include/loglib/query/time_histogram.hpp
    # output
    include/loglib/output/exports/export_sink.hpp
    include/loglib/output/exports/row_exporter.hpp
    include/loglib/output/session_bundle.hpp
    # support
    include/loglib/support/theme.hpp
    include/loglib/support/tzdata_search.hpp
    include/loglib/support/user_paths.hpp
)

file(
    GLOB_RECURSE _loglib_headers_on_disk
    RELATIVE "${CMAKE_CURRENT_SOURCE_DIR}"
    CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/include/loglib/*.hpp"
)
list(TRANSFORM _loglib_headers_on_disk REPLACE "\\\\" "/")
list(FILTER _loglib_headers_on_disk EXCLUDE REGEX "/internal/")
set(_loglib_public_headers_sorted ${LOGLIB_PUBLIC_HEADERS})
list(SORT _loglib_headers_on_disk)
list(SORT _loglib_public_headers_sorted)
if(NOT _loglib_headers_on_disk STREQUAL _loglib_public_headers_sorted)
    message(
        FATAL_ERROR
        "LOGLIB_PUBLIC_HEADERS does not match non-internal headers under include/loglib/. "
        "Update the supported header set in lib/CMakeLists.txt."
    )
endif()

target_sources(loglib PUBLIC FILE_SET HEADERS BASE_DIRS include FILES ${LOGLIB_PUBLIC_HEADERS})

target_compile_features(loglib PUBLIC cxx_std_23)

# Version() is the only version surface. The string is private to this target, so dependents cannot depend on the macro
# name.
target_compile_definitions(loglib PRIVATE "LOGLIB_VERSION_STRING=\"${PROJECT_VERSION}\"")

target_link_libraries(
    loglib
    # tsl::robin_map appears in core/enum_dictionary.hpp, and jspdlog::json_logger in the options of the input and parse
    # modules. They are the third-party types in the supported header set. Their headers, and those of spdlog and fmt
    # that jspdlog needs, are installed next to loglib so the exported loglib::loglib target can compile those headers
    # without a separate find_package. jspdlog has no export set, so it is linked for the build tree only, and the
    # package config recreates the usage requirements.
    PUBLIC robin_map $<BUILD_INTERFACE:jspdlog::jspdlog>
    # $<BUILD_INTERFACE:...> keeps the private libraries off the installed link interface. cmake/LoglibInstall.cmake
    # reattaches the compiled archives as $<LINK_ONLY:...> imported targets. Header-only private libraries are compiled
    # into loglib and are not installed. The repository warning flags stay PRIVATE so that installing or consuming
    # loglib does not export the project_warnings policy to downstream targets.
    # mio backs the memory mapping of FileLineSource. The public header holds an incomplete Backing type, so mio stays
    # private.
    # date and date-tz back TimeZoneContext and timestamp parsing. No date:: type appears in a supported signature.
    # simdjson and glaze are used in implementation files and in internal headers only. So is fmt, directly; public
    # headers reach it through jspdlog.
    # TBB runs the file parsing pipeline of every format, the parallel filtering, sorting and column encoding, and the
    # chunked writing of exports and session bundles. No
    # public loglib header exposes a TBB type, so the link is private. Widen it to public if a public API ever returns a
    # TBB type.
    # efsw provides the cross-platform file system watcher of TailingBytesProducer. No efsw type appears in a public
    # header.
    # asio is used by TcpServerProducer and UdpServerProducer. No asio type appears in a public header, because both
    # classes hide it behind a pimpl.
    # PCRE2 backs the regex log format and the regex and wildcard matchers of filters. Only the internal header
    # core/internal/pcre2_support.hpp includes it. parse/formats/regex_format.cpp, query/log_string_matcher.cpp and
    # parse/internal/regex_compiled_pattern.hpp use it through that header. No pcre2 type appears in a public header.
    # utf8proc decodes UTF-8 and classifies whitespace for the string matchers. Only query/log_string_matcher.cpp
    # includes it.
    # zlib, bzip2, liblzma and zstd back DecompressedFile, which reads the four codecs transparently. The codec headers
    # are included by input/decompress.cpp. zstd is also included by output/session_bundle.cpp, which compresses
    # session bundles. No codec type appears in a public header.
    PRIVATE
        $<BUILD_INTERFACE:project_warnings>
        $<BUILD_INTERFACE:mio>
        $<BUILD_INTERFACE:simdjson::simdjson>
        $<BUILD_INTERFACE:glaze::glaze>
        $<BUILD_INTERFACE:date::date>
        $<BUILD_INTERFACE:date::date-tz>
        $<BUILD_INTERFACE:fmt::fmt>
        $<BUILD_INTERFACE:TBB::tbb>
        $<BUILD_INTERFACE:efsw>
        $<BUILD_INTERFACE:asio::asio>
        $<BUILD_INTERFACE:PCRE2::pcre2-8>
        $<BUILD_INTERFACE:utf8proc::utf8proc>
        $<BUILD_INTERFACE:ZLIB::ZLIB>
        $<BUILD_INTERFACE:BZip2::BZip2>
        $<BUILD_INTERFACE:LibLZMA::LibLZMA>
        $<BUILD_INTERFACE:zstd::libzstd>
)

# A program on Linux exports the functions of its static libraries that a shared library also asks for. Qt and other
# system libraries then use the bundled copy, and with LTO only some of its functions: Qt crashed on a PNG with half of
# the bundled zlib and half of that of the system. So keep the bundled C libraries that systems also have private to the
# program. Name them one by one, because --exclude-libs,ALL would also hide the runtime of the sanitizers.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    foreach(
        _library
        IN
        ITEMS
            PCRE2=PCRE2::pcre2-8
            ZLIB=ZLIB::ZLIB
            BZIP2=BZip2::BZip2
            XZ=LibLZMA::LibLZMA
            ZSTD=zstd::libzstd
    )
        string(REPLACE "=" ";" _library "${_library}")
        list(GET _library 0 _option)
        list(GET _library 1 _target)
        if(NOT USE_SYSTEM_${_option})
            target_link_options(
                loglib
                INTERFACE "$<BUILD_INTERFACE:LINKER:--exclude-libs,$<TARGET_FILE_NAME:${_target}>>"
            )
        endif()
    endforeach()
endif()

if(WIN32)
    # Public headers call std::numeric_limits<T>::max(). Windows headers otherwise define max as a macro and break
    # those includes.
    target_compile_definitions(loglib PUBLIC NOMINMAX)
endif()

# Optional TLS support for TcpServerProducer. When enabled, LOGLIB_HAS_TLS is defined publicly, so that downstream
# targets (the TLS test in test/lib, the network stream dialog of the desktop program) can compile out their TLS code in
# builds without it. OpenSSL itself stays private: only the pimpl of the producer uses it, and no OpenSSL type appears
# in a public header. The installed package calls find_dependency(OpenSSL), so consumers do not name OpenSSL in their own
# CMakeLists.
if(LOGLIB_NETWORK_TLS)
    target_compile_definitions(loglib PUBLIC LOGLIB_HAS_TLS)
    target_link_libraries(loglib PRIVATE $<BUILD_INTERFACE:OpenSSL::SSL> $<BUILD_INTERFACE:OpenSSL::Crypto>)
endif()

include(${CMAKE_SOURCE_DIR}/cmake/LoglibInstall.cmake)
loglib_install_library()
