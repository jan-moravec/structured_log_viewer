#include "commands/filter_controller.hpp"

#include "dialogs/advanced_filter_editor.hpp"
#include "dialogs/filter_editor.hpp"
#include "models/log_model.hpp"
#include "session/cell_filter.hpp"
#include "session/filter_title.hpp"
#include "session/filter_validation.hpp"
#include "session/log_session.hpp"
#include "session/session_description.hpp"
#include "session/session_filters.hpp"
#include "support/column_labels.hpp"
#include "support/disabled_reason.hpp"
#include "support/menu_text.hpp"
#include "theme/theme_control.hpp"

#include <loglib/config/column.hpp>
#include <loglib/config/column_layout.hpp>
#include <loglib/core/log_value.hpp>
#include <loglib/table/log_table.hpp>

#include <QAction>
#include <QCollator>
#include <QDialog>
#include <QMenu>
#include <QStringList>
#include <QUuid>
#include <QWidget>

#include <algorithm>
#include <cstdint>
#include <tuple>
#include <utility>

FilterController::FilterController(QMenu *filtersMenu, QAction *clearAll, const ThemeControl &theme, QWidget *window)
    : QObject(window),
      mFiltersMenu(filtersMenu),
      mClearAll(clearAll),
      mAdvancedEntry(new QAction(tr("Advanced Condition\u2026"), this)),
      mTheme(&theme),
      mWindow(window)
{
    mAdvancedEntry->setObjectName(QStringLiteral("advancedConditionEntry"));
    mAdvancedEntry->setToolTip(tr("Show the conditions that only the advanced filter can express."));
    connect(mAdvancedEntry, &QAction::triggered, this, &FilterController::OpenAdvancedEditor);
    logapp::SetDisabledReason(clearAll, tr("There are no filters."));
    connect(clearAll, &QAction::triggered, this, [this] {
        if (!mSession.isNull())
        {
            mSession->Filters().Clear();
        }
    });
}

void FilterController::ListFiltersBefore(QAction *entry)
{
    mAfterFilters = entry;
}

void FilterController::Bind(LogSession *session)
{
    mConnections.Clear();
    mSession = session;
    if (session == nullptr)
    {
        return;
    }
    mConnections += connect(&session->Filters(), &SessionFilters::changed, this, &FilterController::ShowFilters);
    // The model keeps the marks by index.
    const LogModel *const model = session->Model();
    mConnections += connect(model, &QAbstractItemModel::columnsMoved, this, &FilterController::MarkFilteredColumns);
    mConnections += connect(model, &QAbstractItemModel::columnsInserted, this, &FilterController::MarkFilteredColumns);
    mConnections += connect(model, &QAbstractItemModel::modelReset, this, &FilterController::MarkFilteredColumns);
    ShowFilters();
}

void FilterController::AddFilter(std::optional<int> column)
{
    OpenEditor(QUuid::createUuid().toString(), nullptr, column, /*hidesMatches=*/false);
}

void FilterController::EditFilter(const QString &id)
{
    if (mSession.isNull())
    {
        return;
    }
    const auto &filters = mSession->Filters().ById();
    const auto found = filters.find(id.toStdString());
    if (found == filters.end())
    {
        return;
    }
    if (!HasRowsToFilter())
    {
        return;
    }
    const SessionFilter filter = found->second;
    const auto failure = ValidateFilterAgainstColumns(filter.condition, mSession->Model()->Table());
    if (!failure.has_value())
    {
        OpenEditor(id, &filter.condition, std::nullopt, filter.hidesMatches);
        return;
    }
    mSession->Filters().Remove(id.toStdString());
    OpenEditor(id, nullptr, failure->row >= 0 ? std::optional(failure->row) : std::nullopt, filter.hidesMatches);
    emit statusMessage(tr("The filter \"%1\" was removed: %2.")
                           .arg(
                               logapp::FilterTitle(filter, mSession->Model()->TimeZone()),
                               FilterValidationReasonString(failure->reason)
                           ));
}

bool FilterController::HasRowsToFilter()
{
    if (mSession->Model()->rowCount() > 0)
    {
        return true;
    }
    emit statusMessage(tr("Open a log file before adding or editing filters."));
    return false;
}

