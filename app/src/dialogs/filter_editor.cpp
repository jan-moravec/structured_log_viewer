#include "dialogs/filter_editor.hpp"

#include "theme/theme_control.hpp"

#include <loglib/core/enum_dictionary.hpp>
#include <loglib/core/log_level.hpp>
#include <loglib/query/query_format.hpp>
#include <loglib/time/time_zone_context.hpp>

#include <QApplication>
#include <QDialogButtonBox>
#include <QDoubleValidator>
#include <QEvent>
#include <QFont>
#include <QFormLayout>
#include <QGridLayout>
#include <QLocale>
#include <QPalette>
#include <QRegularExpression>
#include <QSignalBlocker>
#include <QSize>
#include <QSizePolicy>
#include <QStandardItem>
#include <QTimeZone>

#include <algorithm>
#include <array>
#include <cmath>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

using namespace loglib;

namespace
{
/** Wide enough for a filter text of ordinary length. */
constexpr int COMFORTABLE_WIDTH_LETTERS = 65;

/// Page indices in `mStackedWidget`. Must match the insertion order
/// in `SetupLayout`; bump together with `UpdateSelectedColumn` and
/// `UpdateEnumSelectionCount` when adding a page.
constexpr int PAGE_STRING = 0;
constexpr int PAGE_TIME = 1;
constexpr int PAGE_ENUM = 2;
constexpr int PAGE_NUMERIC = 3;
constexpr int PAGE_BOOLEAN = 4;

/// The colour for validation feedback on @p widget.
[[nodiscard]] QString WarningColorHex(const QWidget *widget)
{
    return ThemeControl::ErrorTextColorHex(widget->palette().color(QPalette::Base));
}

/// QSS for the warning foreground colour, for check boxes /
/// labels.
[[nodiscard]] QString WarningTextStyle(const QWidget *widget)
{
    return QStringLiteral("QCheckBox { color: %1; } QLabel { color: %1; }").arg(WarningColorHex(widget));
}

/// QSS for the warning border colour, for line / number edits
/// where the input itself stays legible. Trailing `;` so callers
/// can concatenate further rules.
[[nodiscard]] QString WarningBorderStyle(const QWidget *widget)
{
    return QStringLiteral("border: 1px solid %1;").arg(WarningColorHex(widget));
}

/// Border-only warning style for the enum picker `QListView`.
[[nodiscard]] QString WarningListBorderStyle(const QWidget *widget)
{
    return QStringLiteral("QListView { border: 1px solid %1; }").arg(WarningColorHex(widget));
}
} // namespace

