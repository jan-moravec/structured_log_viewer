#include "theme/theme_palette.hpp"

#include "theme/color_math.hpp"

#include <loglib/support/theme.hpp>

#include <QColor>
#include <QString>

#include <algorithm>
#include <array>
#include <initializer_list>
#include <optional>
#include <string>

namespace logapp
{

namespace
{

/** Mixes a color with another one in sRGB, from 0 for the first to 1 for the second. */
QColor BlendTowards(const QColor &fg, const QColor &bg, float t)
{
    const float clamped = std::clamp(t, 0.0F, 1.0F);
    return QColor::fromRgbF(
        (fg.redF() * (1.0F - clamped)) + (bg.redF() * clamped),
        (fg.greenF() * (1.0F - clamped)) + (bg.greenF() * clamped),
        (fg.blueF() * (1.0F - clamped)) + (bg.blueF() * clamped),
        1.0F
    );
}

/**
 * The color of links, which no theme names. It is a blue that is made lighter or darker until it can be read on each of
 * the surfaces. The surfaces of one theme are all light or all dark, so that a later one never undoes an earlier one.
 */
QColor LinkColor(bool dark, std::initializer_list<QColor> surfaces)
{
    constexpr double TEXT_CONTRAST = 4.5;
    QColor link(dark ? QStringLiteral("#4C9BE8") : QStringLiteral("#0B5CAD"));
    for (const QColor &surface : surfaces)
    {
        link = WithContrast(link, surface, TEXT_CONTRAST);
    }
    return link;
}

/** The colors of a theme, with a default for each one that it does not name. */
struct ThemeColors
{
    QColor baseColor;
    QColor altBase;
    QColor text;
    QColor window;
    QColor windowText;
    QColor button;
    QColor buttonText;
    QColor placeholder;
    QColor toolTipBase;
    QColor toolTipText;
    QColor highlight;
    QColor highlightedText;
};

ThemeColors ColorsOf(const loglib::Theme &theme)
{
    const bool dark = (theme.kind == loglib::ThemeKind::Dark);

    const auto hexOr = [](const std::optional<std::string> &hex, const QColor &fallback) {
        if (!hex.has_value() || hex->empty())
        {
            return fallback;
        }
        const QColor color(QString::fromStdString(*hex));
        return color.isValid() ? color : fallback;
    };

    // The defaults are those of the built-in Light and Dark themes, so that a theme with few colors still fits
    // together.
    const QColor baseColor = hexOr(theme.table.background, dark ? QColor(0x22, 0x22, 0x22) : QColor(0xFF, 0xFF, 0xFF));
    const QColor altBase =
        hexOr(theme.table.alternateRowBackground, dark ? QColor(0x2A, 0x2A, 0x2A) : QColor(0xF3, 0xF4, 0xF6));
    const QColor text = hexOr(theme.chrome.text, dark ? QColor(0xE5, 0xE7, 0xEB) : QColor(0x0F, 0x17, 0x2A));
    const QColor window = hexOr(theme.chrome.window, dark ? QColor(0x2A, 0x2A, 0x2A) : QColor(0xF7, 0xF7, 0xF7));
    const QColor windowText =
        hexOr(theme.chrome.windowText, dark ? QColor(0xE5, 0xE7, 0xEB) : QColor(0x0F, 0x17, 0x2A));
    const QColor button = hexOr(theme.chrome.button, dark ? QColor(0x37, 0x41, 0x51) : QColor(0xF3, 0xF4, 0xF6));
    const QColor buttonText =
        hexOr(theme.chrome.buttonText, dark ? QColor(0xE5, 0xE7, 0xEB) : QColor(0x0F, 0x17, 0x2A));
    const QColor placeholder =
        hexOr(theme.chrome.placeholderText, dark ? QColor(0x9C, 0xA3, 0xAF) : QColor(0x6B, 0x72, 0x80));
    const QColor toolTipBase = hexOr(theme.chrome.toolTipBase, window);
    const QColor toolTipText = hexOr(theme.chrome.toolTipText, text);
    const QColor highlight =
        hexOr(theme.table.selectionBackground, dark ? QColor(0x00, 0x51, 0x8F) : QColor(0xAD, 0xD4, 0xFF));
    const QColor highlightedText =
        hexOr(theme.table.selectionForeground, dark ? QColor(0xFF, 0xFF, 0xFF) : QColor(0x00, 0x00, 0x00));

    return ThemeColors{
        .baseColor = baseColor,
        .altBase = altBase,
        .text = text,
        .window = window,
        .windowText = windowText,
        .button = button,
        .buttonText = buttonText,
        .placeholder = placeholder,
        .toolTipBase = toolTipBase,
        .toolTipText = toolTipText,
        .highlight = highlight,
        .highlightedText = highlightedText,
    };
}

/** Sets the colors of disabled widgets. */
void SetDisabledColors(QPalette &palette, const ThemeColors &colors, const QColor &link)
{
    const auto
        &[baseColor,
          altBase,
          text,
          window,
          windowText,
          button,
          buttonText,
          placeholder,
          toolTipBase,
          toolTipText,
          highlight,
          highlightedText] = colors;

    // Disabled text is mixed into the surface behind it, so that it looks weaker but can still be read.
    constexpr float DISABLED_TEXT_MIX = 0.55F;
    constexpr float DISABLED_HIGHLIGHT_MIX = 0.40F;
    const QColor disabledHighlight = BlendTowards(highlight, window, DISABLED_HIGHLIGHT_MIX);

    struct DisabledOverride
    {
        QPalette::ColorRole role{QPalette::NoRole};
        QColor foreground;
        QColor background;
        float mix{0.0F};
    };
    const std::array<DisabledOverride, 9> textOverrides = {
        {
            {.role = QPalette::Text, .foreground = text, .background = baseColor, .mix = DISABLED_TEXT_MIX},
            {.role = QPalette::WindowText, .foreground = windowText, .background = window, .mix = DISABLED_TEXT_MIX},
            {.role = QPalette::ButtonText, .foreground = buttonText, .background = button, .mix = DISABLED_TEXT_MIX},
            // A tooltip has a surface of its own.
            {
                .role = QPalette::ToolTipText,
                .foreground = toolTipText,
                .background = toolTipBase,
                .mix = DISABLED_TEXT_MIX,
            },
            {
                .role = QPalette::PlaceholderText,
                .foreground = placeholder,
                .background = baseColor,
                .mix = DISABLED_TEXT_MIX,
            },
            {.role = QPalette::Link, .foreground = link, .background = baseColor, .mix = DISABLED_TEXT_MIX},
            {.role = QPalette::LinkVisited, .foreground = link, .background = baseColor, .mix = DISABLED_TEXT_MIX},
            {.role = QPalette::Highlight, .foreground = highlight, .background = window, .mix = DISABLED_HIGHLIGHT_MIX},
            {
                .role = QPalette::HighlightedText,
                .foreground = highlightedText,
                .background = disabledHighlight,
                .mix = DISABLED_TEXT_MIX,
            },
        },
    };
    for (const DisabledOverride &entry : textOverrides)
    {
        palette.setColor(QPalette::Disabled, entry.role, BlendTowards(entry.foreground, entry.background, entry.mix));
    }
    // Surfaces stay as they are.
    palette.setColor(QPalette::Disabled, QPalette::Base, baseColor);
    palette.setColor(QPalette::Disabled, QPalette::AlternateBase, altBase);
    palette.setColor(QPalette::Disabled, QPalette::Window, window);
    palette.setColor(QPalette::Disabled, QPalette::Button, button);
    palette.setColor(QPalette::Disabled, QPalette::ToolTipBase, toolTipBase);
}

} // namespace

QPalette ThemePalette(const loglib::Theme &theme, const QPalette &base)
{
    // Every role that shows text or a surface is set, so that a light theme on a dark desktop, or the other way round,
    // never draws the text of the desktop on a surface of the theme.
    const bool dark = (theme.kind == loglib::ThemeKind::Dark);
    const ThemeColors colors = ColorsOf(theme);
    const auto
        &[baseColor,
          altBase,
          text,
          window,
          windowText,
          button,
          buttonText,
          placeholder,
          toolTipBase,
          toolTipText,
          highlight,
          highlightedText] = colors;

    // Roles that no theme names, such as Mid and Shadow, stay as the base has them.
    QPalette palette = base;

    palette.setColor(QPalette::Base, baseColor);
    palette.setColor(QPalette::AlternateBase, altBase);
    palette.setColor(QPalette::Text, text);
    palette.setColor(QPalette::Window, window);
    palette.setColor(QPalette::WindowText, windowText);
    palette.setColor(QPalette::Button, button);
    palette.setColor(QPalette::ButtonText, buttonText);
    palette.setColor(QPalette::ToolTipBase, toolTipBase);
    palette.setColor(QPalette::ToolTipText, toolTipText);
    palette.setColor(QPalette::PlaceholderText, placeholder);

    // Without this they keep the dark blue of the style, which cannot be read on a dark theme.
    const QColor link = LinkColor(dark, {window, baseColor, altBase});
    palette.setColor(QPalette::Link, link);
    palette.setColor(QPalette::LinkVisited, link);

    // A window without focus keeps the color of the selection. The calls above set the other roles for all groups.
    for (const QPalette::ColorGroup group : {QPalette::Active, QPalette::Inactive})
    {
        palette.setColor(group, QPalette::Highlight, highlight);
        palette.setColor(group, QPalette::HighlightedText, highlightedText);
    }

    SetDisabledColors(palette, colors, link);
    return palette;
}

} // namespace logapp
