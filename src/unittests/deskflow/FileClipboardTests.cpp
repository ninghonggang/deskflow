/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Synergy App Ltd
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "FileClipboardTests.h"

#include "deskflow/FileClip.h"
#include "deskflow/FileClipboard.h"

#include <QDir>
#include <QFile>
#include <QTemporaryDir>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {

std::string writeFile(const QString &dir, const QString &name, const std::string &content)
{
  const QString path = dir + QDir::separator() + name;
  QFile out(path);
  if (!out.open(QIODevice::WriteOnly))
    return {};
  out.write(content.data(), static_cast<qint64>(content.size()));
  return path.toUtf8().toStdString();
}

std::string readFile(const std::filesystem::path &path)
{
  std::ifstream in(path, std::ios::binary);
  return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

} // namespace

void FileClipboardTests::descriptorRoundTrip()
{
  QTemporaryDir dir;
  const auto a = writeFile(dir.path(), "a.txt", "alpha");
  const auto bPath = dir.path() + "/sub";
  QDir().mkpath(bPath);
  const auto b = writeFile(bPath, "b.bin", std::string(150000, 'x'));

  std::vector<std::string> sources;
  auto manifest = deskflow::fileclip::manifestFromPaths({a, b});
  QVERIFY(manifest.has_value());
  QCOMPARE(manifest->entries.size(), static_cast<size_t>(2));

  const std::string descriptor = deskflow::fileclip::encodeDescriptor(*manifest);
  const auto decoded = deskflow::fileclip::decodeDescriptor(descriptor);
  QVERIFY(decoded.has_value());
  QCOMPARE(decoded->entries.size(), manifest->entries.size());
  QCOMPARE(decoded->totalSize(), static_cast<uint64_t>(5 + 150000));
  for (size_t i = 0; i < decoded->entries.size(); ++i) {
    QCOMPARE(decoded->entries[i].path, manifest->entries[i].path);
    QCOMPARE(decoded->entries[i].size, manifest->entries[i].size);
  }
}

void FileClipboardTests::sourceStreamsAndDigests()
{
  QTemporaryDir dir;
  const std::string contentA = "hello source";
  const std::string contentB(150000, 'b');
  const auto a = writeFile(dir.path(), "a.txt", contentA);
  const auto b = writeFile(dir.path(), "b.bin", contentB);

  deskflow::fileclip::Source source({a, b});
  QCOMPARE(source.totalSize(), static_cast<uint64_t>(contentA.size() + contentB.size()));

  std::string collectedA;
  std::string collectedB;
  uint64_t offsetA = 0;
  uint64_t offsetB = 0;
  while (auto chunk = source.next()) {
    if (chunk->entryIndex == 0) {
      QCOMPARE(chunk->offset, offsetA);
      offsetA += chunk->data.size();
      collectedA += chunk->data;
      if (chunk->fileEnd)
        QCOMPARE(source.digest(0).size(), static_cast<size_t>(32));
    } else if (chunk->entryIndex == 1) {
      QCOMPARE(chunk->offset, offsetB);
      offsetB += chunk->data.size();
      collectedB += chunk->data;
      QVERIFY(chunk->data.size() <= deskflow::fileclip::kChunkSize);
    }
  }
  QCOMPARE(collectedA, contentA);
  QCOMPARE(collectedB, contentB);
  QCOMPARE(source.digest(0), deskflow::fileclip::sha256(contentA));
  QCOMPARE(source.digest(1), deskflow::fileclip::sha256(contentB));
}

void FileClipboardTests::sinkStagesVerifiedFiles()
{
  QTemporaryDir srcDir;
  QTemporaryDir stageDir;
  const std::string contentA = "staged content";
  const std::string contentB(70000, 'y');
  const auto a = writeFile(srcDir.path(), "a.txt", contentA);
  const auto b = writeFile(srcDir.path(), "b.bin", contentB);

  deskflow::fileclip::Source source({a, b});
  auto manifest = deskflow::fileclip::decodeDescriptor(source.descriptor());
  QVERIFY(manifest.has_value());

  deskflow::fileclip::Sink sink(stageDir.path().toUtf8().toStdString(), 1, *manifest);
  QVERIFY(sink.open());
  QCOMPARE(sink.fileCount(), static_cast<uint32_t>(2));

  while (auto chunk = source.next()) {
    QVERIFY(sink.onChunk(chunk->entryIndex, chunk->offset, chunk->data));
    if (chunk->fileEnd)
      QVERIFY(sink.onFinish(chunk->entryIndex, source.digest(chunk->entryIndex)));
  }
  QVERIFY(sink.complete());
  QCOMPARE(sink.receivedBytes(), source.totalSize());

  const auto items = sink.stagedItems();
  QCOMPARE(items.size(), static_cast<size_t>(2));
  QCOMPARE(readFile(items[0]), contentA);
  QCOMPARE(readFile(items[1]), contentB);
  sink.keep();
}