FilterEditor::FilterEditor(const LogModel &model, QString filterID, ThemeControl *theme, QWidget *parent)
    : QDialog(parent), mModel(model), mFilterID(std::move(filterID))
{
    setWindowTitle(tr("Filter Editor"));
    mEffectComboBox = new QComboBox(this);
    mEffectComboBox->setObjectName(QStringLiteral("filterEffectCombo"));
    // The position is whether the filter hides its matches.
    mEffectComboBox->addItem(tr("Show Only"));
    mEffectComboBox->addItem(tr("Hide"));
    mRowComboBox = new QComboBox(this);

    mStringLineEdit = new QLineEdit(this);
    mStringLineEdit->setObjectName(QStringLiteral("filterText"));
    mMatchTypeComboBox = new QComboBox(this);

    mBeginDateEdit = new QDateEdit(this);
    mBeginDateEdit->setObjectName(QStringLiteral("beginDateEdit"));
    mBeginTimeEdit = new QTimeEdit(this);
    mBeginTimeEdit->setAccessibleName(tr("From time"));
    mBeginTimeEdit->setObjectName(QStringLiteral("beginTimeEdit"));
    mEndDateEdit = new QDateEdit(this);
    mEndDateEdit->setObjectName(QStringLiteral("endDateEdit"));
    mEndTimeEdit = new QTimeEdit(this);
    mEndTimeEdit->setAccessibleName(tr("To time"));
    mEndTimeEdit->setObjectName(QStringLiteral("endTimeEdit"));

    mBeginUnboundedCheckBox = new QCheckBox(tr("No &start limit"), this);
    mBeginUnboundedCheckBox->setObjectName(QStringLiteral("beginUnboundedCheckBox"));
    mEndUnboundedCheckBox = new QCheckBox(tr("No &end limit"), this);
    mEndUnboundedCheckBox->setObjectName(QStringLiteral("endUnboundedCheckBox"));

    mStackedWidget = new QStackedWidget(this);

    // Picker model + proxy. `setUniformItemSizes(true)` keeps layout
    // tractable up to `MAX_ENUM_VALUES`. The proxy only filters by
    // search text; `PopulateEnumValues` inserts items in locale-aware
    // order, so we don't re-sort.
    mEnumValuesModel = new QStandardItemModel(this);
    mEnumValuesProxy = new QSortFilterProxyModel(this);
    mEnumValuesProxy->setSourceModel(mEnumValuesModel);
    mEnumValuesProxy->setFilterCaseSensitivity(Qt::CaseInsensitive);
    mEnumValuesView = new QListView(this);
    mEnumValuesView->setAccessibleName(tr("Values"));
    mEnumValuesView->setModel(mEnumValuesProxy);
    mEnumValuesView->setSelectionMode(QAbstractItemView::NoSelection);
    mEnumValuesView->setUniformItemSizes(true);
    mEnumValuesView->setEditTriggers(QAbstractItemView::NoEditTriggers);

    mEnumSearchEdit = new QLineEdit(this);
    mEnumSearchEdit->setObjectName(QStringLiteral("enumSearchEdit"));
    mEnumSearchEdit->setPlaceholderText(tr("Filter values\u2026"));
    mEnumSearchEdit->setClearButtonEnabled(true);

    mEnumSelectAllButton = new QPushButton(tr("&Select All"), this);
    mEnumClearAllButton = new QPushButton(tr("C&lear All"), this);
    mEnumSelectionCount = new QLabel(tr("0 of 0 selected"), this);
    mEnumEmptyPlaceholder = new QLabel(tr("No values observed for this column yet."), this);
    mEnumEmptyPlaceholder->setObjectName(QStringLiteral("enumEmptyPlaceholder"));
    mEnumEmptyPlaceholder->setAlignment(Qt::AlignCenter);
    mEnumEmptyPlaceholder->setWordWrap(true);
    mEnumEmptyPlaceholder->hide();

    // Shared validator for both numeric edits. C locale pins the
    // decimal separator to '.' regardless of system locale.
    auto *numericValidator = new QDoubleValidator(this);
    QLocale cLocale = QLocale::c();
    cLocale.setNumberOptions(QLocale::RejectGroupSeparator);
    numericValidator->setLocale(cLocale);
    numericValidator->setNotation(QDoubleValidator::ScientificNotation);

    mNumericMinEdit = new QLineEdit(this);
    mNumericMinEdit->setPlaceholderText(tr("No limit"));
    mNumericMinEdit->setValidator(numericValidator);

    mNumericMaxEdit = new QLineEdit(this);
    mNumericMaxEdit->setPlaceholderText(tr("No limit"));
    mNumericMaxEdit->setValidator(numericValidator);

    mBooleanQuestion = new QLabel(this);
    mBooleanQuestion->setObjectName(QStringLiteral("booleanQuestion"));
    mBooleanQuestion->setTextFormat(Qt::PlainText);
    mBoolIncludeTrue = new QCheckBox(tr("&true"), this);
    mBoolIncludeTrue->setObjectName(QStringLiteral("includeTrueCheckBox"));
    mBoolIncludeFalse = new QCheckBox(tr("&false"), this);
    mBoolIncludeFalse->setObjectName(QStringLiteral("includeFalseCheckBox"));

    mProblemLabel = new QLabel(this);
    mProblemLabel->setObjectName(QStringLiteral("filterProblem"));
    mProblemLabel->setWordWrap(true);
    mProblemLabel->hide();

    mButtons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    mOkButton = mButtons->button(QDialogButtonBox::Ok);
    mOkButton->setObjectName(QStringLiteral("okButton"));
    // Without a default button Enter would press the first button of the dialog, which is on another page.
    mOkButton->setDefault(true);

    RefreshColumns();

    // The first one is the default. It fits a log message best.
    mMatchTypeComboBox->addItem(tr("Contains"), static_cast<int>(loglib::TextMatch::Contains));
    mMatchTypeComboBox->addItem(tr("Exactly"), static_cast<int>(loglib::TextMatch::Exactly));
    mMatchTypeComboBox->addItem(tr("Wildcards"), static_cast<int>(loglib::TextMatch::Wildcard));
    mMatchTypeComboBox->addItem(tr("Regular Expression"), static_cast<int>(loglib::TextMatch::RegularExpression));

    SetupLayout();

    connect(mButtons, &QDialogButtonBox::accepted, this, &FilterEditor::OnOkClicked);
    connect(mButtons, &QDialogButtonBox::rejected, this, &FilterEditor::reject);
    connect(mRowComboBox, &QComboBox::currentIndexChanged, this, &FilterEditor::UpdateSelectedColumn);
    connect(mStackedWidget, &QStackedWidget::currentChanged, this, &FilterEditor::FitToPage);
    connect(&mModel, &LogModel::enumColumnsChanged, this, &FilterEditor::OnEnumColumnsChanged);
    connect(&mModel, &LogModel::columnsInserted, this, &FilterEditor::RefreshColumns);
    connect(&mModel, &LogModel::columnsMoved, this, &FilterEditor::RefreshColumns);
    // The columns belong to other content now, and the tab may be about to close.
    connect(&mModel, &LogModel::modelReset, this, &FilterEditor::reject);

    // Keep the end at or after the begin.
    connect(mBeginDateEdit, &QDateEdit::dateChanged, this, &FilterEditor::SyncTimeLimits);
    connect(mBeginTimeEdit, &QTimeEdit::timeChanged, this, &FilterEditor::SyncTimeLimits);
    connect(mEndDateEdit, &QDateEdit::dateChanged, this, &FilterEditor::SyncTimeLimits);
    connect(mEndTimeEdit, &QTimeEdit::timeChanged, this, &FilterEditor::SyncTimeLimits);

    // Unbounded checkbox disables the matching date/time edits and clears
    // any "both unbounded" warning border. OnOkClicked reads the checkbox
    // to decide whether to emit nullopt.
    connect(mBeginUnboundedCheckBox, &QCheckBox::toggled, this, [this](bool checked) {
        mBeginDateEdit->setEnabled(!checked);
        mBeginTimeEdit->setEnabled(!checked);
        SyncTimeLimits();
        ClearWarningStyles();
    });
    connect(mEndUnboundedCheckBox, &QCheckBox::toggled, this, [this](bool checked) {
        mEndDateEdit->setEnabled(!checked);
        mEndTimeEdit->setEnabled(!checked);
        SyncTimeLimits();
        ClearWarningStyles();
    });

    connect(mEnumSearchEdit, &QLineEdit::textChanged, this, [this](const QString &text) {
        mEnumValuesProxy->setFilterFixedString(text);
        ClearWarningStyles();
    });

    // Select/Clear All operate on visible rows so they respect the search.
    connect(mEnumSelectAllButton, &QPushButton::clicked, this, [this]() {
        for (int row = 0; row < mEnumValuesProxy->rowCount(); ++row)
        {
            const QModelIndex sourceIndex = mEnumValuesProxy->mapToSource(mEnumValuesProxy->index(row, 0));
            if (auto *item = mEnumValuesModel->itemFromIndex(sourceIndex); item != nullptr)
            {
                item->setCheckState(Qt::Checked);
            }
        }
    });
    connect(mEnumClearAllButton, &QPushButton::clicked, this, [this]() {
        for (int row = 0; row < mEnumValuesProxy->rowCount(); ++row)
        {
            const QModelIndex sourceIndex = mEnumValuesProxy->mapToSource(mEnumValuesProxy->index(row, 0));
            if (auto *item = mEnumValuesModel->itemFromIndex(sourceIndex); item != nullptr)
            {
                item->setCheckState(Qt::Unchecked);
            }
        }
    });

    connect(
        mEnumValuesModel,
        &QStandardItemModel::dataChanged,
        this,
        [this](const QModelIndex &, const QModelIndex &, const QList<int> &roles) {
            if (roles.isEmpty() || roles.contains(Qt::CheckStateRole))
            {
                UpdateEnumSelectionCount();
                ClearWarningStyles();
            }
        }
    );

    connect(mStringLineEdit, &QLineEdit::textChanged, this, &FilterEditor::CheckPattern);
    connect(mMatchTypeComboBox, &QComboBox::currentIndexChanged, this, &FilterEditor::CheckPattern);

    // Editing either bound clears any red-border warning carried
    // over from a previous OK click. An empty edit means "unbounded"
    // on that side; the both-empty rejection styles both edits.
    connect(mNumericMinEdit, &QLineEdit::textChanged, this, [this](const QString &) { ClearWarningStyles(); });
    connect(mNumericMaxEdit, &QLineEdit::textChanged, this, [this](const QString &) { ClearWarningStyles(); });

    // Boolean checkboxes: clear any warning border on toggle.
    connect(mBoolIncludeTrue, &QCheckBox::toggled, this, [this](bool) { ClearWarningStyles(); });
    connect(mBoolIncludeFalse, &QCheckBox::toggled, this, [this](bool) { ClearWarningStyles(); });

    // On theme flip, drop the warning styles -- they were tuned
    // for the previous palette. Re-clicking Ok with the same
    // invalid input re-stamps them in the new theme's colour.
    // No-theme test path skips the connect (nothing emits).
    if (theme != nullptr)
    {
        connect(theme, &ThemeControl::themeChanged, this, [this]() { ClearWarningStyles(); });
    }

    UpdateSelectedColumn(0);
    // Most filters show their matches, so the user starts with the column.
    mRowComboBox->setFocus();
}

