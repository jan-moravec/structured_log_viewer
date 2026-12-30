#include "dialogs/advanced_filter_editor.hpp"

#include "dialogs/advanced_filter_highlighter.hpp"
#include "support/muted_label.hpp"
#include "support/similar_name.hpp"
#include "theme/theme_control.hpp"

#include <loglib/config/column.hpp>
#include <loglib/config/filter_expression.hpp>
#include <loglib/query/filter_compile.hpp>
#include <loglib/query/query_format.hpp>
#include <loglib/query/query_parser.hpp>
#include <loglib/time/time_zone_context.hpp>

#include <QColor>
#include <QDialogButtonBox>
#include <QEvent>
#include <QFont>
#include <QFontMetrics>
#include <QLabel>
#include <QList>
#include <QPalette>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QString>
#include <QStringList>
#include <QTextCharFormat>
#include <QTextCursor>
#include <QTextEdit>
#include <QVBoxLayout>

#include <algorithm>
#include <cstddef>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace
{

/// Initial dialog geometry, sized so the help table and a typical
/// query fit on one line without wrapping.
constexpr int DIALOG_INITIAL_WIDTH_PX = 720;
constexpr int DIALOG_INITIAL_HEIGHT_PX = 380;

/// Pretty-print @p expression. Match-all renders as the empty
/// string, which the caller shows as an empty text field.
[[nodiscard]] QString ExpressionToQueryText(const loglib::FilterExpression &expression)
{
    return QString::fromStdString(loglib::FormatExpression(expression));
}

/// The first invalid regex found in an expression tree: pattern
/// text (for the status message) and Qt's error text.
struct RegexIssue
{
    QString pattern;
    QString errorText;
};

/// Return the first regex `Leaf` whose pattern fails
/// `QRegularExpression::isValid()`, or `nullopt` when all compile.
/// Short-circuits so the status message pins one actionable
/// pattern rather than a summary list. Wildcard leaves are always
/// valid (they go through `wildcardToRegularExpression`).
///
/// clang-tidy misc-no-recursion fires on the visitor lambdas even
/// though the recursion is intentional (walking the boolean AST);
/// silenced with a NOLINT on the entry point rather than on each
/// synthesised visitor specialisation.
// NOLINTNEXTLINE(misc-no-recursion)
[[nodiscard]] std::optional<RegexIssue> FindInvalidRegex(const loglib::FilterExpression &expression)
{
    return std::visit(
        // NOLINTNEXTLINE(misc-no-recursion)
        [](const auto &node) -> std::optional<RegexIssue> {
            using T = std::decay_t<decltype(node)>;
            if constexpr (std::is_same_v<T, loglib::FilterExpression::Leaf>)
            {
                const auto &rule = node.condition;
                const auto *text = std::get_if<loglib::TextCondition>(&rule.test);
                if (text == nullptr || text->match != loglib::TextMatch::RegularExpression)
                {
                    return std::nullopt;
                }
                const QString pattern = QString::fromStdString(text->pattern);
                const QRegularExpression probe(pattern);
                if (probe.isValid())
                {
                    return std::nullopt;
                }
                return RegexIssue{.pattern = pattern, .errorText = probe.errorString()};
            }
            else if constexpr (
                std::is_same_v<T, loglib::FilterExpression::And> || std::is_same_v<T, loglib::FilterExpression::Or>
            )
            {
                for (const auto &child : node.children)
                {
                    if (auto issue = FindInvalidRegex(child); issue.has_value())
                    {
                        return issue;
                    }
                }
                return std::nullopt;
            }
            else
            {
                // Not.
                if (node.child == nullptr)
                {
                    return std::nullopt;
                }
                return FindInvalidRegex(*node.child);
            }
        },
        expression.node
    );
}

} // namespace

AdvancedFilterEditor::AdvancedFilterEditor(loglib::TimeZoneContext timeZone, QWidget *parent)
    : QDialog(parent), mTimeZone(std::move(timeZone))
{
    setObjectName(QStringLiteral("advancedFilterEditor"));
    setWindowTitle(tr("Advanced Filter"));
    // The size hint alone would wrap every row of the help table.
    resize(DIALOG_INITIAL_WIDTH_PX, DIALOG_INITIAL_HEIGHT_PX);
    SetupLayout();
    GrowToFitHelp();
    ReparseAndUpdate();
}

