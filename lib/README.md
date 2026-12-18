# loglib

Qt-free structured-log core used by Structured Log Viewer. C++23, static library. Start with the module map and the walkthrough below, then read the file comment at the top of each header.

## Install

From a tree already configured and built with a CMake preset:

```sh
cmake --install build/release --prefix <prefix> --component loglib
```

`--component loglib` stages the static archive, supported headers, bundled `tsl/robin_map.h`, the headers of jspdlog, spdlog and fmt, private link archives, and the CMake package. It does not install the GUI. Headers in `internal/` folders are not installed.

## Consume

```cmake
cmake_minimum_required(VERSION 3.28)
project(example LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 23)
find_package(loglib CONFIG REQUIRED)
add_executable(example main.cpp)
target_link_libraries(example PRIVATE loglib::loglib)
```

Configure with `-DCMAKE_PREFIX_PATH=<prefix>`. Do not add `lib/include` or name loglib's third-party packages (`fmt`, spdlog, TBB, simdjson, PCRE2, …) in the consumer `CMakeLists.txt`. The public headers include jspdlog, which needs spdlog and fmt, and `loglib::loglib` brings the include paths and definitions of all three.

`loglib` is a static library. Private compiled archives are linked automatically as `$<LINK_ONLY:>` imported targets so vendor types stay out of the public compile interface. Header-only private dependencies (mio, glaze, asio, Howard Hinnant `date`) are compiled into the archive and are not installed. When TLS was enabled at build time, the package calls `find_dependency(OpenSSL)`; the consumer still does not name OpenSSL.

On Windows, keep `tbb12.dll` from `<prefix>/bin` on `PATH` or next to the executable. A default `TimeZoneContext` is UTC and does not need tzdata; `TimeZoneContext::Load` requires an IANA tzdata directory. A Release archive built with interprocedural optimization (MSVC `/GL`) needs LTCG at the final link.

## Module map

The library is one static target, `loglib`. Its files sit in nine module folders, `include/loglib/<module>/` and `src/<module>/`. A module may include only modules below it in this picture, and the list in `scripts/check-loglib-internal-includes.py` says exactly which. The support module is the exception to the picture: it holds Qt-free helpers for the two programs. They are not about logs, and no other module uses them. The user paths and the time zone data search serve both the desktop program and `slp`. `Theme` serves the desktop program and lives here so that tested library code reads and writes its file format. They live in loglib, which is cheaper than a second target, install component and package for three small files.

```text
     support      input          output   query
        |         /   \             \     /
        |     parse    \             \   /
        |      |  \     '---------- table
        |      |   \               /   \
        |      |    '-------- config   time
        |       \                \     /
        '--------------------- core
```

| Module  | Its one job                                  | Main headers                                                                                                                                                                                 |
| ------- | -------------------------------------------- | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| core    | What a log row is, and where its bytes live  | `log_line`, `log_value`, `compact_log_value`, `key_index`, `enum_dictionary`, `line_source`, `file_line_source`, `stream_line_source`, `bytes_producer`, `row_batch`, `log_data`, `path_key` |
| config  | What the user configured, as saveable values | `log_configuration`, `column`, `filter_expression`, `highlight_rule`, `source_descriptor`, `session_view`, `anchor_entry`, `session_bundle_format`                                           |
| time    | Reading timestamps and converting time zones | `time_zone_context`, `source_time`, `time_input`                                                                                                                                             |
| input   | Getting logs into the program                | `file_loading`, `table_loader`, `decompressed_file`, `source_plan`, `tailing_bytes_producer`, `tcp_server_producer`, `udp_server_producer`, `stdin_bytes_producer`                           |
| parse   | Turning bytes into rows                      | `parse`, `format_detection`, `regex_templates`, `regex_template_catalog`, `regex_pattern_checks`, `parse_sink`                                                                               |
| table   | Holding rows and working out column types    | `log_table`, `column_type_inference`, `column_type_health`                                                                                                                                   |
| query   | Finding, ordering and summarizing rows       | `row_filter`, `filter_compile`, `query_parser`, `query_format`, `row_ordering`, `time_histogram`                                                                                             |
| output  | Writing rows to files and streams            | `exports/*`, `session_bundle`                                                                                                                                                                |
| support | Qt-free helpers for the programs, not logs   | `theme`, `user_paths`, `tzdata_search`                                                                                                                                                       |

