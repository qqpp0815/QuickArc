#include "PathSanitizer.hpp"

#include <windows.h>
#include <algorithm>
#include <cwctype>
#include <map>
#include <set>

namespace quickarc {
namespace {

SanitizeResult Fail(PathSafetyStatus status, const char* reason) {
    SanitizeResult r;
    r.status = status;
    r.code = "ERR_PATH_TRAVERSAL";
    r.reason = reason;
    return r;
}

std::vector<std::wstring> SplitSegments(const std::wstring& path) {
    std::vector<std::wstring> parts;
    std::wstring cur;
    for (wchar_t ch : path) {
        if (ch == L'/' || ch == L'\\') {
            if (!cur.empty()) {
                parts.push_back(cur);
                cur.clear();
            }
        } else {
            cur.push_back(ch);
        }
    }
    if (!cur.empty()) {
        parts.push_back(cur);
    }
    return parts;
}

std::wstring TrimTrailingSeparators(std::wstring path) {
    while (path.size() > 3 && (path.back() == L'\\' || path.back() == L'/')) {
        path.pop_back();
    }
    // Also trim for non-drive-root paths like "\\server\share\"
    if (path.size() == 1 && (path[0] == L'\\' || path[0] == L'/')) {
        return path;
    }
    return path;
}

bool StartsWithCaseInsensitive(const std::wstring& text, const std::wstring& prefix) {
    if (text.size() < prefix.size()) return false;
    return CompareStringOrdinal(
        text.c_str(), static_cast<int>(prefix.size()),
        prefix.c_str(), static_cast<int>(prefix.size()),
        TRUE) == CSTR_EQUAL;
}

} // namespace

std::wstring PathSanitizer::ToLowerInvariant(const std::wstring& input) {
    if (input.empty()) return {};
    std::wstring out(input.size(), L'\0');
    int written = LCMapStringEx(
        LOCALE_NAME_INVARIANT,
        LCMAP_LOWERCASE,
        input.c_str(), static_cast<int>(input.size()),
        out.data(), static_cast<int>(out.size()),
        nullptr, nullptr, 0);
    if (written <= 0) {
        std::transform(input.begin(), input.end(), out.begin(),
            [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
        return out;
    }
    out.resize(static_cast<size_t>(written));
    return out;
}

std::wstring PathSanitizer::NormalizeSlashesToBackslash(std::wstring path) {
    for (auto& ch : path) {
        if (ch == L'/') ch = L'\\';
    }
    return path;
}

bool PathSanitizer::IsReservedDeviceName(const std::wstring& segment) {
    if (segment.empty()) return false;
    std::wstring base = segment;
    size_t dotPos = base.find(L'.');
    if (dotPos != std::wstring::npos) {
        base = base.substr(0, dotPos);
    }
    while (!base.empty() && base.back() == L' ') {
        base.pop_back();
    }
    std::wstring lower = ToLowerInvariant(base);
    static const std::set<std::wstring> kReserved = {
        L"con", L"prn", L"aux", L"nul",
        L"com1", L"com2", L"com3", L"com4", L"com5", L"com6", L"com7", L"com8", L"com9",
        L"lpt1", L"lpt2", L"lpt3", L"lpt4", L"lpt5", L"lpt6", L"lpt7", L"lpt8", L"lpt9"
    };
    return kReserved.count(lower) > 0;
}

std::wstring PathSanitizer::CanonicalizeFullPath(const std::wstring& path) {
    if (path.empty()) return {};
    DWORD needed = GetFullPathNameW(path.c_str(), 0, nullptr, nullptr);
    if (needed == 0) return {};
    std::wstring buf(needed, L'\0');
    DWORD written = GetFullPathNameW(path.c_str(), needed, buf.data(), nullptr);
    if (written == 0) return {};
    buf.resize(written);
    return NormalizeSlashesToBackslash(buf);
}

SanitizeResult PathSanitizer::ValidateRelativeEntryPath(const std::wstring& rawEntryPath) {
    if (rawEntryPath.empty()) {
        return Fail(PathSafetyStatus::EmptyPath, "Entry path is empty.");
    }

    for (wchar_t ch : rawEntryPath) {
        if (static_cast<unsigned int>(ch) < 0x20u) {
            return Fail(PathSafetyStatus::ControlChar, "Entry path contains control characters.");
        }
    }

    // Device prefixes like \\?\ or \\.\ (or //?/ or //./)
    if (rawEntryPath.size() >= 4) {
        wchar_t c0 = rawEntryPath[0];
        wchar_t c1 = rawEntryPath[1];
        wchar_t c2 = rawEntryPath[2];
        wchar_t c3 = rawEntryPath[3];
        bool sep01 = (c0 == L'\\' || c0 == L'/') && (c1 == L'\\' || c1 == L'/');
        bool sep3 = (c3 == L'\\' || c3 == L'/');
        if (sep01 && (c2 == L'?' || c2 == L'.') && sep3) {
            return Fail(PathSafetyStatus::DevicePrefix, "Entry path uses a Windows device prefix.");
        }
    }

    // Leading slash/backslash (absolute or UNC)
    if (rawEntryPath[0] == L'\\' || rawEntryPath[0] == L'/') {
        return Fail(PathSafetyStatus::AbsoluteOrUnc, "Entry path is rooted or UNC.");
    }

    // Drive letter or Alternate Data Stream colon (ANY colon is blocked)
    if (rawEntryPath.find(L':') != std::wstring::npos) {
        if (rawEntryPath.size() >= 2 && std::iswalpha(rawEntryPath[0]) && rawEntryPath[1] == L':') {
            return Fail(PathSafetyStatus::AbsoluteOrUnc, "Entry path contains a drive letter.");
        }
        return Fail(PathSafetyStatus::AlternateDataStream, "Entry path contains an NTFS ADS colon.");
    }

    // Split preserving awareness of segments; reject trailing slash only as directory marker.
    std::wstring trimmed = rawEntryPath;
    while (!trimmed.empty() && (trimmed.back() == L'/' || trimmed.back() == L'\\')) {
        trimmed.pop_back();
    }
    if (trimmed.empty()) {
        return Fail(PathSafetyStatus::EmptyPath, "Entry path resolves to empty.");
    }

    auto segments = SplitSegments(trimmed);
    if (segments.empty()) {
        return Fail(PathSafetyStatus::EmptyPath, "Entry path has no valid segments.");
    }

    std::wstring normalized;
    for (size_t i = 0; i < segments.size(); ++i) {
        const auto& seg = segments[i];
        if (seg == L"..") {
            return Fail(PathSafetyStatus::TraversalSegment, "Entry path contains traversal segment.");
        }
        // Standard bsdtar/GNU tar/Python tarfile emit '.' or './foo/bar' root-relative prefixes.
        if (seg == L".") {
            continue;
        }
        if (seg.back() == L'.' || seg.back() == L' ') {
            return Fail(PathSafetyStatus::TrailingDotOrSpace, "Entry path segment ends with dot or space.");
        }
        if (IsReservedDeviceName(seg)) {
            return Fail(PathSafetyStatus::ReservedDeviceName, "Entry path uses a Windows reserved device name.");
        }
        if (!normalized.empty()) normalized.push_back(L'\\');
        normalized += seg;
    }

    SanitizeResult ok;
    ok.status = PathSafetyStatus::Ok;
    ok.normalizedRelative = std::move(normalized); // Empty means harmless root-directory marker '.' / './'
    ok.code = "OK";
    return ok;
}

SanitizeResult PathSanitizer::ResolveInsideCanonicalDestination(
    const std::wstring& canonicalDestRootWithSep,
    const std::wstring& rawEntryPath) {
    auto rel = ValidateRelativeEntryPath(rawEntryPath);
    if (!rel.ok()) {
        return rel;
    }

    if (canonicalDestRootWithSep.empty()) {
        return Fail(PathSafetyStatus::EscapesDestination, "Destination root cannot be canonicalized.");
    }

    if (rel.normalizedRelative.empty()) {
        // Harmless archive root marker (e.g. '.' or './' from tar -C dir .)
        std::wstring rootNoSep = canonicalDestRootWithSep;
        while (rootNoSep.size() > 3 && rootNoSep.back() == L'\\') rootNoSep.pop_back();
        rel.resolvedFullPath = std::move(rootNoSep);
        return rel;
    }

    std::wstring joined = canonicalDestRootWithSep + rel.normalizedRelative;
    std::wstring canonTarget = CanonicalizeFullPath(joined);
    if (canonTarget.empty()) {
        return Fail(PathSafetyStatus::EscapesDestination, "Resolved target path cannot be canonicalized.");
    }

    if (!StartsWithCaseInsensitive(canonTarget, canonicalDestRootWithSep)) {
        return Fail(PathSafetyStatus::EscapesDestination, "Resolved path escapes destination directory.");
    }

    rel.resolvedFullPath = std::move(canonTarget);
    return rel;
}

SanitizeResult PathSanitizer::ResolveInsideDestination(
    const std::wstring& destRoot,
    const std::wstring& rawEntryPath) {
    std::wstring canonRoot = CanonicalizeFullPath(destRoot);
    if (canonRoot.empty()) {
        return Fail(PathSafetyStatus::EscapesDestination, "Destination root cannot be canonicalized.");
    }
    canonRoot = TrimTrailingSeparators(canonRoot);

    std::wstring rootWithSep = canonRoot;
    if (!rootWithSep.empty() && rootWithSep.back() != L'\\') {
        rootWithSep.push_back(L'\\');
    }
    return ResolveInsideCanonicalDestination(rootWithSep, rawEntryPath);
}

std::vector<CaseCollision> PathSanitizer::DetectCaseCollisions(
    const std::vector<std::wstring>& normalizedRelPaths) {
    // key: (lowercase parent dir, lowercase basename) -> set of distinct actual basenames
    std::map<std::pair<std::wstring, std::wstring>, std::pair<std::wstring, std::set<std::wstring>>> table;
    for (const auto& p : normalizedRelPaths) {
        std::wstring norm = NormalizeSlashesToBackslash(p);
        while (!norm.empty() && norm.back() == L'\\') norm.pop_back();
        if (norm.empty()) continue;

        size_t pos = norm.rfind(L'\\');
        std::wstring dir = (pos == std::wstring::npos) ? L"" : norm.substr(0, pos);
        std::wstring name = (pos == std::wstring::npos) ? norm : norm.substr(pos + 1);

        auto key = std::make_pair(ToLowerInvariant(dir), ToLowerInvariant(name));
        auto& bucket = table[key];
        if (bucket.first.empty() && !dir.empty()) {
            bucket.first = dir;
        }
        bucket.second.insert(name);
    }

    std::vector<CaseCollision> collisions;
    for (const auto& [key, bucket] : table) {
        if (bucket.second.size() > 1) {
            CaseCollision c;
            c.directory = bucket.first;
            c.names.assign(bucket.second.begin(), bucket.second.end());
            collisions.push_back(std::move(c));
        }
    }
    return collisions;
}

std::wstring PathSanitizer::MakeSafeFolderName(const std::wstring& rawName) {
    std::wstring out;
    out.reserve(rawName.size());
    for (wchar_t ch : rawName) {
        if (ch < 0x20 || ch == L'<' || ch == L'>' || ch == L':' || ch == L'"' ||
            ch == L'/' || ch == L'\\' || ch == L'|' || ch == L'?' || ch == L'*') {
            out.push_back(L'_');
        } else {
            out.push_back(ch);
        }
    }
    while (!out.empty() && (out.back() == L'.' || out.back() == L' ')) {
        out.pop_back();
    }
    if (out.empty() || IsReservedDeviceName(out)) {
        out = L"Archive_" + (out.empty() ? L"Output" : out);
    }
    return out;
}

} // namespace quickarc
