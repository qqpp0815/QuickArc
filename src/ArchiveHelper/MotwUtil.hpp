#pragma once

#include <string>

namespace quickarc {

class MotwUtil {
public:
    // Copies Zone.Identifier ADS from sourceArchive to targetFile if present.
    // Returns true if source had a Zone.Identifier and it was copied successfully.
    static bool CopyMotw(const std::wstring& sourceArchivePath, const std::wstring& targetFilePath);

    // Writes raw Zone.Identifier content directly (avoids repeated reads of the source archive).
    static bool WriteRawMotw(const std::wstring& targetFilePath, const std::string& rawMotwContent);

    // Writes standard Internet Zone MOTW (ZoneId=3) to targetFile.
    static bool WriteSandboxMotw(const std::wstring& targetFilePath);

    // Reads Zone.Identifier ADS text from filePath (empty if missing).
    static std::string ReadMotw(const std::wstring& filePath);
};

} // namespace quickarc