void AdvancedFilterEditor::GrowToFitHelp()
{
    // A label that wraps its text does not ask for the height that the text needs, so the last lines would be missing.
    resize(width(), std::max(height(), layout()->totalHeightForWidth(width())));
}

void AdvancedFilterEditor::changeEvent(QEvent *event)
{
    QDialog::changeEvent(event);
    // The event can arrive before the constructor has created the label.
    if (event->type() == QEvent::PaletteChange && mHelpLabel != nullptr)
    {
        logapp::UseMutedColor(mHelpLabel);
        mHighlighter->UpdateColors();
        // The status and the underline of an error have colors of the old theme.
        ReparseAndUpdate();
    }
}

void AdvancedFilterEditor::SetupLayout()
{
    auto *layout = new QVBoxLayout(this);

    auto *editorLabel = new QLabel(tr("Filter &query"), this);
    editorLabel->setObjectName(QStringLiteral("advancedFilterEditorLabel"));
    layout->addWidget(editorLabel);

    mQueryEdit = new QPlainTextEdit(this);
    mQueryEdit->setObjectName(QStringLiteral("advancedFilterQueryEdit"));
    SetLogFont(mQueryEdit->font());
    editorLabel->setBuddy(mQueryEdit);
    // Live syntax highlighting; parented to the document, Qt owns it.
    mHighlighter = new AdvancedFilterHighlighter(mQueryEdit->document());
    layout->addWidget(mQueryEdit);

    // Concise operator cheat-sheet. The literal is inlined (not
    // hoisted into a constexpr) so `lupdate` can extract it for
    // translation. Two-column table keeps the italic gloss
    // vertically aligned regardless of example width.
    mHelpLabel = new QLabel(
        tr("Combine <b>conditions</b> (column, operator, value &mdash; see below) with "
           "<b>AND</b> / <b>OR</b> / <b>NOT</b> / <b>IN</b> (case-insensitive) and parentheses. "
           "Leave empty to match every row."
           "<table cellspacing='0' cellpadding='2'>"
           "<tr><td><code><b>service</b>:auth</code></td>"
           "<td><i>substring match (contains)</i></td></tr>"
           "<tr><td><code><b>service</b>=\"auth-svc\"</code></td>"
           "<td><i>exact match (quoted for spaces)</i></td></tr>"
           "<tr><td><code><b>msg</b> ~ /err(or)?/</code></td>"
           "<td><i>regular expression</i></td></tr>"
           "<tr><td><code><b>path</b> % \"*.log\"</code></td>"
           "<td><i>wildcard glob (<code>*</code> <code>?</code>)</i></td></tr>"
           "<tr><td><code><b>latency</b> &gt; 100</code></td>"
           "<td><i>numeric or ISO-time compare (=, &gt;, &gt;=, &lt;, &lt;=)</i></td></tr>"
           "<tr><td><code><b>level</b> IN [Warn, Error]</code></td>"
           "<td><i>enum multi-select</i></td></tr>"
           "<tr><td><code><b>latency</b> IN [10..100]</code></td>"
           "<td><i>numeric or ISO-time range</i></td></tr>"
           "</table>"),
        this
    );
    mHelpLabel->setObjectName(QStringLiteral("advancedFilterHelpLabel"));
    mHelpLabel->setTextFormat(Qt::RichText);
    mHelpLabel->setWordWrap(true);
    mHelpLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    logapp::UseMutedColor(mHelpLabel);
    layout->addWidget(mHelpLabel);

    mStatusLabel = new QLabel(this);
    mStatusLabel->setObjectName(QStringLiteral("advancedFilterStatusLabel"));
    mStatusLabel->setWordWrap(true);
    // It shows text of the user, such as a query with angle brackets.
    mStatusLabel->setTextFormat(Qt::PlainText);
    layout->addWidget(mStatusLabel);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    buttons->setObjectName(QStringLiteral("advancedFilterButtonBox"));
    mOkButton = buttons->button(QDialogButtonBox::Ok);
    layout->addWidget(buttons);

    connect(mQueryEdit, &QPlainTextEdit::textChanged, this, &AdvancedFilterEditor::ReparseAndUpdate);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
}

void AdvancedFilterEditor::SetColumns(const loglib::ColumnLayout &columns)
{
    mColumns = columns;
    ReparseAndUpdate();
}

void AdvancedFilterEditor::SetLogFont(const QFont &font)
{
    mQueryEdit->setFont(font);
    // Four visible lines, so that a long query wraps into a readable block.
    constexpr int VISIBLE_LINES = 4;
    mQueryEdit->setMinimumHeight(QFontMetrics(mQueryEdit->font()).lineSpacing() * VISIBLE_LINES);
    if (mHelpLabel != nullptr)
    {
        GrowToFitHelp();
    }
}

void AdvancedFilterEditor::LoadFromExpression(const loglib::FilterExpression &expression)
{
    SetQueryText(ExpressionToQueryText(expression));
}

void AdvancedFilterEditor::SetQueryText(const QString &text)
{
    mQueryEdit->setPlainText(text);
}

QString AdvancedFilterEditor::QueryText() const
{
    return mQueryEdit->toPlainText();
}

std::optional<loglib::FilterExpression> AdvancedFilterEditor::Result() const
{
    return mCachedResult;
}

void AdvancedFilterEditor::ReparseAndUpdate()
{
    const QString queryText = mQueryEdit->toPlainText();
    const std::string source = queryText.toStdString();
    auto parsed = loglib::ParseQuery(source, mTimeZone);
    if (parsed.has_value())
    {
        // Second-stage regex validity check: `ParseQuery` extracts
        // the `/.../` body verbatim, so a valid query can still
        // carry a broken pattern that would silently reject every
        // row. Gate OK on it and name the offending pattern.
        if (auto regexIssue = FindInvalidRegex(*parsed); regexIssue.has_value())
        {
            mCachedResult.reset();
            mStatusLabel->setText(
                tr("Invalid regular expression /%1/: %2").arg(regexIssue->pattern, regexIssue->errorText)
            );
            mStatusLabel->setStyleSheet(
                QStringLiteral("color: %1;").arg(ThemeControl::ErrorTextColorHex(palette().color(QPalette::Base)))
            );
            // Query parsed, so any stale syntax-error underline
            // would point at the wrong spot -- clear it.
            ClearErrorHighlight();
            mOkButton->setEnabled(false);
            return;
        }
        mCachedResult = std::move(*parsed);
        if (loglib::AcceptsEverything(*mCachedResult))
        {
            mStatusLabel->setText(tr("Empty query \u2014 matches every row."));
        }
        else
        {
            // Show the canonical form only when it differs from the
            // typed text (whitespace-insensitive), so the user sees
            // what will be saved when casing/spacing normalises.
            const std::string formatted = loglib::FormatExpression(*mCachedResult);
            const QString canonical = QString::fromStdString(formatted);
            const QString typedTrimmed = queryText.simplified();
            const QString canonicalTrimmed = canonical.simplified();
            QStringList lines;
            if (const QString unknown = DescribeUnknownColumns(); !unknown.isEmpty())
            {
                lines.append(unknown);
            }
            if (typedTrimmed != canonicalTrimmed)
            {
                lines.append(tr("Valid query. It is saved as: %1").arg(canonical));
            }
            else if (lines.isEmpty())
            {
                lines.append(tr("Valid query."));
            }
            mStatusLabel->setText(lines.join(QLatin1Char('\n')));
        }
        mStatusLabel->setStyleSheet(QString());
        ClearErrorHighlight();
        mOkButton->setEnabled(true);
        GrowToFitHelp();
    }
    else
    {
        mCachedResult.reset();
        const auto &err = parsed.error();
        // Display column is 1-based; the raw offset is 0-based and
        // stays 0-based for the underline call below.
        const auto displayOffset = static_cast<qsizetype>(err.offset.value_or(0)) + 1;
        mStatusLabel->setText(
            tr("Parse error at position %1: %2").arg(displayOffset).arg(QString::fromStdString(err.message))
        );
        mStatusLabel->setStyleSheet(
            QStringLiteral("color: %1;").arg(ThemeControl::ErrorTextColorHex(palette().color(QPalette::Base)))
        );
        HighlightErrorAt(queryText, err.offset.value_or(0));
        mOkButton->setEnabled(false);
    }
}

