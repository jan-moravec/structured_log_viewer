#include "settings/app_settings.hpp"

#include "settings/sync_store.hpp"

#include <QSettings>
#include <QVariant>

#include <algorithm>
#include <array>
#include <utility>

namespace logapp
{

namespace
{
constexpr char KEY_RETENTION_LINES[] = "streaming/retentionLines";
constexpr char KEY_STREAM_NEWEST_FIRST[] = "streaming/newestFirst";
constexpr char KEY_FILE_NEWEST_FIRST[] = "static/newestFirst";
constexpr char KEY_THEME[] = "theme/active";
constexpr char KEY_SHOW_LEVEL_ICONS[] = "ui/showLevelIcons";
constexpr char KEY_HIGH_CONTRAST_LEVELS[] = "ui/highContrastLevels";
constexpr char KEY_LOG_FONT[] = "ui/logFont";
constexpr char KEY_LOG_FONT_FAMILY[] = "ui/logFontFamily";
constexpr char KEY_LOG_FONT_SIZE[] = "ui/logFontSize";
constexpr char KEY_TABLE_ZOOM[] = "ui/tableZoom";
constexpr char KEY_COMPACT_ROWS[] = "ui/compactRows";
constexpr char KEY_SHOW_STREAM_TOOLBAR[] = "ui/streamToolbar";
constexpr char KEY_SHOW_OVERVIEW_RAIL[] = "ui/showOverviewRail";
constexpr char KEY_HISTOGRAM_ONLY_SHOWN_ROWS[] = "ui/histogramCountsOnlyShownRows";
constexpr char KEY_OVERVIEW_RAIL_WIDTH[] = "ui/overviewRailWidth";
constexpr char KEY_AUTO_DETECT_ROTATED_HISTORY[] = "ui/autoDetectRotatedHistory";
constexpr char KEY_RESTORE_LAST_SESSION[] = "recentSessions/restoreLastSessionOnLaunch";
constexpr char KEY_LISTEN_AGAIN_AT_START[] = "recentSessions/listenAgainAtStart";
constexpr char KEY_MAX_RECENT_SESSIONS[] = "recentSessions/maxEntries";

/** The saved names of the widths. */
constexpr std::array<std::pair<OverviewRailWidthMode, const char *>, 3> RAIL_WIDTH_NAMES{
    {
        {OverviewRailWidthMode::Narrow, "narrow"},
        {OverviewRailWidthMode::Medium, "medium"},
        {OverviewRailWidthMode::Wide, "wide"},
    },
};

/** The saved names of the kinds of log font. */
constexpr std::array<std::pair<LogFontKind, const char *>, 3> LOG_FONT_NAMES{
    {
        {LogFontKind::Default, "default"},
        {LogFontKind::Interface, "interface"},
        {LogFontKind::Custom, "custom"},
    },
};
} // namespace

AppSettings::AppSettings(QSettings &store, QObject *parent)
    : QObject(parent), mStore(store)
{
    // Saved by an old version. Nothing reads them.
    mStore.remove(QStringLiteral("appearance"));
}

bool AppSettings::ReadBool(const char *key, bool defaultValue) const
{
    return SyncStore(mStore).value(QLatin1String(key), defaultValue).toBool();
}

void AppSettings::Write(const char *key, const QVariant &value)
{
    mStore.setValue(QLatin1String(key), value);
    SyncStore(mStore);
}

std::size_t AppSettings::RetentionLines() const
{
    const QSettings &settings = SyncStore(mStore);
    bool ok = false;
    const qulonglong lines = settings.value(QLatin1String(KEY_RETENTION_LINES)).toULongLong(&ok);
    if (!ok || lines < loglib::MIN_RETENTION_LINES || lines > loglib::MAX_RETENTION_LINES)
    {
        return loglib::DEFAULT_RETENTION_LINES;
    }
    return static_cast<std::size_t>(lines);
}

void AppSettings::SetRetentionLines(std::size_t lines)
{
    const std::size_t allowed = std::clamp(lines, loglib::MIN_RETENTION_LINES, loglib::MAX_RETENTION_LINES);
    if (allowed == RetentionLines())
    {
        return;
    }
    Write(KEY_RETENTION_LINES, static_cast<qulonglong>(allowed));
    emit retentionLinesChanged(allowed);
}

bool AppSettings::StreamNewestFirst() const
{
    return ReadBool(KEY_STREAM_NEWEST_FIRST, false);
}

void AppSettings::SetStreamNewestFirst(bool newestFirst)
{
    if (newestFirst == StreamNewestFirst())
    {
        return;
    }
    Write(KEY_STREAM_NEWEST_FIRST, newestFirst);
    emit streamNewestFirstChanged(newestFirst);
}

bool AppSettings::FileNewestFirst() const
{
    return ReadBool(KEY_FILE_NEWEST_FIRST, false);
}

void AppSettings::SetFileNewestFirst(bool newestFirst)
{
    if (newestFirst == FileNewestFirst())
    {
        return;
    }
    Write(KEY_FILE_NEWEST_FIRST, newestFirst);
    emit fileNewestFirstChanged(newestFirst);
}

QString AppSettings::Theme() const
{
    const QSettings &settings = SyncStore(mStore);
    return settings.value(QLatin1String(KEY_THEME)).toString();
}

void AppSettings::SetTheme(const QString &name)
{
    if (name == Theme())
    {
        return;
    }
    Write(KEY_THEME, name);
    emit themeChanged(name);
}

bool AppSettings::ShowLevelIcons() const
{
    return ReadBool(KEY_SHOW_LEVEL_ICONS, true);
}

void AppSettings::SetShowLevelIcons(bool show)
{
    if (show == ShowLevelIcons())
    {
        return;
    }
    Write(KEY_SHOW_LEVEL_ICONS, show);
    emit showLevelIconsChanged(show);
}

bool AppSettings::HighContrastLevels() const
{
    return ReadBool(KEY_HIGH_CONTRAST_LEVELS, false);
}

void AppSettings::SetHighContrastLevels(bool highContrast)
{
    if (highContrast == HighContrastLevels())
    {
        return;
    }
    Write(KEY_HIGH_CONTRAST_LEVELS, highContrast);
    emit highContrastLevelsChanged(highContrast);
}

LogFontChoice AppSettings::LogFont() const
{
    const QSettings &settings = SyncStore(mStore);
    LogFontChoice choice;
    const QString saved = settings.value(QLatin1String(KEY_LOG_FONT)).toString();
    for (const auto &[kind, name] : LOG_FONT_NAMES)
    {
        if (saved.compare(QLatin1String(name), Qt::CaseInsensitive) == 0)
        {
            choice.kind = kind;
        }
    }
    if (choice.kind == LogFontKind::Custom)
    {
        choice.family = settings.value(QLatin1String(KEY_LOG_FONT_FAMILY)).toString();
        if (choice.family.isEmpty())
        {
            choice.kind = LogFontKind::Default;
        }
    }
    const int size = settings.value(QLatin1String(KEY_LOG_FONT_SIZE)).toInt();
    if (size >= LOWEST_LOG_FONT_SIZE && size <= HIGHEST_LOG_FONT_SIZE)
    {
        choice.pointSize = size;
    }
    return choice;
}

void AppSettings::SetLogFont(const LogFontChoice &choice)
{
    LogFontChoice allowed = choice;
    if (allowed.kind != LogFontKind::Custom)
    {
        allowed.family.clear();
    }
    if (allowed.pointSize != 0)
    {
        allowed.pointSize = std::clamp(allowed.pointSize, LOWEST_LOG_FONT_SIZE, HIGHEST_LOG_FONT_SIZE);
    }
    if (allowed == LogFont())
    {
        return;
    }
    for (const auto &[kind, name] : LOG_FONT_NAMES)
    {
        if (kind == allowed.kind)
        {
            Write(KEY_LOG_FONT, QLatin1String(name));
        }
    }
    Write(KEY_LOG_FONT_FAMILY, allowed.family);
    Write(KEY_LOG_FONT_SIZE, allowed.pointSize);
    emit logFontChanged(allowed);
}

int AppSettings::TableZoom() const
{
    constexpr int ACTUAL_SIZE = 100;
    const QSettings &settings = SyncStore(mStore);
    bool ok = false;
    const int percent = settings.value(QLatin1String(KEY_TABLE_ZOOM)).toInt(&ok);
    return ok ? std::clamp(percent, LOWEST_TABLE_ZOOM, HIGHEST_TABLE_ZOOM) : ACTUAL_SIZE;
}

void AppSettings::SetTableZoom(int percent)
{
    const int allowed = std::clamp(percent, LOWEST_TABLE_ZOOM, HIGHEST_TABLE_ZOOM);
    if (allowed == TableZoom())
    {
        return;
    }
    Write(KEY_TABLE_ZOOM, allowed);
    emit tableZoomChanged(allowed);
}

bool AppSettings::CompactRows() const
{
    return ReadBool(KEY_COMPACT_ROWS, true);
}

void AppSettings::SetCompactRows(bool compact)
{
    if (compact == CompactRows())
    {
        return;
    }
    Write(KEY_COMPACT_ROWS, compact);
    emit compactRowsChanged(compact);
}

bool AppSettings::ShowStreamToolbar() const
{
    return ReadBool(KEY_SHOW_STREAM_TOOLBAR, true);
}

void AppSettings::SetShowStreamToolbar(bool show)
{
    if (show == ShowStreamToolbar())
    {
        return;
    }
    Write(KEY_SHOW_STREAM_TOOLBAR, show);
    emit showStreamToolbarChanged(show);
}

bool AppSettings::ShowOverviewRail() const
{
    return ReadBool(KEY_SHOW_OVERVIEW_RAIL, true);
}

void AppSettings::SetShowOverviewRail(bool show)
{
    if (show == ShowOverviewRail())
    {
        return;
    }
    Write(KEY_SHOW_OVERVIEW_RAIL, show);
    emit showOverviewRailChanged(show);
}

bool AppSettings::HistogramCountsOnlyShownRows() const
{
    return ReadBool(KEY_HISTOGRAM_ONLY_SHOWN_ROWS, true);
}

void AppSettings::SetHistogramCountsOnlyShownRows(bool onlyShown)
{
    if (onlyShown == HistogramCountsOnlyShownRows())
    {
        return;
    }
    Write(KEY_HISTOGRAM_ONLY_SHOWN_ROWS, onlyShown);
    emit histogramCountsOnlyShownRowsChanged(onlyShown);
}

OverviewRailWidthMode AppSettings::OverviewRailWidth() const
{
    const QSettings &settings = SyncStore(mStore);
    const QString saved = settings.value(QLatin1String(KEY_OVERVIEW_RAIL_WIDTH)).toString();
    for (const auto &[width, name] : RAIL_WIDTH_NAMES)
    {
        if (saved.compare(QLatin1String(name), Qt::CaseInsensitive) == 0)
        {
            return width;
        }
    }
    return OverviewRailWidthMode::Medium;
}

void AppSettings::SetOverviewRailWidth(OverviewRailWidthMode width)
{
    if (width == OverviewRailWidth())
    {
        return;
    }
    for (const auto &[candidate, name] : RAIL_WIDTH_NAMES)
    {
        if (candidate == width)
        {
            Write(KEY_OVERVIEW_RAIL_WIDTH, QLatin1String(name));
        }
    }
    emit overviewRailWidthChanged(width);
}

bool AppSettings::AutoDetectRotatedHistory() const
{
    return ReadBool(KEY_AUTO_DETECT_ROTATED_HISTORY, true);
}

void AppSettings::SetAutoDetectRotatedHistory(bool detect)
{
    if (detect == AutoDetectRotatedHistory())
    {
        return;
    }
    Write(KEY_AUTO_DETECT_ROTATED_HISTORY, detect);
    emit autoDetectRotatedHistoryChanged(detect);
}

bool AppSettings::RestoreLastSession() const
{
    return ReadBool(KEY_RESTORE_LAST_SESSION, true);
}

void AppSettings::SetRestoreLastSession(bool restore)
{
    if (restore != RestoreLastSession())
    {
        Write(KEY_RESTORE_LAST_SESSION, restore);
    }
}

bool AppSettings::ListenAgainAtStart() const
{
    return ReadBool(KEY_LISTEN_AGAIN_AT_START, true);
}

void AppSettings::SetListenAgainAtStart(bool listen)
{
    if (listen != ListenAgainAtStart())
    {
        Write(KEY_LISTEN_AGAIN_AT_START, listen);
    }
}

int AppSettings::MaxRecentSessions() const
{
    const QSettings &settings = SyncStore(mStore);
    bool ok = false;
    const int count = settings.value(QLatin1String(KEY_MAX_RECENT_SESSIONS)).toInt(&ok);
    return ok ? std::clamp(count, LOWEST_MAX_RECENT_SESSIONS, HIGHEST_MAX_RECENT_SESSIONS)
              : DEFAULT_MAX_RECENT_SESSIONS;
}

void AppSettings::SetMaxRecentSessions(int count)
{
    const int allowed = std::clamp(count, LOWEST_MAX_RECENT_SESSIONS, HIGHEST_MAX_RECENT_SESSIONS);
    if (allowed == MaxRecentSessions())
    {
        return;
    }
    Write(KEY_MAX_RECENT_SESSIONS, allowed);
}

} // namespace logapp
