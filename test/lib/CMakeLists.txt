cmake_minimum_required(VERSION 3.31)

# Helpers shared by the unit tests and the benchmarks: fixture generation, parse-only drivers and table builders.
add_library(
    loglib_test_support
    STATIC
    "support/src/filters.cpp"
    "support/src/parse_only.cpp"
    "support/src/row_memory.cpp"
    "support/src/sinks.cpp"
    "support/src/sources.cpp"
    "support/src/tables.cpp"
    "support/src/time_zones.cpp"
)

target_include_directories(loglib_test_support PUBLIC support/include)

# loglib and test_common are PUBLIC because the helper headers include them. Catch2, TBB and the log generator CLI are
# not linked here, so the benchmarks do not carry them; each executable below links what its own sources use.
target_link_libraries(loglib_test_support PUBLIC loglib test_common PRIVATE project_warnings)

# Unit tests, listed by the folder of the library module they test. The benchmarks are a separate executable,
# `loglib_benchmarks`, defined below.
set(LOGLIB_UNIT_CONFIG_TESTS
    "unit/config/test_column_layout.cpp"
    "unit/config/test_filter_expression.cpp"
    "unit/config/test_log_configuration.cpp"
    "unit/config/test_visible_column_indices.cpp"
)

set(LOGLIB_UNIT_CORE_TESTS
    "unit/core/test_c_locale_strtod.cpp"
    "unit/core/test_enum_dictionary.cpp"
    "unit/core/test_error.cpp"
    "unit/core/test_file_busy_retry.cpp"
    "unit/core/test_file_line_source.cpp"
    "unit/core/test_key_index.cpp"
    "unit/core/test_log_data.cpp"
    "unit/core/test_log_level.cpp"
    "unit/core/test_log_line.cpp"
    "unit/core/test_logging.cpp"
    "unit/core/test_path_key.cpp"
    "unit/core/test_row_batch.cpp"
    "unit/core/test_stable_byte_arena.cpp"
    "unit/core/test_stop_token.cpp"
    "unit/core/test_stream_line_source.cpp"
    "unit/core/test_temp_file.cpp"
    "unit/core/test_version.cpp"
    "unit/core/test_worker_threads.cpp"
)

set(LOGLIB_UNIT_INPUT_TESTS
    "unit/input/test_decompressed_file.cpp"
    "unit/input/test_file_identity.cpp"
    "unit/input/test_file_loading.cpp"
    "unit/input/test_line_bytes_queue.cpp"
    "unit/input/test_load_determinism.cpp"
    "unit/input/test_queued_producer_state.cpp"
    "unit/input/test_rotation_siblings.cpp"
    "unit/input/test_source_plan.cpp"
    "unit/input/test_stdin_bytes_producer.cpp"
    "unit/input/test_stream_stop_teardown.cpp"
    "unit/input/test_table_loader.cpp"
    "unit/input/test_tailing_bytes_producer.cpp"
    "unit/input/test_tcp_server_producer.cpp"
    "unit/input/test_udp_server_producer.cpp"
    "unit/input/test_unicode_paths.cpp"
)

set(LOGLIB_UNIT_OUTPUT_TESTS
    "unit/output/test_exports.cpp"
    "unit/output/test_session_bundle.cpp"
    "unit/output/test_stream_sink.cpp"
)

set(LOGLIB_UNIT_PARSE_TESTS
    "unit/parse/test_automatic_time_keys.cpp"
    "unit/parse/test_batch_contract.cpp"
    "unit/parse/test_csv_parser.cpp"
    "unit/parse/test_csv_tokenize.cpp"
    "unit/parse/test_detect_and_parse_stream.cpp"
    "unit/parse/test_driver_failures.cpp"
    "unit/parse/test_explicit_time_inputs.cpp"
    "unit/parse/test_format_detection.cpp"
    "unit/parse/test_golden_output.cpp"
    "unit/parse/test_json_nested_objects.cpp"
    "unit/parse/test_json_parser.cpp"
    "unit/parse/test_logfmt_parser.cpp"
    "unit/parse/test_parser_pipeline.cpp"
    "unit/parse/test_record_assembler.cpp"
    "unit/parse/test_regex_parser.cpp"
    "unit/parse/test_regex_setup.cpp"
    "unit/parse/test_regex_template_generators.cpp"
    "unit/parse/test_regex_template_io.cpp"
    "unit/parse/test_regex_templates.cpp"
    "unit/parse/test_time_conversion_paths.cpp"
)

set(LOGLIB_UNIT_QUERY_TESTS
    "unit/query/test_filter_compile.cpp"
    "unit/query/test_level_counts.cpp"
    "unit/query/test_log_string_matcher.cpp"
    "unit/query/test_query_format.cpp"
    "unit/query/test_query_lexer.cpp"
    "unit/query/test_query_parser.cpp"
    "unit/query/test_row_compare.cpp"
    "unit/query/test_row_filter.cpp"
    "unit/query/test_row_ordering.cpp"
    "unit/query/test_time_histogram.cpp"
)

