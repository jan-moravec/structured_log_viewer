#include "views/goto_navigator.hpp"

#include "models/anchor_manager.hpp"
#include "models/log_filter_model.hpp"
#include "models/log_model.hpp"
#include "models/row_order_proxy_model.hpp"
#include "session/log_session.hpp"
#include "session/session_loader.hpp"
#include "support/qstring_path.hpp"
#include "views/goto_dialogs.hpp"
#include "views/log_table_view.hpp"

#include <loglib/config/log_configuration.hpp>
#include <loglib/time/time_input.hpp>
#include <loglib/time/time_zone_context.hpp>

#include <QByteArray>
#include <QDialog>
#include <QInputDialog>
#include <QItemSelectionModel>
#include <QModelIndex>
#include <QWidget>

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <span>
#include <string_view>

namespace logapp
{

GotoNavigator::GotoNavigator(LogSession &session, LogTableView &table, QWidget *parent)
    : QObject(parent), mSession(session), mTable(table), mDialogParent(parent)
{
    // Line numbers and times of the last log say nothing about the next one.
    connect(session.Loader(), &SessionLoader::sourceReset, this, &GotoNavigator::ClearGotoStickyInputs);
}

bool GotoNavigator::IsShown(int sourceRow) const
{
    const QModelIndex shown = mSession.RowOrderProxy()->mapFromSource(mSession.Model()->index(sourceRow, 0));
    return shown.isValid() && mSession.FilterProxy()->mapFromSource(shown).isValid();
}

void GotoNavigator::SelectProxyRow(int proxyRow)
{
    const QModelIndex cell = mTable.FirstShownCell(proxyRow);
    if (!cell.isValid())
    {
        return;
    }
    mTable.clearSelection();
    // Centered, so that the user sees what is around the row.
    mTable.scrollTo(cell, QAbstractItemView::PositionAtCenter);
    mTable.selectionModel()->select(cell, QItemSelectionModel::Select | QItemSelectionModel::Rows);
    mTable.selectionModel()->setCurrentIndex(cell, QItemSelectionModel::NoUpdate);
}

void GotoNavigator::SelectSourceRow(int sourceRow)
{
    const LogModel *const model = mSession.Model();
    // The row of the caller can be gone, after eviction or after another log was opened.
    if (sourceRow >= 0 && sourceRow < model->rowCount())
    {
        const QModelIndex ordered = mSession.RowOrderProxy()->mapFromSource(model->index(sourceRow, 0));
        const QModelIndex shown = mSession.FilterProxy()->mapFromSource(ordered);
        if (shown.isValid() && mTable.FirstShownCell(shown.row()).isValid())
        {
            SelectProxyRow(shown.row());
            return;
        }
    }
    emit statusMessageRequested(tr("Row is not currently visible."));
}

void GotoNavigator::PromptGotoLine()
{
    const int rowCount = mSession.Model()->rowCount();
    if (rowCount == 0)
    {
        emit statusMessageRequested(tr("No log loaded."));
        return;
    }

    const auto dialog = AskForLine(rowCount, mLastGotoLineInput, mDialogParent);
    if (dialog->exec() != QDialog::Accepted)
    {
        return;
    }

    mLastGotoLineInput = dialog->textValue();
    ExecuteGotoLine(mLastGotoLineInput);
}

void GotoNavigator::ExecuteGotoLine(const QString &input)
{
    // The count is read now, because rows can go while the dialog is open.
    const int rowCount = mSession.Model()->rowCount();
    if (rowCount == 0)
    {
        emit statusMessageRequested(tr("No log loaded."));
        return;
    }

    bool ok = false;
    const int oneBased = input.toInt(&ok);
    if (!ok || oneBased < 1 || oneBased > rowCount)
    {
        emit statusMessageRequested(tr("Line %1 is out of range (1 - %2).").arg(input, QString::number(rowCount)));
        return;
    }

    // Say that the filter hides the line. SelectSourceRow only says that it is not visible.
    if (!IsShown(oneBased - 1))
    {
        emit statusMessageRequested(tr("Line %1 is currently filtered out.").arg(QString::number(oneBased)));
        return;
    }

    // An error from the last try no longer applies.
    emit statusMessageRequested(QString());
    SelectSourceRow(oneBased - 1);
}

void GotoNavigator::GotoParseErrorLines(const QString &source, quint64 firstLine, quint64 lastLine)
{
    // Line numbers restart in every file, so the row must come from the source of the error.
    const loglib::LogData &logData = mSession.Model()->Table().Data();
    std::vector<const loglib::LineSource *> sources;
    if (!source.isEmpty())
    {
        const std::filesystem::path sourcePath = QStringToFsPath(source);
        for (const auto &candidate : logData.Sources())
        {
            if (candidate != nullptr && candidate->Path() == sourcePath)
            {
                sources.push_back(candidate.get());
            }
        }
    }

    // A line that did not parse has no row, so the jump goes to the first row at or after the error. Rows of one source
    // are in line order. Error lines count from 1 and row line ids from 0.
    int sourceRow = -1;
    const std::span<const loglib::LogLine> lines = logData.Lines();
    for (std::size_t i = 0; i < lines.size(); ++i)
    {
        if (!source.isEmpty() && std::ranges::find(sources, lines[i].Source()) == sources.end())
        {
            continue;
        }
        const quint64 line = static_cast<quint64>(lines[i].LineId()) + 1;
        if (line >= firstLine)
        {
            sourceRow = static_cast<int>(i);
            break;
        }
    }
    const QString lineText =
        firstLine == lastLine ? QString::number(firstLine) : tr("%1-%2").arg(firstLine).arg(lastLine);
    if (sourceRow < 0)
    {
        emit statusMessageRequested(tr("No row at or after line %1.").arg(lineText));
        return;
    }
    if (!IsShown(sourceRow))
    {
        emit statusMessageRequested(tr("Line %1 is currently filtered out.").arg(lineText));
        return;
    }
    SelectSourceRow(sourceRow);
}

std::optional<GotoNavigator::GotoTimestampParse> GotoNavigator::ParseGotoTimestampInput(
    const QString &input, const std::vector<std::string> &columnParseFormats, std::chrono::system_clock::time_point now
)
{
    const QByteArray utf8 = input.toUtf8();
    const auto parsed = loglib::ParseTimeInput(
        std::string_view(utf8.constData(), static_cast<std::size_t>(utf8.size())), columnParseFormats, now
    );
    if (!parsed.has_value())
    {
        return std::nullopt;
    }
    return GotoTimestampParse{.micros = parsed->microseconds, .isNaive = parsed->isNaive};
}

void GotoNavigator::PromptGotoTimestamp()
{
    const LogModel *const model = mSession.Model();
    if (model->rowCount() == 0)
    {
        emit statusMessageRequested(tr("No log loaded."));
        return;
    }
    if (!loglib::FirstTimeColumnIndex(model->Layout()).has_value())
    {
        emit statusMessageRequested(tr("This log has no timestamp column."));
        return;
    }

    const auto dialog = AskForTimestamp(mLastGotoTimestampInput, mDialogParent);
    if (dialog->exec() != QDialog::Accepted)
    {
        return;
    }

    ExecuteGotoTimestamp(dialog->textValue(), std::chrono::system_clock::now());
}

void GotoNavigator::ExecuteGotoTimestamp(const QString &input, std::chrono::system_clock::time_point now)
{
    const LogModel *const model = mSession.Model();
    if (model->rowCount() == 0)
    {
        emit statusMessageRequested(tr("No log loaded."));
        return;
    }
    const auto &layout = model->Layout();
    const std::optional<std::size_t> timeColumn = loglib::FirstTimeColumnIndex(layout);
    if (!timeColumn.has_value())
    {
        emit statusMessageRequested(tr("This log has no timestamp column."));
        return;
    }

    // Kept before it is read, so that the user can correct a wrong text.
    mLastGotoTimestampInput = input;

    const std::optional<GotoTimestampParse> parsed =
        ParseGotoTimestampInput(input, layout.Columns()[*timeColumn].parseFormats, now);
    if (!parsed.has_value())
    {
        emit statusMessageRequested(tr("Could not parse timestamp."));
        return;
    }
    // The cells hold UTC. A time without a zone is a time of the display zone, as the table shows it.
    const std::int64_t target = parsed->isNaive ? model->TimeZone().LocalToUtc(parsed->micros) : parsed->micros;

    const int sourceRow = FindRowAtOrAfter(*mSession.FilterProxy(), static_cast<int>(*timeColumn), target);
    if (sourceRow < 0)
    {
        emit statusMessageRequested(tr("No visible row at or after that time."));
        return;
    }
    // An error from the last try no longer applies.
    emit statusMessageRequested(QString());
    SelectSourceRow(sourceRow);
}

std::vector<int> GotoNavigator::AnchoredProxyRows() const
{
    const LogModel *const model = mSession.Model();
    // There are far fewer anchors than rows, so go through the anchors and not through the table.
    const auto anchors = mSession.Anchors()->Entries();
    std::vector<int> rows;
    rows.reserve(anchors.size());
    for (const auto &entry : anchors)
    {
        const int sourceRow =
            model->Anchors().RowOf(AnchorManager::Key{.locator = entry.pathKey, .lineId = entry.lineId});
        if (sourceRow < 0)
        {
            // The anchor outlived its row.
            continue;
        }
        const QModelIndex ordered = mSession.RowOrderProxy()->mapFromSource(model->index(sourceRow, 0));
        if (const QModelIndex shown = mSession.FilterProxy()->mapFromSource(ordered); shown.isValid())
        {
            rows.push_back(shown.row());
        }
    }
    // In the order of the table, which is what next and previous mean. Two anchors on one row are one stop.
    std::ranges::sort(rows);
    rows.erase(std::ranges::unique(rows).begin(), rows.end());
    return rows;
}

void GotoNavigator::JumpToAnchor(bool forward)
{
    if (mSession.Anchors()->Empty())
    {
        emit statusMessageRequested(tr("No anchors set."));
        return;
    }
    const std::vector<int> anchored = AnchoredProxyRows();
    if (anchored.empty())
    {
        emit statusMessageRequested(tr("No anchored rows are currently visible."));
        return;
    }

    // Without a current row, the first step goes to the first or the last anchor.
    int current = mTable.currentIndex().isValid() ? mTable.currentIndex().row() : -1;
    if (current < 0)
    {
        current = forward ? -1 : mSession.FilterProxy()->rowCount();
    }

    if (forward)
    {
        const auto next = std::ranges::upper_bound(anchored, current);
        SelectProxyRow(next != anchored.end() ? *next : anchored.front());
    }
    else
    {
        const auto after = std::ranges::lower_bound(anchored, current);
        SelectProxyRow(after != anchored.begin() ? *(after - 1) : anchored.back());
    }
}

} // namespace logapp
