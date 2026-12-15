/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "FileClipTests.h"

#include "deskflow/FileClip.h"
#include "deskflow/FileDrag.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>

#include <fstream>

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

} // namespace

void FileClipTests::roundTripSingleFile()
{
  QTemporaryDir dir;
  const auto path = writeFile(dir.path(), "hello.txt", "Hello, Deskflow!\n");
  const auto payload = deskflow::fileclip::pack({path});
  QVERIFY(!payload.empty());

  const auto unpacked = deskflow::fileclip::unpack(payload);
  QVERIFY(unpacked.has_value());
  QCOMPARE(unpacked->files.size(), static_cast<size_t>(1));
  QCOMPARE(unpacked->files[0], std::string("Hello, Deskflow!\n"));

  const auto manifest = deskflow::filedrag::Manifest::parse(unpacked->manifest);
  QVERIFY(manifest.has_value());
  QCOMPARE(manifest->entries[0].path, std::string("hello.txt"));
}

void FileClipTests::roundTripMultipleFilesWithUnicodeNames()
{
  QTemporaryDir dir;
  const auto a = writeFile(dir.path(), QString::fromUtf8("中文-文档.txt"), "first content");
  const auto b = writeFile(dir.path(), "report 2026.txt", std::string(200000, 'x'));
  const auto payload = deskflow::fileclip::pack({a, b});
  QVERIFY(!payload.empty());

  const auto unpacked = deskflow::fileclip::unpack(payload);
  QVERIFY(unpacked.has_value());
  QCOMPARE(unpacked->files.size(), static_cast<size_t>(2));
  QCOMPARE(unpacked->files[0], std::string("first content"));
  QCOMPARE(unpacked->files[1], std::string(200000, 'x'));

  const auto manifest = deskflow::filedrag::Manifest::parse(unpacked->manifest);
  QVERIFY(manifest.has_value());
  QCOMPARE(manifest->entries[0].path, QString::fromUtf8("中文-文档.txt").toStdString());
}

void FileClipTests::roundTripEmptyFile()
{
  QTemporaryDir dir;
  const auto path = writeFile(dir.path(), "empty.bin", "");
  const auto payload = deskflow::fileclip::pack({path});
  QVERIFY(!payload.empty());

  const auto unpacked = deskflow::fileclip::unpack(payload);
  QVERIFY(unpacked.has_value());
  QCOMPARE(unpacked->files.size(), static_cast<size_t>(1));
  QVERIFY(unpacked->files[0].empty());
}

void FileClipTests::detectsCorruptedPayload()
{
  QTemporaryDir dir;
  const auto path = writeFile(dir.path(), "data.txt", "important bytes");
  auto payload = deskflow::fileclip::pack({path});
  QVERIFY(!payload.empty());

  // Flip a byte in the file data area without changing the header.
  payload[payload.size() - 1] ^= 0x01;
  QVERIFY(!deskflow::fileclip::unpack(payload).has_value());
}

void FileClipTests::rejectsTruncatedPayload()
{
  QTemporaryDir dir;
  const auto path = writeFile(dir.path(), "data.txt", "important bytes");
  const auto payload = deskflow::fileclip::pack({path});
  QVERIFY(!payload.empty());

  const auto truncated = payload.substr(0, payload.size() - 5);
  QVERIFY(!deskflow::fileclip::unpack(truncated).has_value());
}

void FileClipTests::stagedFilesSurviveWriter()
{
  // Regression: FileWriter deletes its staging folder on destruction (correct
  // for drag-and-drop, wrong for clipboard). stage() must keep the files so
  // the clipboard's file URL / CF_HDROP points at something that still exists.
  QTemporaryDir source;
  QTemporaryDir staging;
  const QString name = QString::fromUtf8("中文-保留.txt");
  const auto path = writeFile(source.path(), name, "must survive");
  QVERIFY(!path.empty());
  const auto payload = deskflow::fileclip::pack({path});
  QVERIFY(!payload.empty());

  const auto staged = deskflow::fileclip::stage(payload, staging.path().toUtf8().toStdString());
  QCOMPARE(staged.size(), static_cast<size_t>(1));
  const auto stagedPath = QString::fromUtf8(staged[0].c_str(), static_cast<int>(staged[0].size()));
  QVERIFY2(QFile::exists(stagedPath), "staged file must exist after stage() returns");
  QCOMPARE(QFileInfo(stagedPath).fileName(), name);

  QFile in(stagedPath);
  QVERIFY(in.open(QIODevice::ReadOnly));
  QCOMPARE(in.readAll().toStdString(), std::string("must survive"));
}

void FileClipTests::measureSumsFileSizes()
{
  QTemporaryDir dir;
  const auto a = writeFile(dir.path(), "a.bin", std::string(1234, 'a'));
  const auto b = writeFile(dir.path(), "b.bin", std::string(4321, 'b'));
  QCOMPARE(deskflow::fileclip::measure({a, b}), static_cast<uint64_t>(5555));
  QCOMPARE(deskflow::fileclip::measure({}), static_cast<uint64_t>(0));
}

void FileClipTests::packRefusesOverLimit()
{
  QTemporaryDir dir;
  const auto path = writeFile(dir.path(), "big.bin", std::string(4096, 'x'));
  QVERIFY(!path.empty());

  deskflow::fileclip::setMaxPayloadSize(1024);
  QCOMPARE(deskflow::fileclip::maxPayloadSize(), static_cast<uint64_t>(1024));
  // Over the limit: the payload must not be built at all, so the caller can
  // refuse the clipboard without pulling the file into memory.
  QVERIFY(deskflow::fileclip::pack({path}).empty());

  deskflow::fileclip::setMaxPayloadSize(0);
  QCOMPARE(deskflow::fileclip::maxPayloadSize(), static_cast<uint64_t>(0));
  QVERIFY(!deskflow::fileclip::pack({path}).empty());
}

QTEST_MAIN(FileClipTests)
