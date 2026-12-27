/** Tests for marking found text in the cells of the log table. They paint a cell and look for the color of the mark. */

#include "models/find_matcher.hpp"
#include "theme/theme_control.hpp"
#include "views/log_cell_delegate.hpp"

#include <QColor>
#include <QFont>
#include <QFontDatabase>
#include <QFontMetrics>
#include <QImage>
#include <QPainter>
#include <QPalette>
#include <QStandardItemModel>
#include <QStringList>
#include <QStyle>
#include <QStyleOptionViewItem>
#include <QTableView>
#include <QTest>

#include <cstdlib>
#include <functional>
#include <optional>

namespace
{

/** The columns of pixels that are marked, from the first one to the last one. */
struct Marked
{
    int from = 0;
    int to = 0;
    int columns = 0;
};

} // namespace

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class LogCellDelegateTest : public QObject
{
    Q_OBJECT

private:
    static constexpr int HEIGHT = 30;
    static constexpr int WIDTH = 400;
    /** The width of a letter need not be a whole number of pixels. */
    static constexpr int TOLERANCE = 2;

    /** Paints a cell as the table does. */
    [[nodiscard]] QImage Paint(const QString &text, int width = WIDTH, QStyle::State state = QStyle::State_None)
    {
        mModel.clear();
        auto *const item = new QStandardItem(text);
        item->setTextAlignment(mAlignment);
        mModel.appendRow(item);
        QStyleOptionViewItem option;
        option.initFrom(&mTable);
        option.widget = &mTable;
        option.rect = QRect(0, 0, width, HEIGHT);
        option.font = mTable.font();
        option.state = QStyle::State_Enabled | QStyle::State_Active | state;
        option.textElideMode = Qt::ElideRight;
        option.showDecorationSelected = true;
        QImage image(width, HEIGHT, QImage::Format_RGB32);
        image.fill(option.palette.color(QPalette::Base));
        QPainter painter(&image);
        mDelegate.paint(&painter, option, mModel.index(0, 0));
        return image;
    }

    /** Returns where an image has the color of the marks. */
    [[nodiscard]] std::optional<Marked> MarksOf(const QImage &image) const
    {
        const QColor color = ThemeControl::MatchColorsFor(mTable.palette().color(QPalette::Base)).background;
        std::optional<Marked> marked;
        for (int x = 0; x < image.width(); ++x)
        {
            bool found = false;
            for (int y = 0; y < image.height() && !found; ++y)
            {
                found = image.pixelColor(x, y) == color;
            }
            if (found)
            {
                marked = marked.value_or(Marked{.from = x});
                marked->to = x + 1;
                ++marked->columns;
            }
        }
        return marked;
    }

    [[nodiscard]] int WidthOf(const QString &text) const
    {
        return QFontMetrics(mTable.font()).horizontalAdvance(text);
    }

    /** Where the text starts in a cell. */
    [[nodiscard]] int Margin() const
    {
        return mTable.style()->pixelMetric(QStyle::PM_FocusFrameHMargin, nullptr, &mTable) + 1;
    }

    void Search(const QString &text, FindMode mode = FindMode::Text)
    {
        mDelegate.SetFindMatcher(FindMatcher({.text = text, .mode = mode}));
    }

    QTableView mTable;
    QStandardItemModel mModel;
    LogCellDelegate mDelegate;
    Qt::Alignment mAlignment = Qt::AlignLeft | Qt::AlignVCenter;

private slots:
    void init()
    {
        mAlignment = Qt::AlignLeft | Qt::AlignVCenter;
        mDelegate.SetFindMatcher({});
    }

    void TestCellsWithoutAMatchLookTheSame()
    {
        const QString text = QStringLiteral("a plain text");
        const QImage plain = Paint(text);
        QVERIFY(!MarksOf(plain).has_value());
        Search(QStringLiteral("not there"));
        QCOMPARE(Paint(text), plain);
        Search(QStringLiteral("(abc"), FindMode::Regex);
        QCOMPARE(Paint(text), plain);
        Search(QStringLiteral("z*"), FindMode::Regex);
        QCOMPARE(Paint(text), plain);
    }

    void TestTheMarkIsBehindTheMatch()
    {
        Search(QStringLiteral("NEEDLE"));
        const auto marks = MarksOf(Paint(QStringLiteral("some needle here")));
        QVERIFY(marks.has_value());
        const int start = Margin() + WidthOf(QStringLiteral("some "));
        QVERIFY(std::abs(marks->from - start) <= TOLERANCE);
        QVERIFY(std::abs(marks->to - (start + WidthOf(QStringLiteral("needle")))) <= TOLERANCE);
    }

    void TestTheMarkFollowsTheAlignment()
    {
        mAlignment = Qt::AlignRight | Qt::AlignVCenter;
        Search(QStringLiteral("42"));
        const auto marks = MarksOf(Paint(QStringLiteral("1042")));
        QVERIFY(marks.has_value());
        QVERIFY(std::abs(marks->to - (WIDTH - Margin())) <= TOLERANCE);
        QVERIFY(std::abs(marks->from - (WIDTH - Margin() - WidthOf(QStringLiteral("42")))) <= TOLERANCE);
    }

    void TestEveryMatchInACellIsMarked()
    {
        Search(QStringLiteral("ab"));
        const auto marks = MarksOf(Paint(QStringLiteral("ab middle ab")));
        QVERIFY(marks.has_value());
        QVERIFY(marks->from <= Margin() + TOLERANCE);
        QVERIFY(std::abs(marks->to - (Margin() + WidthOf(QStringLiteral("ab middle ab")))) <= TOLERANCE);
        // The text between them has no mark.
        QVERIFY(marks->columns <= (2 * WidthOf(QStringLiteral("ab"))) + (2 * TOLERANCE));
    }

    void TestAMatchAfterAnEmojiIsMarked()
    {
        // The expression matches nothing at the start, and the search goes on after the emoji, which is two characters.
        Search(QStringLiteral("x*"), FindMode::Regex);
        QVERIFY(MarksOf(Paint(QStringLiteral("\U0001F600 xxx"))).has_value());
    }

    void TestTextThatIsCutOffIsNotMarked()
    {
        const QString start = QStringLiteral("a long text with a ");
        const QString text = start + QStringLiteral("needle at the end that nobody can see");
        Search(QStringLiteral("needle"));
        QVERIFY(!MarksOf(Paint(text, WidthOf(start))).has_value());

        // Half of the word can be seen, and the mark ends before the dots.
        const int width = Margin() + WidthOf(start + QStringLiteral("need")) + WidthOf(QStringLiteral("\u2026"));
        const auto marks = MarksOf(Paint(text, width + Margin()));
        QVERIFY(marks.has_value());
        QVERIFY(std::abs(marks->from - (Margin() + WidthOf(start))) <= TOLERANCE);
        QVERIFY(marks->to <= width - WidthOf(QStringLiteral("\u2026")) + TOLERANCE);
    }

    void TestTheMarkShowsOnASelectedRow()
    {
        Search(QStringLiteral("needle"));
        const QString text = QStringLiteral("some needle here");
        const auto plain = MarksOf(Paint(text));
        const auto selected = MarksOf(Paint(text, WIDTH, QStyle::State_Selected));
        QVERIFY(plain.has_value() && selected.has_value());
        QCOMPARE(selected->from, plain->from);
        QCOMPARE(selected->to, plain->to);
    }

    /** The style knows more about the font than the delegate, so this compares the mark with the letters themselves. */
    void TestTheMarkCoversThePaintedLetters_data()
    {
        QTest::addColumn<bool>("ownFont");
        QTest::newRow("a style sheet names a font for the cells") << false;
        QTest::newRow("the table has its own font") << true;
    }

    void TestTheMarkCoversThePaintedLetters()
    {
        QFETCH(const bool, ownFont);
        QTableView table;
        const QStringList families{QFontDatabase::systemFont(QFontDatabase::FixedFont).family()};
        table.setStyleSheet(QStringLiteral("QTableView::item { font-family: \"%1\"; }").arg(families.front()));
        if (ownFont)
        {
            QFont font = table.font();
            font.setFamilies(QFontDatabase::systemFont(QFontDatabase::GeneralFont).families());
            table.setFont(font);
        }
        mModel.clear();
        auto *const item = new QStandardItem(QStringLiteral("iiiiiiiiiiiiiiiiiiii H"));
        item->setTextAlignment(mAlignment);
        mModel.appendRow(item);
        const auto paint = [&table, this] {
            QStyleOptionViewItem option;
            option.initFrom(&table);
            option.widget = &table;
            option.rect = QRect(0, 0, WIDTH, HEIGHT);
            option.font = table.font();
            option.state = QStyle::State_Enabled | QStyle::State_Active;
            QImage image(WIDTH, HEIGHT, QImage::Format_RGB32);
            image.fill(option.palette.color(QPalette::Base));
            QPainter painter(&image);
            mDelegate.paint(&painter, option, mModel.index(0, 0));
            return image;
        };
        const QImage plain = paint();
        Search(QStringLiteral("H"));
        const auto marks = MarksOf(paint());
        QVERIFY(marks.has_value());

        // How wide the space around a letter is depends on the font. Without any font, Qt draws boxes with wide gaps.
        const auto isPainted = [&plain](int x) {
            for (int y = 0; y < HEIGHT; ++y)
            {
                if (plain.pixel(x, y) != plain.pixel(WIDTH - 1, 0))
                {
                    return true;
                }
            }
            return false;
        };
        const auto last = [](int end, const auto &found) {
            while (end > 0 && !found(end - 1))
            {
                --end;
            }
            return end;
        };
        const int letterEnd = last(WIDTH, isPainted);
        const int letterStart = last(letterEnd, std::not_fn(isPainted));
        const int previousEnd = last(letterStart, isPainted);
        QVERIFY(previousEnd > 0);
        const QString places = QStringLiteral("mark %1 to %2, letter %3 to %4, previous letter to %5")
                                   .arg(marks->from)
                                   .arg(marks->to)
                                   .arg(letterStart)
                                   .arg(letterEnd)
                                   .arg(previousEnd);
        QVERIFY2(marks->from <= letterStart + 1 && marks->to >= letterEnd - 1, qPrintable(places));
        QVERIFY2(marks->from >= previousEnd - 1, qPrintable(places));
    }
};

QTEST_MAIN(LogCellDelegateTest)
#include "log_cell_delegate_test.moc"
