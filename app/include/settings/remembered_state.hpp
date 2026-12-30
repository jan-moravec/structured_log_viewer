/**
 * @brief What the app remembers from the last use, without the user setting it as a preference.
 *
 * These are the folders of the last files, the size of the last window and what was entered into a dialog. The dialogs
 * and the windows use it to begin where the user left off. Nothing listens to a change, because only the next dialog or
 * window needs the values. The program creates one object and passes it to its windows. The preferences are in
 * app_settings.hpp.
 */
#pragma once

#include <QByteArray>
#include <QString>
#include <Qt>

#include <optional>

class QSettings;

/** @brief Reads and writes what the app remembers. */
class RememberedState
{
public:
    /** @brief Size, position and docks of the window that was closed last. Both are empty on the first start. */
    struct WindowChrome
    {
        QByteArray geometry;
        QByteArray dockState;
    };

    /** @brief The choices of the export dialog. */
    struct ExportChoices
    {
        /** @brief The number of the format. The dialog has to handle a number that it does not know. */
        int format = 0;
        bool includeHeader = true;
        bool includeHidden = false;
    };

    /** @brief The choices of the dialog that exports a session bundle. */
    struct BundleChoices
    {
        int compressionLevel = 0;
        int workerThreads = 0;

        /** @brief The folder of the last bundle. */
        QString folder;
    };

    /** @brief What was entered into the dialog that opens a network stream. */
    struct NetworkInputs
    {
        /** @brief Either tcp or udp. */
        QString protocol;

        /** @brief One of auto, json, logfmt, csv and regex. */
        QString format;

        /** @brief The name of the regular expression template. Empty for an own pattern, which the next three describe.
         */
        QString regexTemplate;
        QString regexPattern;
        int regexContinuation = 0;
        QString regexHeaderAnchor;

        QString bindAddress;
        int port = 0;
        int maxClients = 0;

        bool useTls = false;
        QString certificatePath;
        QString privateKeyPath;
        QString caPath;
        bool requireClientCertificate = false;
    };

    /** @brief Reads and writes in store, which has to outlive the object. */
    explicit RememberedState(QSettings &store);
    ~RememberedState() = default;

    RememberedState(const RememberedState &) = delete;
    RememberedState &operator=(const RememberedState &) = delete;
    RememberedState(RememberedState &&) = delete;
    RememberedState &operator=(RememberedState &&) = delete;

    [[nodiscard]] WindowChrome LoadWindowChrome() const;
    void SaveWindowChrome(const WindowChrome &chrome);

    /** @brief The sides of the window at which a panel was open before, so that a saved layout has a width for them. */
    [[nodiscard]] Qt::DockWidgetAreas SidesWithWidth() const;
    void RememberSideWithWidth(Qt::DockWidgetArea side);

    /** @brief The folder for the next file to open, or Documents if there is none or it is gone. */
    [[nodiscard]] QString OpenFolder() const;

    /** @brief Remembers the folder of a file that was opened or saved. */
    void RememberOpenFolderOf(const QString &path);

    /** @brief The folder for the next export. Before the first export it is the folder for opening files. */
    [[nodiscard]] QString ExportFolder() const;

    /** @brief Remembers the folder of an exported file. */
    void RememberExportFolderOf(const QString &path);

    /** @brief The saved values, with those of defaults for everything that is not saved. */
    [[nodiscard]] ExportChoices LoadExportChoices(const ExportChoices &defaults) const;
    void SaveExportChoices(const ExportChoices &choices);

    /** @brief The saved values, with those of defaults for everything that is not saved. The numbers may be out of
     * range.
     */
    [[nodiscard]] BundleChoices LoadBundleChoices(const BundleChoices &defaults) const;
    void SaveBundleChoices(const BundleChoices &choices);

    /** @brief The saved values, with those of defaults for everything that is not saved. */
    [[nodiscard]] NetworkInputs LoadNetworkInputs(const NetworkInputs &defaults) const;
    void SaveNetworkInputs(const NetworkInputs &inputs);

    /**
     * @brief The width that the user last gave the column of field names, if any.
     *
     * The record details of every window share it. It is not saved, so the next start fits the column to the names.
     */
    [[nodiscard]] std::optional<int> FieldNameWidth() const
    {
        return mFieldNameWidth;
    }

    void SetFieldNameWidth(int width)
    {
        mFieldNameWidth = width;
    }

    /** @brief The page of the preferences that was shown last. It is not saved. */
    [[nodiscard]] int PreferencesPage() const
    {
        return mPreferencesPage;
    }

    void SetPreferencesPage(int page)
    {
        mPreferencesPage = page;
    }

private:
    /** @brief The store with what is saved now, also by another instance of the program. */
    [[nodiscard]] QSettings &Saved() const;

    /** @brief A saved folder, or empty if it does not exist any more. */
    [[nodiscard]] QString ExistingFolder(const char *key) const;

    void SaveFolderOf(const char *key, const QString &path);

    QSettings &mStore;
    std::optional<int> mFieldNameWidth;
    int mPreferencesPage = 0;
};
