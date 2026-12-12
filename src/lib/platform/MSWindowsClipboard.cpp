/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-FileCopyrightText: (C) 2012 - 2016, 2026 Synergy App Ltd
 * SPDX-FileCopyrightText: (C) 2002 Chris Schoeneman
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "platform/MSWindowsClipboard.h"

#include "base/Log.h"
#include "deskflow/FileClip.h"
#include "platform/ClipboardImage.h"
#include "platform/MSWindowsClipboardBitmapConverter.h"
#include "platform/MSWindowsClipboardFacade.h"
#include "platform/MSWindowsClipboardHTMLConverter.h"
#include "platform/MSWindowsClipboardImageConverter.h"
#include "platform/MSWindowsClipboardRawConverter.h"
#include "platform/MSWindowsClipboardUTF16Converter.h"

#include <algorithm>
#include <cstring>
#include <functional>
#include <iterator>
#include <string>

#include <QByteArrayList>
#include <QString>

#include <shellapi.h>
#include <shlobj.h> // DROPFILES (CF_HDROP payload layout)
#include <ole2.h>   // OleGetClipboard
#include <oleidl.h> // IDataObject / FORMATETC / STGMEDIUM for Explorer OLE file drops

namespace {

// Diagnostic: identify the window station / desktop this reader thread runs on.
// The clipboard is scoped to a desktop; comparing this against a standalone
// process in the interactive session reveals desktop/session isolation.
static std::string currentDesktopInfo()
{
  auto objectName = [](HANDLE h) -> std::string {
    if (h == nullptr)
      return "null";
    wchar_t name[256] = {};
    DWORD needed = 0;
    if (GetUserObjectInformationW(h, UOI_NAME, name, sizeof(name), &needed) && needed > 0)
      return QString::fromWCharArray(name).toStdString();
    return "?";
  };
  return "station=" + objectName(GetProcessWindowStation()) +
         " desktop=" + objectName(GetThreadDesktop(GetCurrentThreadId()));
}

// Read a CF_HDROP handle into a list of local paths.
std::vector<std::string> readDropFiles(HANDLE handle)
{
  std::vector<std::string> paths;
  if (handle == nullptr)
    return paths;
  const auto count = DragQueryFileW(reinterpret_cast<HDROP>(handle), 0xFFFFFFFF, nullptr, 0);
  for (UINT i = 0; i < count; ++i) {
    const auto length = DragQueryFileW(reinterpret_cast<HDROP>(handle), i, nullptr, 0);
    std::wstring buffer(length + 1, L'\0');
    if (DragQueryFileW(reinterpret_cast<HDROP>(handle), i, buffer.data(), length + 1) > 0)
      paths.push_back(QString::fromWCharArray(buffer.data(), static_cast<int>(length)).toStdString());
  }
  return paths;
}

// Explorer copied files are exposed only through an OLE IDataObject; the raw
// clipboard shows just a "DataObject" format and direct EnumClipboardFormats /
// GetClipboardData(CF_HDROP) sees nothing. Worse, Explorer's IDataObject may
// answer DV_E_CLIPFORMAT to QueryGetData(CF_HDROP) even when GetData works, so
// we must not gate on QueryGetData. Instead enumerate the formats the object
// actually advertises and try each file-bearing format in turn.
static UINT registerShellFormat(const wchar_t *name)
{
  const UINT id = RegisterClipboardFormatW(name);
  LOG_DEBUG("file clip: RegisterClipboardFormat(%ls) = %u", name, id);
  return id;
}

// Convert a CIDA (CFSTR_SHELLIDLIST) into filesystem paths. aoffset[0] is the
// parent PIDL (empty = desktop); aoffset[1..n] are child PIDLs relative to it.
static std::vector<std::string> readShellIdList(HGLOBAL handle)
{
  std::vector<std::string> paths;
  if (handle == nullptr)
    return paths;
  auto *cidl = static_cast<CIDA *>(GlobalLock(handle));
  if (cidl == nullptr)
    return paths;

  LPCITEMIDLIST parent = cidl->cidl > 0 || cidl->aoffset[0] != 0
      ? reinterpret_cast<LPCITEMIDLIST>(reinterpret_cast<char *>(cidl) + cidl->aoffset[0])
      : nullptr;
  for (UINT i = 0; i < cidl->cidl; ++i) {
    LPCITEMIDLIST child = reinterpret_cast<LPCITEMIDLIST>(
        reinterpret_cast<char *>(cidl) + cidl->aoffset[i + 1]);
    LPITEMIDLIST absolute = ILCombine(parent, child);
    wchar_t path[MAX_PATH] = {};
    if (absolute != nullptr && SHGetPathFromIDListW(absolute, path)) {
      paths.push_back(QString::fromWCharArray(path).toStdString());
      ILFree(absolute);
    } else if (absolute != nullptr) {
      ILFree(absolute);
    }
  }
  GlobalUnlock(handle);
  LOG_DEBUG("file clip: CFSTR_SHELLIDLIST gave %zu path(s)", paths.size());
  return paths;
}

// Read whatever file-bearing formats the OLE clipboard actually offers.
static std::vector<std::string> readOleDropFiles()
{
  std::vector<std::string> paths;

  IDataObject *dataObject = nullptr;
  const HRESULT hr = OleGetClipboard(&dataObject);
  if (FAILED(hr) || dataObject == nullptr) {
    LOG_DEBUG("file clip: OleGetClipboard failed hr=0x%08x", static_cast<unsigned>(hr));
    return paths;
  }

  // Enumerate every format the object advertises -- this is the ground truth,
  // unlike QueryGetData with a guessed FORMATETC.
  const UINT cfShellIdList = registerShellFormat(CFSTR_SHELLIDLIST);
  bool hasHDrop = false;
  bool hasShellIdList = false;
  IEnumFORMATETC *enumerator = nullptr;
  if (SUCCEEDED(dataObject->EnumFormatEtc(DATADIR_GET, &enumerator)) && enumerator != nullptr) {
    QByteArrayList advertised;
    FORMATETC fe = {};
    while (enumerator->Next(1, &fe, nullptr) == S_OK) {
      advertised.append(QByteArray::number(static_cast<int>(fe.cfFormat)));
      if (fe.cfFormat == CF_HDROP)
        hasHDrop = true;
      if (fe.cfFormat == cfShellIdList)
        hasShellIdList = true;
      if (fe.ptd != nullptr)
        CoTaskMemFree(fe.ptd);
    }
    enumerator->Release();
    LOG_DEBUG("file clip: OLE DataObject formats=[%s] (CF_HDROP=%u shellIdList=%u)",
              advertised.join(", ").constData(), cfShellIdList, hasHDrop ? 1 : 0);
  }
  // 1) CF_HDROP -> DROPFILES
  if (hasHDrop) {
    FORMATETC formatEtc = {};
    formatEtc.cfFormat = CF_HDROP;
    formatEtc.ptd = nullptr;
    formatEtc.dwAspect = DVASPECT_CONTENT;
    formatEtc.lindex = -1;
    formatEtc.tymed = TYMED_HGLOBAL;
    STGMEDIUM medium = {};
    const HRESULT getHr = dataObject->GetData(&formatEtc, &medium);
    if (SUCCEEDED(getHr) && medium.tymed == TYMED_HGLOBAL && medium.hGlobal != nullptr) {
      paths = readDropFiles(static_cast<HANDLE>(medium.hGlobal));
      ReleaseStgMedium(&medium);
      LOG_DEBUG("file clip: OLE GetData(CF_HDROP) hr=0x%08x gave %zu path(s)",
                static_cast<unsigned>(getHr), paths.size());
    } else {
      LOG_DEBUG("file clip: OLE GetData(CF_HDROP) failed hr=0x%08x tymed=%d",
                static_cast<unsigned>(getHr), static_cast<int>(medium.tymed));
    }
  }

  // 2) CFSTR_SHELLIDLIST -> CIDA/PIDL
  if (paths.empty() && hasShellIdList) {
    FORMATETC formatEtc = {};
    formatEtc.cfFormat = cfShellIdList;
    formatEtc.ptd = nullptr;
    formatEtc.dwAspect = DVASPECT_CONTENT;
    formatEtc.lindex = -1;
    formatEtc.tymed = TYMED_HGLOBAL;
    STGMEDIUM medium = {};
    const HRESULT getHr = dataObject->GetData(&formatEtc, &medium);
    if (SUCCEEDED(getHr) && medium.tymed == TYMED_HGLOBAL && medium.hGlobal != nullptr) {
      paths = readShellIdList(static_cast<HGLOBAL>(medium.hGlobal));
      ReleaseStgMedium(&medium);
    } else {
      LOG_DEBUG("file clip: OLE GetData(SHELLIDLIST) failed hr=0x%08x", static_cast<unsigned>(getHr));
    }
  }

  dataObject->Release();
  return paths;
}

// Non-rejecting gate: true if the OLE clipboard advertises any file-bearing
// format. Enumerate formats only (no GetData) so the delayed-rendered data is
// left intact for the subsequent get(). We deliberately avoid
// QueryGetData(CF_HDROP) here -- Explorer often returns DV_E_CLIPFORMAT to
// that query while GetData still succeeds.
static bool oleHasDropFiles()
{
  IDataObject *dataObject = nullptr;
  const HRESULT hr = OleGetClipboard(&dataObject);
  if (FAILED(hr) || dataObject == nullptr) {
    LOG_DEBUG("file clip: oleHasDropFiles OleGetClipboard failed hr=0x%08x", static_cast<unsigned>(hr));
    return false;
  }

  const UINT cfShellIdList = RegisterClipboardFormatW(CFSTR_SHELLIDLIST);
  bool hasFileFormat = false;
  IEnumFORMATETC *enumerator = nullptr;
  if (SUCCEEDED(dataObject->EnumFormatEtc(DATADIR_GET, &enumerator)) && enumerator != nullptr) {
    QByteArrayList advertised;
    FORMATETC fe = {};
    while (enumerator->Next(1, &fe, nullptr) == S_OK) {
      advertised.append(QByteArray::number(static_cast<int>(fe.cfFormat)));
      if (fe.cfFormat == CF_HDROP || fe.cfFormat == cfShellIdList)
        hasFileFormat = true;
      if (fe.ptd != nullptr)
        CoTaskMemFree(fe.ptd);
    }
    enumerator->Release();
    LOG_DEBUG("file clip: oleHasDropFiles formats=[%s] hdrop=%u shellIdList=%u hasFile=%d",
              advertised.join(", ").constData(), CF_HDROP, cfShellIdList, hasFileFormat ? 1 : 0);
  }
  dataObject->Release();
  return hasFileFormat;
}

// IClipboard::copy() opens the source clipboard before it calls has()/get().
// OleGetClipboard() (and the IDataObject it returns) internally opens the
// clipboard again; doing so while this thread already holds it open fails
// with CLIPBRD_E_CANT_OPEN (0x800401d0). Release the clipboard around OLE
// access, then re-acquire it so the surrounding copy() logic stays valid.
static void releaseClipboardForOle()
{
  CloseClipboard();
}

static bool reacquireClipboardAfterOle(HWND window)
{
  for (int i = 0; i < 20; ++i) {
    if (OpenClipboard(window))
      return true;
    Sleep(25);
  }
  LOG_WARN("file clip: failed to re-open clipboard after OLE access: %d", GetLastError());
  return false;
}

// Build a CF_HDROP handle from local paths. Caller owns the GlobalAlloc.
HANDLE makeDropFiles(const std::vector<std::string> &paths)
{
  if (paths.empty())
    return nullptr;

  std::wstring payload;
  for (const auto &path : paths)
    payload += QString::fromStdString(path).toStdWString() + L'\0';
  payload += L'\0';

  const SIZE_T bytes = sizeof(DROPFILES) + payload.size() * sizeof(wchar_t);
  HGLOBAL handle = GlobalAlloc(GMEM_MOVEABLE | GMEM_DDESHARE, bytes);
  if (handle == nullptr)
    return nullptr;
  auto *drop = static_cast<DROPFILES *>(GlobalLock(handle));
  if (drop == nullptr) {
    GlobalFree(handle);
    return nullptr;
  }
  ZeroMemory(drop, bytes);
  drop->pFiles = sizeof(DROPFILES);
  drop->fWide = TRUE;
  std::memcpy(reinterpret_cast<char *>(drop) + sizeof(DROPFILES), payload.data(), payload.size() * sizeof(wchar_t));
  GlobalUnlock(handle);
  return handle;
}

// Explorer uses Shell IDList Array (not just CF_HDROP) to keep pasted items
// selected. Without it a paste from another app copies the files but leaves
// no selection, unlike a native Explorer copy/paste.
HANDLE makeShellIdList(const std::vector<std::string> &paths)
{
  if (paths.empty())
    return nullptr;

  std::vector<ITEMIDLIST *> pidls;
  pidls.reserve(paths.size());
  for (const auto &path : paths) {
    const auto wide = QString::fromUtf8(path.c_str(), static_cast<int>(path.size())).toStdWString();
    ITEMIDLIST *pidl = ILCreateFromPathW(wide.c_str());
    if (pidl == nullptr) {
      for (auto *created : pidls)
        ILFree(created);
      return nullptr;
    }
    pidls.push_back(pidl);
  }

  constexpr UINT kEmptyPidlSize = sizeof(USHORT);
  const UINT headerSize = sizeof(UINT) + static_cast<UINT>(pidls.size() + 1) * sizeof(UINT);
  UINT total = headerSize + kEmptyPidlSize;
  for (const auto *pidl : pidls)
    total += ILGetSize(pidl);

  HGLOBAL handle = GlobalAlloc(GMEM_MOVEABLE | GMEM_DDESHARE, total);
  if (handle == nullptr) {
    for (auto *pidl : pidls)
      ILFree(pidl);
    return nullptr;
  }

  auto *cidl = static_cast<CIDA *>(GlobalLock(handle));
  if (cidl == nullptr) {
    GlobalFree(handle);
    for (auto *pidl : pidls)
      ILFree(pidl);
    return nullptr;
  }
  ZeroMemory(cidl, total);
  auto *base = reinterpret_cast<char *>(cidl);
  cidl->cidl = static_cast<UINT>(pidls.size());

  UINT offset = headerSize;
  cidl->aoffset[0] = offset; // parent: empty desktop pidl
  const USHORT emptyPidl = 0;
  std::memcpy(base + offset, &emptyPidl, sizeof(emptyPidl));
  offset += kEmptyPidlSize;

  for (size_t i = 0; i < pidls.size(); ++i) {
    cidl->aoffset[i + 1] = offset;
    const UINT size = ILGetSize(pidls[i]);
    std::memcpy(base + offset, pidls[i], size);
    offset += size;
    ILFree(pidls[i]);
  }
  GlobalUnlock(handle);
  return handle;
}

UINT shellIdListFormat()
{
  static const UINT format = RegisterClipboardFormatW(L"Shell IDList Array");
  return format;
}

} // namespace

