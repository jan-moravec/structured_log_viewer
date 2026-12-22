/**
 * @brief The keys of the fields in loglib's diagnostic log lines, and in the lines the programs write next to them.
 *
 * Every key that loglib, the desktop program or slp writes is named here once, so a key means the same thing in every
 * line and a reader can filter on it across modules. A log call uses these constants and never spells a key as a
 * string. A new key is added here, with its type and meaning, before it is used. The keys jspdlog writes itself, such
 * as logger, level, message, error and source, are not repeated here and are not used for anything else.
 *
 * This is part of the core module. It holds names only.
 */
#pragma once

#include <string_view>

namespace loglib::field
{

/**
 * @brief The file being read, as UTF-8 text, or the display name of a producer.
 *
 * loglib binds it. A call passes it only on a logger that does not have it bound.
 */
inline constexpr std::string_view INPUT = "input";
/**
 * @brief The address a server producer listens on, as text.
 *
 * loglib binds it. A call passes it only on a logger that does not have it bound.
 */
inline constexpr std::string_view LISTEN = "listen";
/**
 * @brief The address and port of one network client, as text.
 *
 * loglib binds it. A call passes it only on a logger that does not have it bound.
 */
inline constexpr std::string_view PEER = "peer";
/** @brief The program's own identifier of a session. Bound by the desktop program, not by loglib. */
inline constexpr std::string_view SESSION = "session";
/** @brief The slp command that runs, such as query or tail. Bound by slp, not by loglib. */
inline constexpr std::string_view COMMAND = "command";

/** @brief The name of a log format, as text. */
inline constexpr std::string_view FORMAT = "format";
/** @brief The name of a compression codec, as text. */
inline constexpr std::string_view CODEC = "codec";
/** @brief A number of rows, as an integer. */
inline constexpr std::string_view ROWS = "rows";
/** @brief A number of parse errors, as an integer. */
inline constexpr std::string_view ERRORS = "errors";
/** @brief A number of bytes, as an integer. */
inline constexpr std::string_view BYTES = "bytes";
/** @brief A number of worker threads, as an integer. */
inline constexpr std::string_view THREADS = "threads";
/** @brief How long something took, as a duration in milliseconds. */
inline constexpr std::string_view ELAPSED_MS = "elapsed_ms";
/** @brief Whether the work was stopped before its end, as a boolean. */
inline constexpr std::string_view CANCELLED = "cancelled";
/** @brief Bytes a producer dropped because its queue was full or a line was too long, as an integer. */
inline constexpr std::string_view DROPPED_BYTES = "dropped_bytes";
/** @brief A number of network clients, as an integer. */
inline constexpr std::string_view CLIENTS = "clients";
/** @brief The version of the program, as text. Written by the programs, not by loglib. */
inline constexpr std::string_view VERSION = "version";
/** @brief The exit code of the program, as an integer. Written by the programs, not by loglib. */
inline constexpr std::string_view EXIT_CODE = "exit_code";

} // namespace loglib::field
