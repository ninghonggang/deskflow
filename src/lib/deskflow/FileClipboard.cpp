/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Synergy App Ltd
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "deskflow/FileClipboard.h"

#include "base/Log.h"
#include "deskflow/ProtocolTypes.h"
#include "deskflow/ProtocolUtil.h"
#include "io/IStream.h"

#include <algorithm>
#include <memory>

namespace deskflow::fileclip {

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
      const auto path = m_writer.entryPath(static_cast<uint32_t>(i)).u8string();
      items.emplace_back(reinterpret_cast<const char *>(path.data()), path.size());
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

} // namespace deskflow::fileclip
