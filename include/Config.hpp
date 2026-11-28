#pragma once 

#include <iostream>
#include <fstream>
#include <string>
#include <atomic>
#include <mutex>
#include <stdexcept>
#include "Json/string.hpp"
#include "Json/json.h"
#include "Logger.hpp"

using string_t = qlib::string_t;
using bool_t = qlib::bool_t;

using std::ifstream;

namespace Config {
    namespace Meta {
        string_t name;
        int version = -1;
        string_t author;
        string_t loglevel;
    }
    
    namespace Policy {
        int CpuPolicy [4] = { -1, -1, -1, -1 }; 
    }

    namespace Cpuset {
        bool enable = false;
        string_t top_app;
        string_t foreground;
        string_t background;
        string_t system_background;
        string_t restricted;
    }

    namespace LaunchBoost {
        bool enable = false;
        int boost_rate_limit_ms;
        string_t BoostFreq[4];  
    }

    namespace DisableGpuBoost {
        bool enable = false;
    }

    // 三个调频引擎开关
    namespace Fas {
        bool enable = true;
    }

    namespace Fengchi {
        bool enable = true;
    }

    namespace Feas {
        bool enable = true;
    }

    namespace Scheduler {
        bool enable = false;
        bool Sched_energy_aware = false;
        bool Sched_schedstats = false;
        string_t Sched_latency_ns;
        string_t Sched_migration_cost_ns;
        string_t Sched_min_granularity_ns;
        string_t Sched_wakeup_granularity_ns;
        string_t Sched_nr_migrate;
        string_t Sched_util_clamp_min;
        string_t Sched_util_clamp_max;
    }

    // EEVDF 开关与参数
    namespace Eevdf {
        bool enable = false;
        int base_slice_ns = -1;
        int migration_cost_ns = -1;
        int nr_migrate = -1;
        int tunable_scaling = -1;
        int latency_warn_once = -1;
        int latency_warn_ms = -1;
        int verbose = -1;
    }

    namespace Performances {
        int Online[8] = { -1, -1, -1, -1, -1, -1, -1, -1 };
        string_t MinFreq[4];
        string_t MaxFreq[4];
        string_t CpuGovernor[4];
    }

    struct SchedParam {
        string_t Name[24];
        string_t Value[24];
    };

    // Serialize profile writes from the mode watcher, 风驰 watcher and
    // auxiliary optimization callbacks.
    inline std::mutex applyMutex;
};

// 各子命名空间的别名。用 namespace alias 而不是 using namespace Config，
// 引入的名字是显式列出来的；只在这里定义一次（Config.hpp 有 #pragma once），
// 避免和其它头文件重复定义冲突。
namespace Meta = Config::Meta;
namespace Policy = Config::Policy;
namespace Cpuset = Config::Cpuset;
namespace LaunchBoost = Config::LaunchBoost;
namespace DisableGpuBoost = Config::DisableGpuBoost;
namespace Fas = Config::Fas;
namespace Fengchi = Config::Fengchi;
namespace Feas = Config::Feas;
namespace Scheduler = Config::Scheduler;
namespace Eevdf = Config::Eevdf;
namespace Performances = Config::Performances;

using Config::SchedParam;
using Config::applyMutex;
