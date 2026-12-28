#include "views/start_page.hpp"

#include "session/recent_session_list.hpp"
#include "session/session_history_manager.hpp"
#include "support/menu_text.hpp"

#include <QAbstractButton>
#include <QAction>
#include <QBoxLayout>
#include <QDate>
#include <QDateTime>
#include <QDir>
#include <QEvent>
#include <QFileInfo>
#include <QFont>
#include <QFontMetrics>
#include <QGridLayout>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLabel>
#include <QLocale>
#include <QMenu>
#include <QPainter>
#include <QPalette>
#include <QPushButton>
#include <QRect>
#include <QRectF>
#include <QShowEvent>
#include <QStringList>
#include <QStyle>
#include <QStyleOptionFocusRect>
#include <QTextOption>

#include <algorithm>
#include <utility>

namespace
{

constexpr int MARGIN_PX = 24;

/** The space at the left and right of a page that is too narrow for its buttons. */
constexpr int NARROW_MARGIN_PX = 4;
constexpr int SECTION_SPACING_PX = 20;
constexpr int BUTTON_SPACING_PX = 8;

/** The number of recent sessions on the page. The menu has all of them. */
constexpr int SHOWN_SESSIONS = 5;

/** The space around the text of a session, and between its parts. */
constexpr int SESSION_PADDING_PX = 4;
constexpr int SESSION_GAP_PX = 16;

/** The widest a session gets, in average letters. A longer name or folder is shortened. */
constexpr int SESSION_LETTERS = 80;

constexpr int SHORTCUTS_PER_ROW = 3;
constexpr int SHORTCUT_GAP_PX = 12;
constexpr int SHORTCUT_GROUP_GAP_PX = 32;

constexpr qreal TITLE_SCALE = 1.5;

/** The text of an action without the marks for access keys, which would compete with those of the menus. */
QString TextOf(const QAction *action)
{
    QString text = action->text();
    const QString placeholder(QChar(0x1A));
    text.replace(QStringLiteral("&&"), placeholder);
    text.remove(QLatin1Char('&'));
    return text.replace(placeholder, QStringLiteral("&"));
}

/** Says when a session was used: the time if it was today, and otherwise the day. */
QString FormatDay(qint64 millisecondsSinceEpoch)
{
    if (millisecondsSinceEpoch <= 0)
    {
        return {};
    }
    const QDateTime time = QDateTime::fromMSecsSinceEpoch(millisecondsSinceEpoch);
    const qint64 days = time.date().daysTo(QDate::currentDate());
    if (days == 0)
    {
        return StartPage::tr("today %1").arg(time.toString(QStringLiteral("HH:mm")));
    }
    return days == 1 ? StartPage::tr("yesterday") : time.toString(QStringLiteral("yyyy-MM-dd"));
}

QFont Scaled(QFont font, qreal scale)
{
    if (font.pointSizeF() > 0)
    {
        font.setPointSizeF(font.pointSizeF() * scale);
    }
    else
    {
        font.setPixelSize(qRound(font.pixelSize() * scale));
    }
    return font;
}

} // namespace

/**
 * One recent session: its name, when it was used, and where it is. The whole line is a button.
 *
 * The parts are painted by hand, so that they line up with those of the other sessions and a long one is shortened.
 */
class RecentSessionButton : public QAbstractButton
{
public:
    explicit RecentSessionButton(QWidget *parent)
        : QAbstractButton(parent)
    {
        setFocusPolicy(Qt::StrongFocus);
        setCursor(Qt::PointingHandCursor);
        setAttribute(Qt::WA_Hover);
    }

    void Show(const RecentSessionEntry &entry)
    {
        mUuid = entry.uuid;
        mName = logapp::RecentSessionName(entry);
        mDay = FormatDay(entry.timestampMsEpoch);
        mIsMissing = logapp::IsFileMissing(entry);
        const bool isStream = entry.kind == RecentSessionEntry::Kind::NetworkStream;
        mPlace = isStream ? QString() : QDir::toNativeSeparators(QFileInfo(entry.primaryLocator).path());
        if (mIsMissing)
        {
            mPlace = StartPage::tr("File not found: %1").arg(mPlace);
        }
        // Screen readers read the text of a button.
        setText(logapp::LiteralMenuText(mName));
        setAccessibleDescription(QStringList{mDay, mPlace}.join(QStringLiteral(", ")));
        setToolTip(
            mIsMissing ? StartPage::tr("%1\nThe file does not exist any more.").arg(entry.primaryLocator)
                       : entry.primaryLocator
        );
        update();
    }

