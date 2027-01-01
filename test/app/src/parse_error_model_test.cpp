/** Tests for the list of parse errors of a tab. */

#include "models/parse_error_model.hpp"

#include <QAbstractItemModelTester>
#include <QSignalSpy>
#include <QStringList>
#include <QTest>

#include <loglib/core/row_batch.hpp>

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

using namespace logapp;

namespace
{

/** Errors without a line, named after their batch and numbered from 0. */
std::vector<loglib::ParseError> Errors(const std::string &batch, int count)
{
    std::vector<loglib::ParseError> errors;
    errors.reserve(static_cast<std::size_t>(count));
    for (int i = 0; i < count; ++i)
    {
        errors.push_back({.message = batch + std::to_string(i)});
    }
    return errors;
}

QString TextAt(const ParseErrorModel &model, int row)
{
    return model.index(row).data().toString();
}

bool IsError(const ParseErrorModel &model, int row)
{
    return model.flags(model.index(row)).testFlag(Qt::ItemIsSelectable);
}

QModelIndexList RowsOf(const ParseErrorModel &model, const std::vector<int> &rows)
{
    QModelIndexList indexes;
    for (const int row : rows)
    {
        indexes.append(model.index(row));
    }
    return indexes;
}

} // namespace

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class ParseErrorModelTest : public QObject
{
    Q_OBJECT

private:
    std::optional<ParseErrorModel> mModel;
    /** Fails the test if the model reports a change that does not fit what it holds. */
    std::optional<QAbstractItemModelTester> mTester;

private slots:
    void init()
    {
        mModel.emplace();
        mTester.emplace(&*mModel, QAbstractItemModelTester::FailureReportingMode::QtTest);
    }

    void cleanup()
    {
        mTester.reset();
        mModel.reset();
    }

    void TestErrorsComeUnderTheHeadingOfTheirBatch()
    {
        mModel->Append(QStringLiteral("First"), {{.firstLine = 3, .lastLine = 4, .message = "bad"}}, "a.log");
        mModel->Append(QStringLiteral("Second"), Errors("b", 2));
        mModel->Append(QStringLiteral("Nothing"), {});

        QCOMPARE(mModel->rowCount(), 5);
        QCOMPARE(mModel->ErrorCount(), 3);
        QCOMPARE(TextAt(*mModel, 0), QStringLiteral("First"));
        QVERIFY(!IsError(*mModel, 0));
        QVERIFY(TextAt(*mModel, 1).contains(QStringLiteral("bad")));
        QVERIFY(IsError(*mModel, 1));
        QCOMPARE(mModel->index(1).data(ParseErrorModel::FirstLineRole).toULongLong(), 3ULL);
        QCOMPARE(mModel->index(1).data(ParseErrorModel::LastLineRole).toULongLong(), 4ULL);
        QCOMPARE(mModel->index(1).data(ParseErrorModel::SourceRole).toString(), QStringLiteral("a.log"));
        QCOMPARE(TextAt(*mModel, 2), QStringLiteral("Second"));
        QCOMPARE(mModel->index(3).data(ParseErrorModel::FirstLineRole).toULongLong(), 0ULL);
    }

    void TestTheOldestErrorsAreDroppedAndCounted()
    {
        mModel->Append(QStringLiteral("A"), Errors("a", ParseErrorModel::MAX_ERRORS - 2));
        mModel->Append(QStringLiteral("B"), Errors("b", 2));
        QCOMPARE(mModel->DroppedCount(), 0);

        const QSignalSpy counts(&*mModel, &ParseErrorModel::countsChanged);
        mModel->Append(QStringLiteral("C"), Errors("c", 3));
        QCOMPARE(mModel->ErrorCount(), ParseErrorModel::MAX_ERRORS);
        QCOMPARE(mModel->DroppedCount(), 3);
        QCOMPARE(counts.size(), 1);
        QCOMPARE(counts.front().at(1).toInt(), 3);
        // The batch that lost some errors keeps its heading.
        QCOMPARE(TextAt(*mModel, 0), QStringLiteral("A"));
        QVERIFY(TextAt(*mModel, 1).contains(QStringLiteral("a3")));
        const int last = mModel->rowCount() - 1;
        QVERIFY2(TextAt(*mModel, last).contains(QStringLiteral("3 earlier")), qPrintable(TextAt(*mModel, last)));
        QVERIFY(!IsError(*mModel, last));

        mModel->Append(QStringLiteral("D"), Errors("d", 1));
        QVERIFY(TextAt(*mModel, mModel->rowCount() - 1).contains(QStringLiteral("4 earlier")));
    }

    void TestABatchThatLosesAllItsErrorsLosesItsHeading()
    {
        mModel->Append(QStringLiteral("A"), Errors("a", 2));
        mModel->Append(QStringLiteral("B"), Errors("b", ParseErrorModel::MAX_ERRORS - 1));
        QCOMPARE(TextAt(*mModel, 0), QStringLiteral("A"));
        QCOMPARE(mModel->DroppedCount(), 1);

        mModel->Append(QStringLiteral("C"), Errors("c", 1));
        QCOMPARE(TextAt(*mModel, 0), QStringLiteral("B"));
        QCOMPARE(mModel->DroppedCount(), 2);
    }

    void TestABatchOverTheLimitKeepsItsNewestErrors()
    {
        mModel->Append(QStringLiteral("A"), Errors("a", 1));
        mModel->Append(QStringLiteral("B"), Errors("b", ParseErrorModel::MAX_ERRORS + 25));

        QCOMPARE(mModel->ErrorCount(), ParseErrorModel::MAX_ERRORS);
        QCOMPARE(mModel->DroppedCount(), 26);
        // The heading, the errors and the count of the dropped ones.
        QCOMPARE(mModel->rowCount(), ParseErrorModel::MAX_ERRORS + 2);
        QCOMPARE(TextAt(*mModel, 0), QStringLiteral("B"));
        QVERIFY(TextAt(*mModel, 1).contains(QStringLiteral("b25")));
    }

    void TestOnlyAResetMakesErrorsCountAsTheFirstAgain()
    {
        const QSignalSpy first(&*mModel, &ParseErrorModel::firstBatchArrived);
        mModel->Append(QStringLiteral("A"), Errors("a", 1));
        mModel->Append(QStringLiteral("B"), Errors("b", 1));
        QCOMPARE(first.size(), 1);

        mModel->Clear();
        QCOMPARE(mModel->rowCount(), 0);
        QCOMPARE(mModel->ErrorCount(), 0);
        mModel->Append(QStringLiteral("C"), Errors("c", 1));
        QCOMPARE(first.size(), 1);

        const QSignalSpy counts(&*mModel, &ParseErrorModel::countsChanged);
        mModel->Reset();
        mModel->Reset();
        QCOMPARE(counts.size(), 1);
        mModel->Append(QStringLiteral("D"), Errors("d", 1));
        QCOMPARE(first.size(), 2);
    }

    void TestCopiedErrorsKeepTheirHeadings()
    {
        mModel->Append(QStringLiteral("A"), Errors("a", 2));
        mModel->Append(QStringLiteral("B"), Errors("b", 2));

        // A heading alone is nothing to copy.
        QCOMPARE(mModel->TextOf(RowsOf(*mModel, {0})), QString());
        QCOMPARE(
            mModel->TextOf(RowsOf(*mModel, {5, 2})).split(QLatin1Char('\n')),
            QStringList({QStringLiteral("A"), TextAt(*mModel, 2), QStringLiteral("B"), TextAt(*mModel, 5)})
        );

        mModel->Append(QStringLiteral("C"), Errors("c", ParseErrorModel::MAX_ERRORS - 2));
        const QStringList copied = mModel->TextOf(RowsOf(*mModel, {1})).split(QLatin1Char('\n'));
        QCOMPARE(copied.size(), 3);
        QCOMPARE(copied.front(), QStringLiteral("B"));
        QCOMPARE(copied.back(), TextAt(*mModel, mModel->rowCount() - 1));
    }
};

QTEST_MAIN(ParseErrorModelTest)
#include "parse_error_model_test.moc"
