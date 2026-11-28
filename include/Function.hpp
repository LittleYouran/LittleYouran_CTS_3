#pragma once

#include <mntent.h>

#include "JsonConfig.hpp"
#include "Config.hpp"
#include "Utils.hpp" 
#include "Logger.hpp"

// Config 的各命名空间别名由 Config.hpp 统一提供

class Function {
private:
    static constexpr const char* qcomGpuPath = "/sys/class/kgsl/kgsl-3d0/";
    static constexpr const char* easSchedPath = "/proc/sys/kernel/sched_energy_aware";
    
    Utils utils;
    Logger logger;

    // 内核 5.15 起，部分 CFS 调优参数由 /proc/sys/kernel 迁移到 debugfs/sched。
    // 旧路径不存在时按挂载表定位 debugfs，再回退到常见挂载点。
    std::string findCfsDebugPath() const {
        FILE* mounts = setmntent("/proc/self/mounts", "r");
        if (mounts) {
            struct mntent entry{};
            char buffer[4096];
            while (getmntent_r(mounts, &entry, buffer, sizeof(buffer))) {
                if (strcmp(entry.mnt_type, "debugfs") != 0) continue;
                const std::string path = std::string(entry.mnt_dir) + "/sched";
                if (access(path.c_str(), F_OK) == 0) {
                    endmntent(mounts);
                    return path;
                }
            }
            endmntent(mounts);
        }
        for (const char* path : { "/sys/kernel/debug/sched", "/d/sched" }) {
            if (access(path, F_OK) == 0) return path;
        }
        return {};
    }

    // debugfs 下的节点名不带 sched_ 前缀（latency_ns 等），故分两段拼接。
    void writeCfsParam(const char* name, const char* value) {
        std::string path = std::string("/proc/sys/kernel/sched_") + name;
        if (access(path.c_str(), F_OK) != 0) {
            const std::string debugPath = findCfsDebugPath();
            if (debugPath.empty()) return;
            path = debugPath + "/" + name;
        }
        utils.FileWrite(path.c_str(), value);
    }

    // 写单个 EEVDF 节点
    void writeEevdfParam(const std::string& schedDir, const char* node, const int value) {
        if (value < 0) return;              // 未配置
        const std::string path = schedDir + "/" + node;
        if (access(path.c_str(), F_OK) != 0) return;   // 节点不存在
        char text[16];
        FastSnprintf(text, sizeof(text), "%d", value);
        utils.FileWrite(path.c_str(), text);
    }

public:
    void AllFunC() {
        cpusetFunction();
        disableGpuBoost();
        CfsSchedOpt();
        EevdfOpt();
    }

    void CloseAllFunC() {
        char cpuOnline[64] = { 0 };
        utils.readString("/sys/devices/system/cpu/online", cpuOnline, sizeof(cpuOnline) - 1);
        if (cpuOnline[0] != '\0') {
            char* nl = strchr(cpuOnline, '\n');
            if (nl) *nl = '\0';
            const char* all = cpuOnline;   // 形如 "0-7"
            utils.FileWrite("/dev/cpuset/top-app/cpus", all);
            utils.FileWrite("/dev/cpuset/foreground/cpus", all);
            utils.FileWrite("/dev/cpuset/background/cpus", all);
            utils.FileWrite("/dev/cpuset/system-background/cpus", all);
            utils.FileWrite("/dev/cpuset/restricted/cpus", all);
            logger.Debug("Cpuset 恢复默认: %s", all);
        }

        if (checkQcom()) {
            const int levels = utils.readInt("/sys/class/kgsl/kgsl-3d0/num_pwrlevels");
            if (levels > 0) {
                const int lowestLevel = levels - 1;
                utils.WriteInt("/sys/class/kgsl/kgsl-3d0/default_pwrlevel", lowestLevel);
                utils.WriteInt("/sys/class/kgsl/kgsl-3d0/min_pwrlevel", lowestLevel);
            }
            utils.WriteInt("/sys/class/kgsl/kgsl-3d0/max_pwrlevel", 0);
        }

        utils.FileWrite("/proc/sys/kernel/sched_schedstats", "0");
        writeCfsParam("latency_ns", "6000000");
        writeCfsParam("migration_cost_ns", "500000");
        writeCfsParam("min_granularity_ns", "1000000");
        writeCfsParam("wakeup_granularity_ns", "1000000");
        writeCfsParam("nr_migrate", "32");
        utils.FileWrite("/proc/sys/kernel/sched_util_clamp_min", "0");
        utils.FileWrite("/proc/sys/kernel/sched_util_clamp_max", "1024");
        if (checkEasSched()) {
            utils.FileWrite("/proc/sys/kernel/sched_energy_aware", "1");
        }
        logger.Debug("CFS 调度器参数恢复默认");

        logger.Info("已关闭附加优化");
    }
    
