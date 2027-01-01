/**
 * @brief How a window or a dialog tells the user something, asks a question or lets the user choose a file.
 *
 * The caller decides what to say and what to do with the answer. How that appears on the screen is behind this
 * interface. The program shows dialogs, and the tests record what was shown and give prepared answers.
 *
 * It covers single messages, questions and file choices. A dialog with inputs of its own, such as the export dialog, is
 * not one of them, but it uses this interface for what it says about these inputs.
 */
#pragma once

#include <QString>
#include <QStringList>

class QWidget;

namespace logapp
{

/**
 * @brief Everything a window can ask of the user.
 *
 * Each call returns only after the user has answered. The parent is the window that a dialog belongs to.
 */
class UserPrompts
{
public:
    enum class Severity
    {
        Information,
        Question,
        Warning,
    };

    /** @brief A question with up to three buttons. Closing the dialog is the same as Cancel. */
    struct Question
    {
        Severity severity = Severity::Question;
        QString title;
        QString text;

        /** @brief A smaller text below the question. May be empty. */
        QString explanation;

        /** @brief Shown only when the user asks for details. May be empty. */
        QString details;

        /** @brief The label of the button that goes on. */
        QString accept;

        /** @brief The label of the button that goes on without saving. Empty if there is no such button. */
        QString discard;

        /** @brief Whether the Enter key accepts. Use it only if nothing can be lost. */
        bool acceptIsDefault = false;
    };

    enum class Answer
    {
        Cancel,
        Accept,
        Discard,
    };

    struct FileChoice
    {
        QString title;
        QString folder;

        /** @brief The file types, as QFileDialog expects them. */
        QString filter;

        /** @brief Whether to ask before an existing file is chosen for saving. Turn it off if the caller asks. */
        bool confirmOverwrite = true;
    };

    UserPrompts() = default;
    UserPrompts(const UserPrompts &) = delete;
    UserPrompts &operator=(const UserPrompts &) = delete;
    UserPrompts(UserPrompts &&) = delete;
    UserPrompts &operator=(UserPrompts &&) = delete;
    virtual ~UserPrompts() = default;

    virtual void Show(QWidget *parent, Severity severity, const QString &title, const QString &text) = 0;

    [[nodiscard]] virtual Answer Ask(QWidget *parent, const Question &question) = 0;

    /** @brief Lets the user choose files. This and the two choices below give nothing if the user cancels. */
    [[nodiscard]] virtual QStringList ChooseFilesToOpen(QWidget *parent, const FileChoice &choice) = 0;
    [[nodiscard]] virtual QString ChooseFileToOpen(QWidget *parent, const FileChoice &choice) = 0;
    [[nodiscard]] virtual QString ChooseFileToSave(QWidget *parent, const FileChoice &choice) = 0;
};

} // namespace logapp
