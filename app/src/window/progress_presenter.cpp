#include "window/progress_presenter.hpp"

#include "session/log_session.hpp"
#include "session/session_exporter.hpp"
#include "session/session_loader.hpp"
#include "support/readable_amount.hpp"
#include "views/log_session_view.hpp"

#include <QFileInfo>
#include <QLocale>
#include <QProgressDialog>
#include <QWidget>

#include <algorithm>
#include <limits>

namespace
{

constexpr int POLL_INTERVAL_MS = 200;

/** Most operations end sooner, and a dialog that only flashes would be a nuisance. */
constexpr qint64 DIALOG_DELAY_MS = 500;

constexpr int PERCENT_MAX = 100;

[[nodiscard]] int PercentOf(qint64 done, qint64 total)
{
    return static_cast<int>(std::min<qint64>(PERCENT_MAX * done / total, PERCENT_MAX));
}

} // namespace

ProgressPresenter::ProgressPresenter(QWidget *window)
    : QObject(window), mWindow(window)
{
    mPollTimer.setInterval(POLL_INTERVAL_MS);
    connect(&mPollTimer, &QTimer::timeout, this, &ProgressPresenter::Refresh);
}

void ProgressPresenter::AddSession(LogSession *session, LogSessionView *view)
{
    Entry entry{.session = session, .view = view, .connections = {}, .runningFor = {}};
    entry.connections += connect(session->Loader(), &SessionLoader::stateChanged, this, &ProgressPresenter::Refresh);
    entry.connections +=
        connect(session->Exporter(), &SessionExporter::runningChanged, this, &ProgressPresenter::Refresh);
    entry.connections +=
        connect(view, &LogSessionView::progressCancelRequested, this, [this, session] { Cancel(session); });
    mEntries.push_back(std::move(entry));
}

void ProgressPresenter::RemoveSession(const LogSession *session)
{
    std::erase_if(mEntries, [session](const Entry &entry) { return entry.session == session; });
    Refresh();
}

void ProgressPresenter::SetActiveSession(const LogSession *session)
{
    mActiveSession = session;
    Refresh();
}

void ProgressPresenter::SetDialogEnabled(bool enabled)
{
    mDialogEnabled = enabled;
    Refresh();
}

std::optional<ProgressPresenter::Operation> ProgressPresenter::DescribeOperation(const LogSession &session)
{
    if (const SessionLoader &loader = *session.Loader(); loader.IsOpeningFile())
    {
        const QString name = QFileInfo(loader.OpeningPath()).fileName();
        const qint64 total = loader.BytesTotal();
        if (total <= 0)
        {
            return Operation{.title = tr("Opening"), .label = tr("Opening %1\nPreparing\u2026").arg(name)};
        }
        const qint64 read = loader.BytesRead();
        return Operation{
            .title = tr("Opening"),
            .label =
                tr("Opening %1\n%2 / %3 read").arg(name, logapp::ReadableBytes(read), logapp::ReadableBytes(total)),
            .percent = PercentOf(read, total),
        };
    }
    if (const SessionExporter &exporter = *session.Exporter(); exporter.IsRunning())
    {
        const QString name = QFileInfo(exporter.Destination()).fileName();
        const qint64 total = exporter.RowsTotal();
        if (total <= 0)
        {
            return Operation{.title = tr("Exporting"), .label = tr("Exporting %1\nPreparing\u2026").arg(name)};
        }
        const qint64 written = exporter.RowsWritten();
        // All arguments go in at once, because the name of a file can contain a percent sign and a digit.
        const QLocale locale;
        return Operation{
            .title = tr("Exporting"),
            .label = tr("Exporting %1\n%2 of %3 rows").arg(name, locale.toString(written), locale.toString(total)),
            .percent = PercentOf(written, total),
        };
    }
    return std::nullopt;
}

void ProgressPresenter::Refresh()
{
    bool anyRunning = false;
    const Entry *active = nullptr;
    std::optional<Operation> activeOperation;
    for (Entry &entry : mEntries)
    {
        if (entry.session.isNull() || entry.view.isNull())
        {
            continue;
        }
        const std::optional<Operation> operation = DescribeOperation(*entry.session);
        if (operation.has_value())
        {
            anyRunning = true;
            if (!entry.runningFor.isValid())
            {
                entry.runningFor.start();
                entry.cancelled = false;
            }
            entry.view->ShowOperationProgress(operation->label, operation->percent);
        }
        else
        {
            entry.runningFor.invalidate();
            entry.view->HideOperationProgress();
        }
        entry.view->SetContentEnabled(!operation.has_value());
        if (entry.session == mActiveSession)
        {
            active = &entry;
            activeOperation = operation;
        }
    }
    if (!anyRunning)
    {
        mPollTimer.stop();
    }
    else if (!mPollTimer.isActive())
    {
        mPollTimer.start();
    }
    RefreshDialog(active, activeOperation);
}

void ProgressPresenter::RefreshDialog(const Entry *entry, const std::optional<Operation> &operation)
{
    if (!mDialogEnabled || entry == nullptr || !operation.has_value() || entry->cancelled ||
        entry->runningFor.elapsed() < DIALOG_DELAY_MS)
    {
        if (mDialog != nullptr)
        {
            mDialog->reset();
            mDialog->hide();
        }
        return;
    }
    if (mDialog == nullptr)
    {
        mDialog = new QProgressDialog(mWindow);
        mDialog->setWindowModality(Qt::NonModal);
        mDialog->setAutoClose(false);
        mDialog->setAutoReset(false);
        // The dialog would otherwise decide on its own when to show itself.
        mDialog->setMinimumDuration(std::numeric_limits<int>::max());
        connect(mDialog, &QProgressDialog::canceled, this, [this] { Cancel(mActiveSession); });
    }
    mDialog->setWindowTitle(operation->title);
    mDialog->setLabelText(operation->label);
    mDialog->setRange(0, operation->percent < 0 ? 0 : PERCENT_MAX);
    mDialog->setValue(std::max(operation->percent, 0));
    if (!mDialog->isVisible())
    {
        mDialog->show();
    }
}

void ProgressPresenter::Cancel(const LogSession *session)
{
    const auto entry =
        std::ranges::find_if(mEntries, [session](const Entry &candidate) { return candidate.session == session; });
    if (entry == mEntries.end() || entry->session.isNull())
    {
        return;
    }
    entry->cancelled = true;
    entry->session->Loader()->RequestStop();
    entry->session->Exporter()->RequestStop();
}
