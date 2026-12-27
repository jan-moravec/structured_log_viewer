#include "views/find_record_widget.hpp"

#include "theme/theme_control.hpp"

#include <QAction>
#include <QApplication>
#include <QColor>
#include <QDebug>
#include <QDockWidget>
#include <QEvent>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QIcon>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QPainter>
#include <QPainterPath>
#include <QPalette>
#include <QPen>
#include <QPixmap>
#include <QPointF>
#include <QShortcut>
#include <QSizePolicy>
#include <QStyle>
#include <QTimer>
#include <QToolButton>

#include <algorithm>

namespace
{
/** Wait after the last change before the matches are counted, so that typing a word needs one count. */
constexpr int MATCH_COUNT_DEBOUNCE_MS = 120;

/** Longest wait while changes keep coming, such as from a live stream or a held key. */
constexpr int MATCH_COUNT_MAX_AGE_MS = 750;

constexpr int EDIT_MIN_WIDTH = 220;

constexpr int LAYOUT_OUTER_H_MARGIN = 6;
constexpr int LAYOUT_OUTER_V_MARGIN = 4;
constexpr int LAYOUT_SPACING = 4;

/** A large result. The label has room for it, so the arrows stay in place while the numbers grow. */
constexpr int WIDE_POSITION = 9'999;
constexpr int WIDE_TOTAL = 999'999;

/** Size of the arrows if the style does not give one. */
constexpr int ARROW_ICON_FALLBACK_PX = 14;

/** Shape of the arrows as fractions of their size. They look as heavy as the glyphs of the options. */
constexpr qreal ARROW_INSET_RATIO = 0.18;
constexpr qreal ARROW_CENTRE_RATIO = 0.5;

/** Paints an arrow as large as the screen needs. It has the color of the text, so it follows the theme. */
[[nodiscard]] QIcon MakeArrowIcon(int sizePx, bool pointingUp, const QColor &color, qreal devicePixelRatio)
{
    const qreal dpr = devicePixelRatio > 0.0 ? devicePixelRatio : 1.0;
    QPixmap pix(QSize(sizePx, sizePx) * dpr);
    pix.setDevicePixelRatio(dpr);
    pix.fill(Qt::transparent);
    QPainter painter(&pix);
    painter.setRenderHint(QPainter::Antialiasing, true);
    const qreal inset = sizePx * ARROW_INSET_RATIO;
    const qreal apex = pointingUp ? inset : sizePx - inset;
    const qreal base = pointingUp ? sizePx - inset : inset;
    QPainterPath triangle;
    triangle.moveTo(QPointF(sizePx * ARROW_CENTRE_RATIO, apex));
    triangle.lineTo(QPointF(inset, base));
    triangle.lineTo(QPointF(sizePx - inset, base));
    triangle.closeSubpath();
    painter.setPen(Qt::NoPen);
    painter.setBrush(color);
    painter.drawPath(triangle);
    painter.end();
    return QIcon{pix};
}

[[nodiscard]] int ArrowIconPixels(const QWidget *widget)
{
    if (const QStyle *style = (widget != nullptr) ? widget->style() : QApplication::style(); style != nullptr)
    {
        const int metric = style->pixelMetric(QStyle::PM_SmallIconSize, nullptr, widget);
        if (metric > 0)
        {
            return metric;
        }
    }
    return ARROW_ICON_FALLBACK_PX;
}
} // namespace