void FilterEditor::Load(const FilterCondition &condition)
{
    const std::optional<size_t> column = FindColumnByKeys(condition.columnKeys, mModel.Layout().Columns());
    if (!column.has_value())
    {
        return;
    }
    // This also shows the page for the type of the column.
    mRowComboBox->setCurrentIndex(static_cast<int>(*column));
    if (const auto *text = std::get_if<TextCondition>(&condition.test))
    {
        mStringLineEdit->setText(QString::fromStdString(text->pattern));
        mMatchTypeComboBox->setCurrentIndex(mMatchTypeComboBox->findData(static_cast<int>(text->match)));
    }
    else if (const auto *time = std::get_if<TimeCondition>(&condition.test))
    {
        SetBeginEnd(time->begin, time->end);
    }
    else if (const auto *numbers = std::get_if<NumberCondition>(&condition.test))
    {
        SetNumbers(*numbers);
    }
    else if (const auto *boolean = std::get_if<BooleanCondition>(&condition.test))
    {
        mBoolIncludeTrue->setChecked(boolean->includeTrue);
        mBoolIncludeFalse->setChecked(boolean->includeFalse);
    }
    else if (const auto *values = std::get_if<EnumerationCondition>(&condition.test))
    {
        QStringList names;
        names.reserve(static_cast<qsizetype>(values->values.size()));
        for (const std::string &value : values->values)
        {
            names.append(QString::fromStdString(value));
        }
        TickValues(static_cast<int>(*column), names, values->exactValues);
    }
}

void FilterEditor::TickValues(int row, const QStringList &selectedValues, bool exactValues)
{
    const auto &columns = mModel.Layout().Columns();
    const Column *const column =
        row >= 0 && static_cast<size_t>(row) < columns.size() ? &columns[static_cast<size_t>(row)] : nullptr;
    const bool isLevel = column != nullptr && column->type == ColumnType::Level;

    // Level names and raw values of a level column ("Info", "INFO",
    // custom `levelMapping` aliases, ...) stand for the same level, so
    // tick by `LogLevel` and not by text.
    std::unordered_set<LogLevel> selectedLevels;
    if (isLevel || (column != nullptr && !exactValues && MayHoldLevels(*column)))
    {
        selectedLevels.reserve(static_cast<size_t>(selectedValues.size()));
        for (const QString &value : selectedValues)
        {
            const QByteArray utf8 = value.toUtf8();
            const std::string_view bytes(utf8.constData(), static_cast<size_t>(utf8.size()));
            if (auto level = ResolveLevel(bytes, column->levelMapping); level.has_value())
            {
                selectedLevels.insert(*level);
            }
        }
    }

    if (isLevel)
    {
        PopulateLevelValues(row);
        for (int i = 0; i < mEnumValuesModel->rowCount(); ++i)
        {
            QStandardItem *item = mEnumValuesModel->item(i);
            if (item == nullptr)
            {
                continue;
            }
            const QByteArray itemUtf8 = item->text().toUtf8();
            const std::string_view itemBytes(itemUtf8.constData(), static_cast<size_t>(itemUtf8.size()));
            const auto itemLevel = ParseLevelName(itemBytes);
            const bool checked = itemLevel.has_value() && selectedLevels.contains(*itemLevel);
            item->setCheckState(checked ? Qt::Checked : Qt::Unchecked);
        }
    }
    else
    {
        PopulateEnumValues(row);
        const QSet<QString> selectionSet(selectedValues.cbegin(), selectedValues.cend());
        for (int i = 0; i < mEnumValuesModel->rowCount(); ++i)
        {
            QStandardItem *item = mEnumValuesModel->item(i);
            if (item == nullptr)
            {
                continue;
            }
            bool checked = selectionSet.contains(item->text());
            if (!checked && column != nullptr && !selectedLevels.empty())
            {
                const QByteArray itemUtf8 = item->text().toUtf8();
                const std::string_view itemBytes(itemUtf8.constData(), static_cast<size_t>(itemUtf8.size()));
                const auto itemLevel = ResolveLevel(itemBytes, column->levelMapping);
                checked = itemLevel.has_value() && selectedLevels.contains(*itemLevel);
            }
            item->setCheckState(checked ? Qt::Checked : Qt::Unchecked);
        }
    }
    UpdateEnumSelectionCount();
}

