#pragma once

#include <string>
#include <vector>

namespace quickarc {

enum class PathSafetyStatus {
    Ok,
    EmptyPath,
    ControlChar,
    AbsoluteOrUnc,
    DevicePrefix,
    AlternateDataStream,
    TraversalSegment,
    TrailingDotOrSpace,
    ReservedDeviceName,
    EscapesDestination,
};

struct SanitizeResult {
    PathSafetyStatus status = PathSafetyStatus::Ok;
    std::wstring normalizedRelative; // Forward-slash normalized for metadata, or backslash for Windows
    std::wstring resolvedFullPath;
    std::string code; // "OK" or "ERR_PATH_TRAVERSAL"
    std::string reason;

    bool ok() const noexcept { return status == PathSafetyStatus::Ok; }
};

struct CaseCollision {
    std::wstring directory;
    std::vector<std::wstring> names;
};

class PathSanitizer {
public:
    // Validates a raw archive entry path in isolation (without joining a destination).
    static SanitizeResult ValidateRelativeEntryPath(const std::wstring& rawEntryPath);

    // Validates and resolves an archive entry path strictly inside destRoot.
    static SanitizeResult ResolveInsideDestination(const std::wstring& destRoot, const std::wstring& rawEntryPath);

    // Fast-path variant using a pre-canonicalized destRoot ending with backslash.
    static SanitizeResult ResolveInsideCanonicalDestination(const std::wstring& canonicalDestRootWithSep, const std::wstring& rawEntryPath);

    // Returns true if segment (ignoring extension) matches CON/PRN/AUX/NUL/COM1..9/LPT1..9.
    static bool IsReservedDeviceName(const std::wstring& segment);

    // Detects entries in the same directory whose names differ only by ASCII/Unicode case.
    static std::vector<CaseCollision> DetectCaseCollisions(const std::vector<std::wstring>& normalizedRelPaths);

    // Returns normalized folder name safe for creating a single destination directory.
    static std::wstring MakeSafeFolderName(const std::wstring& rawName);

    static std::wstring NormalizeSlashesToBackslash(std::wstring path);
    static std::wstring ToLowerInvariant(const std::wstring& input);
    static std::wstring CanonicalizeFullPath(const std::wstring& path);
};

} // namespace quickarc
