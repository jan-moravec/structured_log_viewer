#include "load_table.hpp"

#include "console.hpp"
#include "platform.hpp"
#include "session_config.hpp"
#include "text_util.hpp"

#include <loglib/config/log_configuration.hpp>
#include <loglib/config/session_bundle_format.hpp>
#include <loglib/core/error.hpp>
#include <loglib/core/stream_line_source.hpp>
#include <loglib/input/decompressed_file.hpp>
#include <loglib/input/file_loading.hpp>
#include <loglib/input/source_plan.hpp>
#include <loglib/input/stdin_bytes_producer.hpp>
#include <loglib/input/table_loader.hpp>
#include <loglib/parse/format_detection.hpp>
#include <loglib/parse/parse.hpp>
#include <loglib/parse/regex_template_catalog.hpp>
#include <loglib/parse/regex_templates.hpp>
#include <loglib/support/user_paths.hpp>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <memory>
#include <span>
#include <sstream>
#include <system_error>
#include <utility>

namespace slp
{

namespace
{

[[nodiscard]] Failure LoadFail(ExitCode code, std::string_view sentence)
{
    return MakeFailure(code, {}, sentence);
}

[[nodiscard]] std::optional<loglib::LogFormat> ToSourceFormat(InputFormat format) noexcept
{
    switch (format)
    {
    case InputFormat::Auto:
        return std::nullopt;
    case InputFormat::Json:
        return loglib::LogFormat::Json;
    case InputFormat::Logfmt:
        return loglib::LogFormat::Logfmt;
    case InputFormat::Csv:
        return loglib::LogFormat::Csv;
    case InputFormat::Regex:
        return loglib::LogFormat::Regex;
    }
    return std::nullopt;
}

[[nodiscard]] std::filesystem::path TemplateDirectory(const GlobalOptions &global)
{
    return global.templateDir ? *global.templateDir : loglib::UserRegexTemplateDirectory();
}

/**
 * Finds the file of a user template by its slug, which is the file name without .json. Any letter case matches, also in
 * the extension, because slp formats lists such a file too. The spelling as typed wins, then the first path in order,
 * which is what slp formats --show picks.
 */
[[nodiscard]] std::optional<std::filesystem::path> FindTemplateFile(
    const std::filesystem::path &directory, const std::string &slug
)
{
    std::error_code ec;
    std::filesystem::path exact = directory / (slug + ".json");
    if (std::filesystem::is_regular_file(exact, ec))
    {
        return exact;
    }
    // The flag is false for the spelling as typed, so that it sorts first.
    std::optional<std::pair<bool, std::filesystem::path>> found;
    std::filesystem::directory_iterator entry(directory, ec);
    for (; !ec && entry != std::filesystem::directory_iterator{}; entry.increment(ec))
    {
        const std::filesystem::path &path = entry->path();
        const std::string stem = path.stem().string();
        std::error_code statusError;
        if (!EqualsIgnoreCase(stem, slug) || !EqualsIgnoreCase(path.extension().string(), ".json") ||
            !entry->is_regular_file(statusError))
        {
            continue;
        }
        std::pair candidate{stem != slug, path};
        if (!found || candidate < *found)
        {
            found = std::move(candidate);
        }
    }
    return found ? std::optional(std::move(found->second)) : std::nullopt;
}

/** @brief The regex format named by `--regex` or `--regex-template`, with the continuation mode of a template. */
[[nodiscard]] std::expected<loglib::FormatSpec, Failure> ResolveRegexPattern(
    const GlobalOptions &global, const InputOptions &input, const loglib::RegexTemplateCatalog &catalog
)
{
    if (input.regex)
    {
        return loglib::FormatSpec{.format = loglib::LogFormat::Regex, .regex = {.pattern = *input.regex}};
    }
    if (!input.regexTemplate)
    {
        return std::unexpected(LoadFail(ExitCode::Usage, "'--format regex' requires '--regex' or '--regex-template'."));
    }

    const std::string &slug = *input.regexTemplate;
    const std::span<const std::string> slugs = catalog.BuiltinSlugs();
    for (std::size_t i = 0; i < slugs.size(); ++i)
    {
        if (EqualsIgnoreCase(slugs[i], slug))
        {
            const loglib::RegexTemplate &tmpl = catalog.Builtins()[i];
            return loglib::FormatSpec{
                .format = loglib::LogFormat::Regex,
                .regex = tmpl.regex,
                .continuation = tmpl.continuation,
            };
        }
    }

    const std::filesystem::path templateDir = TemplateDirectory(global);
    if (!templateDir.empty())
    {
        if (const auto candidate = FindTemplateFile(templateDir, slug))
        {
            const std::ifstream file(*candidate, std::ios::binary);
            std::ostringstream buffer;
            buffer << file.rdbuf();
            try
            {
                const loglib::RegexTemplate tmpl = loglib::ParseRegexTemplate(buffer.str());
                return loglib::FormatSpec{
                    .format = loglib::LogFormat::Regex,
                    .regex = tmpl.regex,
                    .continuation = tmpl.continuation,
                };
            }
            catch (const std::exception &ex)
            {
                return std::unexpected(LoadFail(
                    ExitCode::Usage,
                    std::format("could not parse regex template '{}': {}", candidate->string(), ex.what())
                ));
            }
        }
        for (const auto &tmpl : loglib::LoadRegexTemplatesFromDirectory(templateDir).templates)
        {
            if (EqualsIgnoreCase(tmpl.name, slug))
            {
                return loglib::FormatSpec{
                    .format = loglib::LogFormat::Regex,
                    .regex = tmpl.regex,
                    .continuation = tmpl.continuation,
                };
            }
        }
    }

    return std::unexpected(LoadFail(ExitCode::Usage, std::format("unknown regex template slug '{}'.", slug)));
}

/**
 * @brief How one source chooses its parser format.
 *
 * The sample is what a pinned `--format` is checked against, and what detection reads when none is pinned.
 */
struct FormatProbe
{
    std::string_view label;
    /** @brief The first bytes of the source. */
    std::string_view sample;
};

/** @brief Loads sources one at a time into one table, in the order given. */
class TableLoader
{
public:
    TableLoader(
        const GlobalOptions &global,
        const InputOptions &input,
        const Console &console,
        const RuntimeContext &runtime,
        loglib::RegexTemplateCatalog catalog
    )
        : mGlobal(&global), mInput(&input), mConsole(&console), mRuntime(&runtime), mCatalog(std::move(catalog))
    {
        mLoaded.table.SetTimeSettings({.displayZone = runtime.timeZone, .sourceTime = {.zone = runtime.timeZone}});
    }

