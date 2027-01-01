/** Tests for how the files that a user opens are sorted and completed. */

#include "session/input_files.hpp"
#include "support/uuid_utils.hpp"

#include <loglib/config/log_configuration.hpp>
#include <loglib/config/source_descriptor.hpp>
#include <loglib/parse/regex_template_catalog.hpp>

#include <QByteArray>
#include <QFile>
#include <QTemporaryDir>
#include <QTest>

#include <optional>
#include <string>

using namespace logapp;

namespace
{

/** Writes a file into the folder and returns its path. */
QString WriteFile(const QTemporaryDir &dir, const QString &name, const QByteArray &content)
{
    const QString path = dir.filePath(name);
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(content) == content.size() ? path : QString{};
}

/** Writes a configuration with one column and returns its path. */
QString WriteConfiguration(const QTemporaryDir &dir, const QString &name)
{
    loglib::LogConfiguration configuration;
    configuration.columns.push_back({.header = "message", .keys = {"msg"}});
    const QString path = dir.filePath(name);
    loglib::SaveConfiguration(configuration, path.toStdString(), loglib::SaveScope::Full);
    return path;
}

[[nodiscard]] loglib::SourceDescriptor FileSource(std::initializer_list<const char *> paths)
{
    loglib::SourceDescriptor source;
    source.kind = loglib::SourceDescriptor::Kind::File;
    for (const char *path : paths)
    {
        source.locators.push_back({.path = path, .key = path});
    }
    return source;
}

} // namespace

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class InputFilesTest : public QObject
{
    Q_OBJECT

private slots:
    static void TestConfigurationsAreSeparatedFromLogs()
    {
        const QTemporaryDir dir;
        const QString log = WriteFile(dir, QStringLiteral("a.json"), "{\"msg\":\"x\"}\n{\"msg\":\"y\"}\n");
        const QString configuration = WriteConfiguration(dir, QStringLiteral("view.json"));
        const QString missing = dir.filePath(QStringLiteral("missing.json"));
        const QString bundle = dir.filePath(QStringLiteral("b.slvbundle"));

        const SortedInputFiles sorted = SortInputFiles({log, {}, configuration, missing, bundle});
        QCOMPARE(sorted.configurations, QStringList{configuration});
        QCOMPARE(sorted.logs, QStringList({log, missing, bundle}));
        QVERIFY(IsSessionBundlePath(bundle));
        QVERIFY(!IsSessionBundlePath(log));
    }

    static void TestOnlyAFileWithColumnsIsAConfiguration()
    {
        const QTemporaryDir dir;
        QVERIFY(LooksLikeConfiguration(WriteConfiguration(dir, QStringLiteral("view.json"))));
        QVERIFY(!LooksLikeConfiguration(WriteFile(dir, QStringLiteral("empty.json"), "{}")));
        QVERIFY(!LooksLikeConfiguration(WriteFile(dir, QStringLiteral("broken.json"), "{\"columns\": [")));
        QVERIFY(!LooksLikeConfiguration(dir.filePath(QStringLiteral("missing.json"))));
    }

    static void TestRotatedFilesComeBeforeTheirLog()
    {
        const QTemporaryDir dir;
        const QString log = WriteFile(dir, QStringLiteral("app.log"), "{}\n");
        const QString newer = WriteFile(dir, QStringLiteral("app.log.1"), "{}\n");
        const QString older = WriteFile(dir, QStringLiteral("app.log.2"), "{}\n");

        const RotatedFiles all = AddRotatedFiles({log}, {});
        QCOMPARE(
            all.files,
            QStringList(
                {logapp::CanonicalDisplayPath(older),
                 logapp::CanonicalDisplayPath(newer),
                 logapp::CanonicalDisplayPath(log)}
            )
        );
        QCOMPARE(all.addedCount, 2);
        QCOMPARE(all.primary, logapp::CanonicalDisplayPath(log));

        const RotatedFiles rest = AddRotatedFiles({log}, {logapp::PathKeyOf(older)});
        QCOMPARE(rest.addedCount, 1);
        QVERIFY(!rest.files.contains(logapp::CanonicalDisplayPath(older)));
    }

    static void TestSessionBundlesHaveNoRotatedFiles()
    {
        const QTemporaryDir dir;
        const QString bundle = WriteFile(dir, QStringLiteral("a.slvbundle"), "x");
        QVERIFY(!WriteFile(dir, QStringLiteral("a.slvbundle.1"), "x").isEmpty());
        const RotatedFiles files = AddRotatedFiles({bundle}, {});
        QCOMPARE(files.files, QStringList{bundle});
        QCOMPARE(files.addedCount, 0);
        QVERIFY(files.primary.isEmpty());
    }

    static void TestOnlyAFileSourceNamesFiles()
    {
        QVERIFY(FileSourceOf(std::nullopt) == nullptr);
        std::optional<loglib::SourceDescriptor> source = FileSource({"a.log", "b.log"});
        QVERIFY(FileSourceOf(source) == &*source);
        QCOMPARE(FilesOf(*source), QStringList({QStringLiteral("a.log"), QStringLiteral("b.log")}));
        QVERIFY(NamesSameFiles(source, FileSource({"a.log", "b.log"})));
        QVERIFY(!NamesSameFiles(source, FileSource({"b.log", "a.log"})));
        QVERIFY(!NamesSameFiles(source, std::nullopt));

        source->kind = loglib::SourceDescriptor::Kind::Stdin;
        QVERIFY(FileSourceOf(source) == nullptr);
        QVERIFY(FileSourceOf(FileSource({})) == nullptr);
    }

    static void TestFilesOnAnotherComputerAreFound()
    {
        QCOMPARE(
            NetworkFilesOf(FileSource({"/var/log/a.log", "//server/share/b.log"})),
            QStringList{QStringLiteral("//server/share/b.log")}
        );
    }

    static void TestUnknownContentCannotBeOpened()
    {
        const QTemporaryDir dir;
        const loglib::RegexTemplateCatalog &catalog = loglib::RegexTemplateCatalog::Builtin();
        const auto canOpen = [&](const QByteArray &content) {
            return CanOpenFileFormat(WriteFile(dir, QStringLiteral("f.log"), content).toStdString(), catalog);
        };
        QVERIFY(canOpen("{\"msg\":\"x\"}\n"));
        QVERIFY(canOpen(""));
        QVERIFY(canOpen("a banner\n{\"msg\":\"x\"}\n"));
        QVERIFY(!canOpen("no known format\nat all\n"));
    }
};

QTEST_GUILESS_MAIN(InputFilesTest)
#include "input_files_test.moc"
