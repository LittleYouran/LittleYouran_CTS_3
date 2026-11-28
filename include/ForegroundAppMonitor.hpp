#pragma once

#include "Logger.hpp"
#include "Utils.hpp"

#include <atomic>
#include <functional>
#include <poll.h>
#include <string>
#include <thread>
#include <unordered_set>

class ForegroundAppMonitor {
public:
    using Callback = std::function<void(const std::string&)>;
    using EmptyCallback = std::function<void()>;
    using TrackedFn = std::function<bool(const std::string&)>;

    void start(Callback callback, TrackedFn tracked = {}, EmptyCallback pidsCallback = {}) {
        callback_ = std::move(callback);
        trackedFn_ = std::move(tracked);
        pidsCallback_ = std::move(pidsCallback);
        running_.store(true, std::memory_order_relaxed);
        std::thread(&ForegroundAppMonitor::monitorTask, this).detach();
    }

    std::string currentPackage() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return currentPackage_;
    }

    // 当前前台 pid
    int currentPid() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return currentPid_;
    }

private:
    static constexpr const char* topAppProcs =
        "/dev/cpuset/top-app/cgroup.procs";
    static constexpr const char* topAppDirectory =
        "/dev/cpuset/top-app";

    static bool isIgnoredShell(const std::string& process) {
        static constexpr const char* kIgnoredPrefixes[] = {
            "com.coloros.assistantscreen",
            "com.coloros.smartsidebar",
            "com.android.systemui",
            "com.coloros.screenrecorder",
        };
        for (const char* prefix : kIgnoredPrefixes) {
            if (process.rfind(prefix, 0) == 0) return true;
        }
        return false;
    }

    Utils utils_;
    Logger logger_;
    Callback callback_;
    EmptyCallback pidsCallback_;
    TrackedFn trackedFn_;
    std::atomic<bool> running_{false};
    mutable std::mutex mutex_;
    std::unordered_set<int> topAppPids_;
    std::string currentPackage_;
    int currentPid_ = -1;
    int detectedPid_ = -1;

    static bool looksLikePackage(const std::string& process) {
        if (process.empty() || process.find('.') == std::string::npos ||
            process.find('/') != std::string::npos ||
            process.find(' ') != std::string::npos) {
            return false;
        }
        return std::isalpha(static_cast<unsigned char>(process[0])) != 0;
    }

    std::unordered_set<int> readPidSet() {
        std::unordered_set<int> pids;
        char content[8192] = {0};
        const size_t length = utils_.readString(topAppProcs, content, sizeof(content) - 1);
        const char* cursor = content;
        const char* end = content + length;
        while (cursor < end) {
            while (cursor < end && std::isspace(static_cast<unsigned char>(*cursor))) ++cursor;
            if (cursor >= end) break;
            char* numberEnd = nullptr;
            const long pid = std::strtol(cursor, &numberEnd, 10);
            if (numberEnd == cursor) break;
            if (pid > 0) pids.insert(static_cast<int>(pid));
            cursor = numberEnd;
        }
        return pids;
    }

    struct Candidate {
        std::string process;
        bool mainProcess = false;
        bool tracked = false;
        int pid = -1;
    };

    std::string detectPackage(const std::unordered_set<int>& pids) {
        Candidate bestTracked;
        Candidate bestNormal;
        for (const int pid : pids) {
            char path[64];
            FastSnprintf(path, sizeof(path), "/proc/%d/cmdline", pid);
            char command[512] = {0};
            const size_t length = utils_.readString(path, command, sizeof(command) - 1);
            if (length == 0) continue;

            std::string process(command, strnlen(command, length));
            if (!looksLikePackage(process) || isIgnoredShell(process)) continue;

            Candidate cand;
            cand.process = process;
            cand.mainProcess = process.find(':') == std::string::npos;
            cand.tracked = trackedFn_ ? trackedFn_(process) : false;
            cand.pid = pid;

            Candidate& slot = cand.tracked ? bestTracked : bestNormal;
            if (slot.process.empty() ||
                (cand.mainProcess && !slot.mainProcess) ||
                (cand.mainProcess == slot.mainProcess && cand.pid > slot.pid)) {
                slot = cand;
            }
        }
        const Candidate& best =
            bestTracked.process.empty() ? bestNormal : bestTracked;
        detectedPid_ = best.pid;
        return best.process;
    }

    bool packagePresent(const std::unordered_set<int>& pids,
                       const std::string& package) {
        if (package.empty()) return false;
        for (const int pid : pids) {
            char path[64];
            FastSnprintf(path, sizeof(path), "/proc/%d/cmdline", pid);
            char command[512] = {0};
            const size_t length = utils_.readString(path, command, sizeof(command) - 1);
            if (length == 0) continue;
            const std::string process(command, strnlen(command, length));
            if (process == package) return true;
            const size_t suffix = process.find(':');
            if (suffix != std::string::npos && process.substr(0, suffix) == package) {
                return true;
            }
        }
        return false;
    }

    void publishIfChanged() {
        const auto newPids = readPidSet();

        // top-app 的 pid 集合没变就什么都不用做。
        // 500ms 定时轮询只在「集合变了」时才展开，否则光是给十几个进程
        // 读 /proc/<pid>/cmdline 就能吃掉 0.5% CPU。
        if (!currentPackage_.empty() && newPids == topAppPids_) return;

        std::unordered_set<int> added;
        for (const int pid : newPids) {
            if (topAppPids_.find(pid) == topAppPids_.end()) added.insert(pid);
        }

        std::string current;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            current = currentPackage_;
        }

        if (!current.empty() && packagePresent(newPids, current) &&
            trackedFn_ && trackedFn_(current)) {
            topAppPids_ = newPids;
            // 同包，进程集合变了
            if (pidsCallback_) pidsCallback_();
            return;
        }

        std::string package = detectPackage(added.empty() ? newPids : added);
        // 解析落在已退出的进程上，退回全量判定
        if (package.empty() || !packagePresent(newPids, package)) {
            package = detectPackage(newPids);
        }
        topAppPids_ = newPids;
        if (package.empty() || package == current) {
            // 同包，进程集合变了
            if (pidsCallback_) pidsCallback_();
            return;
        }

        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (package == currentPackage_) return;
            currentPackage_ = package;
            currentPid_ = detectedPid_;
        }
        if (callback_) {
            callback_(package);
        }
    }

    void monitorTask() {
        publishIfChanged();
        const int fd = inotify_init1(IN_CLOEXEC);
        if (fd < 0) {
            logger_.Warn("前台监控: inotify 初始化失败");
            return;
        }
        // 同时盯文件和目录：cgroupfs 上文件级事件在部分内核缺失，
        // 目录级（IN_CREATE/IN_MOVED_TO）通常还有，两个都挂上。
        const int wd = inotify_add_watch(fd, topAppProcs,
            IN_MODIFY | IN_CLOSE_WRITE | IN_ATTRIB);
        const int dirWd = inotify_add_watch(fd, topAppDirectory,
            IN_MODIFY | IN_CLOSE_WRITE | IN_ATTRIB | IN_MOVED_TO | IN_CREATE);
        if (wd < 0 && dirWd < 0) {
            logger_.Error("前台监控: cgroup 不可监听，前台检测不可用");
            close(fd);
            return;
        }

        // 纯事件驱动：阻塞在 read 上，有变化才醒，没有任何定时轮询。
        char buffer[4096];
        while (running_.load(std::memory_order_relaxed)) {
            const ssize_t length = read(fd, buffer, sizeof(buffer));
            if (length < 0) {
                if (errno == EINTR) continue;
                break;
            }
            if (length == 0) break;
            publishIfChanged();
        }
        close(fd);
    }
};
