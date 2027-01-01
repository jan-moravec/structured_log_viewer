/**
 * @brief What is wrong with an input of a dialog, and where.
 *
 * The parts of a dialog check their own inputs and report with this, and the dialog tells the user.
 */
#pragma once

#include <QString>

class QWidget;

namespace logapp
{

/** @brief An input that cannot be used. */
struct InputProblem
{
    /** @brief The field to put the cursor into. Not owned. */
    QWidget *input = nullptr;
    QString reason;
};

} // namespace logapp
