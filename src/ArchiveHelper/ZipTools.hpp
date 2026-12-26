#pragma once

#include "IArchiveEngine.hpp"

#include <atomic>
#include <string>

namespace quickarc {

class ZipTools {
public:
    // Reads archive comment from the trailing ZIP EOCD (UTF-8 with CP_ACP fallback).
    static std::wstring ReadZipComment(const std::wstring& zipPath);

    // Replaces ZIP EOCD comment atomically (.bak swap) while preserving MOTW.
    static SetCommentResult SetZipComment(const std::wstring& zipPath, const std::wstring& comment);

    // Scans a damaged or truncated ZIP for intact Local File Headers, filters unsafe paths,
    // validates Store CRC-32, and rebuilds a clean Central Directory + EOCD.
    static RepairZipResult RepairZip(
        const std::wstring& sourcePath,
        const std::wstring& outputPath,
        ProgressCallback progress,
        std::atomic_bool& cancelFlag);

    // Builds a standalone self-extracting .exe from a non-encrypted Store/Deflate ZIP (< 4 GiB)
    // with patched Central Directory / EOCD offsets so the .exe remains a valid standard ZIP.
    static SfxCreateResult CreateSfxFromZip(const SfxCreateRequest& req);
};

} // namespace quickarc
