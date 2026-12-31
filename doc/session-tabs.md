# Session tabs

This note describes how a window with several tabs owns its sessions, connects
its docks and menus to the selected one, loads and exports logs, and closes tabs.
`MainWindow` creates the parts of a window and connects them. The models and the
workers of a tab belong to its `LogSession`.

## Tab ownership

`SessionTabs` is the tab widget of a window. Each page is a `LogSessionView`, and
each view shows the `LogSession` of its tab. `SessionTabs` owns both. A session
has a `SessionInstanceId`, which names it while the program runs. It is not the
id under which the session is saved.

No other class keeps a list of the tabs or a pointer to the selected session for
longer than it is selected. `ActiveSession` and `ActiveView` give the selected
tab, and `Sessions` gives all of them.

A window always has at least one tab. The tab bar is hidden while the only tab is
empty.

`tabAdded` is emitted for a new tab before it is selected, and `tabRemoving`
before a session is destroyed.

## Tab-switch ordering

1. `SessionTabs` restores the focus of the new tab and emits `activeTabChanged`.
1. `MainWindow::BindParts` calls `Bind` on every part that shows the selected
   tab: the status bar, the docks, the menus and the dialogs. Each part drops its
   connections to the old session and shows the state of the new one.
1. The window updates its title and actions.
1. It shows the messages that arrived while the tab was in the background.

Tab switching does not reset models, reload sources, or rebuild
`LogFilterModel` accepted-row maps. Hidden docks subscribe to the new sources
but defer full model walks until they are shown.

## Shared-dock binding

Shared docks (`Histogram`, `Anchors`, `Parse errors`, `Record details`) and the
find bar borrow the selected session. `Bind` on a live same-session context is a no-op.
A changed binding saves outgoing per-session widget state, swaps borrowed
pointers, and restores incoming state.

Histogram rebuild is deferred while the dock is hidden (`HistogramModel::BindSources(..., deferRebuild=true)`). `PumpDeferredBind()` completes the walk on the next show.
The anchors dock skips tree population while buried.

Immediate-apply dialogs (Columns Manager, Diagnostics) close on tab switch.
A filter editor stays open. It submits to the session it was opened for, and
closes when that session's model is reset.
Highlight Rules keeps a per-session draft: the shared editor captures the
outgoing buffer and restores the incoming draft without committing rules.

## Loading and exporting

Every `LogSession` owns a `SessionLoader` and a `SessionExporter`. Their workers
report back to them, so a result always reaches the session it belongs to,
selected or not. The window calls them and shows what they report.

The loader opens files one after the other:

1. A worker opens the file and unpacks it if necessary.
1. The model parses it.
1. The next waiting file follows, or a live tail if the files were the rotated
   part of one.
1. At the end the loader applies a saved sort, saves the session and reports the
   files that could not be opened.

A file that fails or is cancelled does not stop the ones after it.
`ResetForNewSource` is the only function that empties a session for another
source. It stops both workers first, because they use the rows.

An export reads the table on a worker thread without a lock. A live tail must
not add rows meanwhile, so the exporter keeps a `StreamPauseScope` until its
worker has ended, and `ExportActions` keeps one while its dialog is open:

1. The scope calls `QtStreamingLogSink::Hold`. Batches that have already arrived
   go into the table, and later ones wait in the buffer of the sink.
1. The parser goes on. It only adds lines and keys, which have locks of their
   own.
1. When the last scope ends, the sink hands over what waited. A pause of the user
   stays, and a stream that ended meanwhile is finished now.

A new row limit also waits for that. Stopping the stream or opening something
else cancels the export first.

Status messages, errors and warnings of a tab that is not selected are kept in
its session. `MainWindow::ShowPendingMessages` shows them when the tab is
selected.

`ProgressPresenter` follows all loaders and exporters of the window. A tab with
a running operation shows a strip with a Cancel button and its rows are
disabled. The selected tab also gets a dialog if the operation takes longer than
a moment.

## Session state and shell controls

`LogSession` follows its own model. It takes over the line and error counts, the
source status and a rotation, and it adapts the filter when a column arrives or
moves. This works the same in every tab, selected or not.

The parts of a window change a session only through its functions, and never
because of a model signal. They follow the signals of the session and show the
new state:

- `presentationChanged` for the title of the tab, the toolbar and the status bar
- `errorsReported` for the parse errors dock
- `statusMessage` for the status bar
- `failed` for a message box
- `configurationApplied` for the column widths and the highlight rules dialog
- `filtersChanged` for the Filters menu and the filter icons in the header
- `findMatchesOutdated` for the find bar
- `rotationFlashChanged` for the status bar
- `firstLiveRowsArrived` for the column widths

