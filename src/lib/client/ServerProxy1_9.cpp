/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Synergy App Ltd
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "client/ServerProxy1_9.h"

#include "base/Event.h"
#include "base/IEventQueue.h"
#include "base/Log.h"
#include "client/Client.h"
#include "deskflow/ProtocolTypes.h"
#include "deskflow/ProtocolUtil.h"
#include "deskflow/ipc/CoreIpc.h"
#include "io/IStream.h"

#include <QString>

#include <chrono>
#include <cstring>
#include <thread>

ServerProxy1_9::ServerProxy1_9(Client *client, deskflow::IStream *stream, IEventQueue *events)
    : ServerProxy1_8(client, stream, events)
{
}

ServerProxy1_9::~ServerProxy1_9()
{
  stopSender();
  resetReceive();
}

void ServerProxy1_9::stopSender()
{
  if (m_sender) {
    auto sender = std::move(m_sender);
    sender->setDone(nullptr);
    sender->stop();
  }
  m_senderId = 0;
  m_senderSeq = 0;
  m_senderAnnounced = false;
}

void ServerProxy1_9::resetReceive()
{
  std::scoped_lock lock(m_receive.mutex);
  if (m_receive.receiver) {
    if (!m_receive.started || (!m_receive.done && !m_receive.failed)) {
      m_receive.receiver->abort();
    }
    m_receive.receiver.reset();
  }
  m_receive.started = false;
  m_receive.done = false;
  m_receive.failed = false;
  m_receive.staged.clear();
}

bool ServerProxy1_9::onFileOffer(ClipboardID id, uint32_t seq, const std::string &descriptor)
{
  LOG_INFO("file offer: sending id=%d seq=%u (%zu bytes) to server", static_cast<int>(id), seq, descriptor.size());
  ProtocolUtil::writef(getStream(), kMsgCOffer, static_cast<int>(id), seq, &descriptor);
  return true;
}

ServerProxy::ConnectionResult ServerProxy1_9::parseMessage(const uint8_t *code)
{
  if (memcmp(code, kMsgCOffer, 4) == 0) {
    return recvFileOfferFromServer() ? ConnectionResult::Okay : ConnectionResult::Disconnect;
  }
  if (memcmp(code, kMsgCFetch, 4) == 0) {
    return recvFileFetch() ? ConnectionResult::Okay : ConnectionResult::Disconnect;
  }
  if (memcmp(code, kMsgFChunk, 4) == 0) {
    return recvFileChunk() ? ConnectionResult::Okay : ConnectionResult::Disconnect;
  }
  if (memcmp(code, kMsgFFinish, 4) == 0) {
    return recvFileFinish() ? ConnectionResult::Okay : ConnectionResult::Disconnect;
  }
  if (memcmp(code, kMsgFCancel, 4) == 0) {
    return recvFileCancel() ? ConnectionResult::Okay : ConnectionResult::Disconnect;
  }
  return ServerProxy1_8::parseMessage(code);
}

bool ServerProxy1_9::recvFileOfferFromServer()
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
  const auto manifest = deskflow::fileclip::decodeDescriptor(descriptor);
  if (!manifest) {
    LOG_WARN("file offer: invalid descriptor from server (id=%d seq=%u)", static_cast<int>(id), seq);
    return true;
  }
  std::vector<std::string> names;
  for (const auto &entry : manifest->entries) {
    if (entry.path.find('/') == std::string::npos) {
      names.push_back(entry.path);
    }
  }
  LOG_INFO(
      "file offer: server offered %zu item(s), %u file(s), %llu byte(s), seq=%u", names.size(), manifest->fileCount(),
      static_cast<unsigned long long>(manifest->totalSize()), seq
  );

  resetReceive();
  {
    std::scoped_lock lock(m_receive.mutex);
    m_receive.id = id;
    m_receive.seq = seq;
  }
  m_hasOffer = true;
  m_offerId = id;
  m_offerSeq = seq;
  m_offerDescriptor = descriptor;

  const bool ok = client()->setFilePromise(names, [this, id, seq](int itemIndex) {
    return fetchFilePathsFor(id, seq, itemIndex);
  });
  if (!ok) {
    LOG_WARN("file offer: this computer cannot install a lazy file clipboard promise");
  }
  return true;
}

