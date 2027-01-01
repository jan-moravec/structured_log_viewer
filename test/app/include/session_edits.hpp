/**
 * @brief Changes and reads a session the way a user does, for tests.
 *
 * A test that needs an unsaved change, the configuration that a session would save, or a view that is already set up
 * gets them here through the same functions that the program calls.
 */
#pragma once

#include "models/log_model.hpp"
#include "session/log_session.hpp"
#include "support/qstring_path.hpp"

#include <loglib/config/log_configuration.hpp>
#include <loglib/config/session_view.hpp>

#include <QString>
#include <QTemporaryDir>

#include <utility>

using namespace logapp;

namespace apptest_support
{

/** @brief Adds a highlight rule, so that the session has a change that is not saved. */
inline void MakeUnsavedChange(LogSession &session)
{
    session.SetHighlightRules({{.name = "rule"}});
}

/**
 * @brief The configuration of a session as it is saved to a file. The session counts as saved afterwards.
 *
 * @throws std::exception if the file cannot be written or read.
 */
[[nodiscard]] inline loglib::LogConfiguration SavedConfigurationOf(LogSession &session)
{
    const QTemporaryDir folder;
    const QString path = folder.filePath(QStringLiteral("session.json"));
    session.SaveToFile(path, loglib::SaveScope::Full);
    return loglib::LoadConfiguration(logapp::QStringToFsPath(path));
}

/** @brief Loads a configuration with the columns of the session and another view. */
inline void ApplyView(LogSession &session, loglib::SessionView view)
{
    loglib::LogConfiguration configuration;
    configuration.columns = session.Model()->Layout().Columns();
    configuration.view = std::move(view);
    session.ApplyConfiguration(std::move(configuration), {}, LogSession::SortTime::Now);
}

} // namespace apptest_support
