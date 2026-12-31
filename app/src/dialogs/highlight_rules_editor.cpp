#include "dialogs/highlight_rules_editor.hpp"

#include "support/close_on_escape.hpp"
#include "theme/color_math.hpp"
#include "theme/theme_control.hpp"

#include <loglib/config/filter_expression.hpp>
#include <loglib/config/highlight_rule.hpp>
#include <loglib/query/filter_compile.hpp>
#include <loglib/support/theme.hpp>

#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QGridLayout>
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
#include <QStackedWidget>
#include <QStyle>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWidgetAction>

#include <algorithm>
#include <cstdint>
#include <limits>
#include <string>
#include <utility>
#include <variant>

namespace
{

constexpr int SWATCH_ICON_FALLBACK_PX = 16;
constexpr int SWATCH_PAINT_INSET = 1;
constexpr int SWATCH_CORNER_RADIUS = 3;

// Default window size on first open (Qt persists user-resized geometry
// on subsequent shows within the same session).
constexpr int DIALOG_INITIAL_WIDTH_PX = 720;
constexpr int DIALOG_INITIAL_HEIGHT_PX = 480;

// Six fractional digits on the Number pane's spin boxes; wider than any
// realistic latency / count / ratio the user would type into a rule.
constexpr int NUMBER_SPIN_DECIMALS = 6;

// Horizontal breathing room between adjacent form groups (Min/Max spin
// pair on the Number pane; Background/Foreground swatch triad on the
// Rendering pane). Reused so the two panes stay visually aligned.
constexpr int FORM_GROUP_SPACING_PX = 12;

/// The kind of a rule's condition, in the order of the combo and of the match panes.
enum class RuleKind
{
    Text,
    Time,
    Enumeration,
    Number,
    Boolean,
};

/// Combo labels; index matches `RuleKind`. Time / Enumeration render on read-only panes in v1.
constexpr std::array<const char *, 5> TYPE_LABELS = {"Text (string)", "Time", "Enumeration", "Number", "Boolean"};

/// Combo labels; index matches `TextMatch`.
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

[[nodiscard]] RuleKind KindOf(const loglib::FilterCondition &condition)
{
    if (std::holds_alternative<loglib::TimeCondition>(condition.test))
    {
        return RuleKind::Time;
    }
    if (std::holds_alternative<loglib::EnumerationCondition>(condition.test))
    {
        return RuleKind::Enumeration;
    }
    if (std::holds_alternative<loglib::NumberCondition>(condition.test))
    {
        return RuleKind::Number;
    }
    if (std::holds_alternative<loglib::BooleanCondition>(condition.test))
    {
        return RuleKind::Boolean;
    }
    return RuleKind::Text;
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

HighlightRulesEditor::HighlightRulesEditor(
    std::vector<loglib::Column> columns, const ThemeControl &theme, QWidget *parent
)
    : QWidget(parent, Qt::Window), mColumns(std::move(columns)), mTheme(&theme)
{
    setWindowTitle(tr("Highlight Rules"));
    setAttribute(Qt::WA_DeleteOnClose, false);
    resize(DIALOG_INITIAL_WIDTH_PX, DIALOG_INITIAL_HEIGHT_PX);
    logapp::CloseOnEscape(this);

    // -- List side ---------------------------------------------------------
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

    // -- Form side ---------------------------------------------------------
    mNameEdit = new QLineEdit(this);
    mNameEdit->setObjectName(QStringLiteral("highlightRuleName"));
    mEnabledCheck = new QCheckBox(tr("&Enabled"), this);
    mEnabledCheck->setChecked(true);
    mColumnCombo = new QComboBox(this);
    mColumnCombo->setObjectName(QStringLiteral("highlightRuleColumn"));
    mTypeCombo = new QComboBox(this);
    mTypeCombo->setObjectName(QStringLiteral("highlightRuleType"));
    for (const char *label : TYPE_LABELS)
    {
        mTypeCombo->addItem(QString::fromLatin1(label));
    }
    connect(mNameEdit, &QLineEdit::textEdited, this, [this](const QString &text) {
        EditRule([&text](loglib::HighlightRule &rule) { rule.name = text.toStdString(); });
    });
    connect(mEnabledCheck, &QCheckBox::toggled, this, [this](bool on) {
        EditRule([on](loglib::HighlightRule &rule) { rule.enabled = on; });
    });
    connect(mColumnCombo, &QComboBox::currentIndexChanged, this, [this] {
        const QStringList keys = mColumnCombo->currentData().toStringList();
        EditRule([&keys](loglib::HighlightRule &rule) {
            rule.condition.columnKeys.clear();
            for (const QString &key : keys)
            {
                rule.condition.columnKeys.push_back(key.toStdString());
            }
        });
    });
    connect(mTypeCombo, &QComboBox::currentIndexChanged, this, &HighlightRulesEditor::OnTypeChanged);

    // String pane
    mStringMatchCombo = new QComboBox(this);
    mStringMatchCombo->setObjectName(QStringLiteral("highlightRuleMatch"));
    for (const char *label : STRING_MATCH_LABELS)
    {
        mStringMatchCombo->addItem(QString::fromLatin1(label));
    }
    mStringNeedleEdit = new QLineEdit(this);
    mStringNeedleEdit->setObjectName(QStringLiteral("highlightRuleText"));
    mStringNeedleEdit->setAccessibleName(tr("Text to match"));
    mStringNeedleEdit->setPlaceholderText(tr("Text to find"));
    connect(mStringMatchCombo, &QComboBox::currentIndexChanged, this, [this](int match) {
        EditRule([match](loglib::HighlightRule &rule) {
            if (auto *const text = std::get_if<loglib::TextCondition>(&rule.condition.test))
            {
                text->match = static_cast<loglib::TextMatch>(match);
            }
        });
    });
    connect(mStringNeedleEdit, &QLineEdit::textEdited, this, [this](const QString &pattern) {
        EditRule([&pattern](loglib::HighlightRule &rule) {
            if (auto *const text = std::get_if<loglib::TextCondition>(&rule.condition.test))
            {
                text->pattern = pattern.toStdString();
            }
        });
    });

    auto *stringPane = new QWidget(this);
    {
        auto *layout = new QHBoxLayout(stringPane);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->addWidget(mStringMatchCombo);
        layout->addWidget(mStringNeedleEdit, 1);
    }

    // Number pane
    mNumberMinEnabled = new QCheckBox(tr("&Min"), this);
    mNumberMinEnabled->setObjectName(QStringLiteral("highlightRuleMinSet"));
    mNumberMinValue = new QDoubleSpinBox(this);
    mNumberMinValue->setObjectName(QStringLiteral("highlightRuleMin"));
    mNumberMinValue->setAccessibleName(tr("Minimum value"));
    mNumberMinValue->setRange(std::numeric_limits<double>::lowest(), std::numeric_limits<double>::max());
    mNumberMinValue->setDecimals(NUMBER_SPIN_DECIMALS);
    // Scale the arrow-key step by the value's magnitude; the
    // default step of 1.0 is unusable across the full double range.
    mNumberMinValue->setStepType(QDoubleSpinBox::AdaptiveDecimalStepType);
    mNumberMaxEnabled = new QCheckBox(tr("Ma&x"), this);
    mNumberMaxEnabled->setObjectName(QStringLiteral("highlightRuleMaxSet"));
    mNumberMaxValue = new QDoubleSpinBox(this);
    mNumberMaxValue->setObjectName(QStringLiteral("highlightRuleMax"));
    mNumberMaxValue->setAccessibleName(tr("Maximum value"));
    mNumberMaxValue->setRange(std::numeric_limits<double>::lowest(), std::numeric_limits<double>::max());
    mNumberMaxValue->setDecimals(NUMBER_SPIN_DECIMALS);
    mNumberMaxValue->setStepType(QDoubleSpinBox::AdaptiveDecimalStepType);
    // Writes one bound of a number condition and leaves the other one as it is.
    const auto editBound =
        [this](
            std::optional<double> loglib::NumberCondition::*bound, const QCheckBox *enabled, const QDoubleSpinBox *value
        ) {
            EditRule([bound, enabled, value](loglib::HighlightRule &rule) {
                if (auto *const number = std::get_if<loglib::NumberCondition>(&rule.condition.test))
                {
                    number->*bound = enabled->isChecked() ? std::optional(value->value()) : std::nullopt;
                }
            });
        };
    connect(mNumberMinEnabled, &QCheckBox::toggled, this, [this, editBound](bool on) {
        mNumberMinValue->setEnabled(on);
        editBound(&loglib::NumberCondition::min, mNumberMinEnabled, mNumberMinValue);
    });
    connect(mNumberMinValue, &QDoubleSpinBox::valueChanged, this, [this, editBound] {
        editBound(&loglib::NumberCondition::min, mNumberMinEnabled, mNumberMinValue);
    });
    connect(mNumberMaxEnabled, &QCheckBox::toggled, this, [this, editBound](bool on) {
        mNumberMaxValue->setEnabled(on);
        editBound(&loglib::NumberCondition::max, mNumberMaxEnabled, mNumberMaxValue);
    });
    connect(mNumberMaxValue, &QDoubleSpinBox::valueChanged, this, [this, editBound] {
        editBound(&loglib::NumberCondition::max, mNumberMaxEnabled, mNumberMaxValue);
    });

    auto *numberPane = new QWidget(this);
    {
        auto *layout = new QHBoxLayout(numberPane);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->addWidget(mNumberMinEnabled);
        layout->addWidget(mNumberMinValue, 1);
        layout->addSpacing(FORM_GROUP_SPACING_PX);
        layout->addWidget(mNumberMaxEnabled);
        layout->addWidget(mNumberMaxValue, 1);
    }

    // Boolean pane
    mBoolIncludeTrue = new QCheckBox(tr("t&rue"), this);
    mBoolIncludeTrue->setObjectName(QStringLiteral("highlightRuleTrue"));
    mBoolIncludeFalse = new QCheckBox(tr("&false"), this);
    mBoolIncludeFalse->setObjectName(QStringLiteral("highlightRuleFalse"));
    const auto editBoolean = [this](bool loglib::BooleanCondition::*value, bool on) {
        EditRule([value, on](loglib::HighlightRule &rule) {
            if (auto *const boolean = std::get_if<loglib::BooleanCondition>(&rule.condition.test))
            {
                boolean->*value = on;
            }
        });
    };
    connect(mBoolIncludeTrue, &QCheckBox::toggled, this, [editBoolean](bool on) {
        editBoolean(&loglib::BooleanCondition::includeTrue, on);
    });
    connect(mBoolIncludeFalse, &QCheckBox::toggled, this, [editBoolean](bool on) {
        editBoolean(&loglib::BooleanCondition::includeFalse, on);
    });

    auto *boolPane = new QWidget(this);
    {
        auto *layout = new QHBoxLayout(boolPane);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->addWidget(mBoolIncludeTrue);
        layout->addWidget(mBoolIncludeFalse);
        layout->addStretch();
    }

    // Read-only panes for Time / Enumeration. Two *separate*
    // widgets even though the message is identical: a
    // `QStackedWidget` only holds each `QWidget` in one slot at a
    // time, so sharing a pointer between two slots silently
    // shifts every `RuleKind` index past `Time` off by
    // one.
    auto buildReadOnlyPane = [this]() -> QWidget * {
        auto *pane = new QWidget(this);
        auto *layout = new QVBoxLayout(pane);
        layout->setContentsMargins(0, 0, 0, 0);
        auto *label = new QLabel(
            tr("This rule type isn't editable from the GUI in this version.\n"
               "Time and Enumeration rules still match at runtime; edit their\n"
               "match parameters by hand in the configuration file."),
            pane
        );
        label->setWordWrap(true);
        layout->addWidget(label);
        return pane;
    };
    auto *timeReadOnlyPane = buildReadOnlyPane();
    auto *enumReadOnlyPane = buildReadOnlyPane();

    mMatchStack = new QStackedWidget(this);
    // Order MUST match `RuleKind`:
    //   0=Text, 1=Time, 2=Enumeration, 3=Number, 4=Boolean.
    mMatchStack->insertWidget(0, stringPane);
    mMatchStack->insertWidget(1, timeReadOnlyPane);
    mMatchStack->insertWidget(2, enumReadOnlyPane);
    mMatchStack->insertWidget(3, numberPane);
    mMatchStack->insertWidget(4, boolPane);
    auto *const matchLabel = new QLabel(tr("Matc&h:"), this); // codespell:ignore
    // The stack is as high as its highest page, unless the pages that do not show say that they need nothing.
    const auto fitToPage = [this, matchLabel](int shown) {
        for (int index = 0; index < mMatchStack->count(); ++index)
        {
            const QSizePolicy::Policy policy = index == shown ? QSizePolicy::Preferred : QSizePolicy::Ignored;
            mMatchStack->widget(index)->setSizePolicy(policy, policy);
        }
        mMatchStack->updateGeometry();
        // The access key of the label leads to the first field of the page. A page without fields has none.
        const std::array<QWidget *, TYPE_LABELS.size()> firstFields = {
            mStringMatchCombo,
            nullptr,
            nullptr,
            mNumberMinEnabled,
            mBoolIncludeTrue,
        };
        matchLabel->setBuddy(shown >= 0 ? firstFields.at(static_cast<std::size_t>(shown)) : nullptr);
    };
    connect(mMatchStack, &QStackedWidget::currentChanged, this, fitToPage);
    fitToPage(mMatchStack->currentIndex());

    // Style pickers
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
    {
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
    }

    // Form layout
    auto *formGrid = new QGridLayout();
    int row = 0;
    formGrid->addWidget(labelFor(mNameEdit, tr("N&ame:")), row, 0);
    formGrid->addWidget(mNameEdit, row++, 1);
    formGrid->addWidget(mEnabledCheck, row++, 1);
    formGrid->addWidget(labelFor(mColumnCombo, tr("Co&lumn:")), row, 0);
    formGrid->addWidget(mColumnCombo, row++, 1);
    formGrid->addWidget(labelFor(mTypeCombo, tr("Match &type:")), row, 0);
    formGrid->addWidget(mTypeCombo, row++, 1);
    formGrid->addWidget(matchLabel, row, 0);
    formGrid->addWidget(mMatchStack, row++, 1);
    formGrid->addWidget(stylePane, row++, 0, 1, 2);
    formGrid->setColumnStretch(1, 1);

    auto *rightLayout = new QVBoxLayout();
    rightLayout->addLayout(formGrid);
    rightLayout->addStretch();
    auto *rightPane = new QWidget(this);
    rightPane->setLayout(rightLayout);

    auto *splitter = new QSplitter(Qt::Horizontal, this);
    splitter->addWidget(leftPane);
    splitter->addWidget(rightPane);
    splitter->setStretchFactor(0, 1);
    splitter->setStretchFactor(1, 2);

    // -- Bottom bar --------------------------------------------------------
    mStatusLabel = new QLabel(this);
    mStatusLabel->setObjectName(QStringLiteral("highlightRuleStatus"));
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

    auto *mainLayout = new QVBoxLayout(this);
    mainLayout->addWidget(splitter, 1);
    mainLayout->addLayout(bottomBar);

    // The colors of the menus, the form and the list come from the theme.
    connect(mTheme, &ThemeControl::themeChanged, this, [this] {
        RebuildSwatchMenu(mForegroundButton, /*isForeground=*/true);
        RebuildSwatchMenu(mBackgroundButton, /*isForeground=*/false);
        LoadIntoForm(mCurrentRow);
        for (std::size_t i = 0; i < mRules.size(); ++i)
        {
            RefreshListItem(static_cast<int>(i));
        }
    });

    RepopulateColumnCombo();
    RebuildList(-1);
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

int HighlightRulesEditor::ResolveColumnIndex(const loglib::HighlightRule &rule) const
{
    if (rule.condition.columnKeys.empty())
    {
        return -1;
    }
    for (std::size_t i = 0; i < mColumns.size(); ++i)
    {
        const auto &keys = mColumns[i].keys;
        const bool allPresent = std::ranges::all_of(rule.condition.columnKeys, [&keys](const std::string &k) {
            return std::ranges::find(keys, k) != keys.end();
        });
        if (allPresent)
        {
            return static_cast<int>(i);
        }
    }
    return -1;
}

void HighlightRulesEditor::RepopulateColumnCombo()
{
    if (mColumnCombo == nullptr)
    {
        return;
    }
    const QSignalBlocker block(mColumnCombo);
    mColumnCombo->clear();
    mColumnCombo->addItem(tr("(none)"), QVariant::fromValue(QStringList{}));
    // Tooltip on the "(none)" slot: catches the misclick before
    // the "(inactive)" list badge flags it post-hoc.
    mColumnCombo->setItemData(
        0, tr("Rules without a column can't match anything. Pick a column to activate this rule."), Qt::ToolTipRole
    );
    for (const auto &col : mColumns)
    {
        // Store only the *primary* key, not the full alias list.
        // `ResolveColumnByKeys` uses subset-match semantics, so
        // persisting a single key keeps the rule portable across
        // sources that share the primary key but emit different
        // alias sets.
        QStringList keys;
        if (!col.keys.empty())
        {
            keys.push_back(QString::fromStdString(col.keys.front()));
        }
        mColumnCombo->addItem(QString::fromStdString(col.header), QVariant::fromValue(keys));
    }
}

void HighlightRulesEditor::SetColumns(std::vector<loglib::Column> columns)
{
    mColumns = std::move(columns);
    RepopulateColumnCombo();
    RebuildList(mCurrentRow);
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

void HighlightRulesEditor::SelectColumn(const std::vector<std::string> &keys)
{
    // Entry 0 means no column, and one entry follows for each column. Anything after them is left from another rule.
    const int known = static_cast<int>(mColumns.size()) + 1;
    while (mColumnCombo->count() > known)
    {
        mColumnCombo->removeItem(mColumnCombo->count() - 1);
    }
    loglib::HighlightRule rule;
    rule.condition.columnKeys = keys;
    const int column = ResolveColumnIndex(rule);
    if (column >= 0 || keys.empty())
    {
        mColumnCombo->setCurrentIndex(column + 1);
        return;
    }
    QStringList stored;
    for (const std::string &key : keys)
    {
        stored.push_back(QString::fromStdString(key));
    }
    mColumnCombo->addItem(tr("%1 (not in this log)").arg(stored.join(QStringLiteral(", "))), stored);
    mColumnCombo->setCurrentIndex(known);
}

void HighlightRulesEditor::LoadCondition(const loglib::FilterCondition &condition)
{
    // The fields of the other kinds are emptied, so that a change of the kind does not take values of another rule.
    const auto *const text = std::get_if<loglib::TextCondition>(&condition.test);
    const auto *const number = std::get_if<loglib::NumberCondition>(&condition.test);
    const auto *const boolean = std::get_if<loglib::BooleanCondition>(&condition.test);

    mStringMatchCombo->setCurrentIndex(static_cast<int>(text != nullptr ? text->match : loglib::TextMatch::Contains));
    const QString needle = text != nullptr ? QString::fromStdString(text->pattern) : QString();
    // Setting a text moves the cursor to its end, so leave a text that is already right.
    if (mStringNeedleEdit->text() != needle)
    {
        mStringNeedleEdit->setText(needle);
    }

    const bool hasMin = number != nullptr && number->min.has_value();
    const bool hasMax = number != nullptr && number->max.has_value();
    mNumberMinEnabled->setChecked(hasMin);
    mNumberMinValue->setEnabled(hasMin);
    mNumberMinValue->setValue(hasMin ? *number->min : 0.0);
    mNumberMaxEnabled->setChecked(hasMax);
    mNumberMaxValue->setEnabled(hasMax);
    mNumberMaxValue->setValue(hasMax ? *number->max : 0.0);

    mBoolIncludeTrue->setChecked(boolean != nullptr && boolean->includeTrue);
    mBoolIncludeFalse->setChecked(boolean != nullptr && boolean->includeFalse);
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
    SelectColumn(rule.condition.columnKeys);

    const int kind = static_cast<int>(KindOf(rule.condition));
    mTypeCombo->setCurrentIndex(kind);
    mMatchStack->setCurrentIndex(kind);
    LoadCondition(rule.condition);

    mForegroundButton->setIcon(SwatchIcon(rule.style.foregroundIndex));
    mBackgroundButton->setIcon(SwatchIcon(rule.style.backgroundIndex));
    mBoldCheck->setChecked(rule.style.bold);
    mItalicCheck->setChecked(rule.style.italic);

    UpdateFormEnabled();
}

void HighlightRulesEditor::UpdateFormEnabled()
{
    const bool haveSelection = HasSelection();
    for (QWidget *w :
         {static_cast<QWidget *>(mNameEdit),
          static_cast<QWidget *>(mEnabledCheck),
          static_cast<QWidget *>(mColumnCombo),
          static_cast<QWidget *>(mTypeCombo),
          static_cast<QWidget *>(mForegroundButton),
          static_cast<QWidget *>(mBackgroundButton),
          static_cast<QWidget *>(mBoldCheck),
          static_cast<QWidget *>(mItalicCheck),
          static_cast<QWidget *>(mMatchStack)})
    {
        w->setEnabled(haveSelection);
    }
    // The pages for times and lists of values only say where to edit them.
    const auto kind = static_cast<RuleKind>(mMatchStack->currentIndex());
    if (kind == RuleKind::Time || kind == RuleKind::Enumeration)
    {
        mMatchStack->setEnabled(false);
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
    if (rule.condition.columnKeys.empty())
    {
        return tr("Pick a column to match against.");
    }
    if (ResolveColumnIndex(rule) < 0)
    {
        return tr("The column \"%1\" is not in this log.")
            .arg(QString::fromStdString(rule.condition.columnKeys.front()));
    }
    if (const auto *text = std::get_if<loglib::TextCondition>(&rule.condition.test))
    {
        // An exact match with no text finds the empty cells.
        if (text->pattern.empty() && text->match != loglib::TextMatch::Exactly)
        {
            return tr("Enter the text to find.");
        }
        const std::vector<std::string> problems = loglib::FindFilterPatternProblems(loglib::MakeLeaf(rule.condition));
        if (!problems.empty())
        {
            return QString::fromStdString(problems.front());
        }
    }
    else if (const auto *number = std::get_if<loglib::NumberCondition>(&rule.condition.test))
    {
        if (!number->min.has_value() && !number->max.has_value())
        {
            return tr("Set a minimum or maximum value.");
        }
    }
    else if (const auto *boolean = std::get_if<loglib::BooleanCondition>(&rule.condition.test))
    {
        if (!boolean->includeTrue && !boolean->includeFalse)
        {
            return tr("Tick at least one of true / false.");
        }
    }
    else if (const auto *time = std::get_if<loglib::TimeCondition>(&rule.condition.test))
    {
        if (!time->begin.has_value() && !time->end.has_value())
        {
            return tr("Time rules need a begin or end bound, which you can set in the configuration file.");
        }
    }
    else if (
        const auto *selection = std::get_if<loglib::EnumerationCondition>(&rule.condition.test);
        selection != nullptr && selection->values.empty()
    )
    {
        return tr("Enumeration rules need at least one value, which you can set in the configuration file.");
    }
    return {};
}

void HighlightRulesEditor::UpdateReason()
{
    QString message;
    bool isProblem = false;
    if (HasSelection())
    {
        const loglib::HighlightRule &rule = mRules[static_cast<std::size_t>(mCurrentRow)];
        message = InactiveReason(rule);
        isProblem = !message.isEmpty();
        const auto *const text = std::get_if<loglib::TextCondition>(&rule.condition.test);
        if (!isProblem && text != nullptr && text->pattern.empty())
        {
            message = tr("Highlights empty cells.");
        }
    }
    mStatusLabel->setText(message);
    mStatusLabel->setStyleSheet(
        isProblem ? QStringLiteral("color: %1;").arg(logapp::ErrorTextColorHex(palette().color(QPalette::Window)))
                  : QString{}
    );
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

void HighlightRulesEditor::OnTypeChanged()
{
    const int index = mTypeCombo->currentIndex();
    if (mLoading)
    {
        return;
    }
    mMatchStack->setCurrentIndex(index);
    UpdateFormEnabled();
    EditRule([this, index](loglib::HighlightRule &rule) {
        const auto bound = [](const QCheckBox *enabled, const QDoubleSpinBox *value) {
            return enabled->isChecked() ? std::optional(value->value()) : std::nullopt;
        };
        switch (static_cast<RuleKind>(index))
        {
        case RuleKind::Text:
            rule.condition.test = loglib::TextCondition{
                .match = static_cast<loglib::TextMatch>(mStringMatchCombo->currentIndex()),
                .pattern = mStringNeedleEdit->text().toStdString(),
            };
            break;
        case RuleKind::Number:
            rule.condition.test = loglib::NumberCondition{
                .min = bound(mNumberMinEnabled, mNumberMinValue),
                .max = bound(mNumberMaxEnabled, mNumberMaxValue),
            };
            break;
        case RuleKind::Boolean:
            rule.condition.test = loglib::BooleanCondition{
                .includeTrue = mBoolIncludeTrue->isChecked(),
                .includeFalse = mBoolIncludeFalse->isChecked(),
            };
            break;
        case RuleKind::Time:
            rule.condition.test = loglib::TimeCondition{};
            break;
        case RuleKind::Enumeration:
            rule.condition.test = loglib::EnumerationCondition{};
            break;
        }
    });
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
    rule.condition.test = loglib::TextCondition{.match = loglib::TextMatch::Contains};
    rule.name = AutomaticName(rule);
    if (!mColumns.empty() && !mColumns[0].keys.empty())
    {
        // One key, as in RepopulateColumnCombo.
        rule.condition.columnKeys = {mColumns[0].keys.front()};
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

void HighlightRulesEditor::closeEvent(QCloseEvent *event)
{
    QWidget::closeEvent(event);
    emit closed();
}