set(LOGLIB_UNIT_SUPPORT_TESTS
    "unit/support/test_theme.cpp"
    "unit/support/test_tzdata_search.cpp"
    "unit/support/test_user_paths.cpp"
)

set(LOGLIB_UNIT_TABLE_TESTS
    "unit/table/test_append_report.cpp"
    "unit/table/test_cell_formatting.cpp"
    "unit/table/test_column_key_id_cache.cpp"
    "unit/table/test_column_type_health.cpp"
    "unit/table/test_column_type_inference.cpp"
    "unit/table/test_concurrent_reader.cpp"
    "unit/table/test_enum_encoding.cpp"
    "unit/table/test_level_detection.cpp"
    "unit/table/test_log_table.cpp"
    "unit/table/test_row_memory.cpp"
    "unit/table/test_timestamp_backfill.cpp"
)

set(LOGLIB_UNIT_TIME_TESTS
    "unit/time/test_time_input.cpp"
    "unit/time/test_time_zone_context.cpp"
    "unit/time/test_timestamp_corpus.cpp"
    "unit/time/test_timestamp_formatter.cpp"
    "unit/time/test_timestamp_parsing.cpp"
    "unit/time/test_timestamp_promotion.cpp"
)

set(LOGLIB_UNIT_TOOL_TESTS "unit/test_tools/test_arrival_clock.cpp" "unit/test_tools/test_log_generator_tool.cpp")

add_executable(
    tests
    ${LOGLIB_UNIT_CONFIG_TESTS}
    ${LOGLIB_UNIT_CORE_TESTS}
    ${LOGLIB_UNIT_INPUT_TESTS}
    ${LOGLIB_UNIT_OUTPUT_TESTS}
    ${LOGLIB_UNIT_PARSE_TESTS}
    ${LOGLIB_UNIT_QUERY_TESTS}
    ${LOGLIB_UNIT_SUPPORT_TESTS}
    ${LOGLIB_UNIT_TABLE_TESTS}
    ${LOGLIB_UNIT_TIME_TESTS}
    ${LOGLIB_UNIT_TOOL_TESTS}
)

# The TLS test programmatically generates a self-signed cert via
# OpenSSL APIs at startup, so it only compiles when TLS support is
# in. Gated by the same `LOGLIB_NETWORK_TLS` flag the producer uses.
if(LOGLIB_NETWORK_TLS)
    target_sources(tests PRIVATE "unit/input/test_tcp_server_producer_tls.cpp")
    target_link_libraries(tests PRIVATE OpenSSL::SSL OpenSSL::Crypto)
endif()

# Catch2 is the test framework. TBB is used by the concurrent KeyIndex test and fmt by the cases that include
# loglib/internal pipeline headers; loglib keeps both PRIVATE. log_generator_core is the generator under test.
# test_compression builds the compressed fixtures with the same codec libraries loglib decodes. PCRE2 is linked directly
# so the regex setup tests can include the internal headers that use its C API.
target_link_libraries(
    tests
    PRIVATE
        loglib_test_support
        log_generator_core
        Catch2::Catch2WithMain
        TBB::tbb
        fmt::fmt
        project_warnings
        PCRE2::pcre2-8
        test_compression
)

# The version the library must report, taken from the same project() call that sets it.
target_compile_definitions(tests PRIVATE "LOGLIB_TEST_PROJECT_VERSION=\"${PROJECT_VERSION}\"")

# A system PCRE2 may be built without the JIT, so the test that requires it is skipped there.
if(USE_SYSTEM_PCRE2)
    target_compile_definitions(tests PRIVATE LOGLIB_TEST_SYSTEM_PCRE2)
endif()

# The golden dumps the parser output tests compare with, and the fuzz corpora and regression inputs that the tests parse
# and replay.
target_compile_definitions(
    tests
    PRIVATE
        "LOGLIB_TEST_GOLDEN_DIR=\"${PROJECT_SOURCE_DIR}/test/lib/data/golden\""
        "LOGLIB_TEST_FUZZ_CORPUS_DIR=\"${PROJECT_SOURCE_DIR}/test/fuzz/corpus\""
        "LOGLIB_TEST_FUZZ_REGRESSIONS_DIR=\"${PROJECT_SOURCE_DIR}/test/fuzz/regressions\""
)

# Benchmarks: a separate executable on Google Benchmark, so changing one does not relink the unit tests and two builds
# can be compared by copying only this binary. It has its own main (benchmark_main.cpp).
add_executable(
    loglib_benchmarks
    "bench/benchmark_common.cpp"
    "bench/benchmark_csv.cpp"
    "bench/benchmark_decompression.cpp"
    "bench/benchmark_export.cpp"
    "bench/benchmark_filter.cpp"
    "bench/benchmark_gigabyte.cpp"
    "bench/benchmark_json.cpp"
    "bench/benchmark_latency.cpp"
    "bench/benchmark_live_sources.cpp"
    "bench/benchmark_logfmt.cpp"
    "bench/benchmark_lookup.cpp"
    "bench/benchmark_main.cpp"
    "bench/benchmark_memory.cpp"
    "bench/benchmark_regex.cpp"
    "bench/benchmark_session_bundle.cpp"
    "bench/benchmark_sort.cpp"
    "bench/benchmark_table.cpp"
    "bench/benchmark_time_conversion.cpp"
    "bench/benchmark_time_histogram.cpp"
    "bench/benchmark_timestamp.cpp"
    "bench/table_inputs.cpp"
)

