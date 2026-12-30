// Unit tests for `ThemeControl`. Uses `QTEST_MAIN` so a real
// `QApplication` is alive and the production palette / style code
// path runs under test.

#include "dialogs/advanced_filter_editor.hpp"
#include "dialogs/export_dialog.hpp"
#include "test_window.hpp"
#include "theme/dark_outline_style.hpp"
#include "theme/system_color_scheme.hpp"
#include "theme/theme_control.hpp"

#include <loglib/config/anchor_entry.hpp>
#include <loglib/config/highlight_rule.hpp>
#include <loglib/core/log_level.hpp>
#include <loglib/support/theme.hpp>

#include <QApplication>
#include <QBrush>
#include <QColor>
#include <QDir>
#include <QFile>
#include <QGuiApplication>
#include <QImage>
#include <QLabel>
#include <QLayout>
#include <QPainter>
#include <QPalette>
#include <QPlainTextEdit>
#include <QScopedPointer>
#include <QSettings>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QString>
#include <QStringList>
#include <QStyle>
#include <QStyleFactory>
#include <QStyleOption>
#include <QTextBlock>
#include <QTextDocument>
#include <QTextLayout>
#include <QTextStream>
#include <QtTest/QtTest>
#include <Qt>

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>

using namespace apptest_support;

namespace
{

void WriteUserTheme(const QDir &dir, const QString &fileName, const QString &json)
{
    QFile file(dir.filePath(fileName));
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    QTextStream stream(&file);
    stream << json;
}

void RemoveAllUserThemes(const QDir &dir)
{
    const QStringList entries = dir.entryList(QStringList{QStringLiteral("*.json")}, QDir::Files);
    for (const QString &name : entries)
    {
        QFile::remove(dir.filePath(name));
    }
}

/** What the desktop reports and what the theme pinned. It outlives the theme that uses it. */
struct DesktopState
{
    Qt::ColorScheme scheme = Qt::ColorScheme::Light;
    std::optional<Qt::ColorScheme> pinned;
};

class FakeColorScheme : public SystemColorScheme
{
public:
    explicit FakeColorScheme(DesktopState &state)
        : mState(state)
    {
    }

    [[nodiscard]] Qt::ColorScheme Current() const override
    {
        return mState.pinned.value_or(mState.scheme);
    }

    void Pin(Qt::ColorScheme scheme) override
    {
        mState.pinned = scheme;
    }

