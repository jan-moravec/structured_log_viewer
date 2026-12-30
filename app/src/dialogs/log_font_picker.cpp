#include "dialogs/log_font_picker.hpp"

#include "settings/app_settings.hpp"
#include "theme/log_font.hpp"
#include "theme/theme_control.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QFont>
#include <QFontDatabase>
#include <QFontMetricsF>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QSignalBlocker>
#include <QSizePolicy>
#include <QSpinBox>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <functional>
#include <utility>

namespace
{

constexpr int KIND_ROLE = Qt::UserRole;
constexpr int FAMILY_ROLE = Qt::UserRole + 1;

/** The step below the smallest size stands for the automatic one. */
constexpr int AUTOMATIC_STEP = AppSettings::LOWEST_LOG_FONT_SIZE - 1;

/** The list can be wider than the box, so a long name does not make the dialog wider. */
constexpr int VISIBLE_LETTERS = 24;

/** A list that calls a function before the user can see or change its entries. */
class LazyComboBox : public QComboBox
{
public:
    LazyComboBox(std::function<void()> fill, QWidget *parent)
        : QComboBox(parent), mFill(std::move(fill))
    {
    }

    void showPopup() override
    {
        mFill();
        QComboBox::showPopup();
    }

protected:
    void keyPressEvent(QKeyEvent *event) override
    {
        mFill();
        QComboBox::keyPressEvent(event);
    }

    void wheelEvent(QWheelEvent *event) override
    {
        mFill();
        QComboBox::wheelEvent(event);
    }

private:
    std::function<void()> mFill;
};

/** Qt does not know it of every fixed-width font, so this also measures the letters. */
bool IsFixedWidth(const QString &family)
{
    if (QFontDatabase::isFixedPitch(family))
    {
        return true;
    }
    const QFontMetricsF metrics{QFont(family)};
    return qFuzzyCompare(metrics.horizontalAdvance(QLatin1Char('i')), metrics.horizontalAdvance(QLatin1Char('W')));
}

} // namespace

LogFontPicker::LogFontPicker(const ThemeControl *theme, QWidget *parent)
    : QWidget(parent), mTheme(theme)
{
    mFontCombo = new LazyComboBox([this] { FindFonts(); }, this);
    mFontCombo->setObjectName(QStringLiteral("logFontCombo"));
    mFontCombo->setToolTip(
        tr("Font of the log table, of the values in Record Details, and of the fields for expressions and queries. "
           "Menus and dialogs keep the font of the system.")
    );
    mFontCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    mFontCombo->setMinimumContentsLength(VISIBLE_LETTERS);
    mFontCombo->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);

    mSizeSpin = new QSpinBox(this);
    mSizeSpin->setObjectName(QStringLiteral("logFontSizeSpin"));
    mSizeSpin->setRange(AUTOMATIC_STEP, AppSettings::HIGHEST_LOG_FONT_SIZE);
    mSizeSpin->setSpecialValueText(tr("Automatic"));
    mSizeSpin->setSuffix(tr(" pt"));
    mSizeSpin->setToolTip(tr("Size of the log text. Automatic uses the size of the menus."));

    mShowAllCheck = new QCheckBox(tr("Show &all fonts"), this);
    mShowAllCheck->setObjectName(QStringLiteral("logFontShowAllCheck"));
    mShowAllCheck->setToolTip(tr("Also list fonts in which the letters are not equally wide."));

    // Letters and digits that look alike in many fonts.
    mSample = new QLabel(QStringLiteral("2026-01-01 01:00:05.000  db-01l lost (O0 l1I)"), this);
    mSample->setObjectName(QStringLiteral("logFontSample"));
    mSample->setTextFormat(Qt::PlainText);
    // A large font cuts the line off instead of making the dialog wider.
    mSample->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);

    auto *const fontLabel = new QLabel(tr("&Log font:"), this);
    fontLabel->setBuddy(mFontCombo);
    auto *const sizeLabel = new QLabel(tr("Si&ze:"), this);
    sizeLabel->setBuddy(mSizeSpin);

    auto *const row = new QHBoxLayout();
    row->addWidget(mFontCombo, 1);
    row->addWidget(sizeLabel);
    row->addWidget(mSizeSpin);
    auto *const layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(fontLabel);
    layout->addLayout(row);
    layout->addWidget(mShowAllCheck);
    layout->addWidget(mSample);

    connect(mFontCombo, &QComboBox::activated, this, [this](int index) {
        LogFontChoice choice = mChoice;
        choice.kind = static_cast<LogFontKind>(mFontCombo->itemData(index, KIND_ROLE).toInt());
        choice.family = mFontCombo->itemData(index, FAMILY_ROLE).toString();
        Choose(choice);
    });
    connect(mSizeSpin, &QSpinBox::valueChanged, this, [this](int size) {
        LogFontChoice choice = mChoice;
        choice.pointSize = size == AUTOMATIC_STEP ? 0 : size;
        Choose(choice);
    });
    connect(mShowAllCheck, &QCheckBox::toggled, this, [this] {
        FindFonts();
        FillList();
    });
    if (mTheme != nullptr)
    {
        // The first entry names the font of the theme.
        connect(mTheme, &ThemeControl::themeChanged, this, &LogFontPicker::FillList);
        connect(mTheme, &ThemeControl::logFontChanged, this, &LogFontPicker::ShowSample);
    }
    FillList();
    ShowSample();
}

