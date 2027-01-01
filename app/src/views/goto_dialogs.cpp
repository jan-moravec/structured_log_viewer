#include "views/goto_dialogs.hpp"

#include <QCoreApplication>
#include <QInputDialog>
#include <QIntValidator>
#include <QLineEdit>

namespace logapp
{

namespace
{

/** The texts of the dialogs, for the translators. */
class GotoDialogs
{
    Q_DECLARE_TR_FUNCTIONS(logapp::GotoDialogs)
};

std::unique_ptr<QInputDialog> TextDialog(
    const QString &title, const QString &label, const QString &last, const QString &example, QWidget *parent
)
{
    auto dialog = std::make_unique<QInputDialog>(parent);
    dialog->setWindowTitle(title);
    // The dialog connects the label to its field, so the access key leads there.
    dialog->setLabelText(label);
    dialog->setInputMode(QInputDialog::TextInput);
    dialog->setTextValue(last);
    if (auto *const field = dialog->findChild<QLineEdit *>(); field != nullptr)
    {
        field->setPlaceholderText(example);
        field->selectAll();
    }
    return dialog;
}

} // namespace

std::unique_ptr<QInputDialog> AskForLine(int rowCount, const QString &last, QWidget *parent)
{
    // The range is written without group separators, which the field does not take either. With the newest rows first,
    // line 1 is still the earliest one.
    auto dialog = TextDialog(
        GotoDialogs::tr("Go to Line"),
        GotoDialogs::tr("&Line number (1 = earliest row; 1 - %1):").arg(QString::number(rowCount)),
        last,
        GotoDialogs::tr("e.g. 12345"),
        parent
    );
    if (auto *const field = dialog->findChild<QLineEdit *>(); field != nullptr)
    {
        // The validator keeps the dialog open, so nothing has to check the number afterwards.
        field->setValidator(new QIntValidator(1, rowCount, dialog.get()));
    }
    return dialog;
}

std::unique_ptr<QInputDialog> AskForTimestamp(const QString &last, QWidget *parent)
{
    // A time without an offset is a time of the display time zone, as the table shows it.
    return TextDialog(
        GotoDialogs::tr("Go to Timestamp"),
        GotoDialogs::tr("&Timestamp (local time; ISO 8601 or -Nh / -Nm):"),
        last,
        GotoDialogs::tr("e.g. 2024-04-28 12:34:56 (local) or -1h / -30m"),
        parent
    );
}

} // namespace logapp
