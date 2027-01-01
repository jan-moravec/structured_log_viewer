#include "dialogs/value_list_fields.hpp"

#include "models/log_model.hpp"

#include <loglib/config/column.hpp>
#include <loglib/core/enum_dictionary.hpp>
#include <loglib/core/log_level.hpp>

#include <QApplication>
#include <QFont>
#include <QHBoxLayout>
#include <QHash>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QPalette>
#include <QPushButton>
#include <QScopeGuard>
#include <QScrollBar>
#include <QSortFilterProxyModel>
#include <QStandardItem>
#include <QStandardItemModel>
#include <QVBoxLayout>

#include <algorithm>
#include <array>
#include <string_view>
#include <unordered_set>

namespace logapp
{

using namespace loglib;

namespace
{

/** Holds the text of the value of an entry, which can differ from the text that the entry shows. */
constexpr int VALUE_ROLE = Qt::UserRole + 1;

/** What the list shows for a value. An entry without a text would look like a mistake. */
QString TextFor(const QString &value)
{
    return value.isEmpty() ? ValueListFields::tr("(empty)") : value;
}

} // namespace

ValueListFields::ValueListFields(const LogModel &model, QWidget *parent)
    : QWidget(parent),
      mModel(model),
      mSearch(new QLineEdit(this)),
      mSelectAll(new QPushButton(tr("Selec&t All"), this)),
      mClearAll(new QPushButton(tr("Clea&r All"), this)), // codespell:ignore clea
      mCount(new QLabel(this)),
      mView(new QListView(this)),
      mEmpty(new QLabel(tr("No values observed for this column yet."), this)),
      mValues(new QStandardItemModel(this)),
      mShown(new QSortFilterProxyModel(this))
{
    // The proxy only searches. The values are added in the order that the list shows.
    mShown->setSourceModel(mValues);
    mShown->setFilterCaseSensitivity(Qt::CaseInsensitive);

    mSearch->setObjectName(QStringLiteral("enumSearchEdit"));
    mSearch->setPlaceholderText(tr("Filter values\u2026"));
    mSearch->setClearButtonEnabled(true);
    mView->setObjectName(QStringLiteral("enumValues"));
    mView->setAccessibleName(tr("Values"));
    mView->setModel(mShown);
    mView->setSelectionMode(QAbstractItemView::NoSelection);
    // Keeps the layout fast for the many values that an enumeration can have.
    mView->setUniformItemSizes(true);
    mView->setEditTriggers(QAbstractItemView::NoEditTriggers);
    mEmpty->setObjectName(QStringLiteral("enumEmptyPlaceholder"));
    mEmpty->setAlignment(Qt::AlignCenter);
    mEmpty->setWordWrap(true);

    auto *const layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    auto *const label = new QLabel(tr("&Values to match:"), this);
    label->setBuddy(mSearch);
    layout->addWidget(label);
    layout->addWidget(mSearch);
    auto *const buttons = new QHBoxLayout();
    buttons->addWidget(mSelectAll);
    buttons->addWidget(mClearAll);
    buttons->addStretch(1);
    buttons->addWidget(mCount);
    layout->addLayout(buttons);
    layout->addWidget(mView);
    layout->addWidget(mEmpty);

    connect(mSearch, &QLineEdit::textChanged, mShown, &QSortFilterProxyModel::setFilterFixedString);
    connect(mSelectAll, &QPushButton::clicked, this, [this] { CheckShown(true); });
    connect(mClearAll, &QPushButton::clicked, this, [this] { CheckShown(false); });
    connect(mValues, &QStandardItemModel::itemChanged, this, [this] {
        if (!mLoading)
        {
            UpdateCount();
            emit edited();
        }
    });
    UpdateCount();
}

void ValueListFields::SetValues(std::optional<std::size_t> column, const EnumerationCondition &condition)
{
    mSearch->clear();
    Fill(column, condition, {});
}

void ValueListFields::UpdateValues(std::optional<std::size_t> column, const EnumerationCondition &condition)
{
    QStringList listed;
    for (int row = 0; row < mValues->rowCount(); ++row)
    {
        listed.append(mValues->item(row)->data(VALUE_ROLE).toString());
    }
    const int scrolled = mView->verticalScrollBar()->value();
    const int current = mView->currentIndex().row();
    Fill(column, condition, listed);
    mView->setCurrentIndex(mShown->index(current, 0));
    mView->doItemsLayout();
    mView->verticalScrollBar()->setValue(scrolled);
}

void ValueListFields::Fill(
    std::optional<std::size_t> column, const EnumerationCondition &condition, const QStringList &first
)
{
    mLoading = true;
    const auto guard = qScopeGuard([this] { mLoading = false; });
    mValues->clear();

    const Column *const target = column.has_value() ? &mModel.Layout().Columns()[*column] : nullptr;
    const bool isLevel = target != nullptr && target->type == ColumnType::Level;
    if (column.has_value())
    {
        if (isLevel)
        {
            AddLevels(*column);
        }
        else if (target->type == ColumnType::Enumeration)
        {
            AddDictionary(*column, first);
        }
    }

    // Level names and raw values of a level, such as Info, INFO and the aliases of the column, stand for the same
    // level.
    const bool namesLevels = isLevel || (target != nullptr && !condition.exactValues && MayHoldLevels(*target));
    const auto levelOf = [&](std::string_view value) {
        return namesLevels ? ResolveLevel(value, target->levelMapping) : std::nullopt;
    };
    std::unordered_set<LogLevel> wantedLevels;
    for (const std::string &value : condition.values)
    {
        if (const auto level = levelOf(value); level.has_value())
        {
            wantedLevels.insert(*level);
        }
    }
    const std::unordered_set<std::string_view> wantedValues(condition.values.begin(), condition.values.end());

    std::unordered_set<std::string> offered;
    std::unordered_set<LogLevel> offeredLevels;
    for (int row = 0; row < mValues->rowCount(); ++row)
    {
        QStandardItem *const item = mValues->item(row);
        const std::string value = item->data(VALUE_ROLE).toString().toStdString();
        const auto level = isLevel ? ParseLevelName(value) : levelOf(value);
        const bool checked =
            (!isLevel && wantedValues.contains(value)) || (level.has_value() && wantedLevels.contains(*level));
        item->setCheckState(checked ? Qt::Checked : Qt::Unchecked);
        offered.insert(value);
        if (level.has_value())
        {
            offeredLevels.insert(*level);
        }
    }

    // What no entry stands for stays ticked, so that editing the condition does not drop it. A column of another type
    // has no list of values at all, so there the note would not say why.
    const bool hasList =
        target == nullptr || target->type == ColumnType::Level || target->type == ColumnType::Enumeration;
    for (const std::string &value : condition.values)
    {
        const auto level = levelOf(value);
        const bool isOffered = level.has_value() ? offeredLevels.contains(*level) : offered.contains(value);
        if (!isOffered)
        {
            const QString text = TextFor(QString::fromStdString(value));
            AddValue(hasList ? tr("%1 (not in this log)").arg(text) : text, value, true);
            offered.insert(value);
        }
    }
    UpdateCount();
}

std::vector<std::string> ValueListFields::Checked() const
{
    std::vector<std::string> values;
    for (int row = 0; row < mValues->rowCount(); ++row)
    {
        const QStandardItem *const item = mValues->item(row);
        if (item->checkState() == Qt::Checked)
        {
            values.push_back(item->data(VALUE_ROLE).toString().toStdString());
        }
    }
    return values;
}

void ValueListFields::AddValue(const QString &text, const std::string &value, bool checked)
{
    auto *const item = new QStandardItem(text);
    item->setData(QString::fromStdString(value), VALUE_ROLE);
    item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsUserCheckable);
    item->setCheckState(checked ? Qt::Checked : Qt::Unchecked);
    mValues->appendRow(item);
}