//
// MSWindowsClipboard
//

UINT MSWindowsClipboard::s_ownershipFormat = 0;

MSWindowsClipboard::MSWindowsClipboard(HWND window)
    : m_window(window),
      m_time(0),
      m_facade(new MSWindowsClipboardFacade()),
      m_deleteFacade(true)
{
  // add converters, most desired first
  m_converters.push_back(new MSWindowsClipboardUTF16Converter);

  // apps look for image files under the standard names, and qt apps under the mime type
  m_converters.push_back(new MSWindowsClipboardRawConverter(L"PNG", IClipboard::Format::PNG));
  m_converters.push_back(new MSWindowsClipboardRawConverter(L"image/png", IClipboard::Format::PNG));
  m_converters.push_back(new MSWindowsClipboardRawConverter(L"JFIF", IClipboard::Format::JPEG));
  m_converters.push_back(new MSWindowsClipboardRawConverter(L"image/jpeg", IClipboard::Format::JPEG));
  m_converters.push_back(new MSWindowsClipboardRawConverter(L"image/webp", IClipboard::Format::WebP));
  m_converters.push_back(new MSWindowsClipboardRawConverter(CF_TIFF, IClipboard::Format::TIFF));
  m_converters.push_back(new MSWindowsClipboardRawConverter(L"image/tiff", IClipboard::Format::TIFF));
  m_converters.push_back(new MSWindowsClipboardRawConverter(L"GIF", IClipboard::Format::GIF));
  m_converters.push_back(new MSWindowsClipboardRawConverter(L"image/gif", IClipboard::Format::GIF));
  m_converters.push_back(new MSWindowsClipboardRawConverter(L"image/svg+xml", IClipboard::Format::SVG));

  // raw pixels: the bitmap is written for apps that only paste bitmaps, and all of these are read to send as png
  m_converters.push_back(new MSWindowsClipboardBitmapConverter);
  m_converters.push_back(new MSWindowsClipboardImageConverter(L"image/bmp", "BMP"));

  m_converters.push_back(new MSWindowsClipboardHTMLConverter);
  m_converters.push_back(new MSWindowsClipboardRawConverter(L"Rich Text Format", IClipboard::Format::RTF));
  m_converters.push_back(new MSWindowsClipboardRawConverter(L"text/rtf", IClipboard::Format::RTF));
}