    void cpusetFunction() {
        if (!Cpuset::enable) return;
        utils.FileWrite("/dev/cpuset/top-app/cpus", Cpuset::top_app);
        utils.FileWrite("/dev/cpuset/foreground/cpus", Cpuset::foreground);
        utils.FileWrite("/dev/cpuset/background/cpus", Cpuset::background);
        utils.FileWrite("/dev/cpuset/system-background/cpus", Cpuset::system_background);
        utils.FileWrite("/dev/cpuset/restricted/cpus", Cpuset::restricted);

        logger.Debug("top_app: %s", Cpuset::top_app.c_str());
        logger.Debug("foreground: %s", Cpuset::foreground.c_str());
        logger.Debug("background: %s", Cpuset::background.c_str());
        logger.Debug("system_background: %s", Cpuset::system_background.c_str());
        logger.Debug("restricted: %s", Cpuset::restricted.c_str());

        // 只在首次应用时提示
        static bool announced = false;
        if (!announced) {
            logger.Info("CpuSet调整完毕");
            announced = true;
        }
    }

    
    void disableGpuBoost() {
        if (!checkQcom() || !DisableGpuBoost::enable) return;
        const int buff = utils.readInt("/sys/class/kgsl/kgsl-3d0/num_pwrlevels");
        const int minPwrlvl = buff - 1;
        utils.WriteInt("/sys/class/kgsl/kgsl-3d0/default_pwrlevel", minPwrlvl);
        utils.WriteInt("/sys/class/kgsl/kgsl-3d0/min_pwrlevel", minPwrlvl);
    
        utils.FileWrite("/sys/class/kgsl/kgsl-3d0/max_pwrlevel", "0");
        utils.FileWrite("/sys/class/kgsl/kgsl-3d0/thermal_pwrlevel", "0");   
        utils.FileWrite("/sys/class/kgsl/kgsl-3d0/throttling", "0");
        utils.FileWrite("/sys/class/kgsl/kgsl-3d0/force_bus_on", "0");
        utils.FileWrite("/sys/class/kgsl/kgsl-3d0/force_clk_on", "0");
        utils.FileWrite("/sys/class/kgsl/kgsl-3d0/force_no_nap", "0");
        utils.FileWrite("/sys/class/kgsl/kgsl-3d0/force_rail_on", "0");     
        utils.FileWrite("/sys/class/kgsl/kgsl-3d0/bus_split", "1"); 

        logger.Debug("default_pwrlevel调整为: %d", minPwrlvl);
        logger.Debug("min_pwrlevel调整为: %d", minPwrlvl);
        logger.Debug("max_pwrlevel调整为: 0");
        logger.Debug("thermal_pwrlevel调整为: 0");
        logger.Debug("throttling调整为: 0");
        logger.Debug("force_bus_on调整为: 0");
        logger.Debug("force_clk_on调整为: 0");
        logger.Debug("force_no_nap调整为: 0");
        logger.Debug("force_rail_on调整为: 0");
        logger.Debug("bus_split调整为: 1");

        static bool announced = false;
        if (!announced) {
            logger.Info("高通GPU已优化完毕");
            announced = true;
        }
    }