    /** @brief Seeds the configuration from `--config`. */
    [[nodiscard]] std::optional<Failure> SeedConfig()
    {
        if (!mInput->config)
        {
            return std::nullopt;
        }
        auto configuration = LoadConfigFile(*mInput->config);
        if (!configuration)
        {
            return LoadFail(ExitCode::Input, configuration.error());
        }
        mLoaded.table.SetLayout(loglib::ColumnLayout(std::move(configuration->columns)));
        mLoaded.view = std::move(configuration->view);
        ReportConfigurationWarnings();
        return std::nullopt;
    }

    /** @brief Loads plain paths, expanded with their rotated siblings. */
    [[nodiscard]] std::optional<Failure> AddPaths(const std::vector<std::filesystem::path> &paths)
    {
        if (paths.empty())
        {
            return std::nullopt;
        }
        loglib::FilePlanOptions planOptions;
        planOptions.rotationHistory = !mGlobal->noRotationHistory;
        const auto plan = loglib::PlanFiles(paths, planOptions);
        if (mConsole->Verbose())
        {
            for (const auto &entry : plan)
            {
                mConsole->Warn("loading " + entry.path.string() + (entry.autoAdded ? " (rotated sibling)" : ""));
            }
        }
        for (const auto &entry : plan)
        {
            if (auto failure = AddFile(entry.path))
            {
                return failure;
            }
        }
        return std::nullopt;
    }

    /** @brief Loads one `.slvbundle`, seeding the configuration from it unless `--config` was given. */
    [[nodiscard]] std::optional<Failure> AddBundle(const std::filesystem::path &path)
    {
        return AddFile(path);
    }

