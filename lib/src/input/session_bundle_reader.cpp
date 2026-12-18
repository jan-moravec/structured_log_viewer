#include "loglib/input/internal/session_bundle_reader.hpp"

#include "loglib/core/diagnostic_fields.hpp"
#include "loglib/core/error.hpp"
#include "loglib/core/internal/path_encoding.hpp"
#include "loglib/core/internal/temp_file.hpp"
#include "loglib/input/internal/decompress.hpp"

#include <fmt/format.h>

#include <chrono>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace loglib::internal
{

namespace
{

constexpr std::size_t MAX_METADATA_LINE_BYTES = std::size_t{64} << 20U;

} // namespace

OpenedFile OpenSessionBundle(const std::filesystem::path &path, const DecompressedFile::Options &options)
{
    const InputInfo info = InspectInput(path);
    if (info.codec != DecompressedFile::Codec::Zstd)
    {
        throw FormatError(fmt::format("Session bundle '{}' is not a zstd file", PathToUtf8(path)));
    }

    const auto log = options.logger.with({field::INPUT, PathToUtf8(path)});
    const auto started = std::chrono::steady_clock::now();
    auto rows = std::make_shared<TempFile>();
    std::string metadataLine;
    std::optional<SessionBundleMetadata> metadata;
    std::size_t rowBytes = 0;
    DecompressInto(
        path,
        info.codec,
        [&](std::string_view bytes) {
            if (!metadata)
            {
                const std::size_t newline = bytes.find('\n');
                const std::string_view part = bytes.substr(0, newline);
                if (metadataLine.size() + part.size() > MAX_METADATA_LINE_BYTES)
                {
                    throw FormatError(
                        fmt::format(
                            "The metadata line of session bundle '{}' exceeds the {}-byte limit",
                            PathToUtf8(path),
                            MAX_METADATA_LINE_BYTES
                        )
                    );
                }
                metadataLine.append(part);
                if (newline == std::string_view::npos)
                {
                    return;
                }
                metadata = ParseSessionBundleMetadata(metadataLine);
                bytes.remove_prefix(newline + 1);
            }
            rows->Write(bytes);
            rowBytes += bytes.size();
        },
        {.maxDecompressedBytes = options.maxDecompressedBytes},
        options.progress,
        options.stopToken
    );
    if (!metadata)
    {
        throw FormatError(fmt::format("Session bundle '{}' has no metadata line terminator", PathToUtf8(path)));
    }
    rows->Close();
    log.debug(
        {field::CODEC,
         CodecName(info.codec),
         field::BYTES,
         rowBytes,
         field::ELAPSED_MS,
         std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started)},
        "file decompressed"
    );

    OpenedFile opened;
    opened.bundle = std::move(metadata);
    opened.effectivePath = rows->Path();
    opened.codec = info.codec;
    opened.compressedSize = info.size;
    opened.decompressedSize = rowBytes;
    opened.source = std::make_unique<FileLineSource>(opened.effectivePath, path);
    // The file is unmapped first and the temporary copy is deleted after it.
    opened.source->AttachLifetimeAnchor(std::move(rows));
    return opened;
}

} // namespace loglib::internal