void FilterEditor::SetNumbers(const NumberCondition &numbers)
{
    // A damaged configuration may have an infinite limit. The editor would refuse it, so show it as no limit.
    const auto show = [](QLineEdit *edit, std::optional<double> value) {
        const bool isLimit = value.has_value() && std::isfinite(*value);
        edit->setText(isLimit ? QString::fromStdString(FormatNumber(*value)) : QString());
    };
    show(mNumericMinEdit, numbers.min);
    show(mNumericMaxEdit, numbers.max);
}

void FilterEditor::SetHidesMatches(bool hidesMatches)
{
    mEffectComboBox->setCurrentIndex(hidesMatches ? 1 : 0);
}

void FilterEditor::SetInitialColumn(int row)
{
    const auto &columns = mModel.Layout().Columns();
    if (row < 0 || static_cast<size_t>(row) >= columns.size())
    {
        return;
    }
    // Defensive: production only passes visible columns, but
    // binding a filter to a hidden column is confusing UX.
    if (!columns[static_cast<size_t>(row)].visible)
    {
        return;
    }
    // setCurrentIndex fires `currentIndexChanged` -> `UpdateSelectedColumn`,
    // which swaps the stacked page (string / time / enum / numeric / bool).
    // No emit when the index is unchanged, but the constructor already
    // calls `UpdateSelectedColumn(0)` for that case.
    mRowComboBox->setCurrentIndex(row);
}

int FilterEditor::GetRowToFilter() const
{
    return mRowComboBox->currentIndex();
}

QString FilterEditor::GetStringToFilter() const
{
    return mStringLineEdit->text();
}

int FilterEditor::GetMatchType() const
{
    return mMatchTypeComboBox->currentData().toInt();
}

QStringList FilterEditor::GetSelectedEnumValues() const
{
    QStringList selected;
    // Source model so search-hidden checks are also included.
    for (int i = 0; i < mEnumValuesModel->rowCount(); ++i)
    {
        const QStandardItem *item = mEnumValuesModel->item(i);
        if (item != nullptr && item->checkState() == Qt::Checked)
        {
            selected.append(item->text());
        }
    }
    return selected;
}

std::optional<double> FilterEditor::GetNumericRangeMin() const
{
    // Empty edit means "unbounded"; an unparsable / NaN value also
    // collapses to unbounded for the getter (`OnOkClicked` is the
    // place that surfaces parse errors as a red border).
    const QString text = mNumericMinEdit->text();
    if (text.isEmpty())
    {
        return std::nullopt;
    }
    bool ok = false;
    const double value = QLocale::c().toDouble(text, &ok);
    if (!ok || std::isnan(value))
    {
        return std::nullopt;
    }
    return value;
}

std::optional<double> FilterEditor::GetNumericRangeMax() const
{
    const QString text = mNumericMaxEdit->text();
    if (text.isEmpty())
    {
        return std::nullopt;
    }
    bool ok = false;
    const double value = QLocale::c().toDouble(text, &ok);
    if (!ok || std::isnan(value))
    {
        return std::nullopt;
    }
    return value;
}

bool FilterEditor::GetBooleanIncludeTrue() const
{
    return mBoolIncludeTrue->isChecked();
}

bool FilterEditor::GetBooleanIncludeFalse() const
{
    return mBoolIncludeFalse->isChecked();
}

void FilterEditor::SetupLayout()
{
    const auto addField = [this](QFormLayout *form, const QString &text, QWidget *field) {
        auto *const label = new QLabel(text, this);
        label->setBuddy(field);
        mFieldLabels.append(label);
        form->addRow(label, field);
    };
    const auto addPage = [this](int index) {
        auto *const page = new QWidget(this);
        mStackedWidget->insertWidget(index, page);
        return page;
    };
    // The pages stand in line with the list of columns above them.
    const auto addForm = [&addPage](int index) {
        auto *const form = new QFormLayout(addPage(index));
        form->setContentsMargins(0, 0, 0, 0);
        return form;
    };

    auto *const columnForm = new QFormLayout();
    addField(columnForm, tr("Rows th&at match:"), mEffectComboBox);
    addField(columnForm, tr("&Column:"), mRowComboBox);

    QFormLayout *const textForm = addForm(PAGE_STRING);
    addField(textForm, tr("&Match:"), mMatchTypeComboBox);
    addField(textForm, tr("Te&xt:"), mStringLineEdit); // codespell:ignore

    mBeginTimeEdit->setDisplayFormat("HH:mm:ss.zzz");
    mEndTimeEdit->setDisplayFormat("HH:mm:ss.zzz");

    // The edits hold display-zone wall-clock fields; UTC keeps Qt from
    // shifting them through the host zone.
    for (QDateTimeEdit *edit : {
             static_cast<QDateTimeEdit *>(mBeginDateEdit),
             static_cast<QDateTimeEdit *>(mBeginTimeEdit),
             static_cast<QDateTimeEdit *>(mEndDateEdit),
             static_cast<QDateTimeEdit *>(mEndTimeEdit),
         })
    {
#if QT_VERSION >= QT_VERSION_CHECK(6, 7, 0)
        edit->setTimeZone(QTimeZone::utc());
#else
        edit->setTimeSpec(Qt::UTC);
#endif
    }

    // A grid keeps the fields of both limits in line.
    auto *const timeGrid = new QGridLayout(addPage(PAGE_TIME));
    timeGrid->setContentsMargins(0, 0, 0, 0);
    const auto addLimit = [&](int row, const QString &text, QWidget *date, QWidget *time, QWidget *noLimit) {
        auto *const label = new QLabel(text, this);
        label->setBuddy(date);
        mFieldLabels.append(label);
        timeGrid->addWidget(label, row, 0);
        timeGrid->addWidget(date, row, 1);
        timeGrid->addWidget(time, row, 2);
        timeGrid->addWidget(noLimit, row, 3);
    };
    addLimit(0, tr("&From:"), mBeginDateEdit, mBeginTimeEdit, mBeginUnboundedCheckBox);
    addLimit(1, tr("&To:"), mEndDateEdit, mEndTimeEdit, mEndUnboundedCheckBox);
    timeGrid->setColumnStretch(3, 1);
    timeGrid->setRowStretch(2, 1);

    auto *const valuesLayout = new QVBoxLayout(addPage(PAGE_ENUM));
    valuesLayout->setContentsMargins(0, 0, 0, 0);
    auto *const valuesLabel = new QLabel(tr("&Values to match:"), this);
    valuesLabel->setBuddy(mEnumSearchEdit);
    valuesLayout->addWidget(valuesLabel);
    valuesLayout->addWidget(mEnumSearchEdit);
    auto *const selectLayout = new QHBoxLayout();
    selectLayout->addWidget(mEnumSelectAllButton);
    selectLayout->addWidget(mEnumClearAllButton);
    selectLayout->addStretch(1);
    selectLayout->addWidget(mEnumSelectionCount);
    valuesLayout->addLayout(selectLayout);
    valuesLayout->addWidget(mEnumValuesView);
    // Toggled with the list by UpdateEnumSelectionCount.
    valuesLayout->addWidget(mEnumEmptyPlaceholder);

    QFormLayout *const numberForm = addForm(PAGE_NUMERIC);
    addField(numberForm, tr("At &least:"), mNumericMinEdit);
    addField(numberForm, tr("At m&ost:"), mNumericMaxEdit);

    auto *const booleanLayout = new QVBoxLayout(addPage(PAGE_BOOLEAN));
    booleanLayout->setContentsMargins(0, 0, 0, 0);
    booleanLayout->addWidget(mBooleanQuestion);
    booleanLayout->addWidget(mBoolIncludeTrue);
    booleanLayout->addWidget(mBoolIncludeFalse);
    booleanLayout->addStretch(1);

    auto *const mainLayout = new QVBoxLayout(this);
    mainLayout->addLayout(columnForm);
    mainLayout->addWidget(mStackedWidget, 1);
    mainLayout->addWidget(mProblemLabel);
    mainLayout->addWidget(mButtons);
    AlignFields();
}

