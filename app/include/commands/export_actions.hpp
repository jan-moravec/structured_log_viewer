/**
 * @brief Lets the user export the rows of a tab, or the tab as a session bundle.
 *
 * ExportActions checks whether an export is possible, asks where to write it and hands the work to the SessionExporter
 * of the tab. The exporter reports the result. A live tail pauses from the moment the dialog opens until the export has
 * ended, so the file has exactly the rows that the dialog counted.
 */
#pragma once

#include <QObject>
#include <QPointer>
#include <QString>

class QWidget;

namespace logapp
{

class LogSession;
class LogSessionView;
class RememberedState;
class SessionExporter;
class UserPrompts;

/** @brief The export commands of a window. */
class ExportActions : public QObject
{
    Q_OBJECT

public:
    ExportActions(UserPrompts &prompts, RememberedState &remembered, QWidget *window);

    /** @brief Exports from a tab until the next call. */
    void Bind(LogSession *session, LogSessionView *view);

    /** @brief Exports the rows that pass the filter, or only the selected ones, in the order of the table. */
    void ExportRows();

    /** @brief Exports all rows together with the filters, anchors and columns. */
    void ExportBundle();

private:
    /** @brief Whether rows of a file still arrive. In contrast to a live tail, that cannot be paused. */
    [[nodiscard]] bool IsLoadingFile() const;

    void Refuse(const QString &title, const QString &reason);

    /** @brief Offers the folder of the export that starts next again, if it succeeds. */
    void RememberFolderOfNextExport(SessionExporter &exporter);

    UserPrompts &mPrompts;
    RememberedState &mRemembered;
    QWidget *mWindow;
    QPointer<LogSession> mSession;
    QPointer<LogSessionView> mView;
};

} // namespace logapp
