#include "NamedPipeServer.hpp"
#include "IArchiveEngine.hpp"
#include "SecureBuffer.hpp"

#include <sddl.h>
#include <nlohmann/json.hpp>
#include <thread>
#include <vector>

using json = nlohmann::json;

namespace quickarc {
namespace {

std::string MakeError(const std::string& reqId, const std::string& code, const std::string& msg) {
    json j;
    j["requestId"] = reqId;
    j["ok"] = false;
    j["code"] = code;
    j["data"] = json::object();
    j["errorMessage"] = msg;
    return j.dump();
}

std::string MakeOk(const std::string& reqId, const json& data) {
    json j;
    j["requestId"] = reqId;
    j["ok"] = true;
    j["code"] = "OK";
    j["data"] = data;
    j["errorMessage"] = "";
    return j.dump();
}

void ExtractPasswords(const json& params, std::vector<SecureStringBuffer>& out) {
    if (params.contains("password") && params["password"].is_string()) {
        std::string p = params["password"].get<std::string>();
        if (!p.empty()) {
            SecureStringBuffer buf;
            buf.assign_utf8(p);
            out.push_back(std::move(buf));
        }
        WipeString(p);
    }
    if (params.contains("passwordCandidates") && params["passwordCandidates"].is_array()) {
        for (const auto& item : params["passwordCandidates"]) {
            if (item.is_string()) {
                std::string p = item.get<std::string>();
                if (!p.empty()) {
                    SecureStringBuffer buf;
                    buf.assign_utf8(p);
                    out.push_back(std::move(buf));
                }
                WipeString(p);
            }
        }
    }
}

struct ScopedEvent {
    HANDLE handle = nullptr;
    ScopedEvent() : handle(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {}
    ~ScopedEvent() { if (handle) CloseHandle(handle); }
    ScopedEvent(const ScopedEvent&) = delete;
    ScopedEvent& operator=(const ScopedEvent&) = delete;
};

bool ReadExactOverlapped(HANDLE pipe, void* buffer, DWORD size, HANDLE evHandle) {
    auto* dst = static_cast<BYTE*>(buffer);
    DWORD totalRead = 0;
    while (totalRead < size) {
        if (!evHandle) return false;
        ResetEvent(evHandle);
        OVERLAPPED ov{};
        ov.hEvent = evHandle;
        DWORD chunk = 0;
        BOOL ok = ReadFile(pipe, dst + totalRead, size - totalRead, &chunk, &ov);
        if (!ok) {
            DWORD err = GetLastError();
            if (err != ERROR_IO_PENDING) {
                return false;
            }
            if (!GetOverlappedResult(pipe, &ov, &chunk, TRUE)) {
                return false;
            }
        }
        if (chunk == 0) {
            return false;
        }
        totalRead += chunk;
    }
    return true;
}

bool WriteAllOverlapped(HANDLE pipe, const void* buffer, DWORD size, HANDLE evHandle) {
    const auto* src = static_cast<const BYTE*>(buffer);
    DWORD totalWritten = 0;
    while (totalWritten < size) {
        if (!evHandle) return false;
        ResetEvent(evHandle);
        OVERLAPPED ov{};
        ov.hEvent = evHandle;
        DWORD chunk = 0;
        BOOL ok = WriteFile(pipe, src + totalWritten, size - totalWritten, &chunk, &ov);
        if (!ok) {
            DWORD err = GetLastError();
            if (err != ERROR_IO_PENDING) {
                return false;
            }
            if (!GetOverlappedResult(pipe, &ov, &chunk, TRUE)) {
                return false;
            }
        }
        if (chunk == 0) {
            return false;
        }
        totalWritten += chunk;
    }
    return true;
}

bool ConnectPipeOverlapped(HANDLE pipe) {
    ScopedEvent ev;
    if (!ev.handle) return false;
    OVERLAPPED ov{};
    ov.hEvent = ev.handle;
    BOOL ok = ConnectNamedPipe(pipe, &ov);
    if (ok) return true;
    DWORD err = GetLastError();
    if (err == ERROR_PIPE_CONNECTED) return true;
    if (err == ERROR_IO_PENDING) {
        DWORD dummy = 0;
        return GetOverlappedResult(pipe, &ov, &dummy, TRUE) != FALSE;
    }
    return false;
}

} // namespace

NamedPipeServer::NamedPipeServer(std::wstring pipeName, IArchiveEngine& engine)
    : pipeName_(std::move(pipeName)),
      engine_(engine),
      readEvent_(CreateEventW(nullptr, TRUE, FALSE, nullptr)),
      writeEvent_(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {}

NamedPipeServer::~NamedPipeServer() {
    if (pipe_ != INVALID_HANDLE_VALUE) {
        CloseHandle(pipe_);
        pipe_ = INVALID_HANDLE_VALUE;
    }
    if (readEvent_) {
        CloseHandle(readEvent_);
        readEvent_ = nullptr;
    }
    if (writeEvent_) {
        CloseHandle(writeEvent_);
        writeEvent_ = nullptr;
    }
}

bool NamedPipeServer::BuildCurrentUserDacl(PSECURITY_DESCRIPTOR* outSd, std::wstring& outUserSid) {
    *outSd = nullptr;
    outUserSid.clear();

    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        return false;
    }

    DWORD len = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &len);
    std::vector<BYTE> buf(len);
    if (!GetTokenInformation(token, TokenUser, buf.data(), len, &len)) {
        CloseHandle(token);
        return false;
    }
    CloseHandle(token);

