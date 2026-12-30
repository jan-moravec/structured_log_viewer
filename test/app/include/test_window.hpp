/**
 * @brief The main window, the settings and the prompts that tests use in place of those of the program.
 *
 * The program creates its settings and other shared objects in main and passes them to the windows. This header does
 * the same for a test, so that a test needs one line for a window or a session. In place of the dialogs, a test gets an
 * object that records them and gives prepared answers.
 */
#pragma once

#include "application/data_folders.hpp"
#include "settings/app_settings.hpp"
#include "settings/remembered_state.hpp"
#include "support/user_prompts.hpp"
#include "window/main_window.hpp"
#include "window/session_opener.hpp"

#include <QFile>
#include <QList>
#include <QString>
#include <QStringList>

class QAction;
class QSettings;
class RegexTemplateRegistry;
class SessionHistoryManager;
class ThemeControl;

namespace apptest_support
{

/**
 * @brief Keeps the settings and files of this executable apart from those of the user and of other test executables.
 *
 * Also clears what an earlier run saved. Call it before the first window or theme is created.
 */
void UseTestProfile();

/**
 * @brief The preferences of the test program. All of its windows, sessions and themes share them, as in the program.
 *
 * They are saved like those of the program, so call UseTestProfile first.
 */
[[nodiscard]] AppSettings &TestSettings();

/** @brief The store of the settings of a test program. */
[[nodiscard]] QSettings &TestStore();

/** @brief The remembered state on the store of the test program. */
[[nodiscard]] RememberedState &TestRemembered();

/** @brief The folders of this executable, which are those that Qt gives to tests. */
[[nodiscard]] DataFolders TestFolders();

/**
 * @brief Records what a window shows to the user, and answers at once.
 *
 * Prepare the answers before the action that asks for them. A question without a prepared answer is discarded if it
 * offers that, and cancelled otherwise. A file choice without a prepared answer is cancelled.
 */
class RecordingPrompts final : public UserPrompts
{
public:
    struct Message
    {
        Severity severity = Severity::Information;
        QString title;
        QString text;
    };

    /** @brief Forgets what was recorded and prepared. */
    void Clear();

    void AnswerNext(Answer answer);
    void ChooseNext(const QStringList &files);

    [[nodiscard]] const QList<Message> &Messages() const noexcept
    {
        return mMessages;
    }

    [[nodiscard]] const QList<Question> &Questions() const noexcept
    {
        return mQuestions;
    }

    [[nodiscard]] const QList<FileChoice> &FileChoices() const noexcept
    {
        return mFileChoices;
    }

    void Show(QWidget *parent, Severity severity, const QString &title, const QString &text) override;
    [[nodiscard]] Answer Ask(QWidget *parent, const Question &question) override;
    [[nodiscard]] QStringList ChooseFilesToOpen(QWidget *parent, const FileChoice &choice) override;
    [[nodiscard]] QString ChooseFileToOpen(QWidget *parent, const FileChoice &choice) override;
    [[nodiscard]] QString ChooseFileToSave(QWidget *parent, const FileChoice &choice) override;

private:
    QList<Message> mMessages;
    QList<Question> mQuestions;
    QList<FileChoice> mFileChoices;
    QList<Answer> mAnswers;
    QList<QStringList> mFiles;
};

/** @brief The prompts of all test windows. Clear them before each test. */
[[nodiscard]] RecordingPrompts &TestPrompts();

/** @brief Puts a file in the place of a folder, so that nothing can be saved there. Deletes what the folder had. */
class FolderBlocker
{
public:
    explicit FolderBlocker(const QString &folder);
    ~FolderBlocker();

    FolderBlocker(const FolderBlocker &) = delete;
    FolderBlocker &operator=(const FolderBlocker &) = delete;
    FolderBlocker(FolderBlocker &&) = delete;
    FolderBlocker &operator=(FolderBlocker &&) = delete;

private:
    QFile mFile;
};

/** @brief A main window with the preferences and the prompts of the test program. */
class TestWindow : public MainWindow
{
public:
    explicit TestWindow(
        ThemeControl *theme = nullptr,
        SessionHistoryManager *history = nullptr,
        RegexTemplateRegistry *templates = nullptr,
        ChromeRestore chromeRestore = ChromeRestore::FromSettings
    );

    /** @brief Returns an action of a menu by its object name. The test fails if there is none. */
    [[nodiscard]] QAction *Action(const char *name) const;

    /** @brief Chooses an action, as a click in the menu does. A disabled action does nothing. */
    void Trigger(const char *name) const;

    /**
     * @brief Drags files over the window and drops them on the area of the given mode.
     *
     * The area to add to a log is only offered over a log that can take more files.
     */
    void Drop(const QStringList &files, SessionOpener::Mode mode = SessionOpener::Mode::NewTab);

    /** @brief Clicks the close button of a tab. */
    void CloseTab(int index) const;

    /** @brief Replaces the session of the selected tab with a saved configuration, without its files. */
    void UseConfiguration(const QString &path) const;
};

} // namespace apptest_support
