#include "support/user_file_library.hpp"

#include <QDir>
#include <QFile>
#include <QRegularExpression>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QTest>

#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

using namespace logapp;

namespace
{

struct Note
{
    std::string name;
    std::string text;
};

using Library = logapp::UserFileLibrary<Note>;

/** A file is the name, a bar and the text. */
Note Parse(std::string_view content)
{
    const std::size_t bar = content.find('|');
    if (bar == std::string_view::npos)
    {
        throw std::runtime_error("no bar");
    }
    return {.name = std::string(content.substr(0, bar)), .text = std::string(content.substr(bar + 1))};
}

std::string Serialize(const Note &note)
{
    return note.name + "|" + note.text;
}

} // namespace

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class UserFileLibraryTest : public QObject
{
    Q_OBJECT

private:
    std::optional<QTemporaryDir> mFolder;

    [[nodiscard]] Library Open() const
    {
        return Library(
            QDir(mFolder->path()),
            {{.entry = {.name = "Greeting", .text = "hello"}, .fromUser = false, .path = {}}},
            {.kind = QStringLiteral("note"), .parse = Parse, .serialize = Serialize}
        );
    }

    void Write(const QString &file, const QByteArray &content) const
    {
        QFile out(mFolder->filePath(file));
        QVERIFY(out.open(QIODevice::WriteOnly));
        QCOMPARE(out.write(content), content.size());
    }

private slots:
    void init()
    {
        mFolder.emplace();
    }

    void cleanup()
    {
        mFolder.reset();
    }

    void TestAFileOfTheUserReplacesTheBuiltInEntryWithItsName()
    {
        Library library = Open();
        QVERIFY(!library.IsFromUser(QStringLiteral("Greeting")));
        QVERIFY(!library.WouldReplace(QStringLiteral("Greeting")));

        library.Save(QStringLiteral("Greeting"), {.name = "ignored", .text = "hi"});
        QCOMPARE(library.Items().size(), std::size_t{1});
        QVERIFY(library.IsFromUser(QStringLiteral("Greeting")));
        QVERIFY(library.WouldReplace(QStringLiteral("Greeting")));
        QCOMPARE(library.Find(QStringLiteral("Greeting"))->entry.text, std::string("hi"));
        QCOMPARE(library.Find(QStringLiteral("Greeting"))->path, mFolder->filePath(QStringLiteral("Greeting.json")));

        // The built-in entry comes back without the file.
        library.Delete(QStringLiteral("Greeting"));
        QVERIFY(!library.IsFromUser(QStringLiteral("Greeting")));
        QCOMPARE(library.Find(QStringLiteral("Greeting"))->entry.text, std::string("hello"));
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, library.Delete(QStringLiteral("Greeting")));
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, library.Delete(QStringLiteral("Missing")));
    }

    void TestAFileWithoutANameTakesTheNameOfTheFile() const
    {
        Write(QStringLiteral("Farewell.json"), "|bye");
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("has no `name` field")));
        const Library library = Open();
        QVERIFY(library.IsFromUser(QStringLiteral("Farewell")));
        QCOMPARE(library.Find(QStringLiteral("Farewell"))->entry.name, std::string("Farewell"));
    }

    void TestAnEntryStaysInItsFileIfThatHasAnotherName()
    {
        Write(QStringLiteral("a.json"), "Renamed|old");
        Library library = Open();

        library.Save(QStringLiteral("Renamed"), {.name = {}, .text = "new"});
        QCOMPARE(library.Find(QStringLiteral("Renamed"))->entry.text, std::string("new"));
        QCOMPARE(QDir(mFolder->path()).entryList(QDir::Files), QStringList{QStringLiteral("a.json")});

        library.Delete(QStringLiteral("Renamed"));
        QVERIFY(library.Find(QStringLiteral("Renamed")) == nullptr);
        QVERIFY(QDir(mFolder->path()).isEmpty());
    }

    void TestTheFirstOfTwoFilesWithOneNameWins() const
    {
        Write(QStringLiteral("a.json"), "Twice|first");
        Write(QStringLiteral("b.json"), "Twice|second");
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("already taken")));
        const Library library = Open();
        QCOMPARE(library.Find(QStringLiteral("Twice"))->entry.text, std::string("first"));
    }

    void TestABrokenFileIsLeftOutAndStillCountsAsAFile() const
    {
        Write(QStringLiteral("broken.json"), "no bar here");
        Write(QStringLiteral("good.json"), "good|yes");
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("Failed to parse user note")));
        const Library library = Open();
        QCOMPARE(library.Items().size(), std::size_t{2});
        QVERIFY(library.Find(QStringLiteral("good")) != nullptr);
        QVERIFY(library.Find(QStringLiteral("broken")) == nullptr);
        // Saving under this name would overwrite the file that the user may want to repair.
        QVERIFY(library.WouldReplace(QStringLiteral("broken")));
    }

    void TestANameThatIsNoFileNameIsRefused_data()
    {
        QTest::addColumn<QString>("name");
        for (const char *name : {
                 "",    "..",  ".",   "../up", "a..b", "sub/dir", "a\\b",      "a:b", "a<b", "a>b",  "a\"b",
                 "a|b", "a?b", "a*b", " a",    "a ",   "a.",      "new\nline", "CON", "nul", "Lpt1",
             })
        {
            QTest::addRow("%s", QByteArray(name).toPercentEncoding().constData()) << QString::fromLatin1(name);
        }
    }

    void TestANameThatIsNoFileNameIsRefused()
    {
        QFETCH(const QString, name);
        Library library = Open();
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, library.Save(name, {.name = {}, .text = "x"}));
        QCOMPARE(QDir(mFolder->path()).entryList(QDir::Files).size(), 0);
    }

    static void TestTheMessageBeginsWithTheKind()
    {
        try
        {
            (void)logapp::SanitiseFileName({}, QStringLiteral("regex template"));
            QFAIL("an empty name has to be refused");
        }
        catch (const std::runtime_error &error)
        {
            QCOMPARE(QString::fromUtf8(error.what()), QStringLiteral("Regex template name must not be empty"));
        }
    }
};

QTEST_GUILESS_MAIN(UserFileLibraryTest)

#include "test_user_file_library.moc"
