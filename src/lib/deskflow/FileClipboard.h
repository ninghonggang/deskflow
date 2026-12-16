/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Synergy App Ltd
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include "deskflow/ClipboardTypes.h"
#include "deskflow/FileDrag.h"

#include <QCryptographicHash>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

struct IEventQueue;
class EventQueueTimer;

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

//! Seconds without a chunk of progress after which a transfer is failed.
inline constexpr int kInactivityTimeoutSeconds = 30;

//! Stable short token of a cancel reason, used for logs and the clipboardFailed IPC.
const char *cancelReasonToken(CancelReason reason);
//! Parses a token produced by cancelReasonToken(); unknown values map to User.
CancelReason cancelReasonFromToken(const std::string &token);

//! File manifest carried by an offer (no file contents).
struct Offer
{
  ClipboardID id = 0;
  uint32_t seq = 0;
  filedrag::Manifest manifest;
};

//! When true, copying a file list only records metadata (paths, sizes): the
//! file contents are not read into a payload. Used by a peer that negotiated
//! the 1.9 lazy file clipboard, where a paste fetches the files instead.
void setLazyFileClipboard(bool enabled);
bool lazyFileClipboard();

//! Asks any running file transfer on this computer to stop (the GUI's Cancel).
//! Thread-safe: the cancel arrives on the GUI's IPC thread.
void requestTransferCancel();
//! Monotonic counter bumped by requestTransferCancel(); transfers remember the
//! value they started with and stop when it changes.
uint64_t transferCancelSerial();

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


//! Receives chunks for one fetch into a staging folder and verifies them.
class Receiver
{
public:
  Receiver() = default;
  Receiver(const Receiver &) = delete;
  Receiver &operator=(const Receiver &) = delete;

  //! Starts a new transfer with \p manifest. False when staging cannot be created.
  bool start(ClipboardID id, uint32_t seq, const filedrag::Manifest &manifest);
  bool active() const
  {
    return m_sink != nullptr && !m_done && !m_failed;
  }
  bool done() const
  {
    return m_done;
  }
  bool failed() const
  {
    return m_failed;
  }
  ClipboardID id() const
  {
    return m_id;
  }
  uint32_t seq() const
  {
    return m_seq;
  }
  uint64_t received() const;
  uint64_t total() const;
  //! True when no chunk arrived for \p seconds (after start or the last chunk).
  bool stalledFor(int seconds) const;
  //! Top-level staged paths once done() is true.
  const std::vector<std::string> &stagedPaths() const
  {
    return m_staged;
  }

  bool onChunk(uint32_t entryIndex, uint64_t offset, const std::string &data);
  bool onFinish(uint32_t entryIndex, const std::string &digest);

  //! Removes the staging folder and changes nothing else.
  void abort();
  //! Drops all state after an abort (sink is destroyed).
  void reset();

private:
  ClipboardID m_id = 0;
  uint32_t m_seq = 0;
  std::unique_ptr<Sink> m_sink;
  bool m_done = false;
  bool m_failed = false;
  std::vector<std::string> m_staged;
  std::chrono::steady_clock::time_point m_lastActivity{};
};

//! Streams the files of a manifest over an existing stream, one chunk per flush.
class Sender
{
public:
  using ProgressFn = std::function<void(uint64_t sent, uint64_t total)>;
  //! Called once when streaming ends; \p reason tells why it failed when ok is false.
  using DoneFn = std::function<void(bool ok, CancelReason reason)>;

  Sender(
      IEventQueue *events, deskflow::IStream *stream, ClipboardID id, uint32_t seq, std::vector<std::string> paths
  );
  ~Sender();
  Sender(const Sender &) = delete;
  Sender &operator=(const Sender &) = delete;

  void setProgress(ProgressFn fn)
  {
    m_progress = std::move(fn);
  }
  void setDone(DoneFn fn)
  {
    m_done = std::move(fn);
  }
  //! Begins streaming. Returns false when the source could not be prepared.
  bool start();
  bool active() const
  {
    return m_active;
  }
  uint64_t sent() const
  {
    return m_sent;
  }
  uint64_t total() const
  {
    return m_total;
  }
  //! Cancels the transfer (sends FCANCEL User when active).
  void stop();

private:
  void pump();
  void finish(bool ok, CancelReason reason, bool cancel);
  void armTimeout();
  void disarmTimeout();
  void onTimeout();

  IEventQueue *m_events = nullptr;
  deskflow::IStream *m_stream = nullptr;
  void *m_streamTarget = nullptr;
  EventQueueTimer *m_timeoutTimer = nullptr;
  ClipboardID m_id = 0;
  uint32_t m_seq = 0;
  std::vector<std::string> m_paths;
  std::unique_ptr<Source> m_source;
  uint64_t m_sent = 0;
  uint64_t m_total = 0;
  uint64_t m_cancelSerial = 0;
  bool m_active = false;
  bool m_handlersInstalled = false;
  ProgressFn m_progress;
  DoneFn m_done;
};

//! Default root folder of clipboard file staging.
std::filesystem::path clipboardStagingRoot();

//! Size of one data chunk on the wire, matching filedrag::kChunkSize.
inline constexpr size_t kChunkSize = filedrag::kChunkSize;

} // namespace deskflow::fileclip
