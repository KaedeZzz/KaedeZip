#include "core/ZipArchive.h"

#include <cassert>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace kaedezip;

namespace {

void writeFile(const fs::path& p, const std::string& content) {
    fs::create_directories(p.parent_path());
    std::ofstream ofs(p, std::ios::binary | std::ios::trunc);
    assert(ofs.is_open());
    ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
}

std::string readFile(const fs::path& p) {
    std::ifstream ifs(p, std::ios::binary);
    assert(ifs.is_open());
    std::ostringstream oss;
    oss << ifs.rdbuf();
    return oss.str();
}

}  // namespace

int main() {
    const fs::path tempRoot = fs::temp_directory_path() / "kaedezip_unit_test";
    std::error_code ec;
    fs::remove_all(tempRoot, ec);
    fs::create_directories(tempRoot);

    // 1. Prepare sample files (including nested folders & UTF-8 Chinese filenames)
    const fs::path srcDir = tempRoot / "src";
    const fs::path file1 = srcDir / "hello.txt";
    const fs::path file2 = srcDir / "nested" / fs::path(u8"中文文档.txt");
    const std::string content1(5000, 'A');  // Highly compressible
    const std::string content2 = "你好，KaedeZip！跨平台 C++ ZIP 压缩软件测试。";
    writeFile(file1, content1);
    writeFile(file2, content2);

    // 2. Create archive
    const fs::path zipPath = tempRoot / "sample.zip";
    bool progressCalled = false;
    ZipArchive::createArchive(
        zipPath, {srcDir}, "", 6,
        [&](double p, const std::string&) {
            progressCalled = true;
            assert(p >= 0.0 && p <= 1.0);
            return true;
        });
    assert(fs::exists(zipPath));
    assert(progressCalled);

    // 3. List & verify compression ratio
    auto entries = ZipArchive::listEntries(zipPath);
    assert(entries.size() >= 2);
    bool foundHello = false;
    bool foundChinese = false;
    uint64_t helloIdx = 0;
    for (const auto& e : entries) {
        if (e.name == "src/hello.txt") {
            foundHello = true;
            helloIdx = e.index;
            assert(e.uncompressedSize == content1.size());
            assert(e.compressedSize < e.uncompressedSize);
        }
        if (e.name == "src/nested/中文文档.txt") {
            foundChinese = true;
            assert(e.uncompressedSize == content2.size());
        }
    }
    assert(foundHello && foundChinese);

    // 4. Test integrity (CRC32)
    ZipArchive::testArchive(zipPath);

    // 5. Extract all & verify contents
    const fs::path outDir = tempRoot / "extracted";
    ZipArchive::extractEntries(zipPath, outDir);
    assert(readFile(outDir / "src" / "hello.txt") == content1);
    assert(readFile(outDir / "src" / "nested" / fs::path(u8"中文文档.txt")) == content2);

    // 6. Delete one entry and verify
    ZipArchive::deleteEntries(zipPath, {helloIdx});
    auto afterDelete = ZipArchive::listEntries(zipPath);
    for (const auto& e : afterDelete) {
        assert(e.name != "src/hello.txt");
    }

    // 7. Encrypted archive (AES-256)
    const fs::path encZip = tempRoot / "encrypted.zip";
    ZipArchive::createArchive(encZip, {file1}, "Secret#123", 6);
    auto encEntries = ZipArchive::listEntries(encZip);
    assert(encEntries.size() == 1);
    assert(encEntries[0].isEncrypted);

    // Wrong password should fail
    bool wrongPwdFailed = false;
    try {
        ZipArchive::testArchive(encZip, "WrongPwd");
    } catch (const std::exception&) {
        wrongPwdFailed = true;
    }
    assert(wrongPwdFailed);

    // Correct password should pass & extract
    ZipArchive::testArchive(encZip, "Secret#123");
    const fs::path encOut = tempRoot / "enc_out";
    ZipArchive::extractEntries(encZip, encOut, {}, "Secret#123");
    assert(readFile(encOut / "hello.txt") == content1);

    fs::remove_all(tempRoot, ec);
    std::cout << "All ZipArchive core tests passed!" << std::endl;
    return 0;
}