void FilterController::OpenEditor(
    const QString &id, const loglib::FilterCondition *condition, std::optional<int> column, bool hidesMatches
)
{
    if (mSession.isNull() || !HasRowsToFilter())
    {
        return;
    }
    auto *const editor = new FilterEditor(*mSession->Model(), id, *mTheme, mWindow);
    editor->setAttribute(Qt::WA_DeleteOnClose);
    connect(editor, &QDialog::finished, editor, &QObject::deleteLater);
    // The editor stays open when another tab is shown, so it keeps to this session and names its tab.
    LogSession *const session = mSession;
    connect(
        editor,
        &FilterEditor::submitted,
        session,
        [session](const QString &filterId, const loglib::FilterCondition &submitted, bool hides) {
            session->Filters().Set(filterId.toStdString(), {.condition = submitted, .hidesMatches = hides});
        }
    );
    if (const QString label = LabelsOf(*session).shortLabel; !label.isEmpty())
    {
        editor->setWindowTitle(tr("Filter Editor — %1").arg(label));
    }
    editor->SetHidesMatches(hidesMatches);
    if (condition != nullptr)
    {
        editor->Load(*condition);
    }
    else if (column.has_value())
    {
        editor->SetInitialColumn(*column);
    }
    editor->show();
}

void FilterController::OpenAdvancedEditor()
{
    if (mSession.isNull())
    {
        return;
    }
    AdvancedFilterEditor editor(mSession->Model()->TimeZone(), mWindow);
    // Nobody can change the font while this dialog blocks the program.
    editor.SetLogFont(mTheme->LogFont());
    // A stream can bring new columns while the dialog is open.
    const LogModel *const model = mSession->Model();
    const auto showColumns = [&editor, model] { editor.SetColumns(model->Layout()); };
    showColumns();
    connect(model, &QAbstractItemModel::columnsInserted, &editor, showColumns);
    connect(model, &QAbstractItemModel::modelReset, &editor, showColumns);
    editor.LoadFromExpression(mSession->View().expression);
    if (editor.exec() != QDialog::Accepted)
    {
        return;
    }
    if (auto expression = editor.Result(); expression.has_value() && !mSession.isNull())
    {
        mSession->Filters().SetExpression(std::move(*expression));
    }
}

void FilterController::ShowTimeRange(int column, qint64 fromMicros, qint64 toMicros)
{
    if (mSession.isNull())
    {
        return;
    }
    const std::vector<loglib::Column> &columns = mSession->Model()->Layout().Columns();
    if (column < 0 || std::cmp_greater_equal(column, columns.size()))
    {
        return;
    }
    const auto [begin, end] = std::minmax(fromMicros, toMicros);
    mSession->Filters().Set(
        "histogram-time-range",
        {
            .condition = {
                .columnKeys = columns[static_cast<std::size_t>(column)].keys,
                .test = loglib::TimeCondition{.begin = begin, .end = end},
            },
        }
    );
}

std::vector<FilterController::Entry> FilterController::SortedEntries() const
{
    const LogModel &model = *mSession->Model();
    std::vector<Entry> entries;
    entries.reserve(mSession->Filters().ById().size());
    for (const auto &[id, filter] : mSession->Filters().ById())
    {
        entries.push_back({
            .id = QString::fromStdString(id),
            .column = loglib::FindColumnByKeys(filter.condition.columnKeys, model.Layout().Columns()),
            .title = logapp::FilterTitle(filter, model.TimeZone()),
        });
    }
    // Compare numbers by value, so that 9 comes before 10.
    QCollator collator;
    collator.setCaseSensitivity(Qt::CaseInsensitive);
    collator.setNumericMode(true);
    std::ranges::sort(entries, [&collator](const Entry &a, const Entry &b) {
        const int titles = collator.compare(a.title, b.title);
        return std::tuple(a.column, titles, a.id) < std::tuple(b.column, 0, b.id);
    });
    return entries;
}

void FilterController::ShowFilters()
{
    RebuildFiltersMenu();
    const bool hasFilters =
        !loglib::AcceptsEverything(mSession->View().expression) || !mSession->Filters().Order().empty();
    logapp::SetDisabledReason(mClearAll, hasFilters ? QString() : tr("There are no filters."));
    MarkFilteredColumns();
}

