/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2015 - 2016 Synergy App Ltd
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include "deskflow/ClipboardChunk.h"
#include "deskflow/ClipboardSender.h"
#include "server/ClientProxy1_5.h"

#include <string>

class Server;
class IEventQueue;

//! Proxy for client implementing protocol version 1.6
class ClientProxy1_6 : public ClientProxy1_5
{
public:
  ClientProxy1_6(const std::string &name, deskflow::IStream *adoptedStream, Server *server, IEventQueue *events);

  void setClipboard(ClipboardID id, const IClipboard *clipboard) override;
  bool recvClipboard() override;
  void finishClipboardTransfers() override;
  void sendFileClipboardOffer(ClipboardID id, uint32_t seq, const std::string &descriptor) override;
  void sendFileClipboardFetch(ClipboardID id, uint32_t seq) override;
  void sendFileClipboardChunk(
      ClipboardID id, uint32_t seq, uint32_t entryIndex, uint64_t offset, const std::string &data
  );
  void sendFileClipboardFinish(ClipboardID id, uint32_t seq, uint32_t entryIndex, const std::string &digest);
  void sendFileClipboardCancel(ClipboardID id, uint32_t seq, uint8_t reason) override;

protected:
  bool parseMessage(const uint8_t *code) override;

private:
  bool recvFileOffer();
  bool recvFileFetch();
  bool recvFileChunk();
  bool recvFileFinish();
  bool recvFileCancel();

  IEventQueue *m_events;
  ClipboardSender m_clipboardSender;
  std::string m_clipboardDataCached;
  ClipboardChunkAssemblyState m_clipboardChunkState;
  //! Whether the transfer being received carries files: -1 unknown yet, 0 no, 1 yes
  int m_clipboardReceiveIsFile = -1;
};
