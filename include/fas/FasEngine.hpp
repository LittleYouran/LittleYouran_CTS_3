#pragma once

// FAS 引擎外壳

// 早引入，避开重名
#include <unwind.h>

#include "FasConfig.hpp"
#include "FasController.hpp"
#include "FasCpuRuntime.hpp"
#include "FasCrashHandler.hpp"
#include "FasFrameSource.hpp"
#include "FasInjector.hpp"
#include "FasLogger.hpp"
#include "FasProcessSampler.hpp"
#include "FasUtils.hpp"

#include "Logger.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <dirent.h>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

namespace fas {

class Engine {
public:
    enum class Health { Ok = 0, NoConfig, NoCpu };

    Engine() = default;
    ~Engine() { shutdown(); }

    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

    // 初始化，不建线程
    bool init(::Logger& system, const std::string& confPath) {
        if (started_) return health_ == Health::Ok;
        started_ = true;
        system_ = &system;
        confPath_ = confPath;

        Config loaded;
        std::string error;
        if (!Config::TryLoad(confPath_, loaded, error)) {
            health_ = Health::NoConfig;
            system_->Warn("FAS 配置不可用: %s", error.c_str());
            return false;
        }
        config_ = std::move(loaded);

        logger_.setPath(config_.log);
        logger_.Info("FAS 启动，配置 %s", confPath_.c_str());
        CrashHandler::install(config_.log);

        cpu_ = std::make_unique<CpuRuntime>();
        if (!cpu_->init(logger_)) {
            health_ = Health::NoCpu;
            logger_.Error("cpufreq 不可用");
            system_->Warn("FAS 已关闭: cpufreq 不可用");
            return false;
        }
        cpu_->setLockMin(config_.lockMin);

        sampler_ = std::make_unique<ProcessSampler>();
        sampler_->setTrackCores(config_.lockMin);

        controller_ =
            std::make_unique<Controller>(config_, logger_, *cpu_, *sampler_);
        controller_->setMode(FasUtils::ReadMode(config_.modeFile));

        injector_ =
            std::make_unique<HookInjector>(logger_, FasUtils::SelfDirectory());

        frames_ = std::make_unique<FrameSource>(logger_);
        controller_->setSource(frames_.get());

        rebuildPackages();

        health_ = Health::Ok;
        system_->Info("FAS 就绪，名单 %u 个",
                      static_cast<unsigned>(packages_.size()));
        return true;
    }

    bool available() const { return health_ == Health::Ok; }

    void startHook() {
        if (health_ == Health::Ok && config_.enabled && injector_)
            injector_->start();
    }

    // fas.conf 的 enabled
    bool enabled() const {
        std::lock_guard<std::mutex> lock(ctlMutex_);
        return config_.enabled;
    }

    bool active() const {
        return workerRunning_.load(std::memory_order_relaxed);
    }

    // 名单快照
    std::vector<std::string> packages() const {
        std::lock_guard<std::mutex> lock(ctlMutex_);
        return packages_;
    }

    const Config& config() const { return config_; }

    // 名单里是否有该包
    bool supports(const std::string& package) const {
        if (health_ != Health::Ok) return false;
        std::lock_guard<std::mutex> lock(ctlMutex_);
        return config_.games.find(StripSuffix(package)) != config_.games.end();
    }

    // 接管：起帧源与工作线程
    bool begin(const std::string& package) {
        std::lock_guard<std::mutex> lock(ctlMutex_);
        if (health_ != Health::Ok || !controller_ || !config_.enabled)
            return false;

        const std::string base = StripSuffix(package);
        Game game;
        if (!config_.Find(base, game)) return false;

        const int pid = FindPid(base);
        if (pid <= 0) {
            logger_.Warn("找不到进程 %s", base.c_str());
            if (controller_->active()) {
                controller_->end();
                if (hookActive_ && !injector_->setActive(false))
                    logger_.Error("Hook 停止失败");
                hookActive_ = false;
                if (framesStarted_) frames_->setPaused(true);
                activePackage_.clear();
                gameMode_.clear();
            }
            return false;
        }
        if (controller_->controlling(pid, base)) return true;
        if (controller_->active()) controller_->end();

        if (!framesStarted_) {
            frames_->start();
            framesStarted_ = true;
        }
        frames_->setPaused(false);

        cpu_->resetCache();
        activePackage_ = base;
        gameMode_ = game.mode;   // 空则跟随全局
        controller_->setMode(effectiveMode());
        controller_->begin(pid, game);

        if (!hookActive_ && !injector_->setActive(true)) {
            controller_->end();
            frames_->setPaused(true);
            activePackage_.clear();
            gameMode_.clear();
            logger_.Error("Hook 启动失败，FAS 已停控");
            return false;
        }
        hookActive_ = true;

        startWorker();
        return true;
    }

    // 退出接管，线程归零
    void end() {
        stopWorker();                 // 先停线程
        std::lock_guard<std::mutex> lock(ctlMutex_);
        if (controller_ && controller_->active()) controller_->end();
        if (injector_ && hookActive_) {
            if (!injector_->setActive(false)) logger_.Error("Hook 停止失败");
            hookActive_ = false;
        }
        if (framesStarted_ && frames_) frames_->setPaused(true);
        activePackage_.clear();
        gameMode_.clear();
    }

    void setMode(const std::string& mode) {
        std::lock_guard<std::mutex> lock(ctlMutex_);
        globalMode_ = mode;
        if (controller_) controller_->setMode(effectiveMode());
    }