MSWindowsClipboard::~MSWindowsClipboard()
{
  clearConverters();

  // dependency injection causes confusion over ownership, so we need
  // logic to decide whether or not we delete the facade. there must
  // be a more elegant way of doing this.
  if (m_deleteFacade)
    delete m_facade;
}

void MSWindowsClipboard::setFacade(IMSWindowsClipboardFacade &facade)
{
  delete m_facade;
  m_facade = &facade;
  m_deleteFacade = false;
}

bool MSWindowsClipboard::emptyUnowned()
{
  LOG_DEBUG("empty clipboard");

  // empty the clipboard (and take ownership)
  if (!EmptyClipboard()) {
    // unable to cause this in integ tests, but this error has never
    // actually been reported by users.
    LOG_WARN("failed to grab clipboard");
    return false;
  }

  return true;
}

bool MSWindowsClipboard::empty()
{
  if (!emptyUnowned()) {
    return false;
  }

  // mark clipboard as being owned by deskflow
  HGLOBAL data = GlobalAlloc(GMEM_MOVEABLE | GMEM_DDESHARE, 1);
  if (nullptr == SetClipboardData(getOwnershipFormat(), data)) {
    LOG_WARN("failed to set clipboard data");
    GlobalFree(data);
    return false;
  }

  return true;
}

