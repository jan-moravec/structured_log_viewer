cmake_minimum_required(VERSION 3.31)

# Shared helpers for test-tree binaries: format-agnostic `LogRecord` +
# pluggable `LogFormat` serializers, the random/wide log generators, and the
# Asio-based network log clients. Catch2-free so the standalone
# `log_generator` console app can link it.
add_library(
    test_common
    STATIC
    src/arrival_clock.cpp
    src/log_format.cpp
    src/log_generator.cpp
    src/network_log_client.cpp
    src/service_log.cpp
)

target_include_directories(test_common PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)

target_link_libraries(test_common PUBLIC glaze::glaze date::date asio::asio PRIVATE project_warnings)

# Match loglib's TLS gate so the network_log_client TLS branches
# compile in/out together; OpenSSL stays PRIVATE because no
# test_common public header exposes any OpenSSL type.
if(LOGLIB_NETWORK_TLS)
    target_compile_definitions(test_common PUBLIC LOGLIB_HAS_TLS)
    target_link_libraries(test_common PRIVATE OpenSSL::SSL OpenSSL::Crypto)
endif()

# The compressors that tests build compressed input with. It is a library of its own, so a target that needs no codec
# does not link any.
add_library(test_compression STATIC src/compress.cpp)

target_include_directories(test_compression PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)

target_link_libraries(
    test_compression
    PRIVATE ZLIB::ZLIB BZip2::BZip2 LibLZMA::LibLZMA zstd::libzstd project_warnings
)