FindRecordWidget::FindRecordWidget(QWidget *parent)
    : QWidget{parent}
{
    auto *hLayout = new QHBoxLayout(this);
    hLayout->setContentsMargins(
        LAYOUT_OUTER_H_MARGIN, LAYOUT_OUTER_V_MARGIN, LAYOUT_OUTER_H_MARGIN, LAYOUT_OUTER_V_MARGIN
    );
    hLayout->setSpacing(LAYOUT_SPACING);

    mEdit = new QLineEdit(this);
    mEdit->setObjectName(QStringLiteral("findEdit"));
    mEdit->setPlaceholderText(tr("Find in logs\u2026"));
    mEdit->setClearButtonEnabled(true);
    mEdit->setMinimumWidth(EDIT_MIN_WIDTH);

    hLayout->addWidget(mEdit, /*stretch=*/1);

    // Buttons with a text, because actions in a line edit show only an icon.
    mRegexAction = new QAction(this);
    mRegexAction->setObjectName(QStringLiteral("regexToggle"));
    mRegexAction->setCheckable(true);
    mRegexAction->setText(QStringLiteral(".*"));
    mRegexAction->setToolTip(tr("Match using regular expressions"));

    auto *regexButton = new QToolButton(this);
    regexButton->setObjectName(QStringLiteral("regexToggleButton"));
    regexButton->setDefaultAction(mRegexAction);
    regexButton->setAutoRaise(true);
    regexButton->setToolButtonStyle(Qt::ToolButtonTextOnly);
    // Some styles do not show the text of the action.
    regexButton->setText(mRegexAction->text());
    hLayout->addWidget(regexButton);

    mWildcardsAction = new QAction(this);
    mWildcardsAction->setObjectName(QStringLiteral("wildcardsToggle"));
    mWildcardsAction->setCheckable(true);
    mWildcardsAction->setText(QStringLiteral("*?"));
    mWildcardsAction->setToolTip(tr("Match using wildcards (* and ?)"));

    auto *wildcardsButton = new QToolButton(this);
    wildcardsButton->setObjectName(QStringLiteral("wildcardsToggleButton"));
    wildcardsButton->setDefaultAction(mWildcardsAction);
    wildcardsButton->setAutoRaise(true);
    wildcardsButton->setToolButtonStyle(Qt::ToolButtonTextOnly);
    wildcardsButton->setText(mWildcardsAction->text());
    hLayout->addWidget(wildcardsButton);

    mMatchCountLabel = new QLabel(this);
    mMatchCountLabel->setObjectName(QStringLiteral("findMatchCount"));
    mMatchCountLabel->setAlignment(Qt::AlignCenter);
    hLayout->addWidget(mMatchCountLabel);

    mButtonPrevious = new QToolButton(this);
    mButtonPrevious->setObjectName(QStringLiteral("findPrevious"));
    mButtonPrevious->setToolTip(tr("Previous match (Shift+Enter)"));
    mButtonPrevious->setAutoRaise(true);
    hLayout->addWidget(mButtonPrevious);

    mButtonNext = new QToolButton(this);
    mButtonNext->setObjectName(QStringLiteral("findNext"));
    mButtonNext->setToolTip(tr("Next match (Enter)"));
    mButtonNext->setAutoRaise(true);
    hLayout->addWidget(mButtonNext);

    RefreshArrowIcons();
    RefreshResultWidth();
    ClearResult();

    setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Preferred);
    // The order has to name every widget. One that is left out cannot be reached with the keyboard.
    setTabOrder(mEdit, regexButton);
    setTabOrder(regexButton, wildcardsButton);
    setTabOrder(wildcardsButton, mButtonPrevious);
    setTabOrder(mButtonPrevious, mButtonNext);

    connect(mButtonNext, &QToolButton::clicked, this, &FindRecordWidget::FindNext);
    connect(mButtonPrevious, &QToolButton::clicked, this, &FindRecordWidget::FindPrevious);

    // The field does not use up Return after its signal, so the bar would get the key too and skip a match.
    mEdit->installEventFilter(this);

    mMatchCountTimer = new QTimer(this);
    mMatchCountTimer->setObjectName(QStringLiteral("matchCountDebounceTimer"));
    mMatchCountTimer->setSingleShot(true);
    mMatchCountTimer->setInterval(MATCH_COUNT_DEBOUNCE_MS);
    connect(mMatchCountTimer, &QTimer::timeout, this, &FindRecordWidget::EmitMatchCountRequest);

    mMatchCountMaxAgeTimer = new QTimer(this);
    mMatchCountMaxAgeTimer->setObjectName(QStringLiteral("matchCountMaxAgeTimer"));
    mMatchCountMaxAgeTimer->setSingleShot(true);
    mMatchCountMaxAgeTimer->setInterval(MATCH_COUNT_MAX_AGE_MS);
    connect(mMatchCountMaxAgeTimer, &QTimer::timeout, this, &FindRecordWidget::EmitMatchCountRequest);

    connect(mEdit, &QLineEdit::textChanged, this, &FindRecordWidget::RequestMatchCountSoon);
    connect(mWildcardsAction, &QAction::toggled, this, &FindRecordWidget::RequestMatchCountSoon);
    connect(mRegexAction, &QAction::toggled, this, &FindRecordWidget::RequestMatchCountSoon);

    // A pattern is either an expression or has wildcards.
    connect(mRegexAction, &QAction::toggled, this, [this](bool on) {
        if (on && mWildcardsAction->isChecked())
        {
            const QSignalBlocker blocker(mWildcardsAction);
            mWildcardsAction->setChecked(false);
        }
    });
    connect(mWildcardsAction, &QAction::toggled, this, [this](bool on) {
        if (on && mRegexAction->isChecked())
        {
            const QSignalBlocker blocker(mRegexAction);
            mRegexAction->setChecked(false);
        }
    });

    // Escape does something else while the cursor is in another part of the window.
    auto *escapeShortcut = new QShortcut(QKeySequence(Qt::Key_Escape), this);
    escapeShortcut->setContext(Qt::WidgetWithChildrenShortcut);
    connect(escapeShortcut, &QShortcut::activated, this, &FindRecordWidget::DismissBar);
}