void MSWindowsClipboard::add(Format format, const std::string &data)
{
  if (format == IClipboard::Format::FileList) {
    const auto paths = deskflow::fileclip::stage(data);
    HANDLE handle = makeDropFiles(paths);
    if (handle != nullptr)
      m_facade->write(handle, CF_HDROP);
    HANDLE shellIdList = makeShellIdList(paths);
    if (shellIdList != nullptr)
      m_facade->write(shellIdList, shellIdListFormat());
    return;
  }

  // exit early if there is no data to prevent spurious "failed to convert clipboard data" errors
  if (data.empty()) {
    LOG_DEBUG("not adding 0 bytes to clipboard format: %d", format);
    return;
  }

  // apps look for a file under different names, so it goes under all of them
  const bool writeEveryConverter = isFile(format);
  bool isSucceeded = false;
  for (auto *converter : m_converters) {
    if (converter->getFormat() == format && (!isSucceeded || writeEveryConverter)) {
      HANDLE win32Data = converter->fromIClipboard(data);
      if (win32Data != nullptr) {
        const auto size = formatSize(data.size());
        LOG_DEBUG("adding to clipboard, format: %d, size: %s", format, size.constData());
        m_facade->write(win32Data, converter->getWin32Format());
        isSucceeded = true;
      } else {
        LOG_DEBUG("failed to convert clipboard data to platform format");
      }
    }
  }

  if (!isSucceeded) {
    LOG_DEBUG("missed clipboard data convert for format: %d", format);
  }

  // paint and office only paste bitmaps
  const auto *imageFormat = deskflow::ClipboardImage::qtFormat(format);
  if (isSucceeded && imageFormat != nullptr && !IsClipboardFormatAvailable(CF_DIB)) {
    const auto dib = deskflow::ClipboardImage::imageToDib(QByteArray::fromStdString(data), imageFormat);
    if (!dib.isEmpty())
      add(Format::Bitmap, dib.toStdString());
  }
}

