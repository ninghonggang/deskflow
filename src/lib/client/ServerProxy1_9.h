/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Synergy App Ltd
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include "client/ServerProxy1_8.h"
#include "deskflow/FileClipboard.h"

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

//! Proxy for server implementing protocol version 1.9 (paste-time file clipboard)
/*!
The server relays metadata-only file offers (COFR): either our own files (when
the server asks for them with CFET, we stream FCHK/FFIN from the paths captured
at copy time) or files owned by another computer (we install a lazy promise on
this computer's clipboard; a paste sends CFET and stages the incoming files).
*/
class ServerProxy1_9 : public ServerProxy1_8
{
public:
  ServerProxy1_9(Client *client, deskflow::IStream *stream, IEventQueue *events);
  ~ServerProxy1_9() override;

  bool onFileOffer(ClipboardID id, uint32_t seq, const std::string &descriptor) override;

protected:
  ConnectionResult parseMessage(const uint8_t *code) override;

private:
  bool recvFileOfferFromServer();
  bool recvFileFetch();
  bool recvFileChunk();
  bool recvFileFinish();
  bool recvFileCancel();

  void stopSender();
  void resetReceive();
  std::vector<std::string> fetchFilePathsFor(ClipboardID id, uint32_t seq, int itemIndex);

  //! Incoming transfer from the server to this computer (paste on this side).
  struct ReceiveState
  {
    std::mutex mutex;
    std::unique_ptr<deskflow::fileclip::Receiver> receiver;
    ClipboardID id = 0;
    uint32_t seq = 0;
    bool started = false;
    bool done = false;
    bool failed = false;
    //! fileclip cancel counter when this receive started (GUI Cancel bumps it).
    uint64_t cancelSerial = 0;
    std::vector<std::string> staged;
  };
  ReceiveState m_receive;

  //! Offer the server sent us (files owned by another computer).
  bool m_hasOffer = false;
  ClipboardID m_offerId = 0;
  uint32_t m_offerSeq = 0;
  std::string m_offerDescriptor;

  //! Outgoing transfer of our own offered files (server asked with CFET).
  std::unique_ptr<deskflow::fileclip::Sender> m_sender;
  ClipboardID m_senderId = 0;
  uint32_t m_senderSeq = 0;
  bool m_senderAnnounced = false;
};
