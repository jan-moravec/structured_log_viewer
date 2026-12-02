#include "loglib/config/session_bundle_format.hpp"

#include "loglib/config/internal/log_configuration_glaze_meta.hpp"
#include "loglib/core/error.hpp"
#include "loglib/core/internal/glaze_options.hpp"

#include <glaze/glaze.hpp>

#include <algorithm>
#include <cctype>
#include <optional>
#include <string>
#include <string_view>

namespace loglib::internal
{
namespace
{

struct SessionBundleMetadataFields
{
    std::uint32_t formatVersion = 0;
    std::uint64_t rowCount = 0;
    ConfigurationDocument configuration;
};

struct SessionBundleMetadataEnvelope
{
    std::optional<SessionBundleMetadataFields> bundle;
};

} // namespace
} // namespace loglib::internal

// NOLINTBEGIN(readability-identifier-naming)
template <> struct glz::meta<loglib::internal::SessionBundleMetadataFields>
{
    using T = loglib::internal::SessionBundleMetadataFields;
    static constexpr auto value =
        object("formatVersion", &T::formatVersion, "rowCount", &T::rowCount, "configuration", &T::configuration);
};

template <> struct glz::meta<loglib::internal::SessionBundleMetadataEnvelope>
{
    using T = loglib::internal::SessionBundleMetadataEnvelope;
    static constexpr auto value = object("__slv_bundle__", &T::bundle);
};
// NOLINTEND(readability-identifier-naming)

namespace loglib
{

SessionBundleMetadata ParseSessionBundleMetadata(std::string_view json)
{
    internal::SessionBundleMetadataEnvelope envelope;
    const auto error = glz::read<internal::CONFIGURATION_OPTS>(envelope, json);
    if (error)
    {
        throw FormatError("Session bundle metadata is malformed: " + internal::DescribeConfigurationError(error, json));
    }
    if (!envelope.bundle.has_value())
    {
        throw FormatError("Session bundle metadata envelope is missing");
    }
    if (envelope.bundle->formatVersion != SESSION_BUNDLE_FORMAT_VERSION)
    {
        throw FormatError(
            "Unsupported session bundle format version " + std::to_string(envelope.bundle->formatVersion) +
            " (expected " + std::to_string(SESSION_BUNDLE_FORMAT_VERSION) + ")"
        );
    }
    if (envelope.bundle->rowCount > SESSION_BUNDLE_MAX_ROWS)
    {
        throw FormatError(
            "Session bundle row count exceeds the " + std::to_string(SESSION_BUNDLE_MAX_ROWS) + "-row limit"
        );
    }
    if (envelope.bundle->configuration.version != internal::CONFIGURATION_FORMAT_VERSION)
    {
        throw FormatError(
            "Session bundle configuration has version " + std::to_string(envelope.bundle->configuration.version) +
            " (expected " + std::to_string(internal::CONFIGURATION_FORMAT_VERSION) + ")"
        );
    }
    if (const auto problem = internal::FindDocumentProblem(envelope.bundle->configuration); problem.has_value())
    {
        throw FormatError("Session bundle metadata is malformed: " + *problem);
    }
    return SessionBundleMetadata{
        .formatVersion = envelope.bundle->formatVersion,
        .rowCount = envelope.bundle->rowCount,
        .configuration = internal::MakeConfiguration(std::move(envelope.bundle->configuration)),
    };
}

std::string SerializeSessionBundleMetadata(std::uint64_t rowCount, const LogConfiguration &configuration)
{
    return R"({"__slv_bundle__":{"formatVersion":)" + std::to_string(SESSION_BUNDLE_FORMAT_VERSION) +
           R"(,"rowCount":)" + std::to_string(rowCount) + R"(,"configuration":)" +
           SerializeConfiguration(configuration, SaveScope::Full, ConfigurationLayout::Compact) + "}}";
}

bool HasSessionBundleExtension(const std::filesystem::path &path)
{
    const std::string extension = path.extension().string();
    return std::ranges::equal(extension, std::string_view(SESSION_BUNDLE_EXTENSION), [](char left, char right) {
        return std::tolower(static_cast<unsigned char>(left)) == std::tolower(static_cast<unsigned char>(right));
    });
}

} // namespace loglib
