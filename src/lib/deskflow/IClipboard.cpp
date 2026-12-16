/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2012 - 2016, 2026 Synergy App Ltd
 * SPDX-FileCopyrightText: (C) 2004 Chris Schoeneman
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "deskflow/IClipboard.h"

#include "base/Log.h"
#include "deskflow/FileClip.h"
#include "deskflow/FileClipboard.h"
#include "deskflow/ipc/CoreIpc.h"

#include <algorithm>
#include <assert.h>
#include <vector>

#include <QLocale>
#include <QString>

//
// IClipboard
//

void IClipboard::unmarshall(IClipboard *clipboard, const std::string_view &data, Time time)
{
  assert(clipboard != nullptr);

  const char *index = data.data();
  const char *const end = index + data.size();

  if (!clipboard->open(time)) {
    return;
  }

  // Parse into a temporary list first. A payload that carries nothing usable
  // must not wipe the local clipboard, otherwise a failed file transfer on the
  // peer erases whatever the user had copied here.
  std::vector<std::pair<Format, std::string>> formats;
  bool truncated = false;

  if (end - index < 4) {
    LOG_ERR("clipboard unmarshall: truncated header");
    clipboard->close();
    return;
  }
  // read the number of formats
  const uint32_t numFormats = readUInt32(index);
  index += 4;

  // read each format
  for (uint32_t i = 0; i < numFormats; ++i) {
    // need 8 bytes for format id + payload size
    if (end - index < 8) {
      LOG_ERR("clipboard unmarshall: truncated format header at %u/%u", i, numFormats);
      truncated = true;
      break;
    }
    // get the format id
    auto format = static_cast<IClipboard::Format>(readUInt32(index));
    index += 4;

    // get the size of the format data
    uint32_t size = readUInt32(index);
    index += 4;

    // peer-supplied size must not exceed remaining buffer
    if (size > static_cast<uint32_t>(end - index)) {
      LOG_ERR("clipboard unmarshall: payload size %u exceeds remaining %zd", size, end - index);
      truncated = true;
      break;
    }

    // save the data if it's a known format.  if either the client
    // or server supports more clipboard formats than the other
    // then one of them will get a format >= TotalFormats here.
    if (format < IClipboard::Format::TotalFormats) {
      // An empty file payload means the sender could not read the files it
      // offered. Drop it instead of replacing the clipboard with nothing.
      if (format == IClipboard::Format::FileList && size == 0) {
        LOG_WARN("clipboard unmarshall: ignoring empty file list");
      } else {
        formats.emplace_back(format, std::string(index, size));
      }
    }
    index += size;
  }

  // the peer offered formats but none of them are usable, so keep what we have
  if (numFormats > 0 && formats.empty() && !truncated) {
    clipboard->close();
    return;
  }

  // clear existing data
  clipboard->empty();

  for (const auto &[format, payload] : formats) {
    clipboard->add(format, payload);
  }

  // done
  clipboard->close();
}

IClipboard::FormatPresence IClipboard::findFormatInPayload(const std::string_view &data, Format format)
{
  const char *index = data.data();
  const char *const end = index + data.size();
  if (end - index < 4) {
    return FormatPresence::Unknown;
  }
  const uint32_t numFormats = readUInt32(index);
  index += 4;
  for (uint32_t i = 0; i < numFormats; ++i) {
    if (end - index < 8) {
      return FormatPresence::Unknown;
    }
    const auto id = static_cast<Format>(readUInt32(index));
    const uint32_t size = readUInt32(index + 4);
    index += 8;
    if (id == format) {
      // An empty file list is dropped on unmarshall: the sender could not read
      // the files it offered, so it is not a file transfer.
      return size == 0 ? FormatPresence::Absent : FormatPresence::Present;
    }
    if (size > static_cast<size_t>(end - index)) {
      return FormatPresence::Unknown;
    }
    index += size;
  }
  return FormatPresence::Absent;
}

std::string IClipboard::marshall(const IClipboard *clipboard)
{
  // return data format:
  // 4 bytes => number of formats included
  // 4 bytes => format enum
  // 4 bytes => clipboard data size n
  // n bytes => clipboard data
  // back to the second 4 bytes if there is another format

  assert(clipboard != nullptr);

  std::string data;
  static const auto totalClipboardFormats = static_cast<int>(Format::TotalFormats);
  std::vector<std::string> formatData;
  formatData.resize(totalClipboardFormats);
  // FIXME -- use current time
  if (clipboard->open(0)) {

    // compute size of marshalled data
    uint32_t size = 4;
    uint32_t numFormats = 0;
    for (uint32_t format = 0; format != totalClipboardFormats; ++format) {
      if (clipboard->has(static_cast<IClipboard::Format>(format))) {
        ++numFormats;
        formatData[format] = clipboard->get(static_cast<IClipboard::Format>(format));
        size += 4 + 4 + (uint32_t)formatData[format].size();
      }
    }

    // allocate space
    data.reserve(size);

    // marshall the data
    writeUInt32(&data, numFormats);
    for (uint32_t format = 0; format != totalClipboardFormats; ++format) {
      if (clipboard->has(static_cast<IClipboard::Format>(format))) {
        writeUInt32(&data, format);
        writeUInt32(&data, (uint32_t)formatData[format].size());
        data += formatData[format];
      }
    }
    clipboard->close();
  }

  return data;
}

