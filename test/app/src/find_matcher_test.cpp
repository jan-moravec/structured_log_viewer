/** Tests for comparing texts with a search. */

#include "models/find_matcher.hpp"

#include <QTest>

using namespace logapp;

Q_DECLARE_METATYPE(FindMatcher::Span)

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class FindMatcherTest : public QObject
{
    Q_OBJECT

private slots:
    static void TestAnEmptySearchMatchesNothing()
    {
        for (const FindMode mode : {FindMode::Text, FindMode::Wildcard, FindMode::Regex})
        {
            const FindMatcher matcher({.text = QString(), .mode = mode});
            QVERIFY(matcher.IsEmpty());
            QVERIFY(matcher.IsValid());
            QVERIFY(!matcher.Matches(QStringLiteral("text")));
            QVERIFY(!matcher.Matches(QString()));
        }
        QVERIFY(FindMatcher().IsEmpty());
        QVERIFY(!FindMatcher().Matches(QStringLiteral("text")));
    }

    static void TestFindsTheFirstMatch_data()
    {
        QTest::addColumn<FindQuery>("query");
        QTest::addColumn<QString>("text");
        QTest::addColumn<bool>("found");
        QTest::addColumn<FindMatcher::Span>("span");

        const auto row = [](const char *name, const FindQuery &query, const char *text) -> QTestData & {
            return QTest::newRow(name) << query << QString::fromUtf8(text);
        };
        const FindMatcher::Span none;

        const FindQuery text{.text = QStringLiteral("Error")};
        row("text", text, "an Error, an Error") << true << FindMatcher::Span{.start = 3, .length = 5};
        row("text in another case", text, "an eRROR") << true << FindMatcher::Span{.start = 3, .length = 5};
        row("no such text", text, "a warning") << false << none;

        const FindQuery exact{.text = QStringLiteral("Error"), .caseSensitive = true};
        row("text in the same case", exact, "error Error") << true << FindMatcher::Span{.start = 6, .length = 5};
        row("text in the wrong case", exact, "error") << false << none;

        const FindQuery special{.text = QStringLiteral("a.*b")};
        row("plain text is not a pattern", special, "aXXb") << false << none;

        const FindQuery regex{.text = QStringLiteral("e\\d+"), .mode = FindMode::Regex};
        row("regex", regex, "code e42 e43") << true << FindMatcher::Span{.start = 5, .length = 3};
        row("regex in another case", regex, "E42") << true << FindMatcher::Span{.start = 0, .length = 3};
        row("no match for the regex", regex, "e") << false << none;

        const FindQuery exactRegex{.text = QStringLiteral("e\\d+"), .mode = FindMode::Regex, .caseSensitive = true};
        row("regex in the wrong case", exactRegex, "E42") << false << none;

        const FindQuery nothing{.text = QStringLiteral("x*"), .mode = FindMode::Regex};
        row("regex that matches no text", nothing, "abc") << true << FindMatcher::Span{.start = 0, .length = 0};

        const FindQuery wildcard{.text = QStringLiteral("*.log"), .mode = FindMode::Wildcard};
        row("wildcards", wildcard, "app.log") << true << FindMatcher::Span{.start = 0, .length = 7};
        row("wildcards in another case", wildcard, "APP.LOG") << true << FindMatcher::Span{.start = 0, .length = 7};
        row("wildcards describe the whole text", wildcard, "app.log.1") << false << none;
        row("a star stands for slashes too", wildcard, "/var/app.log")
            << true << FindMatcher::Span{.start = 0, .length = 12};
        const FindQuery oneCharacter{.text = QStringLiteral("a?b"), .mode = FindMode::Wildcard};
        row("a question mark stands for a slash too", oneCharacter, "a/b")
            << true << FindMatcher::Span{.start = 0, .length = 3};
    }

    static void TestFindsTheFirstMatch()
    {
        QFETCH(const FindQuery, query);
        QFETCH(const QString, text);
        QFETCH(const bool, found);
        QFETCH(const FindMatcher::Span, span);

        const FindMatcher matcher(query);
        QVERIFY(matcher.IsValid());
        QVERIFY(matcher.ErrorText().isEmpty());
        QCOMPARE(matcher.Matches(text), found);
        const auto match = matcher.FirstMatch(text);
        QCOMPARE(match.has_value(), found);
        if (found)
        {
            QVERIFY(match == span);
        }
    }

    static void TestSearchGoesOnAfterAPosition()
    {
        const QString text = QStringLiteral("ab ab");
        const FindMatcher::Span second{.start = 3, .length = 2};
        for (const FindMode mode : {FindMode::Text, FindMode::Regex})
        {
            const FindMatcher matcher({.text = QStringLiteral("ab"), .mode = mode});
            QVERIFY(matcher.FirstMatch(text, 1) == second);
            QVERIFY(matcher.FirstMatch(text, 3) == second);
            QVERIFY(!matcher.FirstMatch(text, 4).has_value());
            QVERIFY(!matcher.FirstMatch(text, 6).has_value());
        }
        // The start of the text is not the position where the search goes on.
        QVERIFY(!FindMatcher({.text = QStringLiteral("^ab"), .mode = FindMode::Regex}).FirstMatch(text, 3).has_value());
    }

    static void TestAnInvalidPatternMatchesNothing()
    {
        // Matching with an invalid expression would write a warning.
        QTest::failOnWarning();
        const FindMatcher matcher({.text = QStringLiteral("(abc"), .mode = FindMode::Regex});
        QVERIFY(!matcher.IsEmpty());
        QVERIFY(!matcher.IsValid());
        QVERIFY(!matcher.ErrorText().isEmpty());
        QVERIFY(!matcher.Matches(QStringLiteral("(abc")));
        QVERIFY(!matcher.FirstMatch(QStringLiteral("(abc")).has_value());

        // The same text can be searched for as it is.
        QVERIFY(FindMatcher({.text = QStringLiteral("(abc")}).Matches(QStringLiteral("f(abc)")));
    }
};

QTEST_GUILESS_MAIN(FindMatcherTest)
#include "find_matcher_test.moc"
