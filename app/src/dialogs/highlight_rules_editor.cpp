#include "dialogs/highlight_rules_editor.hpp"

#include "dialogs/condition_form.hpp"
#include "models/log_model.hpp"
#include "support/close_on_escape.hpp"
#include "theme/color_math.hpp"
#include "theme/theme_control.hpp"

#include <loglib/config/filter_expression.hpp>
#include <loglib/config/highlight_rule.hpp>
#include <loglib/support/theme.hpp>

#include <QCheckBox>
#include <QCloseEvent>
#include <QEvent>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QListWidgetItem>
#include <QMenu>
#include <QPainter>
#include <QPixmap>
#include <QPushButton>
#include <QScopeGuard>
#include <QSpacerItem>
#include <QSplitter>
#include <QStyle>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWidgetAction>

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <utility>
#include <variant>

namespace logapp
{

namespace
{

constexpr int SWATCH_ICON_FALLBACK_PX = 16;
constexpr int SWATCH_PAINT_INSET = 1;
constexpr int SWATCH_CORNER_RADIUS = 3;

/** The size of the window when it opens for the first time. */
constexpr int DIALOG_INITIAL_WIDTH_PX = 720;
constexpr int DIALOG_INITIAL_HEIGHT_PX = 480;

/** The space between two groups of fields on one line, the same for the bounds of a number and the style. */
constexpr int FORM_GROUP_SPACING_PX = 12;

/** The names of the ways to match a text, in the order of TextMatch. */
constexpr std::array<const char *, 4> STRING_MATCH_LABELS = {"Exactly", "Contains", "Regular expression", "Wildcard"};

/** The name of a rule that the user gave none: what it looks for, if that is a text. */
[[nodiscard]] std::string AutomaticName(const loglib::HighlightRule &rule)
{
    const auto *const text = std::get_if<loglib::TextCondition>(&rule.condition.test);
    const auto match = text != nullptr ? static_cast<std::size_t>(text->match) : STRING_MATCH_LABELS.size();
    if (match >= STRING_MATCH_LABELS.size() || text->pattern.empty())
    {
        return "New rule";
    }
    return std::string(STRING_MATCH_LABELS[match]) + " \"" + text->pattern + '"';
}

/** The first color that no rule uses, or the first color if the rules use all of them. */
[[nodiscard]] std::uint8_t UnusedColor(const std::vector<loglib::HighlightRule> &rules)
{
    for (std::uint8_t slot = 1; slot <= loglib::HIGHLIGHT_PALETTE_SIZE; ++slot)
    {
        const bool used = std::ranges::any_of(rules, [slot](const loglib::HighlightRule &rule) {
            return rule.style.foregroundIndex == slot || rule.style.backgroundIndex == slot;
        });
        if (!used)
        {
            return slot;
        }
    }
    return 1;
}

[[nodiscard]] QIcon RenderSwatchIcon(const QBrush &background, const QBrush &foreground, int sizePx, bool paintBorder)
{
    QPixmap pix(sizePx, sizePx);
    pix.fill(Qt::transparent);
    QPainter painter(&pix);
    painter.setRenderHint(QPainter::Antialiasing, true);
    if (background.style() != Qt::NoBrush)
    {
        painter.setBrush(background);
    }
    else
    {
        // "Inherit" / unset -- render a transparent tile.
        painter.setBrush(Qt::transparent);
    }
    if (paintBorder)
    {
        painter.setPen(QPen(foreground.style() != Qt::NoBrush ? foreground.color() : QColor(Qt::gray), 1));
    }
    else
    {
        painter.setPen(Qt::NoPen);
    }
    // Inset on all four sides so the stroke doesn't clip against
    // the pixmap edge on Fusion (and on Hi-DPI).
    const int side = sizePx - (2 * SWATCH_PAINT_INSET);
    painter.drawRoundedRect(
        QRectF(SWATCH_PAINT_INSET, SWATCH_PAINT_INSET, side, side), SWATCH_CORNER_RADIUS, SWATCH_CORNER_RADIUS
    );
    return QIcon{pix};
}

} // namespace

HighlightRulesEditor::HighlightRulesEditor(const ThemeControl &theme, QWidget *parent)
    : QWidget(parent, Qt::Window), mTheme(&theme)
{
    setWindowTitle(tr("Highlight Rules"));
    setAttribute(Qt::WA_DeleteOnClose, false);
    resize(DIALOG_INITIAL_WIDTH_PX, DIALOG_INITIAL_HEIGHT_PX);
    CloseOnEscape(this);

    auto *splitter = new QSplitter(Qt::Horizontal, this);
    splitter->addWidget(CreateListPane());
    splitter->addWidget(CreateRulePane());
    splitter->setStretchFactor(0, 1);
    splitter->setStretchFactor(1, 2);

    auto *mainLayout = new QVBoxLayout(this);
    mainLayout->addWidget(splitter, 1);
    mainLayout->addLayout(CreateBottomBar());

    // The colors of the menus, the buttons, the list and the reason come from the theme.
    connect(mTheme, &ThemeControl::themeChanged, this, [this] {
        RebuildSwatchMenu(mForegroundButton, /*isForeground=*/true);
        RebuildSwatchMenu(mBackgroundButton, /*isForeground=*/false);
        ShowStyle();
        RefreshProblems();
    });

    RebuildList(-1);
}

QWidget *HighlightRulesEditor::CreateListPane()
{
    mListWidget = new QListWidget(this);
    mListWidget->setSelectionMode(QAbstractItemView::SingleSelection);
    mListWidget->setUniformItemSizes(true);
    mListWidget->setAccessibleName(tr("Rules"));
    connect(mListWidget, &QListWidget::currentRowChanged, this, [this](int) { OnSelectionChanged(); });

    mNewButton = new QPushButton(tr("&New"), this);
    mNewButton->setObjectName(QStringLiteral("highlightRuleNew"));
    mDuplicateButton = new QPushButton(tr("D&uplicate"), this);
    mDeleteButton = new QPushButton(tr("&Delete"), this);
    mDeleteButton->setObjectName(QStringLiteral("highlightRuleDelete"));
    mMoveUpButton = new QPushButton(tr("Move U&p"), this);
    mMoveDownButton = new QPushButton(tr("Move Do&wn"), this);
    connect(mNewButton, &QPushButton::clicked, this, &HighlightRulesEditor::OnNewClicked);
    connect(mDuplicateButton, &QPushButton::clicked, this, &HighlightRulesEditor::OnDuplicateClicked);
    connect(mDeleteButton, &QPushButton::clicked, this, &HighlightRulesEditor::OnDeleteClicked);
    connect(mMoveUpButton, &QPushButton::clicked, this, &HighlightRulesEditor::OnMoveUpClicked);
    connect(mMoveDownButton, &QPushButton::clicked, this, &HighlightRulesEditor::OnMoveDownClicked);

    auto *listButtons = new QHBoxLayout();
    listButtons->addWidget(mNewButton);
    listButtons->addWidget(mDuplicateButton);
    listButtons->addWidget(mDeleteButton);
    listButtons->addStretch();
    listButtons->addWidget(mMoveUpButton);
    listButtons->addWidget(mMoveDownButton);

    auto *leftLayout = new QVBoxLayout();
    leftLayout->addLayout(listButtons);
    leftLayout->addWidget(mListWidget);
    auto *leftPane = new QWidget(this);
    leftPane->setLayout(leftLayout);
    return leftPane;
}

QWidget *HighlightRulesEditor::CreateRulePane()
{
    mNameEdit = new QLineEdit(this);
    mNameEdit->setObjectName(QStringLiteral("highlightRuleName"));
    mEnabledCheck = new QCheckBox(tr("&Enabled"), this);
    mEnabledCheck->setChecked(true);
    connect(mNameEdit, &QLineEdit::textEdited, this, [this](const QString &text) {
        EditRule([&text](loglib::HighlightRule &rule) { rule.name = text.toStdString(); });
    });
    connect(mEnabledCheck, &QCheckBox::toggled, this, [this](bool on) {
        EditRule([on](loglib::HighlightRule &rule) { rule.enabled = on; });
    });
    mFormSlot = new QVBoxLayout();

    auto *nameLayout = new QFormLayout();
    mNameLabel = new QLabel(tr("N&ame:"), this);
    mNameLabel->setBuddy(mNameEdit);
    nameLayout->addRow(mNameLabel, mNameEdit);
    nameLayout->addRow(QString(), mEnabledCheck);

    auto *rightLayout = new QVBoxLayout();
    rightLayout->addLayout(nameLayout);
    rightLayout->addLayout(mFormSlot);
    rightLayout->addWidget(CreateStyleBox());
    rightLayout->addStretch();
    auto *rightPane = new QWidget(this);
    rightPane->setLayout(rightLayout);
    return rightPane;
}

QWidget *HighlightRulesEditor::CreateStyleBox()
{
    mForegroundButton = BuildSwatchButton(/*isForeground=*/true);
    mBackgroundButton = BuildSwatchButton(/*isForeground=*/false);
    mBoldCheck = new QCheckBox(tr("B&old"), this);
    mBoldCheck->setObjectName(QStringLiteral("highlightRuleBold"));
    mItalicCheck = new QCheckBox(tr("&Italic"), this);
    connect(mBoldCheck, &QCheckBox::toggled, this, [this](bool on) {
        EditRule([on](loglib::HighlightRule &rule) { rule.style.bold = on; });
    });
    connect(mItalicCheck, &QCheckBox::toggled, this, [this](bool on) {
        EditRule([on](loglib::HighlightRule &rule) { rule.style.italic = on; });
    });

    const auto labelFor = [this](QWidget *field, const QString &text) {
        auto *label = new QLabel(text, this);
        label->setBuddy(field);
        return label;
    };

    auto *stylePane = new QGroupBox(tr("Rendering"), this);
    auto *layout = new QHBoxLayout(stylePane);
    layout->addWidget(labelFor(mBackgroundButton, tr("&Background:")));
    layout->addWidget(mBackgroundButton);
    mBackgroundButton->setAccessibleName(tr("Background color"));
    layout->addSpacing(FORM_GROUP_SPACING_PX);
    layout->addWidget(labelFor(mForegroundButton, tr("Fore&ground:")));
    layout->addWidget(mForegroundButton);
    mForegroundButton->setAccessibleName(tr("Foreground color"));
    layout->addSpacing(FORM_GROUP_SPACING_PX);
    layout->addWidget(mBoldCheck);
    layout->addWidget(mItalicCheck);
    layout->addStretch();
    return stylePane;
}

QLayout *HighlightRulesEditor::CreateBottomBar()
{
    mStatusLabel = new QLabel(this);
    mStatusLabel->setObjectName(QStringLiteral("highlightRuleStatus"));
    mStatusLabel->setTextFormat(Qt::PlainText);
    mStatusLabel->setWordWrap(true);

    mUndoButton = new QPushButton(tr("Undo Change&s"), this);
    mUndoButton->setObjectName(QStringLiteral("highlightRulesUndo"));
    mUndoButton->setToolTip(tr("Go back to the rules from before you edited them."));
    mCloseButton = new QPushButton(tr("&Close"), this);
    connect(mUndoButton, &QPushButton::clicked, this, &HighlightRulesEditor::OnUndoClicked);
    connect(mCloseButton, &QPushButton::clicked, this, &HighlightRulesEditor::close);

    auto *bottomBar = new QHBoxLayout();
    bottomBar->addWidget(mStatusLabel, 1);
    bottomBar->addWidget(mUndoButton);
    bottomBar->addWidget(mCloseButton);
    return bottomBar;
}

void HighlightRulesEditor::SetModel(const LogModel *model)
{
    if (model == mModel)
    {
        return;
    }
    mModelConnections.Clear();
    delete mForm;
    mForm = nullptr;
    mModel = model;
    if (mModel == nullptr)
    {
        return;
    }

    mForm = new ConditionForm(*mModel, ConditionForm::Use::HighlightRule, this);
    mFormSlot->addWidget(mForm);
    mForm->AlignLabels({mNameLabel});
    mForm->show();
    // The form is new, so it is last in the order of the Tab key. Move it after the box for Enabled.
    const std::array<QWidget *, 7> after = {
        mForm->LastField(),
        mBackgroundButton,
        mForegroundButton,
        mBoldCheck,
        mItalicCheck,
        mUndoButton,
        mCloseButton,
    };
    for (std::size_t i = 1; i < after.size(); ++i)
    {
        setTabOrder(after[i - 1], after[i]);
    }
    connect(mForm, &ConditionForm::changed, this, &HighlightRulesEditor::OnConditionChanged);

    // A column can appear, go away or get another type, which decides whether a rule can be used.
    mModelConnections += connect(mModel, &LogModel::columnsInserted, this, &HighlightRulesEditor::RefreshProblems);
    mModelConnections += connect(mModel, &LogModel::columnsMoved, this, &HighlightRulesEditor::RefreshProblems);
    mModelConnections += connect(mModel, &LogModel::columnsRemoved, this, &HighlightRulesEditor::RefreshProblems);
    mModelConnections += connect(mModel, &LogModel::columnEdited, this, &HighlightRulesEditor::RefreshProblems);
    mModelConnections += connect(mModel, &LogModel::headerDataChanged, this, &HighlightRulesEditor::RefreshProblems);
    mModelConnections += connect(mModel, &LogModel::enumColumnsChanged, this, &HighlightRulesEditor::RefreshProblems);
    mModelConnections += connect(mModel, &LogModel::modelReset, this, &HighlightRulesEditor::RefreshProblems);
    mModelConnections += connect(mModel, &QObject::destroyed, this, [this] { SetModel(nullptr); });

    LoadIntoForm(mCurrentRow);
    RefreshProblems();
}

QToolButton *HighlightRulesEditor::BuildSwatchButton(bool isForeground)
{
    auto *button = new QToolButton(this);
    button->setPopupMode(QToolButton::InstantPopup);
    button->setToolButtonStyle(Qt::ToolButtonIconOnly);
    button->setIconSize(QSize(SwatchIconSizePx() + 4, SwatchIconSizePx() + 4));
    RebuildSwatchMenu(button, isForeground);
    // Replaced by LoadIntoForm.
    button->setIcon(SwatchIcon(0));
    return button;
}

void HighlightRulesEditor::RebuildSwatchMenu(QToolButton *button, bool isForeground)
{
    if (button == nullptr)
    {
        return;
    }
    // A handler of the old menu may still run.
    if (QMenu *old = button->menu())
    {
        button->setMenu(nullptr);
        old->deleteLater();
    }

    auto *menu = new QMenu(button);
    for (std::uint8_t slot = 0; slot <= loglib::HIGHLIGHT_PALETTE_SIZE; ++slot)
    {
        QAction *const action =
            slot == 0 ? menu->addAction(tr("Inherit")) : menu->addAction(SwatchIcon(slot), tr("Slot %1").arg(slot));
        action->setData(slot);
        connect(action, &QAction::triggered, this, [this, button, slot, isForeground] {
            button->setIcon(SwatchIcon(slot));
            EditRule([slot, isForeground](loglib::HighlightRule &rule) {
                (isForeground ? rule.style.foregroundIndex : rule.style.backgroundIndex) = slot;
            });
        });
    }
    button->setMenu(menu);
}

QIcon HighlightRulesEditor::SwatchIcon(std::uint8_t slot) const
{
    if (slot == 0)
    {
        return RenderSwatchIcon(QBrush{}, QBrush(Qt::gray), SwatchIconSizePx(), true);
    }
    const QBrush background = mTheme->Style().HighlightBrushFor(slot, Qt::BackgroundRole);
    const QBrush foreground = mTheme->Style().HighlightBrushFor(slot, Qt::ForegroundRole);
    return RenderSwatchIcon(background, foreground, SwatchIconSizePx(), true);
}

int HighlightRulesEditor::SwatchIconSizePx() const
{
    if (const QStyle *s = style(); s != nullptr)
    {
        const int metric = s->pixelMetric(QStyle::PM_SmallIconSize, nullptr, this);
        if (metric > 0)
        {
            return metric;
        }
    }
    return SWATCH_ICON_FALLBACK_PX;
}

QString HighlightRulesEditor::FormatListLabel(const loglib::HighlightRule &rule) const
{
    QString label = QString::fromStdString(rule.name);
    if (label.isEmpty())
    {
        label = tr("(unnamed)");
    }
    if (!rule.enabled)
    {
        label += tr(" [disabled]");
    }
    if (!InactiveReason(rule).isEmpty())
    {
        label += tr(" [inactive]");
    }
    return label;
}

QIcon HighlightRulesEditor::FormatListIcon(const loglib::HighlightRule &rule) const
{
    const QBrush bg = mTheme->Style().HighlightBrushFor(rule.style.backgroundIndex, Qt::BackgroundRole);
    const QBrush fg = mTheme->Style().HighlightBrushFor(rule.style.foregroundIndex, Qt::ForegroundRole);
    return RenderSwatchIcon(bg, fg, SwatchIconSizePx(), true);
}

void HighlightRulesEditor::ShowRules(
    std::vector<loglib::HighlightRule> rules, std::vector<loglib::HighlightRule> rulesBeforeEditing, int selectedRow
)
{
    mRules = std::move(rules);
    mRulesBeforeEditing = std::move(rulesBeforeEditing);
    RebuildList(std::max(selectedRow, 0));
}

bool HighlightRulesEditor::HasSelection() const noexcept
{
    return mCurrentRow >= 0 && std::cmp_less(mCurrentRow, mRules.size());
}

void HighlightRulesEditor::RebuildList(int selectRow)
{
    const QSignalBlocker block(mListWidget);
    mListWidget->clear();
    for (int row = 0; std::cmp_less(row, mRules.size()); ++row)
    {
        mListWidget->addItem(new QListWidgetItem);
        RefreshListItem(row);
    }
    mCurrentRow = mListWidget->count() == 0 ? -1 : std::clamp(selectRow, 0, mListWidget->count() - 1);
    mListWidget->setCurrentRow(mCurrentRow);
    LoadIntoForm(mCurrentRow);
    UpdateButtons();
    UpdateReason();
}

void HighlightRulesEditor::OnSelectionChanged()
{
    mCurrentRow = mListWidget->currentRow();
    LoadIntoForm(mCurrentRow);
    UpdateButtons();
    UpdateReason();
    emit ruleSelected(mCurrentRow);
}

void HighlightRulesEditor::LoadIntoForm(int row)
{
    mLoading = true;
    const auto guard = qScopeGuard([this] { mLoading = false; });

    const bool hasRule = row >= 0 && std::cmp_less(row, mRules.size());
    const loglib::HighlightRule empty{};
    const loglib::HighlightRule &rule = hasRule ? mRules[static_cast<std::size_t>(row)] : empty;

    // Leave a text that is already right, so that the cursor stays where it is.
    if (const QString name = QString::fromStdString(rule.name); mNameEdit->text() != name)
    {
        mNameEdit->setText(name);
    }
    mEnabledCheck->setChecked(!hasRule || rule.enabled);
    if (mForm != nullptr)
    {
        mForm->SetCondition(rule.condition);
    }
    ShowStyle();
    mBoldCheck->setChecked(rule.style.bold);
    mItalicCheck->setChecked(rule.style.italic);

    UpdateFormEnabled();
}

void HighlightRulesEditor::ShowStyle()
{
    const loglib::HighlightStyle style =
        HasSelection() ? mRules[static_cast<std::size_t>(mCurrentRow)].style : loglib::HighlightStyle{};
    mForegroundButton->setIcon(SwatchIcon(style.foregroundIndex));
    mBackgroundButton->setIcon(SwatchIcon(style.backgroundIndex));
}

void HighlightRulesEditor::UpdateFormEnabled()
{
    const bool haveSelection = HasSelection();
    for (QWidget *w : {
             static_cast<QWidget *>(mNameEdit),
             static_cast<QWidget *>(mEnabledCheck),
             static_cast<QWidget *>(mForm),
             static_cast<QWidget *>(mForegroundButton),
             static_cast<QWidget *>(mBackgroundButton),
             static_cast<QWidget *>(mBoldCheck),
             static_cast<QWidget *>(mItalicCheck),
         })
    {
        if (w != nullptr)
        {
            w->setEnabled(haveSelection);
        }
    }
}

void HighlightRulesEditor::UpdateButtons()
{
    const bool haveSelection = HasSelection();
    mDuplicateButton->setEnabled(haveSelection);
    mDeleteButton->setEnabled(haveSelection);
    mMoveUpButton->setEnabled(haveSelection && mCurrentRow > 0);
    mMoveDownButton->setEnabled(haveSelection && std::cmp_less(mCurrentRow + 1, mRules.size()));
    mUndoButton->setEnabled(mRules != mRulesBeforeEditing);
}

QString HighlightRulesEditor::InactiveReason(const loglib::HighlightRule &rule) const
{
    // Without a log there is nothing to check the rule against.
    return mModel == nullptr
               ? QString()
               : ConditionForm::ProblemOf(rule.condition, mModel->Table(), ConditionForm::Use::HighlightRule);
}

void HighlightRulesEditor::UpdateReason()
{
    // The form also knows what is typed but is no number, which the rule does not hold.
    const QString problem = HasSelection() && mForm != nullptr ? mForm->Problem() : QString();
    mStatusLabel->setText(problem);
    mStatusLabel->setStyleSheet(
        problem.isEmpty() ? QString{}
                          : QStringLiteral("color: %1;").arg(ErrorTextColorHex(palette().color(QPalette::Window)))
    );
}

void HighlightRulesEditor::RefreshProblems()
{
    for (int row = 0; std::cmp_less(row, mRules.size()); ++row)
    {
        RefreshListItem(row);
    }
    UpdateReason();
}

void HighlightRulesEditor::OnConditionChanged()
{
    EditRule([this](loglib::HighlightRule &rule) {
        const std::vector<std::string> keys = rule.condition.columnKeys;
        rule.condition = mForm->Condition();
        // For a column that the user picked, the first key is enough to find it, and then the rule also fits logs in
        // which the column has other keys besides it.
        if (rule.condition.columnKeys != keys && rule.condition.columnKeys.size() > 1)
        {
            rule.condition.columnKeys.resize(1);
        }
    });
    // A field can hold something wrong that leaves the rule as it was.
    UpdateReason();
}

void HighlightRulesEditor::EditRule(const std::function<void(loglib::HighlightRule &)> &change)
{
    if (mLoading || !HasSelection())
    {
        return;
    }
    loglib::HighlightRule &rule = mRules[static_cast<std::size_t>(mCurrentRow)];
    const loglib::HighlightRule before = rule;
    // A rule does not say who chose its name. A name that fits what the rule looks for is taken for an automatic one.
    const bool isAutomatic = rule.name == AutomaticName(rule);
    change(rule);
    if (rule == before)
    {
        return;
    }
    // The user may just be typing a name.
    if (isAutomatic && rule.name == before.name)
    {
        rule.name = AutomaticName(rule);
        mNameEdit->setText(QString::fromStdString(rule.name));
    }
    RefreshListItem(mCurrentRow);
    Publish();
}

void HighlightRulesEditor::Publish()
{
    UpdateButtons();
    UpdateReason();
    emit rulesEdited(mRules);
}

void HighlightRulesEditor::RefreshListItem(int row)
{
    QListWidgetItem *const item = mListWidget->item(row);
    if (item == nullptr || std::cmp_greater_equal(row, mRules.size()))
    {
        return;
    }
    const QSignalBlocker block(mListWidget);
    const loglib::HighlightRule &rule = mRules[static_cast<std::size_t>(row)];
    item->setIcon(FormatListIcon(rule));
    const QString label = FormatListLabel(rule);
    item->setText(label);
    const QString reason = InactiveReason(rule);
    item->setToolTip(reason.isEmpty() ? label : label + QLatin1Char('\n') + reason);
}

void HighlightRulesEditor::RulesRearranged(int selectRow)
{
    RebuildList(selectRow);
    Publish();
    emit ruleSelected(mCurrentRow);
}

void HighlightRulesEditor::OnNewClicked()
{
    loglib::HighlightRule rule;
    rule.enabled = true;
    rule.style.foregroundIndex = UnusedColor(mRules);
    rule.style.backgroundIndex = rule.style.foregroundIndex;
    // Contains with no text highlights nothing until the user types.
    rule.condition.test = loglib::TextCondition{.match = loglib::TextMatch::Contains, .pattern = {}};
    rule.name = AutomaticName(rule);
    if (mModel != nullptr)
    {
        const std::vector<loglib::Column> &columns = mModel->Layout().Columns();
        // One key, as in OnConditionChanged.
        if (!columns.empty() && !columns.front().keys.empty())
        {
            rule.condition.columnKeys = {columns.front().keys.front()};
        }
    }
    mRules.push_back(std::move(rule));
    RulesRearranged(static_cast<int>(mRules.size()) - 1);
}

void HighlightRulesEditor::OnDuplicateClicked()
{
    if (!HasSelection())
    {
        return;
    }
    loglib::HighlightRule copy = mRules[static_cast<std::size_t>(mCurrentRow)];
    copy.name += " (copy)";
    mRules.insert(mRules.begin() + mCurrentRow + 1, std::move(copy));
    RulesRearranged(mCurrentRow + 1);
}

void HighlightRulesEditor::OnDeleteClicked()
{
    if (!HasSelection())
    {
        return;
    }
    mRules.erase(mRules.begin() + mCurrentRow);
    RulesRearranged(mCurrentRow);
}

void HighlightRulesEditor::OnMoveUpClicked()
{
    if (!HasSelection() || mCurrentRow == 0)
    {
        return;
    }
    const auto row = static_cast<std::size_t>(mCurrentRow);
    std::swap(mRules[row], mRules[row - 1]);
    RulesRearranged(mCurrentRow - 1);
}

void HighlightRulesEditor::OnMoveDownClicked()
{
    if (!HasSelection() || std::cmp_greater_equal(mCurrentRow + 1, mRules.size()))
    {
        return;
    }
    const auto row = static_cast<std::size_t>(mCurrentRow);
    std::swap(mRules[row], mRules[row + 1]);
    RulesRearranged(mCurrentRow + 1);
}

void HighlightRulesEditor::OnUndoClicked()
{
    mRules = mRulesBeforeEditing;
    RulesRearranged(mCurrentRow);
}

void HighlightRulesEditor::changeEvent(QEvent *event)
{
    QWidget::changeEvent(event);
    if (event->type() == QEvent::FontChange && mForm != nullptr)
    {
        mForm->AlignLabels({mNameLabel});
    }
}

void HighlightRulesEditor::closeEvent(QCloseEvent *event)
{
    QWidget::closeEvent(event);
    emit closed();
}

} // namespace logapp
