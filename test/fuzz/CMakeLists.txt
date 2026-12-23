cmake_minimum_required(VERSION 3.31)

# Fuzz targets for the code that reads untrusted input. Each target is one file with a function in loglib::fuzz and no
# call into libFuzzer, so the same file builds two ways:
#
# - in tests: test_fuzz_replay.cpp runs the saved corpus and regression inputs of every target as Catch cases tagged
#   fuzz_replay, on every platform and compiler.
# - fuzz_<name>: built only with -DLOGLIB_FUZZ=ON and Clang, linked with fuzz_entry.cpp, libFuzzer, ASan and UBSan.
#   Not a CTest test. Any other engine can link a target file and fuzz_entry.cpp the same way.
option(LOGLIB_FUZZ "Build the libFuzzer fuzz targets (Clang only)" OFF)

set(LOGLIB_FUZZ_TARGETS
    query:FuzzQuery
    json:FuzzJson
    logfmt:FuzzLogfmt
    csv:FuzzCsv
    regex:FuzzRegex
    regex_template:FuzzRegexTemplate
    log_configuration:FuzzLogConfiguration
    timestamp:FuzzTimestamp
    decompress:FuzzDecompress
)

set(LOGLIB_FUZZ_BUILD OFF)
if(LOGLIB_FUZZ)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang" AND NOT MSVC)
        set(LOGLIB_FUZZ_BUILD ON)
    else()
        message(WARNING "LOGLIB_FUZZ needs Clang with libFuzzer. The fuzz targets are not built.")
    endif()
endif()

target_sources(tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/test_fuzz_replay.cpp")

foreach(entry IN LISTS LOGLIB_FUZZ_TARGETS)
    string(REPLACE ":" ";" parts "${entry}")
    list(GET parts 0 fuzz_name)
    list(GET parts 1 fuzz_function)
    set(fuzz_source "${CMAKE_CURRENT_SOURCE_DIR}/fuzz_${fuzz_name}.cpp")

    target_sources(tests PRIVATE "${fuzz_source}")

    if(LOGLIB_FUZZ_BUILD)
        add_executable(fuzz_${fuzz_name} "${fuzz_source}" fuzz_entry.cpp)
        target_compile_definitions(fuzz_${fuzz_name} PRIVATE "LOGLIB_FUZZ_FUNCTION=${fuzz_function}")
        target_link_libraries(fuzz_${fuzz_name} PRIVATE loglib project_warnings)
        target_include_directories(
            fuzz_${fuzz_name}
            PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}
                ${CMAKE_CURRENT_SOURCE_DIR}/../common/include
                ${CMAKE_CURRENT_SOURCE_DIR}/../lib/support/include
        )
        target_compile_options(fuzz_${fuzz_name} PRIVATE -fsanitize=fuzzer,address,undefined)
        target_link_options(fuzz_${fuzz_name} PRIVATE -fsanitize=fuzzer,address,undefined)
    endif()
endforeach()
