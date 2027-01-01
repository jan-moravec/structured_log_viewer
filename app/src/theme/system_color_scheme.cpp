#include "theme/system_color_scheme.hpp"

#include <QGuiApplication>
#include <QStyleHints>
#include <Qt>

#include <memory>

namespace logapp
{

namespace
{

class DesktopColorScheme : public SystemColorScheme
{
public:
    [[nodiscard]] Qt::ColorScheme Current() const override
    {
        const QStyleHints *hints = QGuiApplication::styleHints();
        return hints != nullptr ? hints->colorScheme() : Qt::ColorScheme::Unknown;
    }

    void Pin(Qt::ColorScheme scheme) override
    {
        QStyleHints *hints = QGuiApplication::styleHints();
        if (hints != nullptr && (!mPinned || hints->colorScheme() != scheme))
        {
            hints->setColorScheme(scheme);
            mPinned = true;
        }
    }

    void Release() override
    {
        QStyleHints *hints = QGuiApplication::styleHints();
        if (hints != nullptr && mPinned)
        {
            hints->unsetColorScheme();
            mPinned = false;
        }
    }

private:
    /** Qt does not tell whether the scheme is set by the program. */
    bool mPinned = false;
};

} // namespace

std::unique_ptr<SystemColorScheme> SystemColorScheme::OfDesktop()
{
    return std::make_unique<DesktopColorScheme>();
}

} // namespace logapp
