/**
 * @brief The recent sessions and the saved windows, as plain values.
 *
 * SessionStore reads and writes them. The Recent Sessions menu and the start page show the recent sessions, and the
 * window layer turns its tabs into saved windows and back.
 */
#pragma once

#include <QByteArray>
#include <QString>
#include <QtGlobal>

#include <cstdint>
#include <vector>

namespace logapp
{

/** @brief One entry of Recent Sessions. The session itself is read when the user opens it. */
struct RecentSession
{
    /** @brief What happens when the entry is opened. */
    enum class Kind : std::uint8_t
    {
        /** @brief The files are read once. */
        Files,
        /** @brief A file is read as it is then, and followed. */
        FollowedFile,
        /** @brief The program listens on the address, and the table starts empty. */
        NetworkStream,
    };

    /** @brief The id of the session. */
    QString id;
    QString label;
    /** @brief The path of the main file or the address, for the tooltip. */
    QString path;
    int fileCount = 0;
    /** @brief When the entry moved to the top of the list, in milliseconds since the epoch. */
    qint64 listedAt = 0;
    Kind kind = Kind::Files;
    /**
     * @brief Identifies the followed file or the address, because each of them has one entry. Empty for files that are
     * read once, and for a listener that the user has not allowed yet.
     */
    QString liveKey;
};

/** @brief One saved tab. */
struct SavedTab
{
    /** @brief The id of the session. Empty if the tab cannot open its source again, such as standard input. */
    QString session;
    /** @brief The automatic title, which a tab without its source keeps showing. */
    QString title;
    /** @brief The title that the user gave the tab. Empty if there is none. */
    QString customTitle;
};

/** @brief One saved window with its tabs. */
struct SavedWindow
{
    /** @brief From QWidget saveGeometry. */
    QByteArray geometry;
    /** @brief From QMainWindow saveState. */
    QByteArray dockState;
    /** @brief In the order of the tab bar. */
    std::vector<SavedTab> tabs;
    int activeTab = 0;
};

} // namespace logapp
