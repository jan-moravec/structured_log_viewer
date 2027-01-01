#include "session/session_description.hpp"

#include "models/log_model.hpp"
#include "models/qt_streaming_log_sink.hpp"
#include "session/input_files.hpp"
#include "session/log_session.hpp"
#include "session/session_exporter.hpp"
#include "session/session_loader.hpp"
#include "session/session_source.hpp"
#include "session/source_label.hpp"

#include <loglib/config/log_configuration.hpp>

#include <QCoreApplication>
#include <QFileInfo>
#include <QLocale>
#include <QStringList>

#include <algorithm>
#include <array>
#include <cstddef>

namespace
{

/** The context of the translations of this file. */
constexpr auto TR_CONTEXT = "SessionDescription";

QString Tr(const char *text, int count = -1)
{
    return QCoreApplication::translate(TR_CONTEXT, text, nullptr, count);
}

/** How a tab shows one activity. */
struct ActivityMark
{
    SessionActivity activity;
    const char *symbol;
    const char *word;
};

/** One entry for each activity except Idle, which has no mark. */
constexpr std::array ACTIVITY_MARKS = {
    ActivityMark{
        .activity = SessionActivity::Failed,
        .symbol = "\u26A0",
        .word = QT_TRANSLATE_NOOP("SessionDescription", "Failed"),
    },
    ActivityMark{
        .activity = SessionActivity::Disconnected,
        .symbol = "\u2205",
        .word = QT_TRANSLATE_NOOP("SessionDescription", "Disconnected"),
    },
    ActivityMark{
        .activity = SessionActivity::Listening,
        .symbol = "\u25CB",
        .word = QT_TRANSLATE_NOOP("SessionDescription", "Listening"),
    },
    ActivityMark{
        .activity = SessionActivity::Paused,
        .symbol = "\u23F8",
        .word = QT_TRANSLATE_NOOP("SessionDescription", "Paused"),
    },
    ActivityMark{
        .activity = SessionActivity::Live,
        .symbol = "\u25B6",
        .word = QT_TRANSLATE_NOOP("SessionDescription", "Live"),
    },
    ActivityMark{
        .activity = SessionActivity::Decompressing,
        .symbol = "\u21BB",
        .word = QT_TRANSLATE_NOOP("SessionDescription", "Decompressing"),
    },
    ActivityMark{
        .activity = SessionActivity::Exporting,
        .symbol = "\u21E7",
        .word = QT_TRANSLATE_NOOP("SessionDescription", "Exporting"),
    },
    ActivityMark{
        .activity = SessionActivity::Parsing,
        .symbol = "\u2026",
        .word = QT_TRANSLATE_NOOP("SessionDescription", "Parsing"),
    },
    ActivityMark{
        .activity = SessionActivity::Waiting,
        .symbol = "\u29D6",
        .word = QT_TRANSLATE_NOOP("SessionDescription", "Waiting"),
    },
};

const ActivityMark *MarkOf(SessionActivity activity)
{
    // The iterator of an array is a pointer only in some standard libraries.
    // NOLINTNEXTLINE(readability-qualified-auto)
    const auto mark = std::ranges::find(ACTIVITY_MARKS, activity, &ActivityMark::activity);
    return mark != ACTIVITY_MARKS.end() ? &*mark : nullptr;
}

QString NameFrom(const SessionLabels &labels)
{
    return labels.shortLabel.isEmpty() ? Tr(QT_TRANSLATE_NOOP("SessionDescription", "Untitled")) : labels.shortLabel;
}

} // namespace

SessionActivity ActivityOf(const LogSession &session, bool hasFailureNotice)
{
    if (hasFailureNotice || session.Loader()->HasOpenErrors())
    {
        return SessionActivity::Failed;
    }
    const std::optional<loglib::SourceDescriptor> &source = session.Source().Descriptor();
    const bool isNetwork = source.has_value() && source->kind == loglib::SourceDescriptor::Kind::NetworkStream;
    const bool isStdin = source.has_value() && source->kind == loglib::SourceDescriptor::Kind::Stdin;
    const bool waits = session.Source().IsWaiting();
    // A network source only waits until the first bytes arrive, so nothing has connected yet.
    if (waits && isStdin)
    {
        return SessionActivity::Disconnected;
    }
    if (waits && isNetwork)
    {
        return SessionActivity::Listening;
    }
    if (const QtStreamingLogSink *sink = session.Model()->Sink(); sink != nullptr && sink->IsPaused())
    {
        return SessionActivity::Paused;
    }
    if (session.Source().IsLive() && !waits)
    {
        return SessionActivity::Live;
    }
    if (session.Loader()->IsOpeningFile())
    {
        return SessionActivity::Decompressing;
    }
    if (session.Exporter()->IsRunning())
    {
        return SessionActivity::Exporting;
    }
    // Parsing is shown until the last row is read.
    if (session.Source().State() == SourceState::Loading)
    {
        return SessionActivity::Parsing;
    }
    return waits ? SessionActivity::Waiting : SessionActivity::Idle;
}