A part of the selected tab connects them in `Bind`. What every tab needs, such as
messages and column widths, is connected when the tab is added.

Pause, Follow Newest and the configuration actions exist once per window.
`StreamControls` and `MainWindow::UpdateActions` derive them from the selected
session. No code switches them on or off directly.

## Where an open goes

`SessionOpener` picks the tab. An open never takes the log of a tab away: **Open…**
and a drop use the selected tab if it has no log (`HasNoLogToKeep`) and a new one
otherwise. **Add to This Tab…** and a drop on "Add to This Log" merge into the
selected tab, unless it cannot take more files (`TakesMoreFiles`). A network
stream, a followed file and a session are different sources, so they get a tab of
their own if the selected one is in use.

## Close ordering

`SessionArchive::PrepareClose` decides what happens to a session for Close Tab,
Close Window, quit, Clear Tab, **Open in Separate Tabs**, and an open that puts a session
or a configuration with logs into a tab without rows:

1. If the Highlight Rules editor is bound to the closing session, capture its
   buffer into that session's draft.
1. Classify with `LogSession::CloseDecision()` (`Silent`, `Autosave`, or
   `Prompt`).
1. `Silent` proceeds. `Autosave` saves that session without activating it;
   if that fails, the user decides whether to close it anyway. `Prompt` offers
   Save / Discard / Cancel (no Session Bundle export). Cancel leaves workers
   running.
1. After Save or Discard, `SessionTabs::RemoveTab` announces the tab with
   `tabRemoving` and takes it out. Then it cancels the workers of the session,
   waits for them and destroys the models. The other tabs are not affected.
1. Closing the last tab uses the same decision model and then resets the tab in
   place, as Clear Tab does. The window stays open.

## Saved sessions

`SessionStore` keeps the saved sessions, the Recent Sessions list and the windows
in one SQLite database, which `SessionDatabase` opens. Every change is one
transaction, so a crash leaves the last complete state. There are no other locks
and no files to clean up.

A session stays in the database while Recent Sessions lists it, a saved window has
it, or an open tab holds its `SavedSession`. Every transaction ends by deleting
the others. So removing an entry or clearing the list only takes sessions off the
list, and a save writes a session again if another copy of the program removed it.

A tab that opens a saved session holds it. A second tab that opens the same one
gets an entry of its own when it is saved.

## Windows and quit

`Application` creates every main window and owns what the windows share. It has
one function for each way that a program begins or ends:

- `Start` opens what the command line names, or brings the saved windows back.
- `OpenFiles` opens files from another launch or from the operating system. They
  go to the active window, or else to any open one, in an empty tab.
- `SaveAndCloseWindows` saves everything for the next start and closes the
  windows.

While the program runs, a change starts a timer of two seconds. When it fires,
one transaction writes the changed sessions and then the windows. Further changes
do not restart it. Only the first instance writes and restores windows.

The store records that a restore runs before the first window opens, and clears
that once no restored tab loads any more. A start that finds it still set does not
restore, but lists the sessions of those windows.

`WindowRegistry` keeps the open windows for `Application`. A closed window
reports its tabs and is then destroyed. The registry keeps the reported tabs only
while no other window is open, so a quit that closes all windows restores all of
them, and a window that was closed on its own does not come back.

## Opening a session again

`loglib::CanReopen` is the one place that says whether a source can be opened
again: a file, a followed file or a network stream, but not standard input. The
Recent Sessions list, the close decision and the restart all ask it.

`loglib::SourceDescriptor` says everything that this needs. `follow` tells a
followed file from one that is read once, and `listener` has the settings of a
network stream. Certificates and keys are named by their paths.
`DescribeListener` and `ListenerConfigOf` translate between it and the choices of
the dialog.

`SessionLoader::OpenSession` applies the view first and then opens the source,
whether the session comes from a file, Recent Sessions or the last run. A source that
cannot be opened stays in the session, so opening it again tries again. For a
network stream, `LogSession::CanStartListening` then shows a strip above the
table with the reason. The same strip appears while `askBeforeStart` is set.
`SessionOpener::AskBeforeListening` sets it for every session file that the user
opens, because a file must not open a port on its own.

A live source has no end at which it could be saved. `SessionLoader` saves the
session as soon as the source is open. `logapp::LiveKeyOf` identifies the source,
and a new session of it takes over the entry that no tab holds.

## Preferences and prompts

All windows get the same `WindowServices`, and a window passes the
`SessionServices` in it to its sessions. A session is complete after its
constructor, and a view takes the theme from its session. Sessions and views
listen to `AppSettings` themselves, so a changed preference reaches every tab of
every window, selected or not. Nothing has to walk over the tabs.

A window shows messages, asks questions and lets the user choose files only
through `UserPrompts`.
