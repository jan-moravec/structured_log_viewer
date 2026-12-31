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

## Who owns the state of a tab

| Part              | What it keeps                                                                                                                             | Owner            |
| ----------------- | ----------------------------------------------------------------------------------------------------------------------------------------- | ---------------- |
| `LogSession`      | The models, the view (filters, sort, highlight rules, anchors), the unsaved changes, the name the user gave the tab and the saved session | `SessionTabs`    |
| `SessionSource`   | What is open and in which state                                                                                                           | `SessionLoader`  |
| `SessionLoader`   | The files that wait, the files that could not be opened, why listening failed, and the offer of separate tabs                             | `LogSession`     |
| `SessionFilters`  | The filters of the menu and the advanced expression                                                                                       | `LogSession`     |
| `ParseErrorModel` | The parse errors, as a list model with a limit                                                                                            | `LogSession`     |
| `FindMatches`     | The last search and its matches                                                                                                           | `LogSession`     |
| `TabUiState`      | What the docks remember, such as the bucket size of the histogram                                                                         | `LogSessionView` |
| `TabNotices`      | The messages for tabs that are not selected                                                                                               | `SessionTabs`    |

A source is in exactly one `SourceState`:

| State      | Meaning                                                        |
| ---------- | -------------------------------------------------------------- |
| `None`     | Nothing is described                                           |
| `Named`    | A configuration or a saved tab names a source that is not open |
| `Loading`  | Files are being opened or parsed                               |
| `Live`     | A stream runs                                                  |
| `Finished` | Everything is read, or the stream ended                        |

`LogSession::Source` returns it as a constant, so only the loader can change it.
It emits `changed` once, after all of its values are set. Whether a live source is
available right now is a separate flag, `IsWaiting`, because a stream goes on
while its file is gone.

The name of a tab and what it says it is doing follow from this state. The free
functions `LabelsOf` and `DescribeSession` work them out.

## Selecting a tab

1. `SessionTabs` restores the focus of the new tab and emits `activeTabChanged`.
1. `MainWindow::BindParts` calls `Bind` on every part that shows the selected
   tab. Each part drops its connections to the old session and shows the state of
   the new one.
1. The window updates its title and actions.
1. It shows the messages that `TabNotices` kept for the tab.

Nothing is saved or restored on the way. A dock writes a choice into the
`TabUiState` of the view when the user makes it, and reads it when it binds.
Selecting a tab does not reset models, read sources again or filter again. The
histogram counts its rows only when it is shown.

The column dialogs close when another tab is selected. A filter editor stays
open, submits to the session it was opened for, and closes when the model of that
session is reset. The highlight rules editor stays open too and shows the rules of
the selected tab. It passes every change to the session at once. The session
matches the rows again after a short pause.

## Following a session

`LogSession` follows its own model, so its counts and filters are right in a tab
that is not selected. The parts of a window change a session only through its
functions, and never because of a model signal. They follow signals and show the
new state:

- `presentationChanged` for the title of the tab, the toolbar and the status bar
- `errorsReported` for the parse errors dock
- `statusMessage` for the status bar
- `failed` for a message box
- `configurationApplied` for the column widths and the highlight rules editor
- `SessionFilters::changed` for the Filters menu and the filter icons
- `FindMatches::outdated` for the find bar
- `firstLiveRowsArrived` for the column widths
- `SessionLoader::openFailuresChanged` and `mergedLogsChanged` for the lines above
  the table

A part of the selected tab connects them in `Bind`. What every tab needs, such as
messages and column widths, is connected when the tab is added.

Pause, Follow Newest and the configuration actions exist once per window.
`StreamControls` and `MainWindow::UpdateActions` derive them from the selected
tab. No code switches them on or off directly.

## Loading and exporting

Every `LogSession` owns a `SessionLoader` and a `SessionExporter`. Their workers
report back to them, so a result always reaches the session it belongs to,
selected or not.

The loader opens files one after the other: a worker opens and unpacks a file,
then the model parses it. A file that fails or is cancelled does not stop the
ones after it. At the end the loader applies a saved sort, saves the session and
reports the files that could not be opened. `ResetForNewSource` empties a session
for another source. It stops both workers first, because they use the rows.

An export reads the table on a worker thread without a lock, so a live tail must
not add rows meanwhile. The exporter keeps a `StreamPauseScope` until its worker
has ended, and `ExportActions` keeps one while its dialog is open. Rows that
arrive wait in the sink, and a new row limit waits too. Stopping the stream or
opening something else cancels the export first.

`ProgressPresenter` follows all loaders and exporters of the window. A tab with a
running operation shows a strip with a Cancel button and its rows are disabled.
The selected tab also gets a dialog if the operation takes longer than a moment.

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
in one SQLite database. Every change is one transaction, so a crash leaves the
last complete state.

A session stays in the database while Recent Sessions lists it, a saved window has
it, or an open tab holds its `SavedSession`. Every transaction deletes the others,
and a save writes a session again if another copy of the program removed it. A
second tab that opens the same saved session gets an entry of its own when it is
saved.

## Windows and quit

`Application` creates every main window and owns what the windows share. `Start`
opens what the command line names or brings the saved windows back, `OpenFiles`
takes files from another launch or the operating system, and
`SaveAndCloseWindows` saves everything for the next start.

A change starts a timer of two seconds. When it fires, one transaction writes the
changed sessions and then the windows. Only the first instance writes and restores
windows. The store records that a restore runs, and a start that still finds that
record lists the sessions of those windows instead of restoring them.

`WindowRegistry` keeps the open windows. It keeps the tabs of a closed window only
while no other window is open, so a quit restores all windows, and a window that
was closed on its own does not come back.

## Opening a session again

`loglib::CanReopen` says whether a source can be opened again: a file, a followed
file or a network stream, but not standard input. `loglib::SourceDescriptor` says
everything that this needs.

`SessionLoader::OpenSession` applies the view first and then opens the source. A
source that cannot be opened stays in the session, so opening it again tries
again. For a network stream, a strip above the table then shows the reason. The
same strip appears while `askBeforeStart` is set, which it is for every session
file that the user opens, because a file must not open a port on its own.

A live source has no end at which it could be saved, so the loader saves the
session as soon as the source is open. A new session of the same source takes over
the entry that no tab holds.

## Preferences and prompts

All windows get the same `WindowServices`, and a window passes the
`SessionServices` in it to its sessions. Sessions and views listen to
`AppSettings` themselves, so a changed preference reaches every tab of every
window. A window shows messages, asks questions and lets the user choose files
only through `UserPrompts`.