    void CfsSchedOpt() {
        if (!Scheduler::enable) return;
        // 只在首次应用时提示
        static bool announced = false;
        utils.FileWrite("/proc/sys/kernel/sched_schedstats", Scheduler::Sched_schedstats ? "1" : "0");
        writeCfsParam("latency_ns", Scheduler::Sched_latency_ns.c_str());
        writeCfsParam("migration_cost_ns", Scheduler::Sched_migration_cost_ns.c_str());
        writeCfsParam("min_granularity_ns", Scheduler::Sched_min_granularity_ns.c_str());
        writeCfsParam("wakeup_granularity_ns", Scheduler::Sched_wakeup_granularity_ns.c_str());
        writeCfsParam("nr_migrate", Scheduler::Sched_nr_migrate.c_str());
        utils.FileWrite("/proc/sys/kernel/sched_util_clamp_min", Scheduler::Sched_util_clamp_min);
        utils.FileWrite("/proc/sys/kernel/sched_util_clamp_max", Scheduler::Sched_util_clamp_max);
        
        if (checkEasSched()) {
            utils.FileWrite("/proc/sys/kernel/sched_energy_aware", Scheduler::Sched_energy_aware ? "1" : "0");
            if (!announced)
                logger.Info(Scheduler::Sched_energy_aware ? "已开启EAS调度器" : "已关闭EAS调度器");
        } else
            logger.Error("您的设备并不支持EAS调度器");

        logger.Debug("Sched_energy_aware调整为: %s", Scheduler::Sched_energy_aware ? "开启" : "关闭");
        logger.Debug("Sched_schedstats调整为: %s", Scheduler::Sched_schedstats ? "开启" : "关闭");
        logger.Debug("Sched_latency_ns调整为: %s", Scheduler::Sched_latency_ns.c_str());
        logger.Debug("Sched_migration_cost_ns调整为: %s", Scheduler::Sched_migration_cost_ns.c_str());
        logger.Debug("Sched_wakeup_granularity_ns调整为: %s", Scheduler::Sched_wakeup_granularity_ns.c_str());
        logger.Debug("Sched_nr_migrate调整为: %s", Scheduler::Sched_nr_migrate.c_str());
        logger.Debug("Sched_util_clamp_min调整为: %s", Scheduler::Sched_util_clamp_min.c_str());
        logger.Debug("Sched_util_clamp_max调整为: %s", Scheduler::Sched_util_clamp_max.c_str());

        if (!announced) {
            logger.Info("调度器参数已优化完毕");
            announced = true;
        }
    }

    // 左节点名，右配置键
    void EevdfOpt() {
        if (!Eevdf::enable) return;              // 开关关闭
        const std::string schedDir = findCfsDebugPath();
        if (schedDir.empty()) return;            // 无 EEVDF

        writeEevdfParam(schedDir, "base_slice_ns",      Eevdf::base_slice_ns);
        writeEevdfParam(schedDir, "migration_cost_ns",  Eevdf::migration_cost_ns);
        writeEevdfParam(schedDir, "nr_migrate",         Eevdf::nr_migrate);
        writeEevdfParam(schedDir, "tunable_scaling",    Eevdf::tunable_scaling);
        writeEevdfParam(schedDir, "latency_warn_once",  Eevdf::latency_warn_once);
        writeEevdfParam(schedDir, "latency_warn_ms",    Eevdf::latency_warn_ms);
        writeEevdfParam(schedDir, "verbose",            Eevdf::verbose);
    }

    bool checkQcom() const {
        return (!access(qcomGpuPath, F_OK));
    }
private:
    bool checkEasSched() const {
        return (!access(easSchedPath, F_OK));
    }
};