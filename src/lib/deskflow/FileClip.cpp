/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "deskflow/FileClip.h"

#include "deskflow/FileDrag.h"
#include "base/Log.h"

#include <QCryptographicHash>
#include <QStandardPaths>

#include <algorithm>
#include <atomic>
#include <limits>
namespace deskflow::fileclip {

namespace {

//! Largest payload that may be shared through the file clipboard, in bytes.
//! Zero means no limit.
std::atomic<uint64_t> g_maxPayloadSize{0};

void putU32(std::string &out, uint32_t v)
{
  for (int shift = 24; shift >= 0; shift -= 8)
    out.push_back(static_cast<char>((v >> shift) & 0xff));
}
void putU64(std::string &out, uint64_t v)
{
  for (int shift = 56; shift >= 0; shift -= 8)
    out.push_back(static_cast<char>((v >> shift) & 0xff));
}

bool getU32(const std::string &in, size_t &pos, uint32_t &v)
{
  if (pos + 4 > in.size())
    return false;
  v = (static_cast<uint32_t>(static_cast<uint8_t>(in[pos])) << 24) |
      (static_cast<uint32_t>(static_cast<uint8_t>(in[pos + 1])) << 16) |
      (static_cast<uint32_t>(static_cast<uint8_t>(in[pos + 2])) << 8) |
      static_cast<uint32_t>(static_cast<uint8_t>(in[pos + 3]));
  pos += 4;
  return true;
}

bool getU64(const std::string &in, size_t &pos, uint64_t &v)
{
  if (pos + 8 > in.size())
    return false;
  v = 0;
  for (int i = 0; i < 8; ++i)
    v = (v << 8) | static_cast<uint8_t>(in[pos + i]);
  pos += 8;
  return true;
}

} // namespace

void setMaxPayloadSize(uint64_t bytes)
{
  g_maxPayloadSize.store(bytes, std::memory_order_relaxed);
}

uint64_t maxPayloadSize()
{
  return g_maxPayloadSize.load(std::memory_order_relaxed);
}

std::string sha256(const std::string &data)
{
  const auto digest = QCryptographicHash::hash(QByteArray::fromRawData(data.data(), static_cast<qsizetype>(data.size())),
                                               QCryptographicHash::Sha256);
  return std::string(digest.constData(), static_cast<size_t>(digest.size()));
}

std::string pack(const std::vector<std::string> &paths)
{
  if (paths.empty())
    return {};

  std::vector<std::filesystem::path> sources;
  const auto manifest = filedrag::buildManifest(paths, sources);
  if (manifest.entries.empty())
    return {};

  // Refuse before reading anything: the callers measure first, but the files
  // can grow between measuring and packing, and packing pulls every file into
  // memory at once.
  const auto limit = maxPayloadSize();
  if (limit > 0 && manifest.totalSize() > limit) {
    LOG_WARN(
        "file clip: refusing to pack %llu bytes, limit is %llu bytes",
        (unsigned long long)manifest.totalSize(), (unsigned long long)limit);
    return {};
  }

  const std::string manifestBytes = manifest.serialize();
  const size_t fileCount = manifest.fileCount();

  std::string out;
  out.reserve(12 + manifestBytes.size() + 4);
  out.append(kMagic, 4);
  putU32(out, kVersion);
  putU32(out, static_cast<uint32_t>(manifestBytes.size()));
  out += manifestBytes;
  putU32(out, static_cast<uint32_t>(fileCount));

  const auto appendFile = [&out](const std::string &data) {
    putU64(out, static_cast<uint64_t>(data.size()));
    const std::string digest = sha256(data);
    out += digest;
    out += data;
  };

  filedrag::FileReader reader(sources, manifest);
  size_t emitted = 0;
  std::string buffer;
  uint32_t currentEntry = std::numeric_limits<uint32_t>::max();
  try {
    while (true) {
      auto chunk = reader.next();
      if (!chunk)
        break;
      // FileReader emits chunks in manifest order and marks the last chunk of
      // each file with fileEnd. Accumulate one file at a time, including empty
      // files (a single empty chunk with fileEnd).
      if (currentEntry != chunk->entryIndex) {
        buffer.clear();
        currentEntry = chunk->entryIndex;
      }
      buffer += chunk->data;
      if (chunk->fileEnd) {
        appendFile(buffer);
        ++emitted;
        buffer.clear();
      }
    }
  } catch (const std::exception &e) {
    LOG_ERR("file clip: cannot read source: %s", e.what());
    return {};
  }

  if (emitted != fileCount) {
    LOG_ERR("file clip: emitted %zu of %zu files", emitted, fileCount);
    return {};
  }
  LOG_INFO("file clip: packed %zu file(s), %zu bytes", fileCount, out.size());
  return out;
}

uint64_t measure(const std::vector<std::string> &paths)
{
  if (paths.empty())
    return 0;

  std::vector<std::filesystem::path> sources;
  const auto manifest = filedrag::buildManifest(paths, sources);
  if (manifest.entries.empty())
    return 0;
  return manifest.totalSize();
}

std::optional<Unpacked> unpack(const std::string &payload)
{
  size_t pos = 4; // skip magic
  if (payload.size() < 12 || payload.compare(0, 4, kMagic, 4) != 0)
    return std::nullopt;

  uint32_t version = 0;
  if (!getU32(payload, pos, version) || version != kVersion)
    return std::nullopt;

  uint32_t manifestSize = 0;
  if (!getU32(payload, pos, manifestSize) || manifestSize > payload.size() - pos)
    return std::nullopt;
  const std::string manifest = payload.substr(pos, manifestSize);
  pos += manifestSize;

  uint32_t fileCount = 0;
  if (!getU32(payload, pos, fileCount))
    return std::nullopt;

  // Map each data block to its manifest entry index. FileReader emits File
  // entries in manifest order, so walking entries gives the same order.
  const auto parsed = filedrag::Manifest::parse(manifest);
  if (!parsed)
    return std::nullopt;
  std::vector<uint32_t> fileIndices;
  for (uint32_t i = 0; i < parsed->entries.size(); ++i) {
    if (parsed->entries[i].isFile())
      fileIndices.push_back(i);
  }
  if (fileIndices.size() != fileCount)
    return std::nullopt;

  Unpacked result;
  result.manifest = manifest;
  result.fileEntryIndices = std::move(fileIndices);
  result.files.reserve(fileCount);
  for (uint32_t i = 0; i < fileCount; ++i) {
    uint64_t size = 0;
    if (!getU64(payload, pos, size) || size > payload.size() - pos)
      return std::nullopt;
    if (pos + 32 > payload.size())
      return std::nullopt;
    const std::string expectedHash(payload.data() + pos, 32);
    pos += 32;
    if (size > payload.size() - pos)
      return std::nullopt;
    const std::string data(payload.data() + pos, static_cast<size_t>(size));
    pos += static_cast<size_t>(size);
    if (sha256(data) != expectedHash) {
      LOG_ERR("file clip: hash mismatch for file %u", i);
      return std::nullopt;
    }
    result.files.push_back(std::move(data));
  }
  if (pos != payload.size())
    return std::nullopt;
  return result;
}

std::string stagingDirectory()
{
  const auto downloads = QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
  if (downloads.isEmpty())
    return (QStandardPaths::writableLocation(QStandardPaths::HomeLocation) + QStringLiteral("/Deskflow")).toStdString();
  return (downloads + QStringLiteral("/Deskflow")).toStdString();
}

std::vector<std::string> stage(const std::string &payload, const std::string &stagingRoot)
{
  const auto unpacked = unpack(payload);
  if (!unpacked)
    return {};
  const auto manifest = filedrag::Manifest::parse(unpacked->manifest);
  if (!manifest)
    return {};

  // A fresh numeric id per transfer keeps repeated pastes from clobbering
  // each other. FileWriter stages under <stagingDirectory>/<id>.
  static std::atomic<uint32_t> counter{0};
  const uint32_t id = counter.fetch_add(1);

  const auto root = stagingRoot.empty() ? stagingDirectory() : stagingRoot;
  filedrag::FileWriter writer(filedrag::pathFromUtf8(root), id, *manifest);
  if (!writer.open()) {
    LOG_ERR("file clip: cannot create staging directory");
    return {};
  }

  for (size_t i = 0; i < unpacked->files.size(); ++i) {
    const auto entryIndex = unpacked->fileEntryIndices[i];
    if (!writer.write(entryIndex, unpacked->files[i]) || !writer.finish(entryIndex)) {
      LOG_ERR("file clip: failed to write file entry %u", entryIndex);
      writer.discard();
      return {};
    }
  }

  std::vector<std::string> items;
  for (const auto index : manifest->items()) {
    const auto u8 = writer.entryPath(static_cast<uint32_t>(index)).u8string();
    items.emplace_back(reinterpret_cast<const char *>(u8.data()), u8.size());
  }
  // The pasteboard/CF_HDROP now points at these files; they must survive the
  // writer's destruction until the user pastes. Orbit used this writer for
  // drag-and-drop cleanup, where deleting on destruction was correct.
  writer.keep();
  LOG_INFO("file clip: staged %zu item(s)", items.size());
  return items;
}

} // namespace deskflow::fileclip
