/**
 * @brief Lets the user export the rows of a tab, or the tab as a session bundle.
 *
 * ExportActions checks whether an export is possible, asks where to write it and hands the work to the SessionExporter
 * of the tab. The exporter reports the result.
 */
#pragma once

#include <QObject>
#include <QPointer>
#include <QString>

class LogSession;
class LogSessionView;
class QWidget;
class UserPrompts;

/** @brief The export commands of a window. */
class ExportActions : public QObject
{
    Q_OBJECT

public:
    ExportActions(UserPrompts &prompts, QWidget *window);

    /** @brief Exports from a tab until the next call. */
    void Bind(LogSession *session, LogSessionView *view);

    /** @brief Exports the rows that pass the filter, or only the selected ones, in the order of the table. */
    void ExportRows();

    /** @brief Exports all rows together with the filters, anchors and columns. This stops a live tail. */
    void ExportBundle();

private:
    void Refuse(const QString &title, const QString &reason);

    UserPrompts &mPrompts;
    QWidget *mWindow;
    QPointer<LogSession> mSession;
    QPointer<LogSessionView> mView;
};
