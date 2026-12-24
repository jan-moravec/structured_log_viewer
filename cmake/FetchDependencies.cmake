include(FetchContent)

# Keeps the plain variables set in this file when a dependency has a `set(<name> ... CACHE ...)` of the same name. For a
# dependency that asks for a CMake older than 3.21, that call otherwise deletes our variable when it creates the cache
# entry, so the first configure of a build tree uses the default of the dependency and only the next one our value.
# `PCRE2_SUPPORT_JIT` and, in date, `CMAKE_CXX_STANDARD` depend on this. `CMAKE_POLICY_VERSION_MINIMUM` below has the
# same effect, but only CMake 4.0 and later read it. Unset at the end of this file.
set(CMAKE_POLICY_DEFAULT_CMP0126 NEW)

# Option to use system libraries
option(USE_SYSTEM_DATE "Use system HowardHinnant date library" OFF)
option(USE_SYSTEM_FMT "Use system fmtlib fmt library" OFF)
option(USE_SYSTEM_CATCH2 "Use system catchorg Catch2 library" OFF)
option(USE_SYSTEM_BENCHMARK "Use system google/benchmark library" OFF)
option(USE_SYSTEM_MIO "Use system mandreyel mio library" OFF)
option(USE_SYSTEM_GLAZE "Use system stephenberry Glaze library" OFF)
option(USE_SYSTEM_SIMDJSON "Use system simdjson library" OFF)
option(USE_SYSTEM_ROBIN_MAP "Use system Tessil robin-map library" OFF)
option(USE_SYSTEM_TBB "Use system uxlfoundation oneTBB library" OFF)
option(USE_SYSTEM_CLI11 "Use system CLIUtils/CLI11 library" OFF)
option(USE_SYSTEM_UTF8PROC "Use system JuliaStrings/utf8proc library" OFF)
option(USE_SYSTEM_EFSW "Use system SpartanJ/efsw library" OFF)
option(USE_SYSTEM_PCRE2 "Use system PCRE2 library" OFF)
option(USE_SYSTEM_ZLIB "Use system zlib library" OFF)
option(USE_SYSTEM_BZIP2 "Use system bzip2 library" OFF)
option(USE_SYSTEM_XZ "Use system xz/liblzma library" OFF)
option(USE_SYSTEM_ZSTD "Use system zstd library" OFF)

