#pragma once

#include <cstdint>
#include <ctime>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace kaedezip {

struct ZipEntry {
    uint64_t index = 0;
    std::string name;             // Normalized path inside archive using '/'
    uint64_t uncompressedSize = 0;
    uint64_t compressedSize = 0;
    uint32_t crc = 0;
    std::time_t mtime = 0;
    bool isDirectory = false;
    bool isEncrypted = false;
};

// Return false from the callback to cancel the ongoing operation.
using ProgressCallback = std::function<bool(double progress, const std::string& statusText)>;

class ZipArchive {
public:
    // List all entries inside an existing ZIP archive.
    static std::vector<ZipEntry> listEntries(const std::filesystem::path& zipPath);

    // Create a brand new ZIP archive from a list of files and/or directories.
    // Overwrites zipPath if it already exists.
    static void createArchive(const std::filesystem::path& zipPath,
                              const std::vector<std::filesystem::path>& inputs,
                              const std::string& password = {},
                              int compressionLevel = 6,
                              ProgressCallback onProgress = nullptr);

    // Add files and/or directories into an existing (or newly created) ZIP archive.
    // targetDirInZip: optional prefix inside the archive (e.g. "docs/").
    static void addInputs(const std::filesystem::path& zipPath,
                          const std::vector<std::filesystem::path>& inputs,
                          const std::string& targetDirInZip = {},
                          const std::string& password = {},
                          int compressionLevel = 6,
                          ProgressCallback onProgress = nullptr);

    // Extract entries to outputDir. If entryIndices is empty, extracts all entries.
    // Includes Zip-Slip path traversal protection.
    static void extractEntries(const std::filesystem::path& zipPath,
                               const std::filesystem::path& outputDir,
                               const std::vector<uint64_t>& entryIndices = {},
                               const std::string& password = {},
                               ProgressCallback onProgress = nullptr);

    // Delete specific entries by index from an existing ZIP archive.
    static void deleteEntries(const std::filesystem::path& zipPath,
                              const std::vector<uint64_t>& entryIndices,
                              ProgressCallback onProgress = nullptr);

    // Verify archive integrity by decompressing every entry (checks CRC32).
    static void testArchive(const std::filesystem::path& zipPath,
                            const std::string& password = {},
                            ProgressCallback onProgress = nullptr);
};

}  // namespace minizip
