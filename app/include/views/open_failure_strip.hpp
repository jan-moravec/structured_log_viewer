/**
 * @brief The strip above the table that says why a log could not be opened, and offers the next step.
 *
 * TabNoticeArea creates one for a tab whose session has an OpenFailure, above the table and the start page. The strip
 * only triggers actions: the window opens the dialogs.
 */
#pragma once

#include "session/open_failure.hpp"

#include <QString>
#include <QWidget>

#include <vector>

class QAction;
class QLabel;
class QPushButton;

namespace logapp
{

/** @brief The actions behind the buttons of an OpenFailureStrip. */
struct OpenFailureCommands
{
    /** @brief Opens another file. */
    QAction *open = nullptr;

    /** @brief Edits the regex templates, for a log of an unknown format. */
    QAction *regexTemplates = nullptr;

    /** @brief Asks for another address, for a network stream that could not start. */
    QAction *changeAddress = nullptr;
};

/** @brief Shows the failures of one tab. */
class OpenFailureStrip : public QWidget
{
    Q_OBJECT

public:
    /** @brief How many failures are listed one by one. The others are only counted. */
    static constexpr int MAX_LINES = 5;

    explicit OpenFailureStrip(const OpenFailureCommands &commands, QWidget *parent = nullptr);

    /** @brief Shows these failures, or hides the strip if there are none. Screen readers are told about new ones. */
    void Show(const std::vector<OpenFailure> &failures);

signals:
    /** @brief The user has read the strip and does not want to see it. */
    void closeRequested();

private:
    QLabel *mText;
    QPushButton *mTemplates;
    QPushButton *mOpenFile;
    QPushButton *mChangeAddress;
};

} // namespace logapp