void FilterEditor::AlignFields()
{
    int widest = 0;
    for (QLabel *const label : std::as_const(mFieldLabels))
    {
        label->setMinimumWidth(0);
        widest = std::max(widest, label->sizeHint().width());
    }
    for (QLabel *const label : std::as_const(mFieldLabels))
    {
        label->setMinimumWidth(widest);
    }
}

void FilterEditor::FitToPage()
{
    // The stack asks for the size of its largest page, unless the others say that they need nothing.
    for (int index = 0; index < mStackedWidget->count(); ++index)
    {
        const bool isShown = index == mStackedWidget->currentIndex();
        const QSizePolicy::Policy policy = isShown ? QSizePolicy::Preferred : QSizePolicy::Ignored;
        mStackedWidget->widget(index)->setSizePolicy(policy, policy);
    }
    // The page has to know its new size before the layout around it asks for that.
    mStackedWidget->currentWidget()->layout()->activate();
    mStackedWidget->updateGeometry();
    layout()->activate();
    const int comfortable = fontMetrics().averageCharWidth() * COMFORTABLE_WIDTH_LETTERS;
    const QSize wanted = sizeHint().expandedTo(QSize(comfortable, 0));
    // Keep the width that the user chose.
    resize(isVisible() ? std::max(width(), wanted.width()) : wanted.width(), wanted.height());
}

void FilterEditor::changeEvent(QEvent *event)
{
    QDialog::changeEvent(event);
    // The event can arrive before the constructor is done.
    if (event->type() == QEvent::FontChange && layout() != nullptr)
    {
        AlignFields();
        FitToPage();
    }
}

void FilterEditor::CheckPattern()
{
    QString problem;
    if (mStackedWidget->currentIndex() == PAGE_STRING &&
        GetMatchType() == static_cast<int>(TextMatch::RegularExpression))
    {
        // A pattern that does not compile would hide every row.
        const QRegularExpression pattern(GetStringToFilter());
        problem = pattern.isValid() ? QString() : tr("Invalid regular expression: %1").arg(pattern.errorString());
    }
    mStringLineEdit->setStyleSheet(problem.isEmpty() ? QString() : WarningBorderStyle(mStringLineEdit));
    mProblemLabel->setStyleSheet(
        QStringLiteral("color: %1;").arg(ThemeControl::ErrorTextColorHex(palette().color(QPalette::Window)))
    );
    mProblemLabel->setText(problem);
    if (mProblemLabel->isHidden() != problem.isEmpty())
    {
        mProblemLabel->setVisible(!problem.isEmpty());
        FitToPage();
    }
    UpdateOkButton();
}

void FilterEditor::UpdateOkButton()
{
    // Without a value the filter would hide every row. The other pages say what is missing after OK.
    const bool hasValues = mStackedWidget->currentIndex() != PAGE_ENUM || !GetSelectedEnumValues().isEmpty();
    mOkButton->setEnabled(hasValues && mProblemLabel->text().isEmpty());
}

void FilterEditor::SetBeginEnd(std::optional<qint64> begin, std::optional<qint64> end)
{
    // Seed each edit with a sensible value even when its side is
    // unbounded (the user may uncheck the checkbox and start picking):
    // unbounded side reuses the other side's value, both-unbounded
    // falls back to "now".
    const auto pickSeed = [this](std::optional<qint64> primary, std::optional<qint64> fallback) -> QDateTime {
        if (primary.has_value())
        {
            return ConvertToQDateTime(*primary);
        }
        if (fallback.has_value())
        {
            return ConvertToQDateTime(*fallback);
        }
        constexpr qint64 MICROSECONDS_PER_MILLISECOND = 1000;
        return ConvertToQDateTime(QDateTime::currentMSecsSinceEpoch() * MICROSECONDS_PER_MILLISECOND);
    };
    const QDateTime beginDateTime = pickSeed(begin, end);
    const QDateTime endDateTime = pickSeed(end, begin);

    {
        // Drop the old limits first so they cannot clamp the new values,
        // and stay silent so a half-loaded range is never synced.
        const QSignalBlocker beginDateBlocker(mBeginDateEdit);
        const QSignalBlocker beginTimeBlocker(mBeginTimeEdit);
        const QSignalBlocker endDateBlocker(mEndDateEdit);
        const QSignalBlocker endTimeBlocker(mEndTimeEdit);
        ClearTimeLimits();
        mBeginDateEdit->setDateTime(beginDateTime);
        mBeginTimeEdit->setDateTime(beginDateTime);
        mEndDateEdit->setDateTime(endDateTime);
        mEndTimeEdit->setDateTime(endDateTime);
    }

    // The toggled handler disables the matching edits as a side effect.
    mBeginUnboundedCheckBox->setChecked(!begin.has_value());
    mEndUnboundedCheckBox->setChecked(!end.has_value());
    SyncTimeLimits();
    mLoadedBegin = begin;
    mLoadedEnd = end;
}

