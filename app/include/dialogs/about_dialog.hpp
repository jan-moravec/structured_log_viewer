/**
 * @brief Shows which version of the program this is.
 *
 * The Help menu opens the dialog. Its Copy button copies the same facts as text, so that a bug report can name the
 * version, the version of Qt and the system without typing them.
 */
#pragma once

#include <QDialog>
#include <QString>

class QEvent;
class QLabel;

namespace logapp
{

/** @brief The name, version and license of the program, with a button that copies them. */
class AboutDialog : public QDialog
{
    Q_OBJECT

public:
    explicit AboutDialog(QWidget *parent = nullptr);

    /** @brief Returns what the Copy button copies. */
    [[nodiscard]] static QString Details();

protected:
    bool event(QEvent *event) override;

private:
    void RefreshIcon();

    QLabel *mIcon;
};

} // namespace logapp
