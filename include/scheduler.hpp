#pragma once

#include <algorithm>
#include <cerrno>
#include <cctype>
#include <cstdlib>
#include <sstream>
#include <condition_variable>

// FAS 需先于 qlib 引入
#include "fas/FasEngine.hpp"

#include "LibUtils.hpp"
#include "Function.hpp"
#include "app_modes.hpp"
#include "ForegroundAppMonitor.hpp"
#include "ActivityWatcher.hpp"
#include "GamePackageFile.hpp"
#include "WebSocket.hpp"
#include "xiaomi.hpp"
#include "oppo.hpp"

class Schedule {
private:
    static constexpr const char* jsonPath = "/sdcard/Android/CTS/config.json";
    static constexpr const char* fasPath = "/sdcard/Android/CTS/fas.conf";
    static constexpr const char* onlinePath = "/sys/devices/system/cpu/cpu%d/online";
    static constexpr const char* SchedParamPath = "/sys/devices/system/cpu/cpufreq/policy%d/%s/%s";
    static constexpr const char* GovernorPath = "/sys/devices/system/cpu/cpufreq/policy%d/scaling_governor";
    static constexpr const char* MinFreqPath = "/sys/devices/system/cpu/cpufreq/policy%d/scaling_min_freq";
    static constexpr const char* MaxFreqPath = "/sys/devices/system/cpu/cpufreq/policy%d/scaling_max_freq";
    static constexpr const char* AvailableFreqPath = "/sys/devices/system/cpu/cpufreq/policy%d/scaling_available_frequencies";
    static constexpr const char* CpuInfoMinFreqPath = "/sys/devices/system/cpu/cpufreq/policy%d/cpuinfo_min_freq";
    static constexpr const char* CpuInfoMaxFreqPath = "/sys/devices/system/cpu/cpufreq/policy%d/cpuinfo_max_freq";
    static constexpr const char* PpmPolicyStatusPath = "/proc/ppm/policy_status";
    static constexpr const char* PpmUserMinFreqPath = "/proc/ppm/policy/userlimit_min_cpu_freq";
    static constexpr const char* PpmUserMaxFreqPath = "/proc/ppm/policy/userlimit_max_cpu_freq";
    static constexpr const char* PpmHardMinFreqPath = "/proc/ppm/policy/hard_userlimit_min_cpu_freq";
    static constexpr const char* PpmHardMaxFreqPath = "/proc/ppm/policy/hard_userlimit_max_cpu_freq";
    static constexpr int PpmUserLimitPolicyIndex = 8;
    static constexpr int PpmHardLimitPolicyIndex = 7;
    static constexpr int PpmPolicyEnabled = 1;
    static constexpr int PpmPolicyDisabled = 0;
    static constexpr int PpmUnlimitedFrequency = -1;
    static constexpr size_t FrequencyBufferSize = 4096;

    std::vector<thread> threads;

    Function function;
    AppModeService appModes;
    ForegroundAppMonitor foregroundMonitor;
    ActivityWatcher activityWatcher;
    OnePlus onePlus;
    XiaomiFeas xiaomiFeas;
    fas::Engine fasEngine;
    WebSocketServer wsServer;
    JsonConfig conf;
    Logger logger;
    Utils utils;

    std::string currentPackage;
    std::string effectiveMode;
    bool lastAppliedHadExplicitRule = false;

    std::string readNode(const char* path) {
        char value[FrequencyBufferSize] = { 0 };
        const size_t length = utils.readString(path, value, sizeof(value) - 1);
        if (length == 0) return {};

        std::string result(value, length);
        while (!result.empty() && std::isspace(static_cast<unsigned char>(result.back()))) {
            result.pop_back();
        }
        return result;
    }

