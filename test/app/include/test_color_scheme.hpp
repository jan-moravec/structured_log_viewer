/**
 * @brief A desktop whose color scheme a test sets.
 *
 * ThemeControl asks a SystemColorScheme whether the desktop is light or dark, so tests give it this one instead of the
 * real desktop.
 */
#pragma once

#include "theme/system_color_scheme.hpp"

#include <Qt>

#include <optional>

using namespace logapp;

namespace apptest_support
{

/** @brief What the desktop reports and what the theme pinned. It outlives the theme that uses it. */
struct DesktopState
{
    /** @brief What the desktop reports without a pin. */
    Qt::ColorScheme scheme = Qt::ColorScheme::Light;
    /** @brief What the theme pinned. */
    std::optional<Qt::ColorScheme> pinned;
};

/** @brief Reports and pins the scheme of a DesktopState. */
class FakeColorScheme : public SystemColorScheme
{
public:
    /** @brief Uses the state, which must outlive this object. */
    explicit FakeColorScheme(DesktopState &state)
        : mState(state)
    {
    }

    [[nodiscard]] Qt::ColorScheme Current() const override
    {
        return mState.pinned.value_or(mState.scheme);
    }

    void Pin(Qt::ColorScheme scheme) override
    {
        mState.pinned = scheme;
    }

    void Release() override
    {
        mState.pinned.reset();
    }

private:
    DesktopState &mState;
};

} // namespace apptest_support
