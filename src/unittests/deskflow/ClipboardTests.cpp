/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2025 Chris Rizzitello <sithlord48@gmail.com>
 * SPDX-FileCopyrightText: (C) 2012 - 2016 Synergy App Ltd
 * SPDX-FileCopyrightText: (C) 2011 Nick Bolton
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "ClipboardTests.h"

#include "deskflow/Clipboard.h"

namespace {

//! A platform clipboard offering text beside a file list that is over the limit
class OversizedFileClipboard : public IClipboard
{
public:
  bool empty() override
  {
    return true;
  }
  void add(Format, const std::string &) override
  {
  }
  bool open(Time) const override
  {
    return true;
  }
  void close() const override
  {
  }
  Time getTime() const override
  {
    return 0;
  }
  bool has(Format format) const override
  {
    return format == Format::Text || format == Format::FileList;
  }
  std::string get(Format format) const override
  {
    return format == Format::Text ? std::string("text beside the files") : std::string();
  }
  uint64_t fileListSize() const override
  {
    return 512 * 1024 * 1024;
  }
  bool fileListTooLarge() const override
  {
    return true;
  }
};

} // namespace

void ClipboardTests::initTestCase()
{
  m_log.setFilter(LogLevel::Level::Verbose);
}

void ClipboardTests::basicFunction()
{
  Clipboard clipboard;

  std::string actual = clipboard.marshall();
  // seems to return "\0\0\0\0" but EXPECT_EQ can't assert this,
  // so instead, just assert that first char is '\0'.
  QCOMPARE((int)actual[0], 0);

  QVERIFY(clipboard.open(0));
  QVERIFY(clipboard.empty());
  QCOMPARE(clipboard.getTime(), 0);

  clipboard.close();

  QVERIFY(clipboard.open(1));
  QCOMPARE(clipboard.getTime(), 0);
}

void ClipboardTests::basicText()
{
  using enum IClipboard::Format;

  Clipboard clipboard;
  QVERIFY(clipboard.open(0));
  QVERIFY(!clipboard.has(Text));
  QCOMPARE(clipboard.get(Text), "");

  clipboard.add(Text, kTestString1);
  QVERIFY(clipboard.has(Text));
  QCOMPARE(clipboard.get(Text), kTestString1);

  std::string actual = clipboard.marshall();
  // string contains other data, but 8th char should be kText.
  QCOMPARE(static_cast<char>(Text), actual.at(7));
  QCOMPARE((int)actual[11], kTestString1.length());

  // // marshall closes the clipboard
  QVERIFY(clipboard.open(0));
  QVERIFY(clipboard.empty());

  clipboard.add(Text, kTestString2);
  QCOMPARE(clipboard.get(Text), kTestString2);
  clipboard.close();
}

void ClipboardTests::longerText()
{
  std::string text;
  text.append("Deskflow is Free and Open Source Software that lets you ");
  text.append("easily share your mouse and keyboard between multiple ");
  text.append("computers, where each computer has it's own display. No ");
  text.append("special hardware is required, all you need is a local area ");
  text.append("network. Deskflow is supported on Windows, Mac OS X and Linux.");

  Clipboard clipboard;
  clipboard.open(0);
  clipboard.add(IClipboard::Format::Text, text);
  clipboard.close();

  std::string actual = clipboard.marshall();

  // 4 asserts here, but that's ok because we're really just asserting 1
  // thing. the 32-bit size value is split into 4 chars. if the size is 287
  // (31 more than the 8-bit max size), the last char "rolls over" to 31
  // (this is caused by a bit-wise & on 0xff and 8-bit truncation). each
  // char before the last stores a bit-shifted version of the number, each
  // 1 more power than the last, which is done by bit-shifting [0] by 24,
  // [1] by 16, [2] by 8 ([3] is not bit-shifted).
  qInfo() << actual;
  QCOMPARE(actual[8], 0);   // 287 >> 24 = 287 / (256^3) = 0
  QCOMPARE(actual[9], 0);   // 287 >> 16 = 287 / (256^2) = 0
  QCOMPARE(actual[10], 1);  // 287 >> 8 = 287 / (256^1) = 1(.121)
  QCOMPARE(actual[11], 31); // 287 - 256 = 31
}

