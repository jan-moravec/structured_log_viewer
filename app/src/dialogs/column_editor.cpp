#include "dialogs/column_editor.hpp"

#include "models/log_model.hpp"
#include "support/column_type_mismatch.hpp"
#include "support/column_type_name.hpp"
#include "theme/color_math.hpp"

#include <loglib/config/log_configuration.hpp>
#include <loglib/table/log_table.hpp>

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QFrame>
#include <QLabel>
#include <QLineEdit>
#include <QPalette>
#include <QStringList>
#include <QVBoxLayout>

#include <string>
#include <utility>

namespace logapp
{

namespace
{
/// One row in the "Type" combo. The "Auto-detect" entry maps to
/// `(Type::Any, autoDetect=true)`; every other entry pairs a
/// concrete type with `autoDetect=false`.
struct TypeChoice
{
    QString label;
    loglib::ColumnType type;
    bool autoDetect;
};

const std::vector<TypeChoice> &TypeChoices()
{
    static const std::vector<TypeChoice> TYPE_CHOICES = [] {
        using Type = loglib::ColumnType;
        std::vector<TypeChoice> choices = {
            {.label = QStringLiteral("Auto-detect"), .type = Type::Any, .autoDetect = true},
            {.label = QStringLiteral("Any value (no type check)"), .type = Type::Any, .autoDetect = false},
        };
        for (const Type type : {
                 Type::String,
                 Type::Boolean,
                 Type::Integer,
                 Type::Floating,
                 Type::Number,
                 Type::Time,
                 Type::Enumeration,
                 Type::Level,
             })
        {
            choices.push_back({.label = ColumnTypeName(type), .type = type, .autoDetect = false});
        }
        return choices;
    }();
    return TYPE_CHOICES;
}

int FindTypeChoiceIndex(loglib::ColumnType type, bool autoDetect)
{
    const auto &choices = TypeChoices();
    for (size_t i = 0; i < choices.size(); ++i)
    {
        if (choices[i].type == type && choices[i].autoDetect == autoDetect)
        {
            return static_cast<int>(i);
        }
    }
    // Auto-promoted columns carry `(concreteType, autoDetect=true)`,
    // which has no exact combo entry. Fall back to the concrete-type
    // entry; `WriteBack()`'s change-gate preserves `autoDetect` if
    // the user accepts without touching the combo.
    for (size_t i = 0; i < choices.size(); ++i)
    {
        if (choices[i].type == type)
        {
            return static_cast<int>(i);
        }
    }
    return 0;
}

QString FormatKeys(const std::vector<std::string> &keys)
{
    if (keys.empty())
    {
        return QStringLiteral("<none>");
    }
    QStringList out;
    out.reserve(static_cast<int>(keys.size()));
    for (const auto &k : keys)
    {
        out.append(QString::fromStdString(k));
    }
    return out.join(QStringLiteral(", "));
}

QString FormatHealthLine(
    const loglib::Column &column, const std::optional<loglib::ColumnTypeHealth> &health, const QString &errorColor
)
{
    if (!health.has_value())
    {
        return QStringLiteral("No health snapshot yet -- stream some data first.");
    }
    const qulonglong present = health->presentSlots;
    const qulonglong matching = health->matchingSlots;
    const qulonglong mismatched = present > matching ? present - matching : 0;
    if (present == 0)
    {
        return QStringLiteral("0 values observed.");
    }
    if (mismatched == 0)
    {
        return QStringLiteral("All %1 values match the configured type.").arg(present);
    }
    if (!HasTypeMismatch(column, health))
    {
        return QStringLiteral("%1 of %2 values do not match the detected type.").arg(mismatched).arg(present);
    }
    return QStringLiteral(
               "<span style=\"color:%3;\">"
               "%1 of %2 values do not match the configured type.</span>"
    )
        .arg(mismatched)
        .arg(present)
        .arg(errorColor);
}
} // namespace

ColumnEditor::ColumnEditor(LogModel *model, int columnIndex, QWidget *parent)
    : QDialog(parent), mModel(model), mColumnIndex(columnIndex)
{
    setWindowTitle(tr("Edit Column"));
    setObjectName(QStringLiteral("ColumnEditor"));
    setModal(true);

    auto *layout = new QVBoxLayout(this);
    auto *form = new QFormLayout();
    layout->addLayout(form);

    mHeaderEdit = new QLineEdit(this);
    mHeaderEdit->setObjectName(QStringLiteral("headerEdit"));
    form->addRow(tr("&Header:"), mHeaderEdit);

    mKeysLabel = new QLabel(this);
    mKeysLabel->setObjectName(QStringLiteral("keysLabel"));
    // Keys come from the log, so they must not be read as markup.
    mKeysLabel->setTextFormat(Qt::PlainText);
    mKeysLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    form->addRow(tr("Keys:"), mKeysLabel);

    mTypeCombo = new QComboBox(this);
    mTypeCombo->setObjectName(QStringLiteral("typeCombo"));
    for (const auto &choice : TypeChoices())
    {
        mTypeCombo->addItem(choice.label);
    }
    form->addRow(tr("&Type:"), mTypeCombo);

    mVisibleCheck = new QCheckBox(tr("&Show column in the table"), this);
    mVisibleCheck->setObjectName(QStringLiteral("visibleCheck"));
    form->addRow(QString(), mVisibleCheck);

    auto *separator = new QFrame(this);
    separator->setFrameShape(QFrame::HLine);
    separator->setFrameShadow(QFrame::Sunken);
    layout->addWidget(separator);

    mHealthLabel = new QLabel(this);
    mHealthLabel->setObjectName(QStringLiteral("healthLabel"));
    mHealthLabel->setWordWrap(true);
    mHealthLabel->setTextFormat(Qt::RichText);
    layout->addWidget(mHealthLabel);

    mButtonBox = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    mButtonBox->setObjectName(QStringLiteral("buttonBox"));
    layout->addWidget(mButtonBox);

    connect(mButtonBox, &QDialogButtonBox::accepted, this, &ColumnEditor::Apply);
    connect(mButtonBox, &QDialogButtonBox::rejected, this, &QDialog::reject);

    Populate();
}

void ColumnEditor::Populate()
{
    if (!mModel)
    {
        reject();
        return;
    }
    const auto &columns = mModel->Layout().Columns();
    if (mColumnIndex < 0 || std::cmp_greater_equal(mColumnIndex, columns.size()))
    {
        reject();
        return;
    }
    const auto &column = columns[static_cast<size_t>(mColumnIndex)];

    mHeaderEdit->setText(QString::fromStdString(column.header));
    mKeysLabel->setText(FormatKeys(column.keys));
    const int initialIndex = FindTypeChoiceIndex(column.type, column.autoDetect);
    mTypeCombo->setCurrentIndex(initialIndex);
    // Captured so `WriteBack()` can tell "untouched" from "re-picked
    // the same entry" -- only the latter writes through.
    mInitialTypeChoiceIndex = initialIndex;
    mVisibleCheck->setChecked(column.visible);
    mHealthLabel->setText(FormatHealthLine(
        column, mModel->ColumnHealth(mColumnIndex), ErrorTextColorHex(palette().color(QPalette::Window))
    ));
}

void ColumnEditor::Apply()
{
    WriteBack();
    accept();
}

void ColumnEditor::WriteBack()
{
    if (!mModel)
    {
        return;
    }
    const auto &columns = mModel->Layout().Columns();
    if (mColumnIndex < 0 || std::cmp_greater_equal(mColumnIndex, columns.size()))
    {
        return;
    }
    const int comboIndex = mTypeCombo->currentIndex();
    const auto &choices = TypeChoices();
    if (comboIndex < 0 || std::cmp_greater_equal(comboIndex, choices.size()))
    {
        return;
    }
    const auto &choice = choices[static_cast<size_t>(comboIndex)];

    loglib::LogTable &table = mModel->Table();
    const auto idx = static_cast<size_t>(mColumnIndex);

    // A column without a name could not be told apart in the table and the menus, so an empty field gives the
    // column the name it had at first.
    std::string header = mHeaderEdit->text().toStdString();
    if (mHeaderEdit->text().trimmed().isEmpty() && !columns[idx].keys.empty())
    {
        header = columns[idx].keys.front();
    }
    table.SetColumnHeader(idx, std::move(header));
    table.SetColumnVisible(idx, mVisibleCheck->isChecked());

    // Only run the type edit when the combo selection actually
    // changed: an untouched auto-promoted column would otherwise
    // resolve to a concrete entry and get silently pinned to
    // `autoDetect=false`. `ApplyColumnTypeEdit` handles the atomic
    // write, row re-encode, enum dictionary teardown, and the
    // `enumColumnsChanged` / `columnHealthChanged` signals.
    if (comboIndex != mInitialTypeChoiceIndex)
    {
        mModel->ApplyColumnTypeEdit(mColumnIndex, choice.type, choice.autoDetect);
    }

    mModel->NotifyColumnEdited(mColumnIndex);
}

} // namespace logapp