void FilterController::RebuildFiltersMenu()
{
    for (QAction *action : mFiltersMenu->actions())
    {
        if (action->data().toString().isEmpty())
        {
            continue;
        }
        mFiltersMenu->removeAction(action);
        // This may run from an action of the submenu, so the submenu has to live until that action is done.
        action->menu()->deleteLater();
    }
    mFiltersMenu->removeAction(mAdvancedEntry);
    for (const std::string &key : mSession->Filters().Order())
    {
        const QString title = logapp::FilterTitle(mSession->Filters().ById().at(key), mSession->Model()->TimeZone());
        const QString id = QString::fromStdString(key);
        auto *const menu = new QMenu(logapp::LiteralMenuText(title), mFiltersMenu);
        mFiltersMenu->insertMenu(mAfterFilters, menu);
        menu->menuAction()->setData(id);
        AppendFilterEntries(menu, id);
    }
    if (mSession->Filters().HasAdvancedConditions())
    {
        mFiltersMenu->insertAction(mAfterFilters, mAdvancedEntry);
    }
}

void FilterController::MarkFilteredColumns()
{
    LogModel *const model = mSession->Model();
    std::vector<QStringList> titles(static_cast<std::size_t>(model->columnCount()));
    for (const Entry &entry : SortedEntries())
    {
        const bool enabled = mSession->Filters().IsEnabled(entry.id.toStdString());
        if (enabled && entry.column.has_value() && *entry.column < titles.size())
        {
            titles[*entry.column].append(entry.title);
        }
    }
    model->SetColumnFilterDetails(std::move(titles));
}

QString FilterController::ReasonWithoutRows() const
{
    return mSession->Model()->rowCount() > 0 ? QString() : tr("There are no rows yet.");
}

QAction *FilterController::AppendFilterEntries(QMenu *menu, const QString &id)
{
    menu->setObjectName(id);
    menu->setToolTipsVisible(true);
    QAction *const enabled = menu->addAction(tr("Enabled"));
    enabled->setCheckable(true);
    enabled->setChecked(mSession->Filters().IsEnabled(id.toStdString()));
    connect(enabled, &QAction::triggered, this, [this, id](bool checked) {
        mSession->Filters().SetEnabled(id.toStdString(), checked);
    });
    menu->addSeparator();
    QAction *const edit = menu->addAction(tr("Edit\u2026"));
    connect(edit, &QAction::triggered, this, [this, id] { EditFilter(id); });
    connect(menu->addAction(tr("Remove")), &QAction::triggered, this, [this, id] {
        mSession->Filters().Remove(id.toStdString());
    });
    return edit;
}

void FilterController::AppendAddEntry(QMenu *menu, const std::vector<std::string> &columnKeys, const QString &label)
{
    QAction *const add = menu->addAction(tr("Add Filter on \"%1\"\u2026").arg(logapp::LiteralMenuText(label)));
    logapp::SetDisabledReason(add, ReasonWithoutRows());
    menu->setToolTipsVisible(true);
    // NOLINTNEXTLINE(bugprone-exception-escape): copying the keys only throws when memory runs out
    connect(add, &QAction::triggered, this, [this, columnKeys] {
        if (const int column = FindColumnByKeys(*mSession->Model(), columnKeys); column >= 0)
        {
            AddFilter(column);
        }
    });
}

void FilterController::FillAddMenu(QMenu *menu)
{
    menu->clear();
    if (mSession.isNull())
    {
        return;
    }
    const std::vector<loglib::Column> &columns = mSession->Model()->Layout().Columns();
    const std::vector<QString> labels = logapp::ColumnLabels(columns);
    for (std::size_t i = 0; i < columns.size(); ++i)
    {
        if (columns[i].visible)
        {
            AppendAddEntry(menu, columns[i].keys, labels[i]);
        }
    }
    if (const QString note = logapp::NoVisibleColumnNote(columns); !note.isEmpty())
    {
        menu->addAction(note)->setEnabled(false);
    }
}

void FilterController::FillRemoveMenu(QMenu *menu)
{
    menu->clear();
    if (mSession.isNull())
    {
        return;
    }
    const std::vector<QString> labels = logapp::ColumnLabels(mSession->Model()->Layout().Columns());
    for (const Entry &entry : SortedEntries())
    {
        const QString column = entry.column.has_value() ? labels[*entry.column] : tr("(unknown column)");
        QAction *const remove = menu->addAction(
            tr("Remove \"%1\": %2").arg(logapp::LiteralMenuText(column), logapp::LiteralMenuText(entry.title))
        );
        remove->setObjectName(entry.id);
        connect(remove, &QAction::triggered, this, [this, id = entry.id] {
            mSession->Filters().Remove(id.toStdString());
        });
    }
    if (mSession->Filters().HasAdvancedConditions())
    {
        QAction *const remove = menu->addAction(tr("Remove Advanced Conditions"));
        remove->setObjectName(QStringLiteral("removeAdvancedConditions"));
        connect(remove, &QAction::triggered, this, [this] { mSession->Filters().RemoveAdvancedConditions(); });
    }
    if (menu->isEmpty())
    {
        menu->addAction(tr("(no filters)"))->setEnabled(false);
    }
}

