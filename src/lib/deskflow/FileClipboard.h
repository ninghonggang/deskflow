/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Synergy App Ltd
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include "deskflow/ClipboardTypes.h"
#include "deskflow/FileDrag.h"

#include <QCryptographicHash>

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

struct IEventQueue;

namespace deskflow {
class IStream;
}

namespace deskflow::fileclip {

//! Paste-time file clipboard transfer (protocol 1.9, see docs/dev/clipboard_lazy_transfer.md).
/*!
A copied file list is first announced with an offer that carries only the
manifest (relative paths, sizes, file kinds). The peer stages its clipboard as
a lazy promise; only a paste on that peer asks for the contents (fetch), and
the source then streams the files in chunks. Nothing is read or sent at copy
time or when the pointer crosses screens.
*/

//! Why a transfer was cancelled. Values are stable on the wire.
enum class CancelReason : uint8_t
{
  User = 0,       ///< Pasting side cancelled / closed the task
  Superseded = 1, ///< A newer clipboard grab replaced this one
  SourceFailed = 2, ///< File vanished, changed size or failed to read
  VerifyFailed = 3, ///< Digest mismatch on the receiver
  Timeout = 4,    ///< No progress within the transfer timeout
};

//! File manifest carried by an offer (no file contents).
struct Offer
{
  ClipboardID id = 0;
  uint32_t seq = 0;
  filedrag::Manifest manifest;
};

//! Encode/decode the manifest descriptor carried by kMsgCOffer.
std::string encodeDescriptor(const filedrag::Manifest &manifest);
std::optional<filedrag::Manifest> decodeDescriptor(const std::string &descriptor);

//! Build an offer descriptor from local paths. Returns nullopt when nothing is usable.
std::optional<filedrag::Manifest> manifestFromPaths(const std::vector<std::string> &paths);

//! Wire helpers. They only write; the readers are the message parsers.
void sendOffer(deskflow::IStream *stream, ClipboardID id, uint32_t seq, const filedrag::Manifest &manifest);
void sendFetch(deskflow::IStream *stream, ClipboardID id, uint32_t seq);
void sendChunk(
    deskflow::IStream *stream, ClipboardID id, uint32_t seq, uint32_t entryIndex, uint64_t offset,
    const std::string &data
);
void sendFinish(deskflow::IStream *stream, ClipboardID id, uint32_t seq, uint32_t entryIndex, const std::string &digest);
void sendCancel(deskflow::IStream *stream, ClipboardID id, uint32_t seq, CancelReason reason);

//! Reads manifest entries chunk by chunk from local files for a fetch.
class Source
{
public:
  explicit Source(std::vector<std::string> paths);

  const filedrag::Manifest &manifest() const
  {
    return m_manifest;
  }
  uint64_t totalSize() const
  {
    return m_manifest.totalSize();
  }
  const std::string &descriptor() const
  {
    return m_descriptor;
  }

  struct Chunk
  {
    uint32_t entryIndex = 0;
    uint64_t offset = 0;
    std::string data;
    bool fileEnd = false;
  };

  //! Next chunk of the transfer, or nullopt when every file was sent.
  //! Throws std::runtime_error when a file is missing, changed size or fails to read.
  std::optional<Chunk> next();

  //! SHA-256 of the file entry's bytes, filled while streaming (valid once fileEnd was returned).
  const std::string &digest(uint32_t entryIndex) const;

private:
  std::vector<std::filesystem::path> m_paths;
  filedrag::Manifest m_manifest;
  std::string m_descriptor;
  std::unique_ptr<filedrag::FileReader> m_reader;
  std::vector<QCryptographicHash> m_hashes;
  std::vector<std::string> m_digests;
  std::vector<uint64_t> m_offsets;
};

//! Receives chunks into a staging folder and verifies them before publishing.
class Sink
{
public:
  Sink(std::filesystem::path stagingRoot, uint32_t transferId, filedrag::Manifest manifest);

  bool open();
  bool isOpen() const
  {
    return m_open;
  }

  //! Append a chunk at \p offset of file entry \p entryIndex.
  bool onChunk(uint32_t entryIndex, uint64_t offset, const std::string &data);
  //! Finish file entry \p entryIndex; \p digest is the 32-byte SHA-256 from the source.
  bool onFinish(uint32_t entryIndex, const std::string &digest);

  bool complete() const;
  uint64_t receivedBytes() const
  {
    return m_received;
  }
  uint64_t expectedBytes() const
  {
    return m_expected;
  }
  uint32_t filesFinished() const
  {
    return m_finishedFiles;
  }
  uint32_t fileCount() const
  {
    return m_fileCount;
  }

  //! Top-level items (manifest entries without '/'), in staging order.
  std::vector<std::string> stagedItems() const;

  //! Keep the staged files on disk after destruction (the peer's clipboard points at them).
  void keep();

  //! Remove everything written so far.
  void abort();

private:
  bool isFileEntry(uint32_t entryIndex) const;

  filedrag::FileWriter m_writer;
  bool m_open = false;
  uint64_t m_received = 0;
  uint64_t m_expected = 0;
  uint32_t m_fileCount = 0;
  uint32_t m_finishedFiles = 0;
  std::vector<uint64_t> m_written;
  std::vector<bool> m_finished;
  uint32_t m_current = UINT32_MAX;
  QCryptographicHash m_hash;
};

//! Size of one data chunk on the wire, matching filedrag::kChunkSize.
inline constexpr size_t kChunkSize = filedrag::kChunkSize;

} // namespace deskflow::fileclip