bool MSWindowsClipboard::open(Time time) const
{
  LOG_DEBUG("open clipboard");

  // The clipboard is a global mutex on Windows. Explorer holds it while
  // rendering a file copy, which can take far longer than a few milliseconds.
  // A too-short retry window makes grab() see an empty clipboard and send a
  // 4-byte no-format payload that wipes the peer's clipboard.
  static const int kMaxRetries = 20;
  static const int kRetryDelayMs = 25;

  for (int i = 0; i < kMaxRetries; ++i) {
    if (OpenClipboard(m_window)) {
      std::scoped_lock lock{m_mutex};
      m_time = time;
      return true;
    }

    if (i < kMaxRetries - 1) {
      LOG_DEBUG("failed to open clipboard (attempt %d/%d, error=%d), retrying", i + 1, kMaxRetries, GetLastError());
      Sleep(kRetryDelayMs);
    }
  }

  LOG_WARN("failed to open clipboard after %d attempts: %d", kMaxRetries, GetLastError());
  return false;
}

void MSWindowsClipboard::close() const
{
  LOG_DEBUG("close clipboard");
  CloseClipboard();
}

IClipboard::Time MSWindowsClipboard::getTime() const
{
  std::scoped_lock lock{m_mutex};
  return m_time;
}

bool MSWindowsClipboard::has(Format format) const
{
  if (format == IClipboard::Format::FileList) {
    // Full diagnostic: enumerate exactly what THIS reader thread sees on the
    // clipboard, to compare against a standalone process in the same session.
    QByteArrayList seen;
    UINT fmt = 0;
    while ((fmt = EnumClipboardFormats(fmt)) != 0) {
      wchar_t name[256];
      const int len = GetClipboardFormatNameW(fmt, name, static_cast<int>(std::size(name)));
      seen.append(len > 0 ? QString::fromWCharArray(name, len).toUtf8() : QByteArray::number(fmt));
    }

    // Capture all diagnostics while copy() still holds the clipboard open.
    // A failed OleGetClipboard() may close it as a side effect, which would
    // make CountClipboardFormats()/sequence reads misleading afterwards.
    const int formatCount = CountClipboardFormats();
    const UINT sequence = GetClipboardSequenceNumber();
    const bool rawAvailable = IsClipboardFormatAvailable(CF_HDROP) != FALSE;
    bool available = rawAvailable;
    if (!available) {
      // Explorer exposes copied files only through an OLE data object. The
      // clipboard is currently held open by copy(); OleGetClipboard() cannot
      // re-open it on the same thread, so release it around the OLE query.
      releaseClipboardForOle();
      available = oleHasDropFiles();
      reacquireClipboardAfterOle(m_window);
    }
    LOG_DEBUG("file clip: CF_HDROP raw=%d ole=%d available=%d, formats=%d, seq=%u, %s, seen=[%s]",
              rawAvailable ? 1 : 0, available && !rawAvailable ? 1 : 0, available ? 1 : 0,
              formatCount, sequence, currentDesktopInfo().c_str(), seen.join(", ").constData());
    return available;
  }
  return sourceToSend(format, std::bind_front(&MSWindowsClipboard::isAvailable, this)).has_value();
}

