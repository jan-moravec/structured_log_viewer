# Contributing

Thanks for your interest in contributing! This document is the developer reference for the project. It opens with an architecture deep-dive (project layout, the `loglib` headers, the GUI wrappers, the parsing data flow, and how to teach the viewer a new log format), then covers building from source, running the test suite and benchmarks, code style, the pull-request workflow, and the release process.

## Table of contents

- [Architecture](#architecture)
  - [Project Structure](#project-structure)
  - [Library](#library)
    - [Error handling](#error-handling)
  - [GUI Application](#gui-application)
  - [Configuration file](#configuration-file)
  - [Session tabs](#session-tabs)
  - [Static vs Streaming pipelines](#static-vs-streaming-pipelines)
  - [Network producers (TCP / UDP)](#network-producers-tcp--udp)
  - [Data Flow](#data-flow)
  - [Adding a New Structured Log Format](#adding-a-new-structured-log-format)
  - [Adding a Regex Template](#adding-a-regex-template)
- [Prerequisites](#prerequisites)
  - [Third-party license bundle](#third-party-license-bundle)
- [Building](#building)
  - [Quick start](#quick-start)
  - [Windows](#windows)
  - [Machine-specific overrides (`CMakeUserPresets.json`)](#machine-specific-overrides-cmakeuserpresetsjson)
  - [Enabling system packages](#enabling-system-packages)
  - [Sanitizers and coverage](#sanitizers-and-coverage)
  - [IDE integration](#ide-integration)
- [Running tests](#running-tests)
  - [Targets](#targets)
  - [Common pitfalls](#common-pitfalls)
- [Benchmarking](#benchmarking)
  - [How a benchmark is written](#how-a-benchmark-is-written)
  - [Fixture inventory](#fixture-inventory)
  - [Running](#running)
  - [Comparing two builds](#comparing-two-builds)
  - [Noise before a search](#noise-before-a-search)
  - [Acceptance bar](#acceptance-bar)
- [Fuzzing](#fuzzing)
- [Code style and pre-commit](#code-style-and-pre-commit)
- [Pull requests](#pull-requests)
- [Repository security (maintainers)](#repository-security-maintainers)
- [Release process](#release-process)
  - [Steps](#steps)
  - [Verifying a release](#verifying-a-release)
  - [AppImage delta updates (zsync)](#appimage-delta-updates-zsync)
  - [Hotfix / re-tagging](#hotfix--re-tagging)

## Architecture

### Project Structure

The project is organized into three main components: the `lib` library, the GUI `app`, and the command-line `cli` (`slp`). `cli/` links `loglib` only and must never include Qt or link a Qt target. The `build-qt-free` CI job (`-DSLV_BUILD_GUI=OFF`) fails if Qt leaks out of `app/`, and the packaging jobs assert that `slp` has no Qt dependency. Logic `slp` needs that has a Qt-free signature belongs in `loglib`, not in `cli/`.

```plaintext
structured_log_viewer/
├── lib/                      # loglib: core log handling (no Qt dependency)
│   ├── include/loglib/       # Public library headers (CMake HEADERS file set)
│   │   ├── parse/            # parse.hpp (ParseFile, ParseStream, DetectAndParseStream), format detection, regex templates
│   │   ├── exports/          # Row export sinks and formatters (`loglib::exports`)
│   │   └── internal/         # Unsupported headers for loglib + test/lib only; not installed
│   │                         #   (static_parser_pipeline.hpp,
│   │                         #    streaming_parse_loop.hpp,
│   │                         #    stream_line_cutter.hpp,
│   │                         #    stream_record_writer.hpp,
│   │                         #    record_assembler.hpp,
│   │                         #    batch_coalescer.hpp,
│   │                         #    parse_runtime.hpp,
│   │                         #    line_decoder.hpp,
│   │                         #    file_identity.hpp,
│   │                         #    timestamp_promotion.hpp)
│   ├── src/                  # Library implementation (.cpp only;
│   │                         #   parse/formats/ holds one decoder per format; exports/ mirrors include/)
│   ├── README.md             # External-consumer install / find_package / link notes
│   └── CMakeLists.txt
├── app/                      # Qt6 GUI application (StructuredLogViewer)
│   ├── include/              # GUI headers
│   ├── src/                  # GUI implementation (including main_window.ui)
│   └── CMakeLists.txt
├── cli/                      # slp: Qt-free command-line tool (links loglib only)
│   ├── include/              # CLI headers
│   ├── src/                  # One command_<name>.cpp per subcommand, plus options and session helpers
│   └── CMakeLists.txt
├── test/
│   ├── lib/                  # Catch2 unit tests and benchmarks for loglib
│   ├── app/                  # Qt Test smoke tests for MainWindow (+ JSONL/logfmt fixtures)
│   ├── cli/                  # Catch2 option, golden, and end-to-end tests that run the real `slp` (CTest label `cli`)
│   ├── common/               # Test helpers shared across lib/app/log_generator
│   └── log_generator/        # Standalone multi-format fixture generator (`log_generator`)
├── cmake/                    # Shared CMake modules (warnings, FetchContent)
├── resources/                # Icons, .desktop entry, Qt resource file
├── doc/                      # End-user guide (`README.md`), `slp` reference, contributor notes, examples
├── .github/workflows/        # CI: build + test on Linux / Windows / macOS
├── CMakeLists.txt
└── README.md
```

### Library

The `lib` component (`loglib`) provides the core functionality for handling structured log data and has no Qt dependency, so it can be reused in other applications. The headers are intentionally small and each starts with a file comment.

**Supported API:** the CMake `HEADERS` file set on the `loglib` target (`LOGLIB_PUBLIC_HEADERS` in [`lib/CMakeLists.txt`](lib/CMakeLists.txt)). That list is the source of truth for v1 headers; it covers every header under `lib/include/loglib/<module>/` except those in `internal/` folders. **Unsupported:** `lib/include/loglib/<module>/internal/**`, which is not installed. Only `loglib` implementation files and `test/lib` may include internals; `app/` and `test/app/` must not. Supported headers must not include internals, Qt, or implementation libraries (`mio`, Howard Hinnant `date`, simdjson, glaze, fmt, spdlog, TBB, PCRE2). Two third-party headers are in the supported set: `enum_dictionary.hpp` includes `tsl/robin_map.h` because intern tables are part of the public layout, and the option types include `jspdlog/jspdlog.h` because a caller passes its logger in. `scripts/check-loglib-internal-includes.py` enforces those rules via pre-commit. Compiler warning flags come from the private `project_warnings` target and are not usage requirements of `loglib`. In-tree targets link the `loglib` CMake target; an installed package exports `loglib::loglib`. Install with `cmake --install build/<preset> --prefix <prefix> --component loglib`, then `find_package(loglib CONFIG REQUIRED)` and `target_link_libraries(... PRIVATE loglib::loglib)`. Do not add `lib/include` or third-party include paths to an external consumer by hand. See [`lib/README.md`](lib/README.md) for the consumer contract, timezone context, and TLS/OpenSSL notes.

See [`lib/README.md`](lib/README.md) for the module map and a walkthrough of how a log line becomes a row. Every header starts with a file comment that says what it is for.

Several helpers live under `lib/include/loglib/<module>/internal/` and are intentionally **not** part of the public API. They are kept there (rather than next to the `.cpp`s in `lib/src/`) so the unit tests in `test/lib/` can include them via the same `loglib`-prefixed include path as the public headers, without needing a per-target include-directory workaround. The most important are:

- `loglib::internal::RunStaticParserPipeline` (`static_parser_pipeline.hpp`) — the TBB three-stage pipeline used for static-file parses; see [Static vs Streaming pipelines](#static-vs-streaming-pipelines). Only the TBB filters and the workers are templates. `FileBatchDelivery`, the in-order delivery stage, is compiled once.
- `loglib::internal::RunStreamingParseLoop` (`streaming_parse_loop.hpp`) — the single-threaded read / decode / batch loop used for live tailing. Only the read loop and the `Decode` call are templates. `StreamLineCutter` (`stream_line_cutter.hpp`) cuts the bytes into lines, and `StreamRecordWriter` (`stream_record_writer.hpp`) turns the lines into rows and batches.
- `BatchCoalescer` (`batch_coalescer.hpp`) — shared by both pipelines for the "flush every ~1000 lines or 50 ms / ~250 lines or 100 ms" coalescing and for announcing each new key once, in the batch where it first appears in the input.
- `loglib::detail::FileIdentity` (`file_identity.hpp`) — POSIX `(st_dev, st_ino)` / Windows `GetFileInformationByHandle` helper used by `TailingBytesProducer` for rotation detection.
- `LineDecoder` (`line_decoder.hpp`) — the concept that every format implements once: `Decode(line, ctx, out, error)` turns one physical line into a row, and `ContinuationTarget()` names the field that continuation lines extend. `LineDecodeResult` has four outcomes: `Emit`, `Skip`, `Error`, and `Continue`. CSV uses `Skip` for its header; logfmt and regex templates can use `Continue`; JSON and CSV never do. Regex workers share immutable compiled code and match limits but own their `pcre2_match_data`.
- `DecodeBatch` (`batch_decode.hpp`) and `RecordAssembler` (`record_assembler.hpp`) — the line handling that no format repeats. `DecodeBatch` splits one batch of the mapped file into lines, removes the carriage return and the byte order mark, records line offsets, counts blank lines, numbers lines and errors, and converts the time columns. `RecordAssembler` is the only place that knows the continuation rules, in the file pipeline and in the stream loop alike: it holds the record that may still get continuation lines and reports each run of dropped lines as one error.
- `ClassifyBareScalar` (`classify_bare_scalar.hpp`) — shared inline header with `TryParseFiniteDouble`, `MakeStringCompact`, and `ClassifyBareScalar`. The logfmt and CSV decoders both use it to type unquoted values; inline (not a separate TU) so each decoder keeps within-TU inlining regardless of LTO.
- `NormalizedJsonRowWriter` (`normalized_json_row.hpp`) — shared typed JSON-object serializer used by JSON Lines row export and session-bundle export so booleans, numbers, timestamps, strings, and missing values have one wire representation. Fields follow the display order of the table's columns, and a field without a column goes last, ordered by key text.
- The shared scratch types both pipelines use live in `parse_runtime.hpp`; `timestamp_promotion.hpp` rounds out the set. Pipeline tuning is `ParserOptions::threads` / `batchSizeBytes`.

#### Error handling

The library reports problems in one of four ways, chosen by what failed. `lib/include/loglib/core/error.hpp` holds the exception types.

1. **Parsing user data never throws.** A problem with a line or record is an error in the batch, and a value that does not convert stays text.
1. **Validating user input returns `std::expected`.** `ParseQuery`, `ValidateRegexPattern` and `ValidateHeaderAnchor` return `std::expected<T, ValidationError>`, where ValidationError holds a message and, when the check knows it, the byte position in the input. A configuration is checked for its structure when it is read and not for the values in it: config sits below the parse and time modules and cannot run their checks. The values are checked where they are used: a parse reports a bad regex pattern as an error, a timestamp format that can never match leaves the values as text, and a bad print format is replaced and reported through `TakeLayoutWarnings`. Reading a regex template is the exception: it runs both regex checks and throws FormatError when one fails.
1. **Resource failures throw a `loglib::Error`.** Opening, reading and writing files and sockets, decompressing, and reading saved files such as configurations, bundles and template files throw a subclass of `loglib::Error`, which derives from `std::runtime_error`. IoError means a file, pipe or socket operation failed. It holds the path or endpoint and the system error, and `Code()` returns the system error code when there is one. FormatError means a saved file or bundle cannot be read. LimitError means a limit was reached: a configured one, such as the decompression size cap, or a fixed capacity, such as the number of distinct keys.
1. **Two control exceptions stay outside `loglib::Error`.** OperationCancelled means the stop token fired, and BrokenPipe means the reader of the output went away. A handler for `loglib::Error` does not catch them, and a library catch-all must rethrow them.
1. **A parse that fails part-way finishes its sink.** The parser reports one error in a last batch, calls OnFinished, and rethrows. A sink that threw is not called again. A cancelled parse calls OnFinished with cancelled set, then rethrows.
1. **No silent fallback.** When the library replaces a bad value, as with an invalid print format, it reports that through a warnings list the caller can show. The library never catches an error and carries on without reporting it. Destructors and other noexcept cleanup paths may swallow an error, with a comment that says why.
1. **Programming errors are asserts,** not exceptions. `std::bad_alloc` passes through.
1. **The application layer catches.** The GUI worker boundary and the `slp` command entry points turn exceptions into messages and exit codes. The library catches only to add context, such as the path, or to keep a contract, such as calling OnFinished.

#### Logging in loglib

The input and parse modules write diagnostics through a logger that the caller passes in. [`lib/README.md`](lib/README.md#diagnostics) has the rules for callers. When you add a log line:

- Take the key from `lib/include/loglib/core/diagnostic_fields.hpp`, and add it there if it is new.
- Bind context and log with jspdlog directly. A helper that logs for its caller takes a jspdlog::call_site parameter and logs through at(), so the recorded call site stays the caller's.
- Do not log per line or per batch.
- Do not log an exception that is thrown to the caller. The caller reports it.

The desktop program writes these lines to `logs/structured-log-viewer.log` in its data folder, at the level named by `SLV_LOG_LEVEL` (`info` by default). Only the primary instance writes it. `slp` writes them with `--log-file`. Both programs also write a line of their own when a run starts, with the version, and when it ends, with the exit code, so the runs in a file can be told apart.

### GUI Application

The `app` component is a Qt 6 Widgets application. It uses `loglib` for parsing and data management and exposes the data through `QAbstractTableModel` / `QSortFilterProxyModel` subclasses with support for sorting, filtering, searching, configurable columns, and live-tail streaming. Workspace restore lives in `logapp::persistence` (`workspace_persistence.hpp`); it stays in `app/` because it is Qt `QSettings` / `QJson` / path based.

The Qt-side classes that wrap `loglib` are:

- `LogModel` (`app/include/log_model.hpp`) — a `QAbstractTableModel` that owns the `LogTable`, the `QtStreamingLogSink`, the active parser `QFutureWatcher`, and (in Stream Mode) the live `BytesProducer`. Exposes a custom `EnumValueRole` (kept for external readers; the filter proxy now drives predicates directly off the table) and emits `enumColumnsChanged` for each event of the `LogTable::AppendBatch` and `FinishTypeDetection` reports (a column grew, became an enumeration or level column, or stopped being one) so `MainWindow` can rebuild the filter editor's column list and `LogFilterModel` can drop its cached enum sort ranks. Population is always streaming-driven through one of two entry points:

  - `BeginStreaming(unique_ptr<FileLineSource>, parseCallable)` / `AppendStreaming(...)` for the static `File → Open…` queue.
  - `BeginStreaming(shared_ptr<BytesProducer>, unique_ptr<StreamLineSource>, ParserOptions, optional<FormatSpec> = FormatSpec{}, readAhead = {}, StreamDetection = {})` for live-tail and network sessions. The worker calls `loglib::ParseStream` with the persisted `FormatSpec`, or `loglib::DetectAndParseStream` when the format is empty, and the model then emits `streamFormatDetected` so the session saves the format it found. Source-status and rotation events return to the GUI through queued signals.
    Both paths converge on `AppendBatch(RowBatch)`. With a non-zero `RetentionCap()` (Stream Mode), `AppendBatch` FIFO-evicts the visible row prefix before insertion and head-trims over-cap batches first so per-batch eviction stays O(cap). `Reset()` runs the full teardown (`BytesProducer::Stop()` → sink `RequestStop()` → worker join → paused-buffer flush → `DropPendingBatches()`); `StopAndKeepRows()` runs the same teardown but preserves the visible rows so the user can keep working on them after Stop.

- `QtStreamingLogSink` (`app/include/qt_streaming_log_sink.hpp`) — the bridge that turns a `loglib::ParseSink` callback running on a TBB / streaming worker thread into a `LogModel::AppendBatch` call on the GUI thread. `OnBatch` enqueues into a bounded SPSC `BoundedBatchQueue` (default capacity 32) and, on the queue's empty-to-non-empty edge, posts a single `Drain` lambda via `Qt::QueuedConnection`; subsequent enqueues until the lambda runs are coalesced under a `mDrainScheduled` atomic. The drain pulls everything pending and applies it to the model in one `AppendBatch` call. The queue gives end-to-end back-pressure: once it fills, `WaitEnqueue` parks the worker, which propagates through `BatchCoalescer` → the TBB delivery stage → the cutting stage so the parser runs at the GUI's pace and resident in-flight rows stay bounded regardless of file size. The sink owns a generation counter so a fresh `Arm()` (or a `RequestStop()`) drops any still-queued batches from a previous parse, and a separate bounded paused buffer with `Pause` / `Resume` / `SetRetentionCap` / `TakePausedBuffer` for the Stream-Mode toolbar (`Resume` coalesces the buffered batches into a single queued post). `PausedDropCount()` reports how many lines were FIFO-evicted from the paused buffer for the status bar's `… , X dropped while paused` suffix.

- `BoundedBatchQueue` (`app/include/bounded_batch_queue.hpp`) — header-only SPSC queue (`std::mutex` + `std::condition_variable` + `std::deque`) that backs `QtStreamingLogSink::mPending`. Producer side blocks in `WaitEnqueue` once the queue holds `capacity` items; consumer side never blocks (`DrainAll` moves every buffered item out). Cancellation is explicit via `NotifyStop`, which broadcasts to wake any parked producer immediately — this is paired with `RequestStop()` so teardown does not deadlock against `mStreamingWatcher->waitForFinished()`. We do not use `std::stop_token` because `loglib::StopToken` (see `lib/include/loglib/core/stop_token.hpp`) is intentionally callback-free for macOS toolchain compatibility.

- `RowOrderProxyModel` (`app/include/row_order_proxy_model.hpp`) — optional newest-first reversal layer between `LogModel` and `LogFilterModel`. A custom `QAbstractProxyModel` that does O(1)-per-row mirror mapping (no internal sort, no mapping table); structural source signals are translated and forwarded so streaming a 1 GB file scales linearly instead of the prior O(N² log N) behaviour. Driven exclusively from `MainWindow::ApplyDisplayOrder`, which keeps the proxy direction, the `LogTableView` tail edge, and the alternating-row-colours flag in lockstep, and which picks per-mode whether to consult `StreamingControl::IsNewestFirst()` (stream sessions) or `StreamingControl::IsStaticNewestFirst()` (static sessions).

- `LogFilterModel` (`app/include/log_filter_model.hpp`) — custom `QAbstractProxyModel` over `RowOrderProxyModel` implementing the multi-column filter set in the [user guide](doc/README.md#filtering). The proxy owns an explicit `std::vector<int> mAcceptedSourceRows` row-projection map (plus an O(1) reverse `mSourceRowToProxyRow`) and rebuilds it from scratch on filter / sort changes, skipping the per-row `QModelIndex` / `QVariant` round-trip that `QSortFilterProxyModel` forces. `MainWindow::UpdateFilters` orders rules cheapest-first (`BoolRowPredicate` → `EnumRowPredicate` → `TimeRangeRowPredicate` → `NumericRangeRowPredicate` → `TextRowPredicate`) so the `std::ranges::all_of` walk short-circuits on the cheapest rejection. The view chain is `LogModel → RowOrderProxyModel → LogFilterModel → LogTableView`. Heavy work lives in `loglib`:

  - Filter pass: `RebuildAcceptedRows` calls `loglib::FilterAcceptedRows(table, mFilterRules)` under `tbb::parallel_for` with thread-local buckets. The lib returns log-row indices in ascending order; the proxy lifts each to `sourceModel()` coords with one `mapFromSource` hop through a cached `mProxyChainAbove` (depth 1 in production; depth 0 when a test wires `LogModel` directly).
  - Sort permutation: `ApplySortPermutation` resolves every survivor's log row once up front, then calls `loglib::RowOrdering::Permute(logRows)`. The lib pre-materialises a `uint16_t` rank per row in parallel for `Type::Enumeration` columns and sorts via `tbb::parallel_sort` with an input-index tie-break (stable without `parallel_stable_sort`). The `RowOrdering` builds that rank itself from the table's dictionary. `LogFilterModel` keeps one ordering for the current sort, and `CurrentOrdering` builds a new one when the sort column or direction changed or `RowOrdering::IsOutdated` says the dictionary grew or was replaced (covers demote → re-promote at the same `Size()`).
  - Selection preservation: `SnapshotPersistentIndices` + `RemapPersistentIndicesForRebuild` run on every rebuild so views keep their selection across filter / sort changes (structural emit is `layoutAboutToBeChanged` / `layoutChanged`, not `modelReset`).

  Benchmark gates (1 M rows, level enum column, Release): proxy roundtrips `BenchEnumFilterApply < 500 ms` and `BenchEnumColumnSort < 1000 ms` (in `test/app/src/benchmark_main_window.cpp`); lib-side `loglib::FilterAcceptedRows < 100 ms` and `loglib::SortPermutationByColumn < 500 ms` (in `test/lib/bench/benchmark_row_filter.cpp`). Concrete predicates live in `lib/include/loglib/query/row_filter.hpp` as a closed `std::variant<EnumRowPredicate, TimeRangeRowPredicate, BoolRowPredicate, NumericRangeRowPredicate, TextRowPredicate>`:

  - `loglib::TextRowPredicate` — exactly / contains / regex / wildcard via a caller-supplied callback so Qt's regex flavours stay app-side. `MainWindow::MakeStringMatcher` pre-compiles the regex once at submission and the matcher captures it by value; it also takes an ASCII fast path via `LogModel::IsSingleLineAsciiTrim` for `Exactly` / `Contains` when both pattern and haystack are canonical ASCII single-line, collapsing to `std::string_view::operator==` / `find` (no `QString::fromUtf8` + `simplified()` per row). `MainWindow::FilterSubmitted` probes `QRegularExpression::isValid()` up front so invalid patterns are rejected with a status-bar message instead of silently hiding every row.
  - `loglib::TimeRangeRowPredicate` — inclusive begin/end range; `MainWindow::FilterTimeStampSubmitted` rejects an inverted range at submission so the predicate never sees `begin > end`.
  - `loglib::EnumRowPredicate` — multi-select equality on `Type::Enumeration` columns; pre-resolves selected strings to a `vector<bool>` indexed by `EnumValueId` for the fast path and falls back to a transparent-hash `unordered_set<string>` for rows whose slot is not yet a `DictRef`.
  - `loglib::BoolRowPredicate` — `Type::Boolean` slot equality via an `includeTrue` / `includeFalse` toggle pair. Non-bool slots reject; both toggles off rejects every row (`MainWindow::FilterBooleanSubmitted` blocks that submission upstream so the predicate never sees the all-off case at runtime).
  - `loglib::NumericRangeRowPredicate` — `std::optional<double>` min / max range over `int64_t` / `uint64_t` / `double` slots (`nullopt` on either side means unbounded). The visitor casts through `double` (precision loss above `2^53` is acceptable for filter UX); `NaN` bounds are treated as unbounded. `MainWindow::FilterNumericRangeSubmitted` rejects an inverted range and the both-sides-unbounded no-op at submission.

  A free `loglib::MatchesRow(predicate, table, row)` overload `std::visit`s to the concrete `MatchesRow` at compile time, so the per-row hot path pays neither a heap allocation nor a virtual dispatch. The comparator, the rank, and the parallel filter / sort entry points live in `lib/include/loglib/query/row_ordering.hpp` (with the internal `lib/include/loglib/query/internal/row_compare.hpp`) and `lib/include/loglib/query/row_filter.hpp` — TBB stays a `loglib`-only dependency so GUI translation units remain framework-pure.

  Sorting behaviour: `loglib::RowOrdering::Compare` (the internal `CompareRows`) is a total three-way comparator dispatched on the column's logical type. In an ascending sort `std::monostate` and slots not representable in the column's logical type (NaN in `Integer`, a stray string slot in `Floating`, etc.) share the *tail*: they compare equal to one another and strictly greater than every populated, representable value. Per-type membership of that tail bucket is documented on `CompareRows` and pinned by `test/lib/unit/query/test_row_compare.cpp`. This is a deliberate change from the pre-`CompareRows` behaviour, where invalid `QVariant`s (the prior representation of monostate slots) sorted to the *top* of an ascending sort; if a saved configuration relies on the old order, click the column header to invert direction.

- `LogTableView` (`app/include/log_table_view.hpp`) — `QTableView` subclass that owns the `TailEdge` (`Bottom` by default, `Top` in newest-first mode) and emits edge-triggered `userScrolledAwayFromTail` / `userScrolledToTail` signals. `MainWindow` wires those to auto-disengage / auto-re-engage **Follow newest** without fighting programmatic scrolls. In newest-first mode the view also runs the chat-app reading-position preservation pattern around `rowsInserted` / `layoutChanged`, anchoring the topmost visible row across batches so the user's place in history is stable while new lines arrive on top.

- **Column reorder & hide.** The horizontal header has `setSectionsMovable(true)` and `setContextMenuPolicy(Qt::CustomContextMenu)` while idle, but `MainWindow::SetConfigurationUiEnabled(false)` flips both back off for the duration of every streaming session (alongside Load/Save/Preferences) so a header drag cannot race with parser-thread `AppendKeys` mutating the column layout. The `View` menu is intentionally **not** gated -- it stays reachable as the escape hatch even mid-stream and only flips `Column::visible` (no rotation, no key-cache mutation). Dragging a section fires `QHeaderView::sectionMoved`, which `MainWindow::OnHeaderSectionMoved` translates into a source-mutating `LogModel::MoveColumn(src, dest)` plus a remap of the live `mFilters` map. `ColumnLayout::MoveColumn` rotates the column vector. Filters, highlight rules and the sort name their columns by keys, so they follow the column and nothing else is remapped. After the source move the header's visual order is reset to identity (visual == logical) by `MainWindow::ResetHeaderToIdentity()` under a re-entrancy guard backed by `qScopeGuard` (so a thrown exception cannot latch the guard); a `Q_ASSERT_X(oldVisualIndex == logicalIndex)` documents the precondition that drag-fired `sectionMoved` runs against an identity-mapped header, and a matching runtime guard in release builds restores identity and bails when that precondition is violated (so a stale visual permutation cannot scramble the source layout). Right-clicking the header pops the menu built by `MainWindow::BuildHeaderContextMenu(logical)`: a `Hide "<header>"` entry (only emitted when the clicked column is currently visible — production right-clicks only fire on visible sections, but the public test seam can target a hidden one) that calls `MainWindow::SetColumnVisible(idx, false)` (which flips `Column::visible` and `QHeaderView::setSectionHidden`, and also resets the sort to the unsorted baseline if the user just hid the column carrying the active sort indicator -- otherwise a sorted-then-hidden column would leave the sort active with no UI to clear it), plus a `Show column ▶` submenu (only present when at least one column is hidden) that re-enables a chosen column. Header labels in the `Hide` / `Show column` / `View` menus go through `MainWindow::ColumnMenuLabel(idx)`, which appends `[key1,key2]` when two columns share the same `header` so duplicate-headered columns stay distinguishable (Qt allows duplicate headers; `Column::keys` is the stable identifier). The Hide / Show / `View` menu lambdas capture each column's stable `Column::keys` snapshot rather than its transient logical index and re-resolve via `MainWindow::FindColumnIndexByKeys(keys)` at trigger time, so a streaming-induced column move (e.g. timestamp-bubble auto-promotion) between menu construction and click does not strand the action on the wrong column. The Edit action on per-filter sub-menus follows the same pattern: it captures the filter `id` and reads the live `mFilters[id]` at trigger time, otherwise a reorder between menu build and Edit would freeze `filter.row` at the old index and `AddFilter`'s type-match guard would silently drop the filter (regression test `TestEditFilterAfterColumnReorderUsesCurrentRow`). The `View` menu is the always-reachable escape hatch: it is rebuilt from the live configuration on every `aboutToShow` (`MainWindow::RebuildViewMenu`) and lists every column as a checkable `QAction`, so the user can restore visibility even when every header section is hidden. `MainWindow::ApplyColumnVisibility()` reapplies every column's `visible` flag to the header and is wired to `QAbstractItemModel::modelReset` (so any path that resets the model — `Reset`, `BeginStreaming`, teardown — picks up the persisted flags automatically) plus an explicit call inside both `TryLoadAsConfiguration` and `LoadConfiguration` because `LogModel::ReplaceLayout` replaces the columns of the table between `beginResetModel` and `endResetModel`, so the header re-initialises its section count. `LogFilterModel::MatchRow` (the engine behind **Find**) skips columns whose `Column::visible` is false, so a Find hit on an invisible cell can never strand the user with a row scrolled into view but no visible matched cell. `BuildHeaderContextMenu` is public because the offscreen-QPA `findChild<QMenu*>` traversal bug (see `FiltersMenu()`) blocks the natural test path.

- **Session persistence.** A tab's `LogSession` owns a `loglib::SessionView` (filter expression, sort, highlight rules and anchors), and its `LogModel` owns the `ColumnLayout` of its table. **Save Session\\u2026** writes a full configuration (columns, view and source) and **Save Configuration\\u2026** writes the columns only, through `loglib::SaveConfiguration` with `SaveScope::Full` and `SaveScope::Columns`. The runtime UUID-keyed filter map lives in app (`MainWindow::mFilters`) and is kept in step with the view by `MainWindow::SyncSessionView()`, which snapshots the live filter map, `LogFilterModel::SortColumn() / SortOrder()` (as the keys of the sorted column) and the anchors into `LogSession::View()`. It runs from every mutation point (`AddLogFilter`, `ClearFilter`, `ClearAllFilters`) and from `MainWindow::SnapshotConfiguration()`, which adds the columns and the source and is what every save uses. The filter snapshot is sorted before it lands in the view, so two saves of the same filter set write the same bytes, and the UUIDs are not persisted. A load parses the file into a `LogConfiguration` first, so a parse failure leaves the live state alone; then the columns go to the layout, the view to the session and the source to `mCurrentSource`. `MainWindow::RebuildFiltersFromConfiguration()` walks each saved filter through `ValidateFilterAgainstColumns(filter, columns)` and revives the valid ones with `AddLogFilter(..., /*deferSync=*/true)`. A filter that needs a column type is kept while its column is still waiting for the detector, because a file holds the type of a column only when the user chose it. Drops surface through `MainWindow::ShowDroppedFiltersDialog(count, message)`, and tests reach it through `SetSuppressDialogsForTest(true)` and `LastDroppedFilterCountForTest()`. The test seams `SaveConfigurationToPathForTest` and `LoadConfigurationFromPathForTest` call the path-based helpers directly. Regression tests: `TestFilterPersistenceRoundtrip`, `TestFilterPersistenceMultipleTypes`, `TestFilterPersistenceDropsInvalidFilters`, `TestFilterPersistenceSaveOrderingIsDeterministic`.

- **Column editing.** `ColumnEditor` (`app/include/column_editor.hpp`) is a modal `QDialog` that drives the only user-facing path for changing per-column metadata: `header`, `type`, `autoDetect`, and `visible`. Entry points are the header right-click menu ("Edit column "X"\\u2026"; gated only by the column existing, not its visibility, so the editor is also the place to re-show a hidden column), a double-click on a diagnostics-dialog row (which emits `ConfigurationDiagnosticsDialog::editColumnRequested(int)`; `MainWindow` wires this to `EditColumn(int)` once when the dialog is lazily constructed), and the columns manager's **Edit\\u2026** button (which also routes through `MainWindow::EditColumn` so the post-accept visibility / status-bar refresh fires identically). The `Type` combo collapses the `(Type::Any, autoDetect == true)` pair into a single "Auto-detect" entry at the top; "Any value (no type check)" stays as a distinct option for `Type::Any` with `autoDetect == false`. `Apply()` writes the header and visibility through `ColumnLayout::SetColumnHeader / SetColumnVisible` and a changed type through `LogModel::ApplyColumnTypeEdit`, which calls `LogTable::SetColumnType`. It then calls `LogModel::RefreshColumnHealth()` and emits `headerDataChanged` / `dataChanged` so the table, header tooltip, decoration icon, and diagnostics status bar all flip in lockstep. `SetColumnHeader` is a new lib mutator; it renames the display label without touching `keys` (the parser's stable identifier), and out-of-range indices are a silent no-op like the rest of the `SetColumn*` family. Regression tests: `TestColumnEditorAppliesEveryField`, `TestColumnEditorAutoDetectChoiceRestoresFlag`, `TestDiagnosticsDialogDoubleClickEmitsEditRequest`.

- **Columns manager.** `ColumnsManagerDialog` (`app/include/columns_manager_dialog.hpp`) is the bulk surface that exposes every column at once and is the only entry point that handles reorder + visibility + drill-down in one place. It is a modeless `QDialog` (lazy-owned by `MainWindow::mColumnsManagerDialog`, surviving close so a second open reuses the same window) that lays out one row per `LogConfiguration::Column` with five cells — Header, Keys, Type (auto-detect collapses into "Auto-detect" the same way it does in the column editor), Auto-detect (Yes/No), Visible (in-place `Qt::ItemIsUserCheckable` checkbox). The Move up / Move down buttons go through `LogModel::MoveColumn(src, dest)` (the same path the header drag uses, so filter row-remap and saved sort indices remain in lockstep), Edit\\u2026 routes through `MainWindow::EditColumn(int)` (and a row double-click does the same), and the Visible checkbox writes through `MainWindow::SetColumnVisible(int, bool)` rather than the lib mutator directly so the header `setSectionHidden` flag, the View menu's checked state, and the sort-on-hidden-column reset all stay coherent. The table auto-refreshes when `LogModel::modelReset`, `LogModel::headerDataChanged`, or `LogModel::columnHealthChanged` fires, so out-of-band column moves (header drag, streaming-driven type promotion, configuration load) never leave the manager lying to the user. Entry point: the **Manage columns\\u2026** action at the top of the rebuilt `View` menu (`MainWindow::RebuildViewMenu` adds it before the separator and the per-column toggle list, so it stays reachable even when zero columns exist). The Move-up / Move-down boundary clamps to a no-op (rather than wrap / assert) so a user can mash the button without breaking the model. Regression tests: `TestColumnsManagerListsEveryColumn`, `TestColumnsManagerVisibilityToggleHidesColumn`, `TestColumnsManagerMoveDownReordersColumns`, `TestColumnsManagerMoveAtBoundariesIsNoOp`, `TestViewMenuManageColumnsActionOpensDialog`.

- **Configuration diagnostics.** `LogTable::ComputeColumnTypeHealth(columnIndex)` returns `{totalSlots, presentSlots, matchingSlots}` per column; the app caches this snapshot on `LogModel::mColumnHealth` and only recomputes when something changes — `RefreshColumnHealth` runs in `TeardownStreamingSessionInternal(resetTable=true)` so post-reset state clears, and `MainWindow`'s `streamingFinished` handler runs it again once data has settled. The cache hangs off three Qt surfaces: (1) `LogModel::headerData(section, Horizontal, ToolTipRole)` renders a per-column HTML tooltip listing keys, configured type, and (when `presentSlots > matchingSlots`) a red "N of M values do not match the configured type" line; (2) `headerData(..., DecorationRole)` returns `QStyle::SP_MessageBoxWarning` so the mismatched header gets a small triangle next to the label; (3) a status-bar `QPushButton` (`MainWindow::mDiagnosticsButton`, object name `diagnosticsButton`) shows `"N column mismatch(es)"` and opens the modeless `ConfigurationDiagnosticsDialog`. The dialog walks the same `LogModel::ColumnHealth` snapshot (no second table scan) and exposes header / configured type / auto-detect / total / present / matching / mismatched / mismatch%; auto-refresh is wired to `LogModel::columnHealthChanged` so a column-editor change re-renders without re-opening the window. Aggregation goes through `ConfigurationDiagnosticsDialog::MismatchedColumnCount(model)` so the status bar and the dialog cannot disagree. Tests use `findChild<QPushButton*>("diagnosticsButton")` and `isHidden()` (not `isVisible()`, which collapses to false on the offscreen-QPA hidden parent). Regression tests: `TestColumnHealthFlagsMismatchedType`, `TestDiagnosticsButtonSurfacesMismatchCount`, `TestDiagnosticsDialogListsMismatchedColumns`.

- `StreamingControl` (`app/include/streaming_control.hpp`) — `QSettings`-backed transactional store for the **Streaming** and **Static (file mode)** groups of `PreferencesEditor` (retention cap, stream-mode newest-first flag, static-mode newest-first flag). Ok / Cancel transactional pattern: in-memory mutation, `SaveConfiguration` commits to `QSettings`, `LoadConfiguration` reverts the in-memory state to the persisted values.

- `PreferencesEditor` (`app/include/preferences_editor.hpp`) — Qt widget hosting the **Theme**, **Streaming**, **Static (file mode)**, and **Session History** groups; emits `streamingRetentionChanged` / `streamingDisplayOrderChanged` / `staticDisplayOrderChanged` / `showLevelIconsChanged` / `highContrastLevelsChanged` on Ok so `MainWindow::ApplyDisplayOrder` and the theme/level-icon hooks can re-apply them live with mode-aware dispatch. The Theme group is wired through `ThemeControl` (`app/include/theme_control.hpp`) — single owner of the active theme, the per-`LogLevel` brush / font / icon cache, and the Auto-mode `colorSchemeChanged` listener that re-resolves Light \<-> Dark on OS palette flips. User themes live under `<AppDataLocation>/themes/*.json` and shadow built-ins by `name`; built-ins ship under `resources/themes/*.json`.

- `RegexTemplatesEditor` (`app/include/regex_templates_editor.hpp`) — modeless editor for the merged built-in and user catalog. Its form covers `name`, `pattern`, samples, auto-detect, priority, `continuationMode`, `headerAnchor`, and description. Built-ins are read-only; duplicate one to customize it. Validate and Save compile both regex fields, and Validate checks samples. `RegexTemplateRegistry` owns merging, user shadowing, disk reload, and the `loglib::RegexTemplateCatalog` it hands to detection; `NetworkStreamDialog` only consumes the merged picker.

- `MainWindow` (`app/include/main_window.hpp`) — window host for chrome, dialogs, and menus. File-open and stream-mode entry points still live here; ingest, decompression, and export completions resolve a hosted `SessionInstanceId` through `SessionOperationController` (`app/include/session_operation_controller.hpp`) and update only that session. See [Session tabs](doc/session-tabs.md) for tab ownership, switch ordering, dock binding, callback origin, and close ordering.

- Session-bundle UI flow — `SessionBundleDialog` collects the destination and encoder settings. `MainWindow::ExportSessionBundle` stops active producers before dispatching `WriteSessionBundle` through the shared progress/cancel machinery. A lone bundle opened into a fresh session may apply configuration retained from its metadata line.

### Configuration file

A configuration file is JSON that `loglib::LoadConfiguration` reads and `loglib::SaveConfiguration` writes. A session bundle stores the same JSON on its metadata line, through the same functions. The shape is:

```json
{
  "version": 1,
  "columns": [ { "header": "...", "keys": ["..."], "type": "time", "printFormat": "...", "parseFormats": ["..."], "visible": true, "levelMapping": [["...", "..."]] } ],
  "view": { "expression": { ... }, "sort": { "columnKeys": ["..."], "direction": "ascending" }, "highlightRules": [ ... ], "anchors": [ ... ] },
  "source": { ... }
}
```

The field names follow the C++ members of `LogConfiguration`, `Column`, `SessionView` and `SourceDescriptor`.

- `version` is required and must be 1. Any other value, or a missing version, is a `FormatError` that names the file.
- Unknown keys are errors at every level. The error names the key and the file.
- `header` and `keys` of a column and the top-level `version` and `columns` are required. Every other field is optional and takes the default of its C++ member, which is documented on the member.
- A column's `type` is written only if the user chose it. A column the detector owns (`autoDetect` is true) is written without a type. On load, a column without a type is a column with `autoDetect` true and type `any`, and it is detected again. A column with a type has `autoDetect` false. So a saved file holds the choices of the user, and the detected types stay with the table. A column that `AppendKeys` makes a Time column because of its key name counts as chosen. A column with `"type": "string"` whose key names a JSON object keeps that object whole: the JSON parser stores it as its JSON text instead of flattening it.
- A filter leaf is `{ "kind": "leaf", "condition": { ... } }`. A highlight rule is `{ "name": "...", "enabled": true, "condition": { ... }, "style": { "foregroundIndex": 0, "backgroundIndex": 0, "bold": false, "italic": false } }`. The `condition` of both is a `FilterCondition` as one object: `columnKeys`, a `kind` and the members of that kind. `text` has `match` and `pattern`, `time` has `begin` and `end`, `number` has `min` and `max`, `enumeration` has `values`, and `boolean` has `includeTrue` and `includeFalse`.
- A source lists its files as `"locators": [ { "path": "C:/logs/app.log", "key": "c:/logs/app.log" } ]`. The `path` is the form to open, and the `key` is what `loglib::MakePathKey` gives for it: an absolute, normalized UTF-8 path with forward slashes, lower-cased on Windows and macOS. Both are required and a key must not be empty. Anchors name their file by the same key, in `pathKey`; it is empty for a session with one file.
- The sort names its column by `columnKeys`, found the way filter conditions find theirs with `FilterCondition::columnKeys`. Empty keys mean no sort. Its `direction` is `"ascending"` or `"descending"`.
- The `format` of a source is one object: `{ "type": "regex", "regex": { "pattern": "...", "headerAnchor": "..." }, "continuation": "untilNextHeader" }`. `type` is `json`, `logfmt`, `csv` or `regex`. The `regex` object is written for the regex format only. A regex template file is a separate format and keeps its flat `pattern`, `continuationMode` and `headerAnchor` keys.
- `SaveScope::Columns` writes `version` and `columns` only. `SaveScope::Full` also writes `view` and `source`.

### Session tabs

Multi-tab windows are documented in [`doc/session-tabs.md`](doc/session-tabs.md). That note is the source of truth for tab ownership, tab-switch ordering, shared-dock binding, completion origin, and close ordering.

### Static vs Streaming pipelines

`ParseFile` and `ParseStream` (`loglib/parse/parse.hpp`) are backed by the static-file and live-stream drivers below. They share the sink contract, the `KeyIndex` / `LogConfiguration` plumbing, and `BatchCoalescer`, but differ in concurrency model and byte source. Pick the one that matches your input. Session bundles need no entry point of their own: the bundle reader behind `OpenFileSource` takes the metadata line off the decompressed stream and writes the remaining JSONL to a temporary file, then `ParseFile` with the JSON format reads it through the ordinary `FileLineSource` static path.

| Aspect                | Static pipeline (`RunStaticParserPipeline`)                                                                                           | Streaming loop (`RunStreamingParseLoop`)                                                                                                                                                                             |
| --------------------- | ------------------------------------------------------------------------------------------------------------------------------------- | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| **Header**            | `loglib/parse/internal/static_parser_pipeline.hpp`                                                                                    | `loglib/parse/internal/streaming_parse_loop.hpp`                                                                                                                                                                     |
| **Parser entry**      | `ParseFile(FileLineSource&, const FormatSpec&, ParseSink&, ParserOptions)`                                                            | `ParseStream(BytesProducer&, StreamLineSource&, const FormatSpec&, ParseSink&, ParserOptions, std::string readAhead)`; the caller owns the producer, and `readAhead` (bytes detection already read) is parsed first. |
| **Use case**          | Static `File → Open…` queue, `loglib::LoadFile(path)`, the `[parse_sync]` / `[large]` / `[wide]` benchmarks.                          | Stream Mode (live tail), the `[stream_latency]` benchmark.                                                                                                                                                           |
| **Concurrency**       | `oneapi::tbb::parallel_pipeline`, three stages (cut serial, decode parallel, deliver in order serial). One TBB worker pool per parse. | Single thread driven by the parser worker. The target is thousands of lines/s, so TBB overhead is not warranted.                                                                                                     |
| **Byte source**       | mmap through `FileLineSource`. `StableBytes()` is the mapping, so emitted values can be `Slice` (zero-copy fast path).                | `BytesProducer::Read` / `WaitForBytes`, called in a tight loop. `StableBytes()` is empty; a value found in the stored raw line is a `Slice` of it, any other value is `OwnedString`.                                 |
| **Line storage**      | `FileLineSource` mmap stays alive for the whole on-screen lifetime; `lineId` is the 0-based file-line index.                          | Per-line `std::string` in `StreamLineSource`'s deque, committed atomically by `AppendLine`; `lineId` is 1-based and monotonic.                                                                                       |
| **Coalescing target** | `STATIC_BATCH_FLUSH_LINES = 1000` lines or `50 ms` (throughput optimised).                                                            | `STREAMING_BATCH_FLUSH_LINES = 250` lines or `100 ms` (latency optimised).                                                                                                                                           |
| **Cancellation**      | `ParserOptions::stopToken` only — cooperatively checked when the file is cut into batches and at flushes in the delivery stage.       | Both `ParserOptions::stopToken` (checked between lines / batches) **and** `BytesProducer::Stop()` (releases I/O parked in `Read` / `WaitForBytes`). Either one alone cannot unblock a worker parked on I/O.          |
| **Eviction**          | Not used: a file keeps its mapping for its whole life.                                                                                | `LogTable::EvictPrefixRows` calls `StreamLineSource::EvictBefore` on the FIFO-evicted prefix once per `AppendBatch`.                                                                                                 |

Both drivers funnel through `BatchCoalescer`, which re-asserts ordering, announces each new key once in `newKeys` (the decoding workers and the streaming loop record the keys they meet, so the order is the order of first appearance in the input), and emits `OnBatch(RowBatch)` / `OnFinished(cancelled)` to whichever sink is wired in.

Both drivers share the same **multi-line record** contract:

- A decoder returns `LineDecodeResult::Continue` and exposes `ContinuationTarget()`, the `KeyId` of the field to extend. A `RecordAssembler` collects the continuation text of the open record and joins it into that field once the record is complete, so a row is built once per record. When a header names no target, the continuation lines after it are dropped because the target is missing, not as orphans.
- The streaming loop defers each header row until the next header, EOF, stop, or the 500 ms `STREAMING_PENDING_RECORD_MAX_AGE` timeout. `ExtendContinuationTarget` updates its owned field and `StreamLineSource` stores the joined raw text.
- The static pipeline carries the open record across batch edges as assembler state. A worker runs its own `RecordAssembler` from the first header of its batch to the end, and hands over the record that is still open, with its own copy of its strings, its pending blank lines and its open run of dropped lines. The lines before the first header cannot be judged by the worker, so it records them as events. The delivery stage (`FileBatchDelivery`) keeps one assembler for the whole file, replays those events into it, takes over the handed-over state, and seals the carried record when the next header arrives or the file ends. A run of dropped lines that crosses a batch edge is one error, as in the stream loop. `RowBatch::multiLineSpans` is registered only after line offsets, so `FileLineSource::RawLine(headerId)` returns the original header-through-last-continuation byte range.
- Blank lines are attached only when a later continuation proves they are inside the record; trailing or between-record blanks remain separators.
- A continuation line is dropped when no record is open (orphaned), or when the target field is missing, is not text, or the stream record reached `maxLineBytes`. Dropped lines of one cause, one after the other, are one error from the first to the last of them, reported when a header, a decode error, a skipped line or the end of the input ends the run. Blank lines inside a run do not end it and are not counted. Both drivers report the same errors for the same input, whatever the batch size, thread count or read size; `test_golden_output.cpp` checks this for every golden case.

`FormatSpec::continuation` (`continuationMode` in a template file, which `RegexTemplate::continuation` holds) accepts `none`, `indented`, or `untilNextHeader`, and it holds the mode for both regex and logfmt. `RegexSettings::headerAnchor` can replace the full-pattern header probe in the last mode. Logfmt reads any mode but `none` as indented, and detection gives it `indented`, so `slp --no-multiline-logfmt` sets `none` on a logfmt source only. A hand-built logfmt spec is `none` unless it says otherwise. JSON and CSV never return `Continue`.

### Network producers (TCP / UDP)

`TcpServerProducer` and `UdpServerProducer` are alternative `BytesProducer`s for live ingestion sourced over the network. They reuse the same streaming-loop driver and `StreamLineSource` plumbing as the file tailer; the only difference is who writes the bytes. As for every producer, the caller owns it (the GUI's `LogModel` keeps it in a `std::shared_ptr` for the session, `slp` for the duration of the parse) and passes it to the stream parse; the `StreamLineSource` only stores lines.

```mermaid
flowchart LR
    appA["App A"] --> tcpServer["TcpServerProducer<br/>(asio + optional asio::ssl)"]
    appB["App B"] --> tcpServer
    appC["App C"] --> udpServer["UdpServerProducer<br/>(asio UDP, plaintext)"]
    tcpServer --> queue["shared byte queue<br/>(line-granular interleave)"]
    udpServer --> queue
    queue --> streamLoop["RunStreamingParseLoop"]
    streamLoop --> sink["QtStreamingLogSink"]
    sink --> ui["LogTable / LogTableView"]
```

Notes worth knowing before adding a feature here:

- **TCP interleaving**. Each accepted session has its own carry buffer (held inside `TcpServerProducerImpl::Session<Stream>`). When a recv ends mid-line, the trailing fragment stays in that session's carry until the rest of the line lands; complete lines are atomically pushed into the shared queue. This is the only reason output from concurrent clients can interleave at line granularity rather than tearing.
- **TLS gating**. `LOGLIB_NETWORK_TLS=ON` defines the public `LOGLIB_HAS_TLS` macro and pulls in `find_package(OpenSSL REQUIRED)`. With it off, `Options::tls.has_value()` becomes a runtime error in `TcpServerProducer` (`std::runtime_error("TLS not built in")`) — by design; we want callers to fail fast rather than silently downgrade to plaintext. The unit-test suite mirrors this: `test_tcp_server_producer_tls.cpp` is only compiled when the flag is on, and CI passes `-DLOGLIB_NETWORK_TLS=ON` on every runner.
- **UDP framing**. Each datagram is treated as one or more complete log records. A trailing `\n` is appended if missing so `RunStreamingParseLoop`'s line splitter can do its job. Datagrams arriving out of order are rare enough on loopback / LAN to ignore; for WAN-grade reliability, use TCP.
- **Full queue**. `TcpServerProducerImpl` and `UdpServerProducerImpl` derive from `QueuedProducerState` (`lib/include/loglib/input/internal/queued_producer_state.hpp`), which holds the byte queue, the reader-side calls and the dropped-byte count. Its `QueueFullPolicy` decides what a full queue does: the network producers drop the oldest whole lines (`DropOldestLines`), because a sender must never be blocked, while `StdinBytesProducer` uses the same state with `WaitForReader`, so a pipe writer blocks and nothing is lost. Every producer's limit is `maxQueueBytes`, defaulting to `DEFAULT_MAX_QUEUE_BYTES` (64 MiB) in `bytes_producer.hpp`.
- **No DTLS**. UDP is plaintext-only on purpose; DTLS is a heavier dependency than the use case justifies. Encrypted log shipping is the TCP+TLS path.
- **Test certificates**. The TLS unit tests mint a fresh RSA-2048 self-signed cert per test run via the OpenSSL EVP API (`test/lib/unit/input/test_tcp_server_producer_tls.cpp`). For manual GUI testing, `openssl req -x509 -newkey rsa:2048 -keyout key.pem -out cert.pem -days 1 -nodes -subj "/CN=localhost"` works; pair with `--tls-skip-verify` on the client side.

### Data Flow

A JSON log line takes the same path through the codebase whether you opened the file from `File → Open…` or are tailing it through Stream Mode. Only the leftmost stage (and the threading model it runs in) differs:

```text
  Static path (File → Open…)             Stream path (File → Open Log Stream…)
  ┌────────────────────────────┐         ┌──────────────────────────────────┐
  │ FileLineSource over mmap   │         │ StreamLineSource over            │
  │                            │         │   TailingBytesProducer           │
  │ RunStaticParserPipeline    │         │ RunStreamingParseLoop            │
  │ (TBB cut→decode→deliver)      │         │ (single-threaded read/decode)    │
  └─────────────┬──────────────┘         └─────────────────┬────────────────┘
                │                                          │
                └──────────────────┬───────────────────────┘
                                   ▼
                         BatchCoalescer (newKeys announcement,
                         line-number cursor, flush thresholds)
                                   │
                                   ▼ OnBatch(RowBatch)
                              ParseSink
                                   │
                ┌──────────────────┴──────────────────┐
                ▼                                     ▼
          TableSink                         QtStreamingLogSink
          (loglib::LoadFile, slp)           (BoundedBatchQueue → drain
                                             lambda → AppendBatch,
                                             paused buffer, generation
                                             counter, drop counter)
                                                      │
                                                      ▼
                                          LogModel::AppendBatch
                                          • FIFO-evict the visible
                                            prefix when over the
                                            retention cap (Stream Mode)
                                                      │
                                                      ▼
                                          LogTable::AppendBatch
                                          • extends the ColumnLayout
                                            with newKeys
                                          • back-fills time columns
                                            the parser did not convert
                                                      │
                                                      ▼
                                  beginInsertColumns / beginInsertRows
                                  + dataChanged on back-filled cells
                                                      │
                                                      ▼
                                  RowOrderProxyModel (optional newest-first)
                                                      │
                                                      ▼
                                  LogFilterModel (sort + filter proxy)
                                                      │
                                                      ▼
                                         LogTableView (Qt widget)
```

1. **A `LineSource` is opened.** Static opens build a `FileLineSource` (mmap + line offsets). Stream Mode builds a `StreamLineSource` wrapping a `TailingBytesProducer`, which spawns its own worker thread, pre-fills the last *N* complete lines, watches the file via `efsw` (with a 250 ms polling fallback), and recovers from rename / copytruncate / in-place truncate / delete-then-recreate rotations.
1. **The matching parser driver runs.** `ParseFile` switches on the `LogFormat` of the `FormatSpec` and calls the format's file function in `parse/internal/format_parsers.hpp`, which runs `internal::RunStaticParserPipeline` with a factory for its line decoder; `ParseStream` calls the format's stream function, which runs `internal::RunStreamingParseLoop` with one decoder (`JsonLineDecoder` / `LogfmtLineDecoder` / `CsvLineDecoder` / `RegexLineDecoder`). The JSON path uses simdjson, whose parser lives in the decoder of each worker; the logfmt and CSV paths use in-tree state-machine tokenizers (logfmt's ported from `kr/logfmt`, CSV's a strict RFC 4180 reader); the regex path compiles one PCRE2-8 pattern (`pcre2_compile` + `pcre2_jit_compile`) at parse start, shares both the `pcre2_code*` and the matching `pcre2_match_context*` (configured once with the project's match/depth limits) read-only across the decoding workers, and gives each worker its own `pcre2_match_data*` so the JIT match path is fully concurrent and bounded by those configured limits. All four convert time text inline (`PromoteLineTimestamps`) while the freshly-written values are still hot in L1. They convert the keys of the configured `Type::Time` columns in `ParserOptions::columns`, and every key that no configured column uses and whose name `IsTimeKeyName` accepts, with the default parse formats. A decoder that looks keys up through the worker key cache has each key checked once per worker, when the cache first meets it. Keys interned before the parse, such as the CSV header or the groups of a regex, are checked once up front. CSV's parser reads the file's first non-blank line as the schema header up front, and its decoder returns `Skip` for that line (its line offset is registered like any other line, but no `LogLine` is emitted), so the static pipeline itself is unchanged and `FileLineSource::RawLine(lineId)` stays aligned to the byte stream.
   - **Static (TBB pipeline)** — the cutting stage (`serial_in_order`) carves the mmap into ~1 MiB byte ranges. The decoding stage (`parallel`) decodes them with `DecodeBatch`. The delivery stage (`serial_in_order`, `FileBatchDelivery`) assigns absolute line numbers, carries the open record across batch boundaries in its `RecordAssembler`, seals it when the next header or the end of the file arrives, and forwards the rows.
   - **Streaming loop** — reads 64 KiB chunks, splits physical lines with `StreamLineCutter`, and defers a continuation-capable row, in `StreamRecordWriter`, until its boundary is known. `AppendLine` atomically commits joined raw text and owned values. Transient EOF flushes sealed work and parks on `WaitForBytes`; rotation resumes from the replacement file.
1. **`BatchCoalescer` flushes a `RowBatch`.** Both pipelines coalesce sealed rows (1000 / 50 ms static, 250 / 100 ms streaming), announce new keys, and record how many physical lines were read (`lastLineNumber`) and which time keys the parser converted (`convertedTimeKeys`). A batch lists the configured time keys, and every other time key no later than the batch in which it first appears, so the table converts only what the parser did not. Static batches may also carry `localLineOffsets` and `multiLineSpans`.
1. **A sink consumes the batches.** Two `ParseSink` implementations ship today:
   - `TableSink` (`loglib/input/table_loader.hpp`) is the sink behind `loglib::ParseIntoTable` and `loglib::LoadFile` (`loglib/input/file_loading.hpp`), which `slp` uses. It appends each batch to a `LogTable` with `AppendBatch`, applies the column moves with `ApplyColumnMoves`, keeps the parse errors and counts the physical lines read. For a file the sink runs on a TBB pool thread, one call at a time; for a stream it runs on the caller's thread. Tests that want the raw parser output without a table use `ParseSource`, `ParseText` or `ParsePath` in `test/lib/support/include/loglib_test/parse_only.hpp`.
   - `QtStreamingLogSink` is the GUI bridge. Its `OnBatch(RowBatch)` enqueues into a bounded SPSC `BoundedBatchQueue` and lazily posts a single `Drain` lambda per drain epoch; the lambda pulls everything pending in one shot and forwards it to `LogModel::AppendBatch`. The bounded queue is the unified back-pressure point of the lib-app pipeline: when the GUI falls behind the worker parks in `WaitEnqueue`, propagating pressure all the way back to the TBB cutting stage. The drain lambda drops on a generation mismatch (a fresh `Arm()` or `RequestStop()` invalidates batches from a previous parse). While **Pause** is engaged, the sink routes batches into a bounded paused buffer (FIFO-trimmed against the retention cap, with `PausedDropCount()` tracking the loss) instead of the bounded queue; **Resume** drains the paused buffer in a single coalesced post.
1. **`LogModel::AppendBatch` updates the table.** With a non-zero `RetentionCap()` (Stream Mode), the visible row prefix is FIFO-evicted before insertion and over-cap batches are head-collapsed first so per-batch eviction stays O(cap). The batch is then handed to `LogTable::AppendBatch`, which:
   - extends the `ColumnLayout` with any `batch.newKeys` (auto-promoting names that look like timestamps to `Type::Time`),
   - back-fills any *newly* introduced time column over **all** rows (file rows + stream rows) so users never see a half-parsed timestamp column,
   - feeds every value of every auto-detect candidate column (`Type::Any` with `autoDetect == true`) into the per-column `ColumnEvidence` of `internal::ColumnTypeInference` (`table/internal/column_type_inference.hpp`), keyed on the id of the column's first known key. The evidence remembers distinct strings (capped at the enum value cap, default `64`, which `LogTable::SetEnumValueCap` changes) and counts `presenceCount` (rows where the slot was actually present, used for the promotion threshold and the no-string bail) separately from `rowsObserved` (loop progress) so a sparse column with leading missing rows is never killed before it has had a chance to appear. The same single `LogLine::FindCompact` walk per row dispatches on the slot's `CompactTag` and counts `intObservations` / `uintObservations` / `doubleObservations` / `boolObservations` for the no-string bail path (`Int64` and `UInt64` are tracked separately so future numeric widgets can differentiate signed from unsigned without a wire-format change; `boolObservations` lets a bool-only column auto-detect to `Type::Boolean` instead of bailing to `Type::Any`). Length-cap and wrong-type observations no longer kill on first sight: they accrue against a percentile budget, and the column is demoted only when `(longValueSlots + wrongTypeSlots) / totalSlots > ENUM_HEALTH_TOLERANCE_RATIO` (1%) past `ENUM_HEALTH_MIN_SAMPLES` (50). The same policy applies uniformly to candidate columns and to active `Type::Enumeration` columns regardless of provenance — an `internal::EnumColumnHealth` count per active enum column accumulates the same counters across batches via `EncodeColumnRange`. The pre-1.7 "user-pinned columns ignore the length cap forever" escape hatch is gone: user intent is honoured up to the same tolerance, then demoted with a back-fill notification. Promotion uses one threshold for files and streams: any candidate that has seen at least `ENUM_PROMOTION_MIN_ROWS = 2` *presences* and is still under cap flips to `Type::Enumeration` immediately, so a slow vocabulary still gets the enum UI, and the value and length caps demote a bad guess. Columns that appear too rarely are picked up by the permissive `FinishTypeDetection` end-of-parse sweep. On promotion an `EnumDictionary` is allocated in the registry, every existing row's slot for that column is re-encoded in place to a `DictRef`, and `enumColumnsChanged` is queued for emission. `enumColumnsChanged` also fires when an already-promoted dictionary grows mid-stream (so `EnumRowPredicate`'s bitset is rebuilt against the larger dictionary instead of stale-falling-back to the slow string-set path). Bail paths route to a semantically meaningful terminal type instead of `Type::Any`: a candidate killed by the length-cap percentile or a value-cap overflow becomes `Type::String`; a no-string candidate becomes `Type::Boolean` (only bools seen), `Type::Integer` (only ints / uints seen), `Type::Floating` (only doubles), `Type::Number` (mixed ints and doubles), `Type::String` (only strings too long for an enumeration), or `Type::Any` (no values observed yet, bools mixed with numerics, or long strings mixed with either — `TypeFromNonStringCounts` treats such a mix as unclassifiable rather than silently casting bools through `double`). Detection remembers a column it decided as `Type::Any`, so it is not examined again until the user hands it back to detection or the layout is replaced; `LogTable::IsAwaitingDetection` tells such a column from one that still waits. The terminal type itself prevents re-scanning, so a column that briefly looked enum-like never oscillates within the session,
   - and returns an `AppendBatchResult` with two ordered lists, `events` and `columnMoves`, plus the batch `errors`. The events are the rewritten rows (`RowsRewritten`) and the enumeration changes, in the order a viewer announces them. The moves bring new time columns to the front and new Level columns to the canonical slot, and are already resolved: each is valid when the earlier ones have been applied.
     The model does not recompute any of this. It walks the events, emitting `dataChanged` for rewritten rows and one `enumColumnsChanged` per enumeration change, and stores the level values of a demoted Level column for the filter rewrite. Then it applies each move through `LogModel::MoveColumn`, which wraps `LogTable::MoveColumn` in `beginMoveColumns` / `endMoveColumns`. Callers without a view use `LogTable::ApplyColumnMoves`. `LogModel::EndStreaming` does the same with the `FinishTypeDetection` result and adds its errors to the streaming errors. Around the table call the model emits `beginInsertColumns` / `beginInsertRows` (and `beginRemoveRows` / `endRemoveRows` for the FIFO eviction), plus `lineCountChanged` / `errorCountChanged` / `rotationDetected` / `sourceStatusChanged` / `enumColumnsChanged` so `MainWindow` can tick the status-bar label (`Parsing <file>` / `Streaming <file>` / `Paused` / `Source unavailable` / `… — rotated`) and rebuild the filter editor's column list when an enum column appears or disappears.
1. **The view renders the rows.** `RowOrderProxyModel` optionally reverses source order, `LogFilterModel` applies sort and filters, and `LogTableView` renders the result. **Edit → Copy** obtains each row through `LineSource::RawLine(lineId)`. Single-row copy preserves that text; multi-row copy escapes backslash and embedded CR/LF before adding LF record separators.

A few cross-cutting invariants hold this together:

- **Each `LineSource` outlives every `LogLine` that quotes it.** That is why `LogModel::Reset()` / `LogModel::StopAndKeepRows()` and `~LogModel()` run a strict teardown order — `BytesProducer::Stop()` first (releases the live-tail worker parked on I/O), then sink `RequestStop()` (which both trips the `stop_token` and calls `mPending.NotifyStop()` so a worker parked on `BoundedBatchQueue::WaitEnqueue` wakes immediately instead of deadlocking the join), then `mStreamingWatcher` join, then paused-buffer flush, then `DropPendingBatches()` (which also drain-and-discards the bounded queue) — before tearing down the `LogTable`. The cooperative `stop_token` only halts the cutting loop / the streaming-loop top, but tasks already in flight keep reading from the source.
- **The parser sees a snapshot of the time columns.** Both the static queue (`MainWindow::StreamNextPendingFile`) and the Stream Mode entry (`MainWindow::OpenLogStream`) copy the time columns of the layout into `ParserOptions` and gate the configuration menus for the duration of the parse, so a configuration edit racing past the UI gate cannot still affect the in-flight parse.
- **`KeyIndex` is the single source of truth for column identity** across the streaming workers, the `ColumnLayout`, and `LogTable`'s back-fill logic. It is append-only and assigns dense ids, so it doubles as an index into per-key arrays. `LogTable::AppendBatch` uses it identically for static-file rows and for stream rows.
- **Stream-Mode retention is a model-level concern, not a parser one.** The parser keeps appending lines to `StreamLineSource` regardless of cap; `LogModel::AppendBatch` is the only place that evicts (visible prefix + over-cap-batch head trim + paused-buffer trim), and it is a no-op when `mRetentionCap == 0` so the static path executes zero new instructions.
- **Enum dictionaries are owned by `LogData`** and shared by every `LineSource` in it via a borrowed `EnumDictionaryRegistry *`, which `LogData::AddSource` sets once. The registry sits behind a `unique_ptr`, so moving the `LogData` or the `LogTable` never invalidates those pointers. Promotion / demotion always run on the `LogTable` thread inside `AppendBatch`; readers (e.g. `LogLine::Value` materialising a `DictRef`, the filter editor populating its picker) only ever look up an existing `EnumDictionary` and never mutate one. This is why the registry uses `unique_ptr<EnumDictionary>` values — references handed out to the picker stay stable across `Insert`-driven rehashes of the parent map. Demotion clears the column from the registry *after* every slot has been re-materialised, so a stale `DictRef` can never outlive its dictionary.

### Adding a New Structured Log Format

To teach the viewer a new format (syslog, alternative-delimiter CSV, ...). The set of formats is closed by design: users add formats as regex templates, so a new built-in format is a library change, made of a line decoder, two parse functions, a detection rule and a `LogFormat` value.

1. **Add the format's source file.** Add `lib/src/parse/formats/<format>_format.cpp` and list it in `lib/CMakeLists.txt`. Declare its two functions in `lib/include/loglib/parse/internal/format_parsers.hpp`:

   - `void Parse<Format>File(FileLineSource&, ParseSink&, ParserOptions)` — the static-file entry point. Drives the TBB pipeline over the source's underlying mmap.
   - `void Parse<Format>Stream(BytesProducer&, StreamLineSource&, ParseSink&, ParserOptions, std::string readAhead)` — the live-tail entry point. Drives the streaming loop over the producer, starting with `readAhead`, and appends each parsed line to `source` via `AppendLine` so the row keeps a stable id.

   Settings the format needs come from the `FormatSpec` as extra parameters, as the continuation mode and the regex `RegexSettings` do.

1. **Write one line decoder.** A format provides a class that satisfies `LineDecoder` (`lib/include/loglib/parse/internal/line_decoder.hpp`). Its `Decode(line, ctx, out, error)` gets one physical line, never blank and without its line break, and fills `out` with the compact values of the row, sorted by key id. `ctx` holds the key index and the per-worker key cache (use `internal::InternKeyVia(...)` to intern field names), the buffer for decoded strings that cannot stay in the input (`ctx.ownedBytes`), and the memory map of the file (`ctx.stableBytes`, empty for a stream) for strings that can be referred to in place. Return `Emit` for a row, `Skip` for a prelude such as a CSV header, `Error` with a message, or `Continue` to fold the physical line into the previous record. `ContinuationTarget()` returns the field that continuation lines extend, or `INVALID_KEY_ID` when the format never continues a record. Set `static constexpr bool STRIP_BOM = true` when the first line may start with a byte order mark. The decoder may keep scratch state, such as a simdjson parser or match data, because every worker gets its own.

   The drivers do everything else: splitting lines, carriage returns, line offsets, blank lines, continuation lines and multi-line spans, error numbering and line numbers, batch coalescing, the `newKeys` announcements, timestamp promotion, and stop-token handling. A parser that interns keys before the parse starts, such as CSV with its header, passes them as `declaredKeys`, so they appear even if no row has a value.

1. **Call the drivers from both functions.** For a file, `loglib::internal::RunStaticParserPipeline` (`lib/include/loglib/parse/internal/static_parser_pipeline.hpp`) takes a factory that returns a decoder, which it calls once for each worker thread:

   ```cpp
   internal::RunStaticParserPipeline<MyLineDecoder>(source, sink, options, [] { return MyLineDecoder{}; }, declaredKeys);
   ```

   For a stream, `loglib::internal::RunStreamingParseLoop` (`lib/include/loglib/parse/internal/streaming_parse_loop.hpp`) handles `Read`/`WaitForBytes` polling, partial-line carry-over across reads, atomic `AppendLine` commits to the source, and the age limit of an open multi-line record. It takes one decoder:

   ```cpp
   MyLineDecoder decoder;
   internal::RunStreamingParseLoop(producer, source, decoder, sink, options, std::move(readAhead), declaredKeys);
   ```

   Both functions use the same decoder, so a format has no separate batch and stream code. For typed bare-value classification, reuse `internal::ClassifyBareScalar` (`loglib/parse/internal/classify_bare_scalar.hpp`) — the logfmt and CSV decoders share it.

1. **Register the format** (`lib/include/loglib/parse/format_detection.hpp` + `lib/src/parse/format_detection.cpp`):

   - Add a value to `LogFormat` (`lib/include/loglib/config/format_spec.hpp`), and any settings the format needs to `FormatSpec`.
   - Add a `case` for it to the `switch` in `ParseFile` and `ParseStream` (`lib/src/parse/parse.cpp`).
   - Declare a `LooksLike<Format>(std::string_view)` check, a bounded content probe, in `lib/include/loglib/parse/internal/format_parsers.hpp`, and call it from `DetectFormat` and `SampleFitsFormat` in the intended probe order.

1. **GUI affordance.** Static files, live-tail files, stdin, and network streams all resolve a `FormatSpec` at open time. File paths call `loglib::DetectFormat` on `loglib::ReadProbeHead`; stdin peeks with `PeekStdin` and calls `DetectFormat`; every detection takes the `RegexTemplateCatalog` of the `RegexTemplateRegistry`; network Auto-detect passes no format to `LogModel::BeginStreaming`, which then runs `loglib::DetectAndParseStream`. Adding a format requires a `LogFormat` value, Glaze metadata, the `switch` cases, and any relevant dialog entry.

1. **Generator + fixtures.** Every format plugs into one canonical, format-agnostic record type so the same synthetic data can be emitted in any format. Add a `test_common::LogFormat` serializer factory for your format in [`test/common/src/log_format.cpp`](test/common/src/log_format.cpp) (declared in [`test/common/include/test_common/log_format.hpp`](test/common/include/test_common/log_format.hpp)): a `writeLine` that serializes one `test_common::LogRecord` (and, for schema-bearing formats like CSV, a `writeHeader` over the `RecordSchema`). Schemaless-on-the-wire formats that need out-of-band configuration (like a regex-template pattern) pair a serializer factory with a well-known template name — e.g. `SyslogRfc3164Format()` alongside the shipped `"Syslog (RFC3164)"` `RegexTemplate` — so the benchmark and round-trip tests look the pattern up out-of-band via `FindTemplateByName` (see [`test/lib/support/include/loglib_test/format_specs.hpp`](test/lib/support/include/loglib_test/format_specs.hpp)). The RNG-driven generators in [`test/common/src/log_generator.cpp`](test/common/src/log_generator.cpp) already produce `LogRecord`s, so once the serializer exists you get three things for free:

   - **Unit-test fixtures**: `GeneratedLogFile("name.ext", records, MyFormat())` writes records the test holds, and `GeneratedLogFile("name.ext", StreamedRecords{count, seed}, MyFormat())` streams the large case to disk. For a test that is not about the file, parse `MemorySource(SerializeRecords(records, MyFormat()))` instead. All three are in [`test/lib/support/include/loglib_test/sources.hpp`](test/lib/support/include/loglib_test/sources.hpp).
   - **A standalone generator**: add a `FormatSpec` row to the `FORMATS` table in [`test/log_generator/src/formats.cpp`](test/log_generator/src/formats.cpp) so `log_generator --format <name>` can drive manual / Stream-Mode smoke tests and `--list-formats` shows it. Per-template synthesizers set `family` to `FormatFamily::RegexTemplate` and `templateName` to the shipped template; a unit test checks that the name exists.
   - **A streaming benchmark**: add a `test/lib/bench/benchmark_<fmt>.cpp` mirroring [`test/lib/bench/benchmark_logfmt.cpp`](test/lib/bench/benchmark_logfmt.cpp) — call `RegisterStreaming(name, tier, makeFixture, options)` with a fixture whose parser is a `bench::ParserStreamFn` (from [`test/lib/bench/benchmark_common.hpp`](test/lib/bench/benchmark_common.hpp)) that runs `ParseStream` with your format's spec on the same `StreamedRecords` records, so lines/s stays directly comparable to the other formats. List the file in [`test/lib/CMakeLists.txt`](test/lib/CMakeLists.txt) and add a row to the [Fixture inventory](#fixture-inventory).

1. **Tests.** Add Catch2 unit tests under `test/lib/` mirroring `test/lib/unit/parse/test_json_parser.cpp`, `test/lib/unit/parse/test_logfmt_parser.cpp`, `test/lib/unit/parse/test_csv_parser.cpp`, or `test/lib/unit/parse/test_regex_parser.cpp` (the latter doubles as the template-registry coverage seam via `test/lib/unit/parse/test_regex_templates.cpp`), and pipeline tests under `test/lib/unit/parse/test_parser_pipeline.cpp` if you want coverage of the static-pipeline cancellation / coalescing / new-keys paths. Stream-Mode coverage lives in `test/lib/unit/core/test_stream_line_source.cpp`, `test/lib/unit/input/test_tailing_bytes_producer.cpp`, and `test/lib/unit/input/test_stream_stop_teardown.cpp`; stdin coverage lives in `test_stdin_bytes_producer.cpp` and `test_stdin_peek.cpp`. For Qt Test smoke coverage, add fixtures under `test/app/fixtures/` and reference them from `fixtures.qrc`. Raw-byte fixtures (negative tests, hand-crafted edge cases) use `test_common::TempDir::Write(...)` for a file or `MemorySource(text)` when the test does not need a file; record-driven fixtures use `GeneratedLogFile` as above. The `test/log_generator/` binary takes `--format` (`json`, `logfmt`, `csv`, or a regex-template format like `syslog` / `apache-combined` / `java`; run `--list-formats`), `--lines` / `--size` / `--duration` limits, `--rate` pacing, `--roll-*` rotation, and `-o -` for stdin smoke tests; see [Generating logs](#generating-logs).

   Shared test code lives in [`test/common`](test/common) (no Catch, also used by `slp` tests and the generator) and in [`test/lib/support`](test/lib/support) (namespace `loglib_test`, used by the unit tests and the benchmarks). Look there before you write a helper of your own:

   - `sources.hpp`: `GeneratedLogFile`, `SerializeRecords`, `MemorySource`, `IndexedMemorySource` and `IndexedFileSource`.
   - `format_specs.hpp`: the `JsonSpec` / `LogfmtSpec` / `CsvSpec` / `RegexSpec` helpers and `FindTemplateByName`.
   - `time_zones.hpp`: the tzdata loader.
   - `parse_only.hpp`: `ParseSource`, `ParseText` and `ParsePath` run one explicit `FormatSpec` and return the raw rows, keys and errors, with no format detection and no table.
   - `sinks.hpp`: `CollectingSink` keeps every batch of a parse, `CountingSink` counts batches, rows and errors from any thread, and `StringExportSink` keeps the bytes of an export. Use `loglib::TableSink` when you want a table. A test that needs a special sink, for example one that throws or moves a clock, keeps it local and says why in one line.
   - `tables.hpp`, `filters.hpp`: `SingleColumnTable`, `AppendFixtureBatch`, `AppendingSink`, tables and batches from hand-made rows, and `CompiledEnumLeaf`.
   - `log_line_debug.hpp`: build one row with `MakeLine(Fields{...}, keys, source)` and read it back by key name.
   - `test_common/temp_dir.hpp`, `test_common/compress.hpp`: `TempDir`, `ReadFile`, `WriteFile` and `AppendFile`, and `Compress` for gzip, bzip2, xz and zstd input. A target that uses `Compress` links `test_compression`.
   - `producers.hpp`: `InMemoryBytesProducer`, and `DrainUntil` and `DrainBytes`, which read a `BytesProducer` until a condition holds or a budget runs out.
   - `fixture_params.hpp`, `row_memory.hpp`, `time_conversion_paths.hpp`, `row_compare_helpers.hpp`, `log_value_helpers.hpp`: shared by the benchmarks and the tests that mirror them.

   The comment rules in [`AGENTS.md`](AGENTS.md) apply to this shared code, and `scripts/check-loglib-docs.py` checks it in pre-commit.

Timestamp parsing / back-fill, key interning, column-layout updates, retention eviction, and Qt-side bridging fall out of the existing infrastructure as long as your decoder emits `LogLine`s through one of the two harnesses.

### Adding a Regex Template

To teach the viewer a new regex-based log format (a vendor-specific syslog dialect, a custom application log, a third-party agent's text output, ...), the recipe is "drop one JSON file"; no C++ changes are needed.

> **Before adding a template, check whether one of these already covers your format:**
>
> - **Logrus default text formatter** emits `time="..." level=info msg="..." key=val` — that's logfmt. Use the logfmt format, no template needed.
> - **Heroku router log** emits `at=info method=GET path="/" host=... fwd="..." dyno=... connect=Xms service=Yms status=200 bytes=N` — also pure logfmt. Same format.
> - **Python `logging` default** has no portable shape (each app calls `logging.basicConfig` with its own format string), so we don't ship a built-in. The conventional `%(asctime)s - %(name)s - %(levelname)s - %(message)s` shape is documented as a stock example under [`doc/regex_templates_examples/python_logging.json`](doc/regex_templates_examples/python_logging.json); copy it into `<AppDataLocation>/regex_templates/` if your app uses that layout. (Documented; not auto-detected.)

#### Built-in templates (shipped with the binary)

1. **Create a new JSON file under [`lib/data/regex_templates/<slug>.json`](lib/data/regex_templates/)** with this shape:

   ```json
   {
       "name": "My Format",
       "pattern": "^(?<timestamp>[^\\s]+)\\s+(?<level>\\S+)\\s+(?<message>.*)$",
       "sampleLines": [
           "2024-04-28T04:02:03Z INFO server started"
       ],
       "autoDetect": true,
       "priority": 20,
       "continuationMode": "none",
       "description": "One-paragraph human-readable description of what this template parses (software, columns, edge cases). For ports of upstream patterns, end with an attribution line like 'Adapted from <upstream> (<licence>)'."
   }
   ```

   - **`name`** is the human-readable picker label. It must be unique across the built-in catalog (the registry warns on collisions).
   - **`pattern`** is a PCRE2-8 regex with `(?<Name>...)` named capture groups. Each named group becomes a column at parse time. **JSON regex escaping is the one real ergonomic hit** (`\\s+` instead of `\s+`); that matches what lnav itself does in its `*.json` formats. Avoid Oniguruma-only constructs (`\K`, possessive quantifiers, dotted-name captures); PCRE2 won't compile them.
   - **`sampleLines`** is a list of example inputs that the pattern must match. The build-time test sweep ([`test/lib/unit/parse/test_regex_templates.cpp`](test/lib/unit/parse/test_regex_templates.cpp)) compiles every shipped JSON and asserts each sample line matches its pattern, so a typo fails CI loudly.
   - **`autoDetect`** (default `true`) controls whether the template participates in the regex byte probe. Set it to `false` for templates that should remain picker-only.
   - **`priority`** (integer; lower probes first) controls probe order. Built-ins are curated between 10 and 30: `10` = specific / probe-early (syslog, Apache Combined, glog, Postgres, ...), `15` = next-most-specific (Apache Common), `20` = moderate (Java, spdlog, env_logger), `30` = generic fallback (`[LEVEL]`). User templates default to `100` (probed after every built-in). The build-time test sweep also asserts every shipped built-in has a priority below `100`.
   - **`continuationMode`** (default `"none"`) controls record framing. `"indented"` folds lines starting with space or tab. `"untilNextHeader"` folds every non-header line, detected with `PCRE2_ANCHORED | PCRE2_PARTIAL_HARD`. Both append to the last named group in source order. That capture must be present and classify as a string for each header; otherwise continuation lines are dropped and reported.
   - **`headerAnchor`** (optional; used only by `"untilNextHeader"`) supplies a cheaper header-recognition regex. Empty reuses the main pattern. The editor compiles this field on Validate and Save, but it does not prove that every header accepted by the main pattern also matches the anchor; keep the two predicates equivalent.
   - **`description`** is a free-form, multi-line string that describes what the template parses: what software emits this format, what the columns mean, known edge cases, etc. It is surfaced in the `Regex templates` editor and (for ports) doubles as the attribution citation the licence-bundle generator stitches into `THIRD_PARTY_LICENSES.txt`. For ports, end the paragraph with a citation line naming the source file path and licence (e.g. `Adapted from lnav src/formats/<file>.json (BSD-2-Clause)`). For grok-derived templates from `logstash-patterns-core`, also document which `%{PATTERN:name}` macros you inlined into plain PCRE2 (no `%{...}` may remain in the final pattern).

1. **Build.** The CMake step [`cmake/EmbedRegexTemplates.cmake`](cmake/EmbedRegexTemplates.cmake) picks up every `*.json` file in the directory and embeds it as a `constexpr std::string_view` in a generated `regex_templates_embedded.cpp`. No CMake list edits required.

1. **Verify.** Run the regex-template tests:

   ```sh
   ctest --preset release -L regex_templates  # or just: tests.exe '[regex_templates]'
   ```

   The sweep compiles every shipped JSON, asserts each sample line matches its pattern, checks `priority` is set, and round-trips the pattern through `loglib::RegexTemplateCatalog::FindByPattern`.

1. **(Optional, for popular formats) synthesizer + round-trip + benchmark.** If the new template covers a widely-shipped format (syslog, an Apache/nginx dialect, a common language runtime logger, ...), add a matching `test_common::LogFormat` factory in [`test/common/src/log_format.cpp`](test/common/src/log_format.cpp) that emits random lines conforming to the template's pattern (see `SyslogRfc3164Format()` / `ApacheCombinedFormat()` / `JavaLogFormat()` for the pattern). Wire it into all three seams so the format lands in every downstream harness:

   - **`log_generator` CLI:** add a `FORMATS` row in [`test/log_generator/src/formats.cpp`](test/log_generator/src/formats.cpp) so `log_generator --format <name>` picks it up (and the row shows in `--list-formats`).
   - **Round-trip test:** add a `TEST_CASE` in [`test/lib/unit/parse/test_regex_template_generators.cpp`](test/lib/unit/parse/test_regex_template_generators.cpp) that runs 1000 synthesized records through `ParseFile` with the template's regex settings and asserts zero errors. This is the load-bearing drift guard between the synthesizer and the pattern.
   - **Streaming benchmark:** add a `RegisterTemplateBenchmark(...)` call in [`test/lib/bench/benchmark_regex.cpp`](test/lib/bench/benchmark_regex.cpp) so per-template MB/s and lines/s land in the same regression-gate row.

   Skip this step for niche / vendor-specific templates: `sampleLines` in the JSON is enough to keep [`test_regex_templates.cpp`](test/lib/unit/parse/test_regex_templates.cpp) covering the template's parse surface.

#### User templates (per-install)

Users (and developers iterating on a template before submitting it) manage per-install templates through `Settings → Regex templates...`, which opens the dedicated `RegexTemplatesEditor`:

- The left pane lists every entry in the merged catalog with `(user)` and `(manual only)` badges.
- The right pane shows every field. Built-ins are read-only; `Duplicate selected` creates an editable user draft and preserves the source pattern, samples, flags, priority, continuation mode, header anchor, and description.
- `New template...` starts a blank draft with `autoDetect = true`, `priority = 100`, and `continuationMode = none`.
- `Validate` compiles the main pattern and header anchor, then checks every sample with the same whole-line match used by auto-detection. `Save` repeats both compile checks, writes `<name>.json`, and refreshes the merged registry. Neither action validates continuation-target runtime types or the semantic equivalence of `headerAnchor` and the main pattern.
- `Open templates folder` reveals the user folder for out-of-app editing; `Reload from disk` rescans (useful after a manual edit or a JSON dropped in by a sibling tool).

The folder is created on first launch and lives under:

- **Windows:** `%APPDATA%\Roaming\StructuredLogViewer\regex_templates\`
- **Linux:** `~/.local/share/StructuredLogViewer/regex_templates/`
- **macOS:** `~/Library/Application Support/StructuredLogViewer/regex_templates/`

User files use the same schema as built-ins and shadow a same-`name` built-in in the picker. A file that is not valid JSON, or whose `pattern` or `headerAnchor` fails the checks that `Save` runs, is skipped with a warning in the log: it is not listed in the editor and takes no part in detection. Fix it by hand and use `Reload from disk`. Saving a template under its name asks before replacing the file.

User templates join auto-detection through `loglib::RegexTemplateCatalog::WithExtras(...)`: `RegexTemplateRegistry::Discover()` and `Reload()` rebuild its catalog, and callers pass `RegexTemplateRegistry::Catalog()` to `loglib::DetectFormat`, `loglib::StreamDetection::templates` and `loglib::LoadOptions::regexTemplates`. Built-ins probe before user templates; each tier is sorted by ascending `priority`. A user template therefore cannot steal a match from a shipped template.

The `Network Stream` dialog only consumes the picker; the `Save as template...` button has been moved out of that dialog into the dedicated editor so template lifecycle has one canonical home.

## Prerequisites

- **CMake** 3.28 or newer
- **Qt** 6.1 or newer (CI builds with Qt 6.12 LTS)
- A C++23-capable toolchain:
  - Linux: GCC 13+ or Clang 17+
  - Windows: MSVC 2022 (Visual Studio 2022)
  - macOS: Xcode 15+ / Apple Clang

Most third-party C++ dependencies (`date`, `fmt`, `spdlog`, `jspdlog`, `Catch2`, `benchmark`, `mio`, `glaze`, `simdjson`, `robin-map`, `efsw`, `asio`) are fetched automatically via `FetchContent`. To use system copies instead, pass the corresponding option when configuring — one of `USE_SYSTEM_DATE`, `USE_SYSTEM_FMT`, `USE_SYSTEM_CATCH2`, `USE_SYSTEM_BENCHMARK`, `USE_SYSTEM_MIO`, `USE_SYSTEM_GLAZE`, `USE_SYSTEM_SIMDJSON`, `USE_SYSTEM_ROBIN_MAP`, `USE_SYSTEM_EFSW`, `USE_SYSTEM_ASIO` (e.g. `-DUSE_SYSTEM_FMT=ON`). See [`cmake/FetchDependencies.cmake`](cmake/FetchDependencies.cmake) for the pinned versions.

`loglib` also links against [oneTBB](https://github.com/uxlfoundation/oneTBB) (Intel oneAPI Threading Building Blocks) for the parallel JSON parsing pipeline and against [efsw](https://github.com/SpartanJ/efsw) for the cross-platform filesystem watcher behind Stream Mode's `TailingBytesProducer`. oneTBB is fetched at `v2023.1.0` by default; pass `-DUSE_SYSTEM_TBB=ON` to use a system installation, which must be **>= 2021.5** (the first oneAPI-style release that ships `tbb::filter_mode` / `tbb::parallel_pipeline`). efsw is fetched at `1.6.3`; the matching `USE_SYSTEM_EFSW` knob picks up a system copy. On Windows, the build copies `tbb12.dll` next to `StructuredLogViewer.exe` and the test binaries automatically (both into the build tree and the install tree) — keep it next to the executable when redistributing.

The TCP / UDP network producers use [standalone Asio](https://github.com/chriskohlhoff/asio) (header-only, BSL-1.0, fetched at `asio-1-38-2`). TLS for the TCP producer is gated behind the **`LOGLIB_NETWORK_TLS`** CMake option (default `ON`) and consumes system OpenSSL via `find_package(OpenSSL REQUIRED)`. Install the dev package on each platform:

- **Linux** (Debian / Ubuntu): `sudo apt-get install libssl-dev`
- **Windows**: `choco install openssl --yes` (default install root: `C:\Program Files\OpenSSL-Win64`); the configure step needs `OPENSSL_ROOT_DIR` set if the install is somewhere non-default.
- **macOS** (Homebrew): `brew install openssl@3` and pass `-DOPENSSL_ROOT_DIR=$(brew --prefix openssl@3)` at configure time so CMake skips the system-Python fork of OpenSSL.

If you don't need TLS (developer build, AppImage smoke check, local fuzzing), pass `-DLOGLIB_NETWORK_TLS=OFF` at configure time and OpenSSL becomes unnecessary; `TcpServerProducer` then only accepts plaintext clients and the corresponding TLS unit tests are excluded from the suite. CI passes `-DLOGLIB_NETWORK_TLS=ON` on every runner so released binaries always include TLS.

The Windows build also copies the OpenSSL runtime DLLs (`libssl-3-x64.dll`, `libcrypto-3-x64.dll`) next to `StructuredLogViewer.exe`; if the post-build step warns that it could not locate them, set `OPENSSL_ROOT_DIR` so its `bin/` subdirectory contains the expected files. macOS resolves OpenSSL via the Homebrew rpath, and Linux relies on the system `libssl.so.3` provided by the distro (or the AppImage bundle for distributable builds).

### Third-party license bundle

[`cmake/BundleLicenses.cmake`](cmake/BundleLicenses.cmake) aggregates the LICENSE / COPYING text of every linked dependency into a single `THIRD_PARTY_LICENSES.txt` and stages it (plus the project's own `LICENSE`) next to the executable in the build tree, the install tree, and every packaged artifact (Linux AppImage, Windows zip, macOS DMG). It picks up FetchContent-staged deps via `FetchContent_GetProperties` so the lookup survives the `block()`-scoped `FetchContent_MakeAvailable` calls in [`cmake/FetchDependencies.cmake`](cmake/FetchDependencies.cmake). OpenSSL and Qt are system / find_package deps; their attribution texts live as snippets under [`cmake/license_snippets/`](cmake/license_snippets/) (the OpenSSL section is gated on `LOGLIB_NETWORK_TLS=ON` so a no-TLS build does not falsely advertise it).

When adding a new third-party dependency to `cmake/FetchDependencies.cmake`, append an entry to the `FETCHED_DEPS` list inside `bundle_third_party_licenses` so its license is included automatically. For system-only deps that ship a fixed license text (Qt, OpenSSL), drop a snippet under `cmake/license_snippets/` and add a `_bundle_collect_entry` call.

## Building

All build configurations are defined in [`CMakePresets.json`](CMakePresets.json) (CMake 3.28+). The shared presets are:

| Preset             | Build type       | Purpose                                                                                                                                                                                                                                                                                                                                                                       |
| ------------------ | ---------------- | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `release`          | `Release`        | Optimized build, used by CI and releases.                                                                                                                                                                                                                                                                                                                                     |
| `debug`            | `Debug`          | Full debug info and assertions.                                                                                                                                                                                                                                                                                                                                               |
| `relwithdebinfo`   | `RelWithDebInfo` | Release optimizations + debug info (perf).                                                                                                                                                                                                                                                                                                                                    |
| `clang-asan-ubsan` | `RelWithDebInfo` | Clang 23 + AddressSanitizer + UndefinedBehaviorSanitizer. CI gating; see [Sanitizers and coverage](#sanitizers-and-coverage).                                                                                                                                                                                                                                                 |
| `clang-tsan`       | `RelWithDebInfo` | Clang 23 + ThreadSanitizer (excludes `apptest_streaming` / `apptest_files` / `apptest_columns` / `apptest_filters` / `apptest_sessions` / `apptest_recents` / `apptest_recents_locks` / `apptest_main_window` / `apptest_overview_rail` / `apptest_histogram` / `apptest_highlight_rules` / `apptest_session_tabs` for Qt-internal false positives). CI gating; same section. |
| `clang-coverage`   | `RelWithDebInfo` | Clang 23 + source-based coverage. CI leg also runs `cpp-linter-action` against this build's `compile_commands.json`; no separate tidy preset.                                                                                                                                                                                                                                 |
| `clang-fuzz`       | `RelWithDebInfo` | Clang 23 + ASan + UBSan + libFuzzer instrumentation, Linux only. Builds only the `fuzz_<target>` executables. See [Fuzzing](#fuzzing).                                                                                                                                                                                                                                        |

Each preset uses the **Ninja** generator and writes to `build/<presetName>/`. They also enable `CMAKE_EXPORT_COMPILE_COMMANDS` so `clangd`, `clang-tidy`, and other tools work out of the box. Matching `buildPresets`, `testPresets`, and `workflowPresets` are defined with the same names. Three extra benchmark-only test presets — `release-benchmark`, `relwithdebinfo-benchmark` and `release-benchmark-smoke` — opt into the long-running benchmarks and their quick smoke tier (see [Benchmarking](#benchmarking)).

### Quick start

Configure, build, and test in one shot:

```sh
cmake --workflow --preset release
```

Or run the steps individually (handy for iterative development — CI does this too):

```sh
cmake --preset release             # configure
cmake --build --preset release     # build
ctest --preset release             # unit + Qt smoke tests (skips benchmarks)
ctest --preset release-benchmark   # opt-in: parser benchmarks only, verbose
```

### Windows

Run the same commands from the **Developer PowerShell for VS 2022** (or Developer Command Prompt) so that `cl.exe` and Ninja are on `PATH`. `scripts/Enter-DevShell.ps1` does that for the current PowerShell session.

The `release` / `debug` / `relwithdebinfo` presets also declare Ninja `architecture` / `toolset` with `strategy` `external`, plus a Qt Creator vendor compiler pin to `cl.exe`. CMake itself ignores those fields (so Linux and macOS `cmake --preset` is unchanged); Qt Creator and Visual Studio use them to inject the MSVC environment and to prefer `cl.exe` over other compilers on `PATH` (commonly LLVM `clang++`). Do not put `CMAKE_C_COMPILER=cl.exe` on those shared presets — Unix CI uses the same names. The Clang sanitizer / coverage presets inherit `_base` directly and keep pinning `clang-23`.

### Machine-specific overrides (`CMakeUserPresets.json`)

For paths that differ between machines (typically your Qt install), add a `CMakeUserPresets.json` at the repo root — it is gitignored and merged with `CMakePresets.json` automatically. Example:

```json
{
    "version": 6,
    "cmakeMinimumRequired": { "major": 3, "minor": 25 },
    "include": ["CMakePresets.json"],
    "configurePresets": [
        {
            "name": "local",
            "inherits": "release",
            "cacheVariables": {
                "CMAKE_PREFIX_PATH": "C:/Qt/6.12.0/msvc2022_64"
            }
        }
    ],
    "buildPresets": [{ "name": "local", "configurePreset": "local" }],
    "testPresets":  [
        { "name": "local",           "configurePreset": "local", "inherits": "release"           },
        { "name": "local-benchmark", "configurePreset": "local", "inherits": "release-benchmark" }
    ],
    "workflowPresets": [
        {
            "name": "local",
            "steps": [
                { "type": "configure", "name": "local" },
                { "type": "build",     "name": "local" },
                { "type": "test",      "name": "local" }
            ]
        }
    ]
}
```

Inheriting from `release` / `release-benchmark` picks up the shared `output.outputOnFailure`, `QT_QPA_PLATFORM=offscreen`, and the `benchmark` label filter (plus the verbose output that only `release-benchmark` enables) — `cmake --workflow --preset local` runs the unit + Qt smoke tests against your local Qt, and `ctest --preset local-benchmark` is the matching opt-in benchmark run.

### Enabling system packages

To use system copies of dependencies instead of `FetchContent`, pass the relevant option at configure time — for example:

```sh
cmake --preset release -DUSE_SYSTEM_FMT=ON -DUSE_SYSTEM_SIMDJSON=ON
```

The full list of `USE_SYSTEM_*` options is in [`cmake/FetchDependencies.cmake`](cmake/FetchDependencies.cmake).

### Sanitizers and coverage

The `clang-asan-ubsan`, `clang-tsan`, and `clang-coverage` presets pin Clang 23 (`clang-23` / `clang++-23`), build `RelWithDebInfo` with IPO/LTO disabled (LTO breaks sanitizer stack traces and skews coverage line mapping), and feed the matching CI matrix legs in [`build.yml`](.github/workflows/build.yml). All three are required to pass on every PR.

Local repro is one command per preset — same shape as `release`:

```sh
cmake --workflow --preset clang-asan-ubsan   # configure + build + test under ASan + UBSan
cmake --workflow --preset clang-tsan         # ditto under TSan (excludes `apptest_streaming` / `apptest_files` / `apptest_columns` / `apptest_filters` / `apptest_sessions` / `apptest_recents` / `apptest_recents_locks` / `apptest_main_window` / apptest_overview_rail / apptest_histogram / apptest_highlight_rules / apptest_session_tabs by name regex)
cmake --workflow --preset clang-coverage     # coverage-instrumented build + test
```

The runtime knobs CI uses come from the test presets' `environment` blocks, so a `ctest --preset clang-<mode>` invocation matches the CI behaviour exactly. The most relevant ones:

- **ASan / UBSan / LSan:**
  - `ASAN_OPTIONS=detect_leaks=1:halt_on_error=1:abort_on_error=1:strict_string_checks=1:detect_stack_use_after_return=1` — the first hit aborts so CTest reports the failure.
  - `UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1:abort_on_error=1`.
  - `LSAN_OPTIONS=suppressions=${sourceDir}/.ci/lsan.supp:print_suppressions=0` — Qt / fontconfig / oneTBB process-global one-shot allocations are suppressed via [`.ci/lsan.supp`](.ci/lsan.supp). Add an entry there only when the leak is in a system library you don't control; each entry should carry a one-line comment explaining where it came from.
- **TSan:** `TSAN_OPTIONS=halt_on_error=1:second_deadlock_stack=1:history_size=7:suppressions=${sourceDir}/.ci/tsan.supp`. The matching `clang-tsan` test preset excludes `apptest_streaming`, `apptest_files`, `apptest_columns`, `apptest_filters`, `apptest_sessions`, `apptest_recents`, `apptest_recents_locks`, `apptest_main_window`, `apptest_overview_rail`, `apptest_histogram`, `apptest_highlight_rules`, and `apptest_session_tabs` (the Qt-widget smoke tests) because Qt's raster thread pool and private mutexes generate false positives that drown the signal — e.g. concurrent `QArrayData` allocations on the pooled paint workers spawned by `QWidget::show()`, or the `QMetaObject::invokeMethod` queued-slot allocation that TSan flags between a parser worker posting a `QtStreamingLogSink::OnFinished` callable and the main-thread `QObject::event` dispatch. `apptest_queue` (pure C++ `BoundedBatchQueue` tests) and the `loglib` unit tests cover the threading worth checking — TBB pipeline, `StreamLineSource`, `TailingBytesProducer`, and the `LogModel::Reset()` teardown sequence (`BytesProducer::Stop()` → sink `RequestStop()` → worker join). [`.ci/tsan.supp`](.ci/tsan.supp) starts empty; add entries with a rationale comment as upstream-library false positives surface.
- **Coverage:** `LLVM_PROFILE_FILE=${sourceDir}/build/clang-coverage/profiles/%p-%m.profraw` — one `.profraw` per (PID, binary) so the eventual `llvm-profdata-23 merge` is unambiguous. After running the tests:

```sh
llvm-profdata-23 merge -sparse build/clang-coverage/profiles/*.profraw \
    -o build/clang-coverage/merged.profdata
llvm-cov-23 report \
    -instr-profile=build/clang-coverage/merged.profdata \
    -ignore-filename-regex='(_deps|build|test)/' \
    build/clang-coverage/bin/RelWithDebInfo/tests \
    -object build/clang-coverage/bin/RelWithDebInfo/apptest_streaming \
    -object build/clang-coverage/bin/RelWithDebInfo/apptest_files \
    -object build/clang-coverage/bin/RelWithDebInfo/apptest_columns \
    -object build/clang-coverage/bin/RelWithDebInfo/apptest_filters \
    -object build/clang-coverage/bin/RelWithDebInfo/apptest_sessions \
    -object build/clang-coverage/bin/RelWithDebInfo/apptest_recents \
    -object build/clang-coverage/bin/RelWithDebInfo/apptest_recents_locks \
    -object build/clang-coverage/bin/RelWithDebInfo/apptest_main_window \
    -object build/clang-coverage/bin/RelWithDebInfo/apptest_queue
```

The CI coverage leg also runs [`cpp-linter-action`](https://github.com/cpp-linter/cpp-linter-action) against this build's `compile_commands.json` *after* the build step (Qt's AUTOMOC/AUTOUIC/AUTORCC outputs must exist for clang-tidy to parse the touched translation units) but *before* the test run + Codecov upload, so a tidy hit short-circuits the long tail of the leg. The action posts inline review comments and a rolling thread comment on the PR — no YAML artifact to download and replay locally. To reproduce the same diff-only tidy check at the command line before pushing:

```sh
# Configure + build so Qt's AUTOMOC/AUTOUIC/AUTORCC outputs exist; without
# them clang-tidy fails the affected TUs with "*.moc / ui_*.h: file not found".
cmake --preset clang-coverage
cmake --build --preset clang-coverage
git diff -U0 origin/main...HEAD -- '*.cpp' '*.hpp' '*.h' '*.cc' \
    | clang-tidy-diff-23.py -p1 -path build/clang-coverage \
        -clang-tidy-binary clang-tidy-23 -j"$(nproc)" -fix=false -quiet
```

Coverage uploads land on [Codecov](https://codecov.io); the CI leg fails the PR if the upload fails, so the `CODECOV_TOKEN` repo secret must be set (Settings → Secrets and variables → Actions). The Codecov badge in the README links to the latest result.

### IDE integration

Qt Creator, CLion, Visual Studio, and VS Code (with the CMake Tools extension) all detect `CMakePresets.json` / `CMakeUserPresets.json` automatically — just open the repository folder and pick a preset (`debug`, `release`, or `relwithdebinfo`). On Windows, those presets select MSVC as described under [Windows](#windows). After pulling preset changes, use **Build → Reload CMake Presets** in Qt Creator so it recreates the temporary kits.

Do not use Qt Creator's auto-created **Desktop Qt …** kit for this repo: it injects `QT_ENABLE_QML_DEBUG`, which puts a generator expression into directory `COMPILE_DEFINITIONS` and breaks PCRE2's Ninja `try_compile`. If a preset kit still enables QML debugging, set `QT_ENABLE_QML_DEBUG=OFF` in that kit's CMake Initial Configuration (this app is Widgets, not QML). Point `CMAKE_PREFIX_PATH` at your Qt MSVC tree (for example `C:/Qt/6.11.0/msvc2022_64`) via Initial Configuration or `CMakeUserPresets.json` if the kit leaves it empty.

## Running tests

The test suite is registered with [CTest](https://cmake.org/cmake/help/latest/manual/ctest.1.html) and built by the workflow preset alongside the binaries. The `release` test preset enables `--output-on-failure`, pins `QT_QPA_PLATFORM=offscreen` so the Qt smoke tests stay headless, and **filters out the `benchmark` CTest label**. `cmake --workflow --preset release` therefore configures, builds, and runs the unit + Qt smoke tests but skips the long-running parser benchmarks; opt into those via the matching `release-benchmark` preset (see [Benchmarking](#benchmarking)).

```sh
cmake --workflow --preset release        # configure + build + unit tests (no benchmarks)
```

Re-run just the tests against an existing build:

```sh
ctest --preset release                   # unit + Qt smoke (excludes benchmark label)
ctest --preset release-benchmark         # benchmarks only, verbose (see Benchmarking)
ctest --preset release -R LogTable       # filter by registered test name (the Catch case name)
ctest --preset release -L log_table      # filter by Catch tag: every tag is a CTest label
ctest --preset release -L network        # socket cases; -L fs-events selects the file-event cases
```

The library tests live in `test/lib/unit/<module>/test_<unit>.cpp`, one folder for each module of `lib/src` (plus `test_tools/` for the tests of the test tools), and the fuzz replay is `test/fuzz/test_fuzz_replay.cpp`. The first tag of every case is the file name without `test_`, so `-L log_table` selects the cases of `test_log_table.cpp`. Further tags are cross-cutting (`network`, `fs-events`, `threads`, `regression`, `tls`). Tags are lowercase words joined by underscores, except `fs-events`, and a case name has no brackets, because text in brackets inside a name is not a tag. `scripts/check-test-tags.py` enforces this in pre-commit.

The `release` test preset stays quiet on success (only `--output-on-failure` is set) so the workflow output stays scannable. The benchmark presets enable `output.verbosity = verbose` so the benchmark throughput / latency tables always show up in the log; pass `-V` explicitly if you want the same firehose output for a unit-test run.

The two presets are intentionally split because `ctest --preset release -L benchmark` would **not** flip the `release` preset's `filter.exclude.label = benchmark` off — `-L` only overrides the *include* label per [`cmake-presets(7)`](https://cmake.org/cmake/help/latest/manual/cmake-presets.7.html#test-preset), so benchmarks would still be skipped. Use the `release-benchmark` (or `relwithdebinfo-benchmark`) preset instead.

### Targets

| Target              | Coverage                                                                                                                                                                                                                                                                                                                                                                                                                                                                       |
| ------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------ |
| `tests`             | Catch2 unit tests for `loglib` (parsers, the streaming pipeline, `LogTable`, `ColumnLayout`, `LogConfiguration`, `KeyIndex`, timestamp parsing). It also replays the fuzz corpora and regression inputs (label `fuzz_replay`).                                                                                                                                                                                                                                                 |
| `loglib_benchmarks` | Google Benchmark parser, lookup, filter and stream benchmarks for `loglib`, built apart from `tests` so editing a benchmark does not relink the unit tests. One CTest test under the `benchmark` label. Both executables link the `loglib_test_support` helper library. See [Benchmarking](#benchmarking).                                                                                                                                                                     |
| `apptest_*`         | Qt Test smoke tests that drive a real `MainWindow` in offscreen mode against the JSONL fixtures embedded in `test/app/fixtures/`. One executable per area: `apptest_streaming`, `apptest_files`, `apptest_columns`, `apptest_filters`, `apptest_sessions`, `apptest_recents`, `apptest_recents_locks` and `apptest_main_window`, each a CTest entry of the same name. The shared helpers are in the `apptest_support` static library (`test/app/include/apptest_support.hpp`). |
| `log_generator`     | Standalone multi-format log generator for fixtures and manual UI smoke testing; not run by CTest. Its option parsing, outputs, and rotation live in the `log_generator_core` library, covered by the `[log_generator_tool]` cases in `tests`. See [Generating logs](#generating-logs).                                                                                                                                                                                         |

Session-bundle library coverage lives in `test/lib/unit/output/test_session_bundle.cpp`; bundle open/export smoke coverage lives in `test/app/src/apptest_sessions_test.cpp`.

#### Generating logs

`log_generator --help` groups its options by concern:

- **Output:** `-f/--format` picks the line format (`--list-formats` lists them). `-o/--output` takes a file path, `-` for stdout, or `tcp://`, `tcp+tls://`, or `udp://HOST:PORT`. Without `-o`, the file is `generated.<ext>`, or `generated_<format>.log` for regex-template formats.
- **Limits:** `-n/--lines`, `-s/--size`, and `-d/--duration` stop the run at the first one reached. Without any of them, the run stops after 10MiB; `--forever` runs until interrupted. Counts take K/M/G (powers of 1000), sizes take K/KB/KiB, M, G (powers of 1024), and durations need a unit (`ms`, `s`, `m`, `h`, `d`).
- **Timing:** a live run stamps lines with the wall clock and writes as fast as it can. `--rate N` paces it at an average of N lines/s with exponentially distributed gaps. `--start-time` switches to a virtual clock that never sleeps, so hours of traffic are written in well under a second (default rate 20 lines/s). With either, `--profile daily` (default) adds a day/night cycle and `--bursts` adds short incident spikes with mostly warning and error records.
- **Rotation** (file output only): `--roll-size` and `--roll-lines` rotate in flight using `--roll-strategy rename|copytruncate|truncate`, keeping `--roll-keep` backups.
- **TLS** (`tcp+tls://` only): `--tls-ca`, `--tls-cert` with `--tls-key`, `--tls-sni`, and `--tls-skip-verify`.

`--seed` makes a run reproducible. Every record has a 0-based `line_number` that keeps counting across rotations, so a reader can spot dropped lines.

```sh
# 3 hours of JSON logs averaging 5 lines/s, with a daily cycle and bursts.
log_generator --start-time 2026-01-01T08:00:00 -d 3h --rate 5 --bursts --seed 1 -o three_hours.jsonl
```

#### Streaming smoke recipes

These recipes assume both binaries were built from the same tree. Network examples use `File → Open Network Stream…` (`Ctrl+Shift+L`).

```sh
# Standard input: generate JSON Lines and pipe them into the viewer.
log_generator -n 1000 --rate 200 -o - | StructuredLogViewer -

# Plain TCP: launch the app, open a network stream on TCP port 5141,
# then push 1000 lines through it from a second terminal.
log_generator -n 1000 --rate 200 -o tcp://127.0.0.1:5141

# Plain UDP: same shape but datagram-per-line.
log_generator -n 1000 --rate 200 -o udp://127.0.0.1:5142

# TLS: mint a self-signed dev cert, point the GUI at it, then push
# from log_generator with --tls-skip-verify (matching CN= would be
# 'localhost' for production).
openssl req -x509 -newkey rsa:2048 -keyout key.pem -out cert.pem \
    -days 1 -nodes -subj "/CN=localhost"
# In the GUI: Open Network Stream... -> TCP, port 5143, Enable TLS,
# pick cert.pem / key.pem, leave CA blank, OK.
log_generator -n 100 --rate 20 -o tcp+tls://127.0.0.1:5143 --tls-skip-verify
```

The `--roll-*` and `--append` options are rejected for network and stdout output, and `--tls-*` options are rejected for anything but `tcp+tls://`. The lib-level Catch2 tests (`test/lib/unit/input/test_tcp_server_producer.cpp`, `test_tcp_server_producer_tls.cpp`, `test_udp_server_producer.cpp`) already cover the producer side; the recipes above are for human eyes-on-screen verification of the GUI status-bar / row-flow paths.

### Common pitfalls

- The Qt smoke tests resolve `tzdata/` relative to the test binary's directory (the same layout the production install uses). The CMake build copies `tzdata/` next to each GUI test executable automatically; if you move the binary, copy `tzdata/` along with it or the loader will pop a `QMessageBox::critical` on startup.
- `tests` registers each Catch2 case individually with CTest via `catch_discover_tests`, which runs `tests --list-test-names-only` at build time. If that invocation fails (e.g. because the TBB DLL is not yet next to `tests.exe` on Windows), CTest reports `No tests were found!!!` rather than a build error — fix the underlying build issue and reconfigure rather than ignoring the warning.

## Benchmarking

This section is the canonical home for the regression gate. The library benchmarks are Google Benchmark benchmarks in [`test/lib/bench/`](test/lib/bench) (`benchmark_*.cpp`), built into their own `loglib_benchmarks` executable, apart from the unit tests in `tests`. Both link the `loglib_test_support` helper library. Quote the bullets in the [Acceptance bar](#acceptance-bar) below in commit messages and PR descriptions.

The executable is two CTest tests. `loglib_benchmarks` runs the full benchmarks under the `benchmark` label, and `loglib_benchmarks_smoke` runs a small set of them at a smaller size under the `benchmark-smoke` label (see [Smoke tier](#smoke-tier)). The GUI benchmarks (`apptest_bench`, `apptest_session_tabs_bench`) stay QtTest binaries with the same label; they print their figures as `QDEBUG` lines in the CTest log.

**Debug builds skip benchmarks automatically.** Use the `release` preset for the canonical regression-gate number, or `relwithdebinfo` if you want to attach a profiler — both have IPO/LTO on and `NDEBUG` defined. In a Debug build `loglib_benchmarks` prints a message and exits with code 4, which CTest reports as skipped.

### How a benchmark is written

The helpers in [`test/lib/bench/benchmark_common.hpp`](test/lib/bench/benchmark_common.hpp) encode the rules, so each benchmark only says which kind it is.

- **One benchmark per figure.** Name it with the text of the figure; the comparison script matches figures by name.
- **Inputs are built once per process**, outside the timed part, on first use, so a filtered run builds only what it runs. A repetition never regenerates a fixture.
- **Large operations** (about 50 ms or more per run, such as a parse of 1'000'000 lines) use `RegisterLarge(name, tier, setup, body, options)`: the tier gives five repetitions of a few timed iterations, real time in milliseconds, and an untimed warm-up run first. An operation of about a second or more runs one iteration per repetition, one of a few hundred milliseconds three, and a faster one five (`FAST_LARGE_ITERATIONS`), so a repetition averages out the noise of a shared machine. `RegisterStreaming` is the large benchmark for the end-to-end parse into a `LogTable` flow.
- **Small operations** (under about 50 ms, such as `LogLine::Value` or a histogram bucket lookup) use `RegisterSmall(name, tier, fn)`: Google Benchmark scales the iterations so a repetition lasts at least 0.3 s, and runs five repetitions.
- **Every `Register*` takes the name, the tier and an options struct**, in that order (`LargeOptions`, `StreamingOptions`, `LoadFileOptions`). The tier gives the repetitions, so no caller passes a count, and it adds " (smoke)" to the name, so a caller passes the base name. A benchmark in the smoke tier loops over `BOTH_TIERS`; one that runs only in the full tier passes `FULL_TIER`.
- **Memory counters.** `RegisterStreaming` reports `row_memory_MiB`, `row_memory_B_per_row` and `row_memory_to_file_ratio` from `loglib_test::RowMemory`, so they count the same parts as `total_bytes` of the memory benchmark: the row objects, the field arenas, the line offsets, the arena, the key index and the enumeration dictionaries.
- Only the aggregates are reported: mean, median, standard deviation and coefficient of variation. The median is the figure that is compared.
- Throughput is `SetBytesProcessed` (MB/s) and `SetItemsProcessed` (rows/s). Other figures, such as memory, latency percentiles and counts, are user counters.
- Each benchmark checks its result outside the timed part, as the unit tests do. On a mismatch it calls `bench::Fail`, and the executable exits non-zero, so CTest fails. There is no speed assertion.

**Time budget.** One full `ctest --preset release-benchmark` run takes about 3 minutes and must stay under 5. Each benchmark takes at most 10 s, setup included. Reduce the size or the repetitions of a benchmark to stay inside, rather than lengthening a run: precision comes from repetitions and medians.

### Fixture inventory

<!-- markdownlint-disable MD055 MD060 -->

| Benchmark name starts with                                                   | Coverage                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                        |
| ---------------------------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `Stream 1'000'000 JSON log entries to LogTable`                              | Streaming-to-`LogTable` flow, 1'000'000 JSON lines (~170 MB). End-to-end GUI benchmark. Fed from a pinned-seed (`LARGE_FIXTURE_SEED`) record stream so numbers are stable across runs and comparable across formats.                                                                                                                                                                                                                                                                                                            |
| `Stream 1'000'000 logfmt log entries to LogTable`                            | The same records as logfmt, so lines/s is directly comparable (MB/s is not).                                                                                                                                                                                                                                                                                                                                                                                                                                                    |
| `Stream 1'000'000 CSV log entries to LogTable`                               | The same records as CSV, with the schema derived from a one-record probe.                                                                                                                                                                                                                                                                                                                                                                                                                                                       |
| `Stream 1'000'000 <format> entries to LogTable`                              | Five single-line regex fixtures: Syslog RFC3164, Apache/nginx Combined and Common, Apache error, and Java / Logback. They use the shipped patterns, pinned records and deterministic timestamps.                                                                                                                                                                                                                                                                                                                                |
| `Stream 1'000'000 Java multi-line (indented) records`                        | 1'000'000 Java records in `Indented` mode; every tenth header has three continuation frames. Uses the shipped Java template.                                                                                                                                                                                                                                                                                                                                                                                                    |
| `Stream 1'000'000 Python traceback (UntilNextHeader)`                        | 1'000'000 records through a test-only Python-traceback template. Every tenth header has mixed indented and unindented continuation lines.                                                                                                                                                                                                                                                                                                                                                                                       |
| `Python-traceback header anchor (parse-loop only)`                           | The same `UntilNextHeader` fixture with the full-pattern probe (baseline) and with a dedicated header anchor (anchored). Only the parse loop is timed, so the gap is the speedup of the anchor.                                                                                                                                                                                                                                                                                                                                 |
| `Stream 200'000 wide <format> log entries`                                   | Streaming-to-`LogTable`, 200'000 wide rows (~30 fields/line) as JSON, logfmt and CSV. Stresses per-line field iteration. Pinned seed (`WIDE_FIXTURE_SEED`).                                                                                                                                                                                                                                                                                                                                                                     |
| `LogLine::Value(...)`                                                        | The string lookup (slow path), the `KeyId` lookup (fast path) and the enum-encoded lookup (`DictRef`), one pass over every key of 10'000 lines.                                                                                                                                                                                                                                                                                                                                                                                 |
| `Allocation footprint and string_view fast-path ...`                         | `string_view` fast-path fraction over a 1'000-line parse, reported as counters. The benchmark fails only when no value takes the fast path; the 99 % bar is the PR-description convention.                                                                                                                                                                                                                                                                                                                                      |
| `Enum auto-detection over 20000 lines`                                       | End-to-end enum auto-detection with a `level`-style key. Fails unless the `level` column promotes to an enum-like type and every slot is a `DictRef`; reports dictionary heap cost as counters.                                                                                                                                                                                                                                                                                                                                 |
| `Cancellation latency over 20 runs (us)`                                     | The gap between a stop request and the parse reporting cancelled, on a 1'000'000-line parse. The iteration time is the measured gap; a repetition is 20 cancelled parses.                                                                                                                                                                                                                                                                                                                                                       |
| `Stream Mode write-to-row latency`                                           | Write-to-row latency over a `TailingBytesProducer` + `ParseStream` (JSON) chain: 100 lines at 10 ms. The iteration time is the median latency; the 95th percentile and the maximum are counters.                                                                                                                                                                                                                                                                                                                                |
| `Decompress + parse (...)`, `Baseline`, `LoadFile`                           | `DecompressedFile` + `ParseFile` on a 250'000-line (~43 MiB) JSONL fixture per codec (gzip, bzip2, xz single-block, xz multi-block, zstd), the uncompressed parse baseline, and `LoadFile` on the plain file. MB/s is over the file that is read.                                                                                                                                                                                                                                                                               |
| `WriteSessionBundle`, `Decompress and parse session bundle`, `Round-trip`    | Encode, decode and round-trip a 250'000-row JSON bundle at zstd level 3. Throughput is over the uncompressed size; bundle size is a counter.                                                                                                                                                                                                                                                                                                                                                                                    |
| `EnumRowPredicate`, `TextRowPredicate`                                       | Predicate scans over 1'000'000 enum or string rows (`region` keeps the column Enumeration; a level-named key would auto-flip it to `Level`).                                                                                                                                                                                                                                                                                                                                                                                    |
| `CompareRows ...`, `SortPermutationByColumn ...`                             | Sorts over 1'000'000 `Type::Enumeration` rows with the rank that `RowOrdering` builds and over `Type::Level` rows with the pre-materialised `LevelRankCache`.                                                                                                                                                                                                                                                                                                                                                                   |
| `FilterAcceptedRows ...`                                                     | The parallel evaluator on a single enum leaf, a flat AND of four leaves and an AND(OR, NOT) tree that takes the bitset path.                                                                                                                                                                                                                                                                                                                                                                                                    |
| `TimeHistogram ...`                                                          | Rebuilding the histogram over 1'000'000 rows at one-second and one-minute buckets, the live-tail append and `AutoBucketSize`.                                                                                                                                                                                                                                                                                                                                                                                                   |
| `JSON Lines export`, `CSV export`, `WriteSessionBundle ... (no compression)` | Export of 250'000 rows with every field to a sink that only counts, and the session bundle write at the lowest zstd level. Throughput is bytes of output per second. The bundle write includes writing the file.                                                                                                                                                                                                                                                                                                                |
| `LogTable cell formatting, ...`                                              | `FormattedValueAt` over every row of a Time column (default format, 100'000 rows), an integer, a double and an enumeration column (1'000'000 rows). Reported as rows per second.                                                                                                                                                                                                                                                                                                                                                |
| `SortPermutationByColumn Time column ...`, `... string column ...`           | Ascending and descending sorts of a shuffled Time column (1'000'000 rows) and of a free-text column (250'000 rows).                                                                                                                                                                                                                                                                                                                                                                                                             |
| `Regex filter, ...`                                                          | A filter whose only leaf is a regular expression on the message, case-sensitive and case-insensitive, accepting about 10 % of 1'000'000 rows.                                                                                                                                                                                                                                                                                                                                                                                   |
| `Stream 1'000'000 rows into a LogTable that keeps the newest 100'000`        | Rows from a `StreamLineSource` appended in batches of 1000, with `EvictPrefixRows` after each batch. The batches are built outside the timed part.                                                                                                                                                                                                                                                                                                                                                                              |
| `Time conversion: ...`                                                       | A file whose time key is found by its name, loaded with no configuration. The same 1'000'000 JSON rows go through the table sink, a sink that only forwards to it (the desktop application), and a table that has its time columns before the parse, each at the default, one and eight threads. Single variants cover logfmt, naive time text, integer values under a time key and two time keys. The three paths convert on the worker threads, so they should cost the same. Every result is checked outside the timed part. |
| `LogLine::Value(KeyId) - stream rows`                                        | The `KeyId` lookup on rows whose strings live in a `StreamLineSource`, next to the file-row figure.                                                                                                                                                                                                                                                                                                                                                                                                                             |
| `TCP throughput`, `UDP throughput`                                           | A local client sends 250'000 logfmt lines to `TcpServerProducer` or `UdpServerProducer`, and a streaming parse feeds a `LogTable`. Bytes per second from the first byte sent to the last row. The client runs in the same process during the timed part, so the figure includes sending.                                                                                                                                                                                                                                        |
| `Standard input throughput`                                                  | A thread writes 250'000 logfmt lines into a pipe that `StdinBytesProducer` reads, and a streaming parse feeds a `LogTable`. Bytes per second from the first write to the last row.                                                                                                                                                                                                                                                                                                                                              |
| `Memory per row of ...`                                                      | Loads generated JSON rows and reports, as counters, the bytes of the row objects, the cells the rows own, the line offsets, the arena, the key index, the enumeration dictionaries, the total and the total per row. The counters are deterministic.                                                                                                                                                                                                                                                                            |
| `apptest_session_tabs_bench`                                                 | Two 100,000-row JSONL tabs with 1,000 anchors each and visible shared docks. 10 warm-up + 50 measured activations. Hard-fails when p95 > 100 ms. Prints hardware class, row counts, dock visibility, and p50/p95.                                                                                                                                                                                                                                                                                                               |

<!-- markdownlint-enable MD055 MD060 -->

### Running

The `release` test preset filters the `benchmark` label out, so benchmarks only run when you opt in with the dedicated `release-benchmark` test preset (or `relwithdebinfo-benchmark`):

```sh
ctest --preset release-benchmark            # all benchmarks, verbose
ctest --preset relwithdebinfo-benchmark     # release optimisations + debug info
```

To run only some library benchmarks, set the environment variable `BENCHMARK_FILTER` (a regular expression on the benchmark name) before `ctest`; Google Benchmark reads its flags from environment variables named `BENCHMARK_<FLAG>`:

```sh
BENCHMARK_FILTER="JSON" ctest --preset release-benchmark -R loglib_benchmarks
```

In PowerShell, set `$env:BENCHMARK_FILTER = "JSON"` first. The filter replaces the one that leaves out the [smoke tier](#smoke-tier), so smoke benchmarks whose names match run too; their names end in "(smoke)", so they never mix with the full figures. `loglib_benchmarks --benchmark_list_tests` prints every name.

The figures are also written as JSON to `benchmark-results/loglib_benchmarks.json` in the build tree (for example `build/release/benchmark-results/`). Each run overwrites the file, so copy it next to the log if you want to keep it.

### Smoke tier

The smoke tier is a quick run for checking that the benchmarks work and for rough figures. Do not use it for speed decisions. It registers twelve benchmarks a second time, with the same code at about 50'000 rows and three repetitions: the JSON, logfmt and CSV parse, a stream into a `LogTable` with retention, a regex filter, a sort, the JSON Lines export, the four memory benchmarks and the time conversion through the table sink. Their names end in "(smoke)", so they never mix with the full figures in a comparison. The full `loglib_benchmarks` test leaves them out.

```sh
ctest --preset release-benchmark-smoke
```

It takes a few seconds and writes `benchmark-results/loglib_benchmarks_smoke.json` next to the full file. CI runs it after the unit tests on every pull request and does not compare its figures.

### Memory per row

The `Memory per row of ...` benchmark reports where the bytes of a loaded table sit: the `LogLine` objects, the cells the rows own, the line offsets, the arena, the key index, the enumeration dictionaries, the total and the total per row. Each part comes from the type that owns it, so the figures are deterministic. `scripts/bench_compare.py` compares every counter whose name contains `bytes`, and a smaller figure is better.

The unit test `A loaded table stays within the memory limit per row` loads 100'000 rows from the same generator and checks that the total per row stays under `MAX_BYTES_PER_ROW` in [`test/lib/unit/table/test_row_memory.cpp`](test/lib/unit/table/test_row_memory.cpp). It runs in every CI job. The limit is the value measured at the time plus 2 %. A change in the layout of a row must change it on purpose.

### Comparing two builds

Save the verbose log and the JSON file of each run, then compare with `scripts/bench_compare.py`:

```sh
ctest --preset release-benchmark -V > before1.log
cp build/release/benchmark-results/loglib_benchmarks.json before1.json
python -I scripts/bench_compare.py --before before1.json before1.log before2.json before2.log --after after1.json after1.log after2.json after2.log
```

It reads the library figures from the JSON files (the median real time and, where reported, the median bytes and items per second, and every counter named with `bytes`) and the GUI figures from the `QDEBUG` lines of the logs. With several files per side it compares medians. Positive means better. Figures more than 3 % worse are marked `!!` and the exit code is 1. To settle a flagged figure in code a change does not touch, copy `loglib_benchmarks` from each build to its own name, run them alternately with `--benchmark_filter=<regex> --benchmark_out=<file>.json --benchmark_out_format=json`, and compare the two sets.

CI uploads the JSON file and the verbose log of each platform as workflow artifacts on pushes to `main`, so a later change can be compared against them. CI does not gate on the figures, because shared runners are too noisy.

### Noise before a search

The 3 % bar is tighter than the noise of some figures on a developer machine. A figure flagged in code the change does not touch is usually one of the effects below, not a cost in the library. Rule them out before bisecting, because a bisection with full builds takes hours and can chase noise from commit to commit.

- **Code placement.** Adding, removing or reordering code anywhere in the library moves where the hot functions land in the executable. That alone has shifted a single-threaded lookup such as `LogLine::Value(KeyId) - fast path` by about 5 %. A build with LTO places code differently from one without, so a slowdown found without LTO can vanish, or show up at a different commit, with LTO. Settle a flagged figure with builds that use the same optimization settings, and prefer the LTO build that ships.
- **Hybrid processors.** On a CPU with performance and efficiency cores, a parallel benchmark such as `Regex filter, ...`, `FilterAcceptedRows ...` or `TextRowPredicate` runs faster or slower depending on where its threads land. One binary has shown a 30 % spread between runs of the regex filter, in a fast and a slow group. For an A/B run, pin the runs to the performance cores: the benchmark inherits the processor affinity of the shell that starts it. In PowerShell, `[System.Diagnostics.Process]::GetCurrentProcess().ProcessorAffinity = [IntPtr]0xFFF` keeps it on logical processors 0 to 11; check which ones are performance cores on your machine first.
- **Machine state.** Absolute figures drift between sessions with temperature, the power plan and background work, so a figure measured earlier in the day is not a baseline. Compare only binaries run in the same session, alternating which runs first, and take the median of at least eight rounds.
- **A control build.** To tell placement from a real cost, also build a commit that changes only code the figure never runs, for example a commit in the network producers for a filter figure, and alternate it with the other two builds. When the control moves the figure as much as the change does, the difference is placement.

Treat a figure as a real slowdown only when the change touches its path, the slowdown persists in alternating runs of LTO builds, and a control build does not move the figure as much. Otherwise quote the alternating figures in the PR as noise and stop there.

### Acceptance bar

> **Note:** the bar below is a **manual review convention**, not an automated CI gate. The author runs the benchmarks on an idle machine before and after the change and quotes the `scripts/bench_compare.py` output in the PR description.

Capture **before** (clean-tree baseline) and **after** (your branch tip) numbers, at least two runs before and three after, and quote them in the commit message or PR description:

- Streaming and wide fixtures, `LogLine::Value`, filter, sort, histogram and decompression figures — median within ±3 % of the prior commit, or a documented architectural justification. Use MB/s generally and lines/s when comparing regex formats whose bytes per record differ.
- `Allocation footprint ...` — `string_view` fast-path fraction ≥ 99 %.
- `Cancellation latency ...` — median within ±3 % of the prior commit's number. Cancellation latency and the wide logfmt figure are known to be noisy.
- `Stream Mode write-to-row latency` — report the median and the 95th percentile. Stream-Mode PRs must also re-run the large and wide fixtures, the allocation and the cancellation figures, since the static-path machinery and the Stream-Mode seam share the same parser and `LogTable` plumbing.
- `apptest_session_tabs_bench` — tab-switch p95 ≤ 100 ms on two 100,000-row tabs with 1,000 anchors each and visible shared docks (10 warm-up switches, 50 measured). Also stay within 20 % of the controlled-CI baseline once that number is recorded in the PR. The test prints hardware class on every run; do not disable it if a machine misses 100 ms.
- Session bundle figures — compare write, read and round-trip before and after changes to bundle serialization, reading, or UI export/open paths.
- Predicate, sort and filter figures — PRs touching `loglib::RowPredicate`, `RowOrdering`, `EnumSortRank`, `LogFilterModel::lessThan`, `LevelAt`, `LevelRankCache` invalidation or `SortPermutationByColumn` quote the matching figures.

## Fuzzing

The code that reads untrusted input has fuzz targets in `test/fuzz/`: the filter query parser, the JSON, logfmt, CSV and regex parsers, the regex template reader, the configuration reader, the timestamp parsers and the decompressors. Each target is one file with a function in `loglib::fuzz` and no call into libFuzzer, so the same file runs under libFuzzer (through `fuzz_entry.cpp`, which supplies `LLVMFuzzerTestOneInput`), under another engine such as AFL++ with the same entry file, and in the replay inside the `tests` binary. The rule for every target is that any input must not crash, hang, read out of bounds or leak. A `loglib::Error` from the documented failure paths counts as a result. Any other exception is a finding.

Every target has two builds:

- The `tests` binary replays every target's corpus and regression inputs as Catch cases tagged `fuzz_replay`, on every platform. Each case runs each file in `test/fuzz/corpus/<target>/` and `test/fuzz/regressions/<target>/` once and prints the name of each file first, so a failure names its input. The sanitizer presets run it too.
- `fuzz_<target>` is the libFuzzer executable. It needs Clang and Linux.

Run the replay tests with:

```sh
cmake --build --preset local
ctest --preset local -L fuzz_replay
```

Build and run a libFuzzer target (Linux, Clang 23):

```sh
cmake --preset clang-fuzz
cmake --build --preset clang-fuzz
mkdir -p build/fuzz-work/query
build/clang-fuzz/bin/RelWithDebInfo/fuzz_query -max_total_time=60 -dict=test/fuzz/dictionaries/query.dict build/fuzz-work/query test/fuzz/corpus/query
```

New inputs go to the first directory, so the saved corpus stays unchanged. `scripts/ci/run-fuzz.sh [seconds]` runs every target the way CI does. CI runs each target for 60 seconds on every PR and uploads the crashing input if one fails. Start the `Build` workflow by hand with `fuzz_seconds` set higher for a longer run.

To add a seed, put a small file (under 64 KiB) in `test/fuzz/corpus/<target>/`. Keep the corpus small, because the replay of one target must take well under a second. To add a regression input, minimize the crashing file with `-minimize_crash=1`, and save it as `test/fuzz/regressions/<target>/<bug-name>`. Name it after the bug, and fix the bug in the same change. A bug that needs a larger change instead gets a Catch2 test marked `[!shouldfail]` that feeds the input, because a failing file in `regressions/` would fail the replay on every platform.

To add a target, add `fuzz_<name>.cpp` to `test/fuzz/`, list `<name>` in `LOGLIB_FUZZ_TARGETS` in `test/fuzz/CMakeLists.txt` and in `scripts/ci/run-fuzz.sh`, add it to the `targets` of the `clang-fuzz` build preset, and add a seed corpus.

## Code style and pre-commit

All C/C++ sources are formatted with **clang-format** and CMake files with **gersemi**, and YAML files with **yamlfmt** (with **yamllint** checking the 120-column limit). Shell scripts are checked with **shellcheck**, GitHub Actions workflows with **actionlint**, and workflows, actions, and Dependabot settings with the **zizmor** security audit (rule settings in [`.github/zizmor.yml`](.github/zizmor.yml)). These are enforced via pre-commit hooks:

```sh
pip install pre-commit
pre-commit install
```

Manually format the whole tree:

```sh
pre-commit run --all-files
```

The pinned tool versions live in [`.pre-commit-config.yaml`](.pre-commit-config.yaml).

Naming conventions of the `loglib` API:

- **The `Log` prefix is for the core nouns of the log.** These are its table, lines, values, levels, format and configuration (`LogTable`, `LogLine`, `LogValue`, `LogData`, `LogLevel`, `LogFormat`, `LogConfiguration`). Every other type is named for its role, without the prefix.
- **Accessors have no `Get` prefix.** Name them after what they return (`RowCount`, `Layout`, `Keys`). The cell readers of `LogTable` end in `At` and take a row and a column (`ValueAt`, `FormattedValueAt`, `TextAt`, `LevelAt`, `EnumValueIdAt`). `StopSource::GetToken` keeps its name because it mirrors `std::stop_source::get_token`. `GetOrInsert` is not an accessor, because it finds or inserts. `Find`, `Make`, `Parse`, `Load`, `Save` and `Take` stay when they say what the function does.
- **Option structs.** A class that takes options declares a nested `Options` (`TcpServerProducer::Options`, `DecompressedFile::Options`), and a part of it keeps its own name (`TcpServerProducer::TlsOptions`). A free function takes a `<Thing>Options` (`ParserOptions`, `LoadOptions`). A value that describes a whole job for one function, such as `ExportRequest`, is a request and not options.

Public C++ APIs in `loglib` and the app use Doxygen in the style documented in [`AGENTS.md`](AGENTS.md) (Comments and Doxygen). See [`app/include/histogram_model.hpp`](app/include/histogram_model.hpp) for examples. Comments describe current behavior only.

## Repository security (maintainers)

These settings live in GitHub, not in git. They improve [OpenSSF Scorecard](https://securityscorecards.dev/) governance checks when enabled.

### Branch protection on `main`

In **Settings → Branches → Branch protection rules** for `main`, consider enabling:

- Require a pull request before merging
- Require approvals (at least one reviewer other than the author, if you want a non-zero **Code-Review** signal on Scorecard)
- Dismiss stale pull request approvals when new commits are pushed
- Require status checks to pass before merging (include the jobs from [`.github/workflows/build.yml`](.github/workflows/build.yml) and CodeQL)
- Require branches to be up to date before merging
- Require conversation resolution before merging (optional)
- Include administrators
- Require code owner reviews (optional; requires [`.github/CODEOWNERS`](.github/CODEOWNERS) and matching team access)

### OpenSSF Best Practices badge

1. Open [bestpractices.dev — add project](https://www.bestpractices.dev/en/projects/new) and register this repository.
1. Work through the criteria questionnaire until you reach at least the passing tier you care about.
1. Copy the HTML/Markdown badge snippet from the project dashboard into [`README.md`](README.md) next to the other badges (replace the shields.io placeholder badge once the project exists).

## Pull requests

> **Tip.** For feature work, check [`ROADMAP.md`](ROADMAP.md) first. The Tier 1 / Tier 2 entries each name the existing seams (`loglib` types, Qt classes, configuration fields) the work would land on and quote an acceptance bar — opening a tracking issue against an existing roadmap section is the smoothest way to get a feature merged. Net-new ideas open as `roadmap-proposal` issues per the [Process](ROADMAP.md#process) section.

1. Fork the repository and create a topic branch from `main`.
1. Keep commits focused; rebase onto `main` before opening a PR.
1. Ensure `pre-commit run --all-files` passes locally.
1. Make sure CI (Linux, Windows, macOS) is green — tests and packaging both must succeed.
1. Pull request builds skip IPO/LTO and the benchmarks to keep CI fast. Pushes to `main`, `release/**`, and `v*` tags always build with LTO and run the benchmarks. To get benchmark numbers on a PR, add the `lto` label and push again, or start the `Build` workflow manually on your branch with the `lto` input checked.
1. Describe the motivation and user-visible changes in the PR description.

## Release process

Releases are cut from tags matching `v*` (e.g. `v0.7.0`). The [`Build` workflow](.github/workflows/build.yml) detects tag pushes and packages artifacts for all platforms. Once every build and check job has passed, its `release` job attaches them to a single GitHub Release. The packaging and verification steps live in [`scripts/ci/`](scripts/ci), so they can be run against a local `release` build tree.

### Steps

1. Make sure `main` is green and all desired changes are merged.

1. Bump the version in the top-level [`CMakeLists.txt`](CMakeLists.txt):

   ```cmake
   project(
       structured_log_viewer
       VERSION 0.7.0
       LANGUAGES CXX)
   ```

1. Commit the bump and open a PR; merge once CI passes.

1. Tag the merge commit and push the tag:

   ```sh
   git checkout main
   git pull
   git tag -a v0.7.0 -m "Release v0.7.0"
   git push origin v0.7.0
   ```

1. The `Build` workflow will run on the tag and, on success, attach the following assets to the GitHub Release named after the tag:

   | Platform | Artifact                                    | Checksum                                           |
   | -------- | ------------------------------------------- | -------------------------------------------------- |
   | Linux    | `StructuredLogViewer-x86_64.AppImage`       | `StructuredLogViewer-x86_64.AppImage.sha256`       |
   | Linux    | `StructuredLogViewer-x86_64.AppImage.zsync` | `StructuredLogViewer-x86_64.AppImage.zsync.sha256` |
   | Windows  | `StructuredLogViewer.zip`                   | `StructuredLogViewer.zip.sha256`                   |
   | macOS    | `StructuredLogViewer.dmg`                   | `StructuredLogViewer.dmg.sha256`                   |

1. Edit the auto-created GitHub Release to add release notes (highlights, breaking changes, known issues) and publish it.

### Verifying a release

End users can verify a download with:

```sh
# Linux
sha256sum -c StructuredLogViewer-x86_64.AppImage.sha256

# macOS
shasum -a 256 -c StructuredLogViewer.dmg.sha256

# Windows (PowerShell)
$expected = (Get-Content StructuredLogViewer.zip.sha256).Split(" ")[0]
$actual   = (Get-FileHash -Algorithm SHA256 StructuredLogViewer.zip).Hash.ToLower()
if ($expected -eq $actual) { "OK" } else { "MISMATCH" }
```

### AppImage delta updates (zsync)

The Linux AppImage embeds an `UPDATE_INFORMATION` entry pointing at the `latest` GitHub Release, and a sibling `.zsync` file is published alongside every release. Users can update an installed AppImage incrementally with [`appimageupdate`](https://github.com/AppImageCommunity/AppImageUpdate):

```sh
./appimageupdate-x86_64.AppImage StructuredLogViewer-x86_64.AppImage
```

### Hotfix / re-tagging

If you need to re-run packaging for an existing tag (e.g. after fixing a CI issue), delete and re-push the tag:

```sh
git tag -d v0.7.0
git push origin :refs/tags/v0.7.0
git tag -a v0.7.0 -m "Release v0.7.0"
git push origin v0.7.0
```

Avoid doing this once a release has been downloaded by users — checksums and zsync metadata will no longer match their local copies.
