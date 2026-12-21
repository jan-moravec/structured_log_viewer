cmake_minimum_required(VERSION 3.28)

# Helpers shared by the unit tests and the benchmarks: fixture generation, parse-only drivers and table builders.
add_library(
    loglib_test_support
    STATIC
    "src/common.cpp"
    "src/parse_only.cpp"
    "src/row_memory.cpp"
    "src/table_from_data.cpp"
)

target_include_directories(loglib_test_support PUBLIC include)

# loglib and test_common are PUBLIC because the helper headers include them. fmt is PRIVATE: only parse_only.cpp uses it.
# Catch2, TBB and the log generator CLI are not linked here, so the benchmarks do not carry them; each executable below
# links what its own sources use.
target_link_libraries(loglib_test_support PUBLIC loglib test_common PRIVATE fmt::fmt project_warnings)

# Unit tests. The benchmarks are a separate executable, `loglib_benchmarks`, defined below.
add_executable(
    tests
    "src/test_append_report.cpp"
    "src/test_detect_and_parse_stream.cpp"
    "src/test_batch_contract.cpp"
    "src/test_cell_formatting.cpp"
    "src/test_visible_column_indices.cpp"
    "src/test_column_key_id_cache.cpp"
    "src/test_column_type_health.cpp"
    "src/test_concurrent_reader.cpp"
    "src/test_correctness_regressions.cpp"
    "src/test_csv_parser.cpp"
    "src/test_csv_tokenize.cpp"
    "src/test_decompressed_file.cpp"
    "src/test_documented_exceptions.cpp"
    "src/test_enum_dictionary.cpp"
    "src/test_column_type_inference.cpp"
    "src/test_exports.cpp"
    "src/test_explicit_time_inputs.cpp"
    "src/test_file_busy_retry.cpp"
    "src/test_file_identity.cpp"
    "src/test_file_line_source.cpp"
    "src/test_file_loading.cpp"
    "src/test_format_detection.cpp"
    "src/test_golden_output.cpp"
    "src/test_time_histogram.cpp"
    "src/test_json_parser.cpp"
    "src/test_key_index.cpp"
    "src/test_filter_compile.cpp"
    "src/test_line_bytes_queue.cpp"
    "src/test_queued_producer_state.cpp"
    "src/test_column_layout.cpp"
    "src/test_log_configuration.cpp"
    "src/test_row_compare.cpp"
    "src/test_log_data.cpp"
    "src/test_arrival_clock.cpp"
    "src/test_log_generator_tool.cpp"
    "src/test_row_filter.cpp"
    "src/test_log_level.cpp"
    "src/test_log_line.cpp"
    "src/test_log_processing.cpp"
    "src/test_log_string_matcher.cpp"
    "src/test_log_table.cpp"
    "src/test_logfmt_parser.cpp"
    "src/test_parse_file.cpp"
    "src/test_parser_pipeline.cpp"
    "src/test_path_key.cpp"
    "src/test_query_parser.cpp"
    "src/test_record_assembler.cpp"
    "src/test_regex_parser.cpp"
    "src/test_regex_setup.cpp"
    "src/test_regex_template_generators.cpp"
    "src/test_regex_template_io.cpp"
    "src/test_regex_templates.cpp"
    "src/test_rotation_siblings.cpp"
    "src/test_row_batch.cpp"
    "src/test_row_memory.cpp"
    "src/test_row_ordering.cpp"
    "src/test_session_bundle.cpp"
    "src/test_source_plan.cpp"
    "src/test_stdin_bytes_producer.cpp"
    "src/test_stdin_peek.cpp"
    "src/test_stream_line_source.cpp"
    "src/test_stream_sink.cpp"
    "src/test_stream_stop_teardown.cpp"
    "src/test_table_loader.cpp"
    "src/test_tailing_bytes_producer.cpp"
    "src/test_tcp_server_producer.cpp"
    "src/test_temp_file.cpp"
    "src/test_theme.cpp"
    "src/test_timestamp_corpus.cpp"
    "src/test_timestamp_format.cpp"
    "src/test_timestamp_formatter.cpp"
    "src/test_time_conversion_paths.cpp"
    "src/test_automatic_time_keys.cpp"
    "src/test_timestamp_promotion.cpp"
    "src/test_udp_server_producer.cpp"
    "src/test_tzdata_search.cpp"
    "src/test_unicode_paths.cpp"
    "src/test_user_paths.cpp"
    "src/test_time_input.cpp"
    "src/test_version.cpp"
    "src/test_worker_threads.cpp"
    "src/logging_test.cpp"
)

