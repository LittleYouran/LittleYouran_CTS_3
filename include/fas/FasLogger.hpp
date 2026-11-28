#pragma once

// FAS 独立日志

#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <mutex>
#include <string>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

namespace fas {


enum class FasLogLevel : std::uint8_t { Debug = 0, Info = 1, Warn = 2, Error = 3 };

class FasLogger {
public:
    static constexpr int kLineMax = 1024;
    static constexpr std::int64_t kRotateSize = 8LL * 1024 * 1024;

    static constexpr const char* kLevelTexts[] = {
        "调试 ->", "信息 ->", "警告 ->", "错误 ->",
    };

    void setPath(const std::string& path) {
        std::lock_guard<std::mutex> lock(mutex_);
        path_ = path;
        if (path_.empty()) return;

        const std::string prev = path_ + ".prev";
        unlink(prev.c_str());
        rename(path_.c_str(), prev.c_str());

        char stamp[24];
        Stamp(stamp, sizeof(stamp));
        if (FILE* file = fopen(path_.c_str(), "w")) {
            fprintf(file, "-------- %sfas 启动 --------\n", stamp);
            fclose(file);
        }
    }

    const std::string& path() const { return path_; }

    void Debug(const char* format, ...) {
        va_list args;
        va_start(args, format);
        Emit(FasLogLevel::Debug, format, args);
        va_end(args);
    }

    void Info(const char* format, ...) {
        va_list args;
        va_start(args, format);
        Emit(FasLogLevel::Info, format, args);
        va_end(args);
    }

    void Warn(const char* format, ...) {
        va_list args;
        va_start(args, format);
        Emit(FasLogLevel::Warn, format, args);
        va_end(args);
    }

    void Error(const char* format, ...) {
        va_list args;
        va_start(args, format);
        Emit(FasLogLevel::Error, format, args);
        va_end(args);
    }

private:
    void Emit(const FasLogLevel level, const char* format, va_list args) {
        char stamp[24];
        Stamp(stamp, sizeof(stamp));

        char line[kLineMax];
        const int head = snprintf(
            line, sizeof(line), "%s%s ", stamp,
            kLevelTexts[static_cast<int>(level)]);
        if (head < 0) return;
        vsnprintf(line + head, sizeof(line) - static_cast<std::size_t>(head), format,
                  args);

        std::lock_guard<std::mutex> lock(mutex_);
        if (level >= FasLogLevel::Warn || path_.empty())
            fprintf(stderr, "%s\n", line);
        Submit(line);
    }

    void Submit(const char* line) {
        if (path_.empty()) return;

        struct stat info {};
        if (stat(path_.c_str(), &info) == 0 && info.st_size > kRotateSize)
            rename(path_.c_str(), (path_ + ".old").c_str());

        FILE* file = fopen(path_.c_str(), "a");
        if (!file) return;
        fwrite(line, 1, strlen(line), file);
        fputc('\n', file);
        fclose(file);
    }

    static void Stamp(char* buffer, const std::size_t size) {
        const time_t now = time(nullptr);
        struct tm local {};
        localtime_r(&now, &local);
        strftime(buffer, size, "%Y-%m-%d %H:%M:%S ", &local);
    }

    std::mutex mutex_;
    std::string path_;
};

}  // namespace fas