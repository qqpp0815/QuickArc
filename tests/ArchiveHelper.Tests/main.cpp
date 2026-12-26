#include "MotwUtil.hpp"
#include "NamedPipeServer.hpp"
#include "PathSanitizer.hpp"
#include "SecureBuffer.hpp"
#include "SevenZipEngine.hpp"
#include "SfxExtractor.hpp"
#include "UnRarFallback.hpp"
#include "ZipTools.hpp"

#include <aclapi.h>
#include <sddl.h>
#include <objbase.h>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace quickarc;

static int g_passed = 0;
static int g_failed = 0;

#define CHECK(expr, msg) do { \
    if (expr) { g_passed++; } \
    else { g_failed++; std::cerr << "[FAIL] " << msg << " (" << __LINE__ << ")\n"; } \
} while (0)

// Minimal raw ZIP builder so tests can craft real Zip Slip & POSIX symlink archives deterministically.
static uint32_t Crc32(const std::string& data) {
    uint32_t crc = 0xFFFFFFFFu;
    for (unsigned char b : data) {
        crc ^= b;
        for (int i = 0; i < 8; ++i) {
            crc = (crc & 1) ? ((crc >> 1) ^ 0xEDB88320u) : (crc >> 1);
        }
    }
    return ~crc;
}

template <typename T>
static void AppendLE(std::string& out, T v) {
    for (size_t i = 0; i < sizeof(T); ++i) {
        out.push_back(static_cast<char>((v >> (i * 8)) & 0xFF));
    }
}

struct ZipTestEntry {
    std::string name;
    std::string content;
    uint32_t externalAttr = 0;
    uint8_t versionMadeByHigh = 3; // 3 = UNIX
};

static bool WriteRawZip(const fs::path& outPath, const std::vector<ZipTestEntry>& entries) {
    std::string buf;
    std::string cd;
    for (const auto& e : entries) {
        uint32_t offset = static_cast<uint32_t>(buf.size());
        uint32_t crc = Crc32(e.content);
        uint32_t sz = static_cast<uint32_t>(e.content.size());
        uint16_t nameLen = static_cast<uint16_t>(e.name.size());

        // Local file header
        AppendLE<uint32_t>(buf, 0x04034B50u);
        AppendLE<uint16_t>(buf, 20);
        AppendLE<uint16_t>(buf, 0);
        AppendLE<uint16_t>(buf, 0); // store
        AppendLE<uint16_t>(buf, 0);
        AppendLE<uint16_t>(buf, 0);
        AppendLE<uint32_t>(buf, crc);
        AppendLE<uint32_t>(buf, sz);
        AppendLE<uint32_t>(buf, sz);
        AppendLE<uint16_t>(buf, nameLen);
        AppendLE<uint16_t>(buf, 0);
        buf += e.name;
        buf += e.content;

        // Central directory header
        AppendLE<uint32_t>(cd, 0x02014B50u);
        AppendLE<uint16_t>(cd, static_cast<uint16_t>((e.versionMadeByHigh << 8) | 20));
        AppendLE<uint16_t>(cd, 20);
        AppendLE<uint16_t>(cd, 0);
        AppendLE<uint16_t>(cd, 0);
        AppendLE<uint16_t>(cd, 0);
        AppendLE<uint16_t>(cd, 0);
        AppendLE<uint32_t>(cd, crc);
        AppendLE<uint32_t>(cd, sz);
        AppendLE<uint32_t>(cd, sz);
        AppendLE<uint16_t>(cd, nameLen);
        AppendLE<uint16_t>(cd, 0);
        AppendLE<uint16_t>(cd, 0);
        AppendLE<uint16_t>(cd, 0);
        AppendLE<uint16_t>(cd, 0);
        AppendLE<uint32_t>(cd, e.externalAttr);
        AppendLE<uint32_t>(cd, offset);
        cd += e.name;
    }

    uint32_t cdOffset = static_cast<uint32_t>(buf.size());
    uint32_t cdSize = static_cast<uint32_t>(cd.size());
    buf += cd;

    // EOCD
    AppendLE<uint32_t>(buf, 0x06054B50u);
    AppendLE<uint16_t>(buf, 0);
    AppendLE<uint16_t>(buf, 0);
    AppendLE<uint16_t>(buf, static_cast<uint16_t>(entries.size()));
    AppendLE<uint16_t>(buf, static_cast<uint16_t>(entries.size()));
    AppendLE<uint32_t>(buf, cdSize);
    AppendLE<uint32_t>(buf, cdOffset);
    AppendLE<uint16_t>(buf, 0);

    std::ofstream f(outPath, std::ios::binary);
    if (!f) return false;
    f.write(buf.data(), static_cast<std::streamsize>(buf.size()));
    return f.good();
}

