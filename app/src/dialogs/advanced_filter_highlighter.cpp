#include "dialogs/advanced_filter_highlighter.hpp"

#include <QApplication>
#include <QPalette>
#include <QRegularExpressionMatchIterator>
#include <QTextDocument>

namespace logapp
{

AdvancedFilterHighlighter::AdvancedFilterHighlighter(QTextDocument *parent)
    : QSyntaxHighlighter(parent)
{
    RebuildRules();
}

void AdvancedFilterHighlighter::UpdateColors()
{
    RebuildRules();
    rehighlight();
}

void AdvancedFilterHighlighter::RebuildRules()
{
    const QPalette pal = QApplication::palette();

    QTextCharFormat keywordFormat;
    keywordFormat.setFontWeight(QFont::Bold);
    // An accent that can be read on every theme and is not the color of the error underline.
    keywordFormat.setForeground(pal.color(QPalette::Link));

    QTextCharFormat operatorFormat;
    operatorFormat.setFontWeight(QFont::Bold);

    QTextCharFormat literalFormat;
    literalFormat.setFontItalic(true);
    // Dimmed, because the content is not part of the syntax.
    literalFormat.setForeground(pal.color(QPalette::PlaceholderText));

    mBaseRules.clear();
    mOverlayRules.clear();

    // Whole words only, so that the OR inside a name such as handle_or_fail is not marked. The grammar ignores case.
    mBaseRules.push_back(
        Rule{
            .pattern = QRegularExpression(
                QStringLiteral("\\b(?:and|or|not|in)\\b"), QRegularExpression::CaseInsensitiveOption
            ),
            .format = keywordFormat,
            .captureGroup = 0,
        }
    );

    // The longer operators come first, so that >= is not taken as >.
    mBaseRules.push_back(
        Rule{
            .pattern = QRegularExpression(QStringLiteral(">=|<=|[:~%><=]")),
            .format = operatorFormat,
            .captureGroup = 0,
        }
    );

    // Quoted strings, in which a backslash escapes the next character.
    mOverlayRules.push_back(
        Rule{
            .pattern = QRegularExpression(QStringLiteral("\"(?:\\\\.|[^\"\\\\])*\"")),
            .format = literalFormat,
            .captureGroup = 0,
        }
    );

    // A slash starts a regular expression only after ~, so that a path stays plain. Group 1 leaves out the ~.
    mOverlayRules.push_back(
        Rule{
            .pattern = QRegularExpression(QStringLiteral("~\\s*(/(?:\\\\.|[^/\\\\])*/)")),
            .format = literalFormat,
            .captureGroup = 1,
        }
    );
}

void AdvancedFilterHighlighter::highlightBlock(const QString &text)
{
    const auto apply = [this, &text](const std::vector<Rule> &rules) {
        for (const auto &rule : rules)
        {
            QRegularExpressionMatchIterator it = rule.pattern.globalMatch(text);
            while (it.hasNext())
            {
                const auto match = it.next();
                const qsizetype start = match.capturedStart(rule.captureGroup);
                const qsizetype length = match.capturedLength(rule.captureGroup);
                if (start < 0 || length <= 0)
                {
                    continue;
                }
                setFormat(static_cast<int>(start), static_cast<int>(length), rule.format);
            }
        }
    };
    apply(mBaseRules);
    // Strings and regular expressions win over words and operators.
    apply(mOverlayRules);
}

} // namespace logapp