The input module sits above `parse` and `table` because opening and loading files builds on both. Its producers and file helpers need only `core`. If a lower module ever needs a producer, the producers move to a module of their own.

Rules that `scripts/check-loglib-internal-includes.py` enforces in pre-commit and CI:

- A file includes only its own module and the modules it may depend on. `input` may use `core`, `config`, `time`, `parse` and `table`; `output` may use `core`, `config`, `time` and `table`; `table` does not use `parse`.
- Headers in `internal/` folders are for `lib/src` and `test/lib` only. The application and the command line tool must not include them.
- Public headers do not include Qt or implementation libraries such as simdjson, glaze, fmt, spdlog, PCRE2 or TBB. The one exception is `<jspdlog/jspdlog.h>`: a caller passes its own logger in, so the logger type is part of the API (see [Diagnostics](#diagnostics)).

## Walkthrough: from a line to an exported row

1. **Choose the files.** `input/source_plan.hpp` turns the selected paths into the files to open, adding rotated siblings if wanted. `input/decompressed_file.hpp` unpacks compressed files first. `input/file_loading.hpp` does this and the next step for a path in OpenFileSource, and LoadFile goes all the way to a table.
1. **Map the bytes.** `core/file_line_source.hpp` memory-maps the file, or holds bytes given from memory, and serves them. For a live source, `input/tailing_bytes_producer.hpp` or another producer delivers bytes and `core/stream_line_source.hpp` keeps the lines. The caller owns the producer and hands it to the parse next to the source, together with any bytes format detection already read from it.
1. **Pick the format.** `DetectFormat` in `parse/format_detection.hpp` sniffs the first bytes and tries the regex templates of a `RegexTemplateCatalog` that you pass in; the resulting `FormatSpec` is the format value the parse takes. The set of formats is closed: users add formats as regex templates, and a new built-in format means a new line decoder, detection rule and `LogFormat` value in the library. The built-in catalog is an immutable value, and `WithExtras` adds your own templates without changing it.
1. **Parse.** `parse/parse.hpp` has the entry points: `ParseFile` for a `FileLineSource`, `ParseStream` for a live stream read from a `BytesProducer`, and `DetectAndParseStream`, which detects the format from the first bytes of a stream and returns the spec it chose. A `switch` on the `LogFormat` picks the format's functions in `parse/internal/format_parsers.hpp`, so a parse makes no virtual call. For a file, `parse/internal/static_parser_pipeline.hpp` cuts the bytes into batches and `parse/internal/batch_decode.hpp` decodes them on worker threads. For a live stream, `parse/internal/streaming_parse_loop.hpp` does the same on one thread. Both call the one line decoder of the format (`parse/internal/line_decoder.hpp`), and both fold the continuation lines of a record that spans several lines with the rules of `parse/internal/record_assembler.hpp`. Each line becomes a `core/log_line.hpp` made of `core/compact_log_value.hpp` fields, with keys interned by `core/key_index.hpp`. Time text is converted on the way with `time/timestamp_parsing.hpp`, in the keys of the configured Time columns and in keys whose name marks a time (`IsTimeKeyName` in `config/column.hpp`). The parser does not touch the table. It writes rows, copied text and keys to three different places, described in [Data flow and threads](#data-flow-and-threads).
1. **Deliver.** `parse/internal/batch_coalescer.hpp` groups lines into `core/row_batch.hpp` batches and hands them to a `parse/parse_sink.hpp`.
1. **Fill the table.** The sink passes each batch to `table/log_table.hpp`, which appends it. `input/table_loader.hpp` has the sink that `slp` and LoadFile use (TableSink) and ParseIntoTable, which adds a source to a table and parses it. `table/internal/column_type_inference.hpp` (internal) decides column types and turns columns with few distinct values into enumerations, and LogTable fixes time columns after the fact when a column becomes a time column.
1. **Filter and sort.** Rules from `config/filter_expression.hpp`, or text parsed by `query/query_parser.hpp`, are compiled by `query/filter_compile.hpp` and run by `query/row_filter.hpp`. `query/row_ordering.hpp` orders the rows, and builds the ranks it needs itself.
1. **Write out.** `VisibleColumnIndices` in `config/column_layout.hpp` picks the visible columns, `ExportRows` in `output/exports/row_exporter.hpp` writes the rows of an `ExportRequest` to a sink from `output/exports/export_sink.hpp`, and `output/session_bundle.hpp` saves a whole session.

## Data flow and threads

A parser produces three kinds of output, and each goes to a different place for a reason. Do not merge them into one path: the split is what lets other threads read rows while parsing continues.

- **Rows** go in batches (`core/row_batch.hpp`) to a ParseSink, which usually appends them to a LogTable.
- **Copied text** is text that cannot be a view into the input, such as decoded escapes or joined continuation lines. For a file, the pipeline's last stage appends it to the byte arena of the FileLineSource, which never moves its bytes, so a row can point at its final offset while other threads read. For a live stream, the streaming loop hands the raw line and its copied text to StreamLineSource, which stores them under its lock.
- **Keys** go into the KeyIndex that the sink lends through Keys. It is safe to share between threads, and a key id stays valid for the life of the index.

The line offsets of a file travel in the batch and are added to the FileLineSource by whoever appends the batch to a LogData, because the offset vector is a plain vector and is not safe to grow while another thread reads it. Line ranges of multi-line records are registered after the offsets of the same batch.

### Which thread does what

- **Static file.** The caller of ParseFile runs a TBB pipeline and waits in it. One stage cuts the file into batches in order, many workers decode batches in parallel, and a last in-order stage shifts line ids to their file positions, copies text into the arena, carries the record that a batch leaves open into the next batch and seals it there, coalesces batches and calls the sink. TBB runs that last stage on whichever thread of its pool is free, one call at a time and in file order, so a sink must not assume that OnBatch runs on the calling thread. OnFinished, and the batch that holds the final record of the file, are sent from the calling thread after the pipeline has drained.
- **Live stream.** The thread that calls ParseStream or DetectAndParseStream does all the work: it reads bytes from the producer the caller passed in, decodes lines, stores them in the source and calls the sink. One thread, so the sink is called on that thread. Another thread may call Stop on the producer, so the caller keeps the producer alive until Parse returns.
- **Readers of a live stream.** Other threads read stream rows while the parse appends lines. A filter or an export holds `LogTable::LockStreamsForReading` for each chunk of rows, which takes the read lock of every stream source of the table at once.
- **Consumer.** The sink is the consumer, or hands each batch to one. A GUI sink queues batches and appends them on the GUI thread. LogTable is not thread-safe, so only one thread may append to it and read it at a time.

### What a line id means

A row's line id depends on its source. For a FileLineSource it is the zero-based physical line of the first line of the record, so it indexes the line offsets of the file. For a StreamLineSource it is a one-based number that AppendLine gives to each record, and a record that spans several lines gets one id. Blank lines, failed lines and continuation lines take up physical lines in a file, and a stream has no physical lines at all. Do not turn line ids into line counts.

## Minimal usage

Typical composition:

1. Construct a `TimeZoneContext` (default UTC, or `Load(tzdataPath[, zone])`).
1. Load a file into a `LogTable` with `LoadFile`. It opens plain, compressed and bundle files, detects the format, parses and finishes type detection.
1. Or take the steps yourself: `OpenFileSource`, `DetectFormat` on `ReadProbeHead`, then `ParseIntoTable` with the `FormatSpec` and `FinishLoading` after the last source. `ParseFile` and `ParseStream` send the rows to a `ParseSink` of your own instead of a table.
1. Change a column type with `LogTable::SetColumnType`, which also converts the rows, and replace all columns with `LogTable::SetLayout`.

There is no default zone for the process: every function that needs a zone takes a `TimeZoneContext`. The zone and the clock that read time text without an offset or a year are one `SourceTimeSettings` value: a parse gets it as `ParserOptions::sourceTime`, and a `LogTable` takes it with its display zone as one `TableTimeSettings` value. `ParseQuery` takes a zone. All zones are UTC unless the caller sets one, and an empty clock means the system clock. `FixedClock` makes a clock that always returns one time. Core conversion APIs take an explicit context; they do not require a prior `Initialize` call.

## Process-wide state

The library keeps little state outside the objects that use it. What remains is listed here, and nothing else is global.

- **Tzdata folder.** `TimeZoneContext::Load` points the date library at a tzdata folder, which that library keeps for the whole process. Loading from a second, different folder throws `FormatError`; loading again from the same folder for another zone works.
- **Unique name counters.** The temporary file names of decompression and of bundle writing come from atomic counters, so two threads never pick the same name.
- **Per-thread scratch buffers.** A few functions on the filter and compare path reuse thread-local buffers. They hold no state between calls.

A TBB pipeline for a static file runs in its own task arena with the thread count of that parse, so it does not limit other TBB users in the process.

Logging adds no process-wide state. loglib has no global logger and does not use the spdlog registry or its default logger.

## Errors

The rules are in [CONTRIBUTING.md](../CONTRIBUTING.md), section Error handling. Parsing user data never throws: a bad line becomes a parse error in the result. Validating user input, such as a query text, returns `std::expected`. A failed resource throws a subclass of `loglib::Error` from `core/error.hpp`: `IoError` for a file, pipe or socket operation, `FormatError` for a saved file whose content is invalid, and `LimitError` for a size limit or a full capacity. `IoError::Code()` returns the system error code when the failure has one, for example when a socket cannot be bound or a tailed file cannot be opened. `OperationCancelled` and `BrokenPipe` are not `Error` subclasses, so a handler for `Error` does not swallow a cancel or a closed pipe. A programming error, such as writing to a finished export sink, is an assertion.

| Module  | What it throws                                                                                                                                                                                                                                                                               |
| ------- | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| core    | `IoError` when a file cannot be opened or mapped. `LimitError` when a log has too many distinct keys or too much owned text. `OperationCancelled` from `stop_token`. `StreamLineSource` throws `std::out_of_range` for a line that was evicted or does not exist yet.                        |
| config  | `IoError` when a configuration cannot be read or written, `FormatError` when its content is invalid.                                                                                                                                                                                         |
| time    | `IoError` when the tzdata folder does not exist, `FormatError` when a zone is not available. `std::runtime_error` from `TimeZoneContext::Format` and `AppendFormatted` for a format that cannot be applied.                                                                                  |
| input   | `IoError`, `FormatError` and `LimitError` while opening files, including compressed files and session bundles. `IoError` for standard input, TLS files, a socket that cannot be bound and a tailed file that cannot be opened. `OperationCancelled` when a load or decompression is stopped. |
| parse   | `FormatError` for a regex template whose JSON is invalid. Parsing log lines does not throw.                                                                                                                                                                                                  |
| table   | Nothing of its own. Parse errors are collected in the result.                                                                                                                                                                                                                                |
| query   | Nothing. `ParseQuery` returns `std::expected`.                                                                                                                                                                                                                                               |
| output  | `IoError` and `LimitError` while writing files and bundles, `IoError` and `BrokenPipe` from export sinks, `OperationCancelled` from exports and bundle writes, `std::invalid_argument` for an export format outside the enumeration.                                                         |
| support | `FormatError` for a theme whose JSON is invalid.                                                                                                                                                                                                                                             |

## Diagnostics

loglib writes nothing unless the caller gives it a `jspdlog::json_logger`. A default-constructed logger is null and drops everything.

- **Where to pass it.** `ParserOptions`, `LoadOptions`, `DecompressedFile::Options` and the `Options` of the four producers each have a `logger` member. `LoadFile` passes its logger on to the decompression and the parse.
- **Name and level.** loglib logs through the logger as it is, so the caller chooses both. The desktop program and `slp` pass a clone named `loglib`.
- **Context.** Each component binds its own context once: `input` for a file, a stream or a tail, `listen` for a network producer, and `peer` for one TCP client. A caller can bind fields of its own before passing the logger, such as a session id, but must not bind a key that loglib binds, or the key appears twice in a line.
- **Keys.** Every key loglib writes is a constant in `core/diagnostic_fields.hpp`.
- **Call site.** Turn on `source.enabled` in the `jspdlog::json_options` of the logger to get the file, line and function of each line.
- **Levels.** `error` is a failure that loglib cannot report to the caller, such as an exception on a worker thread. `warn` is something that works worse than it should, such as a tail that fell back to polling or a failed TLS handshake. `info` is the start or end of a piece of work. `debug` is detail within one. An exception that is thrown to the caller is not logged.
- **Volume.** Nothing is logged per line or per batch.

```cpp
// native() because spdlog takes a wide file name on Windows.
auto log = jspdlog::make_file_logger("loglib", std::filesystem::path("diagnostics.log").native());
loglib::LoadOptions options;
options.logger = log.with({"job", jobId});
auto result = loglib::LoadFile(path, std::move(options));
```

## Saved files

The readers of all four saved formats reject keys they do not know, and the message names the key. Configuration files need only the keys that their types require. In regex template and theme files, a key that is missing takes the default documented on its member. Session bundles have format version 1, and the reader gives a `FormatError` for any other version. Nothing reads older or newer files.

## Worked example: `slp`

[`cli/`](../cli) is a complete `loglib`-only host. It links no Qt target and builds with `-DSLV_BUILD_GUI=OFF`. It shows the whole composition: source resolution (`PlanFiles`), format detection, `ParseIntoTable` with a `FormatSpec`, `DetectAndParseStream` for `slp tail` without `--format`, filter compilation (`CompileFilter`), sorting (`RowOrdering`), export sinks, session bundles, and the live producers behind `slp tail`. See the [`slp` reference](../doc/cli.md).

## API stability

Supported headers are `LOGLIB_PUBLIC_HEADERS` in [`lib/CMakeLists.txt`](CMakeLists.txt). Nothing is stable before 1.0: the C++ API, the configuration file, session bundles, regex template files and theme files may all change without migration. The formats are fixed at 1.0. There is no shared-library ABI and no vcpkg/Conan recipe.

## v1 boundary decisions

- Timezone type: `TimeZoneContext`. `Load` throws `IoError` if the tzdata folder does not exist and `FormatError` if the zone is not available.
- `FileLineSource` hides the mapping backend behind an incomplete type and an out-of-line destructor.
- Config module: `ColumnLayout` holds the columns of a table and the operations on them. `SessionView` holds the filter, the sort, the highlight rules and the anchors of a session, and every part of it finds its column by keys. `LogConfiguration` is the content of a configuration file: `columns`, `view` and `source`. `LoadConfiguration`, `ParseConfiguration`, `SaveConfiguration` and `SerializeConfiguration` read and write it, and a session bundle stores the same JSON.
- Path keys: `MakePathKey` is the one function that makes a comparison key from a file path. Rotation series, source plans, saved source locators, anchors and session bundles all use it, so the application and `slp` agree on whether two paths are one file. It lower-cases on Windows and macOS, whose file systems ignore case by default.
- Configuration file: JSON with a required `version`, which is 1. Unknown keys are errors that name the key and the file. A column is written with its `type` only when the user chose it. See [the format](../CONTRIBUTING.md#configuration-file).
- Table collaborators: `internal::ColumnTypeInference`, `ColumnTypeHealth`, and `internal::RefreshColumnKeyIds`. `LogTable` remains the row facade.
