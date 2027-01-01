/**
 * @brief Whether the desktop is light or dark, and a way to override it for this program.
 *
 * ThemeControl follows the desktop as long as the user chose no theme. With a chosen theme it pins the matching scheme,
 * so that the parts drawn by the platform, such as the title bar, fit the theme.
 *
 * It is an interface, so that a test can decide what the desktop reports.
 */
#pragma once

#include <Qt>

#include <memory>

namespace logapp
{

/** @brief Reads and overrides the color scheme of the desktop. */
class SystemColorScheme
{
public:
    /** @brief Returns the scheme of the running desktop, as Qt reports it. */
    [[nodiscard]] static std::unique_ptr<SystemColorScheme> OfDesktop();

    SystemColorScheme() = default;
    virtual ~SystemColorScheme() = default;

    SystemColorScheme(const SystemColorScheme &) = delete;
    SystemColorScheme &operator=(const SystemColorScheme &) = delete;
    SystemColorScheme(SystemColorScheme &&) = delete;
    SystemColorScheme &operator=(SystemColorScheme &&) = delete;

    /** @brief The current scheme, or the pinned one. Release the pin first to learn what the desktop uses. */
    [[nodiscard]] virtual Qt::ColorScheme Current() const = 0;

    /** @brief Makes the program use this scheme, whatever the desktop does. */
    virtual void Pin(Qt::ColorScheme scheme) = 0;

    /** @brief Follows the desktop again. Does nothing if no scheme is pinned. */
    virtual void Release() = 0;
};

} // namespace logapp
