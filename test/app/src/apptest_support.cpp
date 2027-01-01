#include "apptest_support.hpp"
#include "models/log_model.hpp"
#include "session/log_session.hpp"
#include "session/session_database.hpp"

#include "models/qt_streaming_log_sink.hpp"
#include "views/log_table_view.hpp"

#include "session/session_loader.hpp"
#include "settings/remembered_state.hpp"
#include "support/qstring_path.hpp"
#include "support/time_zones.hpp"
#include "support/translations.hpp"
#include "support/uuid_utils.hpp"
#include "tabs/drop_areas.hpp"
#include "tabs/session_tabs.hpp"
#include "test_services.hpp"
#include "views/record_details_widget.hpp"

#include <loglib/config/log_configuration.hpp>
#include <loglib/core/file_line_source.hpp>
#include <loglib/core/stop_token.hpp>
#include <loglib/output/session_bundle.hpp>
#include <loglib/parse/parse.hpp>
#include <loglib/parse/parser_options.hpp>
#include <loglib/time/time_zone_context.hpp>
#include <test_common/wait.hpp>

#include <QAction>
#include <QCoreApplication>
#include <QDir>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileInfo>
#include <QLayout>
#include <QMimeData>
#include <QRegularExpression>
#include <QSettings>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QUrl>

#include <zlib.h>

#include <format>

using namespace logapp;