bool ServerProxy1_9::recvFileFetch()
{
  ClipboardID id = 0;
  uint32_t seq = 0;
  if (!ProtocolUtil::readf(getStream(), kMsgCFetch + 4, &id, &seq)) {
    return false;
  }
  if (id >= kClipboardEnd) {
    return false;
  }
  const auto &paths = client()->fileOfferPaths(id);
  if (paths.empty() || client()->fileOfferSeq(id) != seq) {
    LOG_WARN(
        "file fetch: no matching offer for id=%d seq=%u (have seq=%u, %zu path(s))", static_cast<int>(id), seq,
        client()->fileOfferSeq(id), paths.size()
    );
    deskflow::fileclip::sendCancel(getStream(), id, seq, deskflow::fileclip::CancelReason::Superseded);
    return true;
  }
  stopSender();
  auto sender = std::make_unique<deskflow::fileclip::Sender>(events(), getStream(), id, seq, paths);
  auto *raw = sender.get();
  sender->setProgress([this, raw](uint64_t sent, uint64_t total) {
    if (!m_senderAnnounced) {
      m_senderAnnounced = true;
      ipcSendToClient(
          QStringLiteral("clipboardSending"), QStringLiteral("%1,%2").arg(QString::number(total), QString())
      );
    }
    ipcSendClipboardProgress(QStringLiteral("sending"), static_cast<qint64>(sent), static_cast<qint64>(total), QString());
  });
  sender->setDone([this](bool ok, deskflow::fileclip::CancelReason reason) {
    if (ok) {
      ipcSendToClient(QStringLiteral("clipboardSent"), QString());
      return;
    }
    LOG_WARN(
        "file clipboard: sending files to the server failed (%s)", deskflow::fileclip::cancelReasonToken(reason)
    );
    ipcSendToClient(
        QStringLiteral("clipboardFailed"),
        QStringLiteral(",sending,%1").arg(QString::fromLatin1(deskflow::fileclip::cancelReasonToken(reason)))
    );
  });
  m_sender = std::move(sender);
  m_senderId = id;
  m_senderSeq = seq;
  if (!m_sender->start()) {
    m_sender.reset();
    m_senderId = 0;
    m_senderSeq = 0;
    deskflow::fileclip::sendCancel(getStream(), id, seq, deskflow::fileclip::CancelReason::SourceFailed);
    ipcSendToClient(QStringLiteral("clipboardFailed"), QStringLiteral(",sending,source_unavailable"));
  }
  return true;
}

bool ServerProxy1_9::recvFileChunk()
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
  std::scoped_lock lock(m_receive.mutex);
  if (!m_receive.started || m_receive.id != id || m_receive.seq != seq || !m_receive.receiver) {
    LOG_DEBUG("file clipboard: unexpected chunk id=%d seq=%u", static_cast<int>(id), seq);
    return true;
  }
  if (!m_receive.receiver->onChunk(entryIndex, offset, data)) {
    m_receive.failed = true;
    m_receive.receiver->abort();
    ipcSendToClient(QStringLiteral("clipboardFailed"), QStringLiteral(",receiving,verify_failed"));
    return true;
  }
  ipcSendClipboardProgress(
      QStringLiteral("receiving"), static_cast<qint64>(m_receive.receiver->received()),
      static_cast<qint64>(m_receive.receiver->total()), QString()
  );
  return true;
}

bool ServerProxy1_9::recvFileFinish()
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
  std::scoped_lock lock(m_receive.mutex);
  if (!m_receive.started || m_receive.id != id || m_receive.seq != seq || !m_receive.receiver) {
    return true;
  }
  if (!m_receive.receiver->onFinish(entryIndex, digest)) {
    m_receive.failed = true;
    m_receive.receiver->abort();
    ipcSendToClient(QStringLiteral("clipboardFailed"), QStringLiteral(",receiving,verify_failed"));
    return true;
  }
  if (m_receive.receiver->done()) {
    m_receive.staged = m_receive.receiver->stagedPaths();
    m_receive.done = true;
    LOG_INFO("file clipboard: received %zu item(s) from the server", m_receive.staged.size());
    ipcSendToClient(QStringLiteral("clipboardReceived"), QString());
  }
  return true;
}

bool ServerProxy1_9::recvFileCancel()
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
  LOG_WARN(
      "file clipboard: cancelled by peer id=%d seq=%u reason=%u", static_cast<int>(id), seq, reason
  );
  const auto cancelReason = static_cast<deskflow::fileclip::CancelReason>(reason);
  const char *token = deskflow::fileclip::cancelReasonToken(cancelReason);
  bool receiveFailed = false;
  {
    std::scoped_lock lock(m_receive.mutex);
    if (m_receive.started && m_receive.id == id && m_receive.seq == seq && !m_receive.done) {
      m_receive.failed = true;
      if (m_receive.receiver) {
        m_receive.receiver->abort();
      }
      receiveFailed = true;
    }
  }
  if (receiveFailed) {
    ipcSendToClient(
        QStringLiteral("clipboardFailed"), QStringLiteral(",receiving,%1").arg(QString::fromLatin1(token))
    );
  }
  if (m_sender && m_senderId == id && m_senderSeq == seq) {
    auto sender = std::move(m_sender);
    sender->setDone(nullptr);
    sender->stop();
    m_senderId = 0;
    m_senderSeq = 0;
    m_senderAnnounced = false;
    ipcSendToClient(
        QStringLiteral("clipboardFailed"), QStringLiteral(",sending,%1").arg(QString::fromLatin1(token))
    );
  }
  return true;
}