QString AdvancedFilterEditor::DescribeUnknownColumns() const
{
    if (!mColumns.has_value() || !mCachedResult.has_value())
    {
        return {};
    }
    const std::vector<std::string> unknown = loglib::FindUnknownColumns(*mCachedResult, *mColumns);
    if (unknown.empty())
    {
        return {};
    }
    QStringList known;
    for (const loglib::Column &column : mColumns->Columns())
    {
        for (const std::string &key : column.keys)
        {
            known.append(QString::fromStdString(key));
        }
    }
    QStringList lines;
    for (const std::string &key : unknown)
    {
        const QString name = QString::fromStdString(key);
        const QString similar = logapp::FindSimilarName(name, known);
        QString line = tr("No column \"%1\".").arg(name);
        if (!similar.isEmpty())
        {
            line += QLatin1Char(' ') + tr("Did you mean \"%1\"?").arg(similar);
        }
        lines.append(line);
    }
    lines.append(
        unknown.size() == 1 ? tr("Its condition has no effect until the log has this column.")
                            : tr("Their conditions have no effect until the log has these columns.")
    );
    return lines.join(QLatin1Char('\n'));
}

void AdvancedFilterEditor::HighlightErrorAt(const QString &queryText, std::size_t byteOffset)
{
    if (mQueryEdit == nullptr)
    {
        return;
    }
    // Byte-offset -> UTF-16 code-unit index for QTextCursor.
    // Walking the prefix is fine: queries are short.
    const QByteArray utf8 = queryText.toUtf8();
    const auto clampedByteOffset = std::min(byteOffset, static_cast<std::size_t>(utf8.size()));
    // Query text is UI-bounded (a single dialog input); narrowing
    // the code-unit count to `int` is safe and matches Qt's
    // `QTextCursor::setPosition` argument type.
    const int codeUnitOffset =
        static_cast<int>(QString::fromUtf8(utf8.constData(), static_cast<qsizetype>(clampedByteOffset)).size());
    const int textSize = static_cast<int>(queryText.size());
    const int selectStart = std::min(codeUnitOffset, textSize);
    // For a caret at EOF, back up one glyph so at least one
    // character is underlined and visible.
    QTextEdit::ExtraSelection selection;
    QTextCursor cursor(mQueryEdit->document());
    if (selectStart >= textSize && textSize > 0)
    {
        cursor.setPosition(textSize);
        // `PreviousCharacter` walks by grapheme, so surrogate pairs
        // and combining marks stay intact.
        cursor.movePosition(QTextCursor::PreviousCharacter, QTextCursor::KeepAnchor);
    }
    else if (textSize > 0)
    {
        cursor.setPosition(selectStart);
        // Grapheme-aware advance: avoids splitting surrogate pairs
        // on supplementary-plane characters.
        cursor.movePosition(QTextCursor::NextCharacter, QTextCursor::KeepAnchor);
    }
    else
    {
        // Empty text: nothing to underline. Status label carries the cue.
        ClearErrorHighlight();
        return;
    }
    QTextCharFormat fmt;
    fmt.setUnderlineStyle(QTextCharFormat::WaveUnderline);
    fmt.setUnderlineColor(QColor(ThemeControl::ErrorTextColorHex(palette().color(QPalette::Base))));
    selection.cursor = cursor;
    selection.format = fmt;
    mQueryEdit->setExtraSelections({selection});
}

void AdvancedFilterEditor::ClearErrorHighlight()
{
    if (mQueryEdit == nullptr)
    {
        return;
    }
    mQueryEdit->setExtraSelections({});
}
