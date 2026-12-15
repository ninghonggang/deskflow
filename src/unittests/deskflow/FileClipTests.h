/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include "base/Log.h"

#include <QTest>

class FileClipTests : public QObject
{
  Q_OBJECT
private Q_SLOTS:
  void roundTripSingleFile();
  void roundTripMultipleFilesWithUnicodeNames();
  void roundTripEmptyFile();
  void detectsCorruptedPayload();
  void rejectsTruncatedPayload();
  void stagedFilesSurviveWriter();
  void measureSumsFileSizes();
  void packRefusesOverLimit();

private:
  Log m_log;
};
