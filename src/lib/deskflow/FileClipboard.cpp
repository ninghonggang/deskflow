/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Synergy App Ltd
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "deskflow/FileClipboard.h"

#include "base/Event.h"
#include "base/EventTypes.h"
#include "base/IEventQueue.h"
#include "base/Log.h"
#include "deskflow/ProtocolTypes.h"
#include "deskflow/ProtocolUtil.h"
#include "io/IStream.h"

#include <algorithm>
#include <atomic>
#include <memory>

namespace deskflow::fileclip {

namespace {
std::atomic<bool> s_lazyFileClipboard{false};
std::atomic<uint64_t> s_cancelSerial{0};
} // namespace

void requestTransferCancel()
{
  s_cancelSerial.fetch_add(1);
}

uint64_t transferCancelSerial()
{
  return s_cancelSerial.load();
}

void setLazyFileClipboard(bool enabled)
{
  s_lazyFileClipboard.store(enabled);
}

bool lazyFileClipboard()
{
  return s_lazyFileClipboard.load();
}

const char *cancelReasonToken(CancelReason reason)
{
  switch (reason) {
  case CancelReason::User:
    return "cancelled";
  case CancelReason::Superseded:
    return "superseded";
  case CancelReason::SourceFailed:
    return "source_unavailable";
  case CancelReason::VerifyFailed:
    return "verify_failed";
  case CancelReason::Timeout:
    return "timeout";
  }
  return "cancelled";
}

CancelReason cancelReasonFromToken(const std::string &token)
{
  if (token == "source_unavailable") {
    return CancelReason::SourceFailed;
  }
  if (token == "verify_failed") {
    return CancelReason::VerifyFailed;
  }
  if (token == "timeout") {
    return CancelReason::Timeout;
  }
  if (token == "superseded") {
    return CancelReason::Superseded;
  }
  return CancelReason::User;
}

std::string encodeDescriptor(const filedrag::Manifest &manifest)
{
  return manifest.serialize();
}

std::optional<filedrag::Manifest> decodeDescriptor(const std::string &descriptor)
{
  return filedrag::Manifest::parse(descriptor);
}

std::optional<filedrag::Manifest> manifestFromPaths(const std::vector<std::string> &paths)
{
  std::vector<std::filesystem::path> sources;
  auto manifest = filedrag::buildManifest(paths, sources);
  if (manifest.entries.empty()) {
    return std::nullopt;
  }
  return manifest;
}

void sendOffer(deskflow::IStream *stream, ClipboardID id, uint32_t seq, const filedrag::Manifest &manifest)
{
  auto descriptor = encodeDescriptor(manifest);
  ProtocolUtil::writef(stream, kMsgCOffer, static_cast<int>(id), static_cast<uint32_t>(seq), &descriptor);
}

void sendFetch(deskflow::IStream *stream, ClipboardID id, uint32_t seq)
{
  ProtocolUtil::writef(stream, kMsgCFetch, static_cast<int>(id), static_cast<uint32_t>(seq));
}

void sendChunk(
    deskflow::IStream *stream, ClipboardID id, uint32_t seq, uint32_t entryIndex, uint64_t offset,
    const std::string &data
)
{
  std::string payload = data;
  const uint32_t hi = static_cast<uint32_t>(offset >> 32);
  const uint32_t lo = static_cast<uint32_t>(offset & 0xffffffffu);
  ProtocolUtil::writef(
      stream, kMsgFChunk, static_cast<int>(id), static_cast<uint32_t>(seq), static_cast<uint32_t>(entryIndex), hi, lo,
      &payload
  );
}

void sendFinish(
    deskflow::IStream *stream, ClipboardID id, uint32_t seq, uint32_t entryIndex, const std::string &digest
)
{
  std::string d = digest;
  ProtocolUtil::writef(
      stream, kMsgFFinish, static_cast<int>(id), static_cast<uint32_t>(seq), static_cast<uint32_t>(entryIndex), &d
  );
}

void sendCancel(deskflow::IStream *stream, ClipboardID id, uint32_t seq, CancelReason reason)
{
  ProtocolUtil::writef(stream, kMsgFCancel, static_cast<int>(id), static_cast<uint32_t>(seq), static_cast<int>(reason));
}

//
// Source
//

Source::Source(std::vector<std::string> paths)
{
  auto manifest = filedrag::buildManifest(paths, m_paths);
  m_manifest = std::move(manifest);
  m_descriptor = encodeDescriptor(m_manifest);
  m_hashes.reserve(m_manifest.entries.size());
  for (size_t i = 0; i < m_manifest.entries.size(); ++i) {
    m_hashes.emplace_back(QCryptographicHash::Sha256);
  }
  m_digests.assign(m_manifest.entries.size(), std::string());
  m_offsets.assign(m_manifest.entries.size(), 0);
  m_reader = std::make_unique<filedrag::FileReader>(m_paths, m_manifest);
}

std::optional<Source::Chunk> Source::next()
{
  auto chunk = m_reader->next();
  if (!chunk) {
    return std::nullopt;
  }
  const uint32_t index = chunk->entryIndex;
  Chunk out;
  out.entryIndex = index;
  out.offset = m_offsets[index];
  out.data = chunk->data;
  out.fileEnd = chunk->fileEnd;
  m_hashes[index].addData(QByteArray::fromRawData(chunk->data.data(), static_cast<qsizetype>(chunk->data.size())));
  m_offsets[index] += chunk->data.size();
  if (chunk->fileEnd) {
    m_digests[index] = std::string(m_hashes[index].result().constData(), 32);
  }
  return out;
}

const std::string &Source::digest(uint32_t entryIndex) const
{
  static const std::string kEmpty;
  if (entryIndex >= m_digests.size()) {
    return kEmpty;
  }
  return m_digests[entryIndex];
}

//
// Sink
//

Sink::Sink(std::filesystem::path stagingRoot, uint32_t transferId, filedrag::Manifest manifest)
    : m_writer(std::move(stagingRoot), transferId, manifest),
      m_expected(m_writer.manifest().totalSize()),
      m_written(m_writer.manifest().entries.size(), 0),
      m_finished(m_writer.manifest().entries.size(), false),
      m_hash(QCryptographicHash::Sha256)
{
  for (size_t i = 0; i < m_writer.manifest().entries.size(); ++i) {
    if (m_writer.manifest().entries[i].isFile()) {
      ++m_fileCount;
    } else {
      m_finished[i] = true;
    }
  }
}

bool Sink::open()
{
  if (m_open) {
    return true;
  }
  m_open = m_writer.open();
  return m_open;
}

bool Sink::isFileEntry(uint32_t entryIndex) const
{
  return m_open && entryIndex < m_finished.size() && m_writer.manifest().entries[entryIndex].isFile();
}

bool Sink::onChunk(uint32_t entryIndex, uint64_t offset, const std::string &data)
{
  if (!isFileEntry(entryIndex) || m_finished[entryIndex]) {
    return false;
  }
  if (offset != m_written[entryIndex]) {
    LOG_DEBUG("file clipboard: chunk offset mismatch for entry %u", entryIndex);
    return false;
  }
  if (offset + data.size() > m_writer.manifest().entries[entryIndex].size) {
    return false;
  }
  if (m_current != entryIndex) {
    m_current = entryIndex;
    m_hash.reset();
  }
  if (!m_writer.write(entryIndex, data)) {
    return false;
  }
  m_hash.addData(QByteArray::fromRawData(data.data(), static_cast<qsizetype>(data.size())));
  m_written[entryIndex] += data.size();
  m_received += data.size();
  return true;
}

bool Sink::onFinish(uint32_t entryIndex, const std::string &digest)
{
  if (!isFileEntry(entryIndex) || m_finished[entryIndex]) {
    return false;
  }
  if (digest.size() != 32) {
    return false;
  }
  if (m_current != entryIndex) {
    // empty file: no chunk was written yet
    m_current = entryIndex;
    m_hash.reset();
  }
  if (m_written[entryIndex] != m_writer.manifest().entries[entryIndex].size) {
    return false;
  }
  const QByteArray actual = m_hash.result();
  if (std::string(actual.constData(), 32) != digest) {
    LOG_WARN("file clipboard: digest mismatch for entry %u", entryIndex);
    return false;
  }
  if (!m_writer.finish(entryIndex)) {
    return false;
  }
  m_finished[entryIndex] = true;
  ++m_finishedFiles;
  m_current = UINT32_MAX;
  return true;
}

bool Sink::complete() const
{
  return m_open && m_fileCount == m_finishedFiles;
}

std::vector<std::string> Sink::stagedItems() const
{
  std::vector<std::string> items;
  const auto &entries = m_writer.manifest().entries;
  for (size_t i = 0; i < entries.size(); ++i) {
    if (entries[i].path.find('/') == std::string::npos) {
      items.push_back(filedrag::utf8FromPath(m_writer.entryPath(static_cast<uint32_t>(i))));
    }
  }
  return items;
}

void Sink::keep()
{
  m_writer.keep();
}

void Sink::abort()
{
  m_open = false;
  m_writer.discard();
}


std::filesystem::path clipboardStagingRoot()
{
  return filedrag::defaultStagingRoot() / "Clipboard";
}

//
// Receiver
//

namespace {
std::atomic<uint32_t> s_nextTransferId{1};
}

bool Receiver::start(ClipboardID id, uint32_t seq, const filedrag::Manifest &manifest)
{
  reset();
  m_id = id;
  m_seq = seq;
  const uint32_t transferId = s_nextTransferId.fetch_add(1);
  m_sink = std::make_unique<Sink>(clipboardStagingRoot(), transferId, manifest);
  if (!m_sink->open()) {
    LOG_ERR("file clipboard: cannot open staging folder for transfer %u", transferId);
    m_sink.reset();
    m_failed = true;
    return false;
  }
  LOG_INFO(
      "file clipboard: receiving id=%d seq=%u files=%u bytes=%llu", static_cast<int>(id), seq, m_sink->fileCount(),
      static_cast<unsigned long long>(m_sink->expectedBytes())
  );
  m_lastActivity = std::chrono::steady_clock::now();
  return true;
}

bool Receiver::stalledFor(int seconds) const
{
  if (!active()) {
    return false;
  }
  const auto elapsed = std::chrono::steady_clock::now() - m_lastActivity;
  return elapsed >= std::chrono::seconds(seconds);
}

uint64_t Receiver::received() const
{
  return m_sink ? m_sink->receivedBytes() : 0;
}

uint64_t Receiver::total() const
{
  return m_sink ? m_sink->expectedBytes() : 0;
}

bool Receiver::onChunk(uint32_t entryIndex, uint64_t offset, const std::string &data)
{
  if (!active()) {
    return false;
  }
  if (!m_sink->onChunk(entryIndex, offset, data)) {
    LOG_WARN(
        "file clipboard: rejected chunk entry=%u offset=%llu len=%zu", entryIndex, (unsigned long long)offset,
        data.size()
    );
    m_failed = true;
    return false;
  }
  m_lastActivity = std::chrono::steady_clock::now();
  return true;
}

bool Receiver::onFinish(uint32_t entryIndex, const std::string &digest)
{
  if (!active()) {
    return false;
  }
  if (!m_sink->onFinish(entryIndex, digest)) {
    LOG_WARN("file clipboard: rejected finish of entry %u", entryIndex);
    m_failed = true;
    return false;
  }
  m_lastActivity = std::chrono::steady_clock::now();
  if (m_sink->complete()) {
    m_sink->keep();
    m_staged = m_sink->stagedItems();
    m_done = true;
    LOG_INFO(
        "file clipboard: received %u file(s), %llu bytes in %zu item(s)", m_sink->fileCount(),
        static_cast<unsigned long long>(m_sink->receivedBytes()), m_staged.size()
    );
  }
  return true;
}

void Receiver::abort()
{
  if (m_sink) {
    m_sink->abort();
  }
  m_sink.reset();
  m_staged.clear();
  m_done = false;
  m_failed = true;
}

void Receiver::reset()
{
  if (m_sink && !m_done) {
    m_sink->abort();
  }
  m_sink.reset();
  m_staged.clear();
  m_done = false;
  m_failed = false;
  m_id = 0;
  m_seq = 0;
}

//
// Sender
//

Sender::Sender(
    IEventQueue *events, deskflow::IStream *stream, ClipboardID id, uint32_t seq, std::vector<std::string> paths
)
    : m_events(events),
      m_stream(stream),
      m_id(id),
      m_seq(seq),
      m_paths(std::move(paths))
{
}

Sender::~Sender()
{
  if (m_timeoutTimer != nullptr) {
    m_events->removeHandler(EventTypes::Timer, m_timeoutTimer);
    m_events->deleteTimer(m_timeoutTimer);
    m_timeoutTimer = nullptr;
  }
  if (m_handlersInstalled) {
    m_events->removeHandler(EventTypes::StreamOutputFlushed, m_streamTarget);
    m_handlersInstalled = false;
  }
}

void Sender::armTimeout()
{
  disarmTimeout();
  m_timeoutTimer = m_events->newOneShotTimer(static_cast<double>(kInactivityTimeoutSeconds), nullptr);
  m_events->addHandler(EventTypes::Timer, m_timeoutTimer, [this](const Event &) { onTimeout(); });
}

void Sender::disarmTimeout()
{
  if (m_timeoutTimer == nullptr) {
    return;
  }
  m_events->removeHandler(EventTypes::Timer, m_timeoutTimer);
  m_events->deleteTimer(m_timeoutTimer);
  m_timeoutTimer = nullptr;
}

void Sender::onTimeout()
{
  // The timer is one-shot: release its handle before failing the transfer.
  if (m_timeoutTimer != nullptr) {
    m_events->removeHandler(EventTypes::Timer, m_timeoutTimer);
    m_events->deleteTimer(m_timeoutTimer);
    m_timeoutTimer = nullptr;
  }
  if (!m_active) {
    return;
  }
  LOG_WARN(
      "file clipboard: no progress for %d s sending id=%d seq=%u, giving up", kInactivityTimeoutSeconds,
      static_cast<int>(m_id), m_seq
  );
  finish(false, CancelReason::Timeout, true);
}

bool Sender::start()
{
  try {
    m_source = std::make_unique<Source>(m_paths);
  } catch (const std::exception &e) {
    LOG_WARN("file clipboard: cannot prepare source: %s", e.what());
    return false;
  }
  if (m_source->manifest().entries.empty()) {
    LOG_WARN("file clipboard: nothing to send for id=%d", static_cast<int>(m_id));
    return false;
  }
  m_total = m_source->totalSize();
  m_sent = 0;
  m_streamTarget = m_stream->getEventTarget();
  m_events->addHandler(EventTypes::StreamOutputFlushed, m_streamTarget, [this](const auto &) { pump(); });
  m_handlersInstalled = true;
  m_active = true;
  m_cancelSerial = transferCancelSerial();
  LOG_INFO(
      "file clipboard: sending id=%d seq=%u files=%zu bytes=%llu", static_cast<int>(m_id), m_seq,
      m_source->manifest().fileCount(), static_cast<unsigned long long>(m_total)
  );
  armTimeout();
  pump();
  return true;
}

void Sender::pump()
{
  if (!m_active) {
    return;
  }
  if (transferCancelSerial() != m_cancelSerial) {
    LOG_INFO("file clipboard: cancelled by user id=%d seq=%u", static_cast<int>(m_id), m_seq);
    finish(false, CancelReason::User, true);
    return;
  }
  try {
    auto chunk = m_source->next();
    if (!chunk) {
      finish(true, CancelReason::User, false);
      return;
    }
    sendChunk(m_stream, m_id, m_seq, chunk->entryIndex, chunk->offset, chunk->data);
    m_sent += chunk->data.size();
    if (chunk->fileEnd) {
      sendFinish(m_stream, m_id, m_seq, chunk->entryIndex, m_source->digest(chunk->entryIndex));
    }
    if (m_progress) {
      m_progress(m_sent, m_total);
    }
    // Any chunk counts as progress: restart the inactivity timer.
    armTimeout();
  } catch (const std::exception &e) {
    LOG_WARN("file clipboard: source failed for id=%d: %s", static_cast<int>(m_id), e.what());
    finish(false, CancelReason::SourceFailed, true);
  }
}

void Sender::stop()
{
  if (m_active) {
    finish(false, CancelReason::User, true);
  }
}

void Sender::finish(bool ok, CancelReason reason, bool cancel)
{
  if (!m_active) {
    return;
  }
  m_active = false;
  disarmTimeout();
  if (m_handlersInstalled) {
    m_events->removeHandler(EventTypes::StreamOutputFlushed, m_streamTarget);
    m_handlersInstalled = false;
  }
  if (cancel) {
    try {
      sendCancel(m_stream, m_id, m_seq, reason);
    } catch (...) {
      LOG_DEBUG("file clipboard: could not send cancel (stream closed)");
    }
  }
  m_source.reset();
  auto done = std::move(m_done);
  m_done = nullptr;
  if (done) {
    done(ok, reason);
  }
}

} // namespace deskflow::fileclip
