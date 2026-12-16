/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Synergy App Ltd
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include "base/Log.h"

#include <QTest>

class FileClipboardTests : public QObject
{
  Q_OBJECT
private Q_SLOTS:
  void descriptorRoundTrip();
  void sourceStreamsAndDigests();
  void sinkStagesVerifiedFiles();
  void sinkRejectsOffsetMismatch();
  void sinkRejectsBadDigest();
  void sinkRejectsOversizedChunk();
  void cancelReasonTokens();
  void receiverTracksStall();

private:
  Log m_log;
};
