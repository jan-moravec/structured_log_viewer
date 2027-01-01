/**
 * @brief The log and the proxies that the tests of the overview rail share.
 */
#pragma once

#include "models/log_filter_model.hpp"
#include "models/log_model.hpp"
#include "models/overview_rail_model.hpp"
#include "models/qt_streaming_log_sink.hpp"
#include "models/row_order_proxy_model.hpp"

#include <loglib/core/file_line_source.hpp>
#include <loglib/core/stop_token.hpp>
#include <loglib/parse/parse.hpp>
#include <loglib/parse/parser_options.hpp>

#include <QCoreApplication>
#include <QSignalSpy>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QTimer>
#include <QtTest/QtTest>

#include <fstream>
#include <memory>

using namespace logapp;

namespace apptest_support
{

// N rows of `{time, level, body}` JSON. `level` cycles through
// four canonical levels so buckets carry a mix of severities and
// dominant-level logic has something to disambiguate.
class RailFixture
{
public:
    explicit RailFixture(int rows)
    {
        QVERIFY2(mDir.isValid(), "QTemporaryDir creation must succeed");
        mPath = mDir.filePath("rail.jsonl");
        std::ofstream stream(mPath.toStdString(), std::ios::binary);
        QVERIFY2(stream.is_open(), "fixture must open for writing");
        static const QStringList LEVELS = {
            QStringLiteral("info"),
            QStringLiteral("warn"),
            QStringLiteral("error"),
            QStringLiteral("debug"),
        };
        for (int i = 0; i < rows; ++i)
        {
            const int hour = i / 3600;
            const int minute = (i / 60) % 60;
            const int second = i % 60;
            const QString line = QStringLiteral(R"({"time": "2026-01-01T%1:%2:%3", "level": "%4", "body": "msg %5"})")
                                     .arg(hour, 2, 10, QChar('0'))
                                     .arg(minute, 2, 10, QChar('0'))
                                     .arg(second, 2, 10, QChar('0'))
                                     .arg(LEVELS[i % LEVELS.size()])
                                     .arg(i);
            stream << line.toStdString() << '\n';
        }
    }

    [[nodiscard]] QString Path() const
    {
        return mPath;
    }

private:
    QTemporaryDir mDir;
    QString mPath;
};

// Feed the JSON at @p path into @p model synchronously (mirrors
// the `test_histogram_dock.cpp` pattern).
inline void StreamJsonPathInto(LogModel &model, const QString &path)
{
    QSignalSpy finishedSpy(&model, &LogModel::streamingFinished);
    QVERIFY(finishedSpy.isValid());

    auto fileSource = std::make_unique<loglib::FileLineSource>(path.toStdString());
    loglib::FileLineSource *parseSource = fileSource.get();
    const loglib::StopToken stopToken = model.BeginStreamingForSyncTest(std::move(fileSource));

    loglib::ParserOptions options;
    options.stopToken = stopToken;
    options.threads = 1;
    loglib::ParseFile(*parseSource, loglib::FormatSpec{.format = loglib::LogFormat::Json}, *model.Sink(), options);

    const bool finished = finishedSpy.count() > 0 || finishedSpy.wait(60000);
    QVERIFY2(finished, "streamingFinished must arrive within the timeout");
    model.EndStreaming(false);
}

// Waits for a pending rebuild, which is coalesced through a 50 ms
// timer (mirrors the histogram model). The timer may already have
// fired while the caller pumped events; the buckets are current then.
// A rail with no buckets yet is still waiting for its widget to size it.
inline void WaitForBucketsChanged(OverviewRailModel &model)
{
    QCoreApplication::processEvents();
    const auto *rebuildTimer = model.findChild<QTimer *>();
    if (model.BucketCount() > 0 && (rebuildTimer == nullptr || !rebuildTimer->isActive()))
    {
        return;
    }
    QSignalSpy spy(&model, &OverviewRailModel::bucketsChanged);
    QVERIFY(spy.isValid());
    QVERIFY2(spy.wait(60000), "bucketsChanged must arrive within the timeout");
}

// Wrap the proxy chain a production MainWindow builds so tests
// can drive the model against realistic mapToSource walks.
struct ProxyChain
{
    RowOrderProxyModel *rowOrder;
    LogFilterModel *filter;
};

inline ProxyChain BuildProxyChain(LogModel *model, QObject *parent)
{
    auto *rowOrder = new RowOrderProxyModel(*model, parent);
    auto *filter = new LogFilterModel(*rowOrder, parent);
    return {.rowOrder = rowOrder, .filter = filter};
}

} // namespace apptest_support