bool IClipboard::copy(IClipboard *dst, const IClipboard *src)
{
  assert(dst != nullptr);
  assert(src != nullptr);

  return copy(dst, src, src->getTime());
}

bool IClipboard::copy(IClipboard *dst, const IClipboard *src, Time time)
{
  assert(dst != nullptr);
  assert(src != nullptr);

  bool success = false;
  if (src->open(time)) {
    if (dst->open(time)) {
      // Collect the formats before touching the destination. A source that
      // refuses to share its file list must not leave a half copied clipboard
      // behind: the peer would keep the files it had and lose everything
      // else, and the local clipboard would be overwritten with a copy that
      // is missing its files.
      std::vector<std::pair<Format, std::string>> formats;
      bool tooLarge = false;
      for (const auto format : kCopyOrder) {
        if (!src->has(format)) {
          continue;
        }
        if (format == Format::FileList && deskflow::fileclip::lazyFileClipboard()) {
          // The copy is a metadata-only listing: the file contents are fetched
          // from the source only if the peer actually pastes the offer.
          continue;
        }
        if (format == Format::FileList && src->fileListTooLarge()) {
          // The files are over the sharing limit. Reading them would block the
          // event thread for seconds and still not fit, and sharing only the
          // remaining formats would replace the peer's clipboard with a partial
          // copy of what the user copied, so refuse the whole clipboard.
          const auto total = src->fileListSize();
          const auto limit = deskflow::fileclip::maxPayloadSize();
          LOG_WARN(
              "clipboard: file list is over the sharing limit (%llu > %llu bytes), refusing to share the clipboard",
              (unsigned long long)total, (unsigned long long)limit);
          ipcSendToClient(QStringLiteral("clipboardOverLimit"), QStringLiteral("%1,%2").arg(total).arg(limit));
          tooLarge = true;
          break;
        }
        const auto data = src->get(format);
        if (format == Format::FileList && data.empty()) {
          // An empty file payload means the source could not read the files it
          // offered (deleted, moved or unreadable). There is no such thing as
          // an empty file list, so drop the format instead of sending a
          // zero-length payload that would wipe the peer's clipboard.
          LOG_WARN("clipboard: dropping empty file list");
          continue;
        }
        formats.emplace_back(format, data);
      }

      if (!tooLarge && dst->empty()) {
        for (const auto &[format, data] : formats) {
          dst->add(format, data);
        }
        success = true;
      }
      dst->close();
    }
    src->close();
  }

  return success;
}

uint32_t IClipboard::readUInt32(const char *buf)
{
  const auto *ubuf = reinterpret_cast<const unsigned char *>(buf);
  return (static_cast<uint32_t>(ubuf[0]) << 24) | (static_cast<uint32_t>(ubuf[1]) << 16) |
         (static_cast<uint32_t>(ubuf[2]) << 8) | static_cast<uint32_t>(ubuf[3]);
}

void IClipboard::writeUInt32(std::string *buf, uint32_t v)
{
  *buf += static_cast<uint8_t>((v >> 24) & 0xff);
  *buf += static_cast<uint8_t>((v >> 16) & 0xff);
  *buf += static_cast<uint8_t>((v >> 8) & 0xff);
  *buf += static_cast<uint8_t>(v & 0xff);
}

QByteArray IClipboard::formatSize(size_t bytes)
{
  return QLocale::c()
      .formattedDataSize(static_cast<qint64>(bytes), 1, QLocale::DataSizeTraditionalFormat)
      .toLower()
      .toUtf8();
}

bool IClipboard::isImageFile(Format format)
{
  return std::ranges::find(kImageFiles, format) != std::end(kImageFiles);
}

bool IClipboard::isFile(Format format)
{
  return isImageFile(format) || format == Format::RTF;
}

bool IClipboard::isRedundantImage(Format format, const std::function<bool(Format)> &available)
{
  bool redundant = false;
  if (format == Format::Bitmap) {
    redundant = std::ranges::any_of(kImageFiles, available);
  } else if (const auto still = std::ranges::find(kStillImages, format); still != std::end(kStillImages)) {
    redundant = std::any_of(std::begin(kStillImages), still, available);
  }
  return redundant;
}

std::optional<IClipboard::Format> IClipboard::sourceToSend(Format format, const std::function<bool(Format)> &available)
{
  std::optional<Format> source;
  if (format != Format::Bitmap && available(format) && !isRedundantImage(format, available)) {
    source = format;
  } else if (format == Format::PNG && available(Format::Bitmap) && !isRedundantImage(Format::Bitmap, available)) {
    source = Format::Bitmap;
  }
  return source;
}