qint64 FilterEditor::TimeLimitFromEdits(const QDate &date, const QTime &time, std::optional<qint64> loaded) const
{
    if (loaded.has_value() && ConvertToQDateTime(*loaded) == QDateTime(date, time, QTimeZone::utc()))
    {
        return *loaded;
    }
    return ConvertToTimeStamp(date, time);
}

void FilterEditor::ClearTimeLimits()
{
    mBeginDateEdit->clearMaximumDate();
    mBeginTimeEdit->clearMaximumTime();
    mEndDateEdit->clearMinimumDate();
    mEndTimeEdit->clearMinimumTime();
}

void FilterEditor::SyncTimeLimits()
{
    // Moving a limit can clamp an edit, which would re-enter this slot.
    const QSignalBlocker beginDateBlocker(mBeginDateEdit);
    const QSignalBlocker beginTimeBlocker(mBeginTimeEdit);
    const QSignalBlocker endDateBlocker(mEndDateEdit);
    const QSignalBlocker endTimeBlocker(mEndTimeEdit);
    ClearTimeLimits();
    if (mBeginUnboundedCheckBox->isChecked() || mEndUnboundedCheckBox->isChecked())
    {
        // A side that is not used must not restrict the other one.
        return;
    }
    mEndDateEdit->setMinimumDate(mBeginDateEdit->date());
    mBeginDateEdit->setMaximumDate(mEndDateEdit->date());
    // The time of day only matters within one day: 22:00 to 02:00 is a
    // valid range when the end is on a later date.
    if (mBeginDateEdit->date() == mEndDateEdit->date())
    {
        mEndTimeEdit->setMinimumTime(mBeginTimeEdit->time());
        mBeginTimeEdit->setMaximumTime(mEndTimeEdit->time());
    }
}

QDateTime FilterEditor::ConvertToQDateTime(qint64 timestamp) const
{
    // Qt counts milliseconds, the library microseconds.
    constexpr qint64 MICROSECONDS_PER_MILLISECOND = 1000;
    const qint64 localMicroseconds = mModel.TimeZone().UtcToLocal(timestamp);
    return QDateTime::fromMSecsSinceEpoch(localMicroseconds / MICROSECONDS_PER_MILLISECOND, QTimeZone::utc());
}

qint64 FilterEditor::ConvertToTimeStamp(const QDate &date, const QTime &time) const
{
    constexpr qint64 MICROSECONDS_PER_MILLISECOND = 1000;
    const QDateTime wallClock(date, time, QTimeZone::utc());
    return mModel.TimeZone().LocalToUtc(wallClock.toMSecsSinceEpoch() * MICROSECONDS_PER_MILLISECOND);
}

void FilterEditor::OnOkClicked()
{
    const int index = mRowComboBox->currentIndex();
    const std::vector<Column> &columns = mModel.Layout().Columns();
    if (index < 0 || std::cmp_greater_equal(index, columns.size()))
    {
        return;
    }
    const Column &column = columns[static_cast<size_t>(index)];
    std::optional<Test> test = ReadPage(column);
    if (!test.has_value())
    {
        return;
    }
    emit submitted(
        mFilterID,
        FilterCondition{.columnKeys = column.keys, .test = std::move(*test)},
        mEffectComboBox->currentIndex() == 1
    );
    accept();
}

std::optional<FilterEditor::Test> FilterEditor::ReadPage(const Column &column)
{
    switch (column.type)
    {
    case ColumnType::Time:
        return ReadTimes();
    case ColumnType::Enumeration:
    case ColumnType::Level:
        return ReadValues(column);
    case ColumnType::Integer:
    case ColumnType::Floating:
    case ColumnType::Number:
        return ReadNumbers();
    case ColumnType::Boolean:
        return ReadBooleans();
    case ColumnType::Any:
    case ColumnType::String:
        break;
    }
    return ReadText();
}

std::optional<FilterEditor::Test> FilterEditor::ReadTimes()
{
    const bool beginUnbounded = mBeginUnboundedCheckBox->isChecked();
    const bool endUnbounded = mEndUnboundedCheckBox->isChecked();
    if (beginUnbounded && endUnbounded)
    {
        // This would let every row through.
        const QString warning = WarningTextStyle(mBeginUnboundedCheckBox);
        mBeginUnboundedCheckBox->setStyleSheet(warning);
        mEndUnboundedCheckBox->setStyleSheet(warning);
        mBeginUnboundedCheckBox->setFocus();
        return std::nullopt;
    }
    TimeCondition times;
    if (!beginUnbounded)
    {
        times.begin = TimeLimitFromEdits(mBeginDateEdit->date(), mBeginTimeEdit->time(), mLoadedBegin);
    }
    if (!endUnbounded)
    {
        times.end = TimeLimitFromEdits(mEndDateEdit->date(), mEndTimeEdit->time(), mLoadedEnd);
    }
    if (times.begin.has_value() && times.end.has_value())
    {
        // Both sides can show the same millisecond while only the begin has microseconds.
        times.end = std::max(*times.begin, *times.end);
    }
    return times;
}