    // 热重载配置
    bool reload() {
        if (health_ != Health::Ok) return false;

        Config next;
        std::string error;
        if (!Config::TryLoad(confPath_, next, error)) {
            logger_.Warn("热重载失败: %s", error.c_str());
            return false;
        }

        bool closing = false;
        {
            std::lock_guard<std::mutex> lock(ctlMutex_);
            const bool pathChanged =
                next.log != config_.log || next.modeFile != config_.modeFile;
            config_ = std::move(next);

            cpu_->setLockMin(config_.lockMin);
            sampler_->setTrackCores(config_.lockMin);
            controller_->refreshCandidates(config_);
            rebuildPackages();

            // 接管中同步该游戏的新档位
            Game game;
            if (!activePackage_.empty() && config_.Find(activePackage_, game))
                gameMode_ = game.mode;
            controller_->setMode(effectiveMode());

            if (pathChanged) logger_.Warn("log / mode_file 需重启生效");
            closing = !config_.enabled;
        }

        // 配置关了 FAS 就收手
        if (closing) end();
        logger_.Info("热重载生效，名单 %u 个",
                     static_cast<unsigned>(packages_.size()));
        return true;
    }

private:
    // 游戏自带档位优先，否则用全局
    const std::string& effectiveMode() const {
        return gameMode_.empty() ? globalMode_ : gameMode_;
    }

    // 帧事件或停控期限唤醒
    void startWorker() {
        if (worker_.joinable() || !frames_) return;
        workerRunning_.store(true, std::memory_order_relaxed);
        worker_ = std::thread([this] {
            while (workerRunning_.load(std::memory_order_relaxed)) {
                std::uint64_t deadline = 0;
                {
                    std::lock_guard<std::mutex> controlLock(ctlMutex_);
                    if (!workerRunning_.load(std::memory_order_relaxed)) break;
                    deadline = controller_->releaseDeadline();
                }

                std::unique_lock<std::mutex> frameLock(frames_->frameMutex());
                const auto ready = [this] {
                    return !workerRunning_.load(std::memory_order_relaxed) ||
                           frames_->depth() > 0;
                };
                if (frames_->depth() == 0) {
                    if (deadline == 0) {
                        frames_->frameCv().wait(frameLock, ready);
                    } else {
                        const std::uint64_t now = FasUtils::NowNs();
                        if (deadline > now)
                            frames_->frameCv().wait_for(
                                frameLock,
                                std::chrono::nanoseconds(deadline - now), ready);
                    }
                }
                frameLock.unlock();
                if (!workerRunning_.load(std::memory_order_relaxed)) break;

                std::lock_guard<std::mutex> controlLock(ctlMutex_);
                if (!workerRunning_.load(std::memory_order_relaxed)) break;
                drainFrames();
                controller_->tick(FasUtils::NowNs());
            }
        });
    }

    void stopWorker() {
        if (!worker_.joinable()) return;
        workerRunning_.store(false, std::memory_order_relaxed);
        // 马上唤醒等待
        if (frames_) frames_->frameCv().notify_all();
        worker_.join();
    }

    void drainFrames() {
        if (!frames_ || !controller_) return;
        FrameSource::Frame frame;
        while (frames_->pop(frame))
            controller_->onFrame(frame.tsNs, frame.ms, frame.flags);
    }

    void rebuildPackages() {
        packages_.clear();
        packages_.reserve(config_.games.size());
        for (const auto& entry : config_.games)
            packages_.push_back(entry.first);
    }

    static std::string StripSuffix(const std::string& package) {
        const std::size_t pos = package.find(':');
        return pos == std::string::npos ? package : package.substr(0, pos);
    }

    // 按 cmdline 找主进程
    static int FindPid(const std::string& package) {
        DIR* proc = opendir("/proc");
        if (!proc) return -1;

        int best = -1;
        dirent* entry = nullptr;
        while ((entry = readdir(proc))) {
            if (entry->d_name[0] < '0' || entry->d_name[0] > '9') continue;

            char path[64];
            snprintf(path, sizeof(path), "/proc/%s/cmdline", entry->d_name);
            std::ifstream input(path, std::ios::binary);
            if (!input) continue;

            std::string name;
            std::getline(input, name, '\0');
            if (name != package) continue;

            const int pid = atoi(entry->d_name);
            if (pid > best) best = pid;
        }
        closedir(proc);
        return best;
    }

    void shutdown() {
        stopWorker();
        if (injector_ && hookActive_) injector_->setActive(false);
        if (controller_ && controller_->active()) controller_->end();
        if (frames_) frames_->stop();
        injector_.reset();
        frames_.reset();
        controller_.reset();
        sampler_.reset();
        cpu_.reset();
    }

    ::Logger* system_ = nullptr;
    std::string confPath_;
    Config config_;
    FasLogger logger_;
    Health health_ = Health::NoConfig;
    bool started_ = false;
    bool framesStarted_ = false;
    bool hookActive_ = false;
    std::atomic<bool> workerRunning_{false};
    std::thread worker_;
    mutable std::mutex ctlMutex_;   // 保护引擎状态

    std::unique_ptr<CpuRuntime> cpu_;
    std::unique_ptr<ProcessSampler> sampler_;
    std::unique_ptr<Controller> controller_;
    std::unique_ptr<FrameSource> frames_;
    std::unique_ptr<HookInjector> injector_;
    std::vector<std::string> packages_;

    std::string globalMode_ = "balance";
    std::string gameMode_;
    std::string activePackage_;
};

}  // namespace fas
