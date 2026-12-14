/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Synergy App Ltd
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "CoreIpc.h"

#include "CoreIpcServer.h"

#include <QElapsedTimer>
#include <QMetaEnum>
#include <QMutex>
#include <QMutexLocker>

#include <algorithm>

namespace {

struct ProgressThrottle
{
  QMutex mutex;
  QElapsedTimer timer;
  int lastPercent = -1;
};

ProgressThrottle &progressThrottle()
{
  static ProgressThrottle throttle;
  return throttle;
}

} // namespace

void ipcSendToClient(const QString &command, const QString &args)
{
  // Queued because callers may not be on the main thread,
  // and QLocalSocket can only be written to from its owning thread.
  auto &server = deskflow::core::ipc::CoreIpcServer::instance();
  QMetaObject::invokeMethod(
      &server, [command, args] { deskflow::core::ipc::CoreIpcServer::instance().broadcastCommand(command, args); },
      Qt::QueuedConnection
  );
}

void ipcSendConnectionState(deskflow::core::ConnectionState state)
{
  const auto metaEnum = QMetaEnum::fromType<deskflow::core::ConnectionState>();
  ipcSendToClient(QStringLiteral("connectionState"), metaEnum.valueToKey(static_cast<int>(state)));
}

void ipcSendClipboardProgress(const QString &direction, qint64 sent, qint64 total, const QString &peer)
{
  // Only large transfers need a visible progress bubble; do not spam the GUI
  // for ordinary text/image clipboard updates.
  static constexpr qint64 kMinimumProgressBytes = 1024 * 1024;
  if (total < kMinimumProgressBytes || sent < 0) {
    return;
  }

  const auto clamped = std::min(sent, total);
  const auto percent = static_cast<int>(clamped * 100 / total);

  auto &throttle = progressThrottle();
  QMutexLocker lock(&throttle.mutex);
  const bool force = percent == 0 || percent == 100 || throttle.lastPercent < 0;
  if (!force && percent == throttle.lastPercent && throttle.timer.elapsed() < 500) {
    return;
  }
  throttle.timer.restart();
  throttle.lastPercent = percent;
  lock.unlock();

  ipcSendToClient(
      QStringLiteral("clipboardProgress"),
      QStringLiteral("%1,%2,%3,%4").arg(direction).arg(clamped).arg(total).arg(peer)
  );
}
