/**
 * @brief The preferences of the user, saved between runs.
 *
 * AppSettings has a typed getter and setter for each preference, so nothing else has to know the keys or the defaults.
 * The program creates one object on the store of the program and passes it to its windows. A preference that changes
 * something on the screen also has a change signal. Whatever it concerns listens to that signal, which is how a change
 * reaches every tab of every window.
 *
 * It is the lowest layer of the app and knows neither sessions nor widgets. State that the user does not set as a
 * preference, such as the folder that was opened last, is in remembered_state.hpp.
 */
#pragma once

#include <loglib/core/stream_line_source.hpp>

#include <QObject>
#include <QString>
#include <QVariant>

#include <cstddef>

class QSettings;

/** @brief How wide the overview rail beside the table is. */
enum class OverviewRailWidthMode
{
    Narrow,
    Medium,
    Wide,
};

/** @brief Where the font of the log text comes from. */
enum class LogFontKind
{
    /** @brief The font of the theme if it names one, and the included font otherwise. */
    Default,

    /** @brief The font of the menus. */
    Interface,

    /** @brief A font that the user picked. */
    Custom,
};

/** @brief The font of the log text, as the user chose it. log_font.hpp turns it into a font. */
struct LogFontChoice
{
    LogFontKind kind = LogFontKind::Default;

    /** @brief The name of a custom font, and empty for the other kinds. The font may not be installed any more. */
    QString family;

    /** @brief The size in points. 0 is the size of the menus. */
    int pointSize = 0;

    bool operator==(const LogFontChoice &) const = default;
};

/**
 * @brief Reads and writes the preferences.
 *
 * A setter saves the value at once and emits the signal only if the value changed. A getter always reads the saved
 * value and gives the default if there is none, or none that makes sense.
 */
class AppSettings : public QObject
{
    Q_OBJECT

public:
    static constexpr int DEFAULT_MAX_RECENT_SESSIONS = 25;
    static constexpr int LOWEST_MAX_RECENT_SESSIONS = 1;
    static constexpr int HIGHEST_MAX_RECENT_SESSIONS = 200;
    static constexpr int LOWEST_LOG_FONT_SIZE = 6;
    static constexpr int HIGHEST_LOG_FONT_SIZE = 32;

    static constexpr int LOWEST_TABLE_ZOOM = 50;
    static constexpr int HIGHEST_TABLE_ZOOM = 300;

    /** @brief Reads and writes the preferences in store, which has to outlive the object. */
    explicit AppSettings(QSettings &store, QObject *parent = nullptr);

    /** @brief How many rows a live tail keeps. The setter limits it to the range that loglib allows. */
    [[nodiscard]] std::size_t RetentionLines() const;
    void SetRetentionLines(std::size_t lines);

    /** @brief Whether a live tail shows its newest row at the top. */
    [[nodiscard]] bool StreamNewestFirst() const;
    void SetStreamNewestFirst(bool newestFirst);

    /** @brief Whether a file is shown with its last row at the top. */
    [[nodiscard]] bool FileNewestFirst() const;
    void SetFileNewestFirst(bool newestFirst);

    /** @brief The name of the chosen theme. Empty follows the light or dark mode of the system. */
    [[nodiscard]] QString Theme() const;
    void SetTheme(const QString &name);

    /** @brief Whether the level column shows icons, if the theme has some. */
    [[nodiscard]] bool ShowLevelIcons() const;
    void SetShowLevelIcons(bool show);

    /** @brief Whether rows use the strong level colors, if the theme has some. */
    [[nodiscard]] bool HighContrastLevels() const;
    void SetHighContrastLevels(bool highContrast);

    /** @brief The font of the log text. The setter limits a size that is not 0 to the allowed range. */
    [[nodiscard]] LogFontChoice LogFont() const;
    void SetLogFont(const LogFontChoice &choice);

    /**
     * @brief The size of the text in the log tables, in percent of the size of the log font.
     *
     * The setter limits it to the allowed range.
     */
    [[nodiscard]] int TableZoom() const;
    void SetTableZoom(int percent);

    /** @brief Whether the log tables have low rows, so that more of them fit on the screen. */
    [[nodiscard]] bool CompactRows() const;
    void SetCompactRows(bool compact);

    /** @brief Whether the toolbar with the controls of a stream shows while a stream runs. */
    [[nodiscard]] bool ShowStreamToolbar() const;
    void SetShowStreamToolbar(bool show);

    [[nodiscard]] bool ShowOverviewRail() const;
    void SetShowOverviewRail(bool show);

    [[nodiscard]] OverviewRailWidthMode OverviewRailWidth() const;
    void SetOverviewRailWidth(OverviewRailWidthMode width);

    /** @brief Whether the histogram leaves out the rows that the filter hides. */
    [[nodiscard]] bool HistogramCountsOnlyShownRows() const;
    void SetHistogramCountsOnlyShownRows(bool onlyShown);

    /** @brief Whether opening a log also loads its rotated files. */
    [[nodiscard]] bool AutoDetectRotatedHistory() const;
    void SetAutoDetectRotatedHistory(bool detect);

    /** @brief Whether the next start brings back the windows and tabs of the last run. */
    [[nodiscard]] bool RestoreLastSession() const;
    void SetRestoreLastSession(bool restore);

    /**
     * @brief Whether the network streams of the last run listen again at once when the next start brings them back.
     *
     * Otherwise, their tabs wait until the user starts them. It has no effect if the next start brings nothing back.
     */
    [[nodiscard]] bool ListenAgainAtStart() const;
    void SetListenAgainAtStart(bool listen);

    /** @brief How many sessions the Recent Sessions menu keeps. The setter limits it to the allowed range. */
    [[nodiscard]] int MaxRecentSessions() const;
    void SetMaxRecentSessions(int count);

signals:
    void retentionLinesChanged(std::size_t lines);
    void streamNewestFirstChanged(bool newestFirst);
    void fileNewestFirstChanged(bool newestFirst);
    void themeChanged(const QString &name);
    void showLevelIconsChanged(bool show);
    void highContrastLevelsChanged(bool highContrast);
    void logFontChanged(const LogFontChoice &choice);
    void tableZoomChanged(int percent);
    void compactRowsChanged(bool compact);
    void showStreamToolbarChanged(bool show);
    void showOverviewRailChanged(bool show);
    void overviewRailWidthChanged(OverviewRailWidthMode width);
    void histogramCountsOnlyShownRowsChanged(bool onlyShown);
    void autoDetectRotatedHistoryChanged(bool detect);

private:
    /** @brief The store with what is saved now, also by another instance of the program. */
    [[nodiscard]] QSettings &Saved() const;

    [[nodiscard]] bool ReadBool(const char *key, bool defaultValue) const;

    /** @brief Saves a value at once, so that it survives a crash and other instances see it. */
    void Write(const char *key, const QVariant &value);

    QSettings &mStore;
};
