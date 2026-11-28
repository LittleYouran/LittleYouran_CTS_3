#pragma once

// FAS 工具函数

#include <cctype>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <limits.h>
#include <string>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>
#include <vector>

namespace fas {


namespace FasUtils {

// hook 侧的开关文件: 存在 = 不强制打开 graphics trace

inline bool TouchFile(const char* path) {
    const int fd = open(path, O_WRONLY | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0) return false;
    close(fd);
    return true;
}

inline std::uint64_t NowNs() {
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);
    return static_cast<std::uint64_t>(now.tv_sec) * 1000000000ULL +
           static_cast<std::uint64_t>(now.tv_nsec);
}

inline std::uint64_t FileMtimeNs(const char* path) {
    struct stat info {};
    if (stat(path, &info) != 0) return 0;
    return static_cast<std::uint64_t>(info.st_mtim.tv_sec) * 1000000000ULL +
           static_cast<std::uint64_t>(info.st_mtim.tv_nsec);
}

inline bool FileWrite(const char* path, const char* content, const std::size_t length) {
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0 && errno == EACCES) {
        // 部分 sysfs 节点默认 0444, 放开权限再试一次
        // (不补 O_CREAT: 这些节点本来就必须存在, 创建出来反而是错的)
        chmod(path, 0644);
        fd = open(path, O_WRONLY | O_CLOEXEC);
    }
    if (fd < 0) return false;

    const ssize_t written = write(fd, content, length);
    close(fd);
    return written == static_cast<ssize_t>(length);
}

inline bool FileWrite(const char* path, const int value) {
    char text[16];
    const int length = snprintf(text, sizeof(text), "%d", value);
    return FileWrite(path, text, static_cast<std::size_t>(length));
}

inline int ReadInt(const char* path, const int fallback) {
    char buffer[32] = {};
    const int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return fallback;

    const ssize_t length = read(fd, buffer, sizeof(buffer) - 1);
    close(fd);
    if (length <= 0) return fallback;

    char* end = nullptr;
    const long value = strtol(buffer, &end, 10);
    if (end == buffer) return fallback;
    return static_cast<int>(value);
}

inline std::string ReadText(const char* path) {
    const int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return {};

    // 分块读全文件，上限 64KB
    std::string content;
    char chunk[4096];
    for (;;) {
        const ssize_t length = read(fd, chunk, sizeof(chunk));
        if (length <= 0) break;
        content.append(chunk, static_cast<std::size_t>(length));
        if (content.size() > 65536) break;
    }
    close(fd);

    while (!content.empty() && (content.back() == '\n' || content.back() == '\r' ||
                                content.back() == ' '))
        content.pop_back();
    return content;
}

inline bool FilesDiffer(const std::string& a, const std::string& b) {
    FILE* fa = fopen(a.c_str(), "rb");
    if (!fa) return true;
    FILE* fb = fopen(b.c_str(), "rb");
    if (!fb) {
        fclose(fa);
        return true;
    }

    fseek(fa, 0, SEEK_END);
    const long la = ftell(fa);
    fseek(fa, 0, SEEK_SET);
    fseek(fb, 0, SEEK_END);
    const long lb = ftell(fb);
    fseek(fb, 0, SEEK_SET);

    bool differ = la != lb;
    for (long offset = 0; !differ && offset < la; offset += 65536) {
        char bufA[65536];
        char bufB[65536];
        const std::size_t chunk =
            static_cast<std::size_t>(offset + 65536 <= la ? 65536 : la - offset);
        if (fread(bufA, 1, chunk, fa) != chunk ||
            fread(bufB, 1, chunk, fb) != chunk) {
            differ = true;
            break;
        }
        if (memcmp(bufA, bufB, chunk) != 0) differ = true;
    }

    fclose(fa);
    fclose(fb);
    return differ;
}

inline std::vector<pid_t> FindProcesses(const char* name) {
    std::vector<pid_t> found;
    DIR* proc = opendir("/proc");
    if (!proc) return found;

    dirent* entry = nullptr;
    while ((entry = readdir(proc))) {
        if (entry->d_name[0] < '0' || entry->d_name[0] > '9') continue;

        // 用 cmdline 而不是 comm: comm 只有 15 字符, 长包名会被截断。
        // cmdline 可能是 "/system/bin/xxx" 全路径, 取最后一段再比。
        char path[64];
        snprintf(path, sizeof(path), "/proc/%s/cmdline", entry->d_name);
        FILE* file = fopen(path, "rb");
        if (!file) continue;

        char process[256] = {};
        const std::size_t length = fread(process, 1, sizeof(process) - 1, file);
        fclose(file);
        if (length == 0) continue;
        process[length] = '\0';   // cmdline 用 \0 分隔, 第一段就是进程名

        const char* base = strrchr(process, '/');
        base = base ? base + 1 : process;
        if (strcmp(base, name) == 0) found.push_back(atoi(entry->d_name));
    }
    closedir(proc);
    return found;
}

inline pid_t FindProcess(const char* name) {
    const std::vector<pid_t> all = FindProcesses(name);
    return all.empty() ? 0 : all.front();
}

inline bool CopyFile(const std::string& from, const std::string& to) {
    FILE* source = fopen(from.c_str(), "rb");
    if (!source) return false;

    FILE* target = fopen(to.c_str(), "wb");
    if (!target) {
        fclose(source);
        return false;
    }

    char buffer[16384];
    std::size_t length = 0;
    while ((length = fread(buffer, 1, sizeof(buffer), source)) > 0)
        fwrite(buffer, 1, length, target);

    const bool ok = !ferror(target) && !ferror(source);
    fclose(target);
    fclose(source);
    return ok;
}

inline std::string SelfDirectory() {
    char path[PATH_MAX] = {};
    const ssize_t length = readlink("/proc/self/exe", path, sizeof(path) - 1);
    if (length <= 0) return ".";
    path[length] = '\0';
    const char* slash = strrchr(path, '/');
    return slash ? std::string(path, slash - path) : std::string(".");
}

inline std::string ReadMode(const std::string& path) {
    std::string value;
    FILE* file = fopen(path.c_str(), "r");
    if (file) {
        char buffer[64] = {};
        if (fgets(buffer, sizeof(buffer), file) != nullptr) value = buffer;
        fclose(file);
    }

    std::size_t begin = 0;
    std::size_t end = value.size();
    while (begin < end && isspace(static_cast<unsigned char>(value[begin]))) ++begin;
    while (end > begin && isspace(static_cast<unsigned char>(value[end - 1]))) --end;
    value = value.substr(begin, end - begin);

    for (const char* mode : {"powersave", "balance", "performance", "fast"})
        if (value == mode) return mode;
    return "balance";
}

}

}  // namespace fas