    void Release() override
    {
        mState.pinned.reset();
    }

private:
    DesktopState &mState;
};

/** The lowest contrast that WCAG accepts for text of normal size. */
constexpr double TEXT_CONTRAST = 4.5;

constexpr std::array ALL_LEVELS = {
    loglib::LogLevel::Unknown,
    loglib::LogLevel::Trace,
    loglib::LogLevel::Debug,
    loglib::LogLevel::Info,
    loglib::LogLevel::Warn,
    loglib::LogLevel::Error,
    loglib::LogLevel::Fatal,
};

QString NameOf(loglib::LogLevel level)
{
    const std::string_view name = loglib::CanonicalLevelName(level);
    return QString::fromUtf8(name.data(), static_cast<qsizetype>(name.size()));
}

} // namespace

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class ThemeControlTest : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase()
    {
        // Sandbox QStandardPaths so AppDataLocation points to a
        // per-test temp folder, not the real user profile.
        QStandardPaths::setTestModeEnabled(true);
        QCoreApplication::setOrganizationName("jan-moravec");
        QCoreApplication::setApplicationName("StructuredLogViewerTest");
    }

    void init()
    {
        // Reset to a known baseline: faked Light OS, empty user
        // themes folder, persisted Auto selection. Capture the
        // entry-time style so `cleanup()` can restore it after
        // tests that pin `app.qtStyle`.
        if (qApp != nullptr && qApp->style() != nullptr)
        {
            mInitStyleName = StyleName(qApp->style());
        }
        QSettings().clear();
        RemoveAllUserThemes(ThemeControl::UserThemesDir());

        // Construct a fresh ThemeControl per test. The ctor runs
        // discovery + apply, mirroring what `main()` does after
        // `QApplication`.
        mDesktop = DesktopState{};
        CreateTheme();
    }

    void cleanup()
    {
        // Tear down the per-test ThemeControl before restoring the
        // process-wide style: any pending signal connections drop
        // with it and can't fire during cleanup.
        mTheme.reset();

        // Restore the entry-time style so a follow-on test doesn't
        // inherit a `qtStyle: "fusion"` override.
        if (qApp != nullptr && !mInitStyleName.isEmpty() && qApp->style() != nullptr &&
            StyleName(qApp->style()).compare(mInitStyleName, Qt::CaseInsensitive) != 0)
        {
            if (QStyle *style = QStyleFactory::create(mInitStyleName); style != nullptr)
            {
                qApp->setStyle(style);
            }
        }
    }

    void cleanupTestCase()
    {
        QSettings().clear();
        RemoveAllUserThemes(ThemeControl::UserThemesDir());

        // Reset the palette to the current style's standard
        // palette so a follow-on test binary starts clean.
        if (qApp != nullptr && qApp->style() != nullptr)
        {
            qApp->setPalette(qApp->style()->standardPalette());
        }
    }

    /// Auto + light OS scheme -> built-in Light.
    void TestAutoLightPalettePicksLight()
    {
        mDesktop.scheme = Qt::ColorScheme::Light;
        TestSettings().SetTheme(QString::fromLatin1(ThemeControl::AUTO_TOKEN));
        mTheme->Reevaluate();

        QCOMPARE(QString::fromStdString(mTheme->Active().name), QStringLiteral("Light"));
        QCOMPARE(mTheme->Active().kind, loglib::ThemeKind::Light);
    }

    /// Auto + dark OS scheme -> built-in Dark.
    void TestAutoDarkPalettePicksDark()
    {
        mDesktop.scheme = Qt::ColorScheme::Dark;
        TestSettings().SetTheme(QString::fromLatin1(ThemeControl::AUTO_TOKEN));
        mTheme->Reevaluate();

        QCOMPARE(QString::fromStdString(mTheme->Active().name), QStringLiteral("Dark"));
        QCOMPARE(mTheme->Active().kind, loglib::ThemeKind::Dark);
    }

    /// Explicit selection wins over the OS scheme.
    void TestExplicitSelectionOverridesPalette()
    {
        mDesktop.scheme = Qt::ColorScheme::Light;
        TestSettings().SetTheme(QStringLiteral("Dark"));

        QCOMPARE(QString::fromStdString(mTheme->Active().name), QStringLiteral("Dark"));
    }

    /// A user file whose `name` matches a built-in shadows it
    /// everywhere, including Auto mode.
    void TestUserThemeShadowsBuiltin()
    {
        const QDir userDir = ThemeControl::UserThemesDir();
        constexpr auto OVERRIDE_FG = "#123456";
        WriteUserTheme(
            userDir,
            QStringLiteral("light.json"),
            QStringLiteral(R"({
                "name": "Light",
                "kind": "light",
                "levels": { "Info": { "foreground": "%1" } },
                "table": {},
                "app": {}
            })")
                .arg(QString::fromLatin1(OVERRIDE_FG))
        );

        mTheme->ReloadAll();
        const loglib::Theme &active = mTheme->Active();
        QCOMPARE(QString::fromStdString(active.name), QStringLiteral("Light"));
        const loglib::LevelStyle infoStyle = loglib::StyleForLevel(active, loglib::LogLevel::Info);
        QVERIFY(infoStyle.foreground.has_value());
        QCOMPARE(QString::fromStdString(*infoStyle.foreground), QString::fromLatin1(OVERRIDE_FG));

        // The listing must mark the entry `fromUser` so the UI
        // can annotate it.
        const auto listings = mTheme->AvailableThemes();
        bool foundUserLight = false;
        for (const auto &entry : listings)
        {
            if (entry.name == QStringLiteral("Light"))
            {
                foundUserLight = entry.fromUser;
                break;
            }
        }
        QVERIFY2(foundUserLight, "user-authored Light theme should shadow the built-in");
    }

    /// A non-colliding user theme appears in the listing without
    /// affecting auto resolution.
    void TestUserThemeAppearsInListing()
    {
        const QDir userDir = ThemeControl::UserThemesDir();
        WriteUserTheme(userDir, QStringLiteral("Solarized.json"), QStringLiteral(R"({
                "name": "Solarized",
                "kind": "light",
                "levels": {},
                "table": {},
                "app": {}
            })"));
        mTheme->ReloadAll();

        const auto listings = mTheme->AvailableThemes();
        const bool present = std::any_of(listings.begin(), listings.end(), [](const auto &entry) {
            return entry.name == QStringLiteral("Solarized") && entry.fromUser;
        });
        QVERIFY2(present, "user theme should appear in AvailableThemes()");

        // Auto still picks the built-in Light, not the new user
        // theme.
        mDesktop.scheme = Qt::ColorScheme::Light;
        TestSettings().SetTheme(QString::fromLatin1(ThemeControl::AUTO_TOKEN));
        mTheme->Reevaluate();
        QCOMPARE(QString::fromStdString(mTheme->Active().name), QStringLiteral("Light"));

        // Explicit selection of the user theme works.
        TestSettings().SetTheme(QStringLiteral("Solarized"));
        QCOMPARE(QString::fromStdString(mTheme->Active().name), QStringLiteral("Solarized"));
    }

    /// A selection change that actually flips the resolved theme
    /// fires `themeChanged` exactly once.
    void TestSelectionChangeFiresSignal()
    {
        TestSettings().SetTheme(QStringLiteral("Light"));
        const QSignalSpy spy(mTheme.data(), &ThemeControl::themeChanged);
        QVERIFY(spy.isValid());

        TestSettings().SetTheme(QStringLiteral("Dark"));
        QCOMPARE(spy.count(), 1);
        QCOMPARE(QString::fromStdString(mTheme->Active().name), QStringLiteral("Dark"));

        // Re-selecting the same theme is a no-op.
        TestSettings().SetTheme(QStringLiteral("Dark"));
        QCOMPARE(spy.count(), 1);
    }

    /// On the Light preset: Info defers to the palette, Error has
    /// a brush, Fatal is bold.
    void TestBrushLookups()
    {
        TestSettings().SetTheme(QStringLiteral("Light"));

        const QBrush infoFg = mTheme->ForegroundFor(loglib::LogLevel::Info);
        QCOMPARE(infoFg.style(), Qt::NoBrush);

        const QBrush errorFg = mTheme->ForegroundFor(loglib::LogLevel::Error);
        QVERIFY(errorFg.style() != Qt::NoBrush);
        QVERIFY(errorFg.color().isValid());

        const QFont fatalFont = mTheme->FontFor(loglib::LogLevel::Fatal);
        QVERIFY(fatalFont.bold());
    }

    /// Regression: Force "Light" -> Auto on a light OS must drop
    /// the pinned color scheme, even though the
    /// resolved theme name doesn't change.
    void TestForceToAutoSameResolvedName()
    {
        mDesktop.scheme = Qt::ColorScheme::Light;
        TestSettings().SetTheme(QStringLiteral("Light"));
        QVERIFY2(mDesktop.pinned.has_value(), "Force-mode must pin the colour scheme");

        TestSettings().SetTheme(QString::fromLatin1(ThemeControl::AUTO_TOKEN));
        // Resolved theme stays Light, but the override must drop
        // so OS flips can drive `colorSchemeChanged`.
        QCOMPARE(QString::fromStdString(mTheme->Active().name), QStringLiteral("Light"));
        QVERIFY2(
            !mDesktop.pinned.has_value(),
            "Auto mode must release the pinned color scheme even when the "
            "resolved theme name didn't change"
        );
    }

    /// Regression: Force "Dark" -> Auto on a light OS must resolve
    /// to Light. The cross-kind variant of
    /// `TestForceToAutoSameResolvedName`.
    void TestForceDarkToAutoLightOsPicksLight()
    {
        mDesktop.scheme = Qt::ColorScheme::Light;
        TestSettings().SetTheme(QStringLiteral("Dark"));
        QCOMPARE(QString::fromStdString(mTheme->Active().name), QStringLiteral("Dark"));
        QVERIFY(mDesktop.pinned.has_value());

        TestSettings().SetTheme(QString::fromLatin1(ThemeControl::AUTO_TOKEN));
        QCOMPARE(QString::fromStdString(mTheme->Active().name), QStringLiteral("Light"));
        QVERIFY2(!mDesktop.pinned.has_value(), "Auto mode must release the Force-mode colour-scheme override");
    }

    /// Symmetric regression: Force "Light" -> Auto on a dark OS
    /// must resolve to Dark.
    void TestForceLightToAutoDarkOsPicksDark()
    {
        mDesktop.scheme = Qt::ColorScheme::Dark;
        TestSettings().SetTheme(QStringLiteral("Light"));
        QCOMPARE(QString::fromStdString(mTheme->Active().name), QStringLiteral("Light"));
        QVERIFY(mDesktop.pinned.has_value());

        TestSettings().SetTheme(QString::fromLatin1(ThemeControl::AUTO_TOKEN));
        QCOMPARE(QString::fromStdString(mTheme->Active().name), QStringLiteral("Dark"));
        QVERIFY(!mDesktop.pinned.has_value());
    }

    /// Regression: Force-Light on light OS -> OS flips to dark
    /// (suppressed by our override) -> back to Auto must resolve
    /// to Dark, not stick on Light.
    void TestForceModeOsFlipResolvesAutoCorrectly()
    {
        mDesktop.scheme = Qt::ColorScheme::Light;
        TestSettings().SetTheme(QStringLiteral("Light"));
        QVERIFY(mDesktop.pinned.has_value());
        QCOMPARE(QString::fromStdString(mTheme->Active().name), QStringLiteral("Light"));

        // OS flips to dark while Force is held, which hides it.
        mDesktop.scheme = Qt::ColorScheme::Dark;

        TestSettings().SetTheme(QString::fromLatin1(ThemeControl::AUTO_TOKEN));
        QCOMPARE(QString::fromStdString(mTheme->Active().name), QStringLiteral("Dark"));
        QVERIFY(!mDesktop.pinned.has_value());
    }

    /// Auto with `Qt::ColorScheme::Unknown` (minimal Linux CI with
    /// no platform theme) defaults to Light, not Dark.
    void TestAutoUnknownOsPicksLight()
    {
        mDesktop.scheme = Qt::ColorScheme::Unknown;
        TestSettings().SetTheme(QString::fromLatin1(ThemeControl::AUTO_TOKEN));
        mTheme->Reevaluate();

        QCOMPARE(QString::fromStdString(mTheme->Active().name), QStringLiteral("Light"));
    }

    /// `SaveUserTheme` rejects unsafe names so a path like
    /// `../evil` can't write outside `UserThemesDir`.
    void TestSaveUserThemeRejectsBadName()
    {
        loglib::Theme theme;
        theme.name = "ignored";

        QVERIFY_THROWS_EXCEPTION(std::runtime_error, mTheme->SaveUserTheme(QStringLiteral("../evil"), theme));
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, mTheme->SaveUserTheme(QStringLiteral("sub/dir/theme"), theme));
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, mTheme->SaveUserTheme(QStringLiteral(""), theme));
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, mTheme->SaveUserTheme(QStringLiteral("CON"), theme));
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, mTheme->SaveUserTheme(QStringLiteral("nul"), theme));
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, mTheme->SaveUserTheme(QStringLiteral(".."), theme));
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, mTheme->SaveUserTheme(QStringLiteral("contains\nnewline"), theme));
        // Trailing `.` / ` ` would silently collide on Win32.
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, mTheme->SaveUserTheme(QStringLiteral("Dark."), theme));
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, mTheme->SaveUserTheme(QStringLiteral("Dark "), theme));
        // A plain name must round-trip through the index.
        mTheme->SaveUserTheme(QStringLiteral("Sepia"), theme);
        mTheme->ReloadAll();
        const auto listings = mTheme->AvailableThemes();
        const bool present = std::any_of(listings.begin(), listings.end(), [](const auto &entry) {
            return entry.name == QStringLiteral("Sepia") && entry.fromUser;
        });
        QVERIFY2(present, "valid user theme should round-trip through SaveUserTheme + ReloadAll");
    }

    /// `ReloadAll` with no on-disk edits must not emit
    /// `themeChanged` (byte-equal fast-path).
    void TestReloadAllSkipsWhenUnchanged()
    {
        TestSettings().SetTheme(QStringLiteral("Light"));
        const QSignalSpy spy(mTheme.data(), &ThemeControl::themeChanged);
        QVERIFY(spy.isValid());

        mTheme->ReloadAll();
        QCOMPARE(spy.count(), 0);
    }

    /// A theme with an unknown `app.qtStyle` must not crash and
    /// must leave the previous style in place.
    void TestMissingStyleFactoryFallback()
    {
        const QDir userDir = ThemeControl::UserThemesDir();
        WriteUserTheme(userDir, QStringLiteral("BadStyle.json"), QStringLiteral(R"({
                "name": "BadStyle",
                "kind": "light",
                "levels": {},
                "table": {},
                "chrome": {},
                "app": { "qtStyle": "NonexistentStyle12345" }
            })"));
        mTheme->ReloadAll();

        const QString priorStyle = StyleName(qApp->style());
        TestSettings().SetTheme(QStringLiteral("BadStyle"));

        QCOMPARE(QString::fromStdString(mTheme->Active().name), QStringLiteral("BadStyle"));
        // Unknown style -> apply path skips `setStyle`.
        QCOMPARE(StyleName(qApp->style()), priorStyle);
    }

    /** The outline of an empty checkbox has a contrast of at least 3:1 to its surroundings in every dark theme. */
    void TestCheckBoxOutlineIsVisibleInDarkThemes()
    {
        for (const char *name : {
                 "Dark",
                 "GitHub Dark",
                 "Material Dark",
                 "Monokai Dark",
                 "Solarized Dark",
                 "Nord",
                 "Dracula",
                 "Tokyo Night",
                 "Catppuccin Mocha",
             })
        {
            TestSettings().SetTheme(QString::fromLatin1(name));
            QCOMPARE(QString::fromStdString(mTheme->Active().name), QString::fromLatin1(name));

            constexpr int SIZE = 14;
            QImage image(SIZE, SIZE, QImage::Format_ARGB32_Premultiplied);
            const QPalette palette = QApplication::palette();
            image.fill(palette.color(QPalette::Window));
            QStyleOptionButton option;
            option.rect = image.rect();
            option.palette = palette;
            option.state = QStyle::State_Enabled | QStyle::State_Off;
            QPainter painter(&image);
            qApp->style()->drawPrimitive(QStyle::PE_IndicatorCheckBox, &option, &painter);
            painter.end();

            const double ratio =
                ThemeControl::ContrastRatio(image.pixelColor(0, SIZE / 2), palette.color(QPalette::Window));
            QVERIFY2(ratio >= 3.0, qPrintable(QStringLiteral("%1: %2").arg(QLatin1String(name)).arg(ratio)));
        }
    }

    /// Regression: a theme that omits `app.fontFamily` must
    /// restore the startup font rather than inherit the previous
    /// theme's. Same contract for `app.qtStyle`.
    void TestRevertToStartupFontWhenThemeOmitsField()
    {
        const QFont startupFont = qApp->font();
        const QString startupStyleName = StyleName(qApp->style());

        // Bump the point size so the revert is observable even
        // when CI font substitution lands on the startup family.
        const int pinnedPointSize = startupFont.pointSize() + 2;
        const QDir userDir = ThemeControl::UserThemesDir();
        WriteUserTheme(
            userDir,
            QStringLiteral("FontPin.json"),
            QStringLiteral(R"({
                "name": "FontPin",
                "kind": "light",
                "levels": {},
                "table": {},
                "chrome": {},
                "app": { "qtStyle": "fusion", "fontFamily": "Courier New", "fontSize": %1 }
            })")
                .arg(pinnedPointSize)
        );
        mTheme->ReloadAll();

        TestSettings().SetTheme(QStringLiteral("FontPin"));
        // Assert size, not family -- fontconfig substitution can
        // remap "Courier New" on minimal Linux images.
        QCOMPARE(qApp->font().pointSize(), pinnedPointSize);

        // Switch to a theme without font fields -> startup font.
        TestSettings().SetTheme(QStringLiteral("Light"));
        QCOMPARE(qApp->font().family(), startupFont.family());
        QCOMPARE(qApp->font().pointSize(), startupFont.pointSize());

        // Sanity-check the style apply path doesn't crash.
        QVERIFY(!StyleName(qApp->style()).isEmpty());
        Q_UNUSED(startupStyleName);
    }

    /** An unknown theme in the settings is ignored but not removed, because its file may come back. */
    void TestStaleSelectionFallsThroughToAuto()
    {
        TestSettings().SetTheme(QStringLiteral("NotARealTheme"));
        CreateTheme();

        QCOMPARE(QString::fromStdString(mTheme->Active().name), QStringLiteral("Light"));
        QCOMPARE(mTheme->ActiveSelection(), QString());
        QCOMPARE(TestSettings().Theme(), QStringLiteral("NotARealTheme"));
    }

    /// Regression: `SaveUserTheme` on the currently-resolved name
    /// must surface the new bytes (and emit `themeChanged`)
    /// without a manual `ReloadAll`. Saves of inactive themes
    /// must not re-resolve.
    void TestSaveUserThemeRefreshesActive()
    {
        mDesktop.scheme = Qt::ColorScheme::Light;
        TestSettings().SetTheme(QStringLiteral("Light"));
        QCOMPARE(QString::fromStdString(mTheme->Active().name), QStringLiteral("Light"));

        loglib::Theme override = mTheme->Active();
        constexpr auto OVERRIDE_FG = "#C0FFEE";
        override.levels["Info"] = loglib::LevelStyle{.foreground = OVERRIDE_FG};

        QSignalSpy spy(mTheme.data(), &ThemeControl::themeChanged);
        QVERIFY(spy.isValid());
        mTheme->SaveUserTheme(QStringLiteral("Light"), override);

        // `Active()` now reflects the freshly-saved bytes.
        const loglib::LevelStyle infoStyle = loglib::StyleForLevel(mTheme->Active(), loglib::LogLevel::Info);
        QVERIFY(infoStyle.foreground.has_value());
        QCOMPARE(QString::fromStdString(*infoStyle.foreground), QString::fromLatin1(OVERRIDE_FG));
        QCOMPARE(spy.count(), 1);

        // Saving an unrelated theme must not fire `themeChanged`.
        loglib::Theme inactive;
        inactive.name = "Solarized";
        inactive.kind = loglib::ThemeKind::Light;
        spy.clear();
        mTheme->SaveUserTheme(QStringLiteral("Solarized"), inactive);
        QCOMPARE(spy.count(), 0);
    }

    /// Picking a built-in theme flips `HasLevelColumnOverride()`
    /// on and populates the per-level caches.
    void TestBuiltinThemeOptsIntoIconMode()
    {
        TestSettings().SetTheme(QStringLiteral("Dark"));

        QVERIFY(mTheme->HasLevelColumnOverride());
        // Built-in dark.json sets icons for all seven levels.
        QVERIFY(!mTheme->IconFor(loglib::LogLevel::Info).isNull());
        QVERIFY(!mTheme->IconFor(loglib::LogLevel::Warn).isNull());
        QVERIFY(!mTheme->IconFor(loglib::LogLevel::Fatal).isNull());
        QVERIFY(!mTheme->IconFor(loglib::LogLevel::Unknown).isNull());
        // dark.json: pillBackground for Info..Fatal only.
        QVERIFY(mTheme->PillBackgroundFor(loglib::LogLevel::Info).style() != Qt::NoBrush);
        QVERIFY(mTheme->PillBackgroundFor(loglib::LogLevel::Warn).style() != Qt::NoBrush);
        QVERIFY(mTheme->PillBackgroundFor(loglib::LogLevel::Trace).style() == Qt::NoBrush);
        QVERIFY(mTheme->PillBackgroundFor(loglib::LogLevel::Unknown).style() == Qt::NoBrush);
        // PillForeground always resolves via the fallback chain.
        QVERIFY(mTheme->PillForegroundFor(loglib::LogLevel::Info).style() != Qt::NoBrush);
        // dark.json: no header text override, but ships a `headerIcon`.
        QVERIFY(!mTheme->LevelColumnHeaderTextOverride().has_value());
        QVERIFY(!mTheme->LevelColumnHeaderIcon().isNull());
    }

    /// A theme without `levelColumnOverride` keeps icon mode off
    /// and clears the per-level caches.
    void TestUserThemeWithoutOverrideTurnsIconModeOff()
    {
        const QDir userDir = ThemeControl::UserThemesDir();
        WriteUserTheme(userDir, QStringLiteral("plain.json"), QStringLiteral(R"({
                "name": "Plain",
                "kind": "light",
                "levels": { "Info": { "foreground": "#222222" } },
                "table": {},
                "chrome": {},
                "app": {}
            })"));
        mTheme->ReloadAll();
        TestSettings().SetTheme(QStringLiteral("Plain"));

        QVERIFY(!mTheme->HasLevelColumnOverride());
        QVERIFY(mTheme->IconFor(loglib::LogLevel::Info).isNull());
        QVERIFY(mTheme->PillBackgroundFor(loglib::LogLevel::Info).style() == Qt::NoBrush);
        QVERIFY(!mTheme->LevelColumnHeaderTextOverride().has_value());
        QVERIFY(mTheme->LevelColumnHeaderIcon().isNull());
    }

    /// Switching from an icon theme to a plain theme scrubs the
    /// per-level caches.
    void TestSwitchAwayFromIconThemeClearsCaches()
    {
        TestSettings().SetTheme(QStringLiteral("Dark"));
        QVERIFY(mTheme->HasLevelColumnOverride());
        QVERIFY(!mTheme->IconFor(loglib::LogLevel::Info).isNull());

        const QDir userDir = ThemeControl::UserThemesDir();
        WriteUserTheme(userDir, QStringLiteral("plain.json"), QStringLiteral(R"({
                "name": "Plain",
                "kind": "light",
                "levels": {},
                "table": {},
                "chrome": {},
                "app": {}
            })"));
        mTheme->ReloadAll();
        TestSettings().SetTheme(QStringLiteral("Plain"));

        QVERIFY(!mTheme->HasLevelColumnOverride());
        QVERIFY(mTheme->IconFor(loglib::LogLevel::Info).isNull());
        QVERIFY(mTheme->PillBackgroundFor(loglib::LogLevel::Warn).style() == Qt::NoBrush);
    }

    /// `header: ""` means "no header text" and must round-trip
    /// as a present-but-empty optional.
    void TestThemeHeaderOverrideRoundTripIncludingEmptyString()
    {
        const QDir userDir = ThemeControl::UserThemesDir();
        WriteUserTheme(userDir, QStringLiteral("blank_header.json"), QStringLiteral(R"({
                "name": "BlankHeader",
                "kind": "light",
                "levels": {},
                "table": {},
                "chrome": {},
                "app": {},
                "levelColumnOverride": {
                    "header": "",
                    "headerIcon": ":/icons/level-info.svg",
                    "levels": {
                        "Info": { "icon": ":/icons/level-info.svg" }
                    }
                }
            })"));
        mTheme->ReloadAll();
        TestSettings().SetTheme(QStringLiteral("BlankHeader"));

        QVERIFY(mTheme->HasLevelColumnOverride());
        const std::optional<QString> headerText = mTheme->LevelColumnHeaderTextOverride();
        QVERIFY(headerText.has_value());
        QVERIFY(headerText->isEmpty());
        QVERIFY(!mTheme->LevelColumnHeaderIcon().isNull());
    }

    /// A `..` icon path is rejected at cache-build time. The
    /// theme still has an override block (so icon mode is on),
    /// but `IconFor` returns null and the cell paints blank.
    void TestThemeControlRejectsParentPathTraversal()
    {
        const QDir userDir = ThemeControl::UserThemesDir();
        WriteUserTheme(userDir, QStringLiteral("traversal.json"), QStringLiteral(R"({
                "name": "Traversal",
                "kind": "light",
                "levels": {},
                "table": {},
                "chrome": {},
                "app": {},
                "levelColumnOverride": {
                    "levels": {
                        "Info":  { "icon": "../../../etc/passwd" },
                        "Warn":  { "icon": ":/icons/level-warn.svg" }
                    }
                }
            })"));
        mTheme->ReloadAll();
        TestSettings().SetTheme(QStringLiteral("Traversal"));

        QVERIFY(mTheme->HasLevelColumnOverride());
        // Traversal path was rejected -> null icon. Sibling level
        // with a clean path still resolves.
        QVERIFY(mTheme->IconFor(loglib::LogLevel::Info).isNull());
        QVERIFY(!mTheme->IconFor(loglib::LogLevel::Warn).isNull());
    }

    /// Backslash escapes (`..\..\`) are caught too, because
    /// `QDir::cleanPath` normalises separators first. Pins
    /// cross-platform behaviour against future cleanup-helper
    /// swaps.
    void TestThemeControlRejectsBackslashTraversal()
    {
        const QDir userDir = ThemeControl::UserThemesDir();
        WriteUserTheme(userDir, QStringLiteral("traversal_backslash.json"), QStringLiteral(R"({
                "name": "TraversalBackslash",
                "kind": "light",
                "levels": {},
                "table": {},
                "chrome": {},
                "app": {},
                "levelColumnOverride": {
                    "levels": {
                        "Info":  { "icon": "..\\..\\..\\etc\\passwd" },
                        "Warn":  { "icon": ":/icons/level-warn.svg" }
                    }
                }
            })"));
        mTheme->ReloadAll();
        TestSettings().SetTheme(QStringLiteral("TraversalBackslash"));

        QVERIFY(mTheme->HasLevelColumnOverride());
        QVERIFY(mTheme->IconFor(loglib::LogLevel::Info).isNull());
        QVERIFY(!mTheme->IconFor(loglib::LogLevel::Warn).isNull());
    }

    /// A bare `..` segment is rejected too (the guard catches it
    /// via an explicit equality check after `cleanPath`).
    void TestThemeControlRejectsBareParentSegment()
    {
        const QDir userDir = ThemeControl::UserThemesDir();
        WriteUserTheme(userDir, QStringLiteral("traversal_bare.json"), QStringLiteral(R"({
                "name": "TraversalBare",
                "kind": "light",
                "levels": {},
                "table": {},
                "chrome": {},
                "app": {},
                "levelColumnOverride": {
                    "levels": {
                        "Info":  { "icon": ".." },
                        "Warn":  { "icon": ":/icons/level-warn.svg" }
                    }
                }
            })"));
        mTheme->ReloadAll();
        TestSettings().SetTheme(QStringLiteral("TraversalBare"));

        QVERIFY(mTheme->HasLevelColumnOverride());
        QVERIFY(mTheme->IconFor(loglib::LogLevel::Info).isNull());
        QVERIFY(!mTheme->IconFor(loglib::LogLevel::Warn).isNull());
    }

    /// Every built-in theme parses cleanly and ships non-empty
    /// `levels` + `levelsHighContrast` maps. Catches typos at
    /// test time rather than at theme-pick time.
    void TestThemeControlBuiltInThemesAreWellFormed()
    {
        const auto listings = mTheme->AvailableThemes();
        // Not pinned exactly so adding a built-in doesn't break
        // this test; we expect at least the 15 named themes.
        QVERIFY(listings.size() >= 15);

        const QStringList expected = {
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
        for (const QString &name : expected)
        {
            const auto loaded = mTheme->Load(name);
            QVERIFY2(loaded.has_value(), qUtf8Printable(QStringLiteral("missing built-in: ") + name));
            QVERIFY2(!loaded->levels.empty(), qUtf8Printable(QStringLiteral("built-in has empty levels: ") + name));
            QVERIFY2(
                !loaded->levelsHighContrast.empty(),
                qUtf8Printable(QStringLiteral("built-in has empty levelsHighContrast: ") + name)
            );
        }
    }

    /// `SetHighContrast(true)` swaps in `levelsHighContrast`
    /// brushes, `false` restores the subtle defaults, and
    /// repeated values are no-ops.
    void TestThemeControlHighContrastTogglesBrushes()
    {
        const QDir userDir = ThemeControl::UserThemesDir();
        WriteUserTheme(userDir, QStringLiteral("highContrast.json"), QStringLiteral(R"({
                "name": "HighContrastFixture",
                "kind": "dark",
                "levels": {
                    "Error": { "foreground": "#FCA5A5", "background": "#352121" }
                },
                "levelsHighContrast": {
                    "Error": { "foreground": "#FCA5A5", "background": "#4C1D1D" }
                },
                "table": {},
                "chrome": {},
                "app": {}
            })"));
        mTheme->ReloadAll();
        TestSettings().SetTheme(QStringLiteral("HighContrastFixture"));
        // Start from a known default.
        TestSettings().SetHighContrastLevels(false);

        QVERIFY(mTheme->HasLevelsHighContrast());
        QVERIFY(!mTheme->IsHighContrast());
        QCOMPARE(mTheme->BackgroundFor(loglib::LogLevel::Error).color(), QColor(QStringLiteral("#352121")));

        const QSignalSpy spy(mTheme.get(), &ThemeControl::themeChanged);
        TestSettings().SetHighContrastLevels(true);
        QCOMPARE(spy.count(), 1);
        QVERIFY(mTheme->IsHighContrast());
        QCOMPARE(mTheme->BackgroundFor(loglib::LogLevel::Error).color(), QColor(QStringLiteral("#4C1D1D")));

        // Idempotent: same value -> no signal, no rebuild.
        TestSettings().SetHighContrastLevels(true);
        QCOMPARE(spy.count(), 1);

        TestSettings().SetHighContrastLevels(false);
        QCOMPARE(spy.count(), 2);
        QCOMPARE(mTheme->BackgroundFor(loglib::LogLevel::Error).color(), QColor(QStringLiteral("#352121")));
    }

    /// Sparse `levelsHighContrast` falls back to `levels`
    /// per-level: only overridden entries change when on.
    void TestThemeControlHighContrastSparseFallback()
    {
        const QDir userDir = ThemeControl::UserThemesDir();
        WriteUserTheme(userDir, QStringLiteral("sparseContrast.json"), QStringLiteral(R"({
                "name": "SparseContrast",
                "kind": "dark",
                "levels": {
                    "Warn":  { "foreground": "#FCD34D", "background": "#272620" },
                    "Error": { "foreground": "#FCA5A5", "background": "#352121" }
                },
                "levelsHighContrast": {
                    "Error": { "foreground": "#FCA5A5", "background": "#4C1D1D" }
                },
                "table": {},
                "chrome": {},
                "app": {}
            })"));
        mTheme->ReloadAll();
        TestSettings().SetTheme(QStringLiteral("SparseContrast"));
        TestSettings().SetHighContrastLevels(true);

        // `Error` flips to the override.
        QCOMPARE(mTheme->BackgroundFor(loglib::LogLevel::Error).color(), QColor(QStringLiteral("#4C1D1D")));
        // `Warn` is absent from the override map -- keep the subtle bg.
        QCOMPARE(mTheme->BackgroundFor(loglib::LogLevel::Warn).color(), QColor(QStringLiteral("#272620")));
    }

    /// A theme without `levelsHighContrast` reports an empty map
    /// and `SetHighContrast` takes a fast path: no brush change
    /// and no `themeChanged()` cascade. The flag still flips so a
    /// later theme switch picks it up.
    void TestThemeControlHighContrastEmptyMap()
    {
        const QDir userDir = ThemeControl::UserThemesDir();
        WriteUserTheme(userDir, QStringLiteral("noContrast.json"), QStringLiteral(R"({
                "name": "NoContrast",
                "kind": "dark",
                "levels": {
                    "Error": { "foreground": "#FCA5A5", "background": "#352121" }
                },
                "table": {},
                "chrome": {},
                "app": {}
            })"));
        mTheme->ReloadAll();
        TestSettings().SetTheme(QStringLiteral("NoContrast"));

        QVERIFY(!mTheme->HasLevelsHighContrast());

        TestSettings().SetHighContrastLevels(false);
        const QColor before = mTheme->BackgroundFor(loglib::LogLevel::Error).color();
        // Attach the spy after settling so any rebuild from
        // `SetActiveSelection` doesn't pollute the count.
        const QSignalSpy themeChangedSpy(mTheme.data(), &ThemeControl::themeChanged);
        QVERIFY(themeChangedSpy.isValid());
        TestSettings().SetHighContrastLevels(true);
        const QColor after = mTheme->BackgroundFor(loglib::LogLevel::Error).color();
        QCOMPARE(before, after);
        QCOMPARE(themeChangedSpy.count(), 0);
        // Flag still flips so a later theme switch picks it up.
        QVERIFY(mTheme->IsHighContrast());
        // Toggling back: same fast path, no emit.
        TestSettings().SetHighContrastLevels(false);
        QCOMPARE(themeChangedSpy.count(), 0);
        QVERIFY(!mTheme->IsHighContrast());
    }

    /// `:/` qrc paths work for user themes too (the qrc
    /// namespace is shared).
    void TestThemeControlAcceptsQtResourcePath()
    {
        const QDir userDir = ThemeControl::UserThemesDir();
        WriteUserTheme(userDir, QStringLiteral("resource_path.json"), QStringLiteral(R"({
                "name": "ResourcePath",
                "kind": "light",
                "levels": {},
                "table": {},
                "chrome": {},
                "app": {},
                "levelColumnOverride": {
                    "levels": {
                        "Info":  { "icon": ":/icons/level-info.svg" },
                        "Warn":  { "icon": ":/icons/level-warn.svg" }
                    }
                }
            })"));
        mTheme->ReloadAll();
        TestSettings().SetTheme(QStringLiteral("ResourcePath"));

        QVERIFY(mTheme->HasLevelColumnOverride());
        QVERIFY(!mTheme->IconFor(loglib::LogLevel::Info).isNull());
        QVERIFY(!mTheme->IconFor(loglib::LogLevel::Warn).isNull());
    }

    static void TestErrorTextIsReadableOnLightAndDarkSurfaces()
    {
        for (const char *surface : {"#FFFFFF", "#F0F0F0", "#1E1E1E", "#2D2D30", "#000000"})
        {
            const QColor back{QLatin1String(surface)};
            const QColor text(ThemeControl::ErrorTextColorHex(back));
            QVERIFY2(ThemeControl::ContrastRatio(text, back) >= TEXT_CONTRAST, surface);
        }
    }

    static void TestContrastRatioFollowsTheGuideline()
    {
        QCOMPARE(ThemeControl::ContrastRatio(Qt::black, Qt::white), 21.0);
        QCOMPARE(ThemeControl::ContrastRatio(Qt::white, Qt::black), 21.0);
        QCOMPARE(ThemeControl::ContrastRatio(Qt::red, Qt::red), 1.0);
        // The lightest gray that is readable on white, a well-known value of the guideline.
        QVERIFY(ThemeControl::ContrastRatio(QColor(0x76, 0x76, 0x76), Qt::white) >= TEXT_CONTRAST);
        QVERIFY(ThemeControl::ContrastRatio(QColor(0x77, 0x77, 0x77), Qt::white) < TEXT_CONTRAST);
    }

    static void TestAnchorTextIsReadableOnAnyColor()
    {
        constexpr int STEP = 15;
        for (int red = 0; red <= 255; red += STEP)
        {
            for (int green = 0; green <= 255; green += STEP)
            {
                for (int blue = 0; blue <= 255; blue += STEP)
                {
                    const QColor back(red, green, blue);
                    const double contrast = ThemeControl::ContrastRatio(ThemeControl::ReadableTextOn(back), back);
                    QVERIFY2(contrast >= TEXT_CONTRAST, qPrintable(back.name()));
                }
            }
        }
    }

    void TestBuiltInThemesAreReadable()
    {
        QStringList problems;
        for (const ThemeControl::ThemeListing &listing : mTheme->AvailableThemes())
        {
            TestSettings().SetTheme(listing.name);
            for (const bool highContrast : {false, true})
            {
                TestSettings().SetHighContrastLevels(highContrast);
                problems += WeakColors(highContrast ? listing.name + QStringLiteral(", high contrast") : listing.name);
            }
        }
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join(QStringLiteral("; "))));
    }

    /** The notes keep the muted color of the theme, also when the theme changes while the dialog is open. */
    void TestNotesOfTheExportDialogFollowTheTheme()
    {
        TestSettings().SetTheme(QStringLiteral("Light"));
        const ExportDialog dialog(
            TestPrompts(), TestRemembered(), 2, 0, QStringLiteral("log"), QString(), /*isLiveTail=*/true
        );
        for (const char *theme : {"Light", "Nord", "Solarized Light", "Dark"})
        {
            TestSettings().SetTheme(QString::fromLatin1(theme));
            QCoreApplication::processEvents();
            const QColor muted = QApplication::palette().color(QPalette::PlaceholderText);
            for (const char *name : {"exportLiveTailNote", "exportRowSizeWarning"})
            {
                const auto *const note = dialog.findChild<QLabel *>(QString::fromLatin1(name));
                QVERIFY(note != nullptr);
                QCOMPARE(note->palette().color(note->foregroundRole()), muted);
            }
        }
    }

    static void TestHelpOfTheAdvancedFilterIsReadable()
    {
        TestSettings().SetTheme(QStringLiteral("Light"));
        AdvancedFilterEditor editor{loglib::TimeZoneContext()};
        const auto *const help = editor.findChild<QLabel *>(QStringLiteral("advancedFilterHelpLabel"));
        QVERIFY(help != nullptr);
        for (const char *theme : {"Light", "Nord"})
        {
            TestSettings().SetTheme(QString::fromLatin1(theme));
            QCoreApplication::processEvents();
            QCOMPARE(
                help->palette().color(help->foregroundRole()), QApplication::palette().color(QPalette::PlaceholderText)
            );
        }
        // The last lines of the help are not cut off.
        editor.layout()->activate();
        QVERIFY(help->height() >= help->heightForWidth(help->width()));
    }

    void TestChartShowsErrorsStrongerThanInfo()
    {
        for (const ThemeControl::ThemeListing &listing : mTheme->AvailableThemes())
        {
            TestSettings().SetTheme(listing.name);
            const QColor table = QApplication::palette().color(QPalette::Base);
            for (const bool highContrast : {false, true})
            {
                TestSettings().SetHighContrastLevels(highContrast);
                const auto contrast = [&](loglib::LogLevel level) {
                    return ThemeControl::ContrastRatio(mTheme->ChartColorFor(level), table);
                };
                const double info = contrast(loglib::LogLevel::Info);
                for (const loglib::LogLevel level :
                     {loglib::LogLevel::Warn, loglib::LogLevel::Error, loglib::LogLevel::Fatal})
                {
                    const QString what = QStringLiteral("%1, %2: %3, info: %4")
                                             .arg(listing.name, NameOf(level))
                                             .arg(contrast(level))
                                             .arg(info);
                    QVERIFY2(contrast(level) > info, qPrintable(what));
                    QVERIFY2(contrast(level) >= ThemeControl::SHAPE_CONTRAST, qPrintable(what));
                }
                QVERIFY2(info > contrast(loglib::LogLevel::Debug), qPrintable(listing.name));
                QVERIFY2(
                    mTheme->ChartColorFor(loglib::LogLevel::Fatal) != mTheme->ChartColorFor(loglib::LogLevel::Error),
                    qPrintable(listing.name)
                );
                // Red and yellow look alike to many people with color blindness, so the brightness has to differ too.
                constexpr double BRIGHTNESS_RATIO = 1.25;
                const double ratio = ThemeControl::ContrastRatio(
                    mTheme->ChartColorFor(loglib::LogLevel::Warn), mTheme->ChartColorFor(loglib::LogLevel::Error)
                );
                QVERIFY2(ratio >= BRIGHTNESS_RATIO, qPrintable(QStringLiteral("%1: %2").arg(listing.name).arg(ratio)));
            }
        }
    }

    void TestAUserThemeWithoutNewValuesHasReadableLinks()
    {
        // Mid gray surfaces are the hardest to read a color on.
        WriteUserTheme(ThemeControl::UserThemesDir(), QStringLiteral("links.json"), QStringLiteral(R"({
            "name": "Links",
            "kind": "dark",
            "table": { "background": "#3A3A3A", "alternateRowBackground": "#444444" },
            "chrome": { "window": "#505050" }
        })"));
        mTheme->ReloadAll();
        TestSettings().SetTheme(QStringLiteral("Links"));
        const QPalette palette = QApplication::palette();
        for (const QPalette::ColorRole role : {QPalette::Base, QPalette::AlternateBase, QPalette::Window})
        {
            QVERIFY(ThemeControl::ContrastRatio(palette.color(QPalette::Link), palette.color(role)) >= TEXT_CONTRAST);
        }
    }

    void TestTheQueryOfTheAdvancedFilterFollowsTheTheme()
    {
        TestSettings().SetTheme(QStringLiteral("Light"));
        AdvancedFilterEditor editor{loglib::TimeZoneContext()};
        editor.SetQueryText(QStringLiteral("level IN [Warn]"));
        const auto *const query = editor.findChild<QPlainTextEdit *>(QStringLiteral("advancedFilterQueryEdit"));
        QVERIFY(query != nullptr);
        const auto keywordColor = [query] {
            const auto formats = query->document()->firstBlock().layout()->formats();
            for (const QTextLayout::FormatRange &range : formats)
            {
                if (query->toPlainText().mid(range.start, range.length) == QStringLiteral("IN"))
                {
                    return range.format.foreground().color();
                }
            }
            return QColor();
        };
        for (const char *theme : {"Light", "Nord"})
        {
            TestSettings().SetTheme(QString::fromLatin1(theme));
            QCoreApplication::processEvents();
            QCOMPARE(keywordColor(), QApplication::palette().color(QPalette::Link));
        }
    }

    void TestTheChartColorsOfErrorAndFatalDiffer()
    {
        TestSettings().SetTheme(QStringLiteral("Dark"));
        // Errors and fatal errors are both red, so the brightness has to tell them apart.
        constexpr double BRIGHTNESS_RATIO = 1.4;
        for (const bool highContrast : {false, true})
        {
            TestSettings().SetHighContrastLevels(highContrast);
            QVERIFY(
                ThemeControl::ContrastRatio(
                    mTheme->ChartColorFor(loglib::LogLevel::Error), mTheme->ChartColorFor(loglib::LogLevel::Fatal)
                ) >= BRIGHTNESS_RATIO
            );
        }
    }

    void TestUserThemeWithoutChartColorsStillWorks()
    {
        WriteUserTheme(ThemeControl::UserThemesDir(), QStringLiteral("plain.json"), QStringLiteral(R"({
            "name": "Plain",
            "kind": "light",
            "levels": {
                "Warn": { "foreground": "#FFEE99" },
                "Fatal": { "foreground": "#000000", "chart": "#123456" }
            },
            "table": { "background": "#FFFFFF" }
        })"));
        mTheme->ReloadAll();
        TestSettings().SetTheme(QStringLiteral("Plain"));
        QCOMPARE(QString::fromStdString(mTheme->Active().name), QStringLiteral("Plain"));
        const QColor table = QApplication::palette().color(QPalette::Base);
        const auto contrast = [&](loglib::LogLevel level) {
            return ThemeControl::ContrastRatio(mTheme->ChartColorFor(level), table);
        };

        QCOMPARE(mTheme->ChartColorFor(loglib::LogLevel::Fatal), QColor(QStringLiteral("#123456")));
        // The text of the warning is too pale for a chart, and the error has no text color.
        QVERIFY(contrast(loglib::LogLevel::Warn) >= ThemeControl::SHAPE_CONTRAST);
        QVERIFY(contrast(loglib::LogLevel::Error) >= ThemeControl::SHAPE_CONTRAST);
        QVERIFY(contrast(loglib::LogLevel::Info) < contrast(loglib::LogLevel::Error));
        QVERIFY(contrast(loglib::LogLevel::Info) > 1.0);
    }

    static void TestAColorGetsTheWantedContrast()
    {
        const QColor strong(QStringLiteral("#B91C1C"));
        QCOMPARE(ThemeControl::WithContrast(strong, Qt::white, 4.5), strong);
        for (const QColor &surface : {QColor(Qt::white), QColor(Qt::black), QColor(0x77, 0x77, 0x77)})
        {
            for (const QColor &color : {QColor(Qt::yellow), QColor(Qt::blue), QColor(0x80, 0x80, 0x80), surface})
            {
                const QColor changed = ThemeControl::WithContrast(color, surface, ThemeControl::SHAPE_CONTRAST);
                QVERIFY2(
                    ThemeControl::ContrastRatio(changed, surface) >= ThemeControl::SHAPE_CONTRAST,
                    qPrintable(color.name() + QStringLiteral(" on ") + surface.name())
                );
            }
        }
    }

