#include "dialogs/about_dialog.hpp"

#include <QApplication>
#include <QClipboard>
#include <QDialogButtonBox>
#include <QEvent>
#include <QFont>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QLatin1Char>
#include <QPushButton>
#include <QStringList>
#include <QStyle>
#include <QSysInfo>
#include <QVBoxLayout>

namespace logapp
{

namespace
{

/** The title stands out by being this many points larger than the other text. */
constexpr int TITLE_POINT_BUMP = 4;
constexpr int COLUMN_GAP_PX = 16;

} // namespace

AboutDialog::AboutDialog(QWidget *parent)
    : QDialog(parent), mIcon(new QLabel(this))
{
    setObjectName(QStringLiteral("aboutDialog"));
    setWindowTitle(tr("About Structured Log Viewer"));

    mIcon->setObjectName(QStringLiteral("aboutIcon"));
    mIcon->setAlignment(Qt::AlignTop);
    RefreshIcon();

    auto *const title = new QLabel(tr("Structured Log Viewer"), this);
    title->setObjectName(QStringLiteral("aboutTitle"));
    QFont titleFont = title->font();
    titleFont.setBold(true);
    titleFont.setPointSize(title->fontInfo().pointSize() + TITLE_POINT_BUMP);
    title->setFont(titleFont);

    auto *const details = new QLabel(Details(), this);
    details->setObjectName(QStringLiteral("aboutDetails"));
    details->setTextFormat(Qt::PlainText);
    details->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);

    auto *const license = new QLabel(
        tr("Free software under the MIT License. The licenses of the libraries that it uses come with the program."),
        this
    );
    license->setObjectName(QStringLiteral("aboutLicense"));
    license->setWordWrap(true);

    auto *const buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    QPushButton *const copy = buttons->addButton(tr("&Copy"), QDialogButtonBox::ActionRole);
    copy->setObjectName(QStringLiteral("aboutCopyButton"));
    copy->setToolTip(tr("Copy the versions, for example for a bug report."));
    connect(copy, &QPushButton::clicked, this, [] { QApplication::clipboard()->setText(Details()); });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    auto *const texts = new QVBoxLayout();
    texts->addWidget(title);
    texts->addWidget(details);
    texts->addWidget(license);
    texts->addStretch(1);

    auto *const columns = new QHBoxLayout();
    columns->setSpacing(COLUMN_GAP_PX);
    columns->addWidget(mIcon);
    columns->addLayout(texts, 1);

    auto *const layout = new QVBoxLayout(this);
    layout->addLayout(columns, 1);
    layout->addWidget(buttons);
}

QString AboutDialog::Details()
{
    const QStringList lines{
        tr("Version %1").arg(QCoreApplication::applicationVersion()),
        tr("Qt %1").arg(QString::fromLatin1(qVersion())),
        tr("System: %1, %2").arg(QSysInfo::prettyProductName(), QSysInfo::currentCpuArchitecture()),
    };
    return lines.join(QLatin1Char('\n'));
}

bool AboutDialog::event(QEvent *event)
{
    // A window changes the icon of the program with the theme.
    if (event->type() == QEvent::ApplicationWindowIconChange || event->type() == QEvent::WindowIconChange)
    {
        RefreshIcon();
    }
    return QDialog::event(event);
}

void AboutDialog::RefreshIcon()
{
    const int size = 2 * style()->pixelMetric(QStyle::PM_LargeIconSize, nullptr, this);
    mIcon->setPixmap(QApplication::windowIcon().pixmap(size));
}

} // namespace logapp
