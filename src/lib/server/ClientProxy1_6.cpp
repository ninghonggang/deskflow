/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2015 - 2016 Synergy App Ltd
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "server/ClientProxy1_6.h"

#include "base/Log.h"
#include "deskflow/ClipboardChunk.h"
#include "deskflow/FileClipboard.h"
#include "deskflow/IClipboard.h"
#include "deskflow/ProtocolUtil.h"
#include "deskflow/ProtocolTypes.h"
#include "deskflow/ProtocolUtil.h"
#include "deskflow/ipc/CoreIpc.h"
#include "io/IStream.h"
#include "server/Server.h"

//
// ClientProxy1_6
//

ClientProxy1_6::ClientProxy1_6(const std::string &name, deskflow::IStream *stream, Server *server, IEventQueue *events)
    : ClientProxy1_5(name, stream, server, events),
      m_events(events),
      m_clipboardSender(events, getStream(), QString::fromStdString(name))
{
}

void ClientProxy1_6::setClipboard(ClipboardID id, const IClipboard *clipboard)
{
  // ignore if this clipboard is already clean
  if (m_clipboard[id].m_dirty) {
    // this clipboard is now clean
    m_clipboard[id].m_dirty = false;
    Clipboard::copy(&m_clipboard[id].m_clipboard, clipboard);

    std::string data = m_clipboard[id].m_clipboard.marshall();

    LOG_DEBUG("sending clipboard %d to \"%s\"", id, getName().c_str());

    m_clipboardSender.sendClipboard(std::move(data), id, 0);
  }
}

void ClientProxy1_6::finishClipboardTransfers()
{
  m_clipboardSender.sendRemaining();
}

bool ClientProxy1_6::recvClipboard()
{
  // parse message
  ClipboardID id;
  uint32_t seq;

  auto r = ClipboardChunk::assemble(
      getStream(), m_clipboardDataCached, id, seq, m_clipboardChunkState, m_server->getMaximumClipboardSizeBytes()
  );

  if (r == TransferState::Started) {
    // The format headers are in the chunks, not in the start message: wait
    // for the first one before telling the GUI this is a file transfer.
    m_clipboardReceiveIsFile = -1;
  } else if (r == TransferState::InProgress) {
    if (m_clipboardReceiveIsFile < 0) {
      const auto presence = IClipboard::findFormatInPayload(m_clipboardDataCached, IClipboard::Format::FileList);
      if (presence != IClipboard::FormatPresence::Unknown) {
        m_clipboardReceiveIsFile = presence == IClipboard::FormatPresence::Present ? 1 : 0;
        if (m_clipboardReceiveIsFile == 1) {
          size_t size = ClipboardChunk::getExpectedSize(m_clipboardChunkState);
          ipcSendToClient(
              QStringLiteral("clipboardReceiving"), QStringLiteral("%1,%2").arg(size).arg(QString::fromStdString(getName()))
          );
        }
      }
    }
    if (m_clipboardReceiveIsFile == 1) {
      ipcSendClipboardProgress(
          QStringLiteral("receiving"), static_cast<qint64>(m_clipboardDataCached.size()),
          static_cast<qint64>(ClipboardChunk::getExpectedSize(m_clipboardChunkState)),
          QString::fromStdString(getName())
      );
    }
  } else if (r == TransferState::Finished) {
    LOG_DEBUG("received clipboard %d from \"%s\", sequence: %u", id, getName().c_str(), seq);
    // save clipboard
    m_clipboard[id].m_clipboard.unmarshall(m_clipboardDataCached, 0);
    m_clipboard[id].m_sequenceNumber = seq;
    m_clipboardDataCached.clear();
    m_clipboardDataCached.shrink_to_fit();
    m_clipboardReceiveIsFile = -1;
    ipcSendToClient(QStringLiteral("clipboardReceived"), QString::fromStdString(getName()));

    // notify
    auto *info = new ClipboardInfo;
    info->m_id = id;
    info->m_sequenceNumber = seq;
    m_events->addEvent(Event(EventTypes::ClipboardChanged, getEventTarget(), info));
  } else if (r == TransferState::Error) {
    m_clipboardReceiveIsFile = -1;
    return false;
  }

  return true;
}

void ClientProxy1_6::sendFileClipboardOffer(ClipboardID id, uint32_t seq, const std::string &descriptor)
{
  LOG_DEBUG("file offer: sending id=%d seq=%u to \"%s\"", static_cast<int>(id), seq, getName().c_str());
  ProtocolUtil::writef(getStream(), kMsgCOffer, static_cast<int>(id), static_cast<uint32_t>(seq), &descriptor);
}