void ClipboardTests::htmlText()
{
  Clipboard clipboard;
  clipboard.open(0);
  clipboard.add(IClipboard::Format::HTML, kTestString1);
  clipboard.close();

  std::string actual = clipboard.marshall();

  // string contains other data, but 8th char should be kHTML.
  QCOMPARE(static_cast<int>(IClipboard::Format::HTML), static_cast<int>(actual.at(7)));
}

void ClipboardTests::dualText()
{
  Clipboard clipboard;
  clipboard.open(0);
  clipboard.add(IClipboard::Format::Text, kTestString1);
  clipboard.add(IClipboard::Format::HTML, kTestString2);
  clipboard.close();

  std::string actual = clipboard.marshall();

  // the number of formats is stored inside the first 4 chars.
  // the writeUInt32 function right-aligns numbers in 4 chars,
  // so if you right align 2, it will be "\0\0\0\2" in a string.
  // we assert that the char at the 4th index is 2 (the number of
  // formats that we've added).
  QCOMPARE((int)actual[3], 2);
}

void ClipboardTests::marshalText()
{
  Clipboard clipboard;
  clipboard.open(0);
  clipboard.add(IClipboard::Format::Text, kTestString1);
  clipboard.close();

  std::string actual = clipboard.marshall();
  // string contains other data, but should end in the string we added.
  QCOMPARE(actual.substr(12), kTestString1);
}

void ClipboardTests::unMarshalText()
{
  Clipboard clipboard;
  std::string data;
  data += (char)0;
  data += (char)0;
  data += (char)0;
  data += (char)0; // 0 formats added
  clipboard.unmarshall(data, 0);
  clipboard.open(0);

  QVERIFY(!clipboard.has(IClipboard::Format::Text));
  clipboard.close();
}

void ClipboardTests::unMarshalLongerText()
{
  Clipboard clipboard;

  std::string text;
  text.append("Deskflow is Free and Open Source Software that lets you ");
  text.append("easily share your mouse and keyboard between multiple ");
  text.append("computers, where each computer has it's own display. No ");
  text.append("special hardware is required, all you need is a local area ");
  text.append("network. Deskflow is supported on Windows, Mac OS X and Linux.");

  std::string data;
  data += (char)0;
  data += (char)0;
  data += (char)0;
  data += (char)1; // 1 format added
  data += (char)0;
  data += (char)0;
  data += (char)0;
  data += (char)IClipboard::Format::Text;
  data += (char)0;  // 287 >> 24 = 287 / (256^3) = 0
  data += (char)0;  // 287 >> 16 = 287 / (256^2) = 0
  data += (char)1;  // 287 >> 8 = 287 / (256^1) = 1(.121)
  data += (char)31; // 287 - 256 = 31
  data += text;

  clipboard.unmarshall(data, 0);
  clipboard.open(0);
  QCOMPARE(clipboard.get(IClipboard::Format::Text), text);
  clipboard.close();
}

void ClipboardTests::unMarshalTextAndHtml()
{
  Clipboard clipboard;
  std::string data;
  data += (char)0;
  data += (char)0;
  data += (char)0;
  data += (char)2; // 2 formats added
  data += (char)0;
  data += (char)0;
  data += (char)0;
  data += (char)IClipboard::Format::Text;
  data += (char)0;
  data += (char)0;
  data += (char)0;
  data += (char)14;
  data += kTestString1;
  data += (char)0;
  data += (char)0;
  data += (char)0;
  data += (char)IClipboard::Format::HTML;
  data += (char)0;
  data += (char)0;
  data += (char)0;
  data += (char)10;
  data += kTestString2;

  clipboard.unmarshall(data, 0);
  clipboard.open(0);
  QCOMPARE(clipboard.get(IClipboard::Format::Text), kTestString1);
  QCOMPARE(clipboard.get(IClipboard::Format::HTML), kTestString2);
  clipboard.close();
}