    [[nodiscard]] QString Uuid() const
    {
        return mUuid;
    }

    [[nodiscard]] QSize sizeHint() const override
    {
        const QFontMetrics metrics = fontMetrics();
        return {metrics.averageCharWidth() * SESSION_LETTERS, metrics.height() + (2 * SESSION_PADDING_PX)};
    }

    [[nodiscard]] QSize minimumSizeHint() const override
    {
        return {0, sizeHint().height()};
    }

protected:
    void keyPressEvent(QKeyEvent *event) override
    {
        if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter)
        {
            click();
            return;
        }
        QAbstractButton::keyPressEvent(event);
    }

    void paintEvent(QPaintEvent * /*event*/) override
    {
        QPainter painter(this);
        const QPalette colors = palette();
        if (underMouse())
        {
            painter.fillRect(rect(), colors.color(QPalette::AlternateBase));
        }
        if (hasFocus())
        {
            QStyleOptionFocusRect option;
            option.initFrom(this);
            option.backgroundColor = colors.color(QPalette::Base);
            style()->drawPrimitive(QStyle::PE_FrameFocusRect, &option, &painter, this);
        }

        const QFontMetrics metrics = fontMetrics();
        const QRect content = rect().adjusted(SESSION_PADDING_PX, 0, -SESSION_PADDING_PX, 0);
        // Every line reserves the same width for the day, so that the parts line up.
        const int dayWidth = std::max(
            metrics.horizontalAdvance(QStringLiteral("0000-00-00")),
            metrics.horizontalAdvance(StartPage::tr("today %1").arg(QStringLiteral("00:00")))
        );
        const int rest = std::max(0, content.width() - dayWidth - (2 * SESSION_GAP_PX));
        const int nameWidth = rest / 2;
        const auto draw = [&](int x, int width, const QString &text, Qt::TextElideMode mode) {
            const QRect area(x, content.top(), width, content.height());
            QTextOption option(isRightToLeft() ? Qt::AlignRight : Qt::AlignLeft);
            option.setAlignment(option.alignment().setFlag(Qt::AlignVCenter));
            option.setWrapMode(QTextOption::NoWrap);
            painter.drawText(
                QRectF(QStyle::visualRect(layoutDirection(), content, area)),
                metrics.elidedText(text, mode, width),
                option
            );
        };
        const QColor muted = colors.color(QPalette::PlaceholderText);
        painter.setPen(mIsMissing ? muted : colors.color(QPalette::Text));
        draw(content.left(), nameWidth, mName, Qt::ElideMiddle);
        painter.setPen(muted);
        draw(content.left() + nameWidth + SESSION_GAP_PX, dayWidth, mDay, Qt::ElideRight);
        // The reason comes before the folder, so the end is what may be cut.
        draw(
            content.right() + 1 - (rest - nameWidth),
            rest - nameWidth,
            mPlace,
            mIsMissing ? Qt::ElideRight : Qt::ElideMiddle
        );
    }

private:
    QString mUuid;
    QString mName;
    QString mDay;
    QString mPlace;
    bool mIsMissing = false;
};

