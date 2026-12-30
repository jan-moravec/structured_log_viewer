#include "views/open_failure_strip.hpp"

#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QPushButton>
#include <QStringList>
#include <QStyle>
#include <QToolButton>
#include <QtGlobal>
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
#include <QAccessible>
#endif

#include <algorithm>
#include <cstddef>

namespace
{

constexpr int MARGIN_H = 4;
constexpr int MARGIN_V = 2;
constexpr int SPACING = 6;

} // namespace

OpenFailureStrip::OpenFailureStrip(QWidget *parent)
    : QWidget(parent),
      mText(new QLabel(this)),
      mTemplates(new QPushButton(tr("Regex Templates\u2026"), this)),
      mOpenFile(new QPushButton(tr("Open Another File\u2026"), this)),
      mChangeAddress(new QPushButton(tr("Change Address\u2026"), this))
{
    setObjectName(QStringLiteral("openFailureStrip"));
    auto *const icon = new QLabel(this);
    const int size = style()->pixelMetric(QStyle::PM_SmallIconSize, nullptr, this);
    icon->setPixmap(style()->standardIcon(QStyle::SP_MessageBoxWarning, nullptr, this).pixmap(size, size));

    mText->setObjectName(QStringLiteral("openFailureLabel"));
    // The names of files and the messages can contain anything.
    mText->setTextFormat(Qt::PlainText);
    mText->setWordWrap(true);
    mText->setTextInteractionFlags(Qt::TextSelectableByMouse);
    mTemplates->setObjectName(QStringLiteral("openFailureTemplatesButton"));
    mOpenFile->setObjectName(QStringLiteral("openFailureOpenButton"));
    mChangeAddress->setObjectName(QStringLiteral("openFailureAddressButton"));
    connect(mTemplates, &QPushButton::clicked, this, &OpenFailureStrip::regexTemplatesRequested);
    connect(mOpenFile, &QPushButton::clicked, this, &OpenFailureStrip::openAnotherFileRequested);
    connect(mChangeAddress, &QPushButton::clicked, this, &OpenFailureStrip::changeAddressRequested);

    // The log of the tab can go on, so nothing else may ever take the strip away.
    auto *const close = new QToolButton(this);
    close->setObjectName(QStringLiteral("openFailureCloseButton"));
    close->setIcon(style()->standardIcon(QStyle::SP_TitleBarCloseButton, nullptr, this));
    close->setAutoRaise(true);
    close->setToolTip(tr("Close"));
    close->setAccessibleName(tr("Close"));
    connect(close, &QToolButton::clicked, this, &OpenFailureStrip::closeRequested);

    auto *const layout = new QHBoxLayout(this);
    layout->setContentsMargins(MARGIN_H, MARGIN_V, MARGIN_H, MARGIN_V);
    layout->setSpacing(SPACING);
    layout->addWidget(icon, 0, Qt::AlignTop);
    layout->addWidget(mText, 1);
    layout->addWidget(mTemplates, 0, Qt::AlignTop);
    layout->addWidget(mOpenFile, 0, Qt::AlignTop);
    layout->addWidget(mChangeAddress, 0, Qt::AlignTop);
    layout->addWidget(close, 0, Qt::AlignTop);
    hide();
}

void OpenFailureStrip::Show(const std::vector<OpenFailure> &failures)
{
    if (failures.empty())
    {
        mText->clear();
        hide();
        return;
    }

    QStringList lines;
    const int count = static_cast<int>(failures.size());
    for (int i = 0; i < std::min(count, MAX_LINES); ++i)
    {
        lines.append(failures[static_cast<std::size_t>(i)].Text());
    }
    if (count > MAX_LINES)
    {
        lines.append(tr("and %n more", nullptr, count - MAX_LINES));
    }

    const auto has = [&failures](auto... kinds) {
        return std::ranges::any_of(failures, [kinds...](const OpenFailure &failure) {
            return ((failure.kind == kinds) || ...);
        });
    };
    mTemplates->setVisible(has(OpenFailure::Kind::UnknownFormat));
    mOpenFile->setVisible(
        has(OpenFailure::Kind::File,
            OpenFailure::Kind::UnknownFormat,
            OpenFailure::Kind::FollowedFile,
            OpenFailure::Kind::StandardInput)
    );
    mChangeAddress->setVisible(has(OpenFailure::Kind::Listener));

    const QString text = lines.join(QLatin1Char('\n'));
    const bool isNew = text != mText->text();
    mText->setText(text);
    show();
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
    if (isNew)
    {
        QAccessibleAnnouncementEvent event(this, text);
        QAccessible::updateAccessibility(&event);
    }
#else
    Q_UNUSED(isNew);
#endif
}