void LogFontPicker::SetChoice(const LogFontChoice &choice)
{
    mChoice = choice;
    const QSignalBlocker blocker(mSizeSpin);
    mSizeSpin->setValue(choice.pointSize == 0 ? AUTOMATIC_STEP : choice.pointSize);
    FillList();
}

void LogFontPicker::FindFonts()
{
    if (!mAllFonts.isEmpty())
    {
        return;
    }
    const QString included = log_font::IncludedFamily();
    for (const QString &family : QFontDatabase::families(QFontDatabase::Latin))
    {
        if (QFontDatabase::isPrivateFamily(family))
        {
            continue;
        }
        mAllFonts.append(family);
        if (family == included || IsFixedWidth(family))
        {
            mFixedWidthFonts.append(family);
        }
    }
    FillList();
}

void LogFontPicker::FillList()
{
    const QSignalBlocker blocker(mFontCombo);
    mFontCombo->clear();
    const auto add = [this](const QString &label, LogFontKind kind, const QString &family = QString()) {
        mFontCombo->addItem(label, static_cast<int>(kind));
        mFontCombo->setItemData(mFontCombo->count() - 1, family, FAMILY_ROLE);
        if (kind == mChoice.kind && family == mChoice.family)
        {
            mFontCombo->setCurrentIndex(mFontCombo->count() - 1);
        }
    };

    const QString themeFamily = mTheme != nullptr ? log_font::FamilyOf(mTheme->Active()) : QString();
    add(themeFamily.isEmpty() ? tr("Default (%1)").arg(log_font::IncludedFamily())
                              : tr("Default (%1, from the theme)").arg(themeFamily),
        LogFontKind::Default);
    add(tr("Same as Menus"), LogFontKind::Interface);

    const QStringList &families = mShowAllCheck->isChecked() ? mAllFonts : mFixedWidthFonts;
    // The chosen font is listed even if it would not be offered.
    if (mChoice.kind == LogFontKind::Custom && !families.contains(mChoice.family))
    {
        add(log_font::IsInstalled(mChoice.family) ? mChoice.family : tr("%1 (not installed)").arg(mChoice.family),
            LogFontKind::Custom,
            mChoice.family);
    }
    for (const QString &family : families)
    {
        add(family, LogFontKind::Custom, family);
    }
}

void LogFontPicker::ShowSample()
{
    if (mTheme != nullptr)
    {
        mSample->setFont(mTheme->LogFont());
    }
}

void LogFontPicker::Choose(const LogFontChoice &choice)
{
    if (choice == mChoice)
    {
        return;
    }
    mChoice = choice;
    emit chosen(choice);
}
