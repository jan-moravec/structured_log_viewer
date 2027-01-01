#include "window/status_panel.hpp"

#include "dialogs/configuration_diagnostics_dialog.hpp"
#include "models/log_filter_model.hpp"
#include "models/log_model.hpp"
#include "models/parse_error_model.hpp"
#include "models/qt_streaming_log_sink.hpp"
#include "session/log_session.hpp"
#include "session/removed_anchors.hpp"
#include "session/session_description.hpp"
#include "session/session_filters.hpp"
#include "session/session_loader.hpp"
#include "support/column_labels.hpp"

#include <loglib/query/filter_compile.hpp>
#include <loglib/query/query_format.hpp>

#include <QApplication>
#include <QLabel>
#include <QLocale>
#include <QPushButton>
#include <QStatusBar>
#include <QStyle>

#include <cstddef>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace logapp
{

namespace
{

/** Formats a duration as minutes and seconds, with the hours in front once there are any. */
QString FormatElapsed(qint64 milliseconds)
{
    constexpr qint64 MS_PER_SEC = 1000;
    constexpr qint64 SEC_PER_MIN = 60;
    constexpr qint64 SEC_PER_HOUR = 60 * SEC_PER_MIN;
    const auto twoDigits = [](qint64 value) {
        constexpr int WIDTH = 2;
        constexpr int DECIMAL_BASE = 10;
        return QStringLiteral("%1").arg(value, WIDTH, DECIMAL_BASE, QLatin1Char('0'));
    };

    const qint64 seconds = milliseconds / MS_PER_SEC;
    const QString minutesAndSeconds =
        twoDigits((seconds % SEC_PER_HOUR) / SEC_PER_MIN) + QLatin1Char(':') + twoDigits(seconds % SEC_PER_MIN);
    const qint64 hours = seconds / SEC_PER_HOUR;
    return hours > 0 ? twoDigits(hours) + QLatin1Char(':') + minutesAndSeconds : minutesAndSeconds;
}

/** Formats a count with the digit grouping of the user. */
QString FormatCount(qlonglong count)
{
    return QLocale::system().toString(count);
}

/** Says what a session with a running source does. */
QString DescribeSource(const LogSession &session)
{
    const QString &name = session.Source().Name();
    const QString lines = FormatCount(session.StreamingLineCount());
    const QString errors = FormatCount(session.StreamingErrorCount());
    if (!session.Source().IsLive())
    {
        return StatusPanel::tr("Parsing %1 - %2 lines, %3 errors").arg(name, lines, errors);
    }
    // A source that is gone matters more than a pause.
    if (session.Source().IsWaiting())
    {
        const auto &source = session.Source().Descriptor();
        const bool isNetwork = source.has_value() && source->kind == loglib::SourceDescriptor::Kind::NetworkStream;
        return isNetwork ? StatusPanel::tr("Listening on %1 - waiting for the first sender").arg(name)
                         : StatusPanel::tr("Source unavailable - last seen %1 - %2 lines, %3 errors")
                               .arg(name, lines, errors);
    }
    if (const QtStreamingLogSink *sink = session.Model()->Sink(); sink != nullptr && sink->IsPaused())
    {
        const QString text = sink->IsPausedByUser() ? StatusPanel::tr("Paused - %1 lines, %2 buffered")
                                                    : StatusPanel::tr("Paused for export - %1 lines, %2 buffered");
        return text.arg(lines, FormatCount(static_cast<qlonglong>(sink->PausedLineCount())));
    }
    return StatusPanel::tr("Streaming %1 - %2 lines, %3 errors").arg(name, lines, errors);
}

/** Says what else there is to know about a live tail. It is appended to the text about the source. */
QString DescribeLiveTail(const LogSession &session)
{
    QString text;
    // The count of dropped lines stays after the pause, so that the user learns that lines are missing.
    const QtStreamingLogSink *sink = session.Model()->Sink();
    if (const auto dropped = sink != nullptr ? static_cast<qlonglong>(sink->PausedDropCount()) : 0; dropped > 0)
    {
        text += StatusPanel::tr(", %1 dropped while paused").arg(FormatCount(dropped));
    }
    if (const std::size_t dropped = session.NetworkDroppedBytes(); dropped > 0)
    {
        text += StatusPanel::tr(", %1 bytes dropped").arg(FormatCount(static_cast<qlonglong>(dropped)));
    }
    if (session.Source().SinceLive().isValid())
    {
        text += StatusPanel::tr(" - %1 since start").arg(FormatElapsed(session.Source().SinceLive().elapsed()));
    }
    return text;
}

} // namespace

StatusPanel::StatusPanel(QStatusBar *bar)
    : QObject(bar)
{
    const auto addLabel = [bar](const QString &objectName) {
        auto *label = new QLabel(bar);
        label->setObjectName(objectName);
        label->hide();
        bar->addPermanentWidget(label);
        return label;
    };
    const auto addButton = [this,
                            bar](const QString &objectName, std::optional<QStyle::StandardPixmap> icon, auto clicked) {
        auto *button = new QPushButton(bar);
        button->setObjectName(objectName);
        if (icon.has_value())
        {
            button->setIcon(QApplication::style()->standardIcon(*icon));
        }
        button->setFlat(true);
        button->setCursor(Qt::PointingHandCursor);
        button->hide();
        bar->addPermanentWidget(button);
        connect(button, &QPushButton::clicked, this, clicked);
        return button;
    };

    mRemovedAnchorsLabel = addLabel(QStringLiteral("removedAnchorsLabel"));
    mUndoRemovalButton =
        addButton(QStringLiteral("undoRemoveAnchorsStatusButton"), std::nullopt, &StatusPanel::undoRemovalClicked);
    mUndoRemovalButton->setText(tr("Undo"));
    mUndoRemovalButton->setToolTip(tr("Bring the removed anchors back, with their notes."));
    mUndoRemovalButton->setAccessibleName(tr("Undo removing anchors"));

    mSourceLabel = addLabel(QStringLiteral("streamingStatusLabel"));
    mRowsLabel = addLabel(QStringLiteral("rowsShownLabel"));
    mFilterProblemLabel = addLabel(QStringLiteral("filterProblemLabel"));

    mClearFiltersButton = addButton(
        QStringLiteral("clearFiltersStatusButton"), QStyle::SP_LineEditClearButton, &StatusPanel::clearFiltersClicked
    );
    mClearFiltersButton->setText(tr("Clear Filters"));
    mClearFiltersButton->setToolTip(tr("Clear all active filters and show every row."));
    mClearFiltersButton->setAccessibleName(tr("Clear all filters"));

    mClearSortButton = addButton(
        QStringLiteral("clearSortStatusButton"), QStyle::SP_LineEditClearButton, &StatusPanel::clearSortClicked
    );
    mClearSortButton->setText(tr("Clear Sort"));
    mClearSortButton->setAccessibleName(tr("Clear column sort"));

    mMismatchedColumnsButton = addButton(
        QStringLiteral("diagnosticsButton"), QStyle::SP_MessageBoxWarning, &StatusPanel::mismatchedColumnsClicked
    );
    mParseErrorsButton = addButton(
        QStringLiteral("parseErrorsStatusButton"), QStyle::SP_MessageBoxWarning, &StatusPanel::parseErrorsClicked
    );

    mRotationNotice.setSingleShot(true);
    connect(&mRotationNotice, &QTimer::timeout, this, &StatusPanel::RefreshSource);
}

void StatusPanel::Bind(LogSession *session)
{
    mConnections.Clear();
    // The notice belongs to the session that was shown when the file was rotated.
    if (session != mSession)
    {
        mRotationNotice.stop();
    }
    mSession = session;
    if (session == nullptr)
    {
        return;
    }

    const LogModel *const model = session->Model();
    const LogFilterModel *const shownRows = session->FilterProxy();

    // The session follows its model first, so its values are up to date here.
    mConnections += connect(session, &LogSession::presentationChanged, this, [this] {
        RefreshSource();
        // The end of a stream brings the count back.
        RefreshRows();
    });
    mConnections += connect(model, &LogModel::rotationDetected, this, [this] {
        // A later rotation starts the time again.
        mRotationNotice.start(ROTATION_NOTICE_TIME);
        RefreshSource();
    });
    mConnections +=
        connect(session->ParseErrors(), &ParseErrorModel::countsChanged, this, &StatusPanel::ShowParseErrorCount);
    mConnections += connect(model, &LogModel::errorCountChanged, this, &StatusPanel::RefreshSource);
    mConnections += connect(model, &LogModel::sourceStatusChanged, this, &StatusPanel::RefreshSource);
    mConnections += connect(model, &LogModel::lineCountChanged, this, &StatusPanel::RefreshSource);

    const auto refreshRowsAndSort = [this] {
        RefreshRows();
        RefreshSort();
    };
    mConnections += connect(model, &QAbstractItemModel::rowsInserted, this, refreshRowsAndSort);
    mConnections += connect(model, &QAbstractItemModel::rowsRemoved, this, refreshRowsAndSort);
    mConnections += connect(model, &QAbstractItemModel::modelReset, this, refreshRowsAndSort);
    mConnections += connect(shownRows, &QAbstractItemModel::rowsInserted, this, &StatusPanel::RefreshRows);
    mConnections += connect(shownRows, &QAbstractItemModel::rowsRemoved, this, &StatusPanel::RefreshRows);
    mConnections += connect(shownRows, &QAbstractItemModel::modelReset, this, refreshRowsAndSort);
    mConnections += connect(shownRows, &QAbstractItemModel::layoutChanged, this, refreshRowsAndSort);
    mConnections += connect(&session->Filters(), &SessionFilters::changed, this, &StatusPanel::RefreshRows);
    mConnections +=
        connect(session->AnchorRemovals(), &RemovedAnchors::changed, this, &StatusPanel::RefreshRemovedAnchors);

    // The sort is named after its column.
    mConnections += connect(model, &QAbstractItemModel::headerDataChanged, this, &StatusPanel::RefreshSort);
    mConnections += connect(model, &LogModel::columnHealthChanged, this, &StatusPanel::RefreshMismatchedColumns);

    RefreshSource();
    RefreshRows();
    RefreshSort();
    RefreshMismatchedColumns();
    RefreshRemovedAnchors();
    ShowParseErrorCount(session->ParseErrors()->ErrorCount(), session->ParseErrors()->DroppedCount());
}

void StatusPanel::RefreshRemovedAnchors()
{
    const std::size_t count = mSession.isNull() ? 0 : mSession->AnchorRemovals()->OfferedCount();
    if (count > 0)
    {
        mRemovedAnchorsLabel->setText(tr("Removed %Ln anchors", nullptr, static_cast<int>(count)));
    }
    mRemovedAnchorsLabel->setVisible(count > 0);
    mUndoRemovalButton->setVisible(count > 0);
}

void StatusPanel::RefreshSource()
{
    // There is nothing to say while the first file is only being opened. The progress bar shows that.
    const bool isOpeningFirst = !mSession.isNull() && mSession->Source().Name().isEmpty() &&
                                mSession->StreamingLineCount() == 0 && mSession->Loader()->IsOpeningFile();
    if (mSession.isNull() || !mSession->Source().IsActive() || isOpeningFirst)
    {
        mSourceLabel->clear();
        mSourceLabel->hide();
        return;
    }
    QString text = DescribeSource(*mSession);
    QString toolTip;
    if (mSession->Source().IsLive())
    {
        text += DescribeLiveTail(*mSession);
        if (mRotationNotice.isActive())
        {
            text += tr(" - rotated");
        }
        if (mSession->NetworkDroppedBytes() > 0)
        {
            toolTip = NetworkDropExplanation();
        }
    }
    mSourceLabel->setText(text);
    mSourceLabel->setToolTip(toolTip);
    mSourceLabel->show();
}

void StatusPanel::RefreshRows()
{
    RefreshFilterProblem();
    const int allRows = mSession.isNull() ? 0 : mSession->Model()->rowCount();
    if (allRows <= 0)
    {
        mRowsLabel->clear();
        mRowsLabel->hide();
        mClearFiltersButton->hide();
        return;
    }

    const int shownRows = mSession->FilterProxy()->rowCount();
    QString text;
    if (shownRows < allRows)
    {
        text = tr("%1 of %2 shown").arg(FormatCount(shownRows), FormatCount(allRows));
    }
    else if (!mSession->Source().IsActive())
    {
        // Until then, RefreshSource shows the same number.
        text = tr("%Ln lines", nullptr, allRows);
    }
    // Every batch of a stream comes here more than once, and setting the same text would still lay out the bar.
    if (mRowsLabel->text() != text)
    {
        mRowsLabel->setText(text);
    }
    mRowsLabel->setVisible(!text.isEmpty());

    // A filter that accepts every row is still a filter that the user may want to remove. The expression also has the
    // parts that only the advanced editor can show.
    mClearFiltersButton->setVisible(!loglib::AcceptsEverything(mSession->View().expression));
}

void StatusPanel::RefreshFilterProblem()
{
    QString text;
    if (!mSession.isNull() && mSession->Model()->rowCount() > 0)
    {
        const std::vector<std::string> problems =
            loglib::FindFilterProblems(mSession->View().expression, mSession->Model()->Layout());
        if (!problems.empty())
        {
            text = tr("Filter: %1").arg(QString::fromStdString(problems.front()));
        }
    }
    mFilterProblemLabel->setText(text);
    mFilterProblemLabel->setVisible(!text.isEmpty());
}

void StatusPanel::RefreshSort()
{
    const int column = mSession.isNull() ? -1 : mSession->FilterProxy()->SortColumn();
    if (column < 0 || mSession->Model()->rowCount() <= 0)
    {
        mClearSortButton->hide();
        return;
    }
    const auto &columns = mSession->Model()->Layout().Columns();
    const QString label = std::cmp_less(column, columns.size()) ? ColumnLabel(columns, static_cast<std::size_t>(column))
                                                                : tr("(unknown column)");
    const QString direction =
        mSession->FilterProxy()->SortOrder() == Qt::DescendingOrder ? tr("descending") : tr("ascending");
    mClearSortButton->setToolTip(tr("Sorted by \"%1\" (%2) - click to clear.").arg(label, direction));
    mClearSortButton->show();
}

void StatusPanel::RefreshMismatchedColumns()
{
    const int count = mSession.isNull() ? 0 : ConfigurationDiagnosticsDialog::MismatchedColumnCount(*mSession->Model());
    mMismatchedColumnsButton->setVisible(count > 0);
    if (count == 0)
    {
        mMismatchedColumnsButton->setText({});
        mMismatchedColumnsButton->setToolTip({});
        return;
    }
    mMismatchedColumnsButton->setText(tr("%n column mismatches", nullptr, count));
    mMismatchedColumnsButton->setToolTip(
        tr("%n columns have values that do not match the configured type. "
           "Click to open Configuration Diagnostics.",
           nullptr,
           count)
    );
}

void StatusPanel::ShowParseErrorCount(int count, int droppedCount)
{
    const bool hasErrors = count > 0 || droppedCount > 0;
    mParseErrorsButton->setVisible(hasErrors);
    if (!hasErrors)
    {
        mParseErrorsButton->setText({});
        mParseErrorsButton->setToolTip({});
        return;
    }
    if (droppedCount > 0)
    {
        // The dock lists fewer errors than there were, so the button gives both numbers.
        mParseErrorsButton->setText(
            tr("%Ln parse errors (+%1 dropped)", nullptr, count).arg(FormatCount(droppedCount))
        );
        mParseErrorsButton->setToolTip(tr("%Ln parse errors in this session (%1 visible, %2 earlier dropped). Click to "
                                          "open the Parse Errors panel.",
                                          nullptr,
                                          count + droppedCount)
                                           .arg(FormatCount(count), FormatCount(droppedCount)));
        return;
    }
    mParseErrorsButton->setText(tr("%Ln parse errors", nullptr, count));
    mParseErrorsButton->setToolTip(
        tr("%Ln parse errors in this session. Click to open the Parse Errors panel.", nullptr, count)
    );
}

} // namespace logapp