# The TLS test programmatically generates a self-signed cert via
# OpenSSL APIs at startup, so it only compiles when TLS support is
# in. Gated by the same `LOGLIB_NETWORK_TLS` flag the producer uses.
if(LOGLIB_NETWORK_TLS)
    target_sources(tests PRIVATE "src/test_tcp_server_producer_tls.cpp")
    target_link_libraries(tests PRIVATE OpenSSL::SSL OpenSSL::Crypto)
endif()

# Catch2 is the test framework. TBB is used by the concurrent KeyIndex test and fmt by the cases that include
# loglib/internal pipeline headers; loglib keeps both PRIVATE. log_generator_core is the generator under test. The
# compression codecs are linked directly so the decompression tests can build reference compressed fixtures with the
# same libraries loglib decodes. PCRE2 is linked directly so the regex setup tests can include the internal headers
# that use its C API.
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
        ZLIB::ZLIB
        BZip2::BZip2
        LibLZMA::LibLZMA
        zstd::libzstd
)

# The version the library must report, taken from the same project() call that sets it.
target_compile_definitions(tests PRIVATE "LOGLIB_TEST_PROJECT_VERSION=\"${PROJECT_VERSION}\"")

# The golden dumps the parser output tests compare with, and the fuzz corpora and regression inputs that the tests parse
# and replay.
target_compile_definitions(
    tests
    PRIVATE
        "LOGLIB_TEST_GOLDEN_DIR=\"${PROJECT_SOURCE_DIR}/test/lib/data/golden\""
        "LOGLIB_TEST_FUZZ_CORPUS_DIR=\"${PROJECT_SOURCE_DIR}/test/fuzz/corpus\""
        "LOGLIB_TEST_FUZZ_REGRESSIONS_DIR=\"${PROJECT_SOURCE_DIR}/test/fuzz/regressions\""
)

# The configuration files the round-trip test loads. They are also the seed corpus of the configuration fuzz target.
target_compile_definitions(
    tests
    PRIVATE "LOGLIB_TEST_CONFIGURATION_FIXTURES=\"${PROJECT_SOURCE_DIR}/test/fuzz/corpus/log_configuration\""
)

# Benchmarks: a separate executable on Google Benchmark, so changing one does not relink the unit tests and two builds
# can be compared by copying only this binary. It has its own main (benchmark_main.cpp).
add_executable(
    loglib_benchmarks
    "src/benchmark_csv.cpp"
    "src/benchmark_decompression.cpp"
    "src/benchmark_export.cpp"
    "src/benchmark_time_histogram.cpp"
    "src/benchmark_json.cpp"
    "src/benchmark_row_filter.cpp"
    "src/benchmark_logfmt.cpp"
    "src/benchmark_main.cpp"
    "src/benchmark_memory.cpp"
    "src/benchmark_network.cpp"
    "src/benchmark_regex.cpp"
    "src/benchmark_session_bundle.cpp"
    "src/benchmark_stdin.cpp"
    "src/benchmark_stream.cpp"
    "src/benchmark_table.cpp"
    "src/benchmark_time_conversion.cpp"
    "src/benchmark_timestamp.cpp"
)

# The benchmarks use Google Benchmark, the helper library and the compression codecs that build their fixtures. They
# link neither Catch2 nor the generator CLI.
target_link_libraries(
    loglib_benchmarks
    PRIVATE
        loglib_test_support
        benchmark::benchmark
        project_warnings
        ZLIB::ZLIB
        BZip2::BZip2
        LibLZMA::LibLZMA
        zstd::libzstd
)

# `benchmark_json.cpp` calls `GetProcessMemoryInfo` to report peak working set; on Windows that lives in
# `psapi.lib` (Windows 7+ also re-exports it from `kernel32.dll`, but linking the import library is the portable
# form across SDK versions).
if(WIN32)
    target_link_libraries(loglib_benchmarks PRIVATE Psapi)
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

# The library benchmarks are two CTest tests. loglib_benchmarks runs the full benchmarks: with no filter, the benchmark
# main leaves out the smoke tier with a negative filter. The smoke tier is the same benchmarks at a smaller size,
# registered a second time with names that end in " (smoke)", for checking that they work and for rough figures.
# Google Benchmark writes the figures as JSON to the build tree, one file for each test; the console output still goes
# to the CTest log. Set BENCHMARK_FILTER (a regex) in the environment to run only some of the benchmarks by hand. It
# replaces the filter that leaves out the smoke tier, so it selects smoke benchmarks too when their names match.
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
