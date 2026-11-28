#pragma once

#include "PackageDb.hpp"
#include "Logger.hpp"
#include "Utils.hpp"

#include <cstring>
#include <ctime>
#include <poll.h>
#include <signal.h>
#include <string>
#include <sys/syscall.h>
#include <unistd.h>
#include <unordered_set>
#include <vector>

class OplusPackages {
private:
    static constexpr const char* databasePath1 =
        "/data/data/com.oplus.cosa/databases/db_game_database";
    static constexpr const char* databasePath2 =
        "/data/user_de/0/com.oplus.cosa/databases/db_game_database";

public:
    static bool databaseAvailable() {
        return access(databasePath1, F_OK) == 0 || access(databasePath2, F_OK) == 0;
    }

    bool load(std::vector<std::string>& packages, Utils& utils, Logger& logger) const {
        const char* database = nullptr;
        if (access(databasePath1, F_OK) == 0) database = databasePath1;
        else if (access(databasePath2, F_OK) == 0) database = databasePath2;
        if (database == nullptr) return false;

        std::vector<char> output;
        if (!PackageDb::query(database, "SELECT package_name FROM PackageConfigBean;",
                              utils, output)) {
            return false;
        }

        packages.clear();
        std::unordered_set<std::string> seen;
        const char* begin = output.data();
        const char* end = begin + output.size();
        while (begin < end) {
            const char* newline = static_cast<const char*>(memchr(begin, '\n', end - begin));
            const char* lineEnd = newline ? newline : end;
            while (lineEnd > begin && (lineEnd[-1] == '\r' || lineEnd[-1] == ' ' || lineEnd[-1] == '\t')) {
                --lineEnd;
            }

            if (lineEnd > begin) {
                std::string package(begin, lineEnd);
                if (package.rfind("com.oplus.", 0) != 0 &&
                    package.rfind("oplus.cosa.", 0) != 0 &&
                    seen.insert(package).second) {
                    packages.emplace_back(std::move(package));
                }
            }

            if (!newline) break;
            begin = newline + 1;
        }

        if (packages.empty()) return false;
        logger.Info("从 Oplus 检测到包名 (%u 个)",
                    static_cast<unsigned>(packages.size()));
        return true;
    }
};

class OnePlus {
public:
    ~OnePlus() { closePidFd(); }

    bool Init() {
        governor_ = detectGovernor();
        if (governor_.empty()) return false;

        std::vector<std::string> packages;
        if (!packageSource_.load(packages, utils_, logger_)) return false;
        rebuild(std::move(packages));
        return !storage_.empty();
    }

    void rebuild(std::vector<std::string>&& packages) {
        storage_ = std::move(packages);
        names_.clear();
        names_.reserve(storage_.size());
        for (const std::string& pkg : storage_) {
            names_.emplace(pkg);
        }
    }

    bool supports(const std::string& processName) const {
        const std::string_view pkg(processName);
        const size_t suffix = pkg.find(':');
        const std::string_view base =
            suffix == std::string_view::npos ? pkg : pkg.substr(0, suffix);
        return names_.count(base) != 0;
    }

    bool available() const { return !governor_.empty(); }

    // 记录游戏进程
    void trackGame(const std::string& package, const int pid) {
        if (pid <= 0 || package.empty()) return;
        if (gamePackage_ == package && gamePid_ == pid) return;
        closePidFd();
        gamePackage_ = package;
        gamePid_ = pid;
        pidFd_ = openPidFd(pid);
        visCheckNs_ = 0;
    }

    // 游戏是否存活
    bool gameAlive() const {
        if (gamePid_ <= 0) return false;
        if (pidFd_ >= 0) {
            struct pollfd pfd = { pidFd_, POLLIN, 0 };
            return poll(&pfd, 1, 0) == 0;   // 无事件即存活
        }
        return kill(gamePid_, 0) == 0;
    }

    // 是否需要风驰
    bool shouldActivate(const std::string& foreground) {
        if (supports(foreground)) return true;
        if (gamePackage_.empty() || !gameAlive()) return false;
        return gameVisible();   // 小窗挂着
    }

    void setActive(bool enable) {
        if (active_ == enable) return;
        active_ = enable;

        char command[128];
        FastSnprintf(command, sizeof(command),
            "resetprop -n persist.sys.horae.enable %d", enable ? 1 : 0);
        utils_.exec(command);
        utils_.exec(enable ? "start horae" : "stop horae");
        logger_.Info(enable ? "风驰 horae 已开启" : "风驰 horae 已关闭");
    }

    bool active() const { return active_; }

    const std::string& getGovernor() const {
        return governor_;
    }

    std::vector<std::string> packages() const {
        return storage_;
    }

private:
    static constexpr const char* availableGovernorsPath =
        "/sys/devices/system/cpu/cpufreq/policy0/scaling_available_governors";

    // 可见性缓存 2 秒
    static constexpr std::uint64_t kVisCacheNs = 2000000000ULL;

    Utils utils_;
    Logger logger_;
    OplusPackages packageSource_;
    std::vector<std::string> storage_;
    std::unordered_set<std::string_view> names_;
    std::string governor_;
    bool active_ = false;

    std::string gamePackage_;
    int gamePid_ = -1;
    int pidFd_ = -1;
    std::uint64_t visCheckNs_ = 0;
    bool visResult_ = false;

    static std::uint64_t monoNs() {
        struct timespec ts {};
        clock_gettime(CLOCK_MONOTONIC, &ts);
        return static_cast<std::uint64_t>(ts.tv_sec) * 1000000000ULL +
               static_cast<std::uint64_t>(ts.tv_nsec);
    }

    // 开 pidfd（5.3+）
    static int openPidFd(const int pid) {
#ifdef SYS_pidfd_open
        return static_cast<int>(syscall(SYS_pidfd_open, pid, 0));
#else
        (void)pid;
        return -1;
#endif
    }

    void closePidFd() {
        if (pidFd_ >= 0) {
            close(pidFd_);
            pidFd_ = -1;
        }
    }

    // 窗口是否可见
    bool gameVisible() {
        const std::uint64_t now = monoNs();
        if (visCheckNs_ != 0 && now - visCheckNs_ < kVisCacheNs)
            return visResult_;
        visCheckNs_ = now;

        // 只认 isVisible=true 的窗口，后台图层会残留
        char command[320];
        char buffer[32] = {0};
        FastSnprintf(command, sizeof(command),
            "dumpsys window windows 2>/dev/null "
            "| awk '/Window #/{w=$0} /isVisible=true/{print w}' "
            "| grep -c '%s'",
            gamePackage_.c_str());
        utils_.popenRead(command, buffer, sizeof(buffer) - 1);
        visResult_ = Fastatoi(buffer) > 0;
        return visResult_;
    }

    std::string detectGovernor() {
        char governors[512] = {0};
        const size_t length = utils_.readString(availableGovernorsPath, governors,
                                                sizeof(governors) - 1);
        if (length == 0) return {};
        if (std::strstr(governors, "hmbird")) return "hmbird";
        if (std::strstr(governors, "scx")) return "scx";
        return {};
    }
};