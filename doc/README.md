# Structured Log Viewer — User Guide

## Overview

Structured Log Viewer is a Qt 6 desktop application for inspecting structured log files. It displays each record as a row in a sortable, filterable table, auto-detects timestamp columns, and lets you search records using plain text, wildcards, or regular expressions.

An empty tab shows a start page. Drop a file on it, or use its buttons to open a file, a log stream or a network stream. Below them are your last five sessions, and **All Recent Sessions** opens the full list, see [Sessions and Recent Sessions](#sessions-and-recent-sessions). A session whose file does not exist any more is muted and says so. In a small window the page shows less, and the buttons stay.

## Supported Input Formats

The application reads four structured-log formats out of the box. The format is auto-detected on open and persisted with the session. Probes run in this order: JSON Lines, logfmt, regex templates, then CSV. Regex templates precede generic CSV to avoid misclassifying timestamps that contain commas.

**JSON Lines** (also known as NDJSON / JSOND): one JSON object per line.

```json
{"timestamp":"2025-01-15T12:34:56.789Z","level":"info","component":"app","message":"started"}
{"timestamp":"2025-01-15T12:34:57.000Z","level":"error","component":"db","message":"connection refused"}
```

The fields of a nested object become columns of their own, named by their path. This line, as Go's `log/slog` writes it, gives the columns `source.file`, `source.line` and `source.function`, and `source.line` sorts and filters as a number:

```json
{"time":"2026-12-17T10:00:00Z","level":"info","msg":"started","source":{"file":"main.go","line":42,"function":"main.run"}}
```

A column name has at most four levels, such as `log.origin.file.line`. An object nested deeper than that, and every array, is shown as its JSON text. A value that is not valid JSON, such as the `NaN` and `Infinity` that Python writes, is shown as its text and the line still loads.

To keep an object as one column, add a column with its key and `"type": "string"` to a [configuration](#configurations), load the configuration and then open the log:

```json
{
  "version": 1,
  "columns": [{ "header": "source", "keys": ["source"], "type": "string" }]
}
```

Only a column written with `"type": "string"` does this. A column that the application made by itself does not.

An object whose keys are ids, such as `{"sessions":{"id123":1}}`, gives one column for every id. That makes the file load more slowly and the table very wide. Keep such an object whole with a string column, here for the key `sessions`.

**logfmt** (the Heroku / `kr/logfmt` flavour): one record per line, whitespace-separated `key=value` pairs, optionally double-quoted values with C-style escapes (`\"`, `\\`, `\n`, `\r`, `\t`).

```logfmt
timestamp=2025-01-15T12:34:56.789Z level=info component=app msg="started"
timestamp=2025-01-15T12:34:57.000Z level=error component=db msg="connection refused" code=42
```

**CSV** (RFC 4180 strict, comma-only): one record per line, comma-separated cells, with the **first non-blank line treated as a header** that names the columns. Quoted cells (`"..."`) support `""` as the escape for a literal quote and may embed commas verbatim; multi-line quoted cells are not supported in v1 — a quoted cell must end on the same line it opens. CRLF and bare LF are both accepted as line terminators; a leading UTF-8 BOM on the header is stripped.

```csv
timestamp,level,component,message
2025-01-15T12:34:56.789Z,info,app,started
2025-01-15T12:34:57.000Z,error,db,"connection refused"
```

**Regex templates** (PCRE2 with named capture groups): each matching header line starts a record. Depending on the selected template, later physical lines may continue that record. Each `(?<Name>...)` group becomes a column named `Name`. The application ships a registry of common shapes; the Network Stream dialog can also use a saved user template or an unsaved custom pattern.

```log
Apr 28 04:02:03 host-a systemd: System starting
Apr 28 04:02:04 host-b CRON[1234]: (root) CMD (test)
```

The 28 built-in templates cover syslog, Apache/nginx access and error logs, glog, PostgreSQL, MySQL/MariaDB, HAProxy, Zap, Rails, Redis, Java / log4j / Logback, spdlog, `env_logger`, Cisco ASA, BIND9, iptables, Squid, AWS access logs, NetScreen, Exim, MongoDB, and Docker / containerd CRI. Sources include [lnav](https://github.com/tstack/lnav) (BSD-2-Clause), [logstash-patterns-core](https://github.com/logstash-plugins/logstash-patterns-core) (Apache-2.0), and vendor documentation.

Auto-detection probes the merged built-in and user catalog against the first few non-blank lines. Built-ins always probe before user templates; each tier uses ascending `priority`. An unsaved custom pattern is available only through Network Stream and does not carry template metadata such as continuation mode. A file that no format or template matches is not loaded, and the error list says that its format was not recognized. Two kinds of file still open as JSON Lines: a blank file, and one with a line near its start that begins with `{`, such as a log with a banner above its records. A source opened with a template saves the template's continuation mode and header anchor, so deleting the template later does not change how that session parses.

Bare values are typed: empty becomes null, `true` / `false` become booleans, decimal integers become int / uint, decimals with point or exponent become double, otherwise the value stays a string. Quoted values **stay strings even if the contents look numeric** (so `"42"` does not promote to a number). Repeated keys within one record are last-write-wins. The same typing rules apply to regex captures: a `(?<pid>\d+)` group reads as `uint64`, a `(?<ratio>[-+]?\d*\.\d+)` as `double`, etc. The capture that continuation lines are added to is always text. The text of a bare number is not kept: `1.10` prints as `1.1`, even in a column declared as a string. Quote the value in the log to keep the text.

Empty CSV cells (`a,,c` or trailing missing cells) are omitted from the record rather than stored as null — looking up a missing column still returns null, but the in-memory footprint stays small on wide rows.

Empty lines are skipped. Lines that fail to parse are reported as errors but do not abort loading — valid records are still shown. Nested JSON objects and arrays are preserved as their compact JSON string in logfmt and CSV. JSON Lines flattens objects into dotted columns, and keeps arrays, objects nested deeper than four levels and objects that a string column names as their JSON text.

### Multi-line records

Regex templates and logfmt can fold several physical lines into one row.

- **Indented** folds lines starting with a space or tab. Seven built-ins use it: Apache error, Generic bracketed level, Java / log4j / Logback, MongoDB 3.x, MySQL / MariaDB error, PostgreSQL, and spdlog.
- **Until next header** folds every line that does not match the next-header probe. Google glog, Rust `env_logger`, Ruby on Rails, and Uber Zap use it.
- **None** keeps strict line-per-record behavior and is the default for templates without `continuationMode`.
- **Logfmt** uses the indented rule by default and appends to the previous record's last source-order key.

Built-ins show these settings read-only; duplicate one under **Settings → Regex Templates…** to customize it. **Record starts with** is available only for *Until next header* (the template file calls this field the header anchor); leave it empty to reuse the main pattern. Continuations append to the last named capture. If that capture is absent or parsed as a number / boolean on a header, its continuation lines are dropped and reported.

A continuation line that cannot be kept is dropped and reported. It is orphaned when no record is open: before the first header of the input, or in a live stream after a record was published by the time limit below. Otherwise it is dropped because the last capture is not in the record, is not text, or, in a live stream, because the record reached the line size limit. Consecutive dropped lines with the same reason are reported as one error, from the first to the last of them, with the number of lines. Blank lines inside such a run do not end it and are not counted. A header, a line that does not parse, a skipped line or the end of the input ends it. Files and live streams follow the same rules, except that in a very large file a run of dropped lines that crosses a parse batch of about 1 MiB can be reported as two errors. Blank lines are retained inside raw record text only when a later continuation proves they belong to that record. Live streams publish a pending record after at most 500 ms even if no later header arrives.

The main table renders folded fields on one compact line, replacing embedded line breaks with spaces. **Edit → Copy** and Record Details use the joined raw text. Single-row copy preserves it verbatim; multi-row copy escapes backslashes and embedded CR/LF so each selected record stays on one clipboard line.

### Compressed inputs

Static-mode opens (`File → Open…`, drag & drop, command-line arguments, session restore) transparently decompress the four canonical single-file codecs before the format-detection step above runs:

- **gzip** (`.gz`) — including concatenated multi-member streams as produced by `journalctl -o export --gzip`.
- **bzip2** (`.bz2`).
- **xz / LZMA** (`.xz`).
- **Zstandard** (`.zst`).

Detection uses **content magic bytes**, not the filename: a gzipped `app.log` is decompressed, while a plain-text `.log.gz` is opened normally. A progress dialog lets you cancel the current file without cancelling the rest of a multi-file open. Corrupt inputs and files that exceed the 32 GiB decompressed-size safety limit are reported without leaving partial output behind.

The window title, status bar, and Recent Sessions list keep the **original compressed path**. Reopening a saved session decompresses the source again.

Direct compressed-file opens are static. Stream Mode cannot tail a compressed primary, but it can decompress compressed rotated history before tailing an uncompressed active log; see [Auto-loading rotated history](#auto-loading-rotated-history).

## Ingestion modes

Structured Log Viewer has four ingestion modes:

| Mode               | Open with                                      | Source                                            | Lifetime and persistence                         |
| ------------------ | ---------------------------------------------- | ------------------------------------------------- | ------------------------------------------------ |
| **Static**         | `File → Open…` (`Ctrl+O`) or drag and drop     | One or more finished files, merged into one table | Snapshot; eligible for session auto-save         |
| **Stream**         | `File → Open Log Stream…` (`Ctrl+Shift+O`)     | One growing file                                  | Live tail with rotation handling; auto-saved     |
| **Standard input** | `StructuredLogViewer -` or `--stdin`           | One pipe or redirected file                       | Live until EOF; never auto-saved                 |
| **Network**        | `File → Open Network Stream…` (`Ctrl+Shift+L`) | One TCP or UDP listener                           | Live until stopped; auto-saved without the lines |

All modes detect JSON Lines, logfmt, CSV, and registered regex templates. Network mode defaults to Auto-detect but also allows a manual format. Stream, stdin, and network modes share the retention cap and Pause / Follow Newest / Stop controls. **Stop** ends any live session; EOF ends stdin the same way. Rows remain as a static snapshot. **Save Configuration…**, **Save Session…**, and **Load Configuration…** are disabled until the live source ends.

## Static Mode (Open files)

You can open a finished log file in two ways:

1. **File → Open…** (`Ctrl+O`) — opens a file picker that auto-detects whether the selected file is a log or a [configuration](#configurations) file, *and* whether a log file is JSON Lines, logfmt, CSV, or one of the built-in [regex templates](#supported-input-formats).
1. **Drag & drop** one or more files onto the window.

An empty tab takes the files itself. If the tab has a log already, that log stays as it is:

| How you open                     | Where the files go                |
| -------------------------------- | --------------------------------- |
| **File → Open…**, the start page | A new tab                         |
| A drop on **Open in New Tab**    | A new tab                         |
| **File → Add to This Tab…**      | Into the table of the current tab |
| A drop on **Add to This Log**    | Into the table of the current tab |

While you drag files over the window, it shows the areas to drop on. A drop anywhere else does what **Open…** does. A network stream, a followed file and rows from standard input cannot take more files, so **Add to This Tab…** is disabled there. Configurations and sessions have no **Add to This Log** area, see [Configurations](#configurations).

The file dialog defaults to a filter that lists `*.json`, `*.jsonl`, `*.ndjson`, `*.logfmt`, `*.csv`, `*.log`, and `*.txt`, plus their `.gz` / `.bz2` / `.xz` / `.zst` variants (see [Compressed inputs](#compressed-inputs)); switch it to **All Files (\*.\*)** to pick anything else, such as unsuffixed files. It also lists `.slvbundle` [session bundles](#exporting-a-session-bundle). Regular log formats are detected by content, so their extensions only affect the picker. Bundle recognition requires both the `.slvbundle` extension and zstd content.

Opening multiple files at once **merges** their records into a single table. If they are more than one log, a line above the table says so and offers **Open in Separate Tabs**, which reads the first log again in this tab and each other one in a tab of its own. Rotated parts of one log count as one. The line goes away with the first filter, sort, anchor, highlight rule, column change, tab name or loaded configuration, and when you close it. The files are queued and parsed sequentially while sharing one column layout. Mixing formats across the queue is supported — each file is sniffed individually, and any file whose bytes start with a supported codec's magic number is transparently decompressed in a worker thread with a cancellable progress dialog before it enters the format-detection step (see [Compressed inputs](#compressed-inputs)). Lines that could not be parsed are listed in the **Parse Errors** panel, which counts them in its title. A file that cannot be opened at all is not a parse error: a strip above the table names the file, the reason and what you can do. It goes away when you close it or open something else in the tab. The status bar shows `Parsing <file> — N lines, M errors` while the queue is in flight, using the *original* filename even when the file was decompressed. A file without any log lines gets a short message there too.

For a file that is **still being written**, use [Stream Mode](#stream-mode-live-tail) instead — static mode parses the bytes that exist when you opened the file and stops there.

## Auto-loading rotated history

Opening an active log—or one of its recognized rotated segments—in **Static** or **Stream** mode automatically loads companions from the same directory. The supported conventions are:

- **Numbered suffixes:** `app.log.1`, `app.log.2`, …; higher numbers are older.
- **Dated suffixes:** `app.log-2025-04-28`, `app.log.2025-04-28`, `app.log_2025-04-28`, or dates inserted before the extension, such as `app-2025-04-28.log`.

Each rotated segment may end in `.gz`, `.bz2`, `.xz`, or `.zst`. A bare compressed file such as `app.log.gz` is not treated as an active rotation primary. Unrelated extension families and `.slvbundle` files are also left alone.

Within a family, dated segments sort earliest-first, numbered segments by descending suffix, and the active primary comes last. Year-only suffixes such as `app.log.2024` are numbered rotations, not dates. An out-of-order multi-file selection is sorted the same way; selections spanning several families keep the families in the order first encountered.

Static Mode merges the resulting files in that order. Stream Mode first loads the historical segments as a static prefix, including compressed segments, and then tails the uncompressed active primary. Selecting `app.log.2` in Stream Mode therefore loads the family and tails `app.log`.

**Opting out.**

- **Settings → Auto-Detect Rotated Log History** is on by default and sets the application-wide preference. Saved full sessions also remember their choice; a restored opt-out remains off even when the application default is on. Toggling the menu updates both the default and the current session.
- `StructuredLogViewer --no-rotation-history app.log` disables expansion for the files of that command, also when a running primary instance opens them in a peer window. Files that you add to the tab later follow the menu setting, and so does a tab after you change the setting. Combine it with `--new-instance` (or `LOGAPP_NEW_INSTANCE=1`) to bypass the single-instance guard.
- When an open expands or derotates a family, **File → Undo Rotated History** reopens the logs of the tab without the auto-added companions. Other logs in the tab stay open, and a Stream Mode undo remains a live tail unless you added other files to it.

Full static-session saves record the expanded paths in load order and reopen that exact list without rescanning the directory. Older sessions that do not contain the opt-out field default to auto-loading history.

When Stream Mode loads a historical prefix longer than the [retention cap](#retention-cap), a status-bar warning notes that older prefix rows may be trimmed once the live tail attaches — the cap is a memory ceiling for the whole session.

## Stream Mode (live tail)

Stream Mode opens a single log file and continuously tails it: it pre-fills the table with the last `N` complete lines on disk and then appends every new line as it is written. The mode is targeted at developer workflows where you want to watch a service's log as you reproduce a bug or run a smoke test, without alt-tabbing to a terminal.

### Opening a stream

Use **File → Open Log Stream…** (`Ctrl+Shift+O`) to pick a single file. Drag-and-drop continues to use the static path (the assumption is that drag-and-drop is for "open this archive", not "tail this"). If the file cannot be followed, for example because it does not exist or you may not read it, a strip above the table says why, and the log of the tab stays.

The pre-fill back-reads at most **retention** complete lines from the end of the file (see [Retention cap](#retention-cap)), so opening a multi-GB log in Stream Mode is fast even on a cold cache.

### Toolbar and **Stream** menu

A toolbar appears above the table while a stream is running, mirroring the **Stream** menu. **View → Stream Toolbar**, also in the right-click menu of a toolbar, hides it or shows it again in every window, and the choice is remembered:

| Action         | Shortcut       | Notes                                                                                                              |
| -------------- | -------------- | ------------------------------------------------------------------------------------------------------------------ |
| Pause / Resume | `Ctrl+Shift+P` | Pause freezes the visible table; new lines accumulate in memory until you Resume or Stop.                          |
| Follow Newest  | `Ctrl+Shift+T` | Auto-scroll to the newest line. Auto-disengages when you scroll away to read history; re-engages on scroll-to-end. |
| Stop           | `Ctrl+Shift+X` | Ends the session and leaves the rows visible as a static snapshot you can keep filtering, sorting, and copying.    |

**Pause** and **Follow Newest** are independent toggles, and both reset to their defaults (un-paused, follow on) on every new session. Each tab keeps its own Pause and Follow Newest state. While an export runs, **Pause** and **Stop** are off, because the export pauses the stream itself and lets it go on afterwards.

### Status bar

The permanent status-bar label reflects the current state of the live tail:

| Label                                                       | Meaning                                                                                                                                                                   |
| ----------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `Streaming <file> — N lines, M errors`                      | Normal flow; updated on every batch.                                                                                                                                      |
| `Paused — N lines, K buffered`                              | Stream is paused. `K` is the number of lines that arrived during the pause; **Resume** drains them in one go.                                                             |
| `Paused for export — N lines, K buffered`                   | An export reads the rows. The stream goes on by itself when it has finished.                                                                                              |
| `Source unavailable — last seen <file> — N lines, M errors` | The watched file disappeared (e.g. mid-rotation). The viewer keeps the rows it has and waits for it to reappear.                                                          |
| `Streaming <file> — … — rotated`                            | Briefly appended (~3 s) right after a log rotation is detected.                                                                                                           |
| `Streaming <file> — … , X dropped while paused`             | At least `X` lines arrived while paused and overflowed the retention cap, so they were FIFO-evicted from the paused buffer. The counter is sticky until the session ends. |

While rows arrive, this label has the only count of lines. A second label appears next to it only if a filter hides rows, for example `360 of 5,000 shown`. After the stream has ended, the second label shows the count.

### Retention cap

Stream Mode keeps at most `N` lines in memory; older lines are evicted in FIFO order so the resident set stays bounded across long-running tails. The default cap is **10 000 lines**. To change it, open **Settings → Preferences…** → **Streaming** → **Lines to keep** (range 1 000 .. 1 000 000).

The setting is persisted via `QSettings` and applies to future sessions and to the open tabs of all windows: lowering the cap on a running stream FIFO-trims existing rows immediately; lowering it while paused trims the paused buffer first (visible rows are preserved, per the pause-suspends-eviction rule). Raising the cap takes effect from the next batch onward — already-evicted lines are not pulled back.

### Newest lines first

By default new lines are appended to the *bottom* of the table, which matches how most terminal log viewers behave. **Settings → Preferences… → Streaming → Show newest lines first** flips the orientation: the most-recently-arrived line is shown at row 0, older lines below it. **Follow Newest** then keeps the top of the view pinned to the latest line. The setting is persisted via `QSettings` and applies to all open and future streams.

> Alternating row colours are disabled in newest-first mode because Qt's CSS-based striping is keyed off the visual row index, which would flicker every time a new line shifts the rows down.

### Jump-to-tail pill

When **Follow Newest** is off and you have scrolled away from the tail edge, a floating "N new lines" pill with an arrow that points to the newest row appears in the corner of the table whenever new lines arrive. Click it to jump to the newest row and re-engage **Follow Newest**. The pill fades out automatically once you reach the tail edge or follow is re-engaged from any other surface.

### File rotation

Stream Mode tolerates the common log-rotation patterns:

- **logrotate `create`** (rename + new file at the original path)
- **logrotate `copytruncate`** (copy aside, then truncate in place)
- **In-place truncation** (`: > app.log`)
- **Delete-then-recreate** (path disappears for a moment, then reappears)

When a rotation is detected, the viewer keeps every line already in memory, switches to the new on-disk content, and briefly appends `— rotated` to the status bar. Rotation bursts within a 1 s window are coalesced. Rotated-history discovery runs only when the stream opens: after tailing starts, the viewer does not rescan newly created sibling files to recover bytes that were never read.

### Stop semantics and configuration menus

While a stream is active, the parser works with a copy of the columns, so these must not change:

- **Save Configuration…**, **Load Configuration…** and **Save Session…** are disabled.
- **Edit Column** in the menu of a column header is disabled, and columns cannot be moved with the mouse. The other entries of that menu, which hide, filter and sort, work as usual.

Every disabled command says why in its tooltip. **Settings → Preferences…** and both exports work during a stream. **Stop** ends the session, joins the background tailing thread within ~500 ms, and enables the commands again. Closing the application while a stream is active stops cleanly via the same teardown path.

### Non-goals

The following are **out of scope** for the current Stream Mode implementation:

- **Compressed live-tail** — Stream Mode follows an uncompressed active file. Compressed historical siblings can still be loaded during the startup scan; see [Auto-loading rotated history](#auto-loading-rotated-history).
- **stdin / named-pipe sources** — Stream Mode targets rotate-safe files; piped input goes through [Reading from standard input](#reading-from-standard-input), and network ingestion through [Network Stream Mode](#network-stream-mode-tcp--udp).
- **Auto-detect "this file is being actively written → open in Stream Mode"** — Stream Mode is always an explicit `File → Open Log Stream…` action.
- **Per-file or per-session retention overrides** — the retention cap is a single application-wide setting.
- **Streaming for arbitrary formats** — JSON Lines, logfmt, CSV, and regex templates are first-class; ad-hoc text and alternative delimiters still need a parser.
- **True multi-line regex matching** — PCRE2 matches each physical header line. Continuation modes append later lines to the last capture; the main pattern is not re-run over the joined record.

## Reading from standard input

Pipe a producer's stdout into `StructuredLogViewer -`, or use `--stdin`. The launch opens a live-tail session with the same retention cap, toolbar, search, and filters as [Stream Mode](#stream-mode-live-tail). **Save Configuration…**, **Save Session…**, and **Load Configuration…** remain disabled until EOF or **Stop**.

```sh
# JSON Lines producer piped directly
myservice --log-json | StructuredLogViewer -

# Kubernetes pod logs
kubectl logs deploy/api -f | StructuredLogViewer -

# Redirect a finished file
StructuredLogViewer --stdin < file.jsonl
```

**Format auto-detection.** The window opens at once and waits for the first data, however long the producer takes. From that first byte it reads for up to 500 ms or 16 KiB and applies the same probe used for files and network streams. JSON Lines, logfmt, CSV, and registered regex templates are detected automatically; empty or unmatched input defaults to JSON Lines. The peeked bytes are replayed to the parser.

**Interactive input.** A terminal is rejected because someone would have to type the log. Use a pipe or file redirection.

**Single-instance interaction.** A stdin launch behaves like `--new-instance` because an existing process cannot inherit the new pipe. Restore-on-launch is skipped.

**Positional files.** The CLI accepts files together with `-` / `--stdin`, but opening stdin clears in-flight and queued file opens. Use a separate window if you need both.

**Session persistence.** Stdin sessions never appear in Recent Sessions or auto-reopen. After EOF or **Stop**, **Save Configuration…** and **Save Session…** both save the columns only. To keep the rows with their filters, sort, anchors and highlight rules, use **Export Session Bundle…**.

**Shutdown.** Producer exit, a finite redirected source, **Stop**, or closing the viewer ends the pipe cleanly. Retained rows remain available after EOF or **Stop**.

### PowerShell caveat

Under `powershell.exe` and `pwsh.exe`, redirecting native command output through `|` converts every write into a `System.String` object; the shell then re-encodes each object with the current output encoding before the target process sees it. That is usually fine for text logs, but two side effects are worth knowing:

- **Encoding drift** — non-ASCII bytes may be transcoded to UTF-16 and back through `[Console]::OutputEncoding`. Set `$OutputEncoding = [System.Text.UTF8Encoding]::new()` and `[Console]::OutputEncoding = $OutputEncoding` before the pipe to keep UTF-8 producers intact.
- **`-` argument parsing** — if PowerShell rejects a bare `-`, use `--stdin`. Both forms produce the same session.

CMD, WSL, and macOS/Linux shells preserve raw bytes end-to-end and need no special setup.

## Network Stream Mode (TCP / UDP)

Network Stream Mode listens on a local TCP or UDP port and ingests structured logs pushed to it by your application. It is intended for distributed services that cannot redirect their stdout/stderr to a file you can tail, and for "firehose into the GUI" loops during development. Each `\n`-terminated record becomes a row exactly the same way Stream Mode does, with the same toolbar, retention cap, search, and filters. **Save Configuration…**, **Save Session…**, and **Load Configuration…** remain disabled while the listener is active.

### Opening a network stream

Use **File → Open Network Stream…** (`Ctrl+Shift+L`). The dialog asks for:

- **Protocol** — TCP or UDP.
- **Format** — **Auto-detect** (recommended default), JSON Lines, logfmt, CSV, or **Regex template**. *Auto-detect* waits for the first sender's data (an idle listener can wait indefinitely), peeks up to 500 ms or 16 KiB from that first byte, and runs the same probe file and stdin openings use, so an untagged producer stream lands in the right parser without extra configuration; the peek goes back to the stream source as unread bytes and the resolved parser reads it first, so no bytes are lost. Pick a manual format when the initial line is genuinely ambiguous (short JSON that also looks like logfmt, an empty first regex line, etc.). **CSV caveat:** the first inbound line sets the schema for every TCP client; coordinate column names and order or use one producer. **Regex template:** the picker lists the merged built-in and user catalog plus *Custom…*. The template picked here gives its continuation mode and header anchor to the stream, and the session saves both with the pattern, so a restored session parses multi-line records the same way even if the template is deleted later. A custom pattern has no continuation and stays single-line.
- **Listen on** — which computers can send data:
  - **This computer only** is the default. Programs on other computers cannot connect.
  - **All network interfaces** accepts data from other computers too. The dialog says when that data is not encrypted.
  - **Other address** listens on one IP address that you enter, for example `::` for IPv4 and IPv6, or the address of one network card.
- **Port** — the listening port. `0` requests an OS-assigned ephemeral port (handy for ad-hoc local testing).
- **Max concurrent clients (TCP)** — hard cap on simultaneous accepted connections (default 16). New connections beyond this are accepted-and-immediately-closed.
- **TLS (TCP only)** — when the binary is built with `LOGLIB_NETWORK_TLS=ON`, an *Enable TLS* checkbox unlocks fields for the **certificate chain**, **private key**, and an optional **CA bundle** for verifying client certificates. *Require valid client certificate* turns the CA bundle from optional verification into mutual TLS. The whole TLS group is greyed out on builds compiled without TLS support.

The dialog values are persisted via `QSettings` so the next invocation defaults to your last choice. UDP cannot use TLS — DTLS is intentionally out of scope; encrypted log shipping is the TCP+TLS path.

If you loaded a configuration or a session into the tab and it shows no log yet, the stream opens in this tab and uses its columns, filters, sort and highlight rules. The same is true for **File → Open Log Stream…**.

The stream appears in **File → Recent Sessions** as soon as it listens. Choosing it there listens on the same address with the same settings, and the table starts empty. See [Sessions and Recent Sessions](#sessions-and-recent-sessions).

### Changing the address

**Stream → Change Address…** shows the settings of the stream in the current tab and listens again with the ones you choose. It also works after **Stop**, and for the same port, for example with another certificate. The filters, the sort and the highlight rules stay, and the table starts empty. If the tab has lines, it asks first.

If the program cannot listen, for example because another program uses the port or a certificate is missing, the tab keeps its filters. A strip above the table says what is wrong and offers **Start Listening**, to try again, and **Change Address…**.

### TCP vs UDP

| Aspect                 | TCP                                                                                  | UDP                                                                |
| ---------------------- | ------------------------------------------------------------------------------------ | ------------------------------------------------------------------ |
| **Concurrent senders** | Many; lines from different clients interleave at line granularity (no torn records). | Many; each datagram is independent.                                |
| **Reliability**        | Reliable, ordered.                                                                   | Best-effort; out-of-order or dropped datagrams are not retried.    |
| **Framing**            | One line per `\n`-terminated record over the byte stream.                            | One or more whole records per datagram (`\n` appended if missing). |
| **TLS**                | Optional, gated on the `LOGLIB_NETWORK_TLS=ON` build option.                         | Not supported (plaintext only).                                    |
| **Recommended for**    | Production log shipping over a LAN/WAN, especially when integrity matters.           | Loopback firehose, fire-and-forget local services.                 |

### Status bar and toolbar

Network sessions reuse the Stream Mode toolbar (Pause / Follow Newest / Stop) and status-bar labels. The "filename" shown in the label is the listener URL — for example `Streaming tcp://0.0.0.0:5141 — N lines, M errors` or `Streaming udp://127.0.0.1:5142 — …`. Until the first byte arrives the label shows `Listening on tcp://… — waiting for the first sender` (or the matching UDP URL) and the tab reads **Listening**, which makes a misconfigured client side obvious. Both protocols flip to `Streaming` on the first byte / datagram and never fall back, since there is no connection state to track on either side.

### Stop semantics

**Stop** closes every open client connection (TCP), shuts the listening socket, joins the I/O worker, and leaves the visible rows around as a static snapshot for further filtering / sorting / copying. **Stream → Change Address…** starts it again. Closing the application also cleanly shuts the session down. Once stopped, the same listening port is free again for the next session.

### Non-goals

- **Per-peer attribution** — connections are interleaved; the GUI does not split rows by source address.
- **DTLS** — UDP is plaintext-only by design.
- **Encrypted private keys / hardware tokens** — the TLS configuration accepts plain PEM cert + key files only. Decrypt offline before pointing the dialog at them.
- **Auto-discovery of services on the network** — address and port are always entered explicitly.

## Companion CLI

Every package also ships `slp`, a command-line tool that runs the same parsers, filters, and exports without a window. Use it in scripts and CI: `slp query` extracts rows, `slp stats` and `slp validate` summarise and check a log, `slp tail` follows a file, stdin, or a TCP/UDP listener, and `slp bundle` writes a `.slvbundle` that **File → Open** restores with its filter, sort, columns, anchors, and highlight rules. `--save-session` and `--config` exchange the same session JSON the GUI saves. See the [`slp` reference](cli.md) for every flag, the exit codes, and recipes.

## Automatic Column Detection

The first time you open a file (in either mode), Structured Log Viewer builds the column list from the keys it sees in the JSON records:

- Any key named `timestamp`, `time`, `ts`, `@timestamp`, `datetime`, or `created_at` (case-insensitive) is treated as a **timestamp column**. Its values are parsed with the ISO 8601 formats `%FT%T%Ez`, `%F %T%Ez`, `%FT%T`, `%F %T` (fractional digits past microseconds are truncated, and a value with trailing text is not a timestamp) and displayed with the format `%F %H:%M:%S` in the local timezone. A value with no `Z` or offset is read in the local timezone, so it displays as written. Timestamp columns are moved to the front of the table.

  > **Note:** the heuristic is **destructive** for streaming opens. If a key matching the heuristic appears mid-parse, the corresponding column is flipped from `any` to `time` in-place and every row already in the table is back-filled with the parsed `TimeStamp`. The original raw string variant is replaced by the parsed value, so disabling the column's `time` type later (via a saved configuration) does not bring the original textual value back without re-opening the file.

- Columns drawn from a small, stable set of strings (e.g. `service`, `host`, `module`) are auto-promoted to **enumeration columns** as soon as 2 values have been seen, as long as the column holds at most 64 distinct values. Files and streams behave the same, and an end-of-parse sweep catches columns that appear only once. Enum columns are stored compactly as dictionary references and unlock the value-picker filter UI (see [Filtering an enumeration column](#filtering-an-enumeration-column)). A column may be optional: rows without the key, with a `null` or with an empty logfmt value do not count, however many there are. A 1 % tolerance for values that do not fit (numbers, booleans, and text longer than 64 bytes; evaluated after 50 values) governs both promotion and demotion; a column that breaches the budget or outgrows 64 distinct values is demoted to text and stays demoted for the session. At the end of a file the check is stricter: an enumeration column that holds even one text longer than 64 bytes becomes a text column, because values that long are messages and not categories. A log-level column keeps its type.

- The app warns about values that do not match the type of a column only if the type was chosen, by you or by a configuration. The header then has a warning icon, the status bar counts the column, and sorting by it is off. A type that the app detected never causes a warning. **Configuration Diagnostics** still shows the counts for every column.

- An enumeration column whose key matches a known log-level field name becomes a **log-level column** when its values are log levels (`Trace`, `Debug`, `Info`, `Warn`, `Error`, `Fatal`, or a recognised alias). At least one value must be a level, and one of these must hold:

  - At most 1 % of the rows with a value hold another word. A single row with another word is always accepted, also in a short log.
  - At most one distinct value in five is something else. For example, `info`, `warn`, `error`, and `debug` next to `http` is still a log-level column, however many rows say `http`.

  Otherwise the column stays an enumeration column. The check counts all rows loaded so far, so the result does not depend on how the file was read. In a live stream the column can change between the two types as rows arrive, most likely among the first rows. A type you set yourself in the column editor stays.

  A `null` or an empty logfmt value is a missing level and does not count. A number, a boolean, or text longer than 64 bytes is not another word. The 1 % tolerance for enumeration columns above applies to it first, and that tolerance has no exception for a single row. In a file with fewer than 100 rows, one such value turns the whole column into a text column. In a live stream the same can happen during the first 100 rows, and the column then stays a text column.

  Level columns sort by canonical severity rather than alphabetic order, and the filter dialog shows the six canonical levels. The raw bytes stay in the dictionary for display; only sort, filter, and styling use the canonical mapping. Per-column `levelMapping` overrides (see below) let you alias project-specific tags onto canonical levels.

  Recognised **key names** (case-insensitive):

  - Long-form: `level`, `severity`, `loglevel`, `log.level`, `log_level`, `lvl`, `levelname`, `priority`.
  - Short forms (used by compact / embedded loggers): `l`, `lv`, `lev`, `sev`, `s`, `loglvl`.
  - OpenTelemetry / ECS / GCP: `severity_text`, `severity.text`, `severitytext`, `log_severity`, `log.severity`, `logseverity`.
  - Separator variants of `levelname`: `level_name`, `level.name`.
  - Structured-JSON conventions (Serilog `@l`, Datadog @-fields, etc.): `@level`.

  > **Single-letter keys carry false-positive risk.** A `length` or `size` column could match `l` / `s` by name alone. The dictionary-content check is the safety net: a column named `l` whose dictionary holds `red`/`green`/`blue` will not promote.

  Recognised **value aliases** (case-insensitive):

  - `Trace`: `trace`, `trc`, `t`, `finer`, `finest`, `silly`, `verbose`, `vrb`, `v`
  - `Debug`: `debug`, `dbg`, `d`, `fine`
  - `Info`: `info`, `inf`, `i`, `information`, `informational`, `notice`
  - `Warn`: `warn`, `wrn`, `w`, `warning`
  - `Error`: `error`, `err`, `e`, `severe`
  - `Fatal`: `fatal`, `ftl`, `f`, `critical`, `crit`, `emerg`, `emergency`, `panic`, `alert`, `fault`

  > **Why `verbose` / `vrb` / `v` map to `Trace`, not `Debug`.** Serilog and Android treat Verbose as below Debug, and the library has a Trace level.
  >
  > **Numeric levels (Bunyan/Pino `10/20/30/40/50/60`, syslog `0..7`, ...) are *not* built in.** The two conventions disagree, so picking one would silently mis-classify the other. Map them per-column via `levelMapping` (e.g. `[["10","Trace"], ["20","Debug"], ["30","Info"], ["40","Warn"], ["50","Error"], ["60","Fatal"]]`). This only works when the producer emits the value as a JSON string (`"level": "30"`); a numeric JSON value (`"level": 30`) arrives as an integer and never reaches the dictionary.
  >
  > **Mapping unrecognised aliases.** Add a `levelMapping` array to the column in a saved configuration to extend the alias table per-column. Entries are `(alias, canonicalName)` pairs and override the built-in table:
  >
  > ```json
  > {
  >   "header": "severity",
  >   "keys": ["severity"],
  >   "printFormat": "{}",
  >   "type": "level",
  >   "parseFormats": [],
  >   "levelMapping": [["NOTICE", "Info"], ["PANIC", "Fatal"]]
  > }
  > ```
  >
  > **Note:** auto-promotion only happens for columns that are **not** explicitly typed by a loaded [configuration](#configurations). Save a column as `any` to accept values of any kind without warnings; it sorts and filters as text.
  >
  > **Note:** the canonical side must be `Trace`, `Debug`, `Info`, `Warn`, `Error`, or `Fatal`. Anything else (including `Unknown` or typos like `NotARealLevel`) is silently ignored and matching aliases fall through to the built-in table. To suppress an alias entirely, drop it from the data or pin the column type to `enumeration` instead of `level`.

- All other keys become generic columns with the format `{}` (pass-through).

You can persist a customized column layout and filter set via [configurations](#configurations).

## Navigating the Table

- **Sorting**: click a column header to sort ascending, again to flip direction, a third time to clear. The initial load is unsorted (records appear in file order). The same sort is available from four other surfaces, all kept in lock-step:
  - The **Sort** menu has the submenus **Sort Ascending by** and **Sort Descending by**. Each lists the visible columns, and the active sort is checked. **Clear Sort** is below them.
  - The main toolbar carries a **Sort by** button with the same submenus and a plain **Clear Sort** button next to it.
  - **Right-clicking a column header** offers **Sort Ascending by "\<col>"**, **Sort Descending by "\<col>"**, and **Clear Sort**.
  - The status bar shows a **Clear Sort** indicator while a sort is active.
- **Column resizing**: drag the column header dividers. The last column stretches automatically to fill remaining space.
- **Zoom**: **View → Zoom In** (`Ctrl++`) and **View → Zoom Out** (`Ctrl+-`) change the size of the text in the table, in every tab and window. **View → Reset Zoom** (`Ctrl+0`) goes back to the size from the [Preferences](#preferences).
- **Compact Rows**: **View → Compact Rows** is on at first and makes the rows just high enough for the text, so that more of them fit. Uncheck it for higher rows with more space. It applies to every tab and window.
- **Full screen**: **View → Full Screen** (`F11`).
- **Smooth scrolling** is enabled by default (per-pixel) both vertically and horizontally.
- **Alternating row colors** improve readability on dense logs. The table respects the application's light/dark palette.

### Column Management

You can rearrange and hide columns to fit your view:

- **Reorder**: drag a column header sideways to a new position. Filters and the sort indicator track the column to its new index, and the new order is preserved by [configurations](#configurations).
- **Hide a column**: right-click the header and choose **Hide "\<col>"**, or uncheck the column in **View → Manage Columns…**. Hidden columns stay in the model — data, sort, search, and filters keep working — only the header section is hidden.
- **Show a hidden column**: check the column in **View → Manage Columns…**. This stays reachable even when *every* column is hidden (no header section is left to right-click).

Duplicate header names are disambiguated as `header [key]` in the menus so columns sharing a header are still individually addressable.

> Hiding the column the table is currently sorted by clears the sort, since the sort glyph would otherwise live on a hidden section with no way to undo it.

### Selecting and Copying Rows

- Click a row to select it. Hold `Ctrl`/`Shift` to extend the selection.
- **Edit → Copy** (`Ctrl+C`) copies each selected row's raw source text, regardless of input format. A single multi-line record is copied verbatim; multi-row copy escapes `\`, CR, and LF inside each record before joining records with LF.
- **Edit → Copy Cell** copies the text of the current cell only.

Right-click a cell for what you can do with it. The menu also opens with the menu key or `Shift+F10`, at the current row:

- **Copy**, **Copy Cell** and **Show Record Details**.
- **Show Only "\<value>"** and **Hide "\<value>"** filter by the value of the cell, see [Filtering by a value](#filtering-by-a-value).
- **Show Only Newer** and **Show Only Older** hide the rows before or after the time of this row.
- **Anchor** marks the row, see [Anchors](#anchors).

See [Anchors](#anchors) for marking and navigating between specific rows.

### Exporting Filtered Rows

**File → Export Filtered Rows…** writes the currently visible view — the current filter set applied to the current sort order — out to disk in one of four formats. Use it to hand a slice of a log to a colleague, attach a small excerpt to a ticket, or re-ingest a filtered view into another tool.

- **JSON Lines** (`.jsonl`) — one JSON object per row containing every field the row actually carried, not just the visible columns. Booleans are native JSON, integers and doubles are numeric literals (no quotes), and timestamps are ISO 8601 with microsecond precision in UTC (`YYYY-MM-DDTHH:MM:SS.ffffffZ`) so the file round-trips unambiguously through **File → Open…** without depending on the reader's time zone.
- **CSV** (`.csv`) — the currently visible columns only, rendered with the same per-column formatter the table uses. RFC 4180 quoting: cells containing `,`, `"`, or `\n` are wrapped in `"…"` and embedded `"` is doubled. The "Include header row" toggle emits the column headers as the first line.
- **Source snapshot** (`.log`) — the original on-disk bytes for each row, one record per output line, exactly matching what `Ctrl+C` would place on the clipboard. Multi-line records are preserved verbatim. This is the format to pick when you want the raw log excerpt rather than the parsed view.
- **Markdown table** (`.md`) — the currently visible columns as a GitHub-flavoured Markdown table. Cell text has `|` escaped and internal newlines collapsed to spaces so the row layout can't break. Large exports flip a soft warning because Markdown renderers slow down past a few thousand rows.

The dialog:

- Previews the row count before you commit, and switches to "**N of M** rows (selection only)" when *Export selection only* is checked.
- Suggests an extension appropriate to the chosen format and swaps it automatically when you switch formats (any unrecognised extension you typed is preserved).
- Remembers the last format you picked via `QSettings` so the next export defaults to the same output.
- Refuses to start until the destination directory exists; overwriting an existing file requires an explicit confirmation.

Exports run on a worker thread with a deferred-appearance `QProgressDialog` — quick exports never flash a dialog, longer ones show progress and a **Cancel** button. Cancelling is safe: the writer streams into `<destination>.tmp` and atomically renames on success, so a cancelled export leaves neither the destination nor the temp file behind. The same guarantee applies to write failures mid-export.

You can export while a stream runs. The stream pauses when the dialog opens, and the status bar says **Paused for export**. The file gets exactly the rows that the dialog counted. When the export ends, is cancelled or fails, the lines that arrived meanwhile appear in the table. A stream that you paused yourself stays paused. If more lines arrive during the export than the retention cap allows, the oldest of them are lost, and the message about the export says how many.

### Exporting a Session Bundle

**File → Export Session Bundle…** (`Ctrl+Shift+E`) packages every retained source-model row plus the current configuration (columns, filters, sort, anchors + notes, and highlight rules) into one `.slvbundle` file. The scope is always "everything retained": the current filter, sort, and selection do not change which rows are written because that view state is embedded for the recipient.

A v1 bundle is a standard checksummed zstd stream. Its decompressed content is JSON Lines:

1. A compact metadata object: `{"__slv_bundle__":{"formatVersion":1,"rowCount":…,"configuration":{…}}}`.
1. One normalized typed JSON object per retained row. Booleans and numbers remain native JSON values and timestamps use the same normalized UTC representation as JSON Lines export.

All original sources are deliberately flattened into that single JSONL source. Original file paths, source boundaries, raw formatting, parser settings, and original line IDs are discarded. Anchors are remapped to dense flattened row IDs and rebased to the bundle path; moving the bundle before opening it rebases the embedded source and anchors again to the new location. To inspect a bundle outside the app, run `zstd -d bundle.slvbundle -o bundle.jsonl` (or `unzstd`) and use any text or `jq` JSONL workflow.

- The export dialog only asks for a destination path. Encoder knobs (compression level and worker threads) live under an **Advanced options** disclosure that stays collapsed by default; sensible defaults (zstd level 3, worker count matched to the machine's cores up to 8) are used unless you open the section and change them.
- A running stream is paused while the dialog is open and until the bundle is written, and then goes on. Lines that arrive meanwhile are not in the bundle. Reopening the bundle does not start the stream again.
- Export is unavailable while a static or compressed file is still loading.
- A deferred progress dialog reports rows written and supports cancellation. The writer uses a unique sibling staging file, enables the zstd frame checksum, flushes it to disk, and then atomically replaces the destination. Cancellation or failure removes the staging file without changing the destination.

Open a bundle by drag-and-drop or by selecting **All Files (\*.\*)** in **File → Open…**. The bundle reader reads the metadata line and writes the rows to a temporary JSONL file; the normal `FileLineSource` / `ParseFile` (JSON) flow parses the remaining rows. The temporary file is deleted after its mapping closes, including on Windows.

After opening, a bundle is a normal static compressed file (`Source::Kind::File`) whose locator is the physical `.slvbundle` path. Append/replace, Recent Sessions, autosave, and restore behave exactly as for other static files. Embedded configuration applies only when one bundle is opened alone into a fresh session. Mixed opens, appends, explicit configurations, restored autosaves, and later edits keep their existing configuration.

### Inspecting a Record

For per-row drill-down, Structured Log Viewer ships a **Record Details** pane that shows every parsed field plus the raw source record. Open it in any of these ways:

- **Double-click** any row in the table, or press `Enter` on the current row.
- **View → Record Details** (`Ctrl+I`).
- Click the dock back open if you had closed it via its title-bar `X`.

The pane is a Qt dock widget: drag the title bar to snap it to the left, right, or bottom of the window, or drop it outside the window to float it as an independent top-level window. Once visible, the pane follows the table's current row — arrow-key navigation updates it live.

Inside the pane:

- A bold header summarises the row (`Row N` plus the formatted timestamp when a `Time` column exists). `Row N` is the **source-model row** — the underlying record's stable position — and may not match the row number shown in the main table when a sort or filter is active.
- Drag the border between the two columns to give either more room. The field column starts as wide as the longest name, at most 40% of the table; longer names are shortened with “…” and shown whole in a tooltip. A dragged width is kept until the program is closed.
- A two-column **Field / Value** table lists **every configured column** for the record — a complete view that isn't filtered by the main table's reorder, hide, or sort state. Fields are listed in the parser's original column order so the layout stays stable even as you customise the main view. Values are the same formatted output the table cells show, but without single-line compaction so nested objects stay readable. Present-but-empty fields render as a muted em-dash (`—`) so the row still has visual weight; the original empty value is what gets written to the clipboard.
- **Show Raw JSON** reveals the source record, pretty-printed via `QJsonDocument` when it is JSON and shown verbatim otherwise. Multi-line records include their continuations. When the raw bytes are unavailable (for example, after stream eviction), the check box is disabled and labelled *Show Raw JSON (unavailable)*.
- The pane refreshes automatically whenever the pinned record itself changes underneath you: a column rename via the columns manager, an enum-column promotion, or any other `dataChanged` notification covering the pinned row. New rows being appended to a live stream don't trigger a refresh because the pinned record's data is unaffected; the persistent pin keeps tracking the same record across FIFO eviction shifts and falls back to a placeholder if the pinned line is itself evicted.
- **Copy Raw JSON** copies the source record exactly as ingested, including joined continuations. To copy the pretty-printed text instead, select inside the Raw JSON edit and press `Ctrl+C`. The button is disabled when the raw bytes are unavailable.
- **Copy as Key/Value** copies the field table as `header: value` lines. Embedded newlines, tabs, and backslashes inside values are escaped C-style (`\n`, `\r`, `\t`, `\\`) so each field always lands on a single line and the format round-trips unambiguously.
- Inside the Field/Value table, `Ctrl+C` copies the selected cells as tab-separated values. Selection is extended (Ctrl-click to toggle individual cells, Shift-click for a range), matching standard spreadsheet behaviour.
- Right-click a field for **Copy Value**, **Copy Name and Value**, **Show Only "\<value>"** and **Hide "\<value>"**.

To pin a record for side-by-side comparison, click **Open in New Window** inside the pane. That spawns a top-level snapshot window with a frozen copy of the displayed content — you can open as many as you like, and each one survives streaming-mode FIFO eviction, sort, filter, or even a full `File → Open…` reset because its strings are deep-copied at creation. Close each snapshot with the window's normal close button when you're done.

### Jumping to a Line or Timestamp

Two entries in the **Edit** menu let you jump to a specific row without scrolling or searching:

- **Edit → Go to Line…** (`Ctrl+G`) — enter a 1-based row number and land on that row. Line 1 is always the earliest row currently retained by the model; in newest-first display mode it sits at the bottom of the visible list, not the top. Line numbers do **not** always match the source file's line numbers because streaming-mode FIFO eviction may have dropped older rows. The dialog validates the input against the *live* row count, so a value that was in-range while the dialog was open but that has since been evicted is rejected with an "out of range" hint. Filtered-out targets surface a specific "line N is currently filtered out" message rather than a generic "row not visible" fallback. The last-entered value is pre-populated on the next open (cleared on **File → Clear Tab**).

- **Edit → Go to Timestamp…** (`Ctrl+Shift+G`) — enter an absolute or relative time and land on the first row at or after it. Accepted forms:

  - Any format the timestamp column already parses (see [`parseFormats`](#configurations)).
  - ISO 8601 fallbacks (`YYYY-MM-DDTHH:MM:SS` and `YYYY-MM-DD HH:MM:SS`), even for columns whose own list is empty. The seconds may be left out, and a date alone means its midnight.
  - Zoned inputs with an explicit offset (`…+02:00`) or `Z` suffix.
  - Relative shortcuts `-Nh` and `-Nm` (case-insensitive, whitespace-tolerant; also `+Nh` and bare `Nh` — the sign is decorative and always means "N units ago", matching lnav / less).

  Naive inputs (no offset / no `Z`) are interpreted in the **display time zone** — the same zone the table renders — so the string you type matches what you read on screen. Users pasting a raw `Z`-suffixed value from the file get the zoned parser branch and are not double-shifted. When the timestamp column is monotonic in file order (the usual case for a single log source), the search is O(log N); multi-file **Append** opens and rotation flip an internal flag that switches the search to an O(N_visible) proxy walk which picks the chronologically earliest visible match. Overflowing relative shortcuts (`-Nh` beyond `int64_t` microseconds) are rejected rather than wrapped. The last-entered value is pre-populated on the next open (cleared on **File → Clear Tab**).

Both dialogs surface any failure ("no log loaded", "log has no timestamp column", "could not parse timestamp", "no visible row at or after that time") in the status bar and leave the current selection untouched.

## Anchors

Anchors let you mark notable rows with one of eight colours, attach a short freeform note to each, and jump between them with the keyboard. Useful when triaging a long log: pin the request that started the incident, the first error, and the final recovery, then cycle through them with `F8`.

### Marking a row

- Right-click a row → **Anchor**, or open **Anchors → Set Color**, and pick a color. Each entry has the number of the color and what it looks like in the active theme, for example **Color 1 (Red)**. The number is the key that sets it.
- Or press `Ctrl+1` … `Ctrl+8` with one or more rows selected to apply that slot to every selected row.
- The same chord on an already-anchored row re-colours it. Any [note](#anchor-notes) attached to the anchor is preserved across a recolour, so `Ctrl+1..8` is non-destructive.

### Clearing

- Right-click a row → **Anchor** → **Remove**, or `Ctrl+9` on the selection.
- In the [Anchors panel](#anchors-panel), select one or more entries and press `Delete`.
- **Anchors → Clear All Anchors**, or **Clear All** in the Anchors panel.

Removing an anchor also removes its note, so every removal can be undone. For 30 seconds the status bar says how many anchors were removed and offers **Undo**. **Anchors → Undo Remove Anchors** (also the first entry of the **Edit** menu, `Ctrl+Z`) works for longer, and when it is used again it brings back the removal before that. It ends when you add an anchor, open another log in the tab, or close the tab.

### Navigating between anchors

- `F8` (**Anchors → Next Anchor**) jumps to the next anchored row in the current visible order (sort + filter + [newest-first](#newest-lines-first) orientation are honoured).
- `Shift+F8` (**Anchors → Previous Anchor**) jumps to the previous one. Both wrap at the visible bounds.
- Anchors filtered out of the visible table are skipped; the status bar shows an explanation if every anchor is currently filtered.

### Anchor notes

Each anchor carries an optional one-line note — a place to jot down *"first error of the incident"* or *"customer report starts here"* instead of relying on the swatch colour alone to carry meaning.

- Right-click an anchored row → **Anchor** → **Edit Note…** opens a one-line editor pre-populated with the current note. `F4` on the focused anchored row does the same. The `F4` shortcut is guarded against firing while a text editor (inline note editor, search bar, filter dialog) holds focus, so an in-flight edit is never dropped by an accidental key repeat.
- In the [Anchors panel](#anchors-panel) each row has an inline-editable **Note** column: double-click it, or press `F2` anywhere in the entry, to edit; **Enter** commits, **Escape** cancels.
- Notes are one-liners by contract: newlines and tabs are collapsed to spaces and edge whitespace is trimmed on commit, so a multi-line paste still lands as a single tidy line.
- User text is rendered literally throughout — a note like `retry <failed>` or `A & B` shows exactly those characters, not HTML markup.
- The [Record Details](#inspecting-a-record) pane surfaces the note as an italic subline directly under the summary; **Copy as Key/Value** prepends a synthetic `anchor.note: <note>` line to the payload so the annotation travels with the record.
- Hovering any cell in an anchored row shows the note as a tooltip.

### Anchors panel

- **View → Anchors** (`Ctrl+K`) toggles a dock listing every anchored row with its colour swatch, line number (counted from 1), source filename, and inline-editable [note](#anchor-notes) column.
- Double-click an entry's **Anchor** column (or press `Enter`) to jump to it. Double-click the **Note** column, or press `F2`, to start inline editing; **Enter** commits, **Escape** cancels.
- Right-click for **Jump to Anchor**, **Edit Note…**, **Set Color**, **Copy Note** and **Remove**. `Delete` removes the selected entries.
- The header **Clear All** button drops every anchor at once, which can be [undone](#clearing). It is disabled while no anchors exist.
- The panel is a regular Qt dock — drag the title bar to redock it to another edge, or drop it outside the window to float it.

### Anchor colours and themes

The eight slots index into the active theme's `anchorPalette`. A theme that omits the field (or leaves a slot empty) falls back to a built-in palette with eight saturated, hue-distinct entries. The text on such a row is black or white, whichever has more contrast, so it is legible on any colour of a user theme.

The selection hides the colour of an anchored row. So a selected row still shows it as a strip at its first visible cell. The current row also has a frame, because the selection colour alone is hard to see in some themes.

### Persistence

The anchor list — colours *and* notes — is persisted as part of the [configuration](#configurations), so re-opening the same session restores both. Anchors are keyed by `(canonical file path, lineId)`; switching to a different log source loses their resolution even when the configuration is loaded. Anchors saved by earlier builds (pre-note) load cleanly with an empty note, so no schema migration is needed to open an old session.

> Anchors on streamed rows (Stream Mode, network and stdin) last until the stream is closed and are not saved in a session file: line numbers there count from where the stream started, so they would mark other lines after reopening. A [session bundle](#exporting-a-session-bundle) keeps them.
>
> Anchored rows that are FIFO-evicted from a [streaming session](#retention-cap) are dropped from the anchor list automatically — they would otherwise linger in the panel with no resolvable row to point at.

## Highlight rules

Highlight rules let you paint whole rows in a custom foreground / background colour when a per-column condition matches — the "colour every 5xx error crimson" or "grey out `service=cron`" idiom that log analysts reach for on day one. Rules ride along with the [configuration](#configurations), so a saved config brings its highlight scheme with it every time you open a matching log.

### Opening the editor

**Filters → Highlight Rules…** opens a modeless editor: the rule list on the left, an inline form for the selected rule on the right, and top-bar controls for **New**, **Duplicate**, **Delete**, and **Move ↑ / ↓**. A new rule starts with the first color that no other rule uses. It is named after the text it looks for, for example `Contains "timeout"`, until you give it a name of your own. Only one editor exists per window; a second **Highlight Rules…** invocation raises the same instance.

Changes apply while you type, and there is nothing to save in the editor. The rows are matched again a moment after your last change. A rule that is not finished matches nothing, and the editor says what is missing. **Undo Changes** goes back to the rules that the tab had before you edited them in this editor.

### What a rule matches

Each rule targets exactly one column, identified by its stable *key* (not by its current visual position, so [reordering columns](#column-management) never disturbs a rule). The fields are the same as those of the [Filter Editor](#adding-a-filter) and follow the type of the column you pick. A new rule looks for a text in the first column.

- **Match as** is there for a column that is not plain text. It chooses between the kind of the column, such as a number or a list of values, and **Text**, which compares the text of the cell.
- **Text** is matched against the compact single-line rendering of the column. Embedded line breaks are normalized to spaces before matching. Wildcard `*` and `?` match `/` and `\`, and the pattern must match the whole value. **Exactly** with no text highlights empty cells.
- A new **time** rule has no limits. Untick **No start limit** or **No end limit** to set one.

A rule keeps what the log at hand does not have. Its column stays selected and marked *(not in this log)*, and so does a ticked value. Below the fields the editor says what is missing or wrong.

### Colours and text style

Foreground and background are picked from a **16-slot palette** that the active theme ships with (see [Themes](#themes)). Both pickers include an **Inherit** slot that keeps the row using the level-bar's default paint, so you can highlight only the foreground, only the background, or both. Bold and italic checkboxes layer on top.

### Match precedence

- **Rules are ordered.** When several rules match the same row, the *last* matching rule wins. Move a rule down with the ↓ button to give it precedence over earlier ones.
- **Anchors override highlights.** Anchor row background and text colour both win over the highlight rule's, so an anchored row stays visually attached to its swatch. **Bold** and *italic* still come from the highlight rule.

### Inactive rules

A rule whose target column is not present in the currently loaded log (e.g. you loaded a config saved against a different producer) is marked *inactive* in the editor and contributes nothing to painting. The status bar surfaces the count after a config load so you know a saved rule is waiting for its column. As soon as a streaming session discovers the missing key (`AppendKeys`) or the column type flips, the rule re-binds automatically without a manual reload.

### Persistence and scope

Highlight rules belong to the session: they are saved with `File → Save Session…`, and `File → Save Configuration…` does not write them. A session that is never saved keeps its rules only until the window closes.

## Histogram / activity-rate strip

The **Histogram** dock is a bottom-of-window strip that plots the row count over time, stacked and coloured by [canonical log level](#automatic-column-detection). Use it for triage: the spike, the burst of errors, the quiet stretch — all become visible at a glance, and clicking or dragging jumps or filters the table accordingly.

The dock is hidden by default; toggle it from **View → Histogram** (`Ctrl+H`), the primary toolbar's bar-chart icon, or the dock's own close button. Placement, size, and last-shown state are persisted per Qt dock convention so a re-opened window restores the previous layout.

### What the strip shows

- **X axis** — time, using the values of the first `Type::Time` column in the current configuration. The axis covers the whole log, also while a filter hides rows. If there is nothing to draw, the strip says why: no log is open, rows are still read, the log has no rows or no time column, no row matches the filter, or none of the rows has a time.
- **Y axis** — row count per bucket. Bars are stacked segments, one per canonical `LogLevel` (`Trace` / `Debug` / `Info` / `Warn` / `Error` / `Fatal`, plus an "Unknown" segment for rows without a resolvable level). The most severe level is at the bottom, and even a single error in a tall bar stays visible. The colors come from the active [theme](#colors-of-the-charts): errors and warnings are strong, everything else is pale.
- **Bucket size** — the strip auto-picks between `1 s`, `10 s`, `1 min`, `10 min`, `1 h`, and `1 d` based on the observed time range so ~500 buckets always cover the visible span.
- **Details strip** — a single-line readout below the bars. Idle it shows how many rows are counted, how much time a bar covers and the full time range, for example "360 of 5,000 rows, 12 without a time, 10 s per bar". Rows without a time are in no bar; hovering a bar switches it to that bar's time span, total, and per-level counts. Replaces the older `QToolTip` hover popup so the readout stays visible without racing pointer motion.
- **Anchor tick strip** — a thin overlay along the top of the plot area. Each column that contains at least one [anchored](#anchors) row gets a coloured tick per anchor slot present in that bucket, so anchored spikes stand out even after zooming out. The overlay stays hidden when the session has no anchors, so unrelated logs pay no visual cost. Clicking on a tick jumps to the earliest anchored row inside the column (instead of the bucket's first row, which the plain bar-click path uses).

The bars count the rows that the table shows, so they follow every filter. The time axis stays where it is. To see all rows of the log while a filter is on, switch off **Right-click → Count Only Shown Rows**. The choice applies to all windows and is saved for the next launch.

### Zooming the bucket rung

- **`Z`** — zoom in one step (finer bucket, e.g. `1 h` → `10 min`).
- **`Shift+Z`** — zoom out one step.
- **`Ctrl+wheel`** — same effect from the pointer.
- **Right-click → Bucket Size** — picks a size from a list. The one in use is checked.
- **Right-click → Reset Zoom** — returns the rung to the auto-picked size for the current range.

Manual zoom pins the rung until you reset it, so appending new rows in a live stream doesn't secretly change the granularity under you.

### Click to jump, drag to filter

- **Click a bar** — selects the first source-model row whose timestamp falls in the clicked bar and scrolls the table to it. When the strip is narrower than the raw bucket count several buckets fold into one visual column; a click resolves to the first bucket inside that column with a row that the filter shows, so you don't jump into a gap between visible bars. Sort and hidden columns are honoured. When the strip cannot find a row for the bucket (e.g. because retention has already evicted it, or a filter hides every row in that time range) the status bar surfaces `No visible row in the selected bucket.` instead of silently no-oping.
- **Left-drag across bars** — brushes a time range. On mouse release the app installs (or replaces) a `Type::Time` filter on the timestamp column covering the selected span; the filter appears in the **Filters** menu under its time range and can be edited or removed like any other filter. The axis still covers the whole log, so you can drag another range right away.
- **Right-click → Show Only This Time Range** — installs the same filter for the bar under the pointer.
- **`Esc`** during a drag — cancels the brush without installing a filter.
- **Keyboard** — with the focus in the strip, `Left`, `Right`, `Home` and `End` choose a bar, and the line below the bars describes it. `Enter` scrolls the table to its rows, and the Menu key or `Shift+F10` offers **Show Only This Time Range** for it.
- **Filter removal** — deleting the time range in the **Filters** menu (or **Filters → Clear All Filters**) removes it and the strip counts all rows again.

### Streaming behaviour

In [Stream Mode](#stream-mode-live-tail) and [Network Stream Mode](#network-stream-mode-tcp--udp) the strip repaints at the existing ~50 ms batch cadence — a burst of arrivals lands as a single stacked bar without dropping frames. The bucket index is rebuilt from scratch when the FIFO retention cap evicts old rows so the counts never lag the visible table.

## Match overview rail

The **Overview Rail** is a thin vertical strip along the right edge of the log table. It condenses the whole proxy-filtered stream into ~one row of pixels per bucket, so you can see where matches, anchors, and clusters of high-severity rows sit without scrolling.

The rail is on by default; toggle it from **View → Overview Rail** (`Ctrl+Shift+R`) or the toolbar's rail icon. A right-click on the rail offers **Hide Overview Rail**. The preference is application-wide: every tab of every window shows or hides the rail together, including tabs opened after the toggle. It is saved for the next launch.

Width is DPI-fluent (anchored to the system scrollbar extent) and selectable in **Settings → Preferences… → Appearance** as **Narrow**, **Medium** (default), or **Wide**. Medium is about 1.5× the compact Narrow strip; Wide is 2× — useful when stacked severity bands need more room on Hi-DPI displays.

### What the rail shows

- **Level underlay** — every bucket shows the [canonical levels](#automatic-column-detection) of the rows it covers, in the same [colors](#colors-of-the-charts) as the histogram. A wall of red immediately says "errors down there". Errors are always drawn large enough to see, even a single one among many thousands of rows.
- **Match ticks** — while the [Find bar](#searching) is open, the matches of the search are drawn as bright ticks in a narrow lane at the right edge, so the level bars stay visible beside them. Closing the Find bar clears the ticks; reopening it brings them back.
- **Anchor bands** — buckets with any [anchored](#anchors) row show a coloured band in the anchor's slot colour across the rail. When a bucket carries anchors from multiple slots the lowest-index slot wins (deterministic, and rare given the rail's coarse bucketing).
- **Viewport indicator** — a translucent rectangle marks the slice of the stream that is currently visible in the table, so scrolling the table slides the indicator up or down the rail.

The rail is computed off the current proxy chain (post filter, post sort), so it always agrees with what the table would show if you scrolled to that point.

### Click to jump, drag to scroll

- **Click a bucket** — scrolls the table so the first proxy row of that bucket is visible.
- **Left-drag** — scrubs the viewport indicator along the rail, live-updating the table as you drag.
- **Mouse wheel over the rail** — routes to the table's vertical scrollbar, so you can spin through the stream from the rail.

The rail de-duplicates consecutive same-row emissions before calling `LogSessionView::ScrollToProxyRow`, so a fast scrub across a range of pixels that all map to the same proxy row doesn't queue a backlog of identical scroll jumps.

## Searching

Open the Find bar with **Edit → Find** (`Ctrl+F`). It appears as one line above the table, for all tabs of the window, with:

- A text field for the search term
- **Match Case** (`Aa`) — tells upper and lower case apart; without it, `error` also finds `ERROR`
- **Use Regular Expression** (`.*`) — interprets the term as a Qt `QRegularExpression`
- **Use Wildcards** (`*?`) — interprets `*` as any text and `?` as one character, both also for `/` and `\`; the term then has to describe the whole cell
- The number of matches
- **Previous** / **Next** arrows — walk backward or forward from the current selection, as `Shift+Enter` and `Enter` do in the text field
- **X** — closes the bar and returns to the table, as `Esc` does

A term is either a regular expression or has wildcards, so turning one option on turns the other one off.

Search matches any cell in any visible column. Results wrap at the end/beginning of the table.

While you type, or change an option, the first match is selected, starting at the row where the search began. That is the selected row when you open the bar, or the first row in view if none is selected, and then the row of your last **Next**, **Previous** or click in the table. Deleting the text goes back there. In a live tail that follows the newest rows, typing does not move the table.

A found row that is in view stays where it is, and another one lands in the middle. The table scrolls sideways only if the match cannot be seen, and only as far as needed, so the time stays in view where possible. **Next**, **Previous**, `Enter`, `F3` and `Shift+F3` turn **Follow Newest** off, so new rows do not scroll the match away.

While the bar is open, the found text is marked in the cells, and the rows with a match are marked on the [overview rail](#match-overview-rail).

The bar says what it found: `3 of 128` for the current match and the number of all matches, **No matches**, or **Invalid regex**. Hover over **Invalid regex** to see what is wrong with the expression. The arrows can be used only while there are matches.

**Edit → Find Next** (`F3`) and **Edit → Find Previous** (`Shift+F3`) repeat the last search of the tab, also while the bar is closed. Every tab has its own search.

## Filtering

Structured Log Viewer supports two ways to filter rows: a **simple mode** (any number of per-column rules, combined with implicit AND) and an **Advanced mode** (a full boolean expression with `AND` / `OR` / `NOT`, entered as text). Both modes share the same on-disk representation and evaluator — the tree is the source of truth; simple-mode entries are just leaves of an `AND` node.

### Adding a Filter

1. Choose **Filters → Add Filter…** (`Ctrl+L`) to open the **Filter Editor** dialog.
1. Pick the column in the **Column** list. If you opened the dialog from a column, that column is selected.
1. Under **Rows that match**, keep **Show Only**, or choose **Hide** to hide these rows and show the others.
1. Depending on the column type:
   - **Text columns** — pick how to match and enter the text. The choices are *Contains*, which is the default, *Exactly*, *Wildcards* and *Regular Expression*. **Exactly** with no text shows the rows where the cell is empty.
   - **Timestamp columns** — pick a date and time for **From** and **To**. They start with the first and the last time in the table, and **From** cannot be later than **To**. Tick **No start limit** or **No end limit** to leave one side open.
   - **Number columns** — enter **At least**, **At most** or both. An empty field is no limit.
   - **Yes/no columns** — tick **true**, **false** or both.
   - **Enumeration columns** — see [Filtering an enumeration column](#filtering-an-enumeration-column).
1. Click **OK**. While something is missing or wrong, such as a range without limits or an invalid regular expression, the dialog says so and **OK** stays disabled. The active filter is added as an entry in the **Filters** menu, titled with its value (or range, or comma-separated list of enum values). In a number range, a round bracket marks a bound that does not match itself: `latency > 100` is titled `(100, +inf]`, and `latency >= 100` is titled `[100, +inf]`.

Multiple simple-mode filters combine with **AND** — a row shows only if every filter lets it through. To combine conditions with **OR**, or to negate a group of them, switch to the [advanced filter query](#advanced-filter-query-syntax).

### Advanced filter query syntax

**Filters → Advanced Filter…** (`Ctrl+Shift+F`) opens a text editor for boolean filter expressions. Compared to the simple-mode entry that only combines rules with AND, the advanced editor accepts `AND` / `OR` / `NOT` in any nesting, plus a small query language that mirrors what you would type in a Kibana / Grafana / lnav filter box.

- Every keystroke re-parses. The status label beneath the field shows either **Valid query.** (or **Valid query. It is saved as: …** when the pretty-printer normalises the input, e.g. lower-cases `in` to `IN` or trims whitespace), or **Parse error at position N: …** with a caret offset into the text.
- If the log has no column with a name in the query, the label says so and suggests a similar name. You can still click **OK**, because the column may come with later lines. Until then its condition has no effect.
- **OK** is enabled only when the query parses. On accept the expression replaces the current filter tree wholesale. Top-level conditions the simple editor can represent (a per-column rule, or `NOT` with a single one) reappear as individual entries in the Filters menu, so Edit / Remove still work on them; any other structure, such as an `OR`, is listed as **Advanced Condition…** and roundtrips through save/load.
- Leave the field empty to match every row (equivalent to **Filters → Clear All Filters**).
- The same syntax drives `slp --filter` on the command line (see [Companion CLI](#companion-cli)).

**Conditions** — the atoms of a query — pair a column with an operator and a value:

| Operator        | Meaning                                     | Example                                                                      |
| --------------- | ------------------------------------------- | ---------------------------------------------------------------------------- |
| `col:value`     | *Contains* — substring match for strings    | `service:auth`                                                               |
| `col="..."`     | *Exactly* — quoted string, exact match      | `service="auth-service"`                                                     |
| `col~/.../`     | *Regular expression* (PCRE2)                | `msg ~ /err(or)?/`                                                           |
| `col%"..."`     | *Wildcard* (`*` / `?`, whole string)        | `path % "*.log"`                                                             |
| `col=42`        | Numeric equality (bare number, no quotes)   | `latency=42`                                                                 |
| `col>=N`        | Numeric one-sided (`>`, `>=`, `<`, `<=`)    | `latency >= 100`                                                             |
| `col=true`      | Boolean equality                            | `succeeded=false`                                                            |
| `col IN […]`    | Enum multi-select                           | `level IN [Warn, Error]`                                                     |
| `col IN [a..b]` | Range: numeric or ISO timestamp             | `latency IN [10..100]`, `ts IN [2024-01-01T00:00:00Z..2024-02-01T00:00:00Z]` |
| `col >= ISO`    | Time comparison against an ISO-8601 literal | `ts >= 2024-01-02T00:00:00Z`                                                 |

Column names are bare identifiers by default; wrap in double quotes to preserve whitespace (`"span id":"abc def"`). Regex delimiters are literal `/` — no escaping needed inside them apart from `\/`.

String **values are matched case-sensitively** (`:`, `=`, `%`, and `~` alike), the same as the simple-mode filter dialog. Use an inline regex flag to ignore case — `msg ~ /(?i)timeout/`. Keywords, column-name resolution, and enum aliases are case-insensitive. Folded multi-line values are matched through their compact single-line rendering, with line breaks normalized to spaces.

A wildcard matches the whole value. `*` is any sequence and `?` is one character, and both match `/` and `\`. `.` and `+` are literal. An unclosed `[` matches nothing.

Value lists and ranges must carry a payload: `col IN []` and `col IN [..]` are parse errors rather than silently matching everything, as is an inverted range like `latency IN [100..10]`.

**Combining conditions.** Use `AND`, `OR`, `NOT`, `IN` (all case-insensitive) or the symbolic aliases `&&`, `||`, `!` for the connectives. Parentheses group. Adjacent conditions without an explicit operator combine as implicit **AND** — so `service:auth level:error` is shorthand for `service:auth AND level:error`, matching simple-mode behaviour. Precedence is the usual `NOT` > `AND` > `OR`, so `a AND b OR c` parses as `(a AND b) OR c`. The pretty printer canonicalises all four keywords to uppercase in its output.

**Examples.**

```text
service:auth AND level IN [Warn, Error]
(service:auth OR service:db) AND NOT msg:heartbeat
ts >= 2024-01-01T00:00:00Z AND latency > 500
NOT service:auth
```

**Performance.** The evaluator picks between two internal paths per rebuild:

- **Visit path** (default) — walks the tree per row with short-circuit evaluation. Children of `AND` and `OR` are sorted cheap-first at compile time (Boolean < Enum < Time < Numeric < String), so the cheapest rejecting / accepting leaf fires first.
- **Bitset materialisation path** — kicks in when the tree contains an `OR` or a `NOT` and has at least two leaves (a flat `AND` stays on the visit path because short-circuit evaluation strictly dominates). Each unique leaf's accept-set is precomputed into a packed bitset once, then the tree collapses via word-parallel `AND` / `OR` / `NOT`. Wins on OR-heavy queries and regex leaves reused across branches. The heuristic caps memory at 512 MiB; catastrophic bitsets fall back to the visit path automatically.

Both paths run in parallel across rows via TBB. On a 1 M-row fixture, a four-leaf `AND` or an `AND(OR, NOT)` shape lands under ~15 ms on the dev box.

### Filtering an enumeration column

When the **Column** list points at an [enumeration column](#automatic-column-detection), the dialog shows a **Values to match** list instead of a text field:

- The list shows every distinct value seen so far, sorted alphabetically.
- Tick the values to keep — rows whose value is ticked pass the filter.
- A count such as `2 of 5 selected` plus **Select All** / **Clear All** buttons make bulk selection easy.
- **OK** stays disabled until at least one value is ticked.
- A filter that you edit keeps a ticked value that this log does not have. It is listed as *(not in this log)*.

If a column is demoted back to text mid-session, saved enum filters fall back to comparing the row's text value against the saved selection. A saved text filter on a column that later auto-promotes to enum continues to match by text; re-edit it to switch to the value picker.

A filter that names levels (`Info`, `Warn`, …) on a **log-level column** keeps matching by level when more rows turn the column into an enumeration or text column. Every spelling of the level passes, including `levelMapping` aliases such as `NOTICE` and spellings that arrive later. The same holds for `level IN [Error]` in an advanced filter, even if the column was never a log-level column, as long as its key is one of the recognised key names and you did not set its type yourself.

The value list of an enumeration column shows each spelling on its own. If you tick `info` there, `INFO` does not pass while the column is an enumeration. If the column becomes a log-level column, the ticked values stand for their levels.

### Filtering by a value

Right-click a cell in the table, or a field in [Record Details](#inspecting-a-record):

- **Show Only "\<value>"** adds a filter that keeps the rows with this value. It is listed in the **Filters** menu.
- **Hide "\<value>"** hides the rows with this value and keeps all other filters. It is listed in the **Filters** menu as **not \<value>**.

The menu shows long values shortened, but the filter uses the whole value. An empty cell has no such entries, and the time column has **Show Only Newer** and **Show Only Older** instead.

### Editing or Removing a Filter

Each filter entry in the Filters menu has these sub-actions:

- **Enabled** switches the filter off and on again. A filter that is off hides nothing, but stays in the menu and is saved with the session. The advanced editor does not show it.
- **Edit…** re-opens the Filter Editor pre-populated with the current values. **Rows that match** says whether the filter shows only these rows or hides them.
- **Remove** drops just that filter.
- **Filters → Clear All Filters** removes every filter at once.

You can also right-click a column header for the same actions scoped to that column: **Add Filter on "\<col>"…** opens the Filter Editor preselected to the clicked column, and every existing filter targeting the column appears with the same sub-menu.

Columns with one or more filters that are switched on carry a small funnel icon in their header; hovering shows a tooltip listing the filter values. The level column shows the funnel after its name, because it already has an icon. The status bar also displays a **Clear Filters** button while any filter is active.

Filters are live: the table updates immediately when a filter is added, edited, or removed. If the filters hide every row, a notice over the empty table says how many rows are hidden and offers **Clear All Filters** and **Advanced Filter…**.

Conditions that are not a single filter, such as an `OR` of two columns, are listed as **Advanced Condition…**. **Remove Advanced Conditions** removes them and keeps the filters.

## Configurations

A *configuration* captures the current column layout — headers, keys, print format, timestamp parse formats, column type, per-column log-level alias overrides (`levelMapping`), **column order**, **per-column visibility**. A column type is saved only when you chose it in the column editor; a type that the detector found is found again when you open the logs. Configurations are saved as JSON files with a `version` and can be loaded into future sessions to enforce a consistent layout across teammates. A file with an unknown key or another version is rejected, and the message names the file and the key. A *session* adds the **active filter set**, the sort, the current [anchors](#anchors), the highlight rules and the source.

- **File → Save Configuration…** — writes the current column layout to a `.json` file.
- **File → Load Configuration or Session…** — applies a configuration to the current tab, or opens a [session](#sessions-and-recent-sessions). A log that is open there keeps its rows and takes the columns, filters and highlight rules of the configuration. If that replaces filters, highlight rules or anchors, the program asks first. A configuration that you load into an empty tab applies to the log you open there next. A tab that is still reading its log takes no configuration.

`Open…`, drag and drop, and the command line recognize configurations too and treat them the same way. A configuration opened together with logs applies to those logs, in a new tab if the current one has a log. A log that you open gets its own columns, unless the tab has a configuration that you loaded. To use the columns of one log for another, save a configuration and load it.

> Saved filters are validated against the loaded column set on every Load. Filters that no longer match a column (e.g. the key was renamed, or the column type changed in an incompatible way) are dropped and reported in a summary dialog so you can re-create them; the rest are restored as live entries in the **Filters** menu.

## Sessions and Recent Sessions

A *session* stores the configuration, the sort and the source. Opening it opens the source the same way as before:

| Source                      | What opening the session does                                                                       |
| --------------------------- | --------------------------------------------------------------------------------------------------- |
| Files                       | Reads the files again.                                                                              |
| A file from Open Log Stream | Reads the file as it is now, together with its rotated files, and follows it.                       |
| A network stream            | Listens on the same address with the same settings. The table starts empty.                         |
| Standard input              | Nothing. A pipe cannot be opened again, so these sessions save the columns only and are not listed. |

The lines that came over the network are not part of a session. To keep them, use **File → Export Session Bundle…**. For an encrypted stream, the session stores the paths of the certificate and key files, never their content.

- **File → Save Session…** (`Ctrl+S`) writes the current view state and any reusable source to a `.json` file.
- **File → Load Configuration or Session…** auto-detects the file type. A session that names logs or a network stream opens them in a tab of its own if the current one is in use. A configuration and a session of standard input are applied to the current tab.
- **File → Open…**, drag and drop, and the command line also reopen the files of a saved session. They keep the log of the current tab and use a new tab for the session. If the tab shows the same files already, the saved view is applied to it.
- A session file of a network stream does not open a port on its own. The tab shows the address and waits until you press **Start Listening**.
- A session file that names files on another computer (`\\server\share\…`) asks before it opens them.
- **File → Recent Sessions** lists the sessions you opened, the newest first. Click an entry to open it again. The list is bounded by **Settings → Preferences… → Sessions → Number of recent sessions** (default 25); **Clear Recent Sessions** at the bottom of the submenu empties it. A session that is open in a tab returns to the list when you close the tab or quit.

Recent Sessions lists every session whose source can be opened again. Followed files and network streams have an icon and the word *(live)*, for example `app.log (live)` or `TCP 0.0.0.0:5514 (live)`. Each followed file and each address has one entry, which is updated when you open it again. An entry moves to the top when its source opens and when you close the tab or quit.

If the source cannot be opened, because the file is gone, the port is in use or a certificate is missing, the tab keeps its filters and says what is wrong. The entry stays in the list.

Changes to an open session are saved while you work, so a crash loses at most the last two seconds of them. Sessions and windows are kept in the file `sessions-v1.sqlite` in the data folder of the program:

| System  | Folder                                                          |
| ------- | --------------------------------------------------------------- |
| Windows | `%LOCALAPPDATA%\jan-moravec\StructuredLogViewer`                |
| Linux   | `~/.local/share/jan-moravec/StructuredLogViewer`                |
| macOS   | `~/Library/Application Support/jan-moravec/StructuredLogViewer` |

If this file is damaged, the program says so, leaves it as it is, and starts a new one next to it, `sessions-v1-2.sqlite`. If the file cannot be written, for example because the folder is read-only, the program says so and works without saving sessions.

### New Window vs Clear Tab

- **File → New Window** (`Ctrl+Shift+N`) opens a second top-level window with an empty session. The two windows share the same Recent Sessions list and global preferences but each holds its own logs, filters, anchors, and panels. Useful for side-by-side comparison of two sources.
- **File → Clear Tab** resets the current tab to an empty view. It uses the same Save / Discard / Cancel decision as **Close Tab**; **Cancel** leaves the current tab selected. Other tabs in the window are unchanged.

## Tabs

Every window hosts a tab strip for independent investigations. Each tab keeps its own rows, filters, sort, anchors, highlight rules, scroll position, and active work.

The strip is hidden while the window has a single blank tab, as after a fresh start. It appears when you open a source, add a second tab, rename the tab, or make a change that is not saved yet. The start card with the shortcuts is shown until a log is open, so loading a configuration does not hide it.

### Opening and closing tabs

- **File → New Tab** (`Ctrl+T` or `Ctrl+N`) opens an empty tab.
- **File → Rename Tab** (`F2`, or right-click the tab) assigns a custom title. Clear the name to restore automatic naming. Custom titles are saved with the window.
- **File → Close Tab** (`Ctrl+W`) closes the current tab. Closing the last tab uses the same close decision as any other tab and then leaves a blank window. Use **File → Exit** or the close button of the window to close it.
- **File → Open…** puts a log into a new tab if the current tab has one, see [Static Mode](#static-mode-open-files). **File → Add to This Tab…** merges files into the current one.
- A **Recent Sessions** entry opens in a foreground tab, reusing the active tab when it is empty. Files forwarded from the OS or another app instance follow the same empty-tab behavior in the most-recently-focused window.
- Right-click a tab for **Rename Tab**, **Clear Tab**, **Copy Path**, **Open Containing Folder**, **Close**, **Close Others** and **Close Tabs to the Right**. The path and the folder are available for files only. When several tabs close, you are asked about each one that needs it, and **Cancel** keeps that tab and the ones after it.
- Right-click the empty part of the tab strip for **New Tab**.
- Drag tabs to reorder them. Files dropped on the window open in a new tab, or join the current log if you drop them on **Add to This Log**.

### Switching tabs

- `Ctrl+Tab` and `Ctrl+Shift+Tab` cycle forward / backward through tabs. `Ctrl+PgDown` / `Ctrl+PgUp` mirror the same actions on keyboards where the Ctrl+Tab combo is easier to reach.
- Every source type is available in every tab: static files, multi-file merges, compressed archives, session bundles, live-tail files, standard input, and TCP / UDP network streams can all run concurrently. Live-tail and network tabs keep ingesting in the background; you can leave a tail streaming while you triage a static file next to it.
- The window title, status bar, docks, and menus follow the selected tab. Unselected tabs keep their own progress and cancellation controls.
- The Highlight Rules editor stays open and shows the rules of the tab you switch to. Columns Manager and Diagnostics close on a tab switch instead of following the new tab. An open filter editor stays, and its filter goes to the tab it was opened from, which its title names. It closes when that tab closes or gets new content.

### Tab labels and indicators

- While a source is bound, the tab uses the same automatic name as **File → Recent Sessions**: a file basename, `name + N more` for multi-file opens, or the stdin / network locator. Empty tabs with no saved name read `Untitled`. A restored tab of standard input keeps the name it had. Right-click a tab and choose **Rename Tab**, use **File → Rename Tab**, or press `F2` to assign a custom title. Clear the name to restore automatic naming. Accepting the name unchanged changes nothing. Custom titles are saved with the window. Long labels may elide visually; the tooltip keeps the full source, operation, unsaved-change, and parse-error text.
- Each tab includes a localized operation word so status is not colour-only: Idle, Live, Decompressing, Exporting, Parsing, Waiting, Paused, Listening, Disconnected, or Failed. A glyph may prefix the label (`▶`, `↻`, `⇧`, `…`, `⧖`, `⏸`, `○`, `∅`, `⚠`) but is never the only representation. A saved or restored tab says Failed if its log could not be opened. Close the message above the table to clear it.
- The label ends with `●` for unsaved session changes. A tab with parse errors has a warning icon.

### Closing tabs safely

Close Tab, Close Window, quit, **Clear Tab**, and a destructive file replace share one decision model:

- A clean tab closes or resets silently.
- A dirty tab whose source can be opened again — files, a followed file, or a network stream — autosaves silently. The saved session is used for Recent Sessions and the next launch. If saving fails, the program asks whether to close the tab anyway.
- Any other dirty tab — untitled, stdin, or any tab while sessions cannot be saved — asks **Save** / **Discard** / **Cancel**. The prompt names the tab. **Save** writes a session JSON (columns, filters, highlights, and the source). It does not include the lines of a stream. For a stdin tab, **Save** writes the columns only. Session Bundle export stays on **File → Export Session Bundle…**; it is not a close-prompt option.
- **Cancel** leaves workers running. On Close Window or quit, **Cancel** aborts the whole operation, including later tabs that were not prompted yet.
- After **Save** or **Discard**, that tab's workers are cancelled and drained. Sibling tabs keep their work.
- A failed **Save** keeps the tab open with an actionable error.

### Multi-window and restoration

- **File → New Window** (`Ctrl+Shift+N`) opens another window with its own ordered tab strip.
- On the next launch, the application restores the windows with their size and place, their tabs in order, and the selected tab. Windows and tabs are saved while you work, so they also come back after a crash, with the filters, sort, anchors, highlight rules and columns they had at most two seconds before. A window that you closed while others stayed open does not come back.
- If the program ends while it restores the windows, the next launch starts without them and says so, so that a log that crashes the program cannot do it again at every launch. The sessions of those windows are in Recent Sessions. The same happens to them, without the message, when restoring is turned off or the command line names files. These entries stay, even beyond the number of recent sessions, until you open them or clear the list.
- Every running copy of the program saves its sessions, but only the first one saves and restores windows.
- File-backed sessions reopen from their saved session when the files are still available.
- A tab that follows a file with **File → Open Log Stream…** follows it again, with the filters, sort and highlight rules it had, even if the tail was stopped before you quit. The file is read again as it is now: if it was rotated in between, its rotated files are loaded first, and lines that are in none of these files are gone. If the file no longer exists, the tab reports that and stays empty, and the next launch tries again.
- A tab with a network stream listens on its address again at once, with the filters, sort and highlight rules it had. The table starts empty. If you turn off **Settings → Preferences… → Sessions → Listen again at start**, the tab waits until you press **Start Listening**. A tab whose session file you never started also waits.
- A stdin tab restores as an empty tab that keeps its last automatic name. Relaunch with `-` or `--stdin` to attach standard input again.
- A tab that fails to reopen does not stop restoration of the remaining tabs or windows.

## Themes

Structured Log Viewer ships a built-in theme catalogue covering both Light and Dark variants, plus high-contrast triage skins. The active theme drives the palette, optional Qt style override, fonts, level row tints (subtle by default; loud when **High contrast levels** is on), the level column icon-pill (when **Show level icons** is on), the eight [anchor](#anchors) swatches, and the sixteen-slot [highlight rules](#highlight-rules) palette.

Switch themes via **Settings → Preferences…** → **Appearance** → **Theme**:

- **Auto (follow system)** — picks a Light or Dark theme to match the OS palette and re-resolves on the fly when the OS flips. This is the default.
- Any built-in theme by name — pins the theme regardless of OS scheme.
- Any user theme — `*.json` files dropped into `<AppData>/themes/` (button **Open Themes Folder** reveals the directory in your OS file manager). User files **shadow built-ins of the same name**, so you can override a built-in by saving a file with a matching `name` field.

Three buttons below the list manage user themes:

- **Open Themes Folder** opens `<AppData>/themes/` so you can edit JSON files directly.
- **Duplicate Active Theme** copies the currently resolved theme into `<AppData>/themes/<name>-copy.json` and opens the folder so you can edit it.
- **Reload Themes** re-scans the built-in catalogue and the user folder, then re-applies the active selection. Use after editing a JSON file outside the app.

A theme can name a font for the whole program (`fontFamily` and `fontSize` in its `app` block). Logs use that font too, as long as **Log font** in [Preferences](#preferences) is on **Default**. The built-in themes name no font, so with them logs are shown in Roboto Mono, which comes with the program.

Two adjacent toggles tune how the active theme is rendered:

- **Show level icons** — when on (default) the [level column](#automatic-column-detection) renders a themed glyph inside a coloured pill instead of the raw level text. The raw text is preserved for **Copy** and **Find** searches. Disabled if the active theme omits the optional `levelColumnOverride` block; every built-in supplies it.
- **High contrast levels** — swaps the subtle per-level row colours for the theme's loud `levelsHighContrast` palette. Useful for triage screens where Warn / Error / Fatal rows need to jump out. Disabled if the active theme omits the `levelsHighContrast` block; every built-in supplies it.

### Colors of the charts

The [histogram](#histogram--activity-rate-strip) and the [overview rail](#match-overview-rail) need stronger colors than the rows, because their marks are small. A theme can set them with the optional `chart` field of a level, in `levels` and in `levelsHighContrast`:

```json
"levels": {
  "Fatal": { "foreground": "#FFD6D6", "background": "#4C1D1D", "bold": true, "chart": "#FF3333" }
}
```

Without it, Warn, Error and Fatal use the text color of the level, made lighter or darker if it is too close to the background of the table. Trace, Debug and Info use a pale gray made from `placeholderText`, so that they stay behind the errors.

A version of the program that does not know `chart` refuses the whole theme file. Leave the field out of a theme that older versions have to read.

### Contrast of a theme

The built-in themes reach these contrast ratios, measured as in WCAG. They are a good aim for your own theme too:

| Text                                                        | On                          | At least |
| ----------------------------------------------------------- | --------------------------- | -------- |
| Muted text (`placeholderText`)                              | Window and table background | 4.5      |
| Debug, Info, Warn, Error and Fatal, also with high contrast | Background of the row       | 4.5      |
| Trace, which is meant to step back                          | Background of the row       | 3.0      |
| Text of anchored and highlighted rows                       | Color of the row            | 4.5      |
| Selected text                                               | Selection background        | 4.5      |
| Text of buttons, windows and tooltips                       | Their background            | 4.5      |
| Links, which the program colors itself                      | Window and table background | 4.5      |
| Level icons (`pillForeground`)                              | Their pill                  | 3.0      |
| Bars and marks of Warn, Error and Fatal in the charts       | Table background            | 3.0      |
| Bars and marks of Warn in the charts, for color blindness   | Those of Error              | 1.25     |

## Preferences

Open **Settings → Preferences…** to change application-wide settings. The list on the left has four pages. While the program runs, the dialog opens on the page that you used last.

**Appearance** — previewed live; reverted on Cancel.

- **Theme** — see [Themes](#themes) above. Your own themes are marked *(your theme)*. With **Auto**, a line below the list says which theme is used.
- **Log font** — the font of the log table, of the values and the raw record in Record Details, and of the fields for expressions and queries. Menus and dialogs keep the font of the system.
  - **Default** is Roboto Mono, or the font of the theme if it names one. The entry says which.
  - **Same as Menus** uses the font of the menus. Messages take less room in it, but letters such as `l`, `I` and `1` can look alike.
  - The fixed-width fonts of your system follow. **Show all fonts** adds the others. If a font that you chose is not installed any more, logs use Roboto Mono until it is back.
- **Size** — 6 to 32 pt. **Automatic** is the size of the menus. Rows and columns grow with the font.
- **Show level icons** — render themed glyphs in the level column instead of the raw level text.
- **High contrast levels** — use the theme's loud row tints for Warn / Error / Fatal.
- **Overview rail width** — pick the width preset for the [Overview Rail](#match-overview-rail): *Narrow*, *Medium* (default), or *Wide*. All three scale with the system scrollbar / DPI.

**Streaming** — applied on **OK**.

- **Lines to keep** — the cap on how many lines [Stream Mode](#retention-cap) keeps in memory (range 1 000 .. 1 000 000, default 10 000).
- **Show newest lines first** — orient new stream lines at the top of the table instead of the bottom (see [Newest lines first](#newest-lines-first)).

**Files** — applied on **OK**.

- **Show newest lines first** — display files opened in static mode (`File → Open…`, drag & drop) with the last line at the top and the first line at the bottom. The flag is independent of the one on the Streaming page, so you can keep static files oldest-first while streaming sessions are newest-first (or the other way around). Alternating row colours are disabled while this is enabled, for the same reason as in Stream Mode.

**Sessions** — applied on **OK**.

- **Restore the last session at start** — when on, the windows and tabs of the last run [come back](#multi-window-and-restoration) at startup. Skipped for command-line files, `-` / `--stdin`, and new-instance launches.
- **Listen again at start** — when on, which is the default, the restored tabs of network streams listen on their addresses again at once. When off, they come back with a **Start Listening** button. Needs **Restore the last session at start**.
- **Number of recent sessions** — cap on how many entries appear in **File → Recent Sessions**. Older entries go as new ones are added. A session that a tab or a saved window has stays saved.

Changes apply to every tab of every open window. Click **OK** to keep them (stored via `QSettings` under the organization `jan-moravec` / application `StructuredLogViewer`), or **Cancel** to return to the values from before you opened the dialog. The previous configuration is automatically restored the next time you launch the application.

Preferences can be changed while a stream runs, and apply to it at once. A smaller number of **Lines to keep** drops the oldest rows right away. Only a running export delays that until it has finished.

## Keyboard Shortcuts

| Action                        | Shortcut                       |
| ----------------------------- | ------------------------------ |
| New tab                       | `Ctrl+T` / `Ctrl+N`            |
| Rename tab                    | `F2`                           |
| Close tab                     | `Ctrl+W`                       |
| Next tab                      | `Ctrl+Tab` / `Ctrl+PgDown`     |
| Previous tab                  | `Ctrl+Shift+Tab` / `Ctrl+PgUp` |
| New window                    | `Ctrl+Shift+N`                 |
| Open file(s)                  | `Ctrl+O`                       |
| Open log stream               | `Ctrl+Shift+O`                 |
| Open network stream           | `Ctrl+Shift+L`                 |
| Save session                  | `Ctrl+S` / `Ctrl+Shift+S`      |
| Export filtered rows          | `Ctrl+E`                       |
| Export session bundle         | `Ctrl+Shift+E`                 |
| Find                          | `Ctrl+F`                       |
| Find next match               | `F3`                           |
| Find previous match           | `Shift+F3`                     |
| Show Record Details of a row  | `Enter` (in the table)         |
| Undo removing anchors         | `Ctrl+Z`                       |
| Go to Line                    | `Ctrl+G`                       |
| Go to Timestamp               | `Ctrl+Shift+G`                 |
| Copy selected rows            | `Ctrl+C`                       |
| Select all rows               | `Ctrl+A`                       |
| Add filter                    | `Ctrl+L`                       |
| Advanced filter               | `Ctrl+Shift+F`                 |
| Toggle Record Details pane    | `Ctrl+I`                       |
| Toggle Anchors panel          | `Ctrl+K`                       |
| Toggle Histogram panel        | `Ctrl+H`                       |
| Toggle Overview Rail          | `Ctrl+Shift+R`                 |
| Zoom in                       | `Ctrl++` / `Ctrl+=`            |
| Zoom out                      | `Ctrl+-`                       |
| Reset zoom                    | `Ctrl+0`                       |
| Full screen                   | `F11`                          |
| Anchor selection (color 1..8) | `Ctrl+1` … `Ctrl+8`            |
| Remove anchor from selection  | `Ctrl+9`                       |
| Remove selected anchors       | `Delete` (Anchors panel)       |
| Jump to next anchor           | `F8`                           |
| Jump to previous anchor       | `Shift+F8`                     |
| Edit anchor note              | `F4`, or `F2` in the panel     |
| Choose a bar (Histogram)      | `Left` / `Right`, `Home`/`End` |
| Go to its rows (Histogram)    | `Enter`                        |
| Pause / Resume stream         | `Ctrl+Shift+P`                 |
| Toggle Follow Newest          | `Ctrl+Shift+T`                 |
| Stop stream                   | `Ctrl+Shift+X`                 |
| Next part of the window       | `F6`                           |
| Previous part of the window   | `Shift+F6`                     |
| Open the right-click menu     | Menu key / `Shift+F10`         |
| Preferences                   | `Ctrl+,`                       |
| Show keyboard shortcuts       | `Ctrl+/`                       |
| Documentation                 | `F1`                           |
| Exit                          | `Ctrl+Q`                       |

`F6` goes from one part of the window to the next: the tabs, the find bar, the table, each open panel, and the toolbar. Parts that are hidden are skipped, and so is a panel behind another one. `Tab` leads from the table to the next control, and the arrow keys move inside the table.

A panel that you open with its shortcut gets the focus, so you can use it right away. When you close it, the focus returns to the table.

**Help → Keyboard Shortcuts** lists all shortcuts in the program, and **Help → Documentation** (`F1`) opens this guide.

On Windows and Linux, the menus and their entries can also be opened with `Alt` and the underlined letters, for example `Alt+F`, `O` for **File → Open…**.

## Troubleshooting

### "Could not open …"

A strip above the table names the file that could not be opened and why. **The format was not recognized** means that the file is not JSON Lines, logfmt, CSV or a regex template with auto-detection, or that no line of it could be parsed. JSON Lines must start with `{`; logfmt needs a bare `key=` token; CSV needs a two-or-more-cell header followed by a row of the same width; a built-in or user regex template must match at least two sampled non-blank lines. **Regex Templates…** on the strip adds a template for another format, and **Open Another File…** picks a different file. Unsaved custom patterns are available only through Network Stream.

### Timestamps show as raw strings

Your timestamp key is not named `timestamp`, `time`, or `t`, or its format is not ISO 8601. Save a configuration, open it in a text editor, and add your column's key to the `keys` array of the timestamp column. You can also add additional patterns to `parseFormats` (e.g. `"%Y-%m-%d %H:%M:%S.%f"`). Reload the configuration and re-open the log.

### Timezone-related errors on first launch

On startup the application loads the IANA timezone database from a `tzdata/` folder shipped alongside the executable (or inside `Contents/Resources/tzdata` on macOS). If this folder is missing, a dialog reports the error and the application exits. Re-installing from the official release archive should resolve it.