std::string MSWindowsClipboard::get(Format format) const
{
  if (format == IClipboard::Format::FileList) {
    HANDLE handle = GetClipboardData(CF_HDROP);
    auto paths = readDropFiles(handle);
    if (paths.empty()) {
      // Explorer's OLE clipboard: CF_HDROP comes from IDataObject. Release
      // the clipboard held open by copy() so OleGetClipboard() can open it.
      releaseClipboardForOle();
      paths = readOleDropFiles();
      reacquireClipboardAfterOle(m_window);
    }
    if (paths.empty()) {
      LOG_INFO("file clip: no paths read from CF_HDROP or OLE (handle=%p, formats=%d)",
               handle, CountClipboardFormats());
      return {};
    }
    LOG_INFO("file clip: read %zu path(s), packing", paths.size());
    return deskflow::fileclip::pack(paths);
  }
  const auto source = sourceToSend(format, std::bind_front(&MSWindowsClipboard::isAvailable, this));
  std::string data;
  if (source == Format::Bitmap) {
    data = deskflow::ClipboardImage::dibToImage(QByteArray::fromStdString(read(Format::Bitmap)), "PNG").toStdString();
  } else if (source) {
    data = read(*source);
  } else {
    LOG_WARN("clipboard has nothing to send for format: %d", format);
  }
  return data;
}

