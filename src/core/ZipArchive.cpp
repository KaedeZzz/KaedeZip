#include "core/ZipArchive.h"

#include <zip.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace kaedezip {

namespace fs = std::filesystem;

namespace {

std::string toUtf8(const fs::path& p) {
    const auto u8 = p.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

fs::path fromUtf8(const std::string& s) {
    return fs::path(std::u8string(reinterpret_cast<const char8_t*>(s.data()), s.size()));
}

std::string normalizeArchivePath(std::string p) {
    std::replace(p.begin(), p.end(), '\\', '/');
    while (!p.empty() && p.front() == '/') {
        p.erase(p.begin());
    }
    return p;
}

std::string formatZipError(int errCode) {
    zip_error_t error;
    zip_error_init_with_code(&error, errCode);
    std::string msg = zip_error_strerror(&error);
    zip_error_fini(&error);
    return msg;
}

struct ZipCloser {
    void operator()(zip_t* za) const {
        if (za) {
            zip_discard(za);
        }
    }
};

using UniqueZip = std::unique_ptr<zip_t, ZipCloser>;

UniqueZip openZipArchive(const fs::path& zipPath, int flags) {
    int errCode = 0;
    const std::string pathStr = toUtf8(zipPath);
    zip_t* za = zip_open(pathStr.c_str(), flags, &errCode);
    if (!za) {
        throw std::runtime_error("无法打开 ZIP 文件 (" + pathStr + "): " + formatZipError(errCode));
    }
    return UniqueZip(za);
}

void closeAndCommit(UniqueZip& za) {
    zip_t* raw = za.release();
    if (!raw) {
        return;
    }
    if (zip_close(raw) != 0) {
        std::string msg = zip_strerror(raw);
        zip_discard(raw);
        throw std::runtime_error("保存 ZIP 文件失败: " + msg);
    }
}

struct ProgressState {
    ProgressCallback callback;
    std::atomic<bool> canceled{false};
    std::string statusPrefix;
};

void libzipProgressTrampoline(zip_t* /*za*/, double progress, void* ud) {
    auto* state = static_cast<ProgressState*>(ud);
    if (state && state->callback && !state->canceled.load()) {
        if (!state->callback(progress, state->statusPrefix)) {
            state->canceled.store(true);
        }
    }
}

int libzipCancelTrampoline(zip_t* /*za*/, void* ud) {
    auto* state = static_cast<ProgressState*>(ud);
    return (state && state->canceled.load()) ? 1 : 0;
}

fs::path safeExtractPath(const fs::path& outputDir, const std::string& entryName) {
    const std::string normalized = normalizeArchivePath(entryName);
    const fs::path relPath = fromUtf8(normalized).lexically_normal();

    if (relPath.is_absolute()) {
        throw std::runtime_error("检测到不安全的绝对路径条目: " + entryName);
    }
    for (const auto& part : relPath) {
        if (part == "..") {
            throw std::runtime_error("检测到不安全的路径穿越条目 (Zip Slip): " + entryName);
        }
    }

    const fs::path baseCanon = fs::weakly_canonical(outputDir);
    const fs::path targetPath = fs::weakly_canonical(baseCanon / relPath);

    auto baseIt = baseCanon.begin();
    auto targetIt = targetPath.begin();
    for (; baseIt != baseCanon.end(); ++baseIt, ++targetIt) {
        if (targetIt == targetPath.end() || *baseIt != *targetIt) {
            throw std::runtime_error("检测到路径越界条目 (Zip Slip): " + entryName);
        }
    }
    return targetPath;
}

void addSingleFileToZip(zip_t* za,
                        const fs::path& diskPath,
                        const std::string& archiveName,
                        const std::string& password,
                        int compressionLevel) {
    const std::string diskUtf8 = toUtf8(diskPath);
    zip_source_t* source = zip_source_file(za, diskUtf8.c_str(), 0, -1);
    if (!source) {
        throw std::runtime_error("无法读取源文件 (" + diskUtf8 + "): " + zip_strerror(za));
    }

    const zip_int64_t idx = zip_file_add(za, archiveName.c_str(), source, ZIP_FL_OVERWRITE | ZIP_FL_ENC_UTF_8);
    if (idx < 0) {
        zip_source_free(source);
        throw std::runtime_error("无法添加文件到 ZIP (" + archiveName + "): " + zip_strerror(za));
    }

    const int clampedLevel = std::clamp(compressionLevel, 0, 9);
    const zip_int32_t method = (clampedLevel == 0) ? ZIP_CM_STORE : ZIP_CM_DEFLATE;
    if (zip_set_file_compression(za, static_cast<zip_uint64_t>(idx), method, static_cast<zip_uint32_t>(clampedLevel)) != 0) {
        throw std::runtime_error("无法设置压缩级别 (" + archiveName + "): " + zip_strerror(za));
    }

    if (!password.empty()) {
        if (zip_file_set_encryption(za, static_cast<zip_uint64_t>(idx), ZIP_EM_AES_256, password.c_str()) != 0) {
            throw std::runtime_error("无法设置 AES-256 加密 (" + archiveName + "): " + zip_strerror(za));
        }
    }
}

void ensureDirEntry(zip_t* za, const std::string& dirName) {
    std::string name = normalizeArchivePath(dirName);
    if (name.empty()) {
        return;
    }
    if (name.back() != '/') {
        name.push_back('/');
    }
    if (zip_name_locate(za, name.c_str(), ZIP_FL_ENC_UTF_8) < 0) {
        zip_dir_add(za, name.c_str(), ZIP_FL_ENC_UTF_8);
    }
}

}  // namespace

std::vector<ZipEntry> ZipArchive::listEntries(const fs::path& zipPath) {
    auto za = openZipArchive(zipPath, ZIP_RDONLY);
    const zip_int64_t count = zip_get_num_entries(za.get(), 0);
    std::vector<ZipEntry> entries;
    entries.reserve(static_cast<size_t>(std::max<zip_int64_t>(0, count)));

    for (zip_int64_t i = 0; i < count; ++i) {
        zip_stat_t st;
        zip_stat_init(&st);
        if (zip_stat_index(za.get(), static_cast<zip_uint64_t>(i), 0, &st) != 0) {
            continue;
        }

        ZipEntry entry;
        entry.index = static_cast<uint64_t>(i);
        entry.name = (st.valid & ZIP_STAT_NAME) && st.name ? normalizeArchivePath(st.name) : "";
        entry.uncompressedSize = (st.valid & ZIP_STAT_SIZE) ? st.size : 0;
        entry.compressedSize = (st.valid & ZIP_STAT_COMP_SIZE) ? st.comp_size : 0;
        entry.crc = (st.valid & ZIP_STAT_CRC) ? st.crc : 0;
        entry.mtime = (st.valid & ZIP_STAT_MTIME) ? st.mtime : 0;
        entry.isDirectory = !entry.name.empty() && entry.name.back() == '/';
        entry.isEncrypted = (st.valid & ZIP_STAT_ENCRYPTION_METHOD) && (st.encryption_method != ZIP_EM_NONE);
        entries.push_back(std::move(entry));
    }

    return entries;
}

void ZipArchive::createArchive(const fs::path& zipPath,
                               const std::vector<fs::path>& inputs,
                               const std::string& password,
                               int compressionLevel,
                               ProgressCallback onProgress) {
    if (fs::exists(zipPath)) {
        std::error_code ec;
        fs::remove(zipPath, ec);
    }
    addInputs(zipPath, inputs, {}, password, compressionLevel, std::move(onProgress));
}

void ZipArchive::addInputs(const fs::path& zipPath,
                           const std::vector<fs::path>& inputs,
                           const std::string& targetDirInZip,
                           const std::string& password,
                           int compressionLevel,
                           ProgressCallback onProgress) {
    auto za = openZipArchive(zipPath, ZIP_CREATE);

    std::string prefix = normalizeArchivePath(targetDirInZip);
    if (!prefix.empty() && prefix.back() != '/') {
        prefix.push_back('/');
    }

    ProgressState progressState;
    progressState.callback = onProgress;
    progressState.statusPrefix = "正在写入压缩包...";

    if (onProgress) {
        zip_register_progress_callback_with_state(za.get(), 0.01, &libzipProgressTrampoline, nullptr, &progressState);
        zip_register_cancel_callback_with_state(za.get(), &libzipCancelTrampoline, nullptr, &progressState);
    }

    for (const auto& input : inputs) {
        if (progressState.canceled.load()) {
            throw std::runtime_error("操作已取消");
        }
        if (!fs::exists(input)) {
            throw std::runtime_error("找不到路径: " + toUtf8(input));
        }

        const fs::path cleanInput = input.lexically_normal();
        const std::string baseName = toUtf8(cleanInput.filename().empty() ? cleanInput.parent_path().filename() : cleanInput.filename());

        if (fs::is_regular_file(cleanInput)) {
            const std::string archiveName = prefix + baseName;
            if (onProgress && !onProgress(0.0, "准备添加: " + archiveName)) {
                progressState.canceled.store(true);
                throw std::runtime_error("操作已取消");
            }
            addSingleFileToZip(za.get(), cleanInput, archiveName, password, compressionLevel);
        } else if (fs::is_directory(cleanInput)) {
            const std::string rootDirName = prefix + baseName + "/";
            ensureDirEntry(za.get(), rootDirName);

            for (const auto& dirEntry : fs::recursive_directory_iterator(cleanInput)) {
                if (progressState.canceled.load()) {
                    throw std::runtime_error("操作已取消");
                }
                const fs::path rel = fs::relative(dirEntry.path(), cleanInput);
                const std::string relStr = normalizeArchivePath(toUtf8(rel));
                const std::string archiveName = rootDirName + relStr;

                if (dirEntry.is_directory()) {
                    ensureDirEntry(za.get(), archiveName + "/");
                } else if (dirEntry.is_regular_file()) {
                    if (onProgress && !onProgress(0.0, "准备添加: " + archiveName)) {
                        progressState.canceled.store(true);
                        throw std::runtime_error("操作已取消");
                    }
                    addSingleFileToZip(za.get(), dirEntry.path(), archiveName, password, compressionLevel);
                }
            }
        }
    }

    closeAndCommit(za);

    if (onProgress) {
        onProgress(1.0, "完成");
    }
}

void ZipArchive::extractEntries(const fs::path& zipPath,
                                const fs::path& outputDir,
                                const std::vector<uint64_t>& entryIndices,
                                const std::string& password,
                                ProgressCallback onProgress) {
    fs::create_directories(outputDir);
    auto za = openZipArchive(zipPath, ZIP_RDONLY);

    if (!password.empty()) {
        zip_set_default_password(za.get(), password.c_str());
    }

    std::vector<uint64_t> targets = entryIndices;
    if (targets.empty()) {
        const zip_int64_t count = zip_get_num_entries(za.get(), 0);
        targets.reserve(static_cast<size_t>(std::max<zip_int64_t>(0, count)));
        for (zip_int64_t i = 0; i < count; ++i) {
            targets.push_back(static_cast<uint64_t>(i));
        }
    }

    uint64_t totalBytes = 0;
    for (uint64_t idx : targets) {
        zip_stat_t st;
        zip_stat_init(&st);
        if (zip_stat_index(za.get(), idx, 0, &st) == 0 && (st.valid & ZIP_STAT_SIZE)) {
            totalBytes += st.size;
        }
    }

    uint64_t processedBytes = 0;
    constexpr size_t kBufferSize = 64 * 1024;
    std::vector<char> buffer(kBufferSize);

    for (size_t i = 0; i < targets.size(); ++i) {
        const uint64_t idx = targets[i];
        zip_stat_t st;
        zip_stat_init(&st);
        if (zip_stat_index(za.get(), idx, 0, &st) != 0 || !st.name) {
            throw std::runtime_error("无法读取条目元数据，索引: " + std::to_string(idx));
        }

        const std::string entryName = normalizeArchivePath(st.name);
        if (entryName.empty()) {
            continue;
        }

        const fs::path destPath = safeExtractPath(outputDir, entryName);

        if (entryName.back() == '/') {
            fs::create_directories(destPath);
            continue;
        }

        if (destPath.has_parent_path()) {
            fs::create_directories(destPath.parent_path());
        }

        zip_file_t* zf = zip_fopen_index(za.get(), idx, 0);
        if (!zf) {
            throw std::runtime_error("无法解压条目 (" + entryName + "): " + zip_strerror(za.get()));
        }

        std::ofstream out(destPath, std::ios::binary | std::ios::trunc);
        if (!out) {
            zip_fclose(zf);
            throw std::runtime_error("无法创建输出文件: " + toUtf8(destPath));
        }

        while (true) {
            const zip_int64_t n = zip_fread(zf, buffer.data(), buffer.size());
            if (n < 0) {
                const std::string err = zip_file_strerror(zf);
                zip_fclose(zf);
                throw std::runtime_error("解压数据失败 (" + entryName + "): " + err);
            }
            if (n == 0) {
                break;
            }
            out.write(buffer.data(), static_cast<std::streamsize>(n));
            if (!out) {
                zip_fclose(zf);
                throw std::runtime_error("写入输出文件失败: " + toUtf8(destPath));
            }

            processedBytes += static_cast<uint64_t>(n);
            if (onProgress) {
                const double ratio = (totalBytes > 0)
                                         ? std::min(1.0, static_cast<double>(processedBytes) / static_cast<double>(totalBytes))
                                         : static_cast<double>(i + 1) / static_cast<double>(targets.size());
                if (!onProgress(ratio, "正在解压: " + entryName)) {
                    zip_fclose(zf);
                    throw std::runtime_error("操作已取消");
                }
            }
        }

        const int closeErr = zip_fclose(zf);
        if (closeErr != 0) {
            throw std::runtime_error("CRC 校验或关闭流失败 (" + entryName + "): " + formatZipError(closeErr));
        }
    }

    if (onProgress) {
        onProgress(1.0, "解压完成");
    }
}

void ZipArchive::deleteEntries(const fs::path& zipPath,
                               const std::vector<uint64_t>& entryIndices,
                               ProgressCallback onProgress) {
    if (entryIndices.empty()) {
        return;
    }

    auto za = openZipArchive(zipPath, 0);

    ProgressState progressState;
    progressState.callback = onProgress;
    progressState.statusPrefix = "正在更新压缩包...";

    if (onProgress) {
        zip_register_progress_callback_with_state(za.get(), 0.01, &libzipProgressTrampoline, nullptr, &progressState);
        zip_register_cancel_callback_with_state(za.get(), &libzipCancelTrampoline, nullptr, &progressState);
    }

    for (uint64_t idx : entryIndices) {
        if (zip_delete(za.get(), idx) != 0) {
            throw std::runtime_error("删除条目失败 (索引 " + std::to_string(idx) + "): " + zip_strerror(za.get()));
        }
    }

    closeAndCommit(za);

    if (onProgress) {
        onProgress(1.0, "删除完成");
    }
}

void ZipArchive::testArchive(const fs::path& zipPath,
                             const std::string& password,
                             ProgressCallback onProgress) {
    auto za = openZipArchive(zipPath, ZIP_RDONLY);
    if (!password.empty()) {
        zip_set_default_password(za.get(), password.c_str());
    }

    const zip_int64_t count = zip_get_num_entries(za.get(), 0);
    uint64_t totalBytes = 0;
    for (zip_int64_t i = 0; i < count; ++i) {
        zip_stat_t st;
        zip_stat_init(&st);
        if (zip_stat_index(za.get(), static_cast<zip_uint64_t>(i), 0, &st) == 0 && (st.valid & ZIP_STAT_SIZE)) {
            totalBytes += st.size;
        }
    }

    uint64_t processedBytes = 0;
    constexpr size_t kBufferSize = 64 * 1024;
    std::vector<char> buffer(kBufferSize);

    for (zip_int64_t i = 0; i < count; ++i) {
        zip_stat_t st;
        zip_stat_init(&st);
        if (zip_stat_index(za.get(), static_cast<zip_uint64_t>(i), 0, &st) != 0 || !st.name) {
            throw std::runtime_error("无法读取条目元数据");
        }
        const std::string entryName = normalizeArchivePath(st.name);
        if (entryName.empty() || entryName.back() == '/') {
            continue;
        }

        zip_file_t* zf = zip_fopen_index(za.get(), static_cast<zip_uint64_t>(i), 0);
        if (!zf) {
            throw std::runtime_error("校验失败 (" + entryName + "): " + zip_strerror(za.get()));
        }

        while (true) {
            const zip_int64_t n = zip_fread(zf, buffer.data(), buffer.size());
            if (n < 0) {
                const std::string err = zip_file_strerror(zf);
                zip_fclose(zf);
                throw std::runtime_error("数据损坏或密码错误 (" + entryName + "): " + err);
            }
            if (n == 0) {
                break;
            }
            processedBytes += static_cast<uint64_t>(n);
            if (onProgress) {
                const double ratio = (totalBytes > 0)
                                         ? std::min(1.0, static_cast<double>(processedBytes) / static_cast<double>(totalBytes))
                                         : static_cast<double>(i + 1) / static_cast<double>(std::max<zip_int64_t>(1, count));
                if (!onProgress(ratio, "正在校验: " + entryName)) {
                    zip_fclose(zf);
                    throw std::runtime_error("操作已取消");
                }
            }
        }

        const int closeErr = zip_fclose(zf);
        if (closeErr != 0) {
            throw std::runtime_error("CRC 校验不通过 (" + entryName + "): " + formatZipError(closeErr));
        }
    }

    if (onProgress) {
        onProgress(1.0, "校验通过，压缩包完整无损");
    }
}

}  // namespace minizip
