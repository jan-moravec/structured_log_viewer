# Fails if a Linux program exports functions of the bundled compression and regex libraries. Shared libraries such as Qt
# would then call them in place of those of the system.
#
# Usage: cmake -DNM=<nm> -DPROGRAM=<program> -P check-exported-symbols.cmake
execute_process(COMMAND ${NM} --dynamic --defined-only ${PROGRAM} OUTPUT_VARIABLE symbols COMMAND_ERROR_IS_FATAL ANY)
string(
    REGEX MATCHALL "[A-Z] (inflate|deflate|crc32|adler32|BZ2_|lzma_|ZSTD_|pcre2_)[A-Za-z0-9_]*"
    exported
    "${symbols}"
)
if(exported)
    list(JOIN exported "\n  " exported)
    message(FATAL_ERROR "${PROGRAM} exports functions of bundled libraries:\n  ${exported}")
endif()