void ClipboardTests::equalClipboards()
{
  Clipboard clipboard1;
  clipboard1.open(0);
  clipboard1.add(IClipboard::Format::Text, kTestString1);
  clipboard1.close();

  Clipboard clipboard2;
  Clipboard::copy(&clipboard2, &clipboard1);

  clipboard2.open(0);
  QCOMPARE(clipboard2.get(IClipboard::Format::Text), kTestString1);
  clipboard2.close();
}

void ClipboardTests::marshalGifAndSvg()
{
  const std::string gif("GIF89a\0\x01\x02", 9);
  const std::string svg = R"(<svg xmlns="http://www.w3.org/2000/svg"/>)";
  Clipboard source;
  source.open(0);
  source.add(IClipboard::Format::GIF, gif);
  source.add(IClipboard::Format::SVG, svg);
  source.close();

  Clipboard copy;
  copy.unmarshall(source.marshall(), 0);

  copy.open(0);
  QCOMPARE(copy.get(IClipboard::Format::GIF), gif);
  QCOMPARE(copy.get(IClipboard::Format::SVG), svg);
  copy.close();
}

void ClipboardTests::unmarshall_emptyFileList_keepsExistingClipboard()
{
  // A peer that could not read the files it offered sends a file list with a
  // zero-length payload. Unmarshalling that must not wipe the local
  // clipboard, otherwise a failed file transfer erases what the user copied.
  Clipboard clipboard;
  QVERIFY(clipboard.open(0));
  QVERIFY(clipboard.empty());
  clipboard.add(IClipboard::Format::Text, kTestString1);
  clipboard.close();

  // build a payload with one file list format and no payload bytes
  std::string payload;
  const auto writeUInt32 = [](std::string &out, uint32_t value) {
    out.push_back(static_cast<char>((value >> 24) & 0xff));
    out.push_back(static_cast<char>((value >> 16) & 0xff));
    out.push_back(static_cast<char>((value >> 8) & 0xff));
    out.push_back(static_cast<char>(value & 0xff));
  };
  writeUInt32(payload, 1);
  writeUInt32(payload, static_cast<uint32_t>(IClipboard::Format::FileList));
  writeUInt32(payload, 0);

  clipboard.unmarshall(payload, 0);

  QVERIFY(clipboard.open(0));
  QVERIFY(clipboard.has(IClipboard::Format::Text));
  QCOMPARE(clipboard.get(IClipboard::Format::Text), kTestString1);
  QVERIFY(!clipboard.has(IClipboard::Format::FileList));
}

void ClipboardTests::copy_emptyFileList_isNotCopied()
{
  // The source reports that it has a file list but cannot produce a payload
  // for it. The empty format must not be copied to the destination.
  Clipboard source;
  QVERIFY(source.open(0));
  QVERIFY(source.empty());
  source.add(IClipboard::Format::FileList, "");
  source.close();

  Clipboard destination;
  QVERIFY(destination.open(0));
  QVERIFY(destination.empty());
  destination.close();

  QVERIFY(IClipboard::copy(&destination, &source));

  QVERIFY(destination.open(0));
  QVERIFY(!destination.has(IClipboard::Format::FileList));
}

