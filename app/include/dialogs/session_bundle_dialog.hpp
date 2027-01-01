/**
 * @brief The dialog of File, Export Session Bundle.
 *
 * A session bundle holds the rows and the settings of a session in one compressed file. ExportActions opens the dialog
 * and then writes the bundle itself.
 */
#pragma once

#include <QDialog>
#include <QString>

#include <cstddef>

class QCheckBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QSpinBox;
class QWidget;

namespace logapp
{

class RememberedState;
class UserPrompts;

/** @brief Collects where to write the bundle and how hard to compress it. It does not write the file. */
class SessionBundleDialog : public QDialog
{
    Q_OBJECT

public:
    struct Config
    {
        QString destination;
        /** @brief The zstd compression level, from 1 to 22. */
        int compressionLevel = 3;
        /**
         * @brief The zstd worker threads, passed to the bundle writer as they are. A negative number compresses on one
         * thread.
         */
        int totalWorkers = 0;
    };

    /**
     * @brief Creates the dialog with the choices of the last export.
     *
     * @param rowCount How many rows the bundle will hold.
     * @param defaultStem The name of the log, from which the proposed file name comes.
     * @param defaultDir The folder of the proposed file, if no bundle was exported before.
     * @param isLiveTail Whether the log is live, which the dialog then has a note about.
     */
    SessionBundleDialog(
        UserPrompts &prompts,
        RememberedState &remembered,
        std::size_t rowCount,
        const QString &defaultStem,
        QString defaultDir,
        bool isLiveTail,
        QWidget *parent = nullptr
    );

    /** @brief Returns the choices. Use it after the dialog was accepted. */
    [[nodiscard]] Config Configuration() const;

private slots:
    void OnBrowseClicked();
    void OnAccept();

private:
    UserPrompts &mPrompts;
    RememberedState &mRemembered;
    QString mDefaultDir;

    QLineEdit *mDestinationEdit = nullptr;
    QPushButton *mBrowseButton = nullptr;
    QCheckBox *mAdvancedToggle = nullptr;
    QWidget *mAdvancedContainer = nullptr;
    QSpinBox *mCompressionLevelSpin = nullptr;
    QSpinBox *mWorkersSpin = nullptr;
    QLabel *mPreviewLabel = nullptr;
    QLabel *mLiveTailNote = nullptr;
};

} // namespace logapp
