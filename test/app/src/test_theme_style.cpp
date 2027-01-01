/**
 * Tests what BuildThemeStyle makes of a theme. No ThemeControl is needed, only an application for the icons.
 */
#include "theme/color_math.hpp"
#include "theme/theme_style.hpp"

#include <loglib/core/log_level.hpp>
#include <loglib/support/theme.hpp>

#include <QColor>
#include <QObject>
#include <QString>
#include <QTest>

#include <optional>
#include <string_view>

using namespace logapp;

namespace
{

// moc does not follow raw strings of several lines, so the themes stay out of the test class.
constexpr std::string_view LEVELS_THEME = R"({
    "name": "Levels",
    "kind": "light",
    "levels": {
        "Error": { "foreground": "#B00000", "background": "#FFEEEE" },
        "Fatal": { "bold": true },
        "Debug": { "italic": true, "foreground": "not a color" }
    }
})";

constexpr std::string_view SPARSE_CONTRAST_THEME = R"({
    "name": "Sparse",
    "kind": "dark",
    "levels": { "Warn": { "background": "#272620" }, "Error": { "background": "#352121" } },
    "levelsHighContrast": { "Error": { "background": "#4C1D1D" } }
})";

constexpr std::string_view FEW_COLORS_THEME = R"({
    "name": "Few",
    "kind": "light",
    "anchorPalette": ["#000000"],
    "highlightPalette": [{ "background": "#000000" }]
})";

constexpr std::string_view CHART_THEME = R"({
    "name": "Plain",
    "kind": "light",
    "levels": {
        "Warn": { "foreground": "#FFEE99" },
        "Fatal": { "foreground": "#000000", "chart": "#123456" }
    },
    "table": { "background": "#FFFFFF" }
})";

constexpr std::string_view BLANK_HEADER_THEME = R"({
    "name": "BlankHeader",
    "kind": "light",
    "levelColumnOverride": {
        "header": "",
        "headerIcon": ":/icons/level-info.svg",
        "levels": { "Info": { "icon": ":/icons/level-info.svg" } }
    }
})";

[[nodiscard]] ThemeStyle StyleOf(std::string_view json, bool highContrast = false, bool fromUser = false)
{
    return BuildThemeStyle(loglib::ParseTheme(json), highContrast, QStringLiteral("/nowhere"), fromUser);
}

