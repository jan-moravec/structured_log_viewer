#include "dialogs/dialog_prompts.hpp"

#include <QFileDialog>
#include <QMessageBox>
#include <QPushButton>
#include <Qt>
#include <QtGlobal>

namespace logapp
{

namespace
{
[[nodiscard]] QMessageBox::Icon IconFor(UserPrompts::Severity severity)
{
    switch (severity)
    {
    case UserPrompts::Severity::Information:
        return QMessageBox::Information;
    case UserPrompts::Severity::Question:
        return QMessageBox::Question;
    case UserPrompts::Severity::Warning:
        return QMessageBox::Warning;
    }
    Q_UNREACHABLE_RETURN(QMessageBox::NoIcon);
}
} // namespace

void DialogPrompts::Show(QWidget *parent, Severity severity, const QString &title, const QString &text)
{
    QMessageBox box(IconFor(severity), title, text, QMessageBox::Ok, parent);
    // The text can hold the name of a file or a message from it, which must not be shown as HTML.
    box.setTextFormat(Qt::PlainText);
    box.exec();
}

UserPrompts::Answer DialogPrompts::Ask(QWidget *parent, const Question &question)
{
    QMessageBox box(IconFor(question.severity), question.title, question.text, QMessageBox::NoButton, parent);
    box.setTextFormat(Qt::PlainText);
    box.setInformativeText(question.explanation);
    box.setDetailedText(question.details);
    QPushButton *const accept = box.addButton(question.accept, QMessageBox::AcceptRole);
    const QPushButton *const discard =
        question.discard.isEmpty() ? nullptr : box.addButton(question.discard, QMessageBox::DestructiveRole);
    QPushButton *const cancel = box.addButton(QMessageBox::Cancel);
    box.setDefaultButton(question.acceptIsDefault ? accept : cancel);
    box.setEscapeButton(cancel);
    box.exec();
    if (box.clickedButton() == accept)
    {
        return Answer::Accept;
    }
    return discard != nullptr && box.clickedButton() == discard ? Answer::Discard : Answer::Cancel;
}

QStringList DialogPrompts::ChooseFilesToOpen(QWidget *parent, const FileChoice &choice)
{
    return QFileDialog::getOpenFileNames(parent, choice.title, choice.folder, choice.filter);
}

QString DialogPrompts::ChooseFileToOpen(QWidget *parent, const FileChoice &choice)
{
    return QFileDialog::getOpenFileName(parent, choice.title, choice.folder, choice.filter);
}

QString DialogPrompts::ChooseFileToSave(QWidget *parent, const FileChoice &choice)
{
    const QFileDialog::Options options =
        choice.confirmOverwrite ? QFileDialog::Options() : QFileDialog::DontConfirmOverwrite;
    return QFileDialog::getSaveFileName(parent, choice.title, choice.folder, choice.filter, nullptr, options);
}

} // namespace logapp