static void TestPathSanitizer() {
    std::wstring dest = L"C:\\Temp\\QuickArcDest";

    const std::vector<std::pair<std::wstring, const char*>> badPaths = {
        { L"", "empty" },
        { L"../escape.txt", "dotdot slash" },
        { L"a/../../b.txt", "nested dotdot" },
        { L"..\\escape.txt", "dotdot backslash" },
        { L"C:\\evil.txt", "drive letter" },
        { L"\\\\server\\share\\evil.txt", "unc" },
        { L"/etc/passwd", "leading slash" },
        { L"\\\\?\\C:\\evil.txt", "device prefix" },
        { L"\\\\.\\pipe\\foo", "device dot prefix" },
        { L"a.txt:stream", "ads colon" },
        { L"evil.exe.", "trailing dot" },
        { L"dir /a.txt", "segment trailing space" },
        { L"CON", "reserved CON" },
        { L"CON.txt", "reserved CON.txt" },
        { L"sub/NUL.log", "reserved nested NUL.log" },
        { L"COM1", "reserved COM1" },
        { L"LPT9.dat", "reserved LPT9.dat" },
        { L"bad\x01name.txt", "control char" },
    };

    for (const auto& [p, label] : badPaths) {
        auto r = PathSanitizer::ResolveInsideDestination(dest, p);
        CHECK(!r.ok(), std::string("Must reject ") + label);
        CHECK(r.code == "ERR_PATH_TRAVERSAL", std::string("Code ERR_PATH_TRAVERSAL for ") + label);
    }

    auto ok1 = PathSanitizer::ResolveInsideDestination(dest, L"folder/中文文件.txt");
    CHECK(ok1.ok(), "Chinese nested path allowed");
    CHECK(ok1.resolvedFullPath == L"C:\\Temp\\QuickArcDest\\folder\\中文文件.txt", "Resolved inside dest");

    auto collisions = PathSanitizer::DetectCaseCollisions({ L"dir/a.txt", L"dir/A.txt", L"dir/b.txt" });
    CHECK(collisions.size() == 1 && collisions[0].names.size() == 2, "Case collision detected");
}

static void TestSecureBufferAndPipeDacl() {
    SecureStringBuffer buf;
    buf.assign(L"TopSecret!123");
    CHECK(!buf.empty() && buf.size() == 13, "SecureStringBuffer stores data");
    buf.clear();
    CHECK(buf.empty() && buf.raw_ptr_for_test() == nullptr, "SecureStringBuffer clears completely");

    PSECURITY_DESCRIPTOR sd = nullptr;
    std::wstring userSid;
    CHECK(NamedPipeServer::BuildCurrentUserDacl(&sd, userSid), "BuildCurrentUserDacl succeeds");
    CHECK(!userSid.empty(), "User SID non-empty");

    BOOL daclPresent = FALSE;
    BOOL daclDefaulted = FALSE;
    PACL dacl = nullptr;
    CHECK(GetSecurityDescriptorDacl(sd, &daclPresent, &dacl, &daclDefaulted) && daclPresent && dacl != nullptr, "DACL present");

    ACL_SIZE_INFORMATION info{};
    CHECK(GetAclInformation(dacl, &info, sizeof(info), AclSizeInformation), "GetAclInformation");
    CHECK(info.AceCount == 1, "Exactly 1 ACE (current user only)");
    LocalFree(sd);
}