/** A theme of the user with this path as the icon of the information level. */
[[nodiscard]] ThemeStyle StyleWithInfoIcon(const char *path)
{
    const QString json = QStringLiteral(R"({
        "name": "Icons",
        "kind": "light",
        "levelColumnOverride": {
            "levels": { "Info": { "icon": "%1" }, "Warn": { "icon": ":/icons/level-warn.svg" } }
        }
    })")
                             .arg(QLatin1String(path));
    return StyleOf(json.toStdString(), false, /*fromUser=*/true);
}

} // namespace

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class ThemeStyleTest : public QObject
{
    Q_OBJECT

private slots:
    static void TestLevelsTakeTheColorsAndStylesOfTheTheme()
    {
        const ThemeStyle style = StyleOf(LEVELS_THEME);

        QCOMPARE(style.ForegroundFor(loglib::LogLevel::Error).color(), QColor(QStringLiteral("#B00000")));
        QCOMPARE(style.BackgroundFor(loglib::LogLevel::Error).color(), QColor(QStringLiteral("#FFEEEE")));
        // Without a color, a cell keeps the usual one.
        QCOMPARE(style.ForegroundFor(loglib::LogLevel::Info).style(), Qt::NoBrush);
        QCOMPARE(style.ForegroundFor(loglib::LogLevel::Debug).style(), Qt::NoBrush);
        QVERIFY(style.HasAnyFontStyle());
        QVERIFY(style.FontFor(loglib::LogLevel::Fatal).bold());
        QVERIFY(style.FontFor(loglib::LogLevel::Debug).italic());
        QVERIFY(!style.HasFontStyle(loglib::LogLevel::Error));
        QVERIFY(!StyleOf(R"({ "name": "Plain", "kind": "light" })").HasAnyFontStyle());
    }

    static void TestHighContrastReplacesOnlyTheLevelsThatItNames()
    {
        const ThemeStyle usual = StyleOf(SPARSE_CONTRAST_THEME);
        const ThemeStyle strong = StyleOf(SPARSE_CONTRAST_THEME, /*highContrast=*/true);

        QVERIFY(usual.HasLevelsHighContrast());
        QCOMPARE(usual.BackgroundFor(loglib::LogLevel::Error).color(), QColor(QStringLiteral("#352121")));
        QCOMPARE(strong.BackgroundFor(loglib::LogLevel::Error).color(), QColor(QStringLiteral("#4C1D1D")));
        QCOMPARE(strong.BackgroundFor(loglib::LogLevel::Warn).color(), QColor(QStringLiteral("#272620")));
    }

    static void TestAnchorsAndHighlightsHaveReadableColorsWithoutThoseOfTheTheme()
    {
        const ThemeStyle style = StyleOf(FEW_COLORS_THEME);

        QCOMPARE(style.AnchorBrushFor(0, Qt::BackgroundRole).color(), QColor(Qt::black));
        QCOMPARE(style.AnchorBrushFor(0, Qt::ForegroundRole).color(), QColor(Qt::white));
        QVERIFY(style.AnchorBrushFor(1, Qt::BackgroundRole).style() != Qt::NoBrush);
        // Rules count the colors from 1, and 0 keeps the usual color.
        QCOMPARE(style.HighlightBrushFor(1, Qt::BackgroundRole).color(), QColor(Qt::black));
        QCOMPARE(style.HighlightBrushFor(1, Qt::ForegroundRole).color(), QColor(Qt::white));
        QCOMPARE(style.HighlightBrushFor(0, Qt::BackgroundRole).style(), Qt::NoBrush);
        QVERIFY(style.HighlightBrushFor(2, Qt::BackgroundRole).style() != Qt::NoBrush);
        QCOMPARE(style.AnchorBrushFor(0, Qt::DisplayRole).style(), Qt::NoBrush);
    }

    static void TestChartColorsCanBeReadOnTheTable()
    {
        const ThemeStyle style = StyleOf(CHART_THEME);
        const auto contrast = [&style](loglib::LogLevel level) {
            return logapp::ContrastRatio(style.ChartColorFor(level), Qt::white);
        };

        QCOMPARE(style.ChartColorFor(loglib::LogLevel::Fatal), QColor(QStringLiteral("#123456")));
        // The text of the warning is too pale for a chart, and the error has no text color.
        QVERIFY(contrast(loglib::LogLevel::Warn) >= logapp::SHAPE_CONTRAST);
        QVERIFY(contrast(loglib::LogLevel::Error) >= logapp::SHAPE_CONTRAST);
        QVERIFY(contrast(loglib::LogLevel::Info) < contrast(loglib::LogLevel::Error));
        QVERIFY(contrast(loglib::LogLevel::Info) > 1.0);
    }

    static void TestAThemeWithoutALevelColumnHasNoIcons()
    {
        const ThemeStyle style = StyleOf(R"({ "name": "Plain", "kind": "light" })");

        QVERIFY(!style.HasLevelColumnOverride());
        QVERIFY(style.IconFor(loglib::LogLevel::Info).isNull());
        QCOMPARE(style.PillBackgroundFor(loglib::LogLevel::Info).style(), Qt::NoBrush);
        QVERIFY(!style.LevelColumnHeaderTextOverride().has_value());
        QVERIFY(style.LevelColumnHeaderIcon().isNull());
    }

    static void TestAnEmptyHeaderTextIsKept()
    {
        const ThemeStyle style = StyleOf(BLANK_HEADER_THEME);

        QCOMPARE(style.LevelColumnHeaderTextOverride(), std::optional<QString>(QString()));
        QVERIFY(!style.LevelColumnHeaderIcon().isNull());
        QVERIFY(!style.IconFor(loglib::LogLevel::Info).isNull());
    }

    static void TestAUserThemeCannotReachOutsideItsFolder()
    {
        for (const char *path : {"../../../etc/passwd", R"(..\\..\\..\\etc\\passwd)", ".."})
        {
            const ThemeStyle style = StyleWithInfoIcon(path);
            QVERIFY2(style.HasLevelColumnOverride(), path);
            QVERIFY2(style.IconFor(loglib::LogLevel::Info).isNull(), path);
            // The other icons still work.
            QVERIFY2(!style.IconFor(loglib::LogLevel::Warn).isNull(), path);
        }
    }
};

QTEST_MAIN(ThemeStyleTest)
#include "test_theme_style.moc"
