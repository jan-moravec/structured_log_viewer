/**
 * @brief The main window and the prompts that tests use in place of those of the program, with short names for the
 * shared objects of the running test.
 *
 * The program creates its settings and other shared objects and passes them to the windows. TestServices does the same
 * for a test, so that a test needs one line for a window or a session. In place of the dialogs, a test gets an object
 * that records them and gives prepared answers.
 */
#pragma once

#include "application/data_folders.hpp"
#include "settings/app_settings.hpp"
#include "settings/remembered_state.hpp"
#include "support/user_prompts.hpp"
#include "tabs/session_opener.hpp"
#include "window/main_window.hpp"

#include <loglib/config/log_configuration.hpp>

#include <QList>
#include <QString>
#include <QStringList>

class QAction;
class QSettings;

namespace logapp
{
class RegexTemplateRegistry;
class SessionStore;
class ThemeControl;
} // namespace logapp

using namespace logapp;

namespace apptest_support
{

/**
 * @brief Keeps the settings and files of this executable apart from those of the user and of other test executables.
 *
 * Also clears what an earlier run saved. Call it before the first window or theme is created.
 */
void UseTestProfile();

/** @brief The preferences of the running test. All of its windows, sessions and themes share them. */
[[nodiscard]] AppSettings &TestSettings();

/** @brief The file that the settings of the running test are saved in. */
[[nodiscard]] QSettings &TestStore();

/** @brief The remembered state of the running test. */
[[nodiscard]] RememberedState &TestRemembered();

/** @brief The folders of the running test, inside a temporary folder. */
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

/** @brief Makes every save into a session database fail until this object is gone. Reading works. */
class SaveBlocker
{
public:
    explicit SaveBlocker(QString database);
    ~SaveBlocker();

    SaveBlocker(const SaveBlocker &) = delete;
    SaveBlocker &operator=(const SaveBlocker &) = delete;
    SaveBlocker(SaveBlocker &&) = delete;
    SaveBlocker &operator=(SaveBlocker &&) = delete;

private:
    QString mDatabase;
};

/** @brief The saved session with this id. The test fails if there is none. Opening it moves it to the top. */
[[nodiscard]] loglib::LogConfiguration SavedConfiguration(SessionStore &store, const QString &id);

/** @brief Saves a configuration as a new entry of Recent Sessions that no tab has, and returns its id. */
[[nodiscard]] QString SaveListedSession(SessionStore &store, const loglib::LogConfiguration &configuration);

/** @brief A main window on the shared objects of the running test. */
class TestWindow : public MainWindow
{
public:
    /** @brief Each object that is not given is the one of the test. */
    explicit TestWindow(
        ThemeControl *theme = nullptr,
        SessionStore *store = nullptr,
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