if(NOT USE_SYSTEM_DATE)
    FetchContent_Declare(
        date
        GIT_REPOSITORY https://github.com/HowardHinnant/date.git
        GIT_TAG v3.0.5
        SYSTEM
        EXCLUDE_FROM_ALL
    )
    block()
        set(BUILD_TZ_LIB ON) # Enable building the time zone library
        set(MANUAL_TZ_DB ON) # Provide time zone database manually
        set(CMAKE_POLICY_DEFAULT_CMP0069 NEW) # honour our IPO/LTO request on date-tz
        set(CMAKE_POLICY_VERSION_MINIMUM 3.28) # silence date's `cmake_minimum_required(VERSION 3.7)` deprecation
        FetchContent_MakeAvailable(date)
    endblock()

    # Stage tzdata and windowsZones.xml next to the binary so the date library
    # can locate them at runtime via MANUAL_TZ_DB.
    set(TZDATA tzdata)
    set(TZDATA_DIR ${CMAKE_BINARY_DIR}/${TZDATA})
    set(TZDATA_FILE tzdata.tar.gz)
    set(WINDOWS_ZONES_FILE windowsZones.xml)

    file(MAKE_DIRECTORY ${TZDATA_DIR})

    if(NOT EXISTS ${TZDATA_DIR}/${WINDOWS_ZONES_FILE})
        file(
            DOWNLOAD https://raw.githubusercontent.com/unicode-org/cldr/master/common/supplemental/windowsZones.xml
            ${TZDATA_DIR}/${WINDOWS_ZONES_FILE}
            SHOW_PROGRESS
        )
    endif()

    if(NOT EXISTS ${CMAKE_BINARY_DIR}/${TZDATA_FILE})
        file(
            DOWNLOAD https://www.iana.org/time-zones/repository/tzdata-latest.tar.gz
            ${CMAKE_BINARY_DIR}/${TZDATA_FILE}
            SHOW_PROGRESS
        )
        execute_process(
            COMMAND ${CMAKE_COMMAND} -E tar xzf ${CMAKE_BINARY_DIR}/${TZDATA_FILE}
            WORKING_DIRECTORY ${TZDATA_DIR}
            COMMAND_ERROR_IS_FATAL ANY
        )
    endif()

    execute_process(
        COMMAND ${CMAKE_COMMAND} -E copy_directory ${TZDATA_DIR} ${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/${TZDATA}
        COMMAND_ERROR_IS_FATAL ANY
    )
else()
    find_package(date REQUIRED)
endif()

if(NOT USE_SYSTEM_FMT)
    FetchContent_Declare(fmt GIT_REPOSITORY https://github.com/fmtlib/fmt.git GIT_TAG 12.2.0 SYSTEM EXCLUDE_FROM_ALL)
    FetchContent_MakeAvailable(fmt)

    # silence MSVC C4834 (discarded [[nodiscard]] in fmt/base.h) when fmt compiles itself
    if(MSVC)
        target_compile_options(fmt PRIVATE /wd4834)
    endif()
else()
    find_package(fmt REQUIRED)
endif()

# spdlog and jspdlog, the JSON-lines layer over it, carry loglib's diagnostics. Both are always fetched: the project builds
# spdlog with its own fmt and with wide file names, and a system spdlog may bring another fmt.
FetchContent_Declare(spdlog GIT_REPOSITORY https://github.com/gabime/spdlog.git GIT_TAG v1.17.0 SYSTEM EXCLUDE_FROM_ALL)
block()
    set(SPDLOG_FMT_EXTERNAL ON) # use the project's fmt, not the copy bundled in spdlog
    set(SPDLOG_BUILD_SHARED OFF)
    if(WIN32)
        # Without this spdlog opens files with the narrow CRT calls, which read a path in the ANSI code page. A log
        # file below a user folder with non-ASCII characters needs the wide calls.
        set(SPDLOG_WCHAR_FILENAMES ON)
    endif()
    FetchContent_MakeAvailable(spdlog)
endblock()

FetchContent_Declare(
    jspdlog
    GIT_REPOSITORY https://github.com/jan-moravec/jspdlog.git
    GIT_TAG v0.10.0
    SYSTEM
    EXCLUDE_FROM_ALL
)
FetchContent_MakeAvailable(jspdlog) # finds the spdlog::spdlog target above, fetches nothing itself

if(NOT USE_SYSTEM_CATCH2)
    FetchContent_Declare(
        Catch2
        GIT_REPOSITORY https://github.com/catchorg/Catch2.git
        GIT_TAG v3.16.1
        SYSTEM
        EXCLUDE_FROM_ALL
    )
    FetchContent_MakeAvailable(Catch2)
else()
    find_package(Catch2 REQUIRED)
endif()

# google/benchmark drives the library benchmarks, so it is only needed when tests are built. BUILD_TESTING is not
# defined yet when this file runs without -DBUILD_TESTING, and then it defaults to ON.
if(NOT DEFINED BUILD_TESTING OR BUILD_TESTING)
    if(NOT USE_SYSTEM_BENCHMARK)
        FetchContent_Declare(
            benchmark
            GIT_REPOSITORY https://github.com/google/benchmark.git
            GIT_TAG v1.10.0
            SYSTEM
            EXCLUDE_FROM_ALL
        )
        block()
            set(BENCHMARK_ENABLE_TESTING OFF)
            set(BENCHMARK_ENABLE_GTEST_TESTS OFF)
            set(BENCHMARK_ENABLE_INSTALL OFF)
            # Its -Werror would turn a new compiler warning in a test-only dependency into a build failure.
            set(BENCHMARK_ENABLE_WERROR OFF)
            FetchContent_MakeAvailable(benchmark)
        endblock()
    else()
        find_package(benchmark REQUIRED)
    endif()
endif()

if(NOT USE_SYSTEM_MIO)
    FetchContent_Declare(
        mio
        GIT_REPOSITORY https://github.com/mandreyel/mio.git
        GIT_TAG 8b6b7d8
        SYSTEM
        EXCLUDE_FROM_ALL
    )
    block()
        set(CMAKE_POLICY_VERSION_MINIMUM 3.28) # silence mio's `cmake_minimum_required(VERSION 3.0)` deprecation
        FetchContent_MakeAvailable(mio)
    endblock()
else()
    find_package(mio REQUIRED)
endif()

if(NOT USE_SYSTEM_GLAZE)
    FetchContent_Declare(
        glaze
        GIT_REPOSITORY https://github.com/stephenberry/glaze.git
        GIT_TAG v9.0.0
        SYSTEM
        EXCLUDE_FROM_ALL
    )
    FetchContent_MakeAvailable(glaze)
else()
    find_package(glaze REQUIRED)
endif()

if(NOT USE_SYSTEM_SIMDJSON)
    FetchContent_Declare(
        simdjson
        GIT_REPOSITORY https://github.com/simdjson/simdjson.git
        GIT_TAG v5.0.6
        SYSTEM
        EXCLUDE_FROM_ALL
    )
    block()
        set(BUILD_SHARED_LIBS OFF) # static link; replaces deprecated SIMDJSON_BUILD_STATIC
        set(SIMDJSON_ENABLE_THREADS ON)
        FetchContent_MakeAvailable(simdjson)
    endblock()

    # simdjson's PCH includes <bit> (C++20); bump to C++20 to avoid MSVC STL4038
    set_target_properties(simdjson PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
else()
    find_package(simdjson REQUIRED)
endif()

if(NOT USE_SYSTEM_ROBIN_MAP)
    FetchContent_Declare(
        robin_map
        GIT_REPOSITORY https://github.com/Tessil/robin-map.git
        GIT_TAG v1.4.1
        SYSTEM
        EXCLUDE_FROM_ALL
    )
    FetchContent_MakeAvailable(robin_map)
else()
    find_package(robin_map REQUIRED)
endif()

if(NOT USE_SYSTEM_TBB)
    FetchContent_Declare(
        tbb
        GIT_REPOSITORY https://github.com/uxlfoundation/oneTBB.git
        GIT_TAG v2023.1.0
        SYSTEM
        EXCLUDE_FROM_ALL
    )
    block()
        set(TBB_TEST OFF)
        set(TBB_EXAMPLES OFF)
        set(TBB_STRICT OFF) # don't let oneTBB's -Werror gate our build
        set(BUILD_SHARED_LIBS ON) # parallel_pipeline relies on dynamic library state; static is unsupported upstream
        set(TBB_VERIFY_DEPENDENCY_SIGNATURE OFF) # explicit value silences TBB's "disabled by default" WARNING
        # CMake 4 / CMP0218 requires CMAKE_WARN_DEPRECATED / CMAKE_ERROR_DEPRECATED to
        # be cache variables to actually take effect; a plain `set()` is silently
        # ignored. Suppress TBB's `cmake_policy(SET CMP0148 OLD)` deprecation warning
        # by scoping a FORCE cache write for the duration of the block, then
        # restoring the caller's value.
        get_property(_slv_saved_warn_deprecated CACHE CMAKE_WARN_DEPRECATED PROPERTY VALUE)
        set(CMAKE_WARN_DEPRECATED OFF CACHE BOOL "" FORCE)
        set(CMAKE_MESSAGE_LOG_LEVEL NOTICE) # hide chatty "HWLOC target ... doesn't exist" STATUS noise
        FetchContent_MakeAvailable(tbb)
        set(CMAKE_WARN_DEPRECATED "${_slv_saved_warn_deprecated}" CACHE BOOL "" FORCE)
    endblock()
else()
    # 2021.5 is the first release with the oneAPI-style tbb::filter_mode / tbb::parallel_pipeline API
    find_package(TBB 2021.5 REQUIRED)
endif()

# CLI11 parses the command lines of `slp` and `test/log_generator`.
# Header-only; both link `CLI11::CLI11`.
if(NOT USE_SYSTEM_CLI11)
    FetchContent_Declare(
        CLI11
        GIT_REPOSITORY https://github.com/CLIUtils/CLI11.git
        GIT_TAG v2.7.2
        SYSTEM
        EXCLUDE_FROM_ALL
    )
    set(CLI11_PRECOMPILED OFF CACHE BOOL "" FORCE)
    set(CLI11_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(CLI11_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(CLI11_BUILD_DOCS OFF CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(CLI11)
else()
    find_package(CLI11 REQUIRED)
endif()

# utf8proc decodes UTF-8 and classifies code points: the string
# matcher in loglib uses it for whitespace, and `slp` for display
# widths in its text tables. Built as a static library.
if(NOT USE_SYSTEM_UTF8PROC)
    FetchContent_Declare(
        utf8proc
        GIT_REPOSITORY https://github.com/JuliaStrings/utf8proc.git
        GIT_TAG v2.12.0
        SYSTEM
        EXCLUDE_FROM_ALL
    )
    set(UTF8PROC_ENABLE_TESTING OFF CACHE BOOL "" FORCE)
    set(UTF8PROC_INSTALL OFF CACHE BOOL "" FORCE)
    block()
        set(BUILD_SHARED_LIBS OFF)
        FetchContent_MakeAvailable(utf8proc)
    endblock()
else()
    find_package(utf8proc REQUIRED)
endif()

# efsw provides the cross-platform filesystem watcher used by the live tail
# (TailingBytesProducer) — native backends (ReadDirectoryChangesW / inotify /
# FSEvents) plus its own polling fallback. We always link the static library
# variant (efsw-static) so on Windows MSVC there is no extra runtime DLL to
# stage next to the executable and the /MD vs /MT runtime-library setting
# matches the rest of the project.
if(NOT USE_SYSTEM_EFSW)
    FetchContent_Declare(efsw GIT_REPOSITORY https://github.com/SpartanJ/efsw.git GIT_TAG 1.7.3 SYSTEM EXCLUDE_FROM_ALL)
    block()
        # With BUILD_SHARED_LIBS=OFF, the bare `efsw` target is itself a
        # static library (efsw's CMakeLists uses `add_library(efsw)` without
        # an explicit type, which honours BUILD_SHARED_LIBS). We disable the
        # parallel `efsw-static` target to avoid building the same TU twice.
        # BUILD_TEST_APP / EFSW_INSTALL default to OFF when efsw is consumed
        # as a sub-project, but we set them explicitly for clarity.
        set(BUILD_SHARED_LIBS OFF)
        set(BUILD_STATIC_LIBS OFF)
        set(BUILD_TEST_APP OFF)
        set(EFSW_INSTALL OFF)
        set(VERBOSE OFF)
        set(CMAKE_POLICY_VERSION_MINIMUM 3.28) # silence efsw's older cmake_minimum_required
        FetchContent_MakeAvailable(efsw)
    endblock()
    # Silence third-party warnings. efsw 1.6.1 emits -Wunused-result.
    if(TARGET efsw)
        if(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
            target_compile_options(efsw PRIVATE /w)
        else()
            target_compile_options(efsw PRIVATE -w)
        endif()
    endif()
else()
    find_package(efsw REQUIRED)
endif()

# PCRE2 (8-bit + JIT) backs the regex-template log parser
# (`loglib::RegexParser`). Per the engine evaluation in
# CONTRIBUTING.md, PCRE2's JIT outperforms RE2 on capture-heavy
# patterns (rebar geomean) and runs upstream lnav / logstash-grok
# patterns verbatim. We build the 8-bit variant only (we never
# feed UTF-16 / UTF-32 to the parser), with JIT enabled; upstream
# tests / pcre2grep are disabled to keep configure time short.
# `PCRE2_STATIC_PIC=ON` matches the project-wide
# `CMAKE_POSITION_INDEPENDENT_CODE=ON`; otherwise linking `loglib`
# into the PIC executable fails on Linux. The compiled
# `pcre2_code*` is shared read-only across Stage B workers, each
# owning its own `pcre2_match_data*` (see
# `lib/src/parse/formats/regex_format.cpp`).
if(NOT USE_SYSTEM_PCRE2)
    FetchContent_Declare(
        pcre2
        GIT_REPOSITORY https://github.com/PCRE2Project/pcre2.git
        GIT_TAG pcre2-10.49
        SYSTEM
        EXCLUDE_FROM_ALL
    )
    block()
        set(PCRE2_BUILD_PCRE2_8 ON)
        set(PCRE2_BUILD_PCRE2_16 OFF)
        set(PCRE2_BUILD_PCRE2_32 OFF)
        set(PCRE2_SUPPORT_JIT ON)
        set(PCRE2_BUILD_TESTS OFF)
        set(PCRE2_BUILD_PCRE2GREP OFF)
        set(PCRE2_SHOW_REPORT OFF)
        set(BUILD_SHARED_LIBS OFF) # static link; no extra DLL to stage next to the GUI
        set(PCRE2_STATIC_PIC ON)
        set(CMAKE_POLICY_VERSION_MINIMUM 3.28) # silence pcre2's older cmake_minimum_required
        FetchContent_MakeAvailable(pcre2)
    endblock()

    # PCRE2 names its static 8-bit target `pcre2-8-static`. Alias it
    # under a stable namespaced name so the consumer link line reads
    # the same regardless of whether the dep came from FetchContent
    # or `find_package`.
    if(NOT TARGET PCRE2::pcre2-8 AND TARGET pcre2-8-static)
        add_library(PCRE2::pcre2-8 ALIAS pcre2-8-static)
    endif()

    # PCRE2's CMake emits a few warnings under MSVC and Clang (signed/
    # unsigned mismatches, deprecated decls). Silence them so the
    # third-party build doesn't dominate the configure log.
    if(TARGET pcre2-8-static)
        if(MSVC)
            target_compile_options(pcre2-8-static PRIVATE /w)
        else()
            target_compile_options(pcre2-8-static PRIVATE -w)
        endif()
    endif()
else()
    find_package(PCRE2 REQUIRED COMPONENTS 8BIT)
    # Normalise the consumer-side target name to `PCRE2::pcre2-8`
    # whether the system package exposes it under that name or as
    # a non-namespaced `pcre2-8` / `PCRE2::8BIT`.
    if(NOT TARGET PCRE2::pcre2-8)
        foreach(_pcre2_target PCRE2::8BIT pcre2-8)
            if(TARGET ${_pcre2_target})
                # Since 10.47 the package of PCRE2 defines `PCRE2::8BIT` as an alias, and CMake cannot alias an alias.
                get_target_property(_pcre2_aliased_target ${_pcre2_target} ALIASED_TARGET)
                if(_pcre2_aliased_target)
                    set(_pcre2_target ${_pcre2_aliased_target})
                endif()
                add_library(PCRE2::pcre2-8 ALIAS ${_pcre2_target})
                break()
            endif()
        endforeach()
    endif()
endif()

# Standalone Asio header-only build, used by `TcpServerProducer` /
# `UdpServerProducer` and the `test_common::TcpLogClient` /
# `UdpLogClient` helpers. Boost.Asio is intentionally *not* used: we
# avoid a transitive Boost dependency. `ASIO_STANDALONE` selects the
# standalone path; `ASIO_NO_DEPRECATED` keeps us off the legacy API
# surface so future Asio bumps are less disruptive.
option(USE_SYSTEM_ASIO "Use system chriskohlhoff/asio library" OFF)
if(NOT USE_SYSTEM_ASIO)
    FetchContent_Declare(
        asio
        GIT_REPOSITORY https://github.com/chriskohlhoff/asio.git
        GIT_TAG asio-1-38-2
        SYSTEM
        EXCLUDE_FROM_ALL
    )
    FetchContent_MakeAvailable(asio)

    # Asio's CMakeLists is non-canonical; expose an INTERFACE target
    # ourselves rather than relying on `asio::asio` from the upstream
    # CMake (which only exists in select forks). Since 1.36 the
    # canonical include tree lives at `<src>/include/asio`; the older
    # `asio/include` path only works on POSIX (a git symlink upstream)
    # and is a plain text file on Windows checkouts.
    if(NOT TARGET asio::asio)
        add_library(asio_headers INTERFACE)
        target_include_directories(asio_headers SYSTEM INTERFACE ${asio_SOURCE_DIR}/include)
        target_compile_definitions(asio_headers INTERFACE ASIO_STANDALONE ASIO_NO_DEPRECATED)
        # POSIX hosts need pthreads; Windows links ws2_32 / mswsock implicitly via Asio headers.
        if(UNIX)
            find_package(Threads REQUIRED)
            target_link_libraries(asio_headers INTERFACE Threads::Threads)
        endif()
        if(WIN32)
            # Pin to Windows 10 (0x0A00). Without this Asio's detail
            # headers print "Please define _WIN32_WINNT" and assume
            # Windows 7, which loses access to a few modern winsock
            # APIs the SSL paths can use.
            target_compile_definitions(asio_headers INTERFACE _WIN32_WINNT=0x0A00 WIN32_LEAN_AND_MEAN NOMINMAX)
        endif()
        add_library(asio::asio ALIAS asio_headers)
    endif()
else()
    find_package(asio REQUIRED)
endif()

# Compression codecs backing `DecompressedFile`. Statically
# linked (`BUILD_SHARED_LIBS OFF`) so no runtime DLLs are staged.
# All four are PRIVATE deps of `loglib` -- their types don't cross
# the public header.
#
# zlib-ng in `ZLIB_COMPAT=ON` mode: drop-in for upstream `madler/zlib`
# with the classic API surface, plus SIMD inflate (SSE2 / PCLMUL /
# AVX2 on x86, NEON on ARM). ~2x faster inflate on x86_64 AVX2 vs.
# upstream zlib; consumer link line stays `ZLIB::ZLIB`.
if(NOT USE_SYSTEM_ZLIB)
    FetchContent_Declare(
        zlib
        GIT_REPOSITORY https://github.com/zlib-ng/zlib-ng.git
        GIT_TAG 2.3.3
        SYSTEM
        EXCLUDE_FROM_ALL
    )
    block()
        set(ZLIB_COMPAT ON) # classic zlib API surface (z_stream, inflate, ...)
        set(ZLIB_ALIASES ON) # export `zlib` / `zlibstatic` compat targets
        # zlib-ng 2.3.x gates its tests on BUILD_TESTING (not the
        # deprecated ZLIB_ENABLE_TESTS). Scoped to this block so our
        # own tests stay armed downstream.
        set(BUILD_TESTING OFF)
        set(WITH_GTEST OFF)
        set(WITH_BENCHMARKS OFF)
        set(BUILD_SHARED_LIBS OFF)
        set(CMAKE_POLICY_VERSION_MINIMUM 3.28) # silence zlib-ng's older cmake_minimum_required
        FetchContent_MakeAvailable(zlib)
    endblock()
    # In our static-only build, `ZLIB_ALIASES=ON` produces alias-to-alias
    # chains rooted at the concrete `zlib-ng` target. CMake 3.28 forbids
    # aliasing another alias, so anchor `ZLIB::ZLIB` directly on the
    # concrete target.
    if(NOT TARGET ZLIB::ZLIB AND TARGET zlib-ng)
        add_library(ZLIB::ZLIB ALIAS zlib-ng)
    endif()
    # No `target_include_directories`: zlib-ng already declares its
    # generated `zlib.h` (compat mode) as a PUBLIC include directory.
    if(TARGET zlib-ng)
        if(MSVC)
            target_compile_options(zlib-ng PRIVATE /w)
        else()
            target_compile_options(zlib-ng PRIVATE -w)
        endif()
    endif()
else()
    # System zlib -- upstream `zlib` or a distro zlib-ng in compat mode.
    # Both expose `ZLIB::ZLIB` via CMake's Findzlib.
    find_package(ZLIB REQUIRED)
endif()

if(NOT USE_SYSTEM_BZIP2)
    # Upstream bzip2 has no CMakeLists (Makefile only). Fetch the
    # libarchive mirror (verbatim source copy) and build the canonical
    # 7-file static library ourselves. Matches `find_package(BZip2)`
    # target shape.
    FetchContent_Declare(
        bzip2
        GIT_REPOSITORY https://github.com/libarchive/bzip2.git
        GIT_TAG bzip2-1.0.8
        SYSTEM
        EXCLUDE_FROM_ALL
    )
    FetchContent_MakeAvailable(bzip2)

    # Top-level project() enables only CXX; enable C for bzip2's .c
    # sources. Idempotent.
    enable_language(C)

    add_library(
        bz2_static
        STATIC
        ${bzip2_SOURCE_DIR}/blocksort.c
        ${bzip2_SOURCE_DIR}/huffman.c
        ${bzip2_SOURCE_DIR}/crctable.c
        ${bzip2_SOURCE_DIR}/randtable.c
        ${bzip2_SOURCE_DIR}/compress.c
        ${bzip2_SOURCE_DIR}/decompress.c
        ${bzip2_SOURCE_DIR}/bzlib.c
    )
    target_include_directories(bz2_static SYSTEM PUBLIC $<BUILD_INTERFACE:${bzip2_SOURCE_DIR}>)
    set_target_properties(bz2_static PROPERTIES POSITION_INDEPENDENT_CODE ON)
    if(MSVC)
        target_compile_options(bz2_static PRIVATE /w)
        # bzlib_private.h auto-detects UNIX via the `unix` macro on
        # POSIX; on Windows disable UNIX quirks and CRT warnings.
        target_compile_definitions(bz2_static PRIVATE _CRT_SECURE_NO_WARNINGS)
    else()
        target_compile_options(bz2_static PRIVATE -w)
    endif()

    if(NOT TARGET BZip2::BZip2)
        add_library(BZip2::BZip2 ALIAS bz2_static)
    endif()
else()
    find_package(BZip2 REQUIRED)
endif()

if(NOT USE_SYSTEM_XZ)
    # SECURITY: never downgrade below v5.6.2. v5.6.0 and 5.6.1 shipped
    # the CVE-2024-3094 "xz-utils" build-system backdoor (liblzma
    # payload triggered inside sshd's dependency chain via ifunc
    # hijacking); v5.6.2 was the first release with the backdoor
    # fully purged. Any downward bump is a supply-chain regression.
    FetchContent_Declare(
        xz
        GIT_REPOSITORY https://github.com/tukaani-project/xz.git
        GIT_TAG v5.8.4
        SYSTEM
        EXCLUDE_FROM_ALL
    )
    block()
        set(BUILD_SHARED_LIBS OFF)
        set(XZ_TOOL_XZ OFF)
        set(XZ_TOOL_XZDEC OFF)
        set(XZ_TOOL_LZMADEC OFF)
        set(XZ_TOOL_LZMAINFO OFF)
        set(XZ_TOOL_SCRIPTS OFF)
        set(XZ_DOC OFF)
        set(XZ_MICROLZMA_ENCODER OFF)
        set(XZ_MICROLZMA_DECODER ON)
        set(XZ_LZIP_DECODER ON)
        # xz's `xz` CLI wraps decompression in a Landlock sandbox (on
        # Linux) / pledge (on OpenBSD) / Capsicum (on FreeBSD). The
        # Landlock probe hard-fails at configure time when `CFLAGS`
        # contains `-fsanitize=` (upstream refuses to build the sandbox
        # under a sanitizer runtime because the sandbox blocks the
        # `open()` calls sanitizers issue for their runtime symlinks).
        # We disable the `xz` CLI (`XZ_TOOL_XZ OFF`) so the sandbox is
        # never linked into what we ship, but xz's top-level CMakeLists
        # runs the Landlock probe unconditionally. Turn the sandbox off
        # explicitly so `clang-ci (asan-ubsan / tsan)` configures.
        # xz v5.8 renamed the option from `ENABLE_SANDBOX` to
        # `XZ_SANDBOX` (accepting `no` / `auto` / a backend name); set
        # both so older / newer xz bumps stay covered.
        set(ENABLE_SANDBOX OFF)
        set(XZ_SANDBOX no)
        # Suppress xz's own CTest suite. xz's tests are gated on the
        # `BUILD_TESTING` cache variable which the top-level
        # `include(CTest)` promoted to ON, out-shadowing a plain
        # `set()` here. Otherwise xz registers ~13 tests whose
        # executables the `XZ_TOOL_*` flags above never build, so
        # they show up as `***Not Run` noise. Save + FORCE OFF for
        # the FetchContent scope, then restore -- cache mutations
        # don't unwind on `endblock()`.
        get_property(_slv_saved_build_testing CACHE BUILD_TESTING PROPERTY VALUE)
        set(BUILD_TESTING OFF CACHE BOOL "Build the testing tree." FORCE)
        set(CMAKE_POLICY_VERSION_MINIMUM 3.28) # silence xz's older cmake_minimum_required
        FetchContent_MakeAvailable(xz)
        set(BUILD_TESTING ${_slv_saved_build_testing} CACHE BOOL "Build the testing tree." FORCE)
    endblock()
    # Normalise `liblzma` -> `LibLZMA::LibLZMA` to match
    # `find_package(LibLZMA)`. xz's CMakeLists doesn't set
    # INTERFACE_INCLUDE_DIRECTORIES for external consumers, so attach
    # the public API dir ourselves.
    if(TARGET liblzma)
        target_include_directories(liblzma SYSTEM INTERFACE $<BUILD_INTERFACE:${xz_SOURCE_DIR}/src/liblzma/api>)
        if(MSVC)
            target_compile_options(liblzma PRIVATE /w)
        else()
            target_compile_options(liblzma PRIVATE -w)
        endif()
    endif()
    if(NOT TARGET LibLZMA::LibLZMA AND TARGET liblzma)
        add_library(LibLZMA::LibLZMA ALIAS liblzma)
    endif()
else()
    # `decompressing_byte_source.cpp` calls `lzma_stream_decoder_mt`,
    # which first shipped in liblzma 5.4.0. Requesting 5.4 turns the
    # link-time missing-symbol error on older distros (Ubuntu 20.04,
    # RHEL 8, Debian 11 all ship 5.2.x) into a clean configure-time
    # "package too old" diagnostic.
    find_package(LibLZMA 5.4 REQUIRED)
endif()

if(NOT USE_SYSTEM_ZSTD)
    FetchContent_Declare(
        zstd
        GIT_REPOSITORY https://github.com/facebook/zstd.git
        GIT_TAG v1.5.7
        SYSTEM
        EXCLUDE_FROM_ALL
        SOURCE_SUBDIR build/cmake
    )
    block()
        set(ZSTD_BUILD_PROGRAMS OFF)
        set(ZSTD_BUILD_SHARED OFF)
        set(ZSTD_BUILD_STATIC ON)
        set(ZSTD_BUILD_TESTS OFF)
        set(ZSTD_BUILD_CONTRIB OFF)
        # Required for session-bundle `ZSTD_c_nbWorkers` support.
        set(ZSTD_MULTITHREAD_SUPPORT ON)
        set(ZSTD_LEGACY_SUPPORT OFF)
        set(BUILD_SHARED_LIBS OFF)
        set(CMAKE_POLICY_VERSION_MINIMUM 3.28) # silence zstd's older cmake_minimum_required
        FetchContent_MakeAvailable(zstd)
    endblock()
    # Upstream exports the static lib as `libzstd_static`; alias to
    # `zstd::libzstd` to match the pkg-config target system
    # find_package produces.
    if(NOT TARGET zstd::libzstd)
        if(TARGET libzstd_static)
            add_library(zstd::libzstd ALIAS libzstd_static)
        elseif(TARGET zstd_static)
            add_library(zstd::libzstd ALIAS zstd_static)
        endif()
    endif()
    foreach(_zstd_target libzstd_static zstd_static)
        if(TARGET ${_zstd_target})
            if(MSVC)
                target_compile_options(${_zstd_target} PRIVATE /w)
            else()
                target_compile_options(${_zstd_target} PRIVATE -w)
            endif()
        endif()
    endforeach()
else()
    find_package(zstd REQUIRED)
    # Modern zstd exports `zstd::libzstd_static` + `libzstd_shared`;
    # older ones only `zstd::libzstd`. Prefer the static variant --
    # our FetchContent branch is static-only, so aliasing to the
    # shared target on system-mode builds would silently reintroduce
    # a runtime libzstd DLL/.so dependency.
    if(NOT TARGET zstd::libzstd)
        if(TARGET zstd::libzstd_static)
            add_library(zstd::libzstd ALIAS zstd::libzstd_static)
        elseif(TARGET zstd::libzstd_shared)
            message(
                WARNING
                "USE_SYSTEM_ZSTD=ON but the system zstd package only exposes "
                "the SHARED library (zstd::libzstd_shared). The binary will "
                "depend on a runtime libzstd (DLL/.so) that must be present on "
                "the deploy target. Prefer installing a package that ships the "
                "static variant (e.g. Debian's libzstd-dev provides both), or "
                "leave USE_SYSTEM_ZSTD=OFF to fetch a static build."
            )
            add_library(zstd::libzstd ALIAS zstd::libzstd_shared)
        endif()
    endif()
endif()

# loglib links `zstd::libzstd` either way; fail loudly at configure
# time if the alias never resolved (avoids a cryptic
# "cannot find -lzstd::libzstd" at link time).
if(NOT TARGET zstd::libzstd)
    message(
        FATAL_ERROR
        "zstd::libzstd target was not defined. FetchContent may have failed "
        "to build zstd, or a system zstd install is missing its CMake config "
        "package. Set USE_SYSTEM_ZSTD accordingly or install zstd (with CMake "
        "package files) on this system."
    )
endif()

# TLS support for `TcpServerProducer`. Default ON so packaged binaries
# (Linux/Windows/macOS) ship working TLS; developers iterating on
# non-network code can pass `-DLOGLIB_NETWORK_TLS=OFF` to skip the
# OpenSSL dependency entirely. We use the system OpenSSL via
# `find_package(OpenSSL REQUIRED)` rather than fetching/building
# OpenSSL from source -- the build cost (5-15 min on first configure)
# and the wrapper-maintenance risk outweighed the convenience for a
# single dep. CONTRIBUTING.md documents the per-platform install
# command (apt / dnf / brew / winget / vcpkg).
option(LOGLIB_NETWORK_TLS "Build TLS support for TcpServerProducer (requires system OpenSSL)" ON)
if(LOGLIB_NETWORK_TLS)
    find_package(OpenSSL REQUIRED)
    message(STATUS "TLS support enabled (OpenSSL ${OPENSSL_VERSION} from ${OPENSSL_INCLUDE_DIR})")
else()
    message(STATUS "TLS support disabled (LOGLIB_NETWORK_TLS=OFF) -- TcpServerProducer will be plaintext-only")
endif()

unset(CMAKE_POLICY_DEFAULT_CMP0126)
