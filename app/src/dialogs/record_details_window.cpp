#include "dialogs/record_details_window.hpp"

#include "support/close_on_escape.hpp"
#include "views/record_details_widget.hpp"

#include <QVBoxLayout>

namespace logapp
{

namespace
{
constexpr int WINDOW_INITIAL_WIDTH = 520;
constexpr int WINDOW_INITIAL_HEIGHT = 600;
} // namespace

RecordDetailsWindow::RecordDetailsWindow(
    const RecordDetailsContent &content, RememberedState &remembered, QWidget *parent
)
    : QWidget(parent, Qt::Window)
{
    setObjectName(QStringLiteral("RecordDetailWindow"));
    // Self-delete on close so the owner's tracker self-cleans via
    // `destroyed`. Parent-destruction also fires `destroyed`, so the
    // tracker is correct on both teardown paths.
    setAttribute(Qt::WA_DeleteOnClose);

    const QString titleSummary = content.valid && !content.summary.isEmpty() ? content.summary : tr("Record Details");
    setWindowTitle(tr("Record Details \u2014 %1").arg(titleSummary));
    resize(WINDOW_INITIAL_WIDTH, WINDOW_INITIAL_HEIGHT);
    CloseOnEscape(this);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);

    mWidget = new RecordDetailsWidget(remembered, this);
    mWidget->SetContent(content);
    // Already in a new window -- another tear-off button would just
    // multiply identical snapshots.
    mWidget->SetOpenInNewWindowVisible(false);
    mWidget->UseAccessKeys();
    layout->addWidget(mWidget);
}

void RecordDetailsWindow::SetLogFont(const QFont &font)
{
    mWidget->SetLogFont(font);
}

void RecordDetailsWindow::RefreshPalette()
{
    if (mWidget != nullptr)
    {
        mWidget->RefreshPalette();
    }
}

} // namespace logapp
