/**
 * @brief Reads the fields of a condition in an editor, as the user sees them.
 */
#pragma once

#include <QComboBox>
#include <QLineEdit>
#include <QListView>
#include <QString>
#include <QStringList>
#include <QWidget>

/** @brief The column that is selected in an editor. */
[[nodiscard]] inline int PickedColumn(const QWidget &editor)
{
    return editor.findChild<QComboBox *>(QStringLiteral("conditionColumn"))->currentIndex();
}

/** @brief How an editor compares a text, as the value of loglib::TextMatch. */
[[nodiscard]] inline int PickedTextMatch(const QWidget &editor)
{
    return editor.findChild<QComboBox *>(QStringLiteral("textMatch"))->currentData().toInt();
}

/** @brief The text of a field of an editor. */
[[nodiscard]] inline QString FieldText(const QWidget &editor, const char *name)
{
    return editor.findChild<QLineEdit *>(QString::fromLatin1(name))->text();
}

/** @brief The ticked values of the list of an editor, as the list shows them. */
[[nodiscard]] inline QStringList TickedValues(const QWidget &editor)
{
    const QAbstractItemModel *const values = editor.findChild<QListView *>(QStringLiteral("enumValues"))->model();
    QStringList ticked;
    for (int row = 0; row < values->rowCount(); ++row)
    {
        if (values->index(row, 0).data(Qt::CheckStateRole).toInt() == Qt::Checked)
        {
            ticked.append(values->index(row, 0).data().toString());
        }
    }
    return ticked;
}
