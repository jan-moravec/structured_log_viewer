/**
 * @brief Shows messages, questions and file choices as modal dialogs.
 *
 * This is the UserPrompts of the program. The main function creates one for Application, which passes it to every
 * window.
 */
#pragma once

#include "support/user_prompts.hpp"

namespace logapp
{

/** @brief Uses QMessageBox and QFileDialog. */
class DialogPrompts final : public UserPrompts
{
public:
    void Show(QWidget *parent, Severity severity, const QString &title, const QString &text) override;
    [[nodiscard]] Answer Ask(QWidget *parent, const Question &question) override;
    [[nodiscard]] QStringList ChooseFilesToOpen(QWidget *parent, const FileChoice &choice) override;
    [[nodiscard]] QString ChooseFileToOpen(QWidget *parent, const FileChoice &choice) override;
    [[nodiscard]] QString ChooseFileToSave(QWidget *parent, const FileChoice &choice) override;
};

} // namespace logapp
