#include "dialogs/condition_form.hpp"

#include "dialogs/time_range_fields.hpp"
#include "dialogs/value_list_fields.hpp"
#include "models/log_model.hpp"

#include <loglib/query/filter_compile.hpp>
#include <loglib/query/query_format.hpp>
#include <loglib/table/log_table.hpp>

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleValidator>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QScopeGuard>
#include <QSignalBlocker>
#include <QSizePolicy>
#include <QStackedWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace logapp
{

using namespace loglib;

namespace
{

using Test = decltype(FilterCondition::test);

// The kinds of test are the alternatives of the variant, and the pages of the stack are in the same order.
constexpr std::size_t KIND_TEXT = 0;
constexpr std::size_t KIND_TIME = 1;
constexpr std::size_t KIND_NUMBER = 2;
constexpr std::size_t KIND_VALUES = 3;
constexpr std::size_t KIND_BOOLEAN = 4;
static_assert(std::is_same_v<std::variant_alternative_t<KIND_TEXT, Test>, TextCondition>);
static_assert(std::is_same_v<std::variant_alternative_t<KIND_TIME, Test>, TimeCondition>);
static_assert(std::is_same_v<std::variant_alternative_t<KIND_NUMBER, Test>, NumberCondition>);
static_assert(std::is_same_v<std::variant_alternative_t<KIND_VALUES, Test>, EnumerationCondition>);
static_assert(std::is_same_v<std::variant_alternative_t<KIND_BOOLEAN, Test>, BooleanCondition>);

/** The kind of test that the type of a column is made for. */
std::size_t KindOf(ColumnType type)
{
    switch (type)
    {
    case ColumnType::Time:
        return KIND_TIME;
    case ColumnType::Enumeration:
    case ColumnType::Level:
        return KIND_VALUES;
    case ColumnType::Integer:
    case ColumnType::Floating:
    case ColumnType::Number:
        return KIND_NUMBER;
    case ColumnType::Boolean:
        return KIND_BOOLEAN;
    case ColumnType::Any:
    case ColumnType::String:
        break;
    }
    return KIND_TEXT;
}

/** A finite number of a field, or nothing if the field is empty or holds none. */
std::optional<double> ParsedNumber(const QLineEdit &field)
{
    bool ok = false;
    const double value = QLocale::c().toDouble(field.text(), &ok);
    return ok && std::isfinite(value) ? std::optional(value) : std::nullopt;
}

} // namespace

ConditionForm::ConditionForm(const LogModel &model, Use use, QWidget *parent)
    : QWidget(parent), mModel(model), mUse(use)
{
    mColumns = new QComboBox(this);
    mColumns->setObjectName(QStringLiteral("conditionColumn"));
    mKinds = new QComboBox(this);
    mKinds->setObjectName(QStringLiteral("conditionKind"));
    CreatePages();
    setFocusProxy(mColumns);

    auto *const top = new QFormLayout();
    const auto addField = [this, top](const QString &text, QWidget *field) {
        auto *const label = new QLabel(text, this);
        label->setBuddy(field);
        mLabels.append(label);
        top->addRow(label, field);
        return label;
    };
    addField(tr("Co&lumn:"), mColumns);
    mKindLabel = addField(tr("Matc&h as:"), mKinds); // codespell:ignore

    auto *const layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addLayout(top);
    layout->addWidget(mPages, 1);

    connect(mColumns, &QComboBox::currentIndexChanged, this, &ConditionForm::OnColumnPicked);
    connect(mKinds, &QComboBox::currentIndexChanged, this, &ConditionForm::OnKindPicked);
    // The list follows the columns of the log. The condition stays, and so do the fields unless the type of its column
    // changed, so that nothing moves under the hands of the user while a live log adds columns.
    const auto follow = [this] {
        ShowColumns();
        if (ColumnTypeOf(Column()) != mShownType)
        {
            ShowFields();
        }
    };
    connect(&mModel, &LogModel::columnsInserted, this, follow);
    connect(&mModel, &LogModel::columnsMoved, this, follow);
    connect(&mModel, &LogModel::columnsRemoved, this, follow);
    connect(&mModel, &LogModel::columnEdited, this, follow);
    connect(&mModel, &LogModel::headerDataChanged, this, follow);
    connect(&mModel, &LogModel::modelReset, this, follow);
    connect(&mModel, &LogModel::enumColumnsChanged, this, [this](EnumColumnsChangeReason reason, int column) {
        if (Column() != static_cast<std::size_t>(column))
        {
            return;
        }
        if (reason != EnumColumnsChangeReason::Grew)
        {
            // The list of a column that turned into another type offers other names for the same values.
            ShowFields();
        }
        else if (const auto *const values = std::get_if<EnumerationCondition>(&mCondition.test))
        {
            mValues->UpdateValues(Column(), *values);
        }
    });

    const std::vector<loglib::Column> &columns = mModel.Layout().Columns();
    ShowColumns();
    if (columns.empty())
    {
        ShowFields();
    }
    else
    {
        PickColumn(0);
    }
}

void ConditionForm::CreatePages()
{
    mPages = new QStackedWidget(this);
    mPages->insertWidget(static_cast<int>(KIND_TEXT), CreateTextPage());
    mTimes = new TimeRangeFields(mModel, this);
    mPages->insertWidget(static_cast<int>(KIND_TIME), mTimes);
    mPages->insertWidget(static_cast<int>(KIND_NUMBER), CreateNumberPage());
    mValues = new ValueListFields(mModel, this);
    mPages->insertWidget(static_cast<int>(KIND_VALUES), mValues);
    mPages->insertWidget(static_cast<int>(KIND_BOOLEAN), CreateBooleanPage());
    mLabels.append(mTimes->Labels());

    connect(mTimes, &TimeRangeFields::edited, this, [this] {
        Edit<TimeCondition>([this](TimeCondition &times) { times = mTimes->Range(); });
    });
    connect(mValues, &ValueListFields::edited, this, [this] {
        Edit<EnumerationCondition>([this](EnumerationCondition &values) {
            values.values = mValues->Checked();
            // A level column offers the names of the levels, and each stands for every spelling. An enumeration offers
            // each spelling on its own, so a spelling that is ticked there must not stand for the level.
            if (const std::optional<std::size_t> column = Column(); column.has_value())
            {
                const loglib::Column &target = mModel.Layout().Columns()[*column];
                values.exactValues = target.type == ColumnType::Enumeration && MayHoldLevels(target);
            }
        });
    });
}

QWidget *ConditionForm::CreateTextPage()
{
    auto *const page = new QWidget(this);
    auto *const form = new QFormLayout(page);
    form->setContentsMargins(0, 0, 0, 0);
    mTextMatch = new QComboBox(page);
    mTextMatch->setObjectName(QStringLiteral("textMatch"));
    // The first one is the default. It fits a log message best.
    mTextMatch->addItem(tr("Contains"), static_cast<int>(TextMatch::Contains));
    mTextMatch->addItem(tr("Exactly"), static_cast<int>(TextMatch::Exactly));
    mTextMatch->addItem(tr("Wildcards"), static_cast<int>(TextMatch::Wildcard));
    mTextMatch->addItem(tr("Regular Expression"), static_cast<int>(TextMatch::RegularExpression));
    mText = new QLineEdit(page);
    mText->setObjectName(QStringLiteral("filterText"));
    mNote = new QLabel(page);
    mNote->setObjectName(QStringLiteral("conditionNote"));
    mNote->setVisible(false);

    for (const auto &[text, field] : {
             std::pair(tr("&Match:"), static_cast<QWidget *>(mTextMatch)),
             std::pair(tr("Te&xt:"), static_cast<QWidget *>(mText)), // codespell:ignore
         })
    {
        auto *const label = new QLabel(text, page);
        label->setBuddy(field);
        mLabels.append(label);
        form->addRow(label, field);
    }
    form->addRow(QString(), mNote);

    connect(mTextMatch, &QComboBox::currentIndexChanged, this, [this] {
        Edit<TextCondition>([this](TextCondition &text) {
            text.match = static_cast<TextMatch>(mTextMatch->currentData().toInt());
        });
    });
    connect(mText, &QLineEdit::textChanged, this, [this](const QString &pattern) {
        Edit<TextCondition>([&pattern](TextCondition &text) { text.pattern = pattern.toStdString(); });
    });
    return page;
}

QWidget *ConditionForm::CreateNumberPage()
{
    auto *const page = new QWidget(this);
    auto *const form = new QFormLayout(page);
    form->setContentsMargins(0, 0, 0, 0);

    // The C locale keeps the point as the decimal separator on every computer.
    auto *const validator = new QDoubleValidator(page);
    QLocale locale = QLocale::c();
    locale.setNumberOptions(QLocale::RejectGroupSeparator);
    validator->setLocale(locale);
    validator->setNotation(QDoubleValidator::ScientificNotation);

    const auto addLimit = [this, page, form, validator](
                              const QString &text, const QString &name, std::optional<double> NumberCondition::*limit
                          ) {
        auto *const field = new QLineEdit(page);
        field->setObjectName(name);
        field->setPlaceholderText(tr("No limit"));
        field->setValidator(validator);
        auto *const label = new QLabel(text, page);
        label->setBuddy(field);
        mLabels.append(label);
        form->addRow(label, field);
        connect(field, &QLineEdit::textChanged, this, [this, field, limit] {
            Edit<NumberCondition>([field, limit](NumberCondition &numbers) { numbers.*limit = ParsedNumber(*field); });
        });
        return field;
    };
    mMin = addLimit(tr("A&t least:"), QStringLiteral("numberMin"), &NumberCondition::min);
    mMax = addLimit(tr("At &most:"), QStringLiteral("numberMax"), &NumberCondition::max);
    return page;
}

QWidget *ConditionForm::CreateBooleanPage()
{
    auto *const page = new QWidget(this);
    auto *const layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    mQuestion = new QLabel(page);
    mQuestion->setObjectName(QStringLiteral("booleanQuestion"));
    mQuestion->setTextFormat(Qt::PlainText);
    layout->addWidget(mQuestion);

    const auto addBox = [this, page, layout](const QString &text, const QString &name, bool BooleanCondition::*side) {
        auto *const box = new QCheckBox(text, page);
        box->setObjectName(name);
        layout->addWidget(box);
        connect(box, &QCheckBox::toggled, this, [this, side](bool on) {
            Edit<BooleanCondition>([side, on](BooleanCondition &boolean) { boolean.*side = on; });
        });
        return box;
    };
    mTrue = addBox(tr("t&rue"), QStringLiteral("includeTrueCheckBox"), &BooleanCondition::includeTrue);
    mFalse = addBox(tr("&false"), QStringLiteral("includeFalseCheckBox"), &BooleanCondition::includeFalse);
    layout->addStretch(1);
    return page;
}

void ConditionForm::SetCondition(const FilterCondition &condition)
{
    mCondition = condition;
    // Only a damaged configuration has such a limit. No field can show it, so it is no limit.
    if (auto *const numbers = std::get_if<NumberCondition>(&mCondition.test))
    {
        for (std::optional<double> *const limit : {&numbers->min, &numbers->max})
        {
            if (limit->has_value() && !std::isfinite(**limit))
            {
                limit->reset();
            }
        }
    }
    ShowColumns();
    ShowFields();
}

std::optional<std::size_t> ConditionForm::Column() const
{
    if (mCondition.columnKeys.empty())
    {
        return std::nullopt;
    }
    return FindColumnByKeys(mCondition.columnKeys, mModel.Layout().Columns());
}

void ConditionForm::ShowColumns()
{
    const QSignalBlocker blocker(mColumns);
    mColumns->clear();
    for (const loglib::Column &column : mModel.Layout().Columns())
    {
        mColumns->addItem(QString::fromStdString(column.header));
    }
    if (const std::optional<std::size_t> column = Column(); column.has_value())
    {
        mColumns->setCurrentIndex(static_cast<int>(*column));
    }
    else
    {
        // A condition without a column, or with one that this log does not have, gets an entry of its own.
        QStringList keys;
        for (const std::string &key : mCondition.columnKeys)
        {
            keys.append(QString::fromStdString(key));
        }
        mColumns->addItem(
            keys.isEmpty() ? tr("(none)") : tr("%1 (not in this log)").arg(keys.join(QStringLiteral(", ")))
        );
        mColumns->setCurrentIndex(mColumns->count() - 1);
    }
    mQuestion->setText(tr("Match rows where %1 is").arg(mColumns->currentText()));
}

std::optional<ColumnType> ConditionForm::ColumnTypeOf(std::optional<std::size_t> column) const
{
    return column.has_value() ? std::optional(mModel.Layout().Columns()[*column].type) : std::nullopt;
}

decltype(FilterCondition::test) ConditionForm::NewTest(std::size_t kind) const
{
    switch (kind)
    {
    case KIND_TIME:
    {
        // A filter starts with all of the log. A rule that did so would color every row at once.
        TimeCondition times;
        if (const std::optional<std::size_t> column = Column(); mUse == Use::Filter && column.has_value())
        {
            if (const auto range = mModel.GetMinMaxValues<qint64>(static_cast<int>(*column)); range.has_value())
            {
                times = {.begin = range->first, .end = range->second};
            }
        }
        return times;
    }
    case KIND_NUMBER:
        return NumberCondition{};
    case KIND_VALUES:
        return EnumerationCondition{};
    case KIND_BOOLEAN:
        return BooleanCondition{.includeTrue = false, .includeFalse = false};
    default:
        return TextCondition{};
    }
}

void ConditionForm::PickColumn(int column)
{
    const std::vector<loglib::Column> &columns = mModel.Layout().Columns();
    if (column < 0 || std::cmp_greater_equal(column, columns.size()))
    {
        return;
    }
    const loglib::Column &picked = columns[static_cast<std::size_t>(column)];
    mCondition.columnKeys = picked.keys;
    // A text, a number or a choice of true and false fits another column of the same kind. Times and values belong to
    // one column.
    const std::size_t kind = KindOf(picked.type);
    if (mCondition.test.index() != kind || kind == KIND_TIME || kind == KIND_VALUES)
    {
        mCondition.test = NewTest(kind);
    }
    ShowColumns();
    ShowFields();
}

void ConditionForm::OnColumnPicked(int column)
{
    // The entry for a column that is not in the log picks nothing.
    if (std::cmp_less(column, mModel.Layout().Columns().size()))
    {
        PickColumn(column);
        emit changed();
    }
}

void ConditionForm::ShowKinds()
{
    const std::optional<std::size_t> column = Column();
    const std::size_t kind = mCondition.test.index();
    const std::size_t own = column.has_value() ? KindOf(mModel.Layout().Columns()[*column].type) : kind;
    const bool offered = mUse == Use::HighlightRule && (own != KIND_TEXT || kind != own);

    const QSignalBlocker blocker(mKinds);
    mKinds->clear();
    mKindLabel->setVisible(offered);
    mKinds->setVisible(offered);
    if (!offered)
    {
        return;
    }
    const auto add = [this](std::size_t entry) {
        const std::array<QString, std::variant_size_v<Test>> names = {
            tr("Text"),
            tr("Time"),
            tr("Number"),
            tr("Values"),
            tr("True or False"),
        };
        if (mKinds->findData(static_cast<int>(entry)) < 0)
        {
            mKinds->addItem(names[entry], static_cast<int>(entry));
        }
    };
    add(own);
    add(KIND_TEXT);
    // A test that does not fit the column stays as it is until the user picks another one.
    add(kind);
    mKinds->setCurrentIndex(mKinds->findData(static_cast<int>(kind)));
}

void ConditionForm::OnKindPicked(int index)
{
    if (index < 0)
    {
        return;
    }
    mCondition.test = NewTest(static_cast<std::size_t>(mKinds->itemData(index).toInt()));
    ShowFields();
    emit changed();
}

void ConditionForm::ShowFields()
{
    mLoading = true;
    const auto guard = qScopeGuard([this] { mLoading = false; });

    const std::optional<std::size_t> column = Column();
    mShownType = ColumnTypeOf(column);
    if (const auto *const text = std::get_if<TextCondition>(&mCondition.test))
    {
        mTextMatch->setCurrentIndex(mTextMatch->findData(static_cast<int>(text->match)));
        // Setting a text moves the cursor to its end, so leave a text that is already right.
        if (const QString pattern = QString::fromStdString(text->pattern); mText->text() != pattern)
        {
            mText->setText(pattern);
        }
    }
    else if (const auto *const times = std::get_if<TimeCondition>(&mCondition.test))
    {
        mTimes->SetRange(
            *times, column.has_value() ? mModel.GetMinMaxValues<qint64>(static_cast<int>(*column)) : std::nullopt
        );
    }
    else if (const auto *const numbers = std::get_if<NumberCondition>(&mCondition.test))
    {
        const auto show = [](QLineEdit *field, std::optional<double> limit) {
            field->setText(limit.has_value() ? QString::fromStdString(FormatNumber(*limit)) : QString());
        };
        show(mMin, numbers->min);
        show(mMax, numbers->max);
    }
    else if (const auto *const values = std::get_if<EnumerationCondition>(&mCondition.test))
    {
        mValues->SetValues(column, *values);
    }
    else if (const auto *const boolean = std::get_if<BooleanCondition>(&mCondition.test))
    {
        mTrue->setChecked(boolean->includeTrue);
        mFalse->setChecked(boolean->includeFalse);
    }
    UpdateNote();
    ShowKinds();
    ShowPage();
}

void ConditionForm::ShowPage()
{
    mPages->setCurrentIndex(static_cast<int>(mCondition.test.index()));
    // The stack asks for the size of its largest page, unless the others say that they need nothing.
    for (int index = 0; index < mPages->count(); ++index)
    {
        const bool isShown = index == mPages->currentIndex();
        const QSizePolicy::Policy policy = isShown ? QSizePolicy::Preferred : QSizePolicy::Ignored;
        mPages->widget(index)->setSizePolicy(policy, policy);
    }
    // The page has to know its new size before the layouts around it ask for that.
    mPages->currentWidget()->layout()->activate();
    mPages->updateGeometry();
    emit fieldsShown();
}

template <typename Kind, typename Change> void ConditionForm::Edit(Change change)
{
    auto *const test = std::get_if<Kind>(&mCondition.test);
    if (mLoading || test == nullptr)
    {
        return;
    }
    change(*test);
    UpdateNote();
    emit changed();
}

void ConditionForm::UpdateNote()
{
    const auto *const text = std::get_if<TextCondition>(&mCondition.test);
    const bool findsEmpty = text != nullptr && text->match == TextMatch::Exactly && text->pattern.empty();
    const bool wasShown = !mNote->text().isEmpty();
    mNote->setText(findsEmpty ? tr("Matches empty cells.") : QString());
    mNote->setVisible(findsEmpty);
    if (wasShown != findsEmpty)
    {
        mPages->currentWidget()->layout()->activate();
        emit fieldsShown();
    }
}

QString ConditionForm::Problem() const
{
    // What is typed but is no number is not in the condition.
    if (std::holds_alternative<NumberCondition>(mCondition.test))
    {
        for (const QLineEdit *const field : {mMin, mMax})
        {
            if (!field->text().isEmpty() && !ParsedNumber(*field).has_value())
            {
                return tr("\"%1\" is not a number.").arg(field->text());
            }
        }
    }
    return ProblemOf(mCondition, mModel.Table(), mUse);
}

QString ConditionForm::ProblemOf(const FilterCondition &condition, const LogTable &table, Use use)
{
    if (condition.columnKeys.empty())
    {
        return tr("Pick a column to match against.");
    }
    const std::vector<loglib::Column> &columns = table.Layout().Columns();
    const std::optional<std::size_t> column = FindColumnByKeys(condition.columnKeys, columns);
    if (!column.has_value())
    {
        return tr("The column \"%1\" is not in this log.").arg(QString::fromStdString(condition.columnKeys.front()));
    }

    // A column that still waits for its type can get any type but that of a time.
    const std::size_t kind = condition.test.index();
    const ColumnType type = columns[*column].type;
    const bool fits = kind == KindOf(type) || (kind != KIND_TIME && table.IsAwaitingDetection(*column));
    // A rule can also test the text of any column. A list of values is compared with the text of a text column, and a
    // column with values of several kinds can have some for every test.
    const bool fitsRule = use == Use::HighlightRule && (kind == KIND_TEXT || type == ColumnType::Any ||
                                                        (kind == KIND_VALUES && type == ColumnType::String));
    if (!fits && !fitsRule)
    {
        return tr("This test does not fit the column \"%1\".").arg(QString::fromStdString(columns[*column].header));
    }

    if (const auto *const text = std::get_if<TextCondition>(&condition.test))
    {
        // An exact match with no text finds the empty cells.
        if (text->pattern.empty() && text->match != TextMatch::Exactly)
        {
            return tr("Enter the text to find.");
        }
        const std::vector<std::string> problems = FindFilterPatternProblems(MakeLeaf(condition));
        if (problems.empty())
        {
            return {};
        }
        const QString problem = QString::fromStdString(problems.front());
        return text->match == TextMatch::RegularExpression ? tr("Invalid regular expression: %1").arg(problem)
                                                           : problem;
    }
    if (const auto *const times = std::get_if<TimeCondition>(&condition.test))
    {
        if (!times->begin.has_value() && !times->end.has_value())
        {
            return tr("Set a start or end time.");
        }
        if (times->begin.has_value() && times->end.has_value() && *times->begin > *times->end)
        {
            return tr("The end is before the start.");
        }
    }
    else if (const auto *const numbers = std::get_if<NumberCondition>(&condition.test))
    {
        if (!numbers->min.has_value() && !numbers->max.has_value())
        {
            return tr("Set a minimum or maximum value.");
        }
        if (numbers->min.has_value() && numbers->max.has_value() && *numbers->min > *numbers->max)
        {
            return tr("The minimum is greater than the maximum.");
        }
    }
    else if (const auto *const values = std::get_if<EnumerationCondition>(&condition.test))
    {
        if (values->values.empty())
        {
            return tr("Tick at least one value.");
        }
    }
    else if (
        const auto *const boolean = std::get_if<BooleanCondition>(&condition.test);
        boolean != nullptr && !boolean->includeTrue && !boolean->includeFalse
    )
    {
        return tr("Tick at least one of true / false.");
    }
    return {};
}

void ConditionForm::AlignLabels(std::initializer_list<QLabel *> others)
{
    QList<QLabel *> labels = mLabels;
    labels.append(QList<QLabel *>(others));
    int widest = 0;
    for (QLabel *const label : std::as_const(labels))
    {
        label->setMinimumWidth(0);
        widest = std::max(widest, label->sizeHint().width());
    }
    for (QLabel *const label : std::as_const(labels))
    {
        label->setMinimumWidth(widest);
    }
}

QWidget *ConditionForm::LastField() const
{
    return mFalse;
}

} // namespace logapp
