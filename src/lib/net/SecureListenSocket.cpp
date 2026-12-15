/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2025 Deskflow Developers
 * SPDX-FileCopyrightText: (C) 2015 - 2016 Synergy App Ltd
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "SecureListenSocket.h"

#include "SecureSocket.h"
#include "arch/Arch.h"
#include "arch/ArchException.h"
#include "base/Log.h"
#include "common/Settings.h"
#include "net/SocketMultiplexer.h"

//
// SecureListenSocket
//

SecureListenSocket::SecureListenSocket(
    IEventQueue *events, SocketMultiplexer *socketMultiplexer, IArchNetwork::AddressFamily family,
    SecurityLevel securityLevel
)
    : TCPListenSocket(events, socketMultiplexer, family),
      m_securityLevel{securityLevel}

{
  // do nothing
}

std::unique_ptr<IDataSocket> SecureListenSocket::accept()
{
  std::unique_ptr<SecureSocket> secureSocket;
  try {
    secureSocket = std::make_unique<SecureSocket>(
        events(), socketMultiplexer(), ARCH->acceptSocket(socket(), nullptr), m_securityLevel
    );
    secureSocket->initSsl(true);

    setListeningJob();

    // default location of the TLS cert file in users dir
    if (!secureSocket->loadCertificate(Settings::value(Settings::Security::Certificate).toString())) {
      return nullptr;
    }

    secureSocket->secureAccept();

    return secureSocket;
  } catch (ArchNetworkException &) {
    setListeningJob();
    return nullptr;
  } catch (std::exception &ex) {
    // A single failed accept must not take the whole server down, and it must
    // not stop the listener either: accept() is the only place that re-arms
    // the listen job. The peer can disconnect while its socket is being set
    // up, which makes the socket options fail; that only rejects this
    // connection.
    LOG_ERR("failed to accept secure socket: %s", ex.what());
    setListeningJob();
    return nullptr;
  }
}
