#include "theme/system_color_scheme.hpp"

#include <QGuiApplication>
#include <QStyleHints>
#include <Qt>
#include <QtGlobal>

#include <memory>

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

    void Pin([[maybe_unused]] Qt::ColorScheme scheme) override
    {
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
        QStyleHints *hints = QGuiApplication::styleHints();
        if (hints != nullptr && (!mPinned || hints->colorScheme() != scheme))
        {
            hints->setColorScheme(scheme);
            mPinned = true;
        }
#endif
    }

    void Release() override
    {
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
        QStyleHints *hints = QGuiApplication::styleHints();
        if (hints != nullptr && mPinned)
        {
            hints->unsetColorScheme();
            mPinned = false;
        }
#endif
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