void FilterController::AppendColumnEntries(QMenu *menu, int column)
{
    const std::vector<loglib::Column> &columns = mSession->Model()->Layout().Columns();
    const auto index = static_cast<std::size_t>(column);
    if (columns[index].visible)
    {
        menu->addSeparator();
        AppendAddEntry(menu, columns[index].keys, logapp::ColumnLabel(columns, index));
    }
    for (const Entry &entry : SortedEntries())
    {
        if (entry.column == index)
        {
            QAction *const edit = AppendFilterEntries(menu->addMenu(logapp::LiteralMenuText(entry.title)), entry.id);
            logapp::SetDisabledReason(edit, ReasonWithoutRows());
        }
    }
}

void FilterController::AppendValueEntries(QMenu *menu, int sourceRow, int column)
{
    const loglib::LogTable &table = mSession->Model()->Table();
    const auto row = static_cast<std::size_t>(sourceRow);
    const auto index = static_cast<std::size_t>(column);
    if (sourceRow < 0 || column < 0 || row >= table.RowCount() || index >= table.Layout().Columns().size())
    {
        return;
    }
    const std::optional<loglib::FilterCondition> condition = ConditionForCell(table, row, index);
    if (!condition.has_value())
    {
        return;
    }
    constexpr int LONGEST_VALUE = 40;
    QString value = QString::fromStdString(table.FormattedValueAt(row, index)).simplified();
    if (value.size() > LONGEST_VALUE)
    {
        value = value.left(LONGEST_VALUE - 1) + QChar(u'\u2026');
    }
    value = logapp::LiteralMenuText(value);
    const QString label = logapp::ColumnLabel(table.Layout().Columns(), index);

    menu->addSeparator();
    menu->setToolTipsVisible(true);
    // NOLINTBEGIN(bugprone-exception-escape): copying the filter only throws when memory runs out
    QAction *const show = menu->addAction(tr("Show Only \"%1\"").arg(value), this, [this, condition = *condition] {
        mSession->Filters().Set(QUuid::createUuid().toString().toStdString(), {.condition = condition});
    });
    show->setToolTip(tr("Hide the rows with another value in \"%1\".").arg(label));
    QAction *const hide = menu->addAction(tr("Hide \"%1\"").arg(value), this, [this, condition = *condition] {
        mSession->Filters().Set(
            QUuid::createUuid().toString().toStdString(), {.condition = condition, .hidesMatches = true}
        );
    });
    hide->setToolTip(tr("Hide the rows with this value in \"%1\".").arg(label));
    // NOLINTEND(bugprone-exception-escape)
}

void FilterController::AppendTimeEntries(QMenu *menu, int sourceRow)
{
    const LogModel &model = *mSession->Model();
    const std::optional<std::size_t> column = loglib::FirstTimeColumnIndex(model.Layout());
    const std::optional<int64_t> micros =
        column.has_value()
            ? loglib::AsEpochMicroseconds(model.Table().ValueAt(static_cast<std::size_t>(sourceRow), *column))
            : std::nullopt;
    if (!micros.has_value())
    {
        return;
    }
    menu->addSeparator();
    const auto append = [&](const QString &text, const QString &tooltip, const loglib::TimeCondition &times) {
        const loglib::FilterCondition condition{.columnKeys = model.Layout().Columns()[*column].keys, .test = times};
        QAction *const entry = menu->addAction(text);
        entry->setToolTip(tooltip);
        // NOLINTNEXTLINE(bugprone-exception-escape): copying the filter only throws when memory runs out
        connect(entry, &QAction::triggered, this, [this, condition] {
            mSession->Filters().Set(QUuid::createUuid().toString().toStdString(), {.condition = condition});
        });
    };
    const QString label = logapp::ColumnLabel(model.Layout().Columns(), *column);
    append(tr("Show Only Newer"), tr("Hide the rows with an earlier time in \"%1\".").arg(label), {.begin = micros});
    append(tr("Show Only Older"), tr("Hide the rows with a later time in \"%1\".").arg(label), {.end = micros});
    menu->setToolTipsVisible(true);
}
