/** Tests which themes ThemeStore finds, and how it saves those of the user. */

#include "theme/theme_store.hpp"

#include <loglib/support/theme.hpp>

#include <QDir>
#include <QFile>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QTest>

#include <algorithm>
#include <optional>
#include <stdexcept>

using namespace logapp;

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class ThemeStoreTest : public QObject
{
    Q_OBJECT

private:
    std::optional<QTemporaryDir> mFolder;

    void Write(const QString &file, const QByteArray &content) const
    {
        QFile out(mFolder->filePath(file));
        QVERIFY(out.open(QIODevice::WriteOnly));
        QCOMPARE(out.write(content), content.size());
    }

    [[nodiscard]] static std::optional<ThemeStore::Listing> ListingOf(const ThemeStore &store, const QString &name)
    {
        const QList<ThemeStore::Listing> listings = store.Available();
        const auto found = std::ranges::find(listings, name, &ThemeStore::Listing::name);
        return found != listings.end() ? std::optional(*found) : std::nullopt;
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

    void TestEveryBuiltInThemeHasItsLevelColors() const
    {
        const ThemeStore store(QDir(mFolder->path()));
        const QStringList builtins = {
            QStringLiteral("Light"),
            QStringLiteral("Dark"),
            QStringLiteral("GitHub Dark"),
            QStringLiteral("GitHub Light"),
            QStringLiteral("Material Dark"),
            QStringLiteral("Material Light"),
            QStringLiteral("Monokai Dark"),
            QStringLiteral("Monokai Light"),
            QStringLiteral("Solarized Dark"),
            QStringLiteral("Solarized Light"),
            QStringLiteral("Nord"),
            QStringLiteral("Dracula"),
            QStringLiteral("Tokyo Night"),
            QStringLiteral("Catppuccin Mocha"),
            QStringLiteral("Paper Light"),
        };
        for (const QString &name : builtins)
        {
            const std::optional<loglib::Theme> loaded = store.Load(name);
            QVERIFY2(loaded.has_value(), qUtf8Printable(name));
            QVERIFY2(!loaded->levels.empty(), qUtf8Printable(name));
            QVERIFY2(!loaded->levelsHighContrast.empty(), qUtf8Printable(name));
            QVERIFY2(!ListingOf(store, name)->fromUser, qUtf8Printable(name));
        }
    }

    void TestAThemeOfTheUserReplacesTheBuiltInOneWithItsName() const
    {
        Write(QStringLiteral("mine.json"), R"({"name": "Light", "kind": "dark"})");
        const ThemeStore store(QDir(mFolder->path()));

        const std::optional<ThemeStore::Listing> light = ListingOf(store, QStringLiteral("Light"));
        QVERIFY(light.has_value());
        QVERIFY(light->fromUser);
        QCOMPARE(light->kind, loglib::ThemeKind::Dark);
        QCOMPARE(store.Find(QStringLiteral("Light"))->path, mFolder->filePath(QStringLiteral("mine.json")));
    }

    void TestASavedThemeIsListedAsOneOfTheUser() const
    {
        ThemeStore store(QDir(mFolder->path()));
        loglib::Theme theme;
        theme.name = "ignored";
        store.Save(QStringLiteral("Sepia"), theme);

        QVERIFY(ListingOf(store, QStringLiteral("Sepia"))->fromUser);
        QCOMPARE(store.Load(QStringLiteral("Sepia"))->name, std::string("Sepia"));
        QVERIFY(QFile::exists(mFolder->filePath(QStringLiteral("Sepia.json"))));
    }

    void TestANameThatIsNoFileNameIsNotSaved() const
    {
        ThemeStore store(QDir(mFolder->path()));
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, store.Save(QStringLiteral("../evil"), {}));
        QCOMPARE(QDir(mFolder->path()).entryList(QDir::Files).size(), 0);
    }
};

QTEST_GUILESS_MAIN(ThemeStoreTest)

#include "test_theme_store.moc"
