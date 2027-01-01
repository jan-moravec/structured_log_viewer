#include "dialogs/filter_editor.hpp"

#include "dialogs/condition_form.hpp"
#include "models/log_model.hpp"
#include "theme/color_math.hpp"
#include "theme/theme_control.hpp"

#include <loglib/config/column.hpp>
#include <loglib/query/filter_compile.hpp>

#include <QComboBox>
#include <QDialogButtonBox>
#include <QEvent>
#include <QFormLayout>
#include <QLabel>
#include <QPalette>
#include <QPushButton>
#include <QSize>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>
#include <variant>

namespace logapp
{

namespace
{

/** Wide enough for a filter text of ordinary length. */
constexpr int COMFORTABLE_WIDTH_LETTERS = 65;

} // namespace

FilterEditor::FilterEditor(const LogModel &model, QString filterID, const ThemeControl &theme, QWidget *parent)
    : QDialog(parent),
      mModel(model),
      mFilterID(std::move(filterID)),
      mEffectLabel(new QLabel(tr("Rows th&at match:"), this)),
      mEffect(new QComboBox(this)),
      mForm(new ConditionForm(model, ConditionForm::Use::Filter, this)),
      mProblem(new QLabel(this))
{
    setWindowTitle(tr("Filter Editor"));
    mEffect->setObjectName(QStringLiteral("filterEffectCombo"));
    // The position is whether the filter hides its matches.
    mEffect->addItem(tr("Show Only"));
    mEffect->addItem(tr("Hide"));
    mEffectLabel->setBuddy(mEffect);
    mProblem->setObjectName(QStringLiteral("filterProblem"));
    mProblem->setTextFormat(Qt::PlainText);
    mProblem->setWordWrap(true);

    auto *const buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    mOk = buttons->button(QDialogButtonBox::Ok);
    mOk->setObjectName(QStringLiteral("okButton"));
    // Without a default button Enter would press the first button of the dialog, which is among the fields.
    mOk->setDefault(true);

    auto *const effectForm = new QFormLayout();
    effectForm->addRow(mEffectLabel, mEffect);
    auto *const layout = new QVBoxLayout(this);
    layout->addLayout(effectForm);
    layout->addWidget(mForm, 1);
    layout->addWidget(mProblem);
    layout->addWidget(buttons);
    mForm->AlignLabels({mEffectLabel});

    connect(buttons, &QDialogButtonBox::accepted, this, &FilterEditor::OnOkClicked);
    connect(buttons, &QDialogButtonBox::rejected, this, &FilterEditor::reject);
    connect(mForm, &ConditionForm::changed, this, &FilterEditor::UpdateProblem);
    connect(mForm, &ConditionForm::fieldsShown, this, [this] {
        UpdateProblem();
        FitToForm();
    });
    connect(&model, &LogModel::enumColumnsChanged, this, &FilterEditor::FollowColumnType);
    // The columns belong to other content now, and the tab may be about to close.
    connect(&model, &LogModel::modelReset, this, &FilterEditor::reject);
    connect(&theme, &ThemeControl::themeChanged, this, &FilterEditor::UpdateProblem);

    UpdateProblem();
    FitToForm();
    // Most filters show their matches, so the user starts with the column.
    mForm->setFocus();
}

void FilterEditor::Load(const loglib::FilterCondition &condition)
{
    mForm->SetCondition(condition);
}

void FilterEditor::SetHidesMatches(bool hidesMatches)
{
    mEffect->setCurrentIndex(hidesMatches ? 1 : 0);
}

void FilterEditor::SetInitialColumn(int column)
{
    const auto &columns = mModel.Layout().Columns();
    if (column >= 0 && std::cmp_less(column, columns.size()) && columns[static_cast<std::size_t>(column)].visible)
    {
        mForm->PickColumn(column);
    }
}

void FilterEditor::OnOkClicked()
{
    if (!mForm->Problem().isEmpty())
    {
        UpdateProblem();
        return;
    }
    emit submitted(mFilterID, mForm->Condition(), mEffect->currentIndex() == 1);
    accept();
}

void FilterEditor::FollowColumnType(EnumColumnsChangeReason reason, int column)
{
    const loglib::FilterCondition &condition = mForm->Condition();
    const auto &columns = mModel.Layout().Columns();
    if (reason == EnumColumnsChangeReason::Grew ||
        !std::holds_alternative<loglib::EnumerationCondition>(condition.test) || column < 0 ||
        std::cmp_greater_equal(column, columns.size()) ||
        loglib::FindColumnByKeys(condition.columnKeys, columns) != static_cast<std::size_t>(column))
    {
        return;
    }
    // Free text has no values to tick, and a filter cannot keep a list for it.
    const loglib::ColumnType type = columns[static_cast<std::size_t>(column)].type;
    if (type != loglib::ColumnType::Enumeration && type != loglib::ColumnType::Level)
    {
        mForm->PickColumn(column);
    }
}

void FilterEditor::UpdateProblem()
{
    const QString problem = mForm->Problem();
    mProblem->setStyleSheet(QStringLiteral("color: %1;").arg(ErrorTextColorHex(palette().color(QPalette::Window))));
    const bool wasShown = !mProblem->text().isEmpty();
    mProblem->setText(problem);
    mProblem->setVisible(!problem.isEmpty());
    mOk->setEnabled(problem.isEmpty());
    if (wasShown == problem.isEmpty())
    {
        FitToForm();
    }
}

void FilterEditor::FitToForm()
{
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
        mForm->AlignLabels({mEffectLabel});
        FitToForm();
    }
}

} // namespace logapp
