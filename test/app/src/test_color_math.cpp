/**
 * Tests the calculations with colors. They need no theme and no application.
 */
#include "theme/color_math.hpp"

#include <QColor>
#include <QObject>
#include <QString>
#include <QTest>

using namespace logapp;

namespace
{

/** The contrast that WCAG asks for text. */
constexpr double TEXT_CONTRAST = 4.5;

} // namespace

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class ColorMathTest : public QObject
{
    Q_OBJECT

private slots:
    static void TestADarkColorIsBelowMidGray()
    {
        QVERIFY(logapp::IsDarkColor(Qt::black));
        QVERIFY(logapp::IsDarkColor(QColor(127, 127, 127)));
        QVERIFY(!logapp::IsDarkColor(QColor(128, 128, 128)));
        QVERIFY(!logapp::IsDarkColor(Qt::white));
        // Blue counts for little and green for much.
        QVERIFY(logapp::IsDarkColor(Qt::blue));
        QVERIFY(!logapp::IsDarkColor(Qt::green));
    }

    static void TestContrastRatioFollowsTheGuideline()
    {
        QCOMPARE(logapp::ContrastRatio(Qt::black, Qt::white), 21.0);
        QCOMPARE(logapp::ContrastRatio(Qt::white, Qt::black), 21.0);
        QCOMPARE(logapp::ContrastRatio(Qt::red, Qt::red), 1.0);
        // The lightest gray that is readable on white, a well-known value of the guideline.
        QVERIFY(logapp::ContrastRatio(QColor(0x76, 0x76, 0x76), Qt::white) >= TEXT_CONTRAST);
        QVERIFY(logapp::ContrastRatio(QColor(0x77, 0x77, 0x77), Qt::white) < TEXT_CONTRAST);
    }

    static void TestReadableTextIsReadableOnAnyColor()
    {
        constexpr int STEP = 15;
        for (int red = 0; red <= 255; red += STEP)
        {
            for (int green = 0; green <= 255; green += STEP)
            {
                for (int blue = 0; blue <= 255; blue += STEP)
                {
                    const QColor back(red, green, blue);
                    const double contrast = logapp::ContrastRatio(logapp::ReadableTextOn(back), back);
                    QVERIFY2(contrast >= TEXT_CONTRAST, qPrintable(back.name()));
                }
            }
        }
    }

    static void TestAColorGetsTheWantedContrast()
    {
        const QColor strong(QStringLiteral("#B91C1C"));
        QCOMPARE(logapp::WithContrast(strong, Qt::white, 4.5), strong);
        for (const QColor &surface : {QColor(Qt::white), QColor(Qt::black), QColor(0x77, 0x77, 0x77)})
        {
            for (const QColor &color : {QColor(Qt::yellow), QColor(Qt::blue), QColor(0x80, 0x80, 0x80), surface})
            {
                const QColor changed = logapp::WithContrast(color, surface, logapp::SHAPE_CONTRAST);
                QVERIFY2(
                    logapp::ContrastRatio(changed, surface) >= logapp::SHAPE_CONTRAST,
                    qPrintable(color.name() + QStringLiteral(" on ") + surface.name())
                );
            }
        }
    }

    static void TestErrorTextIsReadableOnLightAndDarkSurfaces()
    {
        for (const char *surface : {"#FFFFFF", "#F0F0F0", "#1E1E1E", "#2D2D30", "#000000"})
        {
            const QColor back{QLatin1String(surface)};
            const QColor text(logapp::ErrorTextColorHex(back));
            QVERIFY2(logapp::ContrastRatio(text, back) >= TEXT_CONTRAST, surface);
        }
    }

    static void TestFoundTextIsReadableAndMarked()
    {
        for (const char *surface : {"#FFFFFF", "#1E1E1E"})
        {
            const logapp::MatchColors colors = logapp::MatchColorsFor(QColor{QLatin1String(surface)});
            QVERIFY2(logapp::ContrastRatio(colors.text, colors.background) >= TEXT_CONTRAST, surface);
            QVERIFY2(colors.background != QColor{QLatin1String(surface)}, surface);
        }
    }
};

QTEST_APPLESS_MAIN(ColorMathTest)
#include "test_color_math.moc"