    std::string readModeFile() const {
        std::ifstream input(AppModeConfig::modePath);
        std::string mode;
        if (!input || !std::getline(input, mode)) return {};
        while (!mode.empty() && std::isspace(static_cast<unsigned char>(mode.back()))) {
            mode.pop_back();
        }
        return AppModeConfig::isSupportedMode(mode) ? mode : std::string();
    }

    std::vector<long long> availableFrequencies(const int policy) {
        char pathBuffer[256];
        FastSnprintf(pathBuffer, sizeof(pathBuffer), AvailableFreqPath, policy);
        const std::string raw = readNode(pathBuffer);
        std::stringstream stream(raw);
        std::vector<long long> frequencies;
        long long frequency = 0;

        while (stream >> frequency) {
            if (frequency > 0) frequencies.push_back(frequency);
        }

        std::sort(frequencies.begin(), frequencies.end());
        frequencies.erase(std::unique(frequencies.begin(), frequencies.end()), frequencies.end());
        return frequencies;
    }

    bool parseFrequency(const std::string& text, long long& value) const {
        if (text.empty()) return false;

        char* end = nullptr;
        errno = 0;
        value = std::strtoll(text.c_str(), &end, 10);
        return errno != ERANGE && end != text.c_str() && *end == '\0';
    }

    std::string normalizeMinFrequency(const int policy, const string_t& requested) {
        const std::string requestedText = requested.c_str();
        long long target = 0;
        if (!parseFrequency(requestedText, target)) return requestedText;
        if (target <= 0) return requestedText;

        const std::vector<long long> frequencies = availableFrequencies(policy);
        if (!frequencies.empty()) {
            const auto lower = std::lower_bound(frequencies.begin(), frequencies.end(), target);
            return std::to_string(lower == frequencies.end() ? frequencies.back() : *lower);
        }

        char pathBuffer[256];
        FastSnprintf(pathBuffer, sizeof(pathBuffer), CpuInfoMinFreqPath, policy);
        const std::string hardwareMin = readNode(pathBuffer);
        long long hardwareValue = 0;
        if (parseFrequency(hardwareMin, hardwareValue) && hardwareValue > 0) {
            return std::to_string(std::max(target, hardwareValue));
        }
        return requestedText;
    }

    std::string normalizeMaxFrequency(const int policy, const string_t& requested) {
        const std::string requestedText = requested.c_str();
        long long target = 0;
        if (!parseFrequency(requestedText, target)) return requestedText;

        const std::vector<long long> frequencies = availableFrequencies(policy);
        if (frequencies.empty()) {
            char pathBuffer[256];
            FastSnprintf(pathBuffer, sizeof(pathBuffer), CpuInfoMaxFreqPath, policy);
            const std::string hardwareMax = readNode(pathBuffer);
            long long hardwareValue = 0;
            if (parseFrequency(hardwareMax, hardwareValue) && hardwareValue > 0) {
                return std::to_string(std::min(target, hardwareValue));
            }
            return requestedText;
        }

        const auto upper = std::upper_bound(frequencies.begin(), frequencies.end(), target);
        const long long effective = upper == frequencies.begin() ? frequencies.front() : *std::prev(upper);
        return std::to_string(effective);
    }

    bool writeNode(const char* path, const std::string& value, const char* label) {
        utils.FileWrite(path, value.c_str());
        (void)label;
        return true;
    }

    bool ppmUserLimitAvailable() const {
        return access(PpmPolicyStatusPath, F_OK) == 0 &&
               access(PpmUserMinFreqPath, F_OK) == 0 &&
               access(PpmUserMaxFreqPath, F_OK) == 0;
    }

    bool ppmHardLimitAvailable() const {
        return access(PpmHardMinFreqPath, F_OK) == 0 &&
               access(PpmHardMaxFreqPath, F_OK) == 0;
    }

    bool writePpmValue(const char* path, const char* value) {
        int fd = open(path, O_WRONLY | O_NONBLOCK);
        if (fd < 0) return false;

        const size_t length = Faststrlen(value);
        const bool written = write(fd, value, length) == static_cast<ssize_t>(length);
        close(fd);
        return written;
    }

