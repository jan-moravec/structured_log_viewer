/**
 * @brief Log files and window commands that the tests of the tabs of a window share.
 */
#pragma once

#include "models/log_model.hpp"
#include "session/log_session.hpp"
#include "session/session_exporter.hpp"
#include "session/session_filters.hpp"
#include "tabs/session_opener.hpp"
#include "tabs/session_tabs.hpp"
#include "window/main_window.hpp"

#include <loglib/config/filter_expression.hpp>
#include <loglib/config/log_configuration.hpp>

#include <QAction>
#include <QByteArray>
#include <QFile>
#include <QMenu>
#include <QSignalSpy>
#include <QString>
#include <QStringList>
#include <QTextStream>
#include <QUuid>
#include <QtTest/QtTest>
#include <zlib.h>

#include <string>

using namespace logapp;

namespace apptest_support
{

inline QString WriteJsonlFixture(const QString &path, int rowCount)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text))
    {
        return {};
    }
    QTextStream out(&file);
    for (int i = 0; i < rowCount; ++i)
    {
        out << "{\"n\":" << i << "}\n";
    }
    return path;
}

/** Exports a session with the settings that the dialog offers first. */
inline void ExportBundle(const LogSession &session, const QString &path)
{
    constexpr int COMPRESSION_LEVEL = 3;
    session.Exporter()->ExportBundle(path, COMPRESSION_LEVEL, /*totalWorkers=*/0);
}

/** Adds text to the end of a file, which a running tail then reads. */
inline bool AppendText(const QString &path, const QByteArray &text)
{
    QFile file(path);
    return file.open(QIODevice::WriteOnly | QIODevice::Append) && file.write(text) == text.size();
}

inline void LoadFileIntoActiveTab(MainWindow &window, const QString &path)
{
    LogModel *model = window.ActiveSession() != nullptr ? window.ActiveSession()->Model() : nullptr;
    QVERIFY(model != nullptr);
    if (model == nullptr)
    {
        return;
    }
    const QSignalSpy spy(model, &LogModel::streamingFinished);
    window.Opener()->Open({path});
    QTRY_VERIFY_WITH_TIMEOUT(spy.count() >= 1, 60000);
    QVERIFY(model->rowCount() > 0);
}

inline QByteArray GzipCompress(const QByteArray &bytes)
{
    z_stream strm{};
    const int initRc = ::deflateInit2(&strm, Z_DEFAULT_COMPRESSION, Z_DEFLATED, 15 + 16, 8, Z_DEFAULT_STRATEGY);
    if (initRc != Z_OK)
    {
        qFatal("zlib deflateInit2 must succeed (rc=%d)", initRc);
    }
    QByteArray out;
    out.resize(static_cast<qsizetype>(::deflateBound(&strm, static_cast<uLong>(bytes.size()))));
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-const-cast)
    strm.next_in = const_cast<Bytef *>(reinterpret_cast<const Bytef *>(bytes.constData()));
    strm.avail_in = static_cast<uInt>(bytes.size());
    strm.next_out = reinterpret_cast<Bytef *>(out.data());
    strm.avail_out = static_cast<uInt>(out.size());
    const int rc = ::deflate(&strm, Z_FINISH);
    if (rc != Z_STREAM_END)
    {
        ::deflateEnd(&strm);
        qFatal("zlib deflate(Z_FINISH) must consume the fixture (rc=%d)", rc);
    }
    out.resize(static_cast<qsizetype>(strm.total_out));
    ::deflateEnd(&strm);
    return out;
}

inline QString WriteGzipJsonl(const QString &path, int rowCount)
{
    QByteArray uncompressed;
    for (int i = 0; i < rowCount; ++i)
    {
        uncompressed += QByteArray("{\"n\":") + QByteArray::number(i) + "}\n";
    }
    const QByteArray gzipped = GzipCompress(uncompressed);
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
    {
        return {};
    }
    if (file.write(gzipped) != gzipped.size())
    {
        return {};
    }
    return path;
}

inline QStringList FilterMenuTitles(const MainWindow &window)
{
    const auto *menu = window.findChild<QMenu *>(QStringLiteral("menuFilters"));
    QStringList titles;
    if (menu == nullptr)
    {
        return titles;
    }
    const auto actions = menu->actions();
    for (const QAction *action : actions)
    {
        if (action != nullptr && !action->data().toString().isNull())
        {
            titles.append(action->text());
        }
    }
    return titles;
}

/** Chooses a command from the menus of the window. */
inline void Trigger(const MainWindow &window, const char *action)
{
    auto *command = window.findChild<QAction *>(QLatin1String(action));
    QVERIFY2(command != nullptr, action);
    command->trigger();
}

inline void AddContainsFilter(MainWindow &window, const QString &token)
{
    loglib::FilterCondition rule;
    rule.test = loglib::TextCondition{.match = loglib::TextMatch::Contains, .pattern = token.toStdString()};
    rule.columnKeys = {"n"};
    window.ActiveSession()->Filters().Set(QUuid::createUuid().toString().toStdString(), {.condition = rule});
}

[[nodiscard]] inline loglib::HighlightRule MakeHighlightRule()
{
    loglib::HighlightRule rule;
    rule.name = "needle-rule";
    rule.condition.columnKeys = {"n"};
    rule.condition.test = loglib::TextCondition{.match = loglib::TextMatch::Contains, .pattern = "needle"};
    return rule;
}

} // namespace apptest_support
