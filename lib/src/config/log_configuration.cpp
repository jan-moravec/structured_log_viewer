#include "loglib/config/log_configuration.hpp"
#include "loglib/config/internal/log_configuration_glaze_meta.hpp"
#include "loglib/core/error.hpp"
#include "loglib/core/internal/glaze_options.hpp"
#include "loglib/core/internal/path_encoding.hpp"
#include "loglib/core/internal/temp_file.hpp"

#include <fmt/format.h>
#include <glaze/glaze.hpp>

#include <algorithm>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace loglib
{

LogConfiguration LoadConfiguration(const std::filesystem::path &path)
{
    const std::ifstream file(path);
    if (!file.is_open())
    {
        throw IoError("Failed to open file '" + internal::PathToUtf8(path) + "'.");
    }
    std::ostringstream buffer;
    buffer << file.rdbuf();
    return ParseConfiguration(buffer.str(), internal::PathToUtf8(path));
}

LogConfiguration ParseConfiguration(std::string_view content, std::string_view origin)
{
    const std::string name = origin.empty() ? std::string("configuration") : fmt::format("configuration '{}'", origin);

    // The document is parsed on its own first, so a mid-file error leaves nothing half built.
    internal::ConfigurationDocument document;
    const auto error = glz::read<internal::CONFIGURATION_OPTS>(document, content);
    if (error)
    {
        throw FormatError(fmt::format("Invalid {}: {}", name, internal::DescribeConfigurationError(error, content)));
    }
    if (document.version != internal::CONFIGURATION_FORMAT_VERSION)
    {
        throw FormatError(
            fmt::format(
                "Invalid {}: the version is {}, but only version {} is supported.",
                name,
                document.version,
                internal::CONFIGURATION_FORMAT_VERSION
            )
        );
    }
    if (const auto problem = internal::FindDocumentProblem(document); problem.has_value())
    {
        throw FormatError(fmt::format("Invalid {}: {}", name, *problem));
    }
    return internal::MakeConfiguration(std::move(document));
}

std::string SerializeConfiguration(const LogConfiguration &configuration, SaveScope scope, ConfigurationLayout layout)
{
    const internal::ConfigurationDocument document = internal::MakeDocument(configuration, scope);
    std::string json;
    const auto error = layout == ConfigurationLayout::Compact
                           ? glz::write<internal::CONFIGURATION_COMPACT_OPTS>(document, json)
                           : glz::write<internal::CONFIGURATION_OPTS>(document, json);
    if (error)
    {
        throw IoError("Failed to serialize configuration: " + glz::format_error(error));
    }
    return json;
}

void SaveConfiguration(const LogConfiguration &configuration, const std::filesystem::path &path, SaveScope scope)
{
    const std::string json = SerializeConfiguration(configuration, scope);

    // The text goes to a temporary file that is renamed over the destination, so a crash or a full disk never leaves a
    // truncated file behind.
    internal::TempFile file(path);
    file.Write(json);
    file.ReplaceDestination(path);
}

} // namespace loglib
