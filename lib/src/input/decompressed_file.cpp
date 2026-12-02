#include "loglib/input/decompressed_file.hpp"

#include "loglib/input/internal/decompress.hpp"
#include "loglib/input/internal/temp_file.hpp"

#include <utility>

namespace loglib
{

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
