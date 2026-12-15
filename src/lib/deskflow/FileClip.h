/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include "deskflow/FileDrag.h"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace deskflow::fileclip {
//! Payload carried by the clipboard's FileList format.
/*!
The bytes are self-describing so a peer can validate them before touching the
disk. Layout (all integers big-endian):

    [4B] magic = "DFLP"
    [4B] version = 1
    [4B] manifest size
    [N B]  manifest (deskflow::filedrag::Manifest::serialize())
    [4B]  file count
    per file, in manifest order (only File entries carry data):
        [8B]  data size
        [32B] SHA-256 of the data
        [M B] data

Folders and symlinks are described in the manifest but carry no data blocks.
*/

inline constexpr char kMagic[4] = {'D', 'F', 'L', 'P'};
inline constexpr uint32_t kVersion = 1;

//! Largest payload, in bytes, that may be shared through the file clipboard.
//! Zero means no limit. The server and the client set this from the
//! negotiated clipboard sharing size, so the platform layer can refuse an
//! oversized file list before reading it into memory.
void setMaxPayloadSize(uint64_t bytes);
uint64_t maxPayloadSize();

//! Build a payload from a set of local paths. Returns an empty string if the
//! paths are invalid or a file cannot be read. \p sourcePaths receives the
//! local path of each manifest entry, mirroring filedrag::buildManifest().
std::string pack(const std::vector<std::string> &paths);

//! Measure the total size of the files at \p paths without reading any of
//! their content. Returns 0 when the paths hold nothing usable. This only
//! stats the files, so it is cheap even for very large payloads and can be
//! used to refuse an oversized payload before reading it into memory.
uint64_t measure(const std::vector<std::string> &paths);

//! Decode a payload into a manifest blob and per-file data. Returns nullopt on
//! any structural error, bad hash or truncation. The returned manifest bytes
//! can be handed to filedrag::Manifest::parse(); \p files is indexed in the
//! same order as the manifest's File entries.
struct Unpacked
{
  std::string manifest;
  std::vector<std::string> files;
  //! Manifest entry index of each element in \p files (File entries only),
  //! in the same order FileReader emits them.
  std::vector<uint32_t> fileEntryIndices;
};

std::optional<Unpacked> unpack(const std::string &payload);

//! Compute the SHA-256 digest of \p data, returned as 32 raw bytes.
std::string sha256(const std::string &data);

//! Directory where received files are staged, e.g. ~/Downloads/Deskflow.
std::string stagingDirectory();

//! Decode \p payload, verify hashes and write all files under a fresh
//! subdirectory of stagingDirectory(). Returns the paths of the top-level
//! items on success. On any failure nothing is left behind and an empty list
//! is returned. This is shared by the platform clipboard implementations.
std::vector<std::string> stage(const std::string &payload, const std::string &stagingRoot = {});

} // namespace deskflow::fileclip