    auto* user = reinterpret_cast<TOKEN_USER*>(buf.data());
    LPWSTR sidStr = nullptr;
    if (!ConvertSidToStringSidW(user->User.Sid, &sidStr)) {
        return false;
    }
    outUserSid = sidStr;
    LocalFree(sidStr);

    // Explicit DACL: ONLY current user SID gets Generic All; no Everyone/Anonymous/Users ACE.
    std::wstring sddl = L"D:P(A;;GA;;;" + outUserSid + L")";
    return ConvertStringSecurityDescriptorToSecurityDescriptorW(
               sddl.c_str(), SDDL_REVISION_1, outSd, nullptr) != FALSE;
}

bool NamedPipeServer::ReadFrame(HANDLE pipe, std::string& outUtf8, HANDLE evHandle) {
    ScopedEvent localEv;
    HANDLE ev = evHandle ? evHandle : localEv.handle;
    uint32_t len = 0;
    if (!ReadExactOverlapped(pipe, &len, sizeof(len), ev)) {
        return false;
    }
    if (len == 0 || len > kMaxFrameBytes) {
        return false;
    }
    outUtf8.resize(len);
    return ReadExactOverlapped(pipe, outUtf8.data(), len, ev);
}

bool NamedPipeServer::WriteFrame(HANDLE pipe, const std::string& utf8, HANDLE evHandle) {
    if (utf8.size() > kMaxFrameBytes) {
        return false;
    }
    ScopedEvent localEv;
    HANDLE ev = evHandle ? evHandle : localEv.handle;
    uint32_t len = static_cast<uint32_t>(utf8.size());
    if (!WriteAllOverlapped(pipe, &len, sizeof(len), ev)) {
        return false;
    }
    return WriteAllOverlapped(pipe, utf8.data(), len, ev);
}

bool NamedPipeServer::SendJsonFrame(const std::string& jsonUtf8) {
    std::lock_guard<std::mutex> lock(writeMutex_);
    if (pipe_ == INVALID_HANDLE_VALUE) return false;
    return WriteFrame(pipe_, jsonUtf8, writeEvent_);
}

int NamedPipeServer::Run() {
    PSECURITY_DESCRIPTOR sd = nullptr;
    std::wstring userSid;
    if (!BuildCurrentUserDacl(&sd, userSid)) {
        return 2;
    }

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.lpSecurityDescriptor = sd;
    sa.bInheritHandle = FALSE;

    pipe_ = CreateNamedPipeW(
        pipeName_.c_str(),
        PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
        1,
        256 * 1024,
        256 * 1024,
        0,
        &sa);
    LocalFree(sd);

    if (pipe_ == INVALID_HANDLE_VALUE) {
        return 3;
    }

    if (!ConnectPipeOverlapped(pipe_)) {
        CloseHandle(pipe_);
        pipe_ = INVALID_HANDLE_VALUE;
        return 4;
    }

    std::vector<std::thread> workers;
    std::string raw;
    while (ReadFrame(pipe_, raw, readEvent_)) {
        std::string payload = std::move(raw);
        raw.clear();
        // Dispatch cancel synchronously so it interrupts active operations immediately.
        bool isCancel = false;
        try {
            auto j = json::parse(payload);
            if (j.value("method", "") == "cancel") {
                isCancel = true;
                HandleRequest(payload);
            }
        } catch (...) {
        }
        if (!isCancel) {
            workers.emplace_back([this, payload = std::move(payload)]() {
                HandleRequest(payload);
            });
        }
    }

    {
        std::lock_guard<std::mutex> lock(cancelMutex_);
        for (auto& [id, flag] : activeCancels_) {
            flag->store(true);
        }
    }
    for (auto& t : workers) {
        if (t.joinable()) t.join();
    }

    FlushFileBuffers(pipe_);
    DisconnectNamedPipe(pipe_);
    CloseHandle(pipe_);
    pipe_ = INVALID_HANDLE_VALUE;
    return 0;
}

void NamedPipeServer::HandleRequest(const std::string& rawJson) {
    json req;
    try {
        req = json::parse(rawJson);
    } catch (...) {
        SendJsonFrame(MakeError("", "ERR_INVALID_REQUEST", "Invalid JSON payload."));
        return;
    }

    std::string reqId = req.value("requestId", "");
    std::string method = req.value("method", "");
    json params = req.value("params", json::object());
    std::string paramsStr = params.dump();

    std::string resp;
    if (method == "probe") resp = HandleProbe(reqId, paramsStr);
    else if (method == "list") resp = HandleList(reqId, paramsStr);
    else if (method == "extract") resp = HandleExtract(reqId, paramsStr);
    else if (method == "create") resp = HandleCreate(reqId, paramsStr);
    else if (method == "update") resp = HandleUpdate(reqId, paramsStr);
    else if (method == "test") resp = HandleTest(reqId, paramsStr);
    else if (method == "set_comment") resp = HandleSetComment(reqId, paramsStr);
    else if (method == "repair_zip") resp = HandleRepairZip(reqId, paramsStr);
    else if (method == "create_sfx") resp = HandleCreateSfx(reqId, paramsStr);
    else if (method == "cancel") resp = HandleCancel(reqId, paramsStr);
    else resp = MakeError(reqId, "ERR_METHOD_UNKNOWN", "Unknown method: " + method);

    WipeString(paramsStr);
    SendJsonFrame(resp);
}

std::string NamedPipeServer::HandleProbe(const std::string& reqId, const std::string& paramsJson) {
    auto params = json::parse(paramsJson);
    std::wstring path = Utf8ToWide(params.value("archivePath", ""));
    auto r = engine_.Probe(path);
    if (!r.ok) return MakeError(reqId, r.code, r.errorMessage);
    json data = {
        {"format", r.format},
        {"isEncrypted", r.isEncrypted},
        {"isMultiVolume", r.isMultiVolume},
        {"isSolid", r.isSolid},
        {"entryCount", r.entryCount},
        {"totalUncompressedBytes", r.totalUncompressedBytes},
        {"smartLayout", r.smartLayout},
        {"suggestedFolderName", WideToUtf8(r.suggestedFolderName)},
        {"readOnlyReason", r.readOnlyReason},
        {"comment", WideToUtf8(r.comment)}
    };
    return MakeOk(reqId, data);
}

std::string NamedPipeServer::HandleList(const std::string& reqId, const std::string& paramsJson) {
    auto params = json::parse(paramsJson);
    std::wstring path = Utf8ToWide(params.value("archivePath", ""));
    std::vector<SecureStringBuffer> pwds;
    ExtractPasswords(params, pwds);
    auto r = engine_.List(path, pwds);
    if (!r.ok) return MakeError(reqId, r.code, r.errorMessage);

    json entries = json::array();
    for (const auto& e : r.entries) {
        entries.push_back({
            {"entryIndex", e.entryIndex},
            {"path", WideToUtf8(e.path)},
            {"size", e.size},
            {"packedSize", e.packedSize},
            {"crc32", e.crc32},
            {"mtimeUtc", e.mtimeUtc},
            {"isDir", e.isDir},
            {"isEncrypted", e.isEncrypted},
            {"isSymlink", e.isSymlink},
            {"safetyFlag", e.safetyFlag}
        });
    }
    json collisions = json::array();
    for (const auto& c : r.caseCollisions) {
        json names = json::array();
        for (const auto& n : c.names) names.push_back(WideToUtf8(n));
        collisions.push_back({
            {"directory", WideToUtf8(c.directory)},
            {"names", names}
        });
    }
    json data = {
        {"entries", entries},
        {"caseCollisions", collisions}
    };
    if (r.matchedPasswordIndex.has_value()) {
        data["matchedPasswordIndex"] = *r.matchedPasswordIndex;
    }
    return MakeOk(reqId, data);
}

std::string NamedPipeServer::HandleExtract(const std::string& reqId, const std::string& paramsJson) {
    auto params = json::parse(paramsJson);
    ExtractRequest req;
    req.archivePath = Utf8ToWide(params.value("archivePath", ""));
    req.destDir = Utf8ToWide(params.value("destDir", ""));
    req.mode = params.value("mode", "smart");
    req.conflictPolicy = params.value("conflictPolicy", "overwrite");
    req.inheritMotw = params.value("inheritMotw", true);
    req.sandboxMode = params.value("sandboxMode", false);
    if (params.contains("entryIndices") && params["entryIndices"].is_array()) {
        for (const auto& idx : params["entryIndices"]) {
            if (idx.is_number_unsigned()) req.entryIndices.push_back(idx.get<uint32_t>());
        }
    }
    ExtractPasswords(params, req.passwords);

    auto cancelFlag = std::make_shared<std::atomic_bool>(false);
    {
        std::lock_guard<std::mutex> lock(cancelMutex_);
        activeCancels_[reqId] = cancelFlag;
    }
    auto cb = [this, &reqId](const ProgressInfo& info) {
        json evt = {
            {"requestId", reqId},
            {"event", "progress"},
            {"data", {
                {"completedBytes", info.completedBytes},
                {"totalBytes", info.totalBytes},
                {"percent", info.percent},
                {"currentFile", WideToUtf8(info.currentFile)}
            }}
        };
        SendJsonFrame(evt.dump());
    };
    auto r = engine_.Extract(req, cb, *cancelFlag);
    {
        std::lock_guard<std::mutex> lock(cancelMutex_);
        activeCancels_.erase(reqId);
    }
    if (!r.ok) return MakeError(reqId, r.code, r.errorMessage);
    json data = {
        {"extractedCount", r.extractedCount},
        {"resolvedOutputDir", WideToUtf8(r.resolvedOutputDir)},
        {"motwApplied", r.motwApplied}
    };
    if (r.matchedPasswordIndex.has_value()) {
        data["matchedPasswordIndex"] = *r.matchedPasswordIndex;
    }
    return MakeOk(reqId, data);
}

std::string NamedPipeServer::HandleCreate(const std::string& reqId, const std::string& paramsJson) {
    auto params = json::parse(paramsJson);
    CreateRequest req;
    req.format = params.value("format", "zip");
    req.outputPath = Utf8ToWide(params.value("outputPath", ""));
    req.level = params.value("level", "normal");
    req.encryptHeaders = params.value("encryptHeaders", false);
    req.zipEncryption = params.value("zipEncryption", "zipcrypto");
    req.solid = params.value("solid", true);
    req.threadCount = params.value("threadCount", 0u);
    req.volumeSizeBytes = params.value("volumeSizeBytes", 0ull);
    req.comment = Utf8ToWide(params.value("comment", ""));
    if (params.contains("inputPaths") && params["inputPaths"].is_array()) {
        for (const auto& item : params["inputPaths"]) {
            if (item.is_string()) req.inputPaths.push_back(Utf8ToWide(item.get<std::string>()));
        }
    }
    if (params.contains("password") && params["password"].is_string()) {
        std::string p = params["password"].get<std::string>();
        req.password.assign_utf8(p);
        WipeString(p);
    }

    auto cancelFlag = std::make_shared<std::atomic_bool>(false);
    {
        std::lock_guard<std::mutex> lock(cancelMutex_);
        activeCancels_[reqId] = cancelFlag;
    }
    auto cb = [this, &reqId](const ProgressInfo& info) {
        json evt = {
            {"requestId", reqId},
            {"event", "progress"},
            {"data", {
                {"completedBytes", info.completedBytes},
                {"totalBytes", info.totalBytes},
                {"percent", info.percent},
                {"currentFile", WideToUtf8(info.currentFile)}
            }}
        };
        SendJsonFrame(evt.dump());
    };
    auto r = engine_.Create(req, cb, *cancelFlag);
    {
        std::lock_guard<std::mutex> lock(cancelMutex_);
        activeCancels_.erase(reqId);
    }
    if (!r.ok) return MakeError(reqId, r.code, r.errorMessage);
    return MakeOk(reqId, {
        {"outputPath", WideToUtf8(r.outputPath)},
        {"archiveBytes", r.archiveBytes},
        {"entryCount", r.entryCount},
        {"volumeCount", r.volumeCount}
    });
}

std::string NamedPipeServer::HandleUpdate(const std::string& reqId, const std::string& paramsJson) {
    auto params = json::parse(paramsJson);
    UpdateRequest req;
    req.archivePath = Utf8ToWide(params.value("archivePath", ""));
    req.level = params.value("level", "normal");
    if (params.contains("addFiles") && params["addFiles"].is_array()) {
        for (const auto& item : params["addFiles"]) {
            if (item.is_object()) {
                AddFileSpec spec;
                spec.diskPath = Utf8ToWide(item.value("diskPath", ""));
                spec.archiveRelPath = Utf8ToWide(item.value("archiveRelPath", ""));
                if (!spec.diskPath.empty()) req.addFiles.push_back(std::move(spec));
            }
        }
    }
    if (params.contains("deleteIndices") && params["deleteIndices"].is_array()) {
        for (const auto& idx : params["deleteIndices"]) {
            if (idx.is_number_unsigned()) req.deleteIndices.push_back(idx.get<uint32_t>());
        }
    }
    if (params.contains("replaceEntries") && params["replaceEntries"].is_array()) {
        for (const auto& item : params["replaceEntries"]) {
            if (item.is_object() && item.contains("entryIndex") && item["entryIndex"].is_number_unsigned()) {
                ReplaceEntrySpec spec;
                spec.entryIndex = item["entryIndex"].get<uint32_t>();
                spec.diskPath = Utf8ToWide(item.value("diskPath", ""));
                if (!spec.diskPath.empty()) req.replaceEntries.push_back(std::move(spec));
            }
        }
    }
    ExtractPasswords(params, req.passwords);

    auto cancelFlag = std::make_shared<std::atomic_bool>(false);
    {
        std::lock_guard<std::mutex> lock(cancelMutex_);
        activeCancels_[reqId] = cancelFlag;
    }
    auto cb = [this, &reqId](const ProgressInfo& info) {
        json evt = {
            {"requestId", reqId},
            {"event", "progress"},
            {"data", {
                {"completedBytes", info.completedBytes},
                {"totalBytes", info.totalBytes},
                {"percent", info.percent},
                {"currentFile", WideToUtf8(info.currentFile)}
            }}
        };
        SendJsonFrame(evt.dump());
    };
    auto r = engine_.Update(req, cb, *cancelFlag);
    {
        std::lock_guard<std::mutex> lock(cancelMutex_);
        activeCancels_.erase(reqId);
    }
    if (!r.ok) return MakeError(reqId, r.code, r.errorMessage);
    return MakeOk(reqId, {
        {"entryCount", r.entryCount},
        {"archiveBytes", r.archiveBytes}
    });
}

std::string NamedPipeServer::HandleTest(const std::string& reqId, const std::string& paramsJson) {
    auto params = json::parse(paramsJson);
    std::wstring path = Utf8ToWide(params.value("archivePath", ""));
    std::vector<SecureStringBuffer> pwds;
    ExtractPasswords(params, pwds);

    auto cancelFlag = std::make_shared<std::atomic_bool>(false);
    {
        std::lock_guard<std::mutex> lock(cancelMutex_);
        activeCancels_[reqId] = cancelFlag;
    }
    auto cb = [this, &reqId](const ProgressInfo& info) {
        json evt = {
            {"requestId", reqId},
            {"event", "progress"},
            {"data", {
                {"completedBytes", info.completedBytes},
                {"totalBytes", info.totalBytes},
                {"percent", info.percent},
                {"currentFile", WideToUtf8(info.currentFile)}
            }}
        };
        SendJsonFrame(evt.dump());
    };
    auto r = engine_.Test(path, pwds, cb, *cancelFlag);
    {
        std::lock_guard<std::mutex> lock(cancelMutex_);
        activeCancels_.erase(reqId);
    }
    if (!r.ok) return MakeError(reqId, r.code, r.errorMessage);
    json data = {
        {"testedCount", r.testedCount},
        {"passed", r.passed}
    };
    if (r.matchedPasswordIndex.has_value()) {
        data["matchedPasswordIndex"] = *r.matchedPasswordIndex;
    }
    return MakeOk(reqId, data);
}

std::string NamedPipeServer::HandleSetComment(const std::string& reqId, const std::string& paramsJson) {
    auto params = json::parse(paramsJson);
    std::wstring path = Utf8ToWide(params.value("archivePath", ""));
    std::wstring comment = Utf8ToWide(params.value("comment", ""));
    auto r = engine_.SetComment(path, comment);
    if (!r.ok) return MakeError(reqId, r.code, r.errorMessage);
    return MakeOk(reqId, { { "commentBytes", r.commentBytes } });
}

std::string NamedPipeServer::HandleRepairZip(const std::string& reqId, const std::string& paramsJson) {
    auto params = json::parse(paramsJson);
    RepairZipRequest req;
    req.sourcePath = Utf8ToWide(params.value("sourcePath", ""));
    req.outputPath = Utf8ToWide(params.value("outputPath", ""));

    auto cancelFlag = std::make_shared<std::atomic_bool>(false);
    {
        std::lock_guard<std::mutex> lock(cancelMutex_);
        activeCancels_[reqId] = cancelFlag;
    }
    auto cb = [this, &reqId](const ProgressInfo& info) {
        json evt = {
            {"requestId", reqId},
            {"event", "progress"},
            {"data", {
                {"completedBytes", info.completedBytes},
                {"totalBytes", info.totalBytes},
                {"percent", info.percent},
                {"currentFile", WideToUtf8(info.currentFile)}
            }}
        };
        SendJsonFrame(evt.dump());
    };
    auto r = engine_.RepairZip(req, cb, *cancelFlag);
    {
        std::lock_guard<std::mutex> lock(cancelMutex_);
        activeCancels_.erase(reqId);
    }
    if (!r.ok) return MakeError(reqId, r.code, r.errorMessage);
    json files = json::array();
    for (const auto& f : r.recoveredFiles) {
        files.push_back(WideToUtf8(f));
    }
    return MakeOk(reqId, {
        {"outputPath", WideToUtf8(r.outputPath)},
        {"recoveredCount", r.recoveredCount},
        {"skippedCount", r.skippedCount},
        {"archiveBytes", r.archiveBytes},
        {"summary", r.summary},
        {"recoveredFiles", files}
    });
}

std::string NamedPipeServer::HandleCreateSfx(const std::string& reqId, const std::string& paramsJson) {
    auto params = json::parse(paramsJson);
    SfxCreateRequest req;
    req.sourceZipPath = Utf8ToWide(params.value("sourceZipPath", ""));
    req.outputExePath = Utf8ToWide(params.value("outputExePath", ""));
    req.sfxStubPath = Utf8ToWide(params.value("sfxStubPath", ""));
    req.title = Utf8ToWide(params.value("title", ""));
    req.defaultExtractDir = Utf8ToWide(params.value("defaultExtractDir", "."));
    req.welcomeMessage = Utf8ToWide(params.value("welcomeMessage", ""));
    req.overwriteByDefault = params.value("overwriteByDefault", true);
    req.openFolderAfterExtract = params.value("openFolderAfterExtract", true);

    auto r = engine_.CreateSfx(req);
    if (!r.ok) return MakeError(reqId, r.code, r.errorMessage);
    return MakeOk(reqId, {
        {"outputPath", WideToUtf8(r.outputPath)},
        {"exeBytes", r.exeBytes},
        {"entryCount", r.entryCount}
    });
}

std::string NamedPipeServer::HandleCancel(const std::string& reqId, const std::string& paramsJson) {
    auto params = json::parse(paramsJson);
    std::string targetId = params.value("targetRequestId", "");
    bool found = false;
    {
        std::lock_guard<std::mutex> lock(cancelMutex_);
        auto it = activeCancels_.find(targetId);
        if (it != activeCancels_.end()) {
            it->second->store(true);
            found = true;
        }
    }
    return MakeOk(reqId, { {"cancelled", found} });
}

} // namespace quickarc
