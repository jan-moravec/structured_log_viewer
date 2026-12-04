#include "loglib/input/file_loading.hpp"

#include "loglib/core/error.hpp"
#include "loglib/core/internal/path_encoding.hpp"
#include "loglib/input/internal/session_bundle_reader.hpp"
#include "loglib/input/table_loader.hpp"
#include "loglib/parse/format_detection.hpp"
#include "loglib/parse/regex_templates.hpp"

#include <fmt/format.h>

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <utility>

namespace loglib
{

OpenedFile OpenFileSource(const std::filesystem::path &path, const OpenFileOptions &options)
{
    if (HasSessionBundleExtension(path))
    {
        return internal::OpenSessionBundle(path, options);
    }

    auto file = std::make_shared<DecompressedFile>(DecompressedFile::Open(
        path,
        {
            .maxDecompressedBytes = options.maxDecompressedBytes,
            .progress = options.progress,
            .stopToken = options.stopToken,
        }
    ));

    OpenedFile opened;
    opened.effectivePath = file->EffectivePath();
    opened.codec = file->DetectedCodec();
    opened.compressedSize = file->CompressedSize();
    opened.decompressedSize = file->DecompressedSize();
    opened.source = std::make_unique<FileLineSource>(opened.effectivePath, path);
    // The file is unmapped first and the temporary copy is deleted after it.
    opened.source->AttachLifetimeAnchor(std::move(file));
    return opened;
}

namespace
{

// Content that detection does not recognize is reported instead of being pushed through the JSON parser.
FormatSpec FormatForHead(
    const std::string &head, const std::filesystem::path &file, const RegexTemplateCatalog &catalog
)
{
    const std::optional<FormatSpec> detected = DetectFormat(head, catalog);
    if (!detected)
    {
        throw FormatError(fmt::format("Input file '{}' could not be parsed.", internal::PathToUtf8(file)));
    }
    return *detected;
}

} // namespace

LoadResult LoadFile(const std::filesystem::path &file, LoadOptions options)
{
    std::error_code ec;
    if (!std::filesystem::exists(file, ec) || ec)
    {
        throw IoError(fmt::format("File '{}' does not exist.", internal::PathToUtf8(file)));
    }
    if (std::filesystem::is_regular_file(file, ec) && std::filesystem::file_size(file, ec) == 0)
    {
        throw IoError(fmt::format("File '{}' is empty.", internal::PathToUtf8(file)));
    }

    OpenedFile opened = OpenFileSource(file, OpenFileOptions{.stopToken = options.stopToken});

    LoadResult result;
    result.bundle = opened.bundle;
    result.table.SetTimeSettings(
        {.displayZone = options.displayTimeZone, .defaultSourceZone = options.defaultSourceTimeZone}
    );
    if (options.configuration)
    {
        result.table.SetLayout(ColumnLayout(std::move(options.configuration->columns)));
        result.view = std::move(options.configuration->view);
    }
    else if (opened.bundle)
    {
        result.table.SetLayout(ColumnLayout(opened.bundle->configuration.columns));
        result.view = opened.bundle->configuration.view;
    }
    result.warnings = result.table.TakeLayoutWarnings();

    // The rows of a bundle are normalized JSON, however many there are.
    const FormatSpec format = opened.bundle
                                  ? FormatSpec{.format = LogFormat::Json}
                                  : FormatForHead(ReadProbeHead(opened.effectivePath), file, options.regexTemplates);

    ParseOutcome outcome = ParseIntoTable(
        result.table, std::move(opened.source), format, ParserOptionsFor(result.table, options.stopToken)
    );
    if (outcome.cancelled)
    {
        throw OperationCancelled("Loading cancelled");
    }
    result.errors = std::move(outcome.errors);
    for (ParseError &error : FinishLoading(result.table))
    {
        result.errors.push_back(std::move(error));
    }
    return result;
}

} // namespace loglib