# The benchmarks use Google Benchmark, the helper library and test_compression, which builds their compressed fixtures.
# LibLZMA and zstd are also used directly. They link neither Catch2 nor the generator CLI.
target_link_libraries(
    loglib_benchmarks
    PRIVATE loglib_test_support test_compression benchmark::benchmark project_warnings LibLZMA::LibLZMA zstd::libzstd
)

# The peak memory of the process comes from the process status API.
if(WIN32)
    target_link_libraries(loglib_benchmarks PRIVATE psapi)
endif()

# On Windows the TBB runtime DLL must sit next to each executable for both
# `catch_discover_tests` (which runs `<exe> --list-test-names-only` at build
# time) and `ctest` itself to find it.
if(WIN32)
    foreach(test_target tests loglib_benchmarks)
        add_custom_command(
            TARGET ${test_target}
            POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:TBB::tbb> $<TARGET_FILE_DIR:${test_target}>
            COMMENT "Copying TBB runtime DLL next to ${test_target}.exe"
            VERBATIM
        )
    endforeach()
endif()

# ADD_TAGS_AS_LABELS turns every Catch2 tag into a CTest label, so `[network]`, `[fs-events]` and the per-unit tags
# are labels too. Select with `ctest -L <tag>`, exclude with `-LE <tag>`.
catch_discover_tests(tests ADD_TAGS_AS_LABELS)

# The library benchmarks are three CTest tests. loglib_benchmarks runs the full benchmarks: with no filter, the
# benchmark main leaves out the other two tiers. The smoke tier is the same benchmarks at a smaller size, registered a
# second time with names that end in " (smoke)", for checking that they work and for rough figures. The gigabyte tier,
# with names that end in " (1 GB)", loads a file of that size and works with it. It has a label of its own because it
# takes about a minute and several gigabytes of memory and disk space.
# Google Benchmark writes the figures as JSON to the build tree, one file for each test; the console output still goes
# to the CTest log. Set BENCHMARK_FILTER (a regex) in the environment to run only some of the benchmarks by hand. It
# replaces the filter that leaves out the smoke tier, so it selects smoke benchmarks too when their names match. It
# selects the gigabyte tier only when it contains "1 GB".
# SKIP_RETURN_CODE 4 is the exit code of a Debug build, which refuses to run benchmarks.
set(LOGLIB_BENCHMARK_RESULTS_DIR "${CMAKE_BINARY_DIR}/benchmark-results")
file(MAKE_DIRECTORY "${LOGLIB_BENCHMARK_RESULTS_DIR}")
add_test(
    NAME loglib_benchmarks
    COMMAND
        loglib_benchmarks "--benchmark_out=${LOGLIB_BENCHMARK_RESULTS_DIR}/loglib_benchmarks.json"
        --benchmark_out_format=json
)
set_tests_properties(loglib_benchmarks PROPERTIES LABELS "benchmark" SKIP_RETURN_CODE 4)

add_test(
    NAME loglib_benchmarks_smoke
    COMMAND
        loglib_benchmarks "--benchmark_filter=.*[(]smoke[)]"
        "--benchmark_out=${LOGLIB_BENCHMARK_RESULTS_DIR}/loglib_benchmarks_smoke.json" --benchmark_out_format=json
)
set_tests_properties(loglib_benchmarks_smoke PROPERTIES LABELS "benchmark-smoke" SKIP_RETURN_CODE 4)

add_test(
    NAME loglib_benchmarks_1gb
    COMMAND
        loglib_benchmarks "--benchmark_filter=.*[(]1 GB[)]"
        "--benchmark_out=${LOGLIB_BENCHMARK_RESULTS_DIR}/loglib_benchmarks_1gb.json" --benchmark_out_format=json
)
set_tests_properties(loglib_benchmarks_1gb PROPERTIES LABELS "benchmark-1gb" SKIP_RETURN_CODE 4)

# Installs the loglib component and compiles a consumer that includes every installed header. Skipped for sanitizer
# and coverage builds, because the consumer is built without their flags.
if(NOT CMAKE_CXX_FLAGS MATCHES "-fsanitize|-fprofile")
    add_test(
        NAME loglib_install_consumer
        COMMAND
            ${CMAKE_COMMAND} -DBUILD_DIR=${CMAKE_BINARY_DIR} -DGENERATOR=${CMAKE_GENERATOR}
            -DCXX_COMPILER=${CMAKE_CXX_COMPILER} -DBUILD_TYPE=${CMAKE_BUILD_TYPE}
            -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/install_check -P
            ${PROJECT_SOURCE_DIR}/scripts/check-loglib-install.cmake
    )
    set_tests_properties(loglib_install_consumer PROPERTIES LABELS "install")
endif()