void ClientProxy1_6::sendFileClipboardFetch(ClipboardID id, uint32_t seq)
{
  LOG_DEBUG("file fetch: requesting id=%d seq=%u from \"%s\"", static_cast<int>(id), seq, getName().c_str());
  deskflow::fileclip::sendFetch(getStream(), id, seq);
}

void ClientProxy1_6::sendFileClipboardChunk(
    ClipboardID id, uint32_t seq, uint32_t entryIndex, uint64_t offset, const std::string &data
)
{
  deskflow::fileclip::sendChunk(getStream(), id, seq, entryIndex, offset, data);
}

void ClientProxy1_6::sendFileClipboardFinish(
    ClipboardID id, uint32_t seq, uint32_t entryIndex, const std::string &digest
)
{
  deskflow::fileclip::sendFinish(getStream(), id, seq, entryIndex, digest);
}

void ClientProxy1_6::sendFileClipboardCancel(ClipboardID id, uint32_t seq, uint8_t reason)
{
  deskflow::fileclip::sendCancel(getStream(), id, seq, static_cast<deskflow::fileclip::CancelReason>(reason));
}

bool ClientProxy1_6::parseMessage(const uint8_t *code)
{
  if (memcmp(code, kMsgCOffer, 4) == 0) {
    return recvFileOffer();
  }
  if (memcmp(code, kMsgCFetch, 4) == 0) {
    return recvFileFetch();
  }
  if (memcmp(code, kMsgFChunk, 4) == 0) {
    return recvFileChunk();
  }
  if (memcmp(code, kMsgFFinish, 4) == 0) {
    return recvFileFinish();
  }
  if (memcmp(code, kMsgFCancel, 4) == 0) {
    return recvFileCancel();
  }
  return ClientProxy1_5::parseMessage(code);
}

bool ClientProxy1_6::recvFileOffer()
{
  ClipboardID id = 0;
  uint32_t seq = 0;
  std::string descriptor;
  if (!ProtocolUtil::readf(getStream(), kMsgCOffer + 4, &id, &seq, &descriptor)) {
    return false;
  }
  if (id >= kClipboardEnd) {
    return false;
  }
  LOG_INFO("file offer: received id=%d seq=%u from \"%s\" (%zu bytes)", static_cast<int>(id), seq, getName().c_str(), descriptor.size());
  m_server->onFileClipboardOffer(this, id, seq, descriptor);
  return true;
}

bool ClientProxy1_6::recvFileFetch()
{
  ClipboardID id = 0;
  uint32_t seq = 0;
  if (!ProtocolUtil::readf(getStream(), kMsgCFetch + 4, &id, &seq)) {
    return false;
  }
  if (id >= kClipboardEnd) {
    return false;
  }
  LOG_INFO("file fetch: received id=%d seq=%u from \"%s\"", static_cast<int>(id), seq, getName().c_str());
  m_server->onFileClipboardFetch(this, id, seq);
  return true;
}

bool ClientProxy1_6::recvFileChunk()
{
  ClipboardID id = 0;
  uint32_t seq = 0;
  uint32_t entryIndex = 0;
  uint32_t hi = 0;
  uint32_t lo = 0;
  std::string data;
  if (!ProtocolUtil::readf(getStream(), kMsgFChunk + 4, &id, &seq, &entryIndex, &hi, &lo, &data)) {
    return false;
  }
  if (id >= kClipboardEnd) {
    return false;
  }
  const uint64_t offset = (static_cast<uint64_t>(hi) << 32) | lo;
  m_server->onFileClipboardChunk(this, id, seq, entryIndex, offset, data);
  return true;
}

bool ClientProxy1_6::recvFileFinish()
{
  ClipboardID id = 0;
  uint32_t seq = 0;
  uint32_t entryIndex = 0;
  std::string digest;
  if (!ProtocolUtil::readf(getStream(), kMsgFFinish + 4, &id, &seq, &entryIndex, &digest)) {
    return false;
  }
  if (id >= kClipboardEnd) {
    return false;
  }
  m_server->onFileClipboardFinish(this, id, seq, entryIndex, digest);
  return true;
}

bool ClientProxy1_6::recvFileCancel()
{
  ClipboardID id = 0;
  uint32_t seq = 0;
  uint32_t reason = 0;
  if (!ProtocolUtil::readf(getStream(), kMsgFCancel + 4, &id, &seq, &reason)) {
    return false;
  }
  if (id >= kClipboardEnd) {
    return false;
  }
  m_server->onFileClipboardCancel(this, id, seq, static_cast<uint8_t>(reason));
  return true;
}