StartPage::StartPage(const Content &content, QWidget *parent)
    : QWidget(parent),
      mHistory(content.history),
      mTitle(new QLabel(tr("Open a log file"), this)),
      mHint(new QLabel(tr("Drop a file here, or choose one."), this)),
      mButtons(new QWidget(this)),
      mButtonLayout(new QBoxLayout(QBoxLayout::LeftToRight, mButtons))
{
    setObjectName(QStringLiteral("startPage"));
    setAccessibleName(tr("Start page"));
    // The page covers the table and looks like the empty table.
    setBackgroundRole(QPalette::Base);
    setAutoFillBackground(true);

    mTitle->setObjectName(QStringLiteral("startPageTitle"));
    mTitle->setForegroundRole(QPalette::Text);
    mHint->setObjectName(QStringLiteral("startPageHint"));
    mHint->setForegroundRole(QPalette::Text);

    mButtonLayout->setContentsMargins(0, 0, 0, 0);
    mButtonLayout->setSpacing(BUTTON_SPACING_PX);
    for (QAction *const action : content.open)
    {
        QPushButton *const button = CreateOpenButton(action);
        mButtonLayout->addWidget(button);
        if (focusProxy() == nullptr)
        {
            setFocusProxy(button);
        }
    }
    mRecent = CreateRecentSessions(content.recentSessions);
    mShortcuts = CreateShortcuts(content.shortcuts);

    auto *const layout = new QVBoxLayout(this);
    layout->setContentsMargins(MARGIN_PX, MARGIN_PX, MARGIN_PX, MARGIN_PX);
    layout->setSpacing(SECTION_SPACING_PX);
    layout->addStretch(1);
    for (QWidget *const section :
         {static_cast<QWidget *>(mTitle), static_cast<QWidget *>(mHint), mButtons, mRecent, mShortcuts})
    {
        layout->addWidget(section, 0, Qt::AlignHCenter);
    }
    layout->addStretch(1);

    if (mHistory != nullptr)
    {
        connect(mHistory, &SessionHistoryManager::changed, this, [this] {
            // The page looks for them when it is shown.
            if (isVisible())
            {
                ListRecentSessions();
            }
        });
    }
    UpdateFonts();
    ListRecentSessions();
}

QPushButton *StartPage::CreateOpenButton(QAction *action)
{
    auto *const button = new QPushButton(mButtons);
    button->setObjectName(action->objectName() + QStringLiteral("Button"));
    // Outside a dialog, the Enter key presses only such a button.
    button->setAutoDefault(true);
    const auto follow = [this, action, button] {
        button->setText(logapp::LiteralMenuText(TextOf(action)));
        button->setIcon(action->icon());
        button->setToolTip(action->toolTip());
        button->setEnabled(action->isEnabled());
        Arrange();
    };
    follow();
    connect(action, &QAction::changed, button, follow);
    connect(button, &QPushButton::clicked, action, &QAction::trigger);
    return button;
}

QWidget *StartPage::CreateRecentSessions(QMenu *all)
{
    auto *const section = new QWidget(this);
    section->setObjectName(QStringLiteral("startPageRecentSessions"));
    auto *const layout = new QVBoxLayout(section);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    mRecentTitle = new QLabel(tr("Recent sessions"), section);
    mRecentTitle->setForegroundRole(QPalette::Text);
    mRecentTitle->setContentsMargins(SESSION_PADDING_PX, 0, SESSION_PADDING_PX, SESSION_PADDING_PX);
    layout->addWidget(mRecentTitle);
    for (int index = 0; index < SHOWN_SESSIONS; ++index)
    {
        auto *const session = new RecentSessionButton(section);
        session->setObjectName(QStringLiteral("startPageSession%1").arg(index));
        connect(session, &QAbstractButton::clicked, this, [this, session] { emit sessionChosen(session->Uuid()); });
        layout->addWidget(session);
        mSessions.append(session);
    }
    mAllSessions = new QPushButton(tr("All Recent Sessions"), section);
    mAllSessions->setObjectName(QStringLiteral("startPageAllSessions"));
    mAllSessions->setFlat(true);
    mAllSessions->setAutoDefault(true);
    mAllSessions->setMenu(all);
    layout->addWidget(mAllSessions, 0, Qt::AlignRight);
    return section;
}

QWidget *StartPage::CreateShortcuts(const QList<QAction *> &actions)
{
    auto *const section = new QWidget(this);
    section->setObjectName(QStringLiteral("startPageShortcuts"));
    auto *const layout = new QGridLayout(section);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setHorizontalSpacing(SHORTCUT_GAP_PX);
    // An empty column separates two shortcuts of a row.
    constexpr int COLUMNS = 3;
    int position = 0;
    for (const QAction *const action : actions)
    {
        auto *const key = new QLabel(section);
        key->setForegroundRole(QPalette::PlaceholderText);
        auto *const text = new QLabel(section);
        text->setForegroundRole(QPalette::Text);
        for (QLabel *const label : {key, text})
        {
            label->setTextFormat(Qt::PlainText);
        }
        const auto follow = [action, key, text] {
            key->setText(action->shortcut().toString(QKeySequence::NativeText));
            text->setText(TextOf(action));
        };
        follow();
        connect(action, &QAction::changed, section, follow);
        const int row = position / SHORTCUTS_PER_ROW;
        const int column = (position % SHORTCUTS_PER_ROW) * COLUMNS;
        layout->addWidget(key, row, column);
        layout->addWidget(text, row, column + 1);
        if (column > 0)
        {
            layout->setColumnMinimumWidth(column - 1, SHORTCUT_GROUP_GAP_PX);
        }
        ++position;
    }
    return section;
}

