/**
 * @brief Description of where a log came from.
 *
 * A SourceDescriptor records the kind of source, such as a file or a network stream, its format and settings, and the
 * locations to reopen it from. It holds everything that is needed to open the source again the same way. Each location
 * keeps the path to open and a normalized key used to tell whether two paths are the same file.
 *
 * This is part of the config module.
 */
#pragma once

#include "loglib/config/format_spec.hpp"
#include "loglib/core/path_key.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace loglib
{

/**
 * @brief One saved source path, with the form to open and a normalized form to compare.
 *
 * path keeps the original spelling and is the path to open. key is the form that tells whether two paths are the same
 * file, made by MakePathKey for a file, and anchors refer to a source by it. A network source has no file, so its path
 * and its key are both the address. The saved file must hold a key for every locator.
 */
struct SourceLocator
{
    std::string path;
    std::string key;

    friend bool operator==(const SourceLocator &, const SourceLocator &) = default;
};

/**
 * @brief The certificates of a listener that accepts encrypted connections.
 *
 * It holds paths only, as UTF-8 text. The content of a certificate or a key is never saved.
 */
struct ListenerTls
{
    std::string certificateChain;
    std::string privateKey;
    /** @brief The authorities that sign the certificates of the clients. Empty to use those of the system. */
    std::string caBundle;
    bool requireClientCertificate = false;

    friend bool operator==(const ListenerTls &, const ListenerTls &) = default;
};

/**
 * @brief How to listen for a network stream again, apart from the address and the format.
 *
 * The locator of the source has the protocol, the address and the port. A session saved without these settings gets the
 * defaults.
 */
struct ListenerSettings
{
    /** @brief How many clients may be connected at the same time unless the user chooses another number. */
    static constexpr std::size_t DEFAULT_MAX_CLIENTS = 16;

    /** @brief Whether to detect the format from the first bytes. The format of the source is then only the last one. */
    bool detectFormat = false;
    /** @brief Only used with TCP. */
    std::size_t maxClients = DEFAULT_MAX_CLIENTS;
    std::optional<ListenerTls> tls;
    /**
     * @brief Whether the user has to agree before the application listens.
     *
     * It is set for a session that came from a file, because such a file can be written by anyone and must not open a
     * port. The file has this value only while it is set.
     */
    bool askBeforeStart = false;

    friend bool operator==(const ListenerSettings &, const ListenerSettings &) = default;
};

/**
 * @brief Where a log came from, as saved in a configuration.
 *
 * An empty source in LogConfiguration means none is bound. The application may reopen the source on load, and if that
 * fails the columns and filters still apply. An unknown field in a saved source is an error, as for any other part of
 * a configuration.
 *
 * Locators hold each path together with its comparison key, so the two cannot get out of step. The saved file keeps
 * them as a list of objects with the keys path and key.
 */
struct SourceDescriptor
{
    /** @brief What the source reads from. */
    enum class Kind
    {
        File,
        NetworkStream,
        /**
         * @brief Standard input from a pipe. It is used once per session and is not reopened automatically, so
         * applications do not save such a session. Its locator is the name <stdin>.
         */
        Stdin,
    };

    Kind kind = Kind::File;
    /**
     * @brief The parser the source was opened with, and its settings.
     *
     * It is saved because a network stream has nothing to look at when it is restored, and a live session chooses its
     * parser before the first byte arrives. The regex settings are saved with the pattern, so a restored session parses
     * multi-line records as it did, whether or not a template for the pattern still exists. The name of the matching
     * template, if there is one, is looked up for display with RegexTemplateCatalog::FindByPattern.
     */
    FormatSpec format;
    std::vector<SourceLocator> locators;
    /**
     * @brief Whether files added later also bring in their rotated companions. A restore opens the saved locators as
     * they are and does not search again. Configurations saved without this value get true.
     */
    bool followRotationSiblings = true;
    /**
     * @brief Whether the last file is followed as it grows. The files before it are its older rotated files.
     *
     * Only used with files. The saved file has this value only while it is set.
     */
    bool follow = false;
    /** @brief Only used with a network stream. */
    std::optional<ListenerSettings> listener;
};

/** @brief True if there is a source with at least one locator, so that it can be opened. */
[[nodiscard]] inline bool HasLocators(const std::optional<SourceDescriptor> &source) noexcept
{
    return source.has_value() && !source->locators.empty();
}

/**
 * @brief True if the source can be opened again later, so that a session with it is worth saving.
 *
 * Files are read again, a followed file is followed again, and a network stream listens on the same address again. The
 * other end of standard input is gone.
 */
[[nodiscard]] inline bool CanReopen(const std::optional<SourceDescriptor> &source) noexcept
{
    return source.has_value() && !source->locators.empty() && source->kind != SourceDescriptor::Kind::Stdin;
}

/** @brief Adds a file, given as UTF-8 text, to a source with the key that MakePathKey gives for it. */
inline void AppendLocator(SourceDescriptor &target, std::string path)
{
    // Read the text as UTF-8. A plain string would be read in the code page of the system on Windows, and a non-ASCII
    // name would get a key that differs from the key of the same file elsewhere.
    std::string key = MakePathKey(std::filesystem::path(std::u8string(path.begin(), path.end())));
    target.locators.push_back({.path = std::move(path), .key = std::move(key)});
}

/** @brief True if the key is the key of any locator. */
[[nodiscard]] inline bool ContainsPathKey(const SourceDescriptor &source, std::string_view key) noexcept
{
    return std::ranges::any_of(source.locators, [key](const SourceLocator &locator) { return locator.key == key; });
}

} // namespace loglib