    /** @brief Loads standard input to its end. */
    [[nodiscard]] std::optional<Failure> AddStdin()
    {
        if (loglib::IsStdinInteractive())
        {
            return LoadFail(
                ExitCode::Input, "standard input is a terminal; pipe log data into slp or redirect from a file"
            );
        }

        std::unique_ptr<loglib::StdinBytesProducer> producer;
        try
        {
            loglib::StdinBytesProducer::Options options;
            options.logger = mRuntime->logger;
            producer = std::make_unique<loglib::StdinBytesProducer>(std::move(options));
        }
        catch (const std::exception &ex)
        {
            return LoadFail(ExitCode::Input, std::format("failed to attach to stdin: {}", ex.what()));
        }

        std::string head = ReadHead(*producer);
        if (auto failure = StopCheck())
        {
            return failure;
        }
        auto format = ResolveFormat(FormatProbe{.label = "-", .sample = head});
        if (!format)
        {
            return std::move(format.error());
        }

        auto lineSource = std::make_unique<loglib::StreamLineSource>(std::filesystem::path{"-"});
        try
        {
            // The head is parsed first, then what the producer reads after it.
            ParseStream(*format, *producer, std::move(lineSource), std::move(head));
        }
        catch (const std::exception &ex)
        {
            return LoadFail(ExitCode::Input, std::format("standard input: {}", ex.what()));
        }
        return StopCheck();
    }

    /** @brief Completes deferred type detection and returns the loaded table. */
    [[nodiscard]] LoadedTable Finish()
    {
        for (loglib::ParseError &error : loglib::FinishLoading(mLoaded.table))
        {
            mLoaded.parseErrors.push_back(std::move(error));
            ++mLoaded.parseErrorCount;
        }
        return std::move(mLoaded);
    }

private:
    /**
     * Reads the first bytes of standard input for format detection. It waits as long as the writer needs, because the
     * input is read to its end anyway and a guess from no bytes would pick the wrong format for a slow writer.
     */
    [[nodiscard]] std::string ReadHead(loglib::BytesProducer &producer) const
    {
        constexpr std::size_t CHUNK_BYTES = 4096;
        constexpr auto WAIT_INTERVAL = std::chrono::milliseconds(100);
        std::string head;
        std::vector<char> chunk(CHUNK_BYTES);
        while (head.size() < loglib::PROBE_BYTES_BUDGET && !mRuntime->stop.StopRequested())
        {
            const std::size_t want = std::min(chunk.size(), loglib::PROBE_BYTES_BUDGET - head.size());
            const std::size_t got = producer.Read(std::span<char>(chunk.data(), want));
            if (got != 0)
            {
                head.append(chunk.data(), got);
            }
            else if (producer.IsClosed())
            {
                break;
            }
            else
            {
                producer.WaitForBytes(WAIT_INTERVAL);
            }
        }
        return head;
    }

    [[nodiscard]] std::optional<Failure> AddFile(const std::filesystem::path &displayPath)
    {
        std::error_code ec;
        if (!std::filesystem::exists(displayPath, ec) || ec)
        {
            return OpenFailure(displayPath, "does not exist");
        }
        if (std::filesystem::is_directory(displayPath, ec))
        {
            return OpenFailure(displayPath, "is a directory");
        }
        if (IsDeviceOrPipe(displayPath))
        {
            return OpenFailure(displayPath, DEVICE_OR_PIPE_REASON);
        }

        try
        {
            loglib::OpenedFile opened;
            try
            {
                opened = loglib::OpenFileSource(
                    displayPath,
                    loglib::DecompressedFile::Options{.stopToken = mRuntime->stop, .logger = mRuntime->logger}
                );
            }
            catch (const loglib::FormatError &ex)
            {
                // An unreadable bundle says what is wrong with it. Corrupt compressed data names the source.
                if (loglib::HasSessionBundleExtension(displayPath))
                {
                    throw;
                }
                return OpenFailure(displayPath, ex.what());
            }
            if (opened.bundle)
            {
                // Seed the embedded session before the first source so
                // column pins and filter defaults apply.
                if (mLoaded.table.Data().Sources().empty() && !mInput->config)
                {
                    mLoaded.table.SetLayout(loglib::ColumnLayout(opened.bundle->configuration.columns));
                    mLoaded.view = opened.bundle->configuration.view;
                    ReportConfigurationWarnings();
                }
            }

            const std::filesystem::path &effective = opened.effectivePath;

            const std::string label = displayPath.string();
            const std::string head = loglib::ReadProbeHead(effective);
            auto format = ResolveFormat(FormatProbe{.label = label, .sample = head});
            if (!format)
            {
                return std::move(format.error());
            }

            Parse(*format, std::move(opened.source));
        }
        catch (const loglib::OperationCancelled &)
        {
            return CancelledFailure();
        }
        catch (const loglib::LimitError &ex)
        {
            return LoadFail(ExitCode::Input, ex.what());
        }
        catch (const loglib::FormatError &ex)
        {
            return LoadFail(ExitCode::Input, ex.what());
        }
        catch (const std::exception &ex)
        {
            return OpenFailure(displayPath, ex.what());
        }
        return StopCheck();
    }