std::vector<std::string> ServerProxy1_9::fetchFilePathsFor(ClipboardID id, uint32_t seq, int itemIndex)
{
  if (!m_hasOffer || m_offerId != id || m_offerSeq != seq) {
    LOG_WARN("file clipboard: paste asked for stale offer id=%d seq=%u", static_cast<int>(id), seq);
    return {};
  }

  bool needStart = false;
  {
    std::scoped_lock lock(m_receive.mutex);
    if (m_receive.started && m_receive.id == id && m_receive.seq == seq) {
      if (m_receive.failed) {
        return {};
      }
      if (m_receive.done) {
        if (itemIndex < 0) {
          return m_receive.staged;
        }
        if (static_cast<size_t>(itemIndex) < m_receive.staged.size()) {
          return {m_receive.staged[static_cast<size_t>(itemIndex)]};
        }
        return {};
      }
      needStart = false;
    } else {
      needStart = true;
    }
  }

  if (needStart) {
    const auto manifest = deskflow::fileclip::decodeDescriptor(m_offerDescriptor);
    if (!manifest) {
      return {};
    }
    std::scoped_lock lock(m_receive.mutex);
    if (m_receive.receiver) {
      m_receive.receiver->reset();
    }
    m_receive.receiver = std::make_unique<deskflow::fileclip::Receiver>();
    m_receive.id = id;
    m_receive.seq = seq;
    if (!m_receive.receiver->start(id, seq, *manifest)) {
      m_receive.failed = true;
      return {};
    }
    m_receive.started = true;
    m_receive.done = false;
    m_receive.failed = false;
    m_receive.cancelSerial = deskflow::fileclip::transferCancelSerial();
    m_receive.staged.clear();
    const auto total = static_cast<qint64>(m_receive.receiver->total());
    ipcSendToClient(QStringLiteral("clipboardReceiving"), QString::number(total));
    LOG_INFO(
        "file clipboard: paste requested id=%d seq=%u, fetching %u file(s), %lld byte(s)", static_cast<int>(id), seq,
        manifest->fileCount(), static_cast<long long>(total)
    );
    deskflow::fileclip::sendFetch(getStream(), id, seq);
  }

  for (;;) {
    bool timedOut = false;
    bool cancelled = false;
    bool stale = false;
    {
      std::scoped_lock lock(m_receive.mutex);
      if (m_receive.id != id || m_receive.seq != seq) {
        // The offer this paste belongs to was replaced (new copy or new offer).
        stale = true;
      } else if (m_receive.failed) {
        return {};
      } else if (m_receive.done) {
        if (itemIndex < 0) {
          return m_receive.staged;
        }
        if (static_cast<size_t>(itemIndex) < m_receive.staged.size()) {
          return {m_receive.staged[static_cast<size_t>(itemIndex)]};
        }
        return {};
      } else if (deskflow::fileclip::transferCancelSerial() != m_receive.cancelSerial) {
        // The user pressed Cancel in the progress window.
        m_receive.failed = true;
        if (m_receive.receiver) {
          m_receive.receiver->abort();
        }
        cancelled = true;
      } else if (m_receive.receiver && m_receive.receiver->stalledFor(deskflow::fileclip::kInactivityTimeoutSeconds)) {
        // No chunk for the whole timeout: give up on this transfer.
        m_receive.failed = true;
        m_receive.receiver->abort();
        timedOut = true;
      }
    }
    if (cancelled) {
      LOG_INFO("file clipboard: cancelled by user id=%d seq=%u", static_cast<int>(id), seq);
      deskflow::fileclip::sendCancel(getStream(), id, seq, deskflow::fileclip::CancelReason::User);
      ipcSendToClient(QStringLiteral("clipboardFailed"), QStringLiteral(",receiving,cancelled"));
      return {};
    }
    if (timedOut) {
      LOG_WARN("file clipboard: no progress for %d s, cancelling id=%d seq=%u", deskflow::fileclip::kInactivityTimeoutSeconds, static_cast<int>(id), seq);
      deskflow::fileclip::sendCancel(getStream(), id, seq, deskflow::fileclip::CancelReason::Timeout);
      ipcSendToClient(QStringLiteral("clipboardFailed"), QStringLiteral(",receiving,timeout"));
      return {};
    }
    if (stale) {
      deskflow::fileclip::sendCancel(getStream(), id, seq, deskflow::fileclip::CancelReason::Superseded);
      ipcSendToClient(QStringLiteral("clipboardFailed"), QStringLiteral(",receiving,superseded"));
      return {};
    }
#ifdef _WIN32
    // The Windows paste callback runs on the event loop thread: keep
    // processing the connection while the file chunks arrive.
    Event event;
    if (events()->getEvent(event, 0.02)) {
      if (event.getType() == deskflow::EventTypes::Quit) {
        events()->addEvent(std::move(event));
        return {};
      }
      events()->dispatchEvent(event);
      Event::deleteData(event);
    }
#else
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
#endif
  }
}