void StartPage::UpdateFonts()
{
    QFont title = Scaled(font(), TITLE_SCALE);
    title.setBold(true);
    mTitle->setFont(title);
    QFont heading = font();
    heading.setBold(true);
    mRecentTitle->setFont(heading);
}

void StartPage::ListRecentSessions()
{
    QList<RecentSessionEntry> entries;
    if (mHistory != nullptr)
    {
        entries = logapp::OnePerLiveSource(mHistory->List());
    }
    mSessionCount = std::min(entries.size(), mSessions.size());
    for (qsizetype index = 0; index < mSessionCount; ++index)
    {
        mSessions[index]->Show(entries[index]);
    }
    Arrange();
}

void StartPage::Arrange()
{
    // The actions can change before the constructor is done.
    if (layout() == nullptr)
    {
        return;
    }
    int widest = 0;
    int widthInOneRow = 0;
    int tallest = 0;
    int stacked = 0;
    const QList<QPushButton *> buttons = mButtons->findChildren<QPushButton *>();
    for (const QPushButton *const button : buttons)
    {
        const QSize size = button->sizeHint();
        widest = std::max(widest, size.width());
        widthInOneRow += size.width() + BUTTON_SPACING_PX;
        tallest = std::max(tallest, size.height());
        stacked += size.height() + BUTTON_SPACING_PX;
    }
    const int sides = widest + (2 * MARGIN_PX) <= contentsRect().width() ? MARGIN_PX : NARROW_MARGIN_PX;
    layout()->setContentsMargins(sides, MARGIN_PX, sides, MARGIN_PX);
    const QRect space = contentsRect().adjusted(sides, MARGIN_PX, -sides, -MARGIN_PX);
    const bool fitsInOneRow = widthInOneRow - BUTTON_SPACING_PX <= space.width();
    mButtonLayout->setDirection(fitsInOneRow ? QBoxLayout::LeftToRight : QBoxLayout::TopToBottom);

    int left = space.height() - (fitsInOneRow ? tallest : stacked - BUTTON_SPACING_PX);
    // Takes the space for a part if there is enough.
    const auto take = [&left](int height) {
        const bool fits = height + SECTION_SPACING_PX <= left;
        left -= fits ? height + SECTION_SPACING_PX : 0;
        return fits;
    };
    const auto showIfItFits = [&](QWidget *part) {
        const QSize size = part->sizeHint();
        const bool fits = size.width() <= space.width() && take(size.height());
        part->setVisible(fits);
        return fits;
    };
    const bool hasTexts = showIfItFits(mTitle) && showIfItFits(mHint);
    if (!hasTexts)
    {
        mHint->hide();
    }

    const int frame = mRecentTitle->sizeHint().height() + mAllSessions->sizeHint().height();
    const int sessionHeight = mSessions.first()->sizeHint().height();
    const qsizetype room = std::max(0, left - SECTION_SPACING_PX - frame) / sessionHeight;
    const qsizetype sessions = hasTexts ? std::min(room, mSessionCount) : 0;
    for (qsizetype index = 0; index < mSessions.size(); ++index)
    {
        mSessions[index]->setVisible(index < sessions);
    }
    mRecent->setVisible(sessions > 0);
    if (sessions > 0)
    {
        take(frame + (static_cast<int>(sessions) * sessionHeight));
    }

    if (hasTexts && sessions == mSessionCount)
    {
        showIfItFits(mShortcuts);
    }
    else
    {
        mShortcuts->hide();
    }
}

void StartPage::changeEvent(QEvent *event)
{
    QWidget::changeEvent(event);
    if ((event->type() == QEvent::FontChange || event->type() == QEvent::StyleChange) && layout() != nullptr)
    {
        UpdateFonts();
        Arrange();
    }
}

void StartPage::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    Arrange();
}

void StartPage::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    ListRecentSessions();
}