    /**
     * Resolves the parser format for one source. A pinned format must accept the sample, unless there is none because
     * the source is empty. Without a pinned format the sample decides, and JSON is the fallback.
     */
    [[nodiscard]] std::expected<loglib::FormatSpec, Failure> ResolveFormat(const FormatProbe &probe)
    {
        if (const auto reason = UnreadableDataReason(probe.sample))
        {
            return std::unexpected(LoadFail(ExitCode::Input, std::format("source '{}': {}", probe.label, *reason)));
        }
        loglib::FormatSpec resolved;
        if (const auto pinned = ToSourceFormat(mInput->format))
        {
            resolved.format = *pinned;
            if (*pinned == loglib::LogFormat::Regex)
            {
                auto regex = ResolveRegexPattern(*mGlobal, *mInput, mCatalog);
                if (!regex)
                {
                    return std::unexpected(std::move(regex.error()));
                }
                resolved = std::move(*regex);
            }
            if (!probe.sample.empty() && !loglib::SampleFitsFormat(probe.sample, resolved))
            {
                return std::unexpected(LoadFail(
                    ExitCode::Input,
                    std::format("source '{}' was rejected by the {} parser.", probe.label, FormatName(*pinned))
                ));
            }
        }
        else
        {
            const auto detected = loglib::DetectFormat(probe.sample, mCatalog);
            // A sample that ends inside its first line says nothing about the format.
            const bool sawLine = probe.sample.contains('\n') || probe.sample.size() < loglib::PROBE_BYTES_BUDGET;
            if (!detected && sawLine && probe.sample.find_first_not_of(" \t\r\n") != std::string_view::npos)
            {
                mConsole->Warn(std::format("no parser recognizes source '{}'; reading it as JSON Lines", probe.label));
            }
            resolved = detected.value_or(loglib::FormatSpec{});
        }
        ApplyLogfmtContinuation(resolved, *mInput);
        if (!mLoaded.format)
        {
            mLoaded.format = resolved;
        }
        return resolved;
    }

    /** @brief Reports once the print formats that the configuration check replaced. */
    void ReportConfigurationWarnings()
    {
        for (const std::string &warning : mLoaded.table.TakeLayoutWarnings())
        {
            mConsole->Warn(warning);
        }
    }

    void Parse(const loglib::FormatSpec &format, std::unique_ptr<loglib::FileLineSource> source)
    {
        Collect(
            loglib::ParseIntoTable(
                mLoaded.table,
                std::move(source),
                format,
                MakeParserOptions(*mGlobal, *mInput, mLoaded.table, mRuntime->stop, mRuntime->logger)
            )
        );
    }

    void ParseStream(
        const loglib::FormatSpec &format,
        loglib::BytesProducer &producer,
        std::unique_ptr<loglib::StreamLineSource> source,
        std::string readAhead
    )
    {
        Collect(
            loglib::ParseIntoTable(
                mLoaded.table,
                producer,
                std::move(source),
                format,
                MakeParserOptions(*mGlobal, *mInput, mLoaded.table, mRuntime->stop, mRuntime->logger),
                std::move(readAhead)
            )
        );
    }

    void Collect(loglib::ParseOutcome outcome)
    {
        for (loglib::ParseError &error : outcome.errors)
        {
            mLoaded.parseErrors.push_back(std::move(error));
        }
        mLoaded.parseErrorCount += outcome.errorCount;
        // Each source adds the lines of its own parse, so several sources add up.
        mLoaded.linesConsumed += outcome.linesConsumed;
    }

    [[nodiscard]] std::optional<Failure> StopCheck() const
    {
        if (mRuntime->stop.StopRequested())
        {
            return CancelledFailure();
        }
        return std::nullopt;
    }

    [[nodiscard]] static Failure OpenFailure(const std::filesystem::path &path, std::string_view reason)
    {
        return LoadFail(ExitCode::Input, std::format("source '{}': {}", path.string(), reason));
    }