void ValueListFields::AddLevels(std::size_t column)
{
    // Without ranks no row has been looked at yet, so every level counts as seen.
    const std::vector<LogLevel> *const ranks = mModel.Table().LevelRankCache(column);
    constexpr std::array<LogLevel, CANONICAL_LEVEL_COUNT> LEVELS = {
        LogLevel::Trace,
        LogLevel::Debug,
        LogLevel::Info,
        LogLevel::Warn,
        LogLevel::Error,
        LogLevel::Fatal,
    };
    for (const LogLevel level : LEVELS)
    {
        const std::string_view name = CanonicalLevelName(level);
        const QString text = QString::fromUtf8(name.data(), static_cast<int>(name.size()));
        AddValue(text, std::string(name), false);
        if (ranks != nullptr && std::ranges::find(*ranks, level) == ranks->end())
        {
            // It can still be ticked, for rows that come later.
            QStandardItem *const item = mValues->item(mValues->rowCount() - 1);
            item->setToolTip(tr("No %1 entries observed in this column yet.").arg(text));
            QFont font = item->font();
            font.setItalic(true);
            item->setFont(font);
            item->setForeground(QApplication::palette().color(QPalette::Disabled, QPalette::Text));
        }
    }
}

void ValueListFields::AddDictionary(std::size_t column, const QStringList &first)
{
    // The keys of a column share one dictionary.
    const auto &keys = mModel.Table().Keys();
    const EnumDictionary *dictionary = nullptr;
    for (const std::string &key : mModel.Layout().Columns()[column].keys)
    {
        const KeyId id = keys.Find(key);
        dictionary = id == INVALID_KEY_ID ? nullptr : mModel.Table().EnumDictionaries().Find(id);
        if (dictionary != nullptr)
        {
            break;
        }
    }
    if (dictionary == nullptr)
    {
        return;
    }
    QStringList values;
    values.reserve(static_cast<qsizetype>(dictionary->Values().size()));
    for (const std::string &value : dictionary->Values())
    {
        values.append(QString::fromStdString(value));
    }
    QHash<QString, qsizetype> places;
    for (const QString &value : first)
    {
        places.insert(value, places.size());
    }
    std::ranges::sort(values, [&places](const QString &a, const QString &b) {
        const qsizetype placeOfA = places.value(a, places.size());
        const qsizetype placeOfB = places.value(b, places.size());
        return placeOfA != placeOfB ? placeOfA < placeOfB : a.localeAwareCompare(b) < 0;
    });
    for (const QString &value : std::as_const(values))
    {
        AddValue(TextFor(value), value.toStdString(), false);
    }
}

void ValueListFields::CheckShown(bool checked)
{
    {
        mLoading = true;
        const auto guard = qScopeGuard([this] { mLoading = false; });
        for (int row = 0; row < mShown->rowCount(); ++row)
        {
            mValues->itemFromIndex(mShown->mapToSource(mShown->index(row, 0)))
                ->setCheckState(checked ? Qt::Checked : Qt::Unchecked);
        }
    }
    UpdateCount();
    emit edited();
}

void ValueListFields::UpdateCount()
{
    const int total = mValues->rowCount();
    mCount->setText(tr("%1 of %2 selected").arg(Checked().size()).arg(total));
    const bool empty = total == 0;
    mEmpty->setVisible(empty);
    mView->setVisible(!empty);
    mSearch->setEnabled(!empty);
    mSelectAll->setEnabled(!empty);
    mClearAll->setEnabled(!empty);
}

} // namespace logapp