SessionLabels LabelsOf(const LogSession &session)
{
    SessionLabels labels;
    const std::optional<loglib::SourceDescriptor> &source = session.Source().Descriptor();
    const QString streamingFileName = session.Source().Name();
    const bool hasLocators = source.has_value() && !source->locators.empty();

    // The tab has no room for the path. Files get the same name as in Recent Sessions.
    if (hasLocators && source->kind == loglib::SourceDescriptor::Kind::File)
    {
        loglib::LogConfiguration named;
        // The name of a followed file must not change with every rotated file that loads before it.
        named.source = source->follow ? session.Loader()->SourceWithWaitingFiles() : *source;
        labels.shortLabel = logapp::LabelOf(named.source);
        labels.tooltip = QString::fromStdString(MainLocatorOf(*named.source).path);
        if (labels.tooltip.isEmpty())
        {
            labels.tooltip = streamingFileName;
        }
    }
    else if (!streamingFileName.isEmpty())
    {
        labels.tooltip = streamingFileName;
        const QString basename = QFileInfo(streamingFileName).fileName();
        // A path that ends in a separator has no file name.
        labels.shortLabel = basename.isEmpty() ? streamingFileName : basename;
    }
    else if (hasLocators)
    {
        labels.shortLabel = logapp::LabelOf(source);
        labels.tooltip = labels.shortLabel;
    }
    else
    {
        labels.shortLabel = session.FallbackTabLabel();
        labels.tooltip = labels.shortLabel;
    }
    labels.sourceLabel = labels.tooltip;

    if (const QString &custom = session.CustomTabLabel(); !custom.isEmpty())
    {
        labels.shortLabel = custom;
        if (labels.tooltip.isEmpty())
        {
            labels.tooltip = custom;
            labels.sourceLabel = custom;
        }
    }
    return labels;
}

QString NameOf(const LogSession &session)
{
    return NameFrom(LabelsOf(session));
}

SessionDescription DescribeSession(const LogSession &session, bool hasFailureNotice)
{
    const SessionLabels labels = LabelsOf(session);
    const QString name = NameFrom(labels);
    const std::size_t errorCount = session.StreamingErrorCount();

    SessionDescription description;
    description.hasParseErrors = errorCount > 0;
    description.title = name;
    // An empty tab stays ready for another log, and a log that is open works without the files that are missing.
    const bool hasFailed = hasFailureNotice || (session.Source().State() == SourceState::Named &&
                                                !session.Loader()->OpenFailures().empty());
    description.state = Tr(QT_TRANSLATE_NOOP("SessionDescription", "Idle"));
    if (const ActivityMark *const mark = MarkOf(ActivityOf(session, hasFailed)); mark != nullptr)
    {
        description.state = Tr(mark->word);
        description.title =
            QStringLiteral("%1 %2 \u2014 %3").arg(QString::fromUtf8(mark->symbol), name, description.state);
    }
    if (session.HasUnsavedChanges())
    {
        description.title += QStringLiteral(" \u25CF");
    }

    QStringList lines;
    lines << (labels.tooltip.isEmpty() ? name : labels.tooltip);
    lines << description.state;
    if (session.HasUnsavedChanges())
    {
        lines << Tr(QT_TRANSLATE_NOOP("SessionDescription", "Unsaved changes"));
    }
    if (errorCount > 0)
    {
        lines << Tr(QT_TRANSLATE_N_NOOP("SessionDescription", "%n parse errors"), static_cast<int>(errorCount));
    }
    if (const std::size_t dropped = session.NetworkDroppedBytes(); dropped > 0)
    {
        lines << Tr(QT_TRANSLATE_NOOP("SessionDescription", "%1 bytes dropped. %2"))
                     .arg(QLocale::system().toString(static_cast<qlonglong>(dropped)), NetworkDropExplanation());
    }
    description.tooltip = lines.join(QLatin1Char('\n'));
    return description;
}

QString NetworkDropExplanation()
{
    return Tr("The network stream was read more slowly than the sender wrote, so the oldest bytes were dropped.");
}