void FindRecordWidget::SetEditFocus()
{
    mEdit->setFocus();
    mEdit->selectAll();
}

void FindRecordWidget::SetMatchInfo(int current, int total, bool overflowed)
{
    if (total <= 0)
    {
        ShowResult(Result::NoMatch, tr("No matches"));
        return;
    }
    const QLocale locale = QLocale::system();
    const QString totalText = locale.toString(total) + (overflowed ? QStringLiteral("+") : QString());
    QString text;
    if (current > 0)
    {
        text = tr("%1 of %2").arg(locale.toString(current), totalText);
    }
    else
    {
        // The plural form needs the number, which leaves no room for the plus sign.
        text = overflowed ? tr("%1 matches").arg(totalText) : tr("%Ln matches", nullptr, total);
    }
    const QString explanation =
        overflowed ? tr("There can be more matches: this number is a lower bound. The position of the current match is "
                        "shown only for the first ones. The overview rail still marks every part of the log that has a "
                        "match.")
                   : QString();
    ShowResult(Result::Matches, text, explanation);
}

void FindRecordWidget::ShowInvalidPattern(const QString &reason)
{
    const bool isRegex = Query().mode == FindMode::Regex;
    ShowResult(Result::InvalidPattern, isRegex ? tr("Invalid regex") : tr("Invalid pattern"), reason);
}

void FindRecordWidget::ClearResult()
{
    ShowResult(Result::None, QString());
}

void FindRecordWidget::ShowResult(Result result, const QString &text, const QString &explanation)
{
    mResult = result;
    mMatchCountLabel->setText(text);
    mMatchCountLabel->setToolTip(explanation);
    // A tooltip needs a mouse, so a screen reader gets the explanation with the text.
    mMatchCountLabel->setAccessibleName(explanation.isEmpty() ? text : tr("%1: %2").arg(text, explanation));
    RefreshResultColor();

    const bool hasMatches = result == Result::Matches;
    if (!hasMatches && (mButtonPrevious->hasFocus() || mButtonNext->hasFocus()))
    {
        // A disabled button gives the focus to the next widget, which is outside of the bar.
        mEdit->setFocus();
    }
    mButtonPrevious->setEnabled(hasMatches);
    mButtonNext->setEnabled(hasMatches);
}

void FindRecordWidget::RefreshResultColor()
{
    QPalette colors;
    if (mResult == Result::NoMatch || mResult == Result::InvalidPattern)
    {
        const QColor surface = palette().color(QPalette::Window);
        colors.setColor(QPalette::WindowText, QColor(ThemeControl::ErrorTextColorHex(surface)));
    }
    // A palette without own colors takes all of them from the bar.
    mMatchCountLabel->setPalette(colors);
}

void FindRecordWidget::RefreshResultWidth()
{
    const QLocale locale = QLocale::system();
    const QFontMetrics metrics = mMatchCountLabel->fontMetrics();
    int width = 0;
    for (const QString &text : {
             tr("%1 of %2").arg(locale.toString(WIDE_POSITION), locale.toString(WIDE_TOTAL)),
             tr("No matches"),
             tr("Invalid regex"),
             tr("Invalid pattern"),
         })
    {
        width = std::max(width, metrics.horizontalAdvance(text));
    }
    mMatchCountLabel->setMinimumWidth(width);
}

void FindRecordWidget::BumpMatchCountDebounce()
{
    if (mEdit->text().isEmpty())
    {
        return;
    }
    // Keep a running wait as it is. Rows can arrive faster than it runs out.
    if (mMatchCountTimer->isActive() && mMatchCountMaxAgeTimer->isActive())
    {
        return;
    }
    mMatchCountTimer->start();
    if (!mMatchCountMaxAgeTimer->isActive())
    {
        mMatchCountMaxAgeTimer->start();
    }
}

FindQuery FindRecordWidget::Query() const
{
    FindMode mode = FindMode::Text;
    if (mRegexAction->isChecked())
    {
        mode = FindMode::Regex;
    }
    else if (mWildcardsAction->isChecked())
    {
        mode = FindMode::Wildcard;
    }
    return {.text = mEdit->text(), .mode = mode, .caseSensitive = true};
}

