#include "dialogs/theme_fields.hpp"

#include "support/user_prompts.hpp"
#include "theme/theme_control.hpp"

#include <loglib/support/theme.hpp>

#include <QComboBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <QStringList>
#include <QTimer>
#include <QVBoxLayout>
#include <QVariant>

#include <exception>

namespace logapp
{

namespace
{
constexpr int STATUS_CLEAR_MS = 5000;
} // namespace

ThemeFields::ThemeFields(ThemeControl &theme, UserPrompts &prompts, QWidget *parent)
    : QWidget(parent), mTheme(theme), mPrompts(prompts)
{
    mCombo = new QComboBox(this);
    mCombo->setObjectName(QStringLiteral("themeCombo"));
    mCombo->setToolTip(
        tr("The colors and icons of the program. Auto is light or dark like the system. A theme in your themes "
           "folder replaces a built-in one with the same name.")
    );
    auto *const label = new QLabel(tr("&Theme:"), this);
    label->setBuddy(mCombo);

    mPreview = new QLabel(this);
    mPreview->setObjectName(QStringLiteral("themeDescription"));
    mPreview->setTextInteractionFlags(Qt::TextSelectableByMouse);
    mPreview->setWordWrap(true);

    auto *const openButton = new QPushButton(tr("Open Themes &Folder"), this);
    openButton->setObjectName(QStringLiteral("openThemesFolderButton"));
    openButton->setToolTip(tr("Show your themes folder in the file manager."));
    connect(openButton, &QPushButton::clicked, this, &ThemeFields::OpenFolder);

    auto *const duplicateButton = new QPushButton(tr("D&uplicate Active Theme"), this);
    duplicateButton->setObjectName(QStringLiteral("duplicateThemeButton"));
    duplicateButton->setToolTip(
        tr("Save a copy of the theme in your themes folder and show the folder, so that you can edit the copy.")
    );
    connect(duplicateButton, &QPushButton::clicked, this, &ThemeFields::DuplicateActive);

    auto *const reloadButton = new QPushButton(tr("&Reload Themes"), this);
    reloadButton->setObjectName(QStringLiteral("reloadThemesButton"));
    reloadButton->setToolTip(
        tr("Read the theme files again and apply the active theme. Use this after you edited a theme file.")
    );
    connect(reloadButton, &QPushButton::clicked, this, &ThemeFields::Reload);

    mStatus = new QLabel(this);
    mStatus->setObjectName(QStringLiteral("themeStatus"));
    mStatus->setWordWrap(true);
    mStatusTimer = new QTimer(this);
    mStatusTimer->setSingleShot(true);
    connect(mStatusTimer, &QTimer::timeout, this, [this] { ShowStatus(QString()); });

    auto *const buttons = new QHBoxLayout();
    buttons->addWidget(openButton);
    buttons->addWidget(duplicateButton);
    buttons->addWidget(reloadButton);
    auto *const layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(label);
    layout->addWidget(mCombo);
    layout->addWidget(mPreview);
    layout->addLayout(buttons);
    layout->addWidget(mStatus);

    // Not currentIndexChanged, which would apply every theme that the arrow keys pass.
    connect(mCombo, &QComboBox::activated, this, [this](int index) {
        if (index < 0)
        {
            return;
        }
        emit chosen(mCombo->itemData(index).toString());
        RefreshPreview();
    });
    // The theme also changes without this widget, for example with the light or dark mode of the system.
    connect(&mTheme, &ThemeControl::themeChanged, this, [this] {
        RepopulateCombo();
        RefreshPreview();
    });
}

void ThemeFields::Refresh()
{
    RepopulateCombo();
    RefreshPreview();
    ShowStatus(QString());
}

void ThemeFields::OpenFolder()
{
    // Fails for a folder that cannot be written, or without a file manager.
    if (!mTheme.Themes().Reveal())
    {
        ShowStatus(tr("Could not open the user themes folder. The folder is at: %1")
                       .arg(mTheme.Themes().Folder().absolutePath()));
    }
}

void ThemeFields::DuplicateActive()
{
    try
    {
        const loglib::Theme &active = mTheme.Active();
        QString baseName = QString::fromStdString(active.name);
        if (baseName.isEmpty())
        {
            baseName = QStringLiteral("Theme");
        }
        // The first name that is free, so that a second click keeps the first copy.
        QString candidate = baseName + QStringLiteral("-copy");
        int suffix = 2;
        while (mTheme.Themes().Load(candidate).has_value())
        {
            candidate = baseName + QStringLiteral("-copy ") + QString::number(suffix);
            ++suffix;
        }
        mTheme.SaveUserTheme(candidate, active);
        RepopulateCombo();
        static_cast<void>(mTheme.Themes().Reveal());
        ShowStatus(tr("Saved as \"%1\". Edit the file in your themes folder, then "
                      "click \"Reload Themes\" to apply.")
                       .arg(candidate));
    }
    catch (const std::exception &ex)
    {
        mPrompts.Show(window(), UserPrompts::Severity::Warning, tr("Duplicate theme"), QString::fromUtf8(ex.what()));
    }
}

void ThemeFields::Reload()
{
    const QString selectedBefore = mTheme.ActiveSelection();
    mTheme.ReloadAll();
    RepopulateCombo();
    RefreshPreview();
    // A chosen theme whose file is gone turns into Auto, which the user should hear about.
    if (!selectedBefore.isEmpty() && mTheme.ActiveSelection().isEmpty())
    {
        ShowStatus(tr("Reloaded themes. Active theme \"%1\" is gone from disk; reverted to Auto.").arg(selectedBefore));
    }
    else
    {
        ShowStatus(tr("Reloaded themes from disk."));
    }
}

void ThemeFields::RepopulateCombo()
{
    // Filling the list is not a choice of the user.
    const QSignalBlocker blocker(mCombo);
    mCombo->clear();
    // Its data is not a name, so a theme can have the same name.
    mCombo->addItem(tr("Auto (follow system)"), QString::fromLatin1(ThemeControl::AUTO_TOKEN));

    const QList<ThemeStore::Listing> themes = mTheme.Themes().Available();
    for (const ThemeStore::Listing &listed : themes)
    {
        const QString label = listed.fromUser ? tr("%1 (your theme)").arg(listed.name) : listed.name;
        mCombo->addItem(label, listed.name);
    }

    const QString selection = mTheme.ActiveSelection();
    int match = 0;
    for (int i = 1; i < mCombo->count(); ++i)
    {
        if (mCombo->itemData(i).toString() == selection)
        {
            match = i;
            break;
        }
    }
    mCombo->setCurrentIndex(match);
}

void ThemeFields::RefreshPreview()
{
    const loglib::Theme &active = mTheme.Active();
    QStringList lines;
    // The list names a chosen theme already. Only Auto does not say which theme it takes.
    if (mCombo->currentData().toString() == QString::fromLatin1(ThemeControl::AUTO_TOKEN))
    {
        lines.append(tr("Active: %1").arg(QString::fromStdString(active.name)));
    }
    const bool hasFamily = active.app.fontFamily.has_value() && !active.app.fontFamily->empty();
    const QString family = hasFamily ? QString::fromStdString(*active.app.fontFamily) : QString();
    if (hasFamily && active.app.fontSize.has_value())
    {
        lines.append(tr("Font: %1 %2 pt").arg(family).arg(*active.app.fontSize));
    }
    else if (hasFamily)
    {
        lines.append(tr("Font: %1").arg(family));
    }
    else if (active.app.fontSize.has_value())
    {
        lines.append(tr("Font size: %1 pt").arg(*active.app.fontSize));
    }
    mPreview->setText(lines.join(QLatin1Char('\n')));
    mPreview->setVisible(!lines.isEmpty());
}

void ThemeFields::ShowStatus(const QString &message)
{
    mStatus->setText(message);
    mStatus->setVisible(!message.isEmpty());
    if (message.isEmpty())
    {
        mStatusTimer->stop();
        return;
    }
    mStatusTimer->start(STATUS_CLEAR_MS);
}

} // namespace logapp