bool MSWindowsClipboard::isAvailable(Format format) const
{
  for (ConverterList::const_iterator index = m_converters.begin(); index != m_converters.end(); ++index) {
    IMSWindowsClipboardConverter *converter = *index;
    if (converter->getFormat() == format) {
      if (IsClipboardFormatAvailable(converter->getWin32Format())) {
        return true;
      }
    }
  }
  return false;
}

std::string MSWindowsClipboard::read(Format format) const
{
  // an image file can be under several names, so use the first one on the clipboard
  IMSWindowsClipboardConverter *converter = nullptr;
  for (ConverterList::const_iterator index = m_converters.begin(); index != m_converters.end(); ++index) {

    converter = *index;
    if (converter->getFormat() == format && IsClipboardFormatAvailable(converter->getWin32Format())) {
      break;
    }
    converter = nullptr;
  }

  // if no converter then we don't recognize any formats
  if (converter == nullptr) {
    LOG_WARN("no converter for format %d", format);
    return std::string();
  }

  // get a handle to the clipboard data
  HANDLE win32Data = GetClipboardData(converter->getWin32Format());
  if (win32Data == nullptr) {
    // nb: can't cause this using integ tests; this is only caused when
    // the selected converter returns an invalid format -- which you
    // cannot cause using public functions.
    return std::string();
  }

  // convert
  return converter->toIClipboard(win32Data);
}

void MSWindowsClipboard::logUnreadableFormats() const
{
  const bool readable = std::ranges::any_of(m_converters, [](const IMSWindowsClipboardConverter *converter) {
    return IsClipboardFormatAvailable(converter->getWin32Format()) != 0;
  });
  if (readable || CountClipboardFormats() == 0) {
    return;
  }

  QByteArrayList formats;
  if (open(0)) {
    UINT format = 0;
    while ((format = EnumClipboardFormats(format)) != 0) {
      wchar_t name[256];
      const int length = GetClipboardFormatNameW(format, name, static_cast<int>(std::size(name)));
      formats.append(length > 0 ? QString::fromWCharArray(name, length).toUtf8() : QByteArray::number(format));
    }
    close();
  }
  LOG_DEBUG("clipboard has no format we can read, formats: %s", formats.join(", ").constData());
}

void MSWindowsClipboard::clearConverters()
{
  for (ConverterList::iterator index = m_converters.begin(); index != m_converters.end(); ++index) {
    delete *index;
  }
  m_converters.clear();
}

bool MSWindowsClipboard::isOwnedByDeskflow()
{
  // create ownership format if we haven't yet
  if (s_ownershipFormat == 0) {
    s_ownershipFormat = RegisterClipboardFormat(TEXT("Deskflow Ownership"));
  }
  return (IsClipboardFormatAvailable(getOwnershipFormat()) != 0);
}

UINT MSWindowsClipboard::getOwnershipFormat()
{
  // create ownership format if we haven't yet
  if (s_ownershipFormat == 0) {
    s_ownershipFormat = RegisterClipboardFormat(TEXT("Deskflow Ownership"));
  }

  // return the format
  return s_ownershipFormat;
}