    const GlobalOptions *mGlobal;
    const InputOptions *mInput;
    const Console *mConsole;
    const RuntimeContext *mRuntime;
    loglib::RegexTemplateCatalog mCatalog;
    LoadedTable mLoaded;
};

} // namespace

std::optional<std::string> UnreadableDataReason(std::string_view head)
{
    using Codec = loglib::DecompressedFile::Codec;
    if (const Codec codec = loglib::DecompressedFile::CodecOfHead(head); codec != Codec::None)
    {
        return std::format("holds {} data; decompress it first", loglib::CodecName(codec));
    }
    if (head.starts_with("\xFF\xFE") || head.starts_with("\xFE\xFF"))
    {
        return "holds UTF-16 text; convert it to UTF-8 first";
    }
    return std::nullopt;
}

std::string_view FormatName(loglib::LogFormat format) noexcept
{
    switch (format)
    {
    case loglib::LogFormat::Json:
        return "json";
    case loglib::LogFormat::Logfmt:
        return "logfmt";
    case loglib::LogFormat::Csv:
        return "csv";
    case loglib::LogFormat::Regex:
        return "regex";
    }
    return "unknown";
}

std::expected<LoadedTable, Failure> LoadTable(
    const GlobalOptions &global, const InputOptions &input, const Console &console, const RuntimeContext &runtime
)
{
    loglib::RegexTemplateCatalog catalog = LoadUserTemplates(global, console);
    if (input.sources.empty())
    {
        return std::unexpected(LoadFail(ExitCode::Usage, "at least one source is required."));
    }

    TableLoader loader(global, input, console, runtime, std::move(catalog));
    if (auto failure = loader.SeedConfig())
    {
        return std::unexpected(std::move(*failure));
    }

    // Consecutive plain paths are planned together so rotation siblings
    // expand and deduplicate across them.
    std::vector<std::filesystem::path> pendingPaths;
    auto flushPaths = [&]() {
        auto failure = loader.AddPaths(pendingPaths);
        pendingPaths.clear();
        return failure;
    };

    for (const SourceSpec &source : input.sources)
    {
        std::optional<Failure> failure;
        switch (source.kind)
        {
        case SourceKind::Path:
            pendingPaths.push_back(source.path);
            continue;
        case SourceKind::Stdin:
            failure = flushPaths();
            if (!failure)
            {
                failure = loader.AddStdin();
            }
            break;
        case SourceKind::Bundle:
            failure = flushPaths();
            if (!failure)
            {
                failure = loader.AddBundle(source.path);
            }
            break;
        case SourceKind::Tcp:
        case SourceKind::Udp:
            failure = LoadFail(
                ExitCode::Usage, std::format("Network source '{}' is only valid for `slp tail`.", source.text)
            );
            break;
        }
        if (failure)
        {
            return std::unexpected(std::move(*failure));
        }
    }
    if (auto failure = flushPaths())
    {
        return std::unexpected(std::move(*failure));
    }
    return loader.Finish();
}

loglib::RegexTemplateCatalog LoadUserTemplates(const GlobalOptions &global, const Console &console)
{
    const std::filesystem::path dir = TemplateDirectory(global);
    if (dir.empty())
    {
        return loglib::RegexTemplateCatalog::Builtin();
    }
    auto loaded = loglib::LoadRegexTemplatesFromDirectory(dir);
    for (const std::string &error : loaded.errors)
    {
        console.Warn(error);
    }
    return loglib::RegexTemplateCatalog::Builtin().WithExtras(std::move(loaded.templates));
}

std::expected<std::optional<loglib::FormatSpec>, Failure> StreamFormat(
    const GlobalOptions &global, const InputOptions &input, const loglib::RegexTemplateCatalog &catalog
)
{
    const auto pinned = ToSourceFormat(input.format);
    if (!pinned)
    {
        return std::nullopt;
    }
    loglib::FormatSpec spec{.format = *pinned};
    ApplyLogfmtContinuation(spec, input);
    if (*pinned == loglib::LogFormat::Regex)
    {
        auto resolved = ResolveRegexPattern(global, input, catalog);
        if (!resolved)
        {
            return std::unexpected(std::move(resolved.error()));
        }
        spec = std::move(*resolved);
    }
    return spec;
}

loglib::ParserOptions MakeParserOptions(
    const GlobalOptions &global,
    const InputOptions &input,
    const loglib::LogTable &table,
    const loglib::StopToken &stop,
    const jspdlog::json_logger &logger
)
{
    loglib::ParserOptions parserOptions = loglib::ParserOptionsFor(table, stop);
    parserOptions.logger = logger;
    parserOptions.threads = global.threads;
    if (input.batchSizeBytes)
    {
        parserOptions.batchSizeBytes = static_cast<std::size_t>(*input.batchSizeBytes);
    }
    return parserOptions;
}

} // namespace slp