private:
    /** Lists the colors of the active theme that are too close to what is behind them. */
    [[nodiscard]] QStringList WeakColors(const QString &theme) const
    {
        QStringList weak;
        const auto check = [&weak, &theme](const QString &what, const QColor &color, const QColor &back, double least) {
            const double contrast = ThemeControl::ContrastRatio(color, back);
            if (contrast < least)
            {
                weak << QStringLiteral("%1: %2 has %3 instead of %4").arg(theme, what).arg(contrast).arg(least);
            }
        };
        const QPalette palette = QApplication::palette();
        const QColor table = palette.color(QPalette::Base);
        const QColor muted = palette.color(QPalette::PlaceholderText);
        check(QStringLiteral("muted text on the table"), muted, table, TEXT_CONTRAST);
        check(QStringLiteral("muted text on the window"), muted, palette.color(QPalette::Window), TEXT_CONTRAST);
        for (const QPalette::ColorRole role : {QPalette::Base, QPalette::AlternateBase, QPalette::Window})
        {
            const QColor surface = palette.color(role);
            const QString where = QString::number(static_cast<int>(role));
            check(QStringLiteral("link on role ") + where, palette.color(QPalette::Link), surface, TEXT_CONTRAST);
            check(
                QStringLiteral("visited link on role ") + where,
                palette.color(QPalette::LinkVisited),
                surface,
                TEXT_CONTRAST
            );
        }
        check(
            QStringLiteral("button text"),
            palette.color(QPalette::ButtonText),
            palette.color(QPalette::Button),
            TEXT_CONTRAST
        );
        check(
            QStringLiteral("window text"),
            palette.color(QPalette::WindowText),
            palette.color(QPalette::Window),
            TEXT_CONTRAST
        );
        check(
            QStringLiteral("tooltip text"),
            palette.color(QPalette::ToolTipText),
            palette.color(QPalette::ToolTipBase),
            TEXT_CONTRAST
        );
        for (const loglib::LogLevel level : ALL_LEVELS)
        {
            if (mTheme->IconFor(level).isNull())
            {
                continue;
            }
            // Without a pill, the icon is on the row.
            const QBrush pill = mTheme->PillBackgroundFor(level);
            const QBrush row = mTheme->BackgroundFor(level);
            const QColor under = row.style() != Qt::NoBrush ? row.color() : table;
            const QColor surface = pill.style() != Qt::NoBrush ? pill.color() : under;
            check(
                NameOf(level) + QStringLiteral(" icon"),
                mTheme->PillForegroundFor(level).color(),
                surface,
                ThemeControl::SHAPE_CONTRAST
            );
        }
        check(
            QStringLiteral("selected text"),
            palette.color(QPalette::HighlightedText),
            palette.color(QPalette::Highlight),
            TEXT_CONTRAST
        );
        // Trace is meant to step back.
        constexpr double TRACE_CONTRAST = 3.0;
        for (const loglib::LogLevel level : ALL_LEVELS)
        {
            const QBrush text = mTheme->ForegroundFor(level);
            const QBrush back = mTheme->BackgroundFor(level);
            check(
                NameOf(level),
                text.style() != Qt::NoBrush ? text.color() : palette.color(QPalette::Text),
                back.style() != Qt::NoBrush ? back.color() : table,
                level == loglib::LogLevel::Trace ? TRACE_CONTRAST : TEXT_CONTRAST
            );
        }
        for (std::uint8_t slot = 0; slot < loglib::ANCHOR_PALETTE_SIZE; ++slot)
        {
            check(
                QStringLiteral("anchor %1").arg(slot),
                mTheme->AnchorBrushFor(slot, Qt::ForegroundRole).color(),
                mTheme->AnchorBrushFor(slot, Qt::BackgroundRole).color(),
                TEXT_CONTRAST
            );
        }
        for (std::uint8_t slot = 1; slot <= loglib::HIGHLIGHT_PALETTE_SIZE; ++slot)
        {
            check(
                QStringLiteral("highlight %1").arg(slot),
                mTheme->HighlightBrushFor(slot, Qt::ForegroundRole).color(),
                mTheme->HighlightBrushFor(slot, Qt::BackgroundRole).color(),
                TEXT_CONTRAST
            );
        }
        return weak;
    }

    void CreateTheme()
    {
        mTheme.reset(new ThemeControl(TestSettings(), std::make_unique<FakeColorScheme>(mDesktop)));
    }

    DesktopState mDesktop;
    /// Style name captured at `init()` so `cleanup()` can restore
    /// it after tests that pin `app.qtStyle`.
    QString mInitStyleName;

    /// Per-test theme controller, owned by the fixture. Replaces
    /// the previous singleton-based pattern: each test starts with
    /// a freshly-discovered theme index and clean state, and the
    /// `cleanup()` reset guarantees no signal connections survive
    /// into the next test.
    QScopedPointer<ThemeControl> mTheme;
};

QTEST_MAIN(ThemeControlTest)
#include "test_theme_control.moc"
