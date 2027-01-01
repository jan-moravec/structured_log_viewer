/**
 * @brief Colors the query in AdvancedFilterEditor while it is typed.
 *
 * It only sets formats, so it does not disturb the underline that the editor draws under a mistake.
 */
#pragma once

#include <QRegularExpression>
#include <QSyntaxHighlighter>
#include <QTextCharFormat>

#include <vector>

class QTextDocument;

namespace logapp
{

/**
 * @brief Marks the parts of a filter query.
 *
 * The words AND, OR, NOT and IN are bold and in the link color, operators are bold, and quoted strings and regular
 * expressions are italic and dimmed.
 */
class AdvancedFilterHighlighter : public QSyntaxHighlighter
{
    Q_OBJECT

public:
    explicit AdvancedFilterHighlighter(QTextDocument *parent);
    ~AdvancedFilterHighlighter() override = default;

    AdvancedFilterHighlighter(const AdvancedFilterHighlighter &) = delete;
    AdvancedFilterHighlighter &operator=(const AdvancedFilterHighlighter &) = delete;
    AdvancedFilterHighlighter(AdvancedFilterHighlighter &&) = delete;
    AdvancedFilterHighlighter &operator=(AdvancedFilterHighlighter &&) = delete;

    /** @brief Takes the colors of the current palette and highlights the text again. Call it after a theme change. */
    void UpdateColors();

protected:
    void highlightBlock(const QString &text) override;

private:
    /** @brief A pattern and the format of what it matches. The capture group says which part of the match it is. */
    struct Rule
    {
        QRegularExpression pattern;
        QTextCharFormat format;
        int captureGroup = 0;
    };

    /** @brief Builds the rules with the colors of the application palette. */
    void RebuildRules();

    /** @brief The rules for words and operators. */
    std::vector<Rule> mBaseRules;

    /**
     * @brief The rules for strings and regular expressions. They are applied last, so that a word inside one is not
     * marked.
     */
    std::vector<Rule> mOverlayRules;
};

} // namespace logapp