void FileClipboardTests::sinkRejectsOffsetMismatch()
{
  QTemporaryDir srcDir;
  QTemporaryDir stageDir;
  const auto a = writeFile(srcDir.path(), "a.txt", "0123456789");
  deskflow::fileclip::Source source({a});
  auto manifest = deskflow::fileclip::decodeDescriptor(source.descriptor());
  QVERIFY(manifest.has_value());
  deskflow::fileclip::Sink sink(stageDir.path().toUtf8().toStdString(), 2, *manifest);
  QVERIFY(sink.open());

  // offset 5 has not been written yet
  QVERIFY(!sink.onChunk(0, 5, "6789"));
  QVERIFY(sink.onChunk(0, 0, "0123456789"));
  QVERIFY(!sink.complete());
  QVERIFY(sink.onFinish(0, deskflow::fileclip::sha256("0123456789")));
  QVERIFY(sink.complete());
  sink.abort();
  QVERIFY(!sink.complete());
}

void FileClipboardTests::sinkRejectsBadDigest()
{
  QTemporaryDir srcDir;
  QTemporaryDir stageDir;
  const auto a = writeFile(srcDir.path(), "a.txt", "payload");
  deskflow::fileclip::Source source({a});
  auto manifest = deskflow::fileclip::decodeDescriptor(source.descriptor());
  QVERIFY(manifest.has_value());
  deskflow::fileclip::Sink sink(stageDir.path().toUtf8().toStdString(), 3, *manifest);
  QVERIFY(sink.open());

  auto chunk = source.next();
  QVERIFY(chunk.has_value());
  QVERIFY(sink.onChunk(chunk->entryIndex, chunk->offset, chunk->data));
  QVERIFY(!sink.onFinish(chunk->entryIndex, std::string(32, '\0')));
  QVERIFY(!sink.complete());
  QVERIFY(sink.onFinish(chunk->entryIndex, source.digest(0)));
  QVERIFY(sink.complete());
  sink.abort();
}

void FileClipboardTests::sinkRejectsOversizedChunk()
{
  QTemporaryDir srcDir;
  QTemporaryDir stageDir;
  const auto a = writeFile(srcDir.path(), "a.txt", "abc");
  deskflow::fileclip::Source source({a});
  auto manifest = deskflow::fileclip::decodeDescriptor(source.descriptor());
  QVERIFY(manifest.has_value());
  deskflow::fileclip::Sink sink(stageDir.path().toUtf8().toStdString(), 4, *manifest);
  QVERIFY(sink.open());
  QVERIFY(!sink.onChunk(0, 0, "abcd"));
  QVERIFY(!sink.onChunk(1, 0, "a"));
  sink.abort();
}

void FileClipboardTests::cancelReasonTokens()
{
  using deskflow::fileclip::CancelReason;
  for (auto reason : {CancelReason::User, CancelReason::Superseded, CancelReason::SourceFailed, CancelReason::VerifyFailed,
                      CancelReason::Timeout}) {
    const std::string token = deskflow::fileclip::cancelReasonToken(reason);
    QVERIFY(!token.empty());
    QCOMPARE(deskflow::fileclip::cancelReasonFromToken(token), reason);
  }
  QCOMPARE(deskflow::fileclip::cancelReasonFromToken("nonsense"), CancelReason::User);

  const auto before = deskflow::fileclip::transferCancelSerial();
  deskflow::fileclip::requestTransferCancel();
  QVERIFY(deskflow::fileclip::transferCancelSerial() > before);
}

void FileClipboardTests::receiverTracksStall()
{
  QTemporaryDir dir;
  const auto file = writeFile(dir.path(), "stall.txt", "hello");
  const auto manifest = deskflow::fileclip::manifestFromPaths({file});
  QVERIFY(manifest.has_value());

  deskflow::fileclip::Receiver receiver;
  QVERIFY(receiver.start(0, 7, *manifest));
  QVERIFY(receiver.active());
  // 30 s have not passed yet, but a zero-second limit is already exceeded.
  QVERIFY(!receiver.stalledFor(deskflow::fileclip::kInactivityTimeoutSeconds));
  QVERIFY(receiver.stalledFor(0));

  deskflow::fileclip::Source source({file});
  const auto chunk = source.next();
  QVERIFY(chunk.has_value());
  QVERIFY(receiver.onChunk(chunk->entryIndex, chunk->offset, chunk->data));
  QVERIFY(receiver.stalledFor(0));
  receiver.abort();
  QVERIFY(!receiver.active());
}

QTEST_MAIN(FileClipboardTests)