    bool writePpmCommand(const char* path, const int first, const std::string& second) {
        char command[64];
        FastSnprintf(command, sizeof(command), "%d %s", first, second.c_str());
        return writePpmValue(path, command);
    }

    bool setPpmPolicy(const int policyIndex, const int state) {
        char command[32];
        FastSnprintf(command, sizeof(command), "%d %d", policyIndex, state);
        return writePpmValue(PpmPolicyStatusPath, command);
    }

    bool setPpmUserLimitPolicy(const int state) {
        return setPpmPolicy(PpmUserLimitPolicyIndex, state);
    }

    bool applyPpmFrequencyRange(const int cluster, const std::string& minFreq,
                                const std::string& maxFreq) {
        if (!ppmUserLimitAvailable()) return false;

        struct stat statusStat{};
        struct stat minStat{};
        struct stat maxStat{};
        struct stat hardMinStat{};
        struct stat hardMaxStat{};
        if (stat(PpmPolicyStatusPath, &statusStat) != 0 ||
            stat(PpmUserMinFreqPath, &minStat) != 0 ||
            stat(PpmUserMaxFreqPath, &maxStat) != 0) {
            return false;
        }

        const bool hardAvailable = ppmHardLimitAvailable();
        if (hardAvailable &&
            (stat(PpmHardMinFreqPath, &hardMinStat) != 0 ||
             stat(PpmHardMaxFreqPath, &hardMaxStat) != 0)) {
            return false;
        }

        constexpr mode_t writableMode = S_IRUSR | S_IWUSR | S_IRGRP | S_IWGRP | S_IROTH | S_IWOTH;
        const bool permissionsReady = chmod(PpmPolicyStatusPath, writableMode) == 0 &&
            chmod(PpmUserMinFreqPath, writableMode) == 0 &&
            chmod(PpmUserMaxFreqPath, writableMode) == 0 &&
            (!hardAvailable ||
             (chmod(PpmHardMinFreqPath, writableMode) == 0 &&
              chmod(PpmHardMaxFreqPath, writableMode) == 0));

        const std::string unlimited = std::to_string(PpmUnlimitedFrequency);
        const bool hardApplied = !hardAvailable ||
            (setPpmPolicy(PpmHardLimitPolicyIndex, PpmPolicyEnabled) &&
             writePpmCommand(PpmHardMaxFreqPath, cluster, unlimited) &&
             writePpmCommand(PpmHardMinFreqPath, cluster, minFreq) &&
             writePpmCommand(PpmHardMaxFreqPath, cluster, maxFreq));
        const bool applied = permissionsReady && hardApplied &&
            setPpmUserLimitPolicy(PpmPolicyEnabled) &&
            writePpmCommand(PpmUserMaxFreqPath, cluster, unlimited) &&
            writePpmCommand(PpmUserMinFreqPath, cluster, minFreq) &&
            writePpmCommand(PpmUserMaxFreqPath, cluster, maxFreq);

        if (!applied) {
            setPpmUserLimitPolicy(PpmPolicyDisabled);
            if (hardAvailable) setPpmPolicy(PpmHardLimitPolicyIndex, PpmPolicyDisabled);
            logger.Debug("PPM CPU簇 %d 频率范围写入失败，已回退 sysfs", cluster);
        }

        const bool permissionsRestored =
            chmod(PpmPolicyStatusPath, statusStat.st_mode & 07777) == 0 &&
            chmod(PpmUserMinFreqPath, minStat.st_mode & 07777) == 0 &&
            chmod(PpmUserMaxFreqPath, maxStat.st_mode & 07777) == 0 &&
            (!hardAvailable ||
             (chmod(PpmHardMinFreqPath, hardMinStat.st_mode & 07777) == 0 &&
              chmod(PpmHardMaxFreqPath, hardMaxStat.st_mode & 07777) == 0));
        if (!permissionsRestored) {
            logger.Debug("PPM 节点权限恢复失败");
        }
        return applied && permissionsRestored;
    }

