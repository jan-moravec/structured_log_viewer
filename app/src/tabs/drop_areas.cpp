#include "tabs/drop_areas.hpp"

#include "session/input_files.hpp"

#include <QApplication>
#include <QBoxLayout>
#include <QDragEnterEvent>
#include <QDragLeaveEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QFrame>
#include <QLabel>
#include <QMimeData>

#include <initializer_list>
#include <limits>

namespace logapp
{

namespace
{

constexpr int MARGIN = 12;

/** A narrower window shows the areas one above the other. */
constexpr int SIDE_BY_SIDE_WIDTH = 600;

constexpr int FRAME_WIDTH = 1;
constexpr int TARGET_FRAME_WIDTH = 4;

/** How much larger the title of an area is than the usual text. */
constexpr qreal TITLE_SCALE = 1.4;

} // namespace

DropAreas::DropAreas(QWidget *window)
    : QWidget(window), mLayout(new QBoxLayout(QBoxLayout::LeftToRight, this))
{
    setObjectName(QStringLiteral("dropAreas"));
    setAcceptDrops(true);
    // The log behind must not show through the text.
    setAutoFillBackground(true);
    mLayout->setContentsMargins(MARGIN, MARGIN, MARGIN, MARGIN);
    mLayout->setSpacing(MARGIN);

    for (Area *const area : {&mOpen, &mAdd})
    {
        area->frame = new QFrame(this);
        area->frame->setFrameShape(QFrame::Box);
        area->frame->setFrameShadow(QFrame::Plain);
        area->frame->setAutoFillBackground(true);
        area->title = new QLabel(area->frame);
        area->note = new QLabel(area->frame);
        QFont font = area->title->font();
        font.setBold(true);
        font.setPointSizeF(font.pointSizeF() * TITLE_SCALE);
        area->title->setFont(font);
        auto *const layout = new QVBoxLayout(area->frame);
        layout->addStretch();
        for (QLabel *const label : {area->title, area->note})
        {
            label->setAlignment(Qt::AlignCenter);
            label->setWordWrap(true);
            layout->addWidget(label);
        }
        layout->addStretch();
        mLayout->addWidget(area->frame, 1);
    }
    mOpen.frame->setObjectName(QStringLiteral("dropAreaOpen"));
    mAdd.frame->setObjectName(QStringLiteral("dropAreaAdd"));
    mAdd.mode = SessionOpener::Mode::AddToTab;
    mAdd.title->setText(tr("Add to This Log"));
    mAdd.note->setText(tr("Merges the rows into one table"));
    Highlight(nullptr);
    hide();
}

void DropAreas::Offer(const QStringList &files, const LogSession &session, const QRect &place)
{
    const SortedInputFiles input = SortInputFiles(files);
    const bool hasConfiguration = !input.configurations.isEmpty();
    const bool isEmpty = SessionOpener::HasNoLogToKeep(session);
    // A configuration or a session decides itself where it goes.
    const bool canAdd = !hasConfiguration && !isEmpty && SessionOpener::TakesMoreFiles(session);

    QString title;
    if (hasConfiguration && input.logs.isEmpty())
    {
        title = tr("Load Configuration or Session");
    }
    else if (isEmpty)
    {
        title = tr("Open");
    }
    else
    {
        title = tr("Open in New Tab");
    }
    mOpen.title->setText(title);
    mOpen.note->hide();
    mAdd.frame->setVisible(canAdd);

    Highlight(nullptr);
    setGeometry(place);
    raise();
    show();
    // Some systems report no end of a drag that was cancelled.
    qApp->installEventFilter(this);
}

bool DropAreas::eventFilter(QObject *watched, QEvent *event)
{
    // The mouse does not report moves during a drag, so the drag is over.
    if (event->type() == QEvent::MouseMove || (event->type() == QEvent::WindowDeactivate && watched == parentWidget()))
    {
        hide();
    }
    return QWidget::eventFilter(watched, event);
}

void DropAreas::dragEnterEvent(QDragEnterEvent *event)
{
    if (SessionOpener::AcceptsDrop(*event->mimeData()))
    {
        Highlight(AreaAt(event->position().toPoint()));
        event->acceptProposedAction();
    }
}

void DropAreas::dragMoveEvent(QDragMoveEvent *event)
{
    Highlight(AreaAt(event->position().toPoint()));
    event->acceptProposedAction();
}

void DropAreas::dragLeaveEvent(QDragLeaveEvent *event)
{
    event->accept();
    hide();
}

void DropAreas::dropEvent(QDropEvent *event)
{
    const Area *const area = AreaAt(event->position().toPoint());
    const SessionOpener::Mode mode = area != nullptr ? area->mode : SessionOpener::Mode::NewTab;
    const QStringList files = SessionOpener::DroppedFiles(*event->mimeData());
    event->acceptProposedAction();
    // Opening can ask a question, and the areas must not be behind it.
    hide();
    emit dropped(files, mode);
}

void DropAreas::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    mLayout->setDirection(width() < SIDE_BY_SIDE_WIDTH ? QBoxLayout::TopToBottom : QBoxLayout::LeftToRight);
}

void DropAreas::hideEvent(QHideEvent *event)
{
    qApp->removeEventFilter(this);
    QWidget::hideEvent(event);
}

const DropAreas::Area *DropAreas::AreaAt(const QPoint &point) const
{
    const Area *nearest = nullptr;
    int least = std::numeric_limits<int>::max();
    for (const Area *const area : {&mOpen, &mAdd})
    {
        // A hidden area keeps the place it had before.
        if (area->frame->isHidden())
        {
            continue;
        }
        if (area->frame->geometry().contains(point))
        {
            return area;
        }
        if (const int distance = (area->frame->geometry().center() - point).manhattanLength(); distance < least)
        {
            nearest = area;
            least = distance;
        }
    }
    return nearest;
}

void DropAreas::Highlight(const Area *target)
{
    const auto paint = [target](const Area &area) {
        // The wider frame marks the target as well as the color.
        const bool isTarget = &area == target;
        area.frame->setLineWidth(isTarget ? TARGET_FRAME_WIDTH : FRAME_WIDTH);
        area.frame->setBackgroundRole(isTarget ? QPalette::Highlight : QPalette::Base);
        area.frame->setForegroundRole(isTarget ? QPalette::HighlightedText : QPalette::Text);
        for (QLabel *const label : {area.title, area.note})
        {
            label->setForegroundRole(isTarget ? QPalette::HighlightedText : QPalette::Text);
        }
    };
    paint(mOpen);
    paint(mAdd);
}

} // namespace logapp