void ClipboardTests::copy_oversizedFileList_refusesWholeClipboard()
{
  // The source offers text beside a file list that is over the sharing limit.
  // Sharing the text on its own would replace the peer's clipboard with a
  // partial copy that silently lost the files, so the whole copy is refused
  // and the destination keeps what it had.
  OversizedFileClipboard source;

  Clipboard destination;
  QVERIFY(destination.open(0));
  QVERIFY(destination.empty());
  destination.add(IClipboard::Format::Text, kTestString1);
  destination.close();

  QVERIFY(!IClipboard::copy(&destination, &source));

  QVERIFY(destination.open(0));
  QVERIFY(destination.has(IClipboard::Format::Text));
  QCOMPARE(destination.get(IClipboard::Format::Text), kTestString1);
  QVERIFY(!destination.has(IClipboard::Format::FileList));
  destination.close();
}

void ClipboardTests::sourceToSend_pngAndJpeg_sendsOnlyPng()
{
  const auto available = [](IClipboard::Format format) {
    return format == IClipboard::Format::PNG || format == IClipboard::Format::JPEG;
  };

  QVERIFY(IClipboard::sourceToSend(IClipboard::Format::PNG, available) == IClipboard::Format::PNG);
  QVERIFY(!IClipboard::sourceToSend(IClipboard::Format::JPEG, available));
}

void ClipboardTests::sourceToSend_bitmapOnly_sendsBitmapAsPng()
{
  const auto available = [](IClipboard::Format format) { return format == IClipboard::Format::Bitmap; };

  QVERIFY(IClipboard::sourceToSend(IClipboard::Format::PNG, available) == IClipboard::Format::Bitmap);
  QVERIFY(!IClipboard::sourceToSend(IClipboard::Format::Bitmap, available));
}

void ClipboardTests::sourceToSend_bitmapBesideJpeg_sendsOnlyJpeg()
{
  const auto available = [](IClipboard::Format format) {
    return format == IClipboard::Format::Bitmap || format == IClipboard::Format::JPEG;
  };

  QVERIFY(IClipboard::sourceToSend(IClipboard::Format::JPEG, available) == IClipboard::Format::JPEG);
  QVERIFY(!IClipboard::sourceToSend(IClipboard::Format::PNG, available));
  QVERIFY(!IClipboard::sourceToSend(IClipboard::Format::Bitmap, available));
}

void ClipboardTests::sourceToSend_webpBesidePng_sendsOnlyPng()
{
  const auto available = [](IClipboard::Format format) {
    return format == IClipboard::Format::PNG || format == IClipboard::Format::WebP;
  };

  QVERIFY(IClipboard::sourceToSend(IClipboard::Format::PNG, available) == IClipboard::Format::PNG);
  QVERIFY(!IClipboard::sourceToSend(IClipboard::Format::WebP, available));
}

void ClipboardTests::findFormatInPayload_reportsFileList()
{
  using Presence = IClipboard::FormatPresence;

  // Text alone: the headers arrive in full, so the missing file list is known.
  Clipboard text;
  QVERIFY(text.open(0));
  QVERIFY(text.empty());
  text.add(IClipboard::Format::Text, kTestString1);
  text.close();
  const auto textPayload = text.marshall();
  QCOMPARE(IClipboard::findFormatInPayload(textPayload, IClipboard::Format::FileList), Presence::Absent);
  QCOMPARE(IClipboard::findFormatInPayload(textPayload, IClipboard::Format::Text), Presence::Present);

  // A file payload after the text.
  const std::string filePayload(64, 'f');
  Clipboard files;
  QVERIFY(files.open(0));
  QVERIFY(files.empty());
  files.add(IClipboard::Format::Text, kTestString1);
  files.add(IClipboard::Format::FileList, filePayload);
  files.close();
  const auto filesPayload = files.marshall();
  QCOMPARE(IClipboard::findFormatInPayload(filesPayload, IClipboard::Format::FileList), Presence::Present);

  // A partial payload that stops before the file header does not decide it.
  const std::string_view partial(filesPayload.data(), 8);
  QCOMPARE(IClipboard::findFormatInPayload(partial, IClipboard::Format::FileList), Presence::Unknown);
}

QTEST_MAIN(ClipboardTests)
