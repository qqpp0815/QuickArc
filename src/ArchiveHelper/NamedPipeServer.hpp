#pragma once

#include <windows.h>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

namespace quickarc {

class IArchiveEngine;

class NamedPipeServer {
public:
    static constexpr uint32_t kMaxFrameBytes = 32u * 1024u * 1024u; // 32 MiB

    NamedPipeServer(std::wstring pipeName, IArchiveEngine& engine);
    ~NamedPipeServer();

    NamedPipeServer(const NamedPipeServer&) = delete;
    NamedPipeServer& operator=(const NamedPipeServer&) = delete;

    // Creates a restricted SECURITY_ATTRIBUTES allowing only current user SID full access.
    static bool BuildCurrentUserDacl(PSECURITY_DESCRIPTOR* outSd, std::wstring& outUserSid);

    // Runs the server loop for a single UI client session. Blocks until client disconnects.
    int Run();

    // Sends a raw UTF-8 JSON frame (thread-safe).
    bool SendJsonFrame(const std::string& jsonUtf8);

    // Reads a single frame from the pipe. Returns false on EOF/error.
    static bool ReadFrame(HANDLE pipe, std::string& outUtf8, HANDLE evHandle = nullptr);
    static bool WriteFrame(HANDLE pipe, const std::string& utf8, HANDLE evHandle = nullptr);

private:
    void HandleRequest(const std::string& rawJson);
    std::string HandleProbe(const std::string& reqId, const std::string& paramsJson);
    std::string HandleList(const std::string& reqId, const std::string& paramsJson);
    std::string HandleExtract(const std::string& reqId, const std::string& paramsJson);
    std::string HandleCreate(const std::string& reqId, const std::string& paramsJson);
    std::string HandleUpdate(const std::string& reqId, const std::string& paramsJson);
    std::string HandleTest(const std::string& reqId, const std::string& paramsJson);
    std::string HandleSetComment(const std::string& reqId, const std::string& paramsJson);
    std::string HandleRepairZip(const std::string& reqId, const std::string& paramsJson);
    std::string HandleCreateSfx(const std::string& reqId, const std::string& paramsJson);
    std::string HandleCancel(const std::string& reqId, const std::string& paramsJson);

    std::wstring pipeName_;
    IArchiveEngine& engine_;
    HANDLE pipe_ = INVALID_HANDLE_VALUE;
    HANDLE readEvent_ = nullptr;
    HANDLE writeEvent_ = nullptr;
    std::mutex writeMutex_;
    std::mutex cancelMutex_;
    std::unordered_map<std::string, std::shared_ptr<std::atomic_bool>> activeCancels_;
};

} // namespace quickarc
