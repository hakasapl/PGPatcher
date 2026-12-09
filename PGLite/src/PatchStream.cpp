#include "PCH.h"

#include "PatchStream.hpp"

#include "Resources.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace PGLite {

PatchStream::PatchStream(std::string path,
                         std::shared_ptr<SourceStream> source,
                         Provider& provider)
    : m_path(std::move(path))
    , m_source(std::move(source))
    , m_provider(&provider)
{
}

RE::BSResource::ErrorCode PatchStream::DoOpen()
{
    m_position = 0;
    m_bytes.reset();

    // A generated texture has no source, and its bytes are read from its cache file: there is nothing to put off.
    m_isPending = m_source->stream != nullptr;
    if (!m_isPending) {
        m_bytes = m_provider->bytesFor(m_path, *m_source);
        totalSize = m_bytes ? static_cast<std::uint32_t>(m_bytes->size()) : 0;
        return m_bytes ? RE::BSResource::ErrorCode::kNone : RE::BSResource::ErrorCode::kFileError;
    }

    // The engine reads on after a failed open, so the provider still gets its try, with its own retries and log lines.
    const std::scoped_lock lock(m_source->mutex);
    const auto size = Resources::streamSize(*m_source->stream);
    totalSize = size.value_or(0);
    return size ? RE::BSResource::ErrorCode::kNone : RE::BSResource::ErrorCode::kFileError;
}

void PatchStream::DoClose()
{
    m_bytes.reset();
    m_isPending = false;
    m_position = 0;
}

RE::BSResource::ErrorCode PatchStream::DoGetInfo(RE::BSResource::Info& info)
{
    info.modifyTime = { };
    info.createTime = { };
    info.fileSize = m_isPending || m_bytes ? totalSize : 0;
    return RE::BSResource::ErrorCode::kNone;
}

void PatchStream::DoClone(RE::BSTSmartPointer<RE::BSResource::Stream>& stream) const
{
    // The engine's smart pointer takes the stream over.
    stream.reset(new PatchStream(m_path, m_source, *m_provider)); // NOLINT(cppcoreguidelines-owning-memory)
}

RE::BSResource::ErrorCode PatchStream::DoRead(void* buffer,
                                              std::uint64_t toRead,
                                              std::uint64_t& read) const
{
    read = 0;
    // A first read of exactly the announced size takes the whole file into a buffer of that size, which only the
    // original fits.
    loadPending(totalSize != 0 && toRead == totalSize);
    if (!m_bytes)
        return RE::BSResource::ErrorCode::kFileError;

    const std::uint64_t remaining = m_bytes->size() - std::min<std::uint64_t>(m_position, m_bytes->size());
    read = std::min(toRead, remaining);
    if (read)
        std::memcpy(buffer, std::span(*m_bytes).subspan(m_position, read).data(), read);

    m_position += read;
    return RE::BSResource::ErrorCode::kNone;
}

RE::BSResource::ErrorCode PatchStream::DoWrite([[maybe_unused]] const void* buffer,
                                               [[maybe_unused]] std::uint64_t toWrite,
                                               std::uint64_t& written) const
{
    written = 0;
    return RE::BSResource::ErrorCode::kUnsupported;
}

RE::BSResource::ErrorCode PatchStream::DoSeek(std::uint64_t toSeek,
                                              RE::BSResource::SeekMode mode,
                                              std::uint64_t& sought) const
{
    // A position is one in the bytes that are read from it.
    loadPending(false);
    const std::uint64_t size = m_bytes ? m_bytes->size() : 0;

    std::uint64_t target = 0;
    switch (mode) {
    case RE::BSResource::SeekMode::kSet:
        target = toSeek;
        break;
    case RE::BSResource::SeekMode::kCur:
        target = m_position + toSeek;
        break;
    case RE::BSResource::SeekMode::kEnd:
        target = size + toSeek;
        break;
    }

    m_position = std::min(target, size);
    sought = m_position;
    return RE::BSResource::ErrorCode::kNone;
}

bool PatchStream::DoGetName(RE::BSFixedString& name) const
{
    name = m_path.c_str();
    return true;
}

void PatchStream::loadPending(bool shouldServeOriginal) const
{
    if (!m_isPending)
        return;

    // One attempt per open, as the engine keeps reading a stream that fails.
    m_isPending = false;
    if (shouldServeOriginal) {
        auto bytes = std::make_shared<std::vector<std::byte>>();
        const std::scoped_lock lock(m_source->mutex);
        if (Resources::readStream(*m_source->stream, *bytes))
            m_bytes = std::move(bytes);
    } else {
        m_bytes = m_provider->bytesFor(m_path, *m_source);
    }

    // The engine reads through const functions, and the size it announces is a plain member of its base class.
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-const-cast)
    const_cast<PatchStream*>(this)->totalSize = m_bytes ? static_cast<std::uint32_t>(m_bytes->size()) : 0;
}

}
