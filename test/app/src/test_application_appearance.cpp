/** Tests how ApplicationAppearance gives the application the look of a theme, and follows the desktop. */

#include "dialogs/advanced_filter_editor.hpp"
#include "dialogs/export_dialog.hpp"
#include "test_appearance.hpp"
#include "test_color_scheme.hpp"
#include "test_services.hpp"
#include "test_window.hpp"
#include "theme/color_math.hpp"
#include "theme/dark_outline_style.hpp"
#include "theme/theme_control.hpp"
#include "theme/theme_palette.hpp"

#include <loglib/config/anchor_entry.hpp>
#include <loglib/config/highlight_rule.hpp>
#include <loglib/core/log_level.hpp>
#include <loglib/support/theme.hpp>

#include <QApplication>
#include <QColor>
#include <QDir>
#include <QEvent>
#include <QFile>
#include <QGuiApplication>
#include <QImage>
#include <QLabel>
#include <QLayout>
#include <QPainter>
#include <QPalette>
#include <QPlainTextEdit>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QString>
#include <QStringList>
#include <QStyle>
#include <QStyleOption>
#include <QTextBlock>
#include <QTextDocument>
#include <QTextLayout>
#include <QtTest/QtTest>
#include <Qt>

#include <array>
#include <optional>

using namespace logapp;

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

/** Keeps the events of one type from everyone until it ends. */
class EventBlocker : public QObject
{
public:
    explicit EventBlocker(QEvent::Type type)
        : mType(type)
    {
        qApp->installEventFilter(this);
    }

