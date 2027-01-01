#include "commands/view_actions.hpp"

#include "settings/app_settings.hpp"
#include "support/disabled_reason.hpp"

#include <QAction>
#include <QEvent>
#include <QKeySequence>
#include <QWidget>

#include <algorithm>
#include <array>
#include <functional>

namespace logapp
{

namespace
{

constexpr int ACTUAL_SIZE = 100;

/** The sizes in percent, from the smallest to the largest. */
constexpr std::array ZOOM_STEPS{
    AppSettings::LOWEST_TABLE_ZOOM,
    67,
    80,
    90,
    ACTUAL_SIZE,
    110,
    125,
    150,
    175,
    200,
    250,
    AppSettings::HIGHEST_TABLE_ZOOM,
};

} // namespace

ViewActions::ViewActions(const Actions &actions, AppSettings &settings, QWidget *window)
    : QObject(window), mActions(actions), mSettings(settings), mWindow(window)
{
    // On most keyboards the plus sign needs Shift, and people press the key without it.
    mActions.zoomIn->setShortcuts({QKeySequence(QStringLiteral("Ctrl++")), QKeySequence(QStringLiteral("Ctrl+="))});
    mActions.zoomOut->setShortcut(QKeySequence(QStringLiteral("Ctrl+-")));
    mActions.resetZoom->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_0));
    connect(mActions.zoomIn, &QAction::triggered, this, [this] { Zoom(true); });
    connect(mActions.zoomOut, &QAction::triggered, this, [this] { Zoom(false); });
    connect(mActions.resetZoom, &QAction::triggered, this, [this] { mSettings.SetTableZoom(ACTUAL_SIZE); });
    connect(&mSettings, &AppSettings::tableZoomChanged, this, &ViewActions::ShowZoom);
    ShowZoom(mSettings.TableZoom());

    mActions.compactRows->setChecked(mSettings.CompactRows());
    connect(mActions.compactRows, &QAction::toggled, &mSettings, &AppSettings::SetCompactRows);
    // Another window can change it too.
    connect(&mSettings, &AppSettings::compactRowsChanged, mActions.compactRows, &QAction::setChecked);

    // The window stays maximized behind the full screen mode, so it returns to what it was.
    connect(mActions.fullScreen, &QAction::triggered, this, [this](bool on) {
        mWindow->setWindowState(mWindow->windowState().setFlag(Qt::WindowFullScreen, on));
    });
    window->installEventFilter(this);
}

bool ViewActions::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == mWindow && event->type() == QEvent::WindowStateChange)
    {
        mActions.fullScreen->setChecked(mWindow->isFullScreen());
    }
    return QObject::eventFilter(watched, event);
}

void ViewActions::Zoom(bool larger)
{
    const int now = mSettings.TableZoom();
    // The iterator of an array is a pointer only in some standard libraries.
    // NOLINTBEGIN(readability-qualified-auto)
    if (larger)
    {
        if (const auto step = std::ranges::upper_bound(ZOOM_STEPS, now); step != ZOOM_STEPS.end())
        {
            mSettings.SetTableZoom(*step);
        }
    }
    else if (const auto step = std::ranges::lower_bound(ZOOM_STEPS, now); step != ZOOM_STEPS.begin())
    {
        mSettings.SetTableZoom(*(step - 1));
    }
    // NOLINTEND(readability-qualified-auto)
}

void ViewActions::ShowZoom(int percent) const
{
    SetDisabledReason(
        mActions.zoomIn, percent < AppSettings::HIGHEST_TABLE_ZOOM ? QString() : tr("The text has its largest size.")
    );
    SetDisabledReason(
        mActions.zoomOut, percent > AppSettings::LOWEST_TABLE_ZOOM ? QString() : tr("The text has its smallest size.")
    );
    SetDisabledReason(mActions.resetZoom, percent != ACTUAL_SIZE ? QString() : tr("The text has its normal size."));
}

} // namespace logapp
