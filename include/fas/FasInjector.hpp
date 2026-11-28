#pragma once

#include "FasLogger.hpp"
#include "FasUtils.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <sys/wait.h>
#include <unistd.h>

namespace fas {

class HookInjector {
public:
    HookInjector(FasLogger& logger, const std::string& directory)
        : logger_(logger), directory_(directory),
          hookPath_(std::getenv("FAS_HOOK_PATH") ?
                        std::getenv("FAS_HOOK_PATH") : "") {}

    void start() {
        const int sf = FasUtils::FindProcess("surfaceflinger");
        if (sf <= 0) {
            logger_.Error("找不到 surfaceflinger，跳过 Hook 注入");
            return;
        }

        if (sfPid_ > 0 && sfPid_ != sf) {
            logger_.Warn("SurfaceFlinger 已重启（%d -> %d）", sfPid_, sf);
            injected_ = false;
        }
        sfPid_ = sf;

        if (!live(sf)) {
            logger_.Error("SurfaceFlinger 进程已变化");
            return;
        }
        if (hasModule(sf, "libfas_hook.so")) {
            injected_ = true;
            runInjector(sf, "fas_hook_disable");
            return;
        }
        injected_ = false;

        if (!hookVisible(sf)) return;
        if (!runInjector(sf, "fas_hook_init")) return;
        injected_ = true;
    }

    bool setActive(const bool active) {
        const int sf = FasUtils::FindProcess("surfaceflinger");
        if (sf <= 0 || !live(sf)) {
            logger_.Error("SurfaceFlinger 不可用");
            return false;
        }
        if (sfPid_ > 0 && sfPid_ != sf) injected_ = false;
        sfPid_ = sf;
        if (!hasModule(sf, "libfas_hook.so")) {
            injected_ = false;
            if (!hookVisible(sf)) return false;
            if (!runInjector(sf, "fas_hook_init")) return false;
            injected_ = true;
        } else {
            injected_ = true;
        }
        return runInjector(sf, active ? "fas_hook_enable" :
                                        "fas_hook_disable");
    }

private:
    static bool live(const int pid) {
        char path[64];
        snprintf(path, sizeof(path), "/proc/%d/comm", pid);
        FILE* file = fopen(path, "rb");
        if (!file) return false;

        char comm[32] = {};
        const bool ok = fgets(comm, sizeof(comm), file) != nullptr;
        fclose(file);
        if (!ok) return false;
        comm[strcspn(comm, "\r\n")] = '\0';
        return strcmp(comm, "surfaceflinger") == 0;
    }

    static bool hasModule(const int pid, const char* needle) {
        char path[64];
        snprintf(path, sizeof(path), "/proc/%d/maps", pid);
        FILE* file = fopen(path, "rb");
        if (!file) return false;

        bool found = false;
        char line[1024];
        while (!found && fgets(line, sizeof(line), file))
            found = strstr(line, needle) != nullptr;
        fclose(file);
        return found;
    }

    bool hookVisible(const int pid) {
        if (hookPath_.empty() || hookPath_.front() != '/' ||
            hookPath_.find_first_of("'\r\n") != std::string::npos) {
            logger_.Error("FAS_HOOK_PATH 未准备或无效");
            return false;
        }
        const std::string path =
            "/proc/" + std::to_string(pid) + "/root" + hookPath_;
        if (access(path.c_str(), R_OK) != 0) {
            logger_.Error("SurfaceFlinger 无法访问 Hook: %s", hookPath_.c_str());
            return false;
        }
        return true;
    }

    bool runInjector(const int pid, const char* entry) {
        if (!hookVisible(pid)) return false;
        std::string command =
            "'" + directory_ + "/fas-injector' -p " + std::to_string(pid) +
            " -l '" + hookPath_ + "' -s '" + entry + "'";
        if (strcmp(entry, "fas_hook_init") == 0) command += " -k";
        command += " 2>&1";
        FILE* pipe = popen(command.c_str(), "r");
        if (!pipe) {
            logger_.Error("无法启动 fas-injector");
            return false;
        }

        char line[512];
        while (fgets(line, sizeof(line), pipe)) {
            line[strcspn(line, "\r\n")] = '\0';
            logger_.Info("注入: %s", line);
        }

        const int status = pclose(pipe);
        if (status == -1 || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
            logger_.Error("Hook 注入失败（status=%d）", status);
            return false;
        }
        logger_.Info("Hook 已执行 %s（pid=%d）", entry, pid);
        return true;
    }

    FasLogger& logger_;
    std::string directory_;
    std::string hookPath_;
    int sfPid_ = 0;
    bool injected_ = false;
};

}  // namespace fas