    bool anotherInstanceRunning() {
        char buffer[256] = { 0 };
        const size_t length = utils.popenRead("pidof Littleyouran", buffer, sizeof(buffer) - 1);
        if (length == 0) return false;
        buffer[length] = '\0';

        std::stringstream stream(buffer);
        pid_t pid = 0;
        while (stream >> pid) {
            if (pid != getpid()) return true;
        }
        return false;
    }

public:
    Schedule& operator=(Schedule&&) = delete;

    Schedule() {
        logger.clear_log();
        Init();
        threads.emplace_back(thread(&Schedule::jsonTriggerTask, this));
        wsServer.Configure(&appModes,
            [this]() { return getCurrentPackage(); },
            [this]() { return getEffectiveMode(); });
        wsServer.ConfigureFas(
            [this]() { return fasPayload(); },
            [this](const std::string& text) { saveFas(text); });
        appModes.start([this]() {
            applyCurrentState(false, true);
            wsServer.NotifyStateChanged();
        });
        activityWatcher.start([this](const std::string& package) {
            applyForeground(package);
        });
        foregroundMonitor.start(
            // 包名以焦点事件为准，这里只做初判
            [this](const std::string& package) {
                std::lock_guard<std::mutex> stateLock(stateMutex);
                if (currentPackage.empty()) currentPackage = package;
            },
            [this](const std::string& package) { return appModes.hasRule(package); },
            [this]() { retryFasTakeover(); });
        wsServer.Start();
    }

    void FreqWriter(const int Policy, const int Cluster, const string_t& MinFreq,
                    const string_t& MaxFreq, const string_t& Governor) {
        const std::string effectiveMinFreq = normalizeMinFrequency(Policy, MinFreq);
        const std::string effectiveMaxFreq = normalizeMaxFrequency(Policy, MaxFreq);
        const bool ppmApplied = applyPpmFrequencyRange(Cluster, effectiveMinFreq, effectiveMaxFreq);

        char pathBuffer[256];

        FastSnprintf(pathBuffer, sizeof(pathBuffer), MinFreqPath, Policy);
        if (!ppmApplied) {
            writeNode(pathBuffer, effectiveMinFreq, "最小频率");
        }
        logger.Debug("CPU簇: %d 最小频率: %s (配置=%s)", Policy, effectiveMinFreq.c_str(), MinFreq.c_str());

        FastSnprintf(pathBuffer, sizeof(pathBuffer), MaxFreqPath, Policy);
        if (!ppmApplied) {
            writeNode(pathBuffer, effectiveMaxFreq, "最大频率");
        }
        logger.Debug("CPU簇: %d 最大频率: %s (配置=%s)", Policy, effectiveMaxFreq.c_str(), MaxFreq.c_str());

        FastSnprintf(pathBuffer, sizeof(pathBuffer), GovernorPath, Policy);
        writeNode(pathBuffer, Governor.c_str(), "调速器");
        logger.Debug("CPU簇: %d 调速器: %s", Policy, Governor.c_str());
    }

    void Boost() {
        for (int i = 0; i <= 3; i++) {
            if (Policy::CpuPolicy[i] == -1) continue;
            FreqWriter(Policy::CpuPolicy[i], i, Performances::MinFreq[i], 
                    LaunchBoost::BoostFreq[i], Performances::CpuGovernor[i]);
        }
        utils.sleep_ms(LaunchBoost::boost_rate_limit_ms);
    }

    void Release() {
        for (int i = 0; i <= 3; i++) {
            if (Policy::CpuPolicy[i] == -1) continue;
            FreqWriter(Policy::CpuPolicy[i], i, Performances::MinFreq[i], Performances::MaxFreq[i], Performances::CpuGovernor[i]);
        }
    }

    void applyOnePlusMode() {
        const std::string& gov = onePlus.getGovernor();
        if (gov.empty()) {
            logger.Warn("风驰增强: 调速器不可用，跳过");
            return;
        }
        logger.Info("风驰增强: 调速器 %s 频率不限制", gov.c_str());
        for (int i = 0; i <= 3; i++) {
            if (Policy::CpuPolicy[i] == -1) continue;
            FreqWriter(Policy::CpuPolicy[i], i, "0", "2147483647", "performance");
        }
        for (int i = 0; i <= 3; i++) {
            if (Policy::CpuPolicy[i] == -1) continue;
            FreqWriter(Policy::CpuPolicy[i], i, "0", "2147483647", gov.c_str());
        }
    }

    // FEAS 接管时放开上限
    void releaseToHardware() {
        for (int i = 0; i <= 3; i++) {
            if (Policy::CpuPolicy[i] == -1) continue;
            FreqWriter(Policy::CpuPolicy[i], i, Performances::MinFreq[i],
                       "2147483647", Performances::CpuGovernor[i]);
        }
    }

    void release(bool launchBoost) {
        if (launchBoost && LaunchBoost::enable) {
            Boost();
            Release();
        } else {
            Release();
        }
    }

    void applyCurrentState(bool launchBoost, bool force) {
        std::lock_guard<std::mutex> lock(Config::applyMutex);

        std::string package;
        std::string previousMode;
        {
            std::lock_guard<std::mutex> stateLock(stateMutex);
            package = currentPackage;
            previousMode = effectiveMode;
        }

        const std::string configuredMode = appModes.resolve(package);
        const bool hasExplicitRule = appModes.hasRule(package);
        const bool leavingExplicitRule = !hasExplicitRule &&
            package != lastAppliedPackage && lastAppliedHadExplicitRule;

        std::string mode;
        if (hasExplicitRule) {
            mode = configuredMode;
        } else if (leavingExplicitRule) {
            mode = appModes.defaultMode();
        } else {
            const std::string sceneMode = readModeFile();
            mode = sceneMode.empty() ? configuredMode : sceneMode;
        }

        const bool packageChanged = package != lastAppliedPackage;
        const bool modeChanged = mode != previousMode;

        // 三引擎仲裁: 风驰 > FEAS > FAS
        const bool wantOnePlus = Fengchi::enable && onePlus.available() &&
                                 onePlus.shouldActivate(package);
        const bool wantFeas = !wantOnePlus && Feas::enable &&
                              xiaomiFeas.supports(package);
        const bool wantFas = !wantOnePlus && !wantFeas && Fas::enable &&
                             fasEngine.available() && fasEngine.enabled() &&
                             fasEngine.supports(package);

        const bool wasOnePlusActive = onePlus.active();
        const bool wasFeasActive = xiaomiFeas.active();
        const bool wasFasActive = fasEngine.active();
        const bool hadEngine = wasOnePlusActive || wasFeasActive || wasFasActive;

        if (!force && !packageChanged && !modeChanged) return;

        if (!force && !modeChanged && !previousMode.empty() &&
            wasOnePlusActive == wantOnePlus && wasFeasActive == wantFeas &&
            wasFasActive == wantFas) {
            {
                std::lock_guard<std::mutex> stateLock(stateMutex);
                lastAppliedPackage = package;
                lastAppliedHadExplicitRule = hasExplicitRule;
            }
            return;
        }

        if (!conf.readConfig(mode)) {
            // 配置坏了，收手不动频率
            if (!wantFas) fasEngine.end();
            return;
        }

        // 先停不该跑的
        if (wasOnePlusActive && !wantOnePlus) onePlus.setActive(false);
        if (wasFeasActive && !wantFeas) xiaomiFeas.setActive(false);
        // 关了必须真停
        if (!wantFas) fasEngine.end();

        fasEngine.setMode(mode);

        if (wantOnePlus) {
            if (!wasOnePlusActive) {
                function.CloseAllFunC();
                onePlus.setActive(true);
                applyOnePlusMode();
            } else if (packageChanged) {
                applyOnePlusMode();
            }
        } else if (wantFeas) {
            if (!wasFeasActive) {
                function.CloseAllFunC();
                xiaomiFeas.setActive(true);
                releaseToHardware();
                logger.Info("FEAS 接管: 频率交给 perfmgr");
            }
        } else if (wantFas) {
            if (!wasFasActive) {
                function.CloseAllFunC();
                if (fasEngine.begin(package)) {
                    logger.Info("FAS 接管: %s", package.c_str());
                } else {
                    release(false);
                    SchedParam();
                    online();
                    function.AllFunC();
                }
            } else if (packageChanged) {
                if (!fasEngine.begin(package)) {
                    release(false);
                    SchedParam();
                    online();
                    function.AllFunC();
                }
            }
        } else {
            release(launchBoost);
            SchedParam();
            online();
            // 热重载(force 且包/模式未变)或刚退出引擎时重跑附加优化，
            // 平时切前台不重写 sysfs
            if (hadEngine || (force && !packageChanged && !modeChanged)) {
                function.AllFunC();
                if (hadEngine) logger.Info("退出增强: 已恢复附加优化");
            }
        }

        {
            std::lock_guard<std::mutex> stateLock(stateMutex);
            effectiveMode = mode;
            lastAppliedPackage = package;
            lastAppliedHadExplicitRule = hasExplicitRule;
        }

        if (packageChanged || modeChanged) {
            appModes.writeCurrentMode(mode);
        }
        if (modeChanged) {
            logger.Info("情景模式: %s -> %s",
                        previousMode.empty() ? "(启动)" : previousMode.c_str(),
                        mode.c_str());
        }
    }
    // 前台应用变化
    void applyForeground(const std::string& package) {
        if (package.empty()) return;

        bool changed = false;
        {
            std::lock_guard<std::mutex> stateLock(stateMutex);
            if (package != currentPackage) {
                currentPackage = package;
                changed = true;
            }
        }
        if (!changed) return;

        // 记游戏进程，供小窗判断
        if (onePlus.supports(package))
            onePlus.trackGame(package, findPid(package));
        applyCurrentState(true, false);
        wsServer.NotifyStateChanged();
    }

    // 找主进程 pid
    int findPid(const std::string& package) {
        DIR* proc = opendir("/proc");
        if (!proc) return -1;

        int best = -1;
        dirent* entry = nullptr;
        while ((entry = readdir(proc))) {
            if (entry->d_name[0] < '0' || entry->d_name[0] > '9') continue;

            char path[64];
            FastSnprintf(path, sizeof(path), "/proc/%s/cmdline", entry->d_name);
            char command[256] = {0};
            if (utils.readString(path, command, sizeof(command) - 1) == 0) continue;
            if (package != command) continue;

            const int pid = atoi(entry->d_name);
            if (pid > best) best = pid;
        }
        closedir(proc);
        return best;
    }

    // 冷启动补接管
    void retryFasTakeover() {
        if (!Fas::enable || fasEngine.active()) return;
        if (onePlus.active() || xiaomiFeas.active()) return;

        std::string package;
        std::string mode;
        {
            std::lock_guard<std::mutex> stateLock(stateMutex);
            package = currentPackage;
            mode = effectiveMode;
        }
        if (package.empty()) return;
        if (!fasEngine.available() || !fasEngine.enabled()) return;
        if (!fasEngine.supports(package)) return;

        std::lock_guard<std::mutex> lock(Config::applyMutex);
        fasEngine.begin(package);          // pid 不在就退
        if (!fasEngine.active()) return;
        function.CloseAllFunC();           // 接管后再清优化
        fasEngine.setMode(mode);
        logger.Info("FAS 补接管: %s", package.c_str());
    }

    void online() {
        char pathBuffer[256];
        for (int i = 0; i <= 7; i++) {
            if (Performances::Online[i] < 0) continue;
            FastSnprintf(pathBuffer, sizeof(pathBuffer), onlinePath, i);
            utils.WriteInt(pathBuffer, Performances::Online[i]);
            logger.Debug("核心: %d %s", i, Performances::Online[i] ? "开启" : "关闭");
        }
    }

    void SchedParam() {
        char pathBuffer[512];
        for (int i = 0; i <= 3; i++) {
            for (int j = 1; j <= 12; j++) {
                if (Policy::CpuPolicy[i] == -1 || conf.schedParam[i].Name[j].empty()) continue;
                FastSnprintf(pathBuffer, sizeof(pathBuffer), SchedParamPath, Policy::CpuPolicy[i], Performances::CpuGovernor[i].c_str(), conf.schedParam[i].Name[j].c_str());
                utils.FileWrite(pathBuffer, conf.schedParam[i].Value[j].c_str());
                logger.Debug("CPU簇: %d 调速器参数: %d 名称: %s 值: %s", Policy::CpuPolicy[i], j, conf.schedParam[i].Name[j].c_str(), conf.schedParam[i].Value[j].c_str());
            }
        }
    }

    // 配置热重载：常驻 watch，只对真正内容变化动作
    void jsonTriggerTask() {
        constexpr std::uint32_t kMask = IN_CLOSE_WRITE | IN_MOVED_TO | IN_MODIFY;
        const int fd = inotify_init1(IN_CLOEXEC);
        if (fd < 0) {
            logger.Warn("热重载: inotify 初始化失败");
            return;
        }

        // 两个配置各挂一个 watch
        int wdJson = inotify_add_watch(fd, jsonPath, kMask);
        int wdFas = inotify_add_watch(fd, fasPath, kMask);
        if (wdJson < 0 && wdFas < 0) {
            logger.Warn("热重载: 无法监听配置");
            close(fd);
            return;
        }

        std::string lastJson = fas::FasUtils::ReadText(jsonPath);
        char buffer[4096];
        while (true) {
            const ssize_t length = read(fd, buffer, sizeof(buffer));
            if (length <= 0) continue;

            bool jsonChanged = false;
            bool fasChanged = false;
            for (ssize_t off = 0;
                 off + static_cast<ssize_t>(sizeof(struct inotify_event)) <= length;) {
                const auto* event =
                    reinterpret_cast<const struct inotify_event*>(buffer + off);
                const int wd = event->wd;
                const bool ignored = (event->mask & IN_IGNORED) != 0;

                // 原子写会换 inode，需要重挂
                if (wdJson >= 0 && wd == wdJson) {
                    if (ignored) wdJson = inotify_add_watch(fd, jsonPath, kMask);
                    jsonChanged = true;
                } else if (wdFas >= 0 && wd == wdFas) {
                    if (ignored) wdFas = inotify_add_watch(fd, fasPath, kMask);
                    fasChanged = true;
                }
                off += static_cast<ssize_t>(sizeof(struct inotify_event)) + event->len;
            }
            if (!jsonChanged && !fasChanged) continue;

            // 合批，避免读到半截
            utils.sleep_ms(200);

            // fas.conf 手改也生效
            if (fasChanged && fasEngine.reload())
                logger.Info("FAS 配置已重载");

            if (jsonChanged) {
                const std::string content = fas::FasUtils::ReadText(jsonPath);
                if (content.empty() || content == lastJson) continue;
                lastJson = content;

                fasEngine.reload();
                applyCurrentState(false, true);
                logger.setLogLevel(Meta::loglevel);
                logger.Info("配置已热重载");
            }
        }
    }

