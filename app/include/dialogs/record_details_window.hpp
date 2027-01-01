/**
 * @brief A window with the fields of one record.
 *
 * It lets the user put records side by side. RecordDetailsController opens it from the panel of the record.
 */
#pragma once

#include "views/record_details_widget.hpp"

#include <QFont>
#include <QWidget>

namespace logapp
{

/**
 * @brief Shows a copy of one record.
 *
 * It does not follow the log, so it stays as it is when the record is dropped or the log is closed. The window deletes
 * itself when it is closed.
 */
class RecordDetailsWindow : public QWidget
{
    Q_OBJECT

public:
    /** @brief Creates a window for a record. It has no button that opens another window. */
    RecordDetailsWindow(const RecordDetailsContent &content, RememberedState &remembered, QWidget *parent = nullptr);

    /** @brief Sets the font of the field values and of the raw record. */
    void SetLogFont(const QFont &font);

    /** @brief Takes the colors of a new theme. */
    void RefreshPalette();

private:
    RecordDetailsWidget *mWidget = nullptr;
};

} // namespace logapp
