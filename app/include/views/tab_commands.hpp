/**
 * @brief The commands that the parts of a tab offer.
 *
 * A notice or the overview rail has a button or an entry for some commands, but does not carry them out. The window
 * makes the actions and hands them to LogSessionView, which passes each one to the part that offers it.
 */
#pragma once

#include <QAbstractButton>
#include <QAction>

namespace logapp
{

/** @brief The actions behind the buttons of one tab. A button without an action does nothing. */
struct TabCommands
{
    /** @brief Removes all filters. */
    QAction *clearFilters = nullptr;

    /** @brief Shows the filter as a whole. */
    QAction *advancedFilter = nullptr;

    /** @brief Opens another file. */
    QAction *open = nullptr;

    /** @brief Edits the regex templates. */
    QAction *regexTemplates = nullptr;

    /** @brief Starts the network stream of the tab. */
    QAction *startListening = nullptr;

    /** @brief Changes where the network stream of the tab listens. */
    QAction *changeAddress = nullptr;

    /** @brief Asks for another address for a network stream that could not start. */
    QAction *changeFailedAddress = nullptr;

    /** @brief Gives each of the logs in the table a tab of its own. */
    QAction *separateTabs = nullptr;

    /** @brief The checkable preference that shows the overview rail. */
    QAction *overviewRail = nullptr;
};

/** @brief Makes a button trigger a command, if there is one. */
inline void TriggerOnClick(const QAbstractButton *button, const QAction *command)
{
    if (command != nullptr)
    {
        QObject::connect(button, &QAbstractButton::clicked, command, &QAction::trigger);
    }
}

} // namespace logapp