std::optional<FilterEditor::Test> FilterEditor::ReadValues(const Column &column)
{
    const QStringList selected = GetSelectedEnumValues();
    if (selected.isEmpty())
    {
        // This would hide every row.
        mEnumValuesView->setStyleSheet(WarningListBorderStyle(mEnumValuesView));
        mEnumValuesView->setFocus();
        return std::nullopt;
    }
    EnumerationCondition condition;
    condition.values.reserve(static_cast<size_t>(selected.size()));
    for (const QString &value : selected)
    {
        condition.values.push_back(value.toStdString());
    }
    // A Level column offers the names of the levels, and each stands for every spelling. An enumeration offers each
    // spelling on its own, so a spelling that is ticked there must not stand for the level.
    condition.exactValues = column.type == ColumnType::Enumeration && MayHoldLevels(column);
    return condition;
}

std::optional<FilterEditor::Test> FilterEditor::ReadNumbers()
{
    const auto refuse = [](std::initializer_list<QLineEdit *> edits) {
        const QString warning = WarningBorderStyle(*edits.begin());
        for (QLineEdit *edit : edits)
        {
            edit->setStyleSheet(warning);
        }
        (*edits.begin())->setFocus();
        return std::nullopt;
    };
    // The validator accepts these, but nothing can be compared with them.
    const auto isNumber = [](const QLineEdit *edit) {
        bool ok = false;
        const double value = QLocale::c().toDouble(edit->text(), &ok);
        return ok && std::isfinite(value);
    };
    if (mNumericMinEdit->text().isEmpty() && mNumericMaxEdit->text().isEmpty())
    {
        // This would let every number through.
        return refuse({mNumericMinEdit, mNumericMaxEdit});
    }
    for (QLineEdit *edit : {mNumericMinEdit, mNumericMaxEdit})
    {
        if (!edit->text().isEmpty() && !isNumber(edit))
        {
            return refuse({edit});
        }
    }
    const NumberCondition numbers{.min = GetNumericRangeMin(), .max = GetNumericRangeMax()};
    if (numbers.min.has_value() && numbers.max.has_value() && *numbers.min > *numbers.max)
    {
        return refuse({mNumericMinEdit, mNumericMaxEdit});
    }
    return numbers;
}

std::optional<FilterEditor::Test> FilterEditor::ReadBooleans()
{
    const BooleanCondition condition{
        .includeTrue = mBoolIncludeTrue->isChecked(),
        .includeFalse = mBoolIncludeFalse->isChecked(),
    };
    if (!condition.includeTrue && !condition.includeFalse)
    {
        // This would hide every row.
        const QString warning = WarningTextStyle(mBoolIncludeTrue);
        mBoolIncludeTrue->setStyleSheet(warning);
        mBoolIncludeFalse->setStyleSheet(warning);
        mBoolIncludeTrue->setFocus();
        return std::nullopt;
    }
    return condition;
}

std::optional<FilterEditor::Test> FilterEditor::ReadText()
{
    TextCondition condition{
        .match = static_cast<TextMatch>(GetMatchType()),
        .pattern = GetStringToFilter().toStdString(),
    };
    if (condition.pattern.empty())
    {
        mStringLineEdit->setStyleSheet(WarningBorderStyle(mStringLineEdit));
        mStringLineEdit->setFocus();
        return std::nullopt;
    }
    return condition;
}

void FilterEditor::RefreshColumns()
{
    const std::vector<Column> &columns = mModel.Layout().Columns();
    const int index = mRowComboBox->currentIndex();
    const std::vector<std::string> selected =
        index >= 0 ? mColumnKeys[static_cast<size_t>(index)] : std::vector<std::string>{};

    // The page shows the values of the selected column, which stays the same.
    const QSignalBlocker blocker(mRowComboBox);
    mRowComboBox->clear();
    mColumnKeys.clear();
    for (const Column &column : columns)
    {
        mRowComboBox->addItem(QString::fromStdString(column.header));
        mColumnKeys.push_back(column.keys);
    }
    if (const std::optional<size_t> position = FindColumnByKeys(selected, columns); position.has_value())
    {
        mRowComboBox->setCurrentIndex(static_cast<int>(*position));
    }
}

void FilterEditor::OnEnumColumnsChanged(EnumColumnsChangeReason reason, int columnIndex)
{
    if (reason == EnumColumnsChangeReason::Grew || columnIndex != mRowComboBox->currentIndex() ||
        mStackedWidget->currentIndex() != PAGE_ENUM)
    {
        return;
    }
    // The new list offers other names for the same levels.
    const QStringList selected = GetSelectedEnumValues();
    UpdateSelectedColumn(columnIndex);
    if (mStackedWidget->currentIndex() == PAGE_ENUM)
    {
        TickValues(columnIndex, selected, /*exactValues=*/false);
    }
}

void FilterEditor::UpdateSelectedColumn(int index)
{
    if (index < 0 || static_cast<size_t>(index) >= mModel.Layout().Columns().size())
    {
        return;
    }
    const auto &column = mModel.Layout().Columns()[static_cast<size_t>(index)];
    switch (column.type)
    {
    case ColumnType::Time:
    {
        mStackedWidget->setCurrentIndex(PAGE_TIME);
        const auto minMax = mModel.GetMinMaxValues<qint64>(index);
        if (minMax.has_value())
        {
            SetBeginEnd(minMax->first, minMax->second);
        }
        break;
    }
    case ColumnType::Enumeration:
        mStackedWidget->setCurrentIndex(PAGE_ENUM);
        PopulateEnumValues(index);
        break;
    case ColumnType::Level:
        mStackedWidget->setCurrentIndex(PAGE_ENUM);
        PopulateLevelValues(index);
        break;
    case ColumnType::Integer:
    case ColumnType::Floating:
    case ColumnType::Number:
        mStackedWidget->setCurrentIndex(PAGE_NUMERIC);
        break;
    case ColumnType::Boolean:
        mStackedWidget->setCurrentIndex(PAGE_BOOLEAN);
        break;
    case ColumnType::Any:
    case ColumnType::String:
    default:
        mStackedWidget->setCurrentIndex(PAGE_STRING);
        break;
    }
    mBooleanQuestion->setText(tr("Match rows where %1 is").arg(QString::fromStdString(column.header)));
    // Marks on the page that was shown before must not be there when the user comes back to it.
    ClearWarningStyles();
    UpdateEnumSelectionCount();
    FitToPage();
}

