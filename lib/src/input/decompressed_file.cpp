#include "loglib/input/decompressed_file.hpp"

#include "loglib/core/diagnostic_fields.hpp"
#include "loglib/core/internal/path_encoding.hpp"
#include "loglib/core/internal/temp_file.hpp"
#include "loglib/input/internal/decompress.hpp"

#include <chrono>
#include <string_view>
#include <utility>

namespace loglib
{

/**
 * Gives a codec its name in a log field. It is a member of loglib and not of an anonymous namespace, because jspdlog
 * finds it by argument-dependent lookup.
 */
// NOLINTNEXTLINE(misc-use-anonymous-namespace,readability-identifier-naming)
static std::string_view format_as(DecompressedFile::Codec codec) noexcept
{
    return CodecName(codec);
}

DecompressedFile::DecompressedFile(std::filesystem::path input)
    : mDisplayPath(std::move(input)), mEffectivePath(mDisplayPath)
{
}

DecompressedFile::~DecompressedFile() = default;
DecompressedFile::DecompressedFile(DecompressedFile &&other) noexcept = default;
DecompressedFile &DecompressedFile::operator=(DecompressedFile &&other) noexcept = default;

DecompressedFile DecompressedFile::Open(std::filesystem::path input, const Options &options)
{
    const internal::InputInfo info = internal::InspectInput(input);
    DecompressedFile file(std::move(input));
    file.mCompressedSize = info.size;
    file.mCodec = info.codec;
    if (info.codec == Codec::None)
    {
        return file;
    }

    const auto log = options.logger.with({field::INPUT, internal::PathToUtf8(file.mDisplayPath)});
    const auto started = std::chrono::steady_clock::now();
    auto temp = std::make_unique<internal::TempFile>();
    internal::DecompressInto(
        file.mDisplayPath,
        info.codec,
        [&temp, &file](std::string_view bytes) {
            temp->Write(bytes);
            file.mDecompressedSize += bytes.size();
        },
        {.maxDecompressedBytes = options.maxDecompressedBytes},
        options.progress,
        options.stopToken
    );
    temp->Close();
    file.mEffectivePath = temp->Path();
    file.mTempFile = std::move(temp);
    log.debug(
        {field::CODEC,
         info.codec,
         field::BYTES,
         file.mDecompressedSize,
         field::ELAPSED_MS,
         std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started)},
        "file decompressed"
    );
    return file;
}

const std::filesystem::path &DecompressedFile::DisplayPath() const noexcept
{
    return mDisplayPath;
}

const std::filesystem::path &DecompressedFile::EffectivePath() const noexcept
{
    return mEffectivePath;
}

bool DecompressedFile::WasDecompressed() const noexcept
{
    return mCodec != Codec::None;
}

DecompressedFile::Codec DecompressedFile::DetectedCodec() const noexcept
{
    return mCodec;
}

std::size_t DecompressedFile::CompressedSize() const noexcept
{
    return mCompressedSize;
}

std::size_t DecompressedFile::DecompressedSize() const noexcept
{
    return mDecompressedSize;
}

} // namespace loglib
