/**
 * @brief Saves the open windows and tabs, so that the next start can bring them back.
 *
 * The main function saves the workspace when the program quits and restores it at the next start. The workspace names
 * the tabs, and SessionHistoryManager knows the sessions in them.
 */
#pragma once

#include "session/log_session_presentation.hpp"

#include <QDir>
#include <QString>
#include <QStringList>
#include <QUuid>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace logapp::persistence
{

/** @brief Whether a restored tab opens its source again. */
enum class RestorePolicy : std::uint8_t
{
    Restore = 0,
    /** @brief The tab comes back without its source. */
    Skip = 1,
};

/** @brief One saved tab. */
struct WorkspaceTab
{
    /** @brief The saved session. Empty if the tab cannot open its source again, such as a stream. */
    QString sessionUuid;
    /** @brief The automatic title, which a tab without its source keeps showing. */
    QString label;
    /** @brief The title the user gave the tab. Empty if there is none. */
    QString customLabel;
    SessionSourceMode sourceMode = SessionSourceMode::Empty;
    RestorePolicy restorePolicy = RestorePolicy::Restore;
};

/** @brief One saved window with its tabs. */
struct WorkspaceWindow
{
    /** @brief Stays the same when the window is restored. */
    QString windowUuid;
    /** @brief From QWidget saveGeometry. */
    QByteArray geometry;
    /** @brief From QMainWindow saveState. */
    QByteArray dockState;
    /** @brief In the order of the tab bar. */
    std::vector<WorkspaceTab> tabs;
    int activeTabIndex = 0;
};

/** @brief All windows that were open when the program quit. */
struct Workspace
{
    std::uint32_t schemaVersion = 0;
    /** @brief Names the folder with the session files that belong to this workspace. */
    std::uint64_t generation = 0;
    std::vector<WorkspaceWindow> windows;
    /** @brief The ids of the windows, starting with the one used last. */
    QStringList mruOrder;
};

/**
 * @brief Saves and reads the workspace file and the session files that belong to it.
 *
 * Every save makes a new folder with copies of the session files and then replaces the workspace file, which names that
 * folder. If the program stops in between, the last complete workspace is still there.
 *
 * A second instance of the program that was started on purpose must not replace the workspace of the first one.
 * SessionHistoryManager has the switch for that, and Write and Publish do nothing when it is off.
 */
class WorkspacePersistence
{
public:
    /** @brief A file with another version is ignored, but stays on the disk until the next save. */
    static constexpr std::uint32_t SCHEMA_VERSION = 1;

    static constexpr std::size_t MAX_WINDOWS = 64;
    static constexpr std::size_t MAX_TABS_PER_WINDOW = 512;
    static constexpr std::size_t MAX_UUID_LENGTH = 64;
    static constexpr std::size_t MAX_TAB_LABEL_LENGTH = 256;
    static constexpr std::size_t MAX_GEOMETRY_BYTES = 64 * 1024;
    static constexpr std::size_t MAX_DOCK_STATE_BYTES = 128 * 1024;
    /** @brief How many windows are restored at once. The others stay saved. */
    static constexpr std::size_t DEFAULT_RESTORE_CAP = 25;
    static constexpr std::size_t MAX_WORKSPACE_FILE_BYTES = 32U * 1024U * 1024U;

    /** @brief What to do with the saved windows at the start. */
    struct RestorePlan
    {
        Workspace toRestore;
        /** @brief Windows beyond the limit. They are saved again when the program quits. */
        Workspace deferred;
    };

    /**
     * @brief Reads the workspace file.
     *
     * A file that is missing, damaged or beyond one of the limits gives an empty workspace. Only ids and titles that
     * are too long are cut, and window states that are too large are dropped.
     */
    [[nodiscard]] static Workspace Read();

    /**
     * @brief Reads the workspace file and empties it.
     *
     * If the file cannot be emptied, a warning is logged and the workspace is still returned.
     */
    [[nodiscard]] static Workspace Take();

    /**
     * @brief Brings the workspace within the limits and replaces the file with it.
     *
     * @return Whether the new file is in place.
     */
    static bool Write(Workspace workspace);

    [[nodiscard]] static bool HasPersistedWorkspace();

    /** @brief Deletes the workspace file and all folders with session files. */
    static void Clear();

    [[nodiscard]] static QString WorkspaceFilePath();

    /** @brief The folder of the workspace file. The session history uses the same one. */
    [[nodiscard]] static QDir DefaultWorkspaceDir();

    /** @brief Brings a workspace within the limits and corrects the index of the active tab. */
    static void Sanitize(Workspace &workspace);

    /**
     * @brief Splits off the windows beyond the limit. A limit of 0 means no limit.
     *
     * Both parts get the full order of use, because their windows come together again when the program quits.
     */
    [[nodiscard]] static RestorePlan PlanRestore(Workspace workspace, std::size_t restoreCap);

    /**
     * @brief Adds the windows that were not restored to the ones that are open now.
     *
     * @param captured The open windows. They stay first.
     * @param deferred The windows from TakeDeferredWindows.
     */
    [[nodiscard]] static Workspace MergeCapturedWithDeferred(Workspace captured, const Workspace &deferred);

    /** @brief Keeps the windows that were not restored until the program quits. */
    static void SetDeferredWindows(Workspace deferred);

    /** @brief Hands out the windows from SetDeferredWindows and forgets them. */
    [[nodiscard]] static Workspace TakeDeferredWindows();

    /**
     * @brief Reads the workspace, splits it with PlanRestore and keeps the rest with SetDeferredWindows. The file stays
     * as it is.
     */
    [[nodiscard]] static RestorePlan LoadForLaunch(std::size_t restoreCap);

    /** @brief The folder with the session files of one workspace. Empty for generation 0, which means none. */
    [[nodiscard]] static QString GenerationDirPath(std::uint64_t generation);

    /**
     * @brief The file of one session in that folder. Empty if the id is not a UUID, so that a damaged file cannot name
     * any other path.
     */
    [[nodiscard]] static QString SessionSnapshotPath(std::uint64_t generation, const QString &sessionUuid);

    /**
     * @brief Copies the session files of all tabs into the folder of a generation.
     *
     * They come from the session history, or from the current workspace if the history dropped them. A tab whose file
     * cannot be copied loses its session id, because it could not be restored.
     *
     * @return False if the folder cannot be created.
     */
    static bool WriteGenerationSnapshots(std::uint64_t generation, Workspace &workspace);

    /** @brief Deletes the folders of all other generations. Pass 0 to delete all of them. */
    static void CollectSupersededGenerations(std::uint64_t keepGeneration);

    /**
     * @brief Saves the workspace with its session files as a new generation and then deletes the old ones.
     *
     * @return Whether the new workspace is in place. The old one stays valid if not.
     */
    static bool Publish(Workspace workspace);
};

} // namespace logapp::persistence