    void Init() {
        utils.Init();
        char buf[256] = { 0 };
        if (anotherInstanceRunning()) {
        const size_t runLen = utils.popenRead("pidof Littleyouran", buf, sizeof(buf) - 1);
            buf[std::min(runLen, sizeof(buf) - 1)] = '\0';
            logger.Error("CTS调度已经在运行(pid: %s), 当前进程(pid:%d)即将退出", buf, getpid());
            printf("\n!!! \n!!! CTS调度已经在运行(pid: %s), 当前进程(pid:%d)即将退出 \n!!!\n\n", buf, getpid());
            exit(-1);
        }

        if (!appModes.initialize()) exit(-1);
        const std::string startupMode = appModes.defaultMode();
        conf.readConfig(startupMode);
        logger.setLogLevel(Meta::loglevel);
        logger.Info("名称: %s", Meta::name.empty() ? "Littleyouran" : Meta::name.c_str());
        logger.Info("版本: %d", Meta::version);
        logger.Info("作者: %s", Meta::author.empty() ? "Unknown" : Meta::author.c_str());
        logger.Info("日志等级: %s", Meta::loglevel.empty() ? "INFO" : Meta::loglevel.c_str());
        const bool onePlusReady = onePlus.Init();
        const bool xiaomiReady = xiaomiFeas.Init();
        const bool fasReady = fasEngine.init(logger, fasPath);
        if (Fas::enable && fasReady) fasEngine.startHook();

        std::vector<std::string> extra = xiaomiFeas.packages();
        const auto& fasList = fasEngine.packages();
        extra.insert(extra.end(), fasList.begin(), fasList.end());

        if (onePlusReady || xiaomiReady || fasReady) {
            GamePackageFile::write(onePlus.packages(), extra);
        } else {
            unlink(GamePackageFile::path);
        }
        function.AllFunC();
        logger.Info("情景模式: %s (启动)", startupMode.c_str());
        release(false);
        online();
        SchedParam();
        {
            std::lock_guard<std::mutex> stateLock(stateMutex);
            effectiveMode = startupMode;
        }
    }

private:
    std::mutex stateMutex;
    std::string lastAppliedPackage;

    std::string getCurrentPackage() {
        std::lock_guard<std::mutex> lock(stateMutex);
        return currentPackage;
    }

    std::string getEffectiveMode() {
        std::lock_guard<std::mutex> lock(stateMutex);
        return effectiveMode.empty() ? appModes.defaultMode() : effectiveMode;
    }

    // 原文转 JSON 字符串
    static std::string jsonEscapeText(const std::string& input) {
        std::string out;
        out.reserve(input.size() + 32);
        for (const char ch : input) {
            switch (ch) {
                case '"':  out += "\\\""; break;
                case '\\': out += "\\\\"; break;
                case '\n': out += "\\n";  break;
                case '\r': out += "\\r";  break;
                case '\t': out += "\\t";  break;
                default:   out += ch;
            }
        }
        return out;
    }

    // FAS 配置原文
    std::string fasPayload() {
        const std::string text = fas::FasUtils::ReadText(fasPath);
        std::string payload = "{\"type\":\"fas\",\"available\":";
        payload += fasEngine.available() ? "true" : "false";
        payload += ",\"enabled\":";
        payload += Fas::enable ? "true" : "false";
        payload += ",\"path\":\"";
        payload += fasPath;
        payload += "\",\"text\":\"";
        payload += jsonEscapeText(text);
        payload += "\"}";
        return payload;
    }

    // 写回并热重载
    bool saveFas(const std::string& text) {
        if (text.size() < 4 || text.size() > 65536) return false;
        if (!Utils::writeFileAtomic(fasPath, text)) {
            logger.Warn("FAS: 配置写入失败");
            return false;
        }
        logger.Info("FAS: 配置已更新 %u 字节", static_cast<unsigned>(text.size()));
        fasEngine.reload();
        return true;
    }
};