void FilterEditor::PopulateEnumValues(int columnIndex)
{
    mEnumValuesModel->clear();
    mEnumSearchEdit->clear();
    if (columnIndex < 0 || static_cast<size_t>(columnIndex) >= mModel.Layout().Columns().size())
    {
        UpdateEnumSelectionCount();
        return;
    }
    const auto &column = mModel.Layout().Columns()[static_cast<size_t>(columnIndex)];
    if (column.type != ColumnType::Enumeration)
    {
        UpdateEnumSelectionCount();
        return;
    }
    // Aliases share the dictionary, so any registered KeyId works.
    const auto &registry = mModel.Table().EnumDictionaries();
    const auto &keys = mModel.Table().Keys();
    const EnumDictionary *dict = nullptr;
    for (const std::string &key : column.keys)
    {
        const KeyId id = keys.Find(key);
        if (id == INVALID_KEY_ID)
        {
            continue;
        }
        dict = registry.Find(id);
        if (dict != nullptr)
        {
            break;
        }
    }
    if (dict == nullptr || dict->Empty())
    {
        // `UpdateEnumSelectionCount` swaps in the placeholder.
        UpdateEnumSelectionCount();
        return;
    }
    // Pre-sort alphabetically; dictionary order is observation order.
    QStringList sortedValues;
    sortedValues.reserve(static_cast<qsizetype>(dict->Values().size()));
    for (const std::string &value : dict->Values())
    {
        sortedValues.append(QString::fromStdString(value));
    }
    std::ranges::sort(sortedValues, [](const QString &a, const QString &b) { return a.localeAwareCompare(b) < 0; });
    for (const QString &value : sortedValues)
    {
        auto *item = new QStandardItem(value);
        item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsUserCheckable);
        item->setCheckState(Qt::Unchecked);
        mEnumValuesModel->appendRow(item);
    }
    UpdateEnumSelectionCount();
}

void FilterEditor::PopulateLevelValues(int columnIndex)
{
    mEnumValuesModel->clear();
    mEnumSearchEdit->clear();
    if (columnIndex < 0 || static_cast<size_t>(columnIndex) >= mModel.Layout().Columns().size())
    {
        UpdateEnumSelectionCount();
        return;
    }
    const auto &column = mModel.Layout().Columns()[static_cast<size_t>(columnIndex)];
    if (column.type != ColumnType::Level)
    {
        UpdateEnumSelectionCount();
        return;
    }
    // A level is "observed" iff its `LevelRankCache` slot is not
    // `Unknown`. `nullptr` means the column is `Type::Level` but no
    // batch has populated the cache yet -- surface every level as
    // observed so saved selections still travel through and the next
    // `Grew` rebuild can correct the picker.
    const std::vector<LogLevel> *ranks = mModel.Table().LevelRankCache(static_cast<size_t>(columnIndex));
    // Indexed by raw `LogLevel` ordinal (Unknown=0..Fatal=6), so the
    // array is one larger than `CANONICAL_LEVEL_COUNT` (which excludes
    // `Unknown`). Slot 0 is unused; Trace..Fatal occupy 1..6.
    std::array<bool, CANONICAL_LEVEL_COUNT + 1> observed{};
    if (ranks == nullptr)
    {
        observed.fill(true);
    }
    else
    {
        for (const LogLevel rank : *ranks)
        {
            if (rank == LogLevel::Unknown)
            {
                continue;
            }
            const auto ordinal = static_cast<size_t>(rank);
            if (ordinal < observed.size())
            {
                observed[ordinal] = true;
            }
        }
    }

    // Show the six canonical levels in severity order. Items stay
    // togglable so a saved filter on a level that just rotated out of
    // view can still be unticked. Unobserved levels get an italic
    // font + tooltip so the user knows picking them rejects every row.
    constexpr std::array<LogLevel, CANONICAL_LEVEL_COUNT> CANONICAL_LEVELS = {
        LogLevel::Trace, LogLevel::Debug, LogLevel::Info, LogLevel::Warn, LogLevel::Error, LogLevel::Fatal
    };
    for (const LogLevel level : CANONICAL_LEVELS)
    {
        const std::string_view name = CanonicalLevelName(level);
        const QString display = QString::fromUtf8(name.data(), static_cast<int>(name.size()));
        auto *item = new QStandardItem(display);
        item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsUserCheckable);
        item->setCheckState(Qt::Unchecked);
        if (!observed[static_cast<size_t>(level)])
        {
            item->setToolTip(tr("No %1 entries observed in this column yet.").arg(display));
            QFont font = item->font();
            font.setItalic(true);
            item->setFont(font);
            // Soften the foreground so unobserved rows are visually
            // distinct but still legible across light/dark themes.
            item->setForeground(QApplication::palette().color(QPalette::Disabled, QPalette::Text));
        }
        mEnumValuesModel->appendRow(item);
    }
    UpdateEnumSelectionCount();
}

void FilterEditor::UpdateEnumSelectionCount()
{
    const int total = mEnumValuesModel->rowCount();
    int selected = 0;
    for (int i = 0; i < total; ++i)
    {
        const QStandardItem *item = mEnumValuesModel->item(i);
        if (item != nullptr && item->checkState() == Qt::Checked)
        {
            ++selected;
        }
    }
    mEnumSelectionCount->setText(tr("%1 of %2 selected").arg(selected).arg(total));

    const bool empty = total == 0;
    mEnumEmptyPlaceholder->setVisible(empty);
    mEnumValuesView->setVisible(!empty);
    mEnumSearchEdit->setEnabled(!empty);
    mEnumSelectAllButton->setEnabled(!empty);
    mEnumClearAllButton->setEnabled(!empty);
    UpdateOkButton();
}

void FilterEditor::ClearWarningStyles()
{
    mEnumValuesView->setStyleSheet(QString());
    mNumericMinEdit->setStyleSheet(QString());
    mNumericMaxEdit->setStyleSheet(QString());
    mBoolIncludeTrue->setStyleSheet(QString());
    mBoolIncludeFalse->setStyleSheet(QString());
    mBeginUnboundedCheckBox->setStyleSheet(QString());
    mEndUnboundedCheckBox->setStyleSheet(QString());
    CheckPattern();
}
