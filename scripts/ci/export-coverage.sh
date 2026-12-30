#!/usr/bin/env bash
# Merges the `clang-coverage` test profiles into coverage.lcov and prints a summary.
# Only library, app and slp sources are counted: `_deps/`, `build/`, and `test/` are excluded.
set -euo pipefail

BUILD_DIR=build/clang-coverage
BIN_DIR="$BUILD_DIR/bin/RelWithDebInfo"
IGNORE='(_deps|build|test)/'

llvm-profdata-23 merge -sparse "$BUILD_DIR"/profiles/*.profraw -o "$BUILD_DIR/merged.profdata"
OBJECTS=(
    "$BIN_DIR/tests"
    -object "$BIN_DIR/apptest_streaming"
    -object "$BIN_DIR/apptest_files"
    -object "$BIN_DIR/apptest_columns"
    -object "$BIN_DIR/apptest_filters"
    -object "$BIN_DIR/apptest_sessions"
    -object "$BIN_DIR/apptest_recents"
    -object "$BIN_DIR/apptest_recents_locks"
    -object "$BIN_DIR/apptest_main_window"
    -object "$BIN_DIR/apptest_queue"
    # A template is only reported for the types that a listed program uses it with.
    -object "$BIN_DIR/apptest_user_file_library"
    -object "$BIN_DIR/slp"
)
llvm-cov-23 export -format=lcov \
    -instr-profile="$BUILD_DIR/merged.profdata" \
    -ignore-filename-regex="$IGNORE" \
    "${OBJECTS[@]}" >coverage.lcov
echo "::group::Coverage summary (library, app and slp only)"
llvm-cov-23 report \
    -instr-profile="$BUILD_DIR/merged.profdata" \
    -ignore-filename-regex="$IGNORE" \
    "${OBJECTS[@]}"
echo "::endgroup::"