void FindRecordWidget::RestoreQuery(const FindQuery &query)
{
    ClearResult();
    // Set the mode before the text, so that the signal of the text already sees it.
    mWildcardsAction->setChecked(query.mode == FindMode::Wildcard);
    mRegexAction->setChecked(query.mode == FindMode::Regex);
    mEdit->setText(query.text);
    // The text can be the same as before. Then it sends no signal, but the matches still have to be counted.
    BumpMatchCountDebounce();
}

void FindRecordWidget::CancelPendingMatchCountRequest()
{
    mMatchCountTimer->stop();
    mMatchCountMaxAgeTimer->stop();
}

void FindRecordWidget::DismissBar()
{
    for (QWidget *p = parentWidget(); p != nullptr; p = p->parentWidget())
    {
        if (auto *dock = qobject_cast<QDockWidget *>(p))
        {
            dock->close();
            return;
        }
    }
    qWarning() << "FindRecordWidget::DismissBar: no QDockWidget ancestor; Escape is a no-op in this configuration";
}

void FindRecordWidget::keyPressEvent(QKeyEvent *event)
{
    // The filter takes the key first while the cursor is in the search field.
    if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter)
    {
        if (event->modifiers().testFlag(Qt::ShiftModifier))
        {
            FindPrevious();
        }
        else
        {
            FindNext();
        }
        event->accept();
        return;
    }
    QWidget::keyPressEvent(event);
}

bool FindRecordWidget::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == mEdit && event->type() == QEvent::KeyPress)
    {
        auto *ke = static_cast<QKeyEvent *>(event); // NOLINT(cppcoreguidelines-pro-type-static-cast-downcast)
        if (ke->key() == Qt::Key_Return || ke->key() == Qt::Key_Enter)
        {
            if (ke->modifiers().testFlag(Qt::ShiftModifier))
            {
                FindPrevious();
            }
            else
            {
                FindNext();
            }
            return true;
        }
    }
    return QWidget::eventFilter(watched, event);
}

void FindRecordWidget::FindNext()
{
    if (mEdit->text().isEmpty())
    {
        return;
    }
    emit FindRecords(Query(), true);
}

void FindRecordWidget::FindPrevious()
{
    if (mEdit->text().isEmpty())
    {
        return;
    }
    emit FindRecords(Query(), false);
}

void FindRecordWidget::RequestMatchCountSoon()
{
    if (mEdit->text().isEmpty())
    {
        // There is nothing to wait for. The signal lets the marks of the last search go away too.
        mMatchCountTimer->stop();
        mMatchCountMaxAgeTimer->stop();
        ClearResult();
        emit MatchCountRequested(Query());
        return;
    }
    mMatchCountTimer->start();
    if (!mMatchCountMaxAgeTimer->isActive())
    {
        mMatchCountMaxAgeTimer->start();
    }
}

void FindRecordWidget::changeEvent(QEvent *event)
{
    QWidget::changeEvent(event);
    switch (event->type())
    {
    case QEvent::StyleChange:
    case QEvent::FontChange:
        RefreshResultWidth();
        [[fallthrough]];
    case QEvent::PaletteChange:
    case QEvent::ApplicationPaletteChange:
        RefreshResultColor();
        RefreshArrowIcons();
        break;
    default:
        break;
    }
}

bool FindRecordWidget::event(QEvent *event)
{
    if (event->type() == QEvent::DevicePixelRatioChange)
    {
        RefreshArrowIcons();
    }
    return QWidget::event(event);
}

void FindRecordWidget::RefreshArrowIcons()
{
    // The buttons are flat, so the arrows lie on the surface of the bar.
    const QColor color = palette().color(QPalette::Active, QPalette::WindowText);
    const int sizePx = ArrowIconPixels(this);
    const qreal dpr = devicePixelRatioF();
    mButtonPrevious->setIcon(MakeArrowIcon(sizePx, /*pointingUp=*/true, color, dpr));
    mButtonNext->setIcon(MakeArrowIcon(sizePx, /*pointingUp=*/false, color, dpr));
}

void FindRecordWidget::EmitMatchCountRequest()
{
    // Both timers can run out at the same time, and then stopping the other one is too late.
    if (mEmittingMatchCountRequest)
    {
        return;
    }
    mEmittingMatchCountRequest = true;
    mMatchCountTimer->stop();
    mMatchCountMaxAgeTimer->stop();
    emit MatchCountRequested(Query());
    mEmittingMatchCountRequest = false;
}