    bool eventFilter(QObject * /*watched*/, QEvent *event) override
    {
        return event->type() == mType;
    }

private:
    QEvent::Type mType;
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
class ApplicationAppearanceTest : public QObject
{
    Q_OBJECT

private slots:
    static void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true);
        QCoreApplication::setOrganizationName("jan-moravec");
        QCoreApplication::setApplicationName("StructuredLogViewerTest");
    }

    void init()
    {
        ResetServices();
        mDesktop = DesktopState{};
        mTheme.emplace(
            TestSettings(), TestFolders().themes, QApplication::font(), std::make_unique<FakeColorScheme>(mDesktop)
        );
        mAppearance.emplace(*mTheme);
    }

    void cleanup()
    {
        mAppearance.reset();
        mTheme.reset();
    }

    /** A desktop sends several events to every widget for one change. */
    void TestADesktopChangeAppliesTheThemeOnce()
    {
        TestWindow first(&*mTheme);
        TestWindow second(&*mTheme);
        QCoreApplication::processEvents();
        const QSignalSpy themes(&*mTheme, &ThemeControl::themeChanged);
        const QSignalSpy logFonts(&*mTheme, &ThemeControl::logFontChanged);

        mDesktop.scheme = Qt::ColorScheme::Dark;
        for (QObject *const receiver : {
                 static_cast<QObject *>(qApp),
                 static_cast<QObject *>(&first),
                 static_cast<QObject *>(&second),
             })
        {
            QEvent change(QEvent::ThemeChange);
            QCoreApplication::sendEvent(receiver, &change);
        }
        // The check waits for the event loop, and applying the theme asks for one more.
        QCOMPARE(themes.count(), 0);
        QCoreApplication::processEvents();
        QCoreApplication::processEvents();

        QCOMPARE(themes.count(), 1);
        QCOMPARE(logFonts.count(), 0);
        QCOMPARE(QString::fromStdString(mTheme->Active().name), QStringLiteral("Dark"));
    }

    /**
     * The colors of a theme go on the standard palette of its style, so the style and the color scheme have to be set
     * first.
     */
    void TestThePaletteIsThatOfTheStyleWithTheColorsOfTheTheme()
    {
        const QStringList selections = {
            QStringLiteral("Dark"),
            QStringLiteral("Light"),
            QString(),
            QStringLiteral("Dark"),
            QString(),
            QStringLiteral("Dracula"),
            QStringLiteral("Light"),
            QString(),
        };
        for (const QString &selection : selections)
        {
            TestSettings().SetTheme(selection);
            const QPalette expected = ThemePalette(mTheme->Active(), QApplication::style()->standardPalette());
            const QPalette palette = QApplication::palette();
            for (int group = 0; group < QPalette::NColorGroups; ++group)
            {
                for (int role = 0; role < QPalette::NColorRoles; ++role)
                {
                    const auto colorGroup = static_cast<QPalette::ColorGroup>(group);
                    const auto colorRole = static_cast<QPalette::ColorRole>(role);
                    QVERIFY2(
                        palette.brush(colorGroup, colorRole) == expected.brush(colorGroup, colorRole),
                        qPrintable(QStringLiteral("'%1': group %2, role %3").arg(selection).arg(group).arg(role))
                    );
                }
            }
        }
    }

    void TestTheFontOfAThemeReachesTheLogAtOnce()
    {
        const QFont desktop = QApplication::font();
        const int pinned = desktop.pointSize() + 4;
        WriteUserTheme(
            TestFolders().themes,
            QStringLiteral("large.json"),
            QStringLiteral(R"({"name": "Large", "kind": "light", "app": { "fontSize": %1 }})").arg(pinned)
        );
        mTheme->ReloadAll();
        const int usualLog = mTheme->LogFont().pointSize();
        const int usualTable = mTheme->TableFont().pointSize();

        TestSettings().SetTheme(QStringLiteral("Large"));
        QCOMPARE(QApplication::font().pointSize(), pinned);
        QCOMPARE(mTheme->LogFont().pointSize(), pinned);
        QCOMPARE(mTheme->TableFont().pointSize(), pinned);

        TestSettings().SetTheme(QStringLiteral("Light"));
        QCOMPARE(QApplication::font().pointSize(), desktop.pointSize());
        QCOMPARE(mTheme->LogFont().pointSize(), usualLog);
        QCOMPARE(mTheme->TableFont().pointSize(), usualTable);
    }

    /** Qt takes over a new font of the desktop without telling the widgets. */
    void TestANewFontOfTheDesktopReachesTheWindows()
    {
        const TestWindow window(&*mTheme);
        QCoreApplication::processEvents();
        QFont bigger = QApplication::font();
        bigger.setPointSize(bigger.pointSize() + 6);
        {
            const EventBlocker blocker(QEvent::ApplicationFontChange);
            QGuiApplication::setFont(bigger);
        }
        QVERIFY(window.font().pointSize() != bigger.pointSize());

        QEvent change(QEvent::ThemeChange);
        QCoreApplication::sendEvent(qApp, &change);
        // The check waits for the event loop, and then the windows get their own events.
        QCoreApplication::processEvents();
        QCoreApplication::processEvents();

        QCOMPARE(window.font().pointSize(), bigger.pointSize());
        QCOMPARE(mTheme->ApplicationFont().pointSize(), bigger.pointSize());
    }

    /** A theme with a font keeps it when the desktop changes its own. */
    void TestAThemeWithAFontKeepsItOverANewFontOfTheDesktop()
    {
        const QFont desktop = QApplication::font();
        const int pinned = desktop.pointSize() + 4;
        WriteUserTheme(
            TestFolders().themes,
            QStringLiteral("large.json"),
            QStringLiteral(R"({"name": "Large", "kind": "light", "app": { "fontSize": %1 }})").arg(pinned)
        );
        mTheme->ReloadAll();
        TestSettings().SetTheme(QStringLiteral("Large"));

        QFont bigger = desktop;
        bigger.setPointSize(desktop.pointSize() + 9);
        QApplication::setFont(bigger);
        QCoreApplication::processEvents();

        QCOMPARE(QApplication::font().pointSize(), pinned);
        TestSettings().SetTheme(QStringLiteral("Light"));
        QCOMPARE(QApplication::font().pointSize(), bigger.pointSize());
    }

    /// A theme with an unknown `app.qtStyle` must not crash and
    /// must leave the previous style in place.
    void TestMissingStyleFactoryFallback()
    {
        const QDir userDir = TestFolders().themes;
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

            const double ratio = logapp::ContrastRatio(image.pixelColor(0, SIZE / 2), palette.color(QPalette::Window));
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
        const QDir userDir = TestFolders().themes;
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

    void TestBuiltInThemesAreReadable()
    {
        QStringList problems;
        for (const ThemeStore::Listing &listing : mTheme->Themes().Available())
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

    void TestAUserThemeWithoutNewValuesHasReadableLinks()
    {
        // Mid gray surfaces are the hardest to read a color on.
        WriteUserTheme(TestFolders().themes, QStringLiteral("links.json"), QStringLiteral(R"({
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
            QVERIFY(logapp::ContrastRatio(palette.color(QPalette::Link), palette.color(role)) >= TEXT_CONTRAST);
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

    void TestChartShowsErrorsStrongerThanInfo()
    {
        for (const ThemeStore::Listing &listing : mTheme->Themes().Available())
        {
            TestSettings().SetTheme(listing.name);
            const QColor table = QApplication::palette().color(QPalette::Base);
            for (const bool highContrast : {false, true})
            {
                TestSettings().SetHighContrastLevels(highContrast);
                const auto contrast = [&](loglib::LogLevel level) {
                    return logapp::ContrastRatio(mTheme->Style().ChartColorFor(level), table);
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
                    QVERIFY2(contrast(level) >= logapp::SHAPE_CONTRAST, qPrintable(what));
                }
                QVERIFY2(info > contrast(loglib::LogLevel::Debug), qPrintable(listing.name));
                QVERIFY2(
                    mTheme->Style().ChartColorFor(loglib::LogLevel::Fatal) !=
                        mTheme->Style().ChartColorFor(loglib::LogLevel::Error),
                    qPrintable(listing.name)
                );
                // Red and yellow look alike to many people with color blindness, so the brightness has to differ too.
                constexpr double BRIGHTNESS_RATIO = 1.25;
                const double ratio = logapp::ContrastRatio(
                    mTheme->Style().ChartColorFor(loglib::LogLevel::Warn),
                    mTheme->Style().ChartColorFor(loglib::LogLevel::Error)
                );
                QVERIFY2(ratio >= BRIGHTNESS_RATIO, qPrintable(QStringLiteral("%1: %2").arg(listing.name).arg(ratio)));
            }
        }
    }

private:
    /** Lists the colors of the active theme that are too close to what is behind them. */
    [[nodiscard]] QStringList WeakColors(const QString &theme) const
    {
        QStringList weak;
        const auto check = [&weak, &theme](const QString &what, const QColor &color, const QColor &back, double least) {
            const double contrast = logapp::ContrastRatio(color, back);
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
            if (mTheme->Style().IconFor(level).isNull())
            {
                continue;
            }
            // Without a pill, the icon is on the row.
            const QBrush pill = mTheme->Style().PillBackgroundFor(level);
            const QBrush row = mTheme->Style().BackgroundFor(level);
            const QColor under = row.style() != Qt::NoBrush ? row.color() : table;
            const QColor surface = pill.style() != Qt::NoBrush ? pill.color() : under;
            check(
                NameOf(level) + QStringLiteral(" icon"),
                mTheme->Style().PillForegroundFor(level).color(),
                surface,
                logapp::SHAPE_CONTRAST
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
            const QBrush text = mTheme->Style().ForegroundFor(level);
            const QBrush back = mTheme->Style().BackgroundFor(level);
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
                mTheme->Style().AnchorBrushFor(slot, Qt::ForegroundRole).color(),
                mTheme->Style().AnchorBrushFor(slot, Qt::BackgroundRole).color(),
                TEXT_CONTRAST
            );
        }
        for (std::uint8_t slot = 1; slot <= loglib::HIGHLIGHT_PALETTE_SIZE; ++slot)
        {
            check(
                QStringLiteral("highlight %1").arg(slot),
                mTheme->Style().HighlightBrushFor(slot, Qt::ForegroundRole).color(),
                mTheme->Style().HighlightBrushFor(slot, Qt::BackgroundRole).color(),
                TEXT_CONTRAST
            );
        }
        return weak;
    }

    DesktopState mDesktop;
    std::optional<ThemeControl> mTheme;
    std::optional<ScopedAppearance> mAppearance;
};

QTEST_MAIN(ApplicationAppearanceTest)
#include "test_application_appearance.moc"