namespace apptest_support
{

const loglib::TimeZoneContext &TestTimeZone()
{
    static const loglib::TimeZoneContext ZONE = logapp::LoadSystemTimeZone();
    return ZONE;
}

SessionBindContext BindContextForModel(LogModel *model)
{
    SessionBindContext context;
    context.model = model;
    return context;
}

void UseTestProfile()
{
    // QStandardPaths gives folders for tests only, so a run never touches the recent sessions or templates of the user.
    QStandardPaths::setTestModeEnabled(true);
    // Test mode does not cover QSettings. Its store follows from these names. Each executable has its own name, so
    // executables that run at the same time never share settings or folders.
    QCoreApplication::setOrganizationName(QStringLiteral("structured-log-viewer-tests"));
    QCoreApplication::setApplicationName(QFileInfo(QCoreApplication::applicationFilePath()).completeBaseName());
    QSettings().clear();
    logapp::InstallTranslations();
}

namespace
{

/** Creates the folders that the program would use, inside one folder of a test. */
DataFolders FoldersIn(const QTemporaryDir &folder)
{
    const QDir data(folder.path());
    for (const char *const name : {"themes", "regex_templates"})
    {
        if (!folder.isValid() || !data.mkpath(QLatin1String(name)))
        {
            qFatal("The folders of the test could not be created");
        }
    }
    return {
        .sessionDatabase = data.filePath(QStringLiteral("sessions-v1.sqlite")),
        .themes = QDir(data.filePath(QStringLiteral("themes"))),
        .regexTemplates = QDir(data.filePath(QStringLiteral("regex_templates"))),
    };
}

std::unique_ptr<TestServices> &CurrentServices()
{
    static std::unique_ptr<TestServices> services;
    return services;
}

} // namespace

TestServices::TestServices()
    : folders(FoldersIn(mFolder)),
      store(mFolder.filePath(QStringLiteral("settings.ini")), QSettings::IniFormat),
      theme(settings, folders.themes, QApplication::font(), std::make_unique<FakeColorScheme>(desktop)),
      sessions(settings, folders.sessionDatabase),
      templates(folders.regexTemplates)
{
}

SessionServices TestServices::Session(SessionStore *otherStore)
{
    return {
        .settings = settings,
        .theme = theme,
        .store = otherStore != nullptr ? *otherStore : sessions,
        .templates = templates,
        .timeZone = TestTimeZone(),
    };
}

WindowServices TestServices::Window(
    ThemeControl *otherTheme, SessionStore *otherStore, RegexTemplateRegistry *otherTemplates
)
{
    ThemeControl &shownTheme = otherTheme != nullptr ? *otherTheme : theme;
    RegexTemplateRegistry &shownTemplates = otherTemplates != nullptr ? *otherTemplates : templates;
    return {
        .session =
            {
                .settings = settings,
                .theme = shownTheme,
                .store = otherStore != nullptr ? *otherStore : sessions,
                .templates = shownTemplates,
                .timeZone = TestTimeZone(),
            },
        .prompts = TestPrompts(),
        .remembered = remembered,
        .theme = shownTheme,
        .templates = shownTemplates,
    };
}

TestServices &Services()
{
    std::unique_ptr<TestServices> &services = CurrentServices();
    if (services == nullptr)
    {
        // The theme needs the application, so the last set has to go before that does.
        static const bool REGISTERED = [] {
            qAddPostRoutine(ResetServices);
            return true;
        }();
        Q_UNUSED(REGISTERED);
        services = std::make_unique<TestServices>();
    }
    return *services;
}

void ResetServices()
{
    // Windows and sessions that wait to be deleted may still save to these objects.
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    CurrentServices().reset();
}

QSettings &TestStore()
{
    return Services().store;
}

AppSettings &TestSettings()
{
    return Services().settings;
}

RememberedState &TestRemembered()
{
    return Services().remembered;
}

DataFolders TestFolders()
{
    return Services().folders;
}

void RecordingPrompts::Clear()
{
    mMessages.clear();
    mQuestions.clear();
    mFileChoices.clear();
    mAnswers.clear();
    mFiles.clear();
}

void RecordingPrompts::AnswerNext(Answer answer)
{
    mAnswers.append(answer);
}

void RecordingPrompts::ChooseNext(const QStringList &files)
{
    mFiles.append(files);
}

void RecordingPrompts::Show(QWidget * /*parent*/, Severity severity, const QString &title, const QString &text)
{
    mMessages.append({.severity = severity, .title = title, .text = text});
}

UserPrompts::Answer RecordingPrompts::Ask(QWidget * /*parent*/, const Question &question)
{
    mQuestions.append(question);
    if (!mAnswers.isEmpty())
    {
        return mAnswers.takeFirst();
    }
    return question.discard.isEmpty() ? Answer::Cancel : Answer::Discard;
}

QStringList RecordingPrompts::ChooseFilesToOpen(QWidget * /*parent*/, const FileChoice &choice)
{
    mFileChoices.append(choice);
    return mFiles.isEmpty() ? QStringList() : mFiles.takeFirst();
}

QString RecordingPrompts::ChooseFileToOpen(QWidget *parent, const FileChoice &choice)
{
    return ChooseFilesToOpen(parent, choice).value(0);
}

QString RecordingPrompts::ChooseFileToSave(QWidget *parent, const FileChoice &choice)
{
    return ChooseFilesToOpen(parent, choice).value(0);
}

RecordingPrompts &TestPrompts()
{
    static RecordingPrompts prompts;
    return prompts;
}

SaveBlocker::SaveBlocker(QString database)
    : mDatabase(std::move(database))
{
    SessionDatabase connection(mDatabase);
    for (const char *const change : {"INSERT ON session", "UPDATE ON session", "INSERT ON window"})
    {
        const QString name = QString::fromLatin1(change).replace(QLatin1Char(' '), QLatin1Char('_'));
        static_cast<void>(
            connection.Run(QStringLiteral("CREATE TRIGGER block_%1 BEFORE %2 BEGIN SELECT RAISE(ABORT, 'blocked'); END")
                               .arg(name, QLatin1String(change)))
        );
    }
}

SaveBlocker::~SaveBlocker()
{
    SessionDatabase connection(mDatabase);
    for (const char *const name : {"INSERT_ON_session", "UPDATE_ON_session", "INSERT_ON_window"})
    {
        static_cast<void>(connection.Run(QStringLiteral("DROP TRIGGER block_%1").arg(QLatin1String(name))));
    }
}

loglib::LogConfiguration SavedConfiguration(SessionStore &store, const QString &id)
{
    std::optional<SessionStore::Opened> opened = store.Open(id);
    if (!opened.has_value())
    {
        qFatal("There is no saved session %s", qPrintable(id));
    }
    return std::move(opened->configuration);
}

QString SaveListedSession(SessionStore &store, const loglib::LogConfiguration &configuration)
{
    SavedSession handle;
    if (!store.Save(configuration, handle, SessionStore::Listing::MoveToTop))
    {
        qFatal("The session could not be saved");
    }
    return handle.Id();
}

TestWindow::TestWindow(
    ThemeControl *theme, SessionStore *store, RegexTemplateRegistry *templates, ChromeRestore chromeRestore
)
    : MainWindow(Services().Window(theme, store, templates), chromeRestore)
{
}

QAction *TestWindow::Action(const char *name) const
{
    auto *const action = findChild<QAction *>(QLatin1StringView(name));
    if (action == nullptr)
    {
        qFatal("The window has no action %s", name);
    }
    return action;
}

void TestWindow::Trigger(const char *name) const
{
    Action(name)->trigger();
}

void TestWindow::Drop(const QStringList &files, SessionOpener::Mode mode)
{
    QMimeData data;
    QList<QUrl> urls;
    for (const QString &file : files)
    {
        urls.append(QUrl::fromLocalFile(file));
    }
    data.setUrls(urls);
    // Qt only delivers a drop to a widget that has accepted the drag.
    QDragEnterEvent enter(rect().center(), Qt::CopyAction, &data, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(this, &enter);
    // The areas to drop on cover the window now, and Qt sends them what follows.
    auto *const areas = findChild<DropAreas *>();
    QVERIFY(areas != nullptr && !areas->isHidden());
    areas->layout()->activate();
    const char *const wanted = mode == SessionOpener::Mode::AddToTab ? "dropAreaAdd" : "dropAreaOpen";
    const auto *const area = areas->findChild<QWidget *>(QString::fromLatin1(wanted));
    QVERIFY2(area != nullptr && !area->isHidden(), wanted);
    const QPoint point = area->geometry().center();
    QDragEnterEvent over(point, Qt::CopyAction, &data, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(areas, &over);
    QDropEvent drop(point, Qt::CopyAction, &data, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(areas, &drop);
}

void TestWindow::CloseTab(int index) const
{
    emit Tabs() -> tabCloseRequested(index);
}

void TestWindow::UseConfiguration(const QString &path) const
{
    ActiveSession()->Loader()->ReplaceWithFiles(loglib::LoadConfiguration(logapp::QStringToFsPath(path)), path, {});
}

void AppTestBase::initTestCase()
{
    UseTestProfile();

    // Initialise loglib's timezone database before any test loads a saved configuration containing a time-range
    // filter; mirrors what production `main()` does before constructing the primary window. CMake pins the working
    // directory of every test executable next to the staged `tzdata/` so the app-directory probe always wins.
    QVERIFY2(
        logapp::InitializeTimeZones(),
        "Failed to initialise timezone database; see qCritical above. The staged `tzdata/` directory must live next "
        "to the test binary; run via `ctest --preset <preset>` or invoke the test from its build directory."
    );
}

void AppTestBase::cleanupTestCase()
{
}

void AppTestBase::init()
{
    // New shared objects, so that no test sees what another one saved.
    ResetServices();
    TestPrompts().Clear();
    mTheme = &Services().theme;
    mWindow = new TestWindow();
}

int AppTestBase::StreamFixtureForColumnTests()
{
    auto *model = mWindow->ActiveSession()->Model();
    Q_ASSERT(model != nullptr);

    // 200 lines: above `ENUM_PROMOTION_MIN_ROWS`, so streaming
    // promotes `level` to enum.
    const QStringList levels{
        QStringLiteral("info"),
        QStringLiteral("warn"),
        QStringLiteral("error"),
        QStringLiteral("debug"),
    };
    QStringList lines;
    lines.reserve(200);
    for (int i = 0; i < 200; ++i)
    {
        lines.append(QStringLiteral(R"({"category": "%1", "msg": "m%2"})").arg(levels[i % levels.size()]).arg(i));
    }
    const TempJsonFile fixture(lines);
    // Let the parse finish before returning so it doesn't
    // outlive `fixture`'s temp dir.

    QSignalSpy finishedSpy(model, &LogModel::streamingFinished);
    if (!finishedSpy.isValid())
    {
        return -1;
    }
    auto fileSource = std::make_unique<loglib::FileLineSource>(fixture.Path().toStdString());
    loglib::FileLineSource *fileSourcePtr = fileSource.get();
    const loglib::StopToken stopToken = model->BeginStreamingForSyncTest(std::move(fileSource));

    loglib::ParserOptions options;
    options.stopToken = stopToken;
    options.sourceTime.zone = TestTimeZone();
    options.threads = 1;
    const loglib::FormatSpec format = loglib::FormatSpec{.format = loglib::LogFormat::Json};
    loglib::ParseFile(*fileSourcePtr, format, *model->Sink(), options);
    if (finishedSpy.count() == 0)
    {
        finishedSpy.wait(60000);
    }
    QCoreApplication::processEvents();

    return ColumnByHeader(*model, QStringLiteral("category"));
}

int AppTestBase::StreamFixtureWithTimeColumnForRowMenuTests(const std::array<int, 3> &seconds)
{
    auto *model = mWindow->ActiveSession()->Model();
    Q_ASSERT(model != nullptr);

    // Use explicit `+00:00` offsets: streaming time-promotion picks
    // them up reliably with only three rows. The `Z` suffix would
    // type the column as Time but leave the value as a raw string.
    const QString line = QStringLiteral(R"({"timestamp":"2024-04-28T10:00:0%1+00:00","msg":"%2"})");
    const QStringList lines{
        line.arg(seconds[0]).arg(QStringLiteral("first")),
        line.arg(seconds[1]).arg(QStringLiteral("second")),
        line.arg(seconds[2]).arg(QStringLiteral("third")),
    };
    const TempJsonFile fixture(lines);

    QSignalSpy finishedSpy(model, &LogModel::streamingFinished);
    if (!finishedSpy.isValid())
    {
        return -1;
    }
    auto fileSource = std::make_unique<loglib::FileLineSource>(fixture.Path().toStdString());
    loglib::FileLineSource *fileSourcePtr = fileSource.get();
    const loglib::StopToken stopToken = model->BeginStreamingForSyncTest(std::move(fileSource));

    loglib::ParserOptions options;
    options.stopToken = stopToken;
    options.sourceTime.zone = TestTimeZone();
    options.threads = 1;
    const loglib::FormatSpec format = loglib::FormatSpec{.format = loglib::LogFormat::Json};
    loglib::ParseFile(*fileSourcePtr, format, *model->Sink(), options);
    if (finishedSpy.count() == 0)
    {
        finishedSpy.wait(60000);
    }
    QCoreApplication::processEvents();

    return ColumnByHeader(*model, QStringLiteral("timestamp"));
}

QString AppTestBase::ClickAndReadClipboardWithRetry(
    QClipboard *clipboard, QPushButton *button, const QString &marker, int maxAttempts, int sleepMs
)
{
    QString text;
    for (int attempt = 0; attempt < maxAttempts; ++attempt)
    {
        button->click();
        QCoreApplication::processEvents();
        // Wait up to sleepMs for the clipboard to carry the marker; the next attempt clicks again.
        const bool seen = WaitUntilProcessingEvents(
            [&] {
                text = clipboard->text();
                return marker.isEmpty() ? !text.isEmpty() : text.contains(marker);
            },
            std::chrono::milliseconds(sleepMs)
        );
        if (seen)
        {
            return text;
        }
    }
    return text;
}

QString AppTestBase::InvokeAndReadClipboardWithRetry(
    QClipboard *clipboard, QObject *target, const char *member, const QString &marker, int maxAttempts, int sleepMs
)
{
    QString text;
    for (int attempt = 0; attempt < maxAttempts; ++attempt)
    {
        const bool invoked = QMetaObject::invokeMethod(target, member, Qt::DirectConnection);
        if (!invoked)
        {
            return {};
        }
        QCoreApplication::processEvents();
        // Wait up to sleepMs for the clipboard to carry the marker; the next attempt clicks again.
        const bool seen = WaitUntilProcessingEvents(
            [&] {
                text = clipboard->text();
                return marker.isEmpty() ? !text.isEmpty() : text.contains(marker);
            },
            std::chrono::milliseconds(sleepMs)
        );
        if (seen)
        {
            return text;
        }
    }
    return text;
}

qint64 AppTestBase::NaiveToUtcUs(qint64 wallClockUs)
{
    return TestTimeZone().LocalToUtc(wallClockUs);
}

void AppTestBase::AssertTimestampFixture(StreamingRun &run, qint64 expectedFirstUtcUs, int rowCount)
{
    QCOMPARE(run.finishedCount, 1);
    QCOMPARE(run.cancelled, false);
    QCOMPARE(run.model->rowCount(), rowCount);
    QVERIFY(run.model->StreamingErrors().empty());

    const int tsCol = ColumnByHeader(*run.model, QStringLiteral("timestamp"));
    QVERIFY2(tsCol >= 0, "auto-promoted timestamp column must exist");

    const auto &columns = run.model->Layout().Columns();
    QVERIFY(static_cast<size_t>(tsCol) < columns.size());
    QCOMPARE(columns[static_cast<size_t>(tsCol)].type, loglib::ColumnType::Time);

    // The table rounds to milliseconds before formatting, so the default print format always writes three digits of a
    // second. The fraction is optional here.
    const QRegularExpression dateTimeRe(QStringLiteral("^\\d{4}-\\d{2}-\\d{2} \\d{2}:\\d{2}:\\d{2}(\\.\\d{3})?$"));
    for (int row = 0; row < rowCount; ++row)
    {
        const QVariant sortValue = run.model->data(run.model->index(row, tsCol), LogModelItemDataRole::SortRole);
        QVERIFY2(sortValue.isValid(), qPrintable(QStringLiteral("row %1 timestamp must be promoted").arg(row)));
        QCOMPARE(sortValue.typeId(), static_cast<int>(QMetaType::LongLong));

        const QString display = run.model->data(run.model->index(row, tsCol), Qt::DisplayRole).toString();
        QVERIFY2(
            dateTimeRe.match(display).hasMatch(),
            qPrintable(QStringLiteral("row %1 display '%2' must match %F %H:%M:%S").arg(row).arg(display))
        );
    }

    const qint64 firstUs = run.model->data(run.model->index(0, tsCol), LogModelItemDataRole::SortRole).toLongLong();
    QCOMPARE(firstUs, expectedFirstUtcUs);
}

void AppTestBase::cleanup()
{
    delete mWindow;
    mWindow = nullptr;
}

void MarkRecordDetails(const RecordDetailsDock &dock)
{
    RecordDetailsContent mark;
    mark.placeholderText = QStringLiteral("not refreshed");
    dock.Widget()->SetContent(mark);
}

bool AreRecordDetailsMarked(const RecordDetailsDock &dock)
{
    return dock.Widget()->Content().placeholderText == QStringLiteral("not refreshed");
}

void SaveLayoutForTest(const LogModel &model, const std::string &path)
{
    loglib::SaveConfiguration(
        loglib::LogConfiguration{.columns = model.Layout().Columns()}, path, loglib::SaveScope::Full
    );
}

void LoadLayoutForTest(LogModel &model, const std::string &path)
{
    model.ReplaceLayout(loglib::ColumnLayout(loglib::LoadConfiguration(path).columns));
}

QString WriteBundleFixture(
    const QTemporaryDir &directory,
    const QStringList &lines,
    const std::function<void(loglib::LogConfiguration &)> &configure
)
{
    const TempJsonFile source(lines);
    const loglib::LoadResult loaded = loglib::LoadFile(logapp::QStringToFsPath(source.Path()));
    const loglib::LogTable &table = loaded.table;
    loglib::LogConfiguration configuration{.columns = table.Layout().Columns()};
    configure(configuration);
    for (auto &anchor : configuration.view.anchors)
    {
        if (anchor.pathKey.empty())
        {
            anchor.pathKey = logapp::PathKeyOf(source.Path());
        }
    }

    const QString path = directory.filePath(QStringLiteral("fixture.slvbundle"));
    loglib::WriteSessionBundle(table, configuration, logapp::QStringToFsPath(path));
    return path;
}

bool PumpUntilStreamingActive(const LogModel *model)
{
    return test_common::WaitUntil(
        [model] {
            QCoreApplication::processEvents();
            return model->IsStreamingActive();
        },
        std::chrono::milliseconds{60000},
        std::chrono::milliseconds{1}
    );
}

QByteArray GzipCompressForTest(const QByteArray &bytes)
{
    z_stream strm{};
    const int initRc = ::deflateInit2(&strm, Z_DEFAULT_COMPRESSION, Z_DEFLATED, 15 + 16, 8, Z_DEFAULT_STRATEGY);
    if (initRc != Z_OK)
    {
        qFatal("zlib deflateInit2 must succeed for the test gzip helper (rc=%d)", initRc);
    }
    QByteArray out;
    out.resize(static_cast<qsizetype>(::deflateBound(&strm, static_cast<uLong>(bytes.size()))));
    // zlib's `deflate` takes non-const `next_in`; cast kept for
    // portability across zlib header vintages.
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-const-cast)
    strm.next_in = const_cast<Bytef *>(reinterpret_cast<const Bytef *>(bytes.constData()));
    strm.avail_in = static_cast<uInt>(bytes.size());
    strm.next_out = reinterpret_cast<Bytef *>(out.data());
    strm.avail_out = static_cast<uInt>(out.size());
    const int rc = ::deflate(&strm, Z_FINISH);
    if (rc != Z_STREAM_END)
    {
        ::deflateEnd(&strm);
        qFatal("zlib deflate(Z_FINISH) must fully consume the fixture (rc=%d)", rc);
    }
    out.resize(static_cast<qsizetype>(strm.total_out));
    ::deflateEnd(&strm);
    return out;
}

void WriteBinaryForTest(const QString &path, const QByteArray &bytes)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
    {
        qFatal("test fixture file must be writable: %s", qPrintable(path));
    }
    const qint64 wrote = file.write(bytes);
    if (wrote != static_cast<qint64>(bytes.size()))
    {
        qFatal(
            "short write to test fixture '%s' (%lld of %lld bytes)",
            qPrintable(path),
            static_cast<long long>(wrote),
            static_cast<long long>(bytes.size())
        );
    }
}

QStringList MakeParityFixture()
{
    return QStringList{
        QStringLiteral(R"({"a": "alpha", "b": 1, "c": 3.14})"),
        QStringLiteral(R"({"a": "beta",  "b": 2, "c": 2.71})"),
        QStringLiteral(R"({"a": "gamma", "b": 3, "c": 1.41, "d": true})"),
        QStringLiteral(R"({"a": "delta", "b": 4, "c": 0.0,  "d": false})"),
        QStringLiteral(R"({"a": "eps",   "b": 5})"),
    };
}

StreamingRun RunStreaming(const QString &fixturePath, ThemeControl *theme)
{
    StreamingRun run;
    run.model = std::make_unique<LogModel>(theme != nullptr ? *theme : Services().theme);
    run.model->SetTimeZone(TestTimeZone());
    QSignalSpy finishedSpy(run.model.get(), &LogModel::streamingFinished);

    auto fileSource = std::make_unique<loglib::FileLineSource>(fixturePath.toStdString());
    loglib::FileLineSource *fileSourcePtr = fileSource.get();
    const loglib::StopToken stopToken = run.model->BeginStreamingForSyncTest(std::move(fileSource));

    {
        loglib::ParserOptions options;
        options.stopToken = stopToken;
        options.sourceTime.zone = TestTimeZone();
        options.threads = 1;

        const loglib::FormatSpec format = loglib::FormatSpec{.format = loglib::LogFormat::Json};
        loglib::ParseFile(*fileSourcePtr, format, *run.model->Sink(), options);
    }

    if (finishedSpy.count() == 0)
    {
        finishedSpy.wait(60000);
    }
    run.finishedCount = finishedSpy.count();
    if (run.finishedCount > 0)
    {
        const auto result = finishedSpy.takeFirst().value(0).value<StreamingResult>();
        run.cancelled = (result == StreamingResult::Cancelled);
    }
    return run;
}

StreamingRun RunStreamingLogfmt(const QString &fixturePath, ThemeControl *theme)
{
    StreamingRun run;
    run.model = std::make_unique<LogModel>(theme != nullptr ? *theme : Services().theme);
    run.model->SetTimeZone(TestTimeZone());
    QSignalSpy finishedSpy(run.model.get(), &LogModel::streamingFinished);

    auto fileSource = std::make_unique<loglib::FileLineSource>(fixturePath.toStdString());
    loglib::FileLineSource *fileSourcePtr = fileSource.get();
    const loglib::StopToken stopToken = run.model->BeginStreamingForSyncTest(std::move(fileSource));

    {
        loglib::ParserOptions options;
        options.stopToken = stopToken;
        options.sourceTime.zone = TestTimeZone();
        options.threads = 1;

        loglib::ParseFile(
            *fileSourcePtr,
            loglib::FormatSpec{.format = loglib::LogFormat::Logfmt, .continuation = loglib::ContinuationMode::Indented},
            *run.model->Sink(),
            options
        );
    }

    if (finishedSpy.count() == 0)
    {
        finishedSpy.wait(60000);
    }
    run.finishedCount = finishedSpy.count();
    if (run.finishedCount > 0)
    {
        const auto result = finishedSpy.takeFirst().value(0).value<StreamingResult>();
        run.cancelled = (result == StreamingResult::Cancelled);
    }
    return run;
}

std::unique_ptr<LogModel> RunStaticLoadInModel(const QString &fixturePath, const loglib::FormatSpec &format)
{
    auto model = std::make_unique<LogModel>(Services().theme);
    model->SetTimeZone(TestTimeZone());
    QSignalSpy finishedSpy(model.get(), &LogModel::streamingFinished);

    auto fileSource = std::make_unique<loglib::FileLineSource>(fixturePath.toStdString());
    loglib::FileLineSource *fileSourcePtr = fileSource.get();
    QtStreamingLogSink *sink = model->Sink();

    // The parse needs its own thread. The sink holds a limited number of batches, and only this thread takes them out.
    model->BeginStreaming(std::move(fileSource), [fileSourcePtr, sink, format](const loglib::StopToken &stopToken) {
        loglib::ParserOptions options;
        options.stopToken = stopToken;
        options.sourceTime.zone = TestTimeZone();
        loglib::ParseFile(*fileSourcePtr, format, *sink, options);
    });

    if (finishedSpy.count() == 0)
    {
        finishedSpy.wait(60000);
    }
    return model;
}

QString WriteEquivalenceFixture(const QTemporaryDir &directory, const QString &name, const std::string &content)
{
    const QString path = directory.filePath(name);
    std::ofstream stream(path.toStdString(), std::ios::binary);
    stream << content;
    return path;
}

EquivalenceFixtures MakeEquivalenceFixtures()
{
    constexpr int ROWS = 40000;
    EquivalenceFixtures fixtures;
    fixtures.csv = "timestamp,level,service,n,msg\n";
    const char *levels[] = {"info", "warn", "error", "debug"};
    for (int i = 0; i < ROWS; ++i)
    {
        const std::string time =
            "2026-02-03T04:05:" + std::string(i % 60 < 10 ? "0" : "") + std::to_string(i % 60) + "Z";
        const std::string level = levels[i % 4];
        const std::string service = "svc" + std::to_string(i % 7);
        const std::string message = "message number " + std::to_string(i);
        const bool late = i % 5 == 0;
        // A key that first appears after 1000 rows, so its type is decided in a later batch than the others.
        const bool afterThousand = i >= 1500 && i % 3 == 0;

        fixtures.json += std::format(
            "{{\"timestamp\":\"{}\",\"level\":\"{}\",\"service\":\"{}\",\"n\":{},\"msg\":\"{}\"",
            time,
            level,
            service,
            i,
            message
        );
        if (late)
        {
            fixtures.json += std::format(",\"late\":{}", i * 2);
        }
        if (afterThousand)
        {
            fixtures.json += std::format(",\"retry\":{}", i % 11);
        }
        fixtures.json += "}\n";

        fixtures.logfmt +=
            std::format("timestamp={} level={} service={} n={} msg=\"{}\"", time, level, service, i, message);
        if (late)
        {
            fixtures.logfmt += std::format(" late={}", i * 2);
        }
        if (afterThousand)
        {
            fixtures.logfmt += std::format(" retry={}", i % 11);
        }
        fixtures.logfmt += '\n';

        fixtures.csv += std::format("{},{},{},{},{}\n", time, level, service, i, message);
    }
    return fixtures;
}

bool WaitForLineCount(LogModel &model, qsizetype target, std::chrono::milliseconds deadline)
{
    return WaitUntilProcessingEvents([&] { return model.rowCount() >= target; }, deadline);
}

int ColumnByHeader(const LogModel &model, const QString &header)
{
    const std::string needle = header.toStdString();
    const auto &columns = model.Layout().Columns();
    for (size_t col = 0; col < columns.size(); ++col)
    {
        if (columns[col].header == needle)
        {
            return static_cast<int>(col);
        }
    }
    return -1;
}

bool HeaderShowsFilter(const LogModel &model, int column)
{
    return model.headerData(column, Qt::Horizontal, Qt::ToolTipRole).toString().contains(QStringLiteral("Filters:"));
}

loglib::StreamLineSource &BeginSyntheticStreamSession(LogModel &model)
{
    auto streamSource = std::make_unique<loglib::StreamLineSource>(std::filesystem::path("synthetic"));
    loglib::StreamLineSource *streamPtr = streamSource.get();
    static_cast<void>(model.BeginStreamingForSyncTest(std::move(streamSource)));
    return *streamPtr;
}

loglib::StreamLineSource &BeginSyntheticStaticSession(LogModel &model)
{
    return BeginSyntheticStreamSession(model);
}

loglib::RowBatch MakeSyntheticBatch(
    loglib::StreamLineSource &streamSource, loglib::KeyId valueKey, size_t firstLineId, size_t count, bool declareNewKey
)
{
    loglib::RowBatch batch;
    batch.firstLineNumber = firstLineId;
    if (declareNewKey)
    {
        batch.newKeys.emplace_back("value");
    }
    batch.lines.reserve(count);
    for (size_t i = 0; i < count; ++i)
    {
        const size_t lineId = firstLineId + i;
        const size_t publishedId = streamSource.AppendLine("synthetic line " + std::to_string(lineId), std::string{});
        Q_ASSERT(publishedId == lineId);
        Q_UNUSED(publishedId);
        std::vector<loglib::CompactLogValue> compactValues;
        compactValues.push_back(loglib::CompactLogValue::MakeInt64(static_cast<int64_t>(lineId)).WithKey(valueKey));
        batch.lines.emplace_back(std::move(compactValues), streamSource, lineId);
    }
    return batch;
}

QAction *FindActionByObjectName(QMainWindow *window, const QString &name)
{
    return window->findChild<QAction *>(name);
}

} // namespace apptest_support