static void TestEngineEndToEnd() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    SevenZipEngine engine;
    CHECK(engine.IsLoaded(), "7z.dll loaded successfully");
    CHECK(!engine.Formats().empty(), "7z.dll formats enumerated");

    fs::path tmp = fs::temp_directory_path() / "quickarc_cpp_tests";
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp / "src_single_dir" / "rootdir", ec);
    fs::create_directories(tmp / "src_multi", ec);

    {
        std::ofstream(tmp / "src_single_dir" / "rootdir" / "hello.txt") << "hello-smart-dir";
        std::ofstream(tmp / "single.txt") << "hello-single-file";
        std::ofstream(tmp / "src_multi" / "a.txt") << "file-a";
        std::ofstream(tmp / "src_multi" / "b.txt") << "file-b";
    }

    std::atomic_bool cancel{false};

    // 1. Create RAR must fail with ERR_FORMAT_READONLY (D1=A compliance)
    CreateRequest rarReq;
    rarReq.format = "rar";
    rarReq.outputPath = (tmp / "forbidden.rar").wstring();
    rarReq.inputPaths = { (tmp / "single.txt").wstring() };
    auto rarRes = engine.Create(rarReq, nullptr, cancel);
    CHECK(!rarRes.ok && rarRes.code == "ERR_FORMAT_READONLY", "RAR creation forbidden");

    // 2. Smart layout: single_root_dir
    CreateRequest z1;
    z1.format = "zip";
    z1.outputPath = (tmp / "one_dir.zip").wstring();
    z1.inputPaths = { (tmp / "src_single_dir" / "rootdir").wstring() };
    auto r1 = engine.Create(z1, nullptr, cancel);
    CHECK(r1.ok, "Create one_dir.zip");
    auto p1 = engine.Probe(z1.outputPath);
    CHECK(p1.ok && p1.smartLayout == "single_root_dir", "Probe single_root_dir");

    // 3. Smart layout: single_root_file
    CreateRequest z2;
    z2.format = "zip";
    z2.outputPath = (tmp / "one_file.zip").wstring();
    z2.inputPaths = { (tmp / "single.txt").wstring() };
    CHECK(engine.Create(z2, nullptr, cancel).ok, "Create one_file.zip");
    auto p2 = engine.Probe(z2.outputPath);
    CHECK(p2.ok && p2.smartLayout == "single_root_file", "Probe single_root_file");

    // 4. Smart layout: multi_root
    CreateRequest z3;
    z3.format = "zip";
    z3.outputPath = (tmp / "multi.zip").wstring();
    z3.inputPaths = { (tmp / "src_multi" / "a.txt").wstring(), (tmp / "src_multi" / "b.txt").wstring() };
    CHECK(engine.Create(z3, nullptr, cancel).ok, "Create multi.zip");
    auto p3 = engine.Probe(z3.outputPath);
    CHECK(p3.ok && p3.smartLayout == "multi_root", "Probe multi_root");

    // Verify smart extract behavior
    ExtractRequest e1; e1.archivePath = z1.outputPath; e1.destDir = (tmp / "out1").wstring(); e1.mode = "smart";
    CHECK(engine.Extract(e1, nullptr, cancel).ok, "Smart extract single_root_dir");
    CHECK(fs::exists(tmp / "out1" / "rootdir" / "hello.txt"), "Single root dir extracted without double nesting");

    ExtractRequest e3; e3.archivePath = z3.outputPath; e3.destDir = (tmp / "out3").wstring(); e3.mode = "smart";
    CHECK(engine.Extract(e3, nullptr, cancel).ok, "Smart extract multi_root");
    CHECK(fs::exists(tmp / "out3" / "multi" / "a.txt") && fs::exists(tmp / "out3" / "multi" / "b.txt"), "Multi root placed inside <name>/");

    // 5. Encrypted 7z (with encrypted headers) via in-memory password buffer
    CreateRequest c7z;
    c7z.format = "7z";
    c7z.outputPath = (tmp / "secret.7z").wstring();
    c7z.inputPaths = { (tmp / "single.txt").wstring() };
    c7z.password.assign(L"MyPipeSecret#2026");
    c7z.encryptHeaders = true;
    CHECK(engine.Create(c7z, nullptr, cancel).ok, "Create encrypted 7z");

    auto p7z = engine.Probe(c7z.outputPath);
    CHECK(p7z.ok && p7z.isEncrypted, "Probe detects encrypted headers");

    ExtractRequest badPwdReq;
    badPwdReq.archivePath = c7z.outputPath;
    badPwdReq.destDir = (tmp / "out_badpwd").wstring();
    badPwdReq.passwords.emplace_back(L"wrong-pwd");
    auto badRes = engine.Extract(badPwdReq, nullptr, cancel);
    CHECK(!badRes.ok && badRes.code == "ERR_BAD_PASSWORD", "Wrong password rejected");

    ExtractRequest goodPwdReq;
    goodPwdReq.archivePath = c7z.outputPath;
    goodPwdReq.destDir = (tmp / "out_goodpwd").wstring();
    goodPwdReq.passwords.emplace_back(L"wrong-1");
    goodPwdReq.passwords.emplace_back(L"MyPipeSecret#2026");
    auto goodRes = engine.Extract(goodPwdReq, nullptr, cancel);
    CHECK(goodRes.ok && goodRes.matchedPasswordIndex.value_or(-1) == 1, "Candidate password auto-match index 1");
    CHECK(fs::exists(tmp / "out_goodpwd" / "single.txt"), "Encrypted 7z extracted");

    // 6. tar.zst & tar.gz streaming pipeline + transparent compound-tar extraction
    CreateRequest tzst;
    tzst.format = "tar.zst";
    tzst.outputPath = (tmp / "bundle.tar.zst").wstring();
    tzst.inputPaths = { (tmp / "src_multi" / "a.txt").wstring(), (tmp / "src_multi" / "b.txt").wstring() };
    CHECK(engine.Create(tzst, nullptr, cancel).ok, "Create tar.zst");
    CHECK(fs::exists(tzst.outputPath), "tar.zst file created");

    ExtractRequest etzst;
    etzst.archivePath = tzst.outputPath;
    etzst.destDir = (tmp / "out_tzst").wstring();
    etzst.mode = "smart";
    auto etzstRes = engine.Extract(etzst, nullptr, cancel);
    CHECK(etzstRes.ok, "Transparent extract tar.zst");
    CHECK(fs::exists(tmp / "out_tzst" / "bundle" / "a.txt") && fs::exists(tmp / "out_tzst" / "bundle" / "b.txt"),
          "tar.zst extracted directly into bundle/ without leftover .tar");
    {
        std::ifstream f(tmp / "out_tzst" / "bundle" / "a.txt");
        std::string s; f >> s;
        CHECK(s == "file-a", "tar.zst inner file content exact match");
    }

    CreateRequest tgz;
    tgz.format = "tar.gz";
    tgz.outputPath = (tmp / "bundle.tar.gz").wstring();
    tgz.inputPaths = { (tmp / "src_multi" / "a.txt").wstring(), (tmp / "src_multi" / "b.txt").wstring() };
    CHECK(engine.Create(tgz, nullptr, cancel).ok, "Create tar.gz");
    ExtractRequest etgz;
    etgz.archivePath = tgz.outputPath;
    etgz.destDir = (tmp / "out_tgz").wstring();
    etgz.mode = "smart";
    auto etgzRes = engine.Extract(etgz, nullptr, cancel);
    CHECK(etgzRes.ok, "Transparent extract tar.gz");
    CHECK(fs::exists(tmp / "out_tgz" / "bundle" / "a.txt"), "tar.gz extracted directly into bundle/");

    // 6b. store level (zip & 7z)
    CreateRequest zStore;
    zStore.format = "zip";
    zStore.level = "store";
    zStore.outputPath = (tmp / "stored.zip").wstring();
    zStore.inputPaths = { (tmp / "single.txt").wstring() };
    CHECK(engine.Create(zStore, nullptr, cancel).ok, "Create store zip");

    CreateRequest s7Store;
    s7Store.format = "7z";
    s7Store.level = "store";
    s7Store.outputPath = (tmp / "stored.7z").wstring();
    s7Store.inputPaths = { (tmp / "single.txt").wstring() };
    CHECK(engine.Create(s7Store, nullptr, cancel).ok, "Create store 7z");

    // 6c. Canonical destination fast path & WriteRawMotw
    auto fastSan = PathSanitizer::ResolveInsideCanonicalDestination(L"C:\\Temp\\QuickArcDest\\", L"sub/ok.txt");
    CHECK(fastSan.ok() && fastSan.resolvedFullPath == L"C:\\Temp\\QuickArcDest\\sub\\ok.txt", "Canonical fast-path ok");
    auto fastBad = PathSanitizer::ResolveInsideCanonicalDestination(L"C:\\Temp\\QuickArcDest\\", L"..\\evil.txt");
    CHECK(!fastBad.ok(), "Canonical fast-path blocks traversal");
    fs::path rawMotwFile = tmp / "raw_motw.txt";
    { std::ofstream(rawMotwFile) << "x"; }
    CHECK(MotwUtil::WriteRawMotw(rawMotwFile.wstring(), "[ZoneTransfer]\r\nZoneId=3\r\n"), "WriteRawMotw succeeds");
    CHECK(MotwUtil::ReadMotw(rawMotwFile.wstring()).find("ZoneId=3") != std::string::npos, "WriteRawMotw persisted");

    // 7. Real Zip Slip & POSIX symlink malicious zip interception
    fs::path evilZip = tmp / "evil_slip.zip";
    CHECK(WriteRawZip(evilZip, { { "../pwned.txt", "boom", 0, 3 } }), "Write evil_slip.zip");
    ExtractRequest ev1; ev1.archivePath = evilZip.wstring(); ev1.destDir = (tmp / "safe_dest" / "inner").wstring(); ev1.mode = "here";
    auto ev1Res = engine.Extract(ev1, nullptr, cancel);
    CHECK(!ev1Res.ok && ev1Res.code == "ERR_PATH_TRAVERSAL", "Real Zip Slip blocked");
    CHECK(!fs::exists(tmp / "safe_dest" / "pwned.txt"), "No escape file written");

    fs::path evilSymZip = tmp / "evil_symlink.zip";
    uint32_t symlinkAttr = (0120777u << 16);
    CHECK(WriteRawZip(evilSymZip, { { "link.txt", "C:\\Windows\\System32\\cmd.exe", symlinkAttr, 3 } }), "Write evil_symlink.zip");
    ExtractRequest ev2; ev2.archivePath = evilSymZip.wstring(); ev2.destDir = (tmp / "safe_sym").wstring(); ev2.mode = "here";
    auto ev2Res = engine.Extract(ev2, nullptr, cancel);
    CHECK(!ev2Res.ok && ev2Res.code == "ERR_SYMLINK_BLOCKED", "Real POSIX symlink blocked");

    // 8. MOTW inheritance and sandbox ZoneId=3
    CHECK(MotwUtil::WriteSandboxMotw(z2.outputPath), "Write MOTW to source archive");
    ExtractRequest motwReq;
    motwReq.archivePath = z2.outputPath;
    motwReq.destDir = (tmp / "out_motw").wstring();
    motwReq.mode = "here";
    motwReq.inheritMotw = true;
    auto motwRes = engine.Extract(motwReq, nullptr, cancel);
    CHECK(motwRes.ok && motwRes.motwApplied, "MOTW inherited on extract");
    CHECK(MotwUtil::ReadMotw((tmp / "out_motw" / "single.txt").wstring()).find("ZoneId=3") != std::string::npos, "ZoneId=3 present on extracted file");

    // 9. Multi-volume split archive creation + extraction (.7z.001/.002 and .zip.001/.002)
    fs::path bigFile = tmp / "big_data.bin";
    {
        std::ofstream bf(bigFile, std::ios::binary);
        // Deterministic pseudo-random (incompressible) bytes so split volume always spans multiple volumes.
        uint32_t state = 0x9E3779B9u;
        std::string buf(240 * 1024, '\0');
        for (size_t i = 0; i < buf.size(); ++i) {
            state ^= state << 13; state ^= state >> 17; state ^= state << 5;
            buf[i] = static_cast<char>(state & 0xFFu);
        }
        bf.write(buf.data(), static_cast<std::streamsize>(buf.size()));
    }
    CreateRequest split7z;
    split7z.format = "7z";
    split7z.level = "store";
    split7z.solid = false;
    split7z.volumeSizeBytes = 100 * 1024;
    split7z.outputPath = (tmp / "split7z.7z").wstring();
    split7z.inputPaths = { bigFile.wstring() };
    auto s7Res = engine.Create(split7z, nullptr, cancel);
    CHECK(s7Res.ok && s7Res.volumeCount >= 2, "Create multi-volume 7z (.001/.002)");
    CHECK(fs::exists(tmp / "split7z.7z.001") && fs::exists(tmp / "split7z.7z.002"), "Split 7z files exist");
    ExtractRequest s7Ext;
    s7Ext.archivePath = (tmp / "split7z.7z.001").wstring();
    s7Ext.destDir = (tmp / "out_split7z").wstring();
    s7Ext.mode = "here";
    auto s7eRes = engine.Extract(s7Ext, nullptr, cancel);
    CHECK(s7eRes.ok && fs::file_size(tmp / "out_split7z" / "big_data.bin") == fs::file_size(bigFile), "Extract multi-volume 7z matches size");

    CreateRequest splitZip;
    splitZip.format = "zip";
    splitZip.level = "store";
    splitZip.volumeSizeBytes = 100 * 1024;
    splitZip.outputPath = (tmp / "splitzip.zip").wstring();
    splitZip.inputPaths = { bigFile.wstring() };
    auto szRes = engine.Create(splitZip, nullptr, cancel);
    CHECK(szRes.ok && szRes.volumeCount >= 2, "Create multi-volume zip (.001/.002)");
    ExtractRequest szExt;
    szExt.archivePath = (tmp / "splitzip.zip.001").wstring();
    szExt.destDir = (tmp / "out_splitzip").wstring();
    szExt.mode = "here";
    auto szeRes = engine.Extract(szExt, nullptr, cancel);
    CHECK(szeRes.ok && fs::file_size(tmp / "out_splitzip" / "big_data.bin") == fs::file_size(bigFile), "Extract multi-volume zip matches size");

    // 10. New writable formats (tar.xz, tar.bz2, tar, wim, zip AES-256)
    for (const std::string& fmtName : { std::string("tar.xz"), std::string("tar.bz2"), std::string("tar"), std::string("wim") }) {
        CreateRequest fr;
        fr.format = fmtName;
        fr.outputPath = (tmp / ("fmt_test." + fmtName)).wstring();
        fr.inputPaths = { (tmp / "single.txt").wstring() };
        auto fRes = engine.Create(fr, nullptr, cancel);
        CHECK(fRes.ok, "Create format " + fmtName);
    }
    CreateRequest aesZip;
    aesZip.format = "zip";
    aesZip.zipEncryption = "aes256";
    aesZip.password.assign(L"AesSecret#2026");
    aesZip.outputPath = (tmp / "aes256.zip").wstring();
    aesZip.inputPaths = { (tmp / "single.txt").wstring() };
    CHECK(engine.Create(aesZip, nullptr, cancel).ok, "Create AES-256 encrypted zip");

    // 11. In-place Update() (add, replace by entryIndex, delete, MOTW preserved, refuses multi-volume)
    fs::path editZip = tmp / "editable.zip";
    CreateRequest ezReq;
    ezReq.format = "zip";
    ezReq.outputPath = editZip.wstring();
    ezReq.inputPaths = { (tmp / "src_multi" / "a.txt").wstring(), (tmp / "src_multi" / "b.txt").wstring() };
    CHECK(engine.Create(ezReq, nullptr, cancel).ok, "Create editable.zip");
    CHECK(MotwUtil::WriteSandboxMotw(editZip.wstring()), "Stamp MOTW on editable.zip");

    fs::path addedFile = tmp / "c.txt";
    { std::ofstream(addedFile) << "file-c-added"; }
    fs::path replacedFile = tmp / "a_new.txt";
    { std::ofstream(replacedFile) << "file-a-replaced-v2"; }

    auto origList = engine.List(editZip.wstring(), {});
    uint32_t idxA = 0, idxB = 1;
    for (const auto& e : origList.entries) {
        if (e.path == L"a.txt") idxA = e.entryIndex;
        if (e.path == L"b.txt") idxB = e.entryIndex;
    }

    UpdateRequest updReq;
    updReq.archivePath = editZip.wstring();
    updReq.addFiles.push_back({ addedFile.wstring(), L"c.txt" });
    updReq.replaceEntries.push_back({ idxA, replacedFile.wstring() });
    updReq.deleteIndices.push_back(idxB);
    auto updRes = engine.Update(updReq, nullptr, cancel);
    CHECK(updRes.ok, "Update editable.zip succeeds");
    CHECK(MotwUtil::ReadMotw(editZip.wstring()).find("ZoneId=3") != std::string::npos, "MOTW preserved after atomic Update");

    ExtractRequest extUpd;
    extUpd.archivePath = editZip.wstring();
    extUpd.destDir = (tmp / "out_updated").wstring();
    extUpd.mode = "here";
    CHECK(engine.Extract(extUpd, nullptr, cancel).ok, "Extract updated zip");
    CHECK(fs::exists(tmp / "out_updated" / "a.txt") && !fs::exists(tmp / "out_updated" / "b.txt") && fs::exists(tmp / "out_updated" / "c.txt"),
          "Updated zip has replaced a.txt, deleted b.txt, added c.txt");
    {
        std::ifstream f(tmp / "out_updated" / "a.txt");
        std::string s; f >> s;
        CHECK(s == "file-a-replaced-v2", "Replaced a.txt content matches");
    }

    UpdateRequest mvUpd;
    mvUpd.archivePath = (tmp / "splitzip.zip.001").wstring();
    mvUpd.deleteIndices.push_back(0);
    auto mvUpdRes = engine.Update(mvUpd, nullptr, cancel);
    CHECK(!mvUpdRes.ok && mvUpdRes.code == "ERR_FORMAT_READONLY", "Update refuses multi-volume archive");

    // 12. Optional UnRAR.dll fallback slot safe initialization
    CHECK(UnRarFallback::IsRarExtension(L"C:\\test\\a.rar"), "UnRarFallback detects .rar");
    CHECK(UnRarFallback::IsRarExtension(L"C:\\test\\a.r00"), "UnRarFallback detects .r00");
    CHECK(!UnRarFallback::IsRarExtension(L"C:\\test\\a.zip"), "UnRarFallback ignores .zip");
    {
        UnRarFallback fb;
        if (!fb.IsAvailable()) {
            auto pr = fb.Probe(L"C:\\missing.rar");
            CHECK(!pr.ok && pr.code == "ERR_FORMAT_UNSUPPORTED", "UnRarFallback cleanly unavailable without DLL");
        }
    }

    // 13. ZIP Archive Comments (Create, Probe, SetComment, MOTW preserved, Update preserved, 7z rejected)
    {
        fs::path cmtZip = tmp / "commented.zip";
        CreateRequest cz;
        cz.format = "zip";
        cz.outputPath = cmtZip.wstring();
        cz.inputPaths = { (tmp / "src_multi" / "a.txt").wstring() };
        cz.comment = L"QuickArc 中文注释测试\r\n第二行内容";
        auto czRes = engine.Create(cz, nullptr, cancel);
        CHECK(czRes.ok, "Create ZIP with UTF-8 comment");
        auto cp = engine.Probe(cmtZip.wstring());
        CHECK(cp.ok && cp.comment == cz.comment, "Probe reads exact UTF-8 ZIP comment");

        CHECK(MotwUtil::WriteSandboxMotw(cmtZip.wstring()), "Stamp MOTW on commented.zip");
        auto sc = engine.SetComment(cmtZip.wstring(), L"更新后的注释 🚀");
        CHECK(sc.ok, "SetComment updates ZIP comment");
        auto cp2 = engine.Probe(cmtZip.wstring());
        CHECK(cp2.ok && cp2.comment == L"更新后的注释 🚀", "Probe reads updated ZIP comment");
        CHECK(MotwUtil::ReadMotw(cmtZip.wstring()).find("ZoneId=3") != std::string::npos, "MOTW preserved after SetComment");
        CHECK(engine.Test(cmtZip.wstring(), {}, nullptr, cancel).passed, "ZIP passes Test after SetComment");

        UpdateRequest uCmt;
        uCmt.archivePath = cmtZip.wstring();
        uCmt.addFiles.push_back({ (tmp / "src_multi" / "b.txt").wstring(), L"b.txt" });
        CHECK(engine.Update(uCmt, nullptr, cancel).ok, "Update commented.zip succeeds");
        auto cp3 = engine.Probe(cmtZip.wstring());
        CHECK(cp3.ok && cp3.comment == L"更新后的注释 🚀", "Update preserves ZIP comment");

        auto s7Cmt = engine.SetComment(c7z.outputPath, L"nope");
        CHECK(!s7Cmt.ok && s7Cmt.code == "ERR_FORMAT_READONLY", "SetComment rejects 7z archive");
    }

    // 14. ZIP Repair (truncated archive, garbage prefix + Zip Slip skip, data-descriptor entries)
    {
        fs::path goodZip = tmp / "good_for_repair.zip";
        CHECK(WriteRawZip(goodZip, {
            { "first.txt", "alpha-payload-111", 0, 3 },
            { "second.txt", "beta-payload-222", 0, 3 },
            { "third.txt", "gamma-payload-333-cut-me", 0, 3 },
        }), "Write good_for_repair.zip");

        std::string raw;
        {
            std::ifstream inf(goodZip, std::ios::binary);
            raw.assign((std::istreambuf_iterator<char>(inf)), std::istreambuf_iterator<char>());
        }
        // Chop off EOCD + CD + tail of 3rd file so only first 2 entries remain intact
        fs::path truncZip = tmp / "truncated.zip";
        {
            size_t thirdPos = raw.find("gamma-payload");
            std::ofstream outf(truncZip, std::ios::binary);
            outf.write(raw.data(), static_cast<std::streamsize>(thirdPos + 5));
        }
        fs::path repairedTrunc = tmp / "repaired_trunc.zip";
        RepairZipRequest rq1{ truncZip.wstring(), repairedTrunc.wstring() };
        auto r1Rep = engine.RepairZip(rq1, nullptr, cancel);
        CHECK(r1Rep.ok && r1Rep.recoveredCount == 2, "RepairZip recovers 2 intact entries from truncated ZIP");
        CHECK(engine.Test(repairedTrunc.wstring(), {}, nullptr, cancel).passed, "Repaired truncated ZIP passes Test");
        ExtractRequest re1; re1.archivePath = repairedTrunc.wstring(); re1.destDir = (tmp / "out_rep1").wstring(); re1.mode = "here";
        CHECK(engine.Extract(re1, nullptr, cancel).ok, "Extract repaired truncated ZIP");
        CHECK(fs::exists(tmp / "out_rep1" / "first.txt") && fs::exists(tmp / "out_rep1" / "second.txt"), "Both intact entries extracted");

        // Garbage prefix + malicious ../evil.txt LFH
        fs::path dirtyZip = tmp / "dirty_slip.zip";
        CHECK(WriteRawZip(dirtyZip, {
            { "safe.txt", "safe-content", 0, 3 },
            { "../evil.txt", "bad-content", 0, 3 },
        }), "Write dirty_slip.zip");
        std::string dirtyRaw;
        {
            std::ifstream inf(dirtyZip, std::ios::binary);
            dirtyRaw.assign((std::istreambuf_iterator<char>(inf)), std::istreambuf_iterator<char>());
        }
        {
            std::ofstream outf(dirtyZip, std::ios::binary);
            std::string junk(64, 'J');
            outf.write(junk.data(), static_cast<std::streamsize>(junk.size()));
            outf.write(dirtyRaw.data(), static_cast<std::streamsize>(dirtyRaw.size() - 22)); // strip EOCD too
        }
        fs::path repairedDirty = tmp / "repaired_dirty.zip";
        auto r2Rep = engine.RepairZip({ dirtyZip.wstring(), repairedDirty.wstring() }, nullptr, cancel);
        CHECK(r2Rep.ok && r2Rep.recoveredCount == 1 && r2Rep.skippedCount >= 1, "RepairZip recovers safe entry and skips ../evil.txt");

        // Data descriptor (flag bit 3) ZIP
        fs::path ddZip = tmp / "data_desc.zip";
        {
            std::string body;
            std::string name = "dd_file.txt";
            std::string data = "descriptor-verified-payload!";
            uint32_t crc = Crc32(data);
            AppendLE<uint32_t>(body, 0x04034B50u);
            AppendLE<uint16_t>(body, 20);
            AppendLE<uint16_t>(body, 0x0008u); // data descriptor bit 3
            AppendLE<uint16_t>(body, 0);       // store
            AppendLE<uint16_t>(body, 0);
            AppendLE<uint16_t>(body, 0);
            AppendLE<uint32_t>(body, 0);
            AppendLE<uint32_t>(body, 0);
            AppendLE<uint32_t>(body, 0);
            AppendLE<uint16_t>(body, static_cast<uint16_t>(name.size()));
            AppendLE<uint16_t>(body, 0);
            body += name;
            body += data;
            AppendLE<uint32_t>(body, 0x08074B50u);
            AppendLE<uint32_t>(body, crc);
            AppendLE<uint32_t>(body, static_cast<uint32_t>(data.size()));
            AppendLE<uint32_t>(body, static_cast<uint32_t>(data.size()));
            AppendLE<uint32_t>(body, 0x06054B50u); // marker with broken CD
            AppendLE<uint32_t>(body, 0); AppendLE<uint32_t>(body, 0);
            AppendLE<uint32_t>(body, 0); AppendLE<uint32_t>(body, 0);
            AppendLE<uint16_t>(body, 0);
            std::ofstream f(ddZip, std::ios::binary);
            f.write(body.data(), static_cast<std::streamsize>(body.size()));
        }
        fs::path repairedDd = tmp / "repaired_dd.zip";
        auto r3Rep = engine.RepairZip({ ddZip.wstring(), repairedDd.wstring() }, nullptr, cancel);
        CHECK(r3Rep.ok && r3Rep.recoveredCount == 1, "RepairZip recovers data-descriptor entry");
        CHECK(engine.Test(repairedDd.wstring(), {}, nullptr, cancel).passed, "Repaired data-descriptor ZIP passes Test");
    }

    // 15. Self-Extracting EXE (SFX) end-to-end build, standard ZIP dual-read, execute -o -y, and Zip-Slip block
    {
        fs::path sfxSrcDir = tmp / "sfx_src";
        fs::create_directories(sfxSrcDir, ec);
        { std::ofstream(sfxSrcDir / "empty.txt", std::ios::binary); }
        { std::ofstream(sfxSrcDir / L"中文说明.txt", std::ios::binary) << "你好，QuickArc 自解压包！"; }
        std::string rleText(65536, 'A');
        for (size_t i = 0; i < rleText.size(); i += 100) rleText[i] = 'Z';
        { std::ofstream(sfxSrcDir / "rle_repeat.txt", std::ios::binary) << rleText; }
        std::string randBin(150 * 1024, '\0');
        {
            uint32_t st = 0x13579BDFu;
            for (size_t i = 0; i < randBin.size(); ++i) {
                st ^= st << 13; st ^= st >> 17; st ^= st << 5;
                randBin[i] = static_cast<char>(st & 0xFFu);
            }
            std::ofstream(sfxSrcDir / "random.bin", std::ios::binary).write(randBin.data(), static_cast<std::streamsize>(randBin.size()));
        }

        fs::path sfxZip = tmp / "sfx_payload.zip";
        CreateRequest sfxZReq;
        sfxZReq.format = "zip";
        sfxZReq.level = "normal";
        sfxZReq.outputPath = sfxZip.wstring();
        sfxZReq.inputPaths = {
            (sfxSrcDir / "empty.txt").wstring(),
            (sfxSrcDir / L"中文说明.txt").wstring(),
            (sfxSrcDir / "rle_repeat.txt").wstring(),
            (sfxSrcDir / "random.bin").wstring()
        };
        sfxZReq.comment = L"来自 ZIP 注释的欢迎语";
        CHECK(engine.Create(sfxZReq, nullptr, cancel).ok, "Create SFX source ZIP");

        wchar_t exeBuf[MAX_PATH]{};
        GetModuleFileNameW(nullptr, exeBuf, MAX_PATH);
        fs::path stubPath = fs::path(exeBuf).parent_path() / L"QuickArcSfx.exe";
        CHECK(fs::exists(stubPath), "QuickArcSfx.exe stub copied beside test binary");

        fs::path outSfx = tmp / "package_sfx.exe";
        SfxCreateRequest sfxReq;
        sfxReq.sourceZipPath = sfxZip.wstring();
        sfxReq.outputExePath = outSfx.wstring();
        sfxReq.sfxStubPath = stubPath.wstring();
        sfxReq.title = L"测试自解压";
        sfxReq.defaultExtractDir = L".\\unpacked";
        sfxReq.welcomeMessage = L"测试欢迎信息";
        auto sfxRes = engine.CreateSfx(sfxReq);
        CHECK(sfxRes.ok && sfxRes.entryCount == 4, "CreateSfx builds SFX executable");

        // Verify SFX is STILL readable as a valid standard ZIP by 7z.dll
        auto sfxProbe = engine.Probe(outSfx.wstring());
        CHECK(sfxProbe.ok && sfxProbe.entryCount == 4, "7z.dll reads generated SFX as standard ZIP");
        CHECK(engine.Test(outSfx.wstring(), {}, nullptr, cancel).passed, "7z.dll passes Test on generated SFX");

        // Actually execute the generated SFX EXE in silent mode!
        fs::path sfxOutDir = tmp / "sfx_extracted";
        std::wstring cmd = L"\"" + outSfx.wstring() + L"\" -o\"" + sfxOutDir.wstring() + L"\" -y";
        STARTUPINFOW si{}; si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        BOOL started = CreateProcessW(outSfx.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi);
        CHECK(started != FALSE, "Execute generated SFX .exe in silent mode");
        DWORD exitCode = 999;
        if (started) {
            WaitForSingleObject(pi.hProcess, 15000);
            GetExitCodeProcess(pi.hProcess, &exitCode);
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }
        CHECK(exitCode == 0, "SFX silent extraction exits with code 0");
        CHECK(fs::exists(sfxOutDir / "empty.txt") && fs::file_size(sfxOutDir / "empty.txt") == 0, "SFX extracted empty.txt");
        CHECK(fs::exists(sfxOutDir / L"中文说明.txt"), "SFX extracted Chinese filename");
        CHECK(fs::file_size(sfxOutDir / "rle_repeat.txt") == rleText.size(), "SFX extracted RLE text exact size");
        {
            std::ifstream rf(sfxOutDir / "rle_repeat.txt", std::ios::binary);
            std::string gotRle((std::istreambuf_iterator<char>(rf)), std::istreambuf_iterator<char>());
            CHECK(gotRle == rleText, "SFX extracted RLE text byte-for-byte match");
            std::ifstream bf(sfxOutDir / "random.bin", std::ios::binary);
            std::string gotBin((std::istreambuf_iterator<char>(bf)), std::istreambuf_iterator<char>());
            CHECK(gotBin == randBin, "SFX extracted 150KB random binary byte-for-byte match");
        }

        // Verify SFX rejects malicious Zip-Slip entry inside crafted SFX
        fs::path evilSfx = tmp / "evil_sfx.exe";
        SfxCreateRequest evilReq = sfxReq;
        evilReq.sourceZipPath = evilZip.wstring();
        evilReq.outputExePath = evilSfx.wstring();
        CHECK(engine.CreateSfx(evilReq).ok, "Build evil Zip-Slip SFX for security test");
        auto evilRun = quickarc::sfx::ExtractSfxArchive(evilSfx.wstring(), (tmp / "evil_sfx_out").wstring(), true, nullptr, cancel);
        CHECK(!evilRun.ok, "SfxExtractor blocks Zip-Slip entry");
        CHECK(!fs::exists(tmp / "pwned.txt"), "Evil SFX wrote no escaped file");
    }

    fs::remove_all(tmp, ec);
    CoUninitialize();
}

int main() {
    TestPathSanitizer();
    TestSecureBufferAndPipeDacl();
    TestEngineEndToEnd();

    std::cout << "ArchiveHelperTests: " << g_passed << " passed, " << g_failed << " failed.\n";
    return g_failed == 0 ? 0 : 1;
}
