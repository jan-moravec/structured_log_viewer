/**
 * @brief The dialogs that ask where to go in a log.
 *
 * Each one is a dialog with one field. The tab that shows the log runs it and reads the text value. They know nothing
 * about logs, so that they can be built and checked without one.
 */
#pragma once

#include <QString>

#include <memory>

class QInputDialog;
class QWidget;

namespace goto_dialogs
{

/**
 * @brief Returns the dialog that asks for a line number. The field takes numbers up to the row count only.
 *
 * @param last The input of the last time, which the field begins with.
 */
[[nodiscard]] std::unique_ptr<QInputDialog> ForLine(int rowCount, const QString &last, QWidget *parent = nullptr);

/**
 * @brief Returns the dialog that asks for a time.
 *
 * @param last The input of the last time, which the field begins with.
 */
[[nodiscard]] std::unique_ptr<QInputDialog> ForTimestamp(const QString &last, QWidget *parent = nullptr);

} // namespace goto_dialogs
