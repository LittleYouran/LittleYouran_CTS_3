#pragma once

// FAS 控制核心

#include "FasConfig.hpp"
#include "FasCpuRuntime.hpp"
#include "FasProcessSampler.hpp"
#include "FasFrameSource.hpp"
#include "FasLogger.hpp"
#include "FasUtils.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <deque>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace fas {


class Controller {
public:
    Controller(const Config& config, FasLogger& logger, CpuRuntime& cpu,
               ProcessSampler& sampler)
        : config_(config), logger_(logger), cpu_(cpu), sampler_(sampler) {}

    void setSource(FrameSource* source) { source_ = source; }

    void setMode(const std::string& mode) { mode_ = mode; }
    bool active() const { return pid_ > 0; }

    bool controlling(const int pid, const std::string& package) const {
        return pid_ == pid && game_.package == package;
    }

    void refreshCandidates(const Config& config) {
        if (pid_ <= 0) return;
        Game game;
        if (!config.Find(game_.package, game)) return;
        candidates_ = game.fps;
    }

    void begin(const int pid, const Game& game) {
        pid_ = pid;
        game_ = game;
        candidates_ = game.fps;

        buffers_.clear();
        frameTimes_.clear();
        bufferTotalMs_ = 0;
        target_.reset();
        controlStartNs_ = FasUtils::NowNs();
        usable_ = controlStartNs_ + kWarmNs;
        lastCalcNs_ = lastFrameNs_ = lastLogNs_ = lastDetailNs_ = 0;
        lastApplyNs_ = 0;
        lastJankLogNs_ = 0;
        maxFrameMs_ = 0;
        lastControl_ = 0;
        jankCount_ = bigJankCount_ = 0;
        janked_ = false;
        released_ = false;
        disabled_ = true;   // 预热中
        jankStreak_ = 0;
        util_ = 0;
        cores_.clear();
        lastFrameNs_ = 0;
        pendingNext_.reset();
        pendingSinceNs_ = 0;
        lastSwitchNs_ = 0;
        aboveSinceNs_ = 0;
        lastDescendNs_ = 0;

        cpu_.beginGame(true);
        sampler_.setPid(pid);

        std::string rates;
        for (const int fps : candidates_)
            rates += (rates.empty() ? "" : "/") + std::to_string(fps);
        logger_.Info("接管 %s（pid %d），帧率候选 %s，情景 %s",
                     game.package.c_str(), pid, rates.c_str(), mode_.c_str());
    }

    void end() {
        if (pid_ <= 0) return;
        cpu_.restore();
        sampler_.setPid(-1);
        logger_.Info("退出 %s，频率已恢复", game_.package.c_str());
        buffers_.clear();
        frameTimes_.clear();
        bufferTotalMs_ = 0;
        target_.reset();
        released_ = false;
        lastApplyNs_ = 0;
        pid_ = -1;
    }

    void onFrame(const std::uint64_t tsNs, const double ms, const int flags) {
        if (pid_ <= 0 || !std::isfinite(ms) || ms <= 0) return;
        if (released_) recover(tsNs);

        lastFrameNs_ = tsNs;
        if (flags) ++jankCount_;
        if (flags == 2) ++bigJankCount_;
        maxFrameMs_ = std::max(maxFrameMs_, ms);

        buffers_.push_back(ms);
        bufferTotalMs_ += ms;
        frameTimes_.push_back(tsNs);
        prune(tsNs);
        control(tsNs);
    }

    std::uint64_t releaseDeadline() const {
        if (pid_ <= 0 || released_) return 0;
        const std::uint64_t base = lastFrameNs_ ? lastFrameNs_ : controlStartNs_;
        return base + kReleaseNs + 1;
    }

    void tick(const std::uint64_t now) {
        if (pid_ <= 0 || released_) return;
        const std::uint64_t base = lastFrameNs_ ? lastFrameNs_ : controlStartNs_;
        if (now <= base + kReleaseNs) return;
        released_ = true;
        cpu_.restore();
        logger_.Warn("超过 3.5 秒没有帧事件，恢复硬件频率");
    }

private:
    void recover(const std::uint64_t tsNs) {
        released_ = false;
        jankCount_ = bigJankCount_ = jankStreak_ = 0;
        maxFrameMs_ = 0;
        lastDetailNs_ = lastCalcNs_ = lastApplyNs_ = 0;
        usable_ = tsNs + kWarmNs;
        cpu_.beginGame();
        logger_.Info("帧事件恢复，重新接管");
    }

    void control(const std::uint64_t now) {
        refreshTarget(now);
        if (!target_) return;

        if (disabled_) {
            if (now < usable_) return;
            disabled_ = false;
            cpu_.beginGame();
        }
        if (buffers_.size() < kApplyFrames || now < usable_) return;
        if (lastApplyNs_ != 0 && now >= lastApplyNs_ &&
            now - lastApplyNs_ < kApplyNs)
            return;
        lastApplyNs_ = now;
        apply(now);
    }

    void refreshTarget(const std::uint64_t now) {
        if (lastCalcNs_ != 0 && now - lastCalcNs_ < kCalcIntervalNs) return;
        lastCalcNs_ = now;
        if (now < usable_ || frameTimes_.size() < kTargetFrames) return;

        // 刚切过档，咬住当前
        if (lastSwitchNs_ != 0 && now - lastSwitchNs_ < kMinDwellNs) return;

        const double fps = currentFps();
        std::optional<int> next;
        if (!candidates_.empty() &&
            fps >= static_cast<double>(candidates_.front() - 10)) {
            next = candidates_.back();
            for (const int candidate : candidates_) {
                if (fps <= static_cast<double>(candidate) + 3.0) {
                    next = candidate;
                    break;
                }
            }
        }

        if (next == target_) {
            pendingNext_.reset();
            return;
        }

        // 低于最低档，释放控制
        if (!next) {
            target_.reset();
            pendingNext_.reset();
            disabled_ = true;
            cpu_.restore();
            logger_.Info("实测 %.1f 低于最低档，释放频率控制", fps);
            lastSwitchNs_ = now;
            return;
        }

        // 首档直接生效
        if (!target_) {
            target_ = next;
            pendingNext_.reset();
            lastSwitchNs_ = now;
            disabled_ = false;
            jankStreak_ = 0;
            lastApplyNs_ = 0;
            logger_.Info("目标帧率 -> %d（实测 %.1f）", *target_, fps);
            return;
        }

        // 升档需高出6fps，降档需低于15%
        std::uint64_t needNs = kRiseConfirmNs;
        {
            const double current = static_cast<double>(*target_);
            if (*next > *target_) {
                if (fps < current + 6.0) { pendingNext_.reset(); return; }
                needNs = kRiseConfirmNs;
            } else {
                if (fps > current * 0.85) { pendingNext_.reset(); return; }
                needNs = kFallConfirmNs;
            }
        }

        if (pendingNext_ != next) {
            pendingNext_ = next;
            pendingSinceNs_ = now;
            return;
        }
        if (now - pendingSinceNs_ < needNs) return;

        const double from = target_ ? static_cast<double>(*target_) : 0.0;
        target_ = next;
        pendingNext_.reset();
        lastSwitchNs_ = now;

        // 不清队列，避免控制空窗
        jankStreak_ = 0;
        lastApplyNs_ = 0;
        disabled_ = false;

        logger_.Info("目标帧率 %+.0f -> %d（实测 %.1f）",
                     from, *target_, fps);
    }

    // 三段控制
    void apply(const std::uint64_t now) {
        const double target = static_cast<double>(*target_);
        const double margin = config_.Margin(mode_) * target / 60.0;

        double util = util_;
        if (sampler_.sample(util, cores_)) {
            util_ = util;
        }

        const double fps = currentFps();
        // 掉帧线固定 -2
        const bool janked = fps < target - 2.0;
        const double regionLow = target - margin;   // 容忍带下界
        const double limit = static_cast<double>(cpu_.hwMax());

        double control = 0.0;

        if (janked) {
            // 真掉帧，大步升
            ++jankStreak_;
            const double need = (1000.0 / fps) - (1000.0 / target);
            const double scaled =
                std::min(need / (1000.0 / target), 0.30);   // 最多 30%
            control = limit * scaled *
                      std::min(1.0 + 0.5 * (jankStreak_ - 1), 3.0);
            aboveSinceNs_ = 0;
        } else if (fps < regionLow) {
            // 低于容忍带，按缺口顶
            jankStreak_ = 0;
            const double deficit = (regionLow - fps) / regionLow;
            control = limit * std::min(deficit * 2.0, 0.25);
            aboveSinceNs_ = 0;
        } else if (fps <= target) {
            // 带内冻结，不累积
            jankStreak_ = 0;
            control = 0;
            aboveSinceNs_ = 0;

            // 负载高且帧率不足
            if (fps < target && cpu_.maxLoad() > 85.0)
                control = limit * 0.03;
        } else {
            // 高于目标，缓降
            jankStreak_ = 0;
            control = 0;
            if (aboveSinceNs_ == 0) aboveSinceNs_ = now;

            const std::uint64_t wait =
                (lastDescendNs_ == 0) ? kAboveSettleNs : kDescendSettleNs;
            if (now - aboveSinceNs_ >= wait) {
                control = -limit * 0.02;    // 一次只降一小步
                aboveSinceNs_ = now;
                lastDescendNs_ = now;
            }
        }

        cpu_.schedule(control, janked, util_, config_.utilTarget, cores_);
        lastControl_ = control;

        if (janked != janked_) {
            janked_ = janked;
            if (lastJankLogNs_ == 0 || now - lastJankLogNs_ >= kLogThrottleNs) {
                lastJankLogNs_ = now;
                logger_.Info(janked ? "检测到掉帧，临时升频" : "帧率恢复");
            }
        }

        observe(now);
    }

    void observe(const std::uint64_t now) {
        if (lastDetailNs_ == 0 || now - lastDetailNs_ >= kDetailNs) {
            lastDetailNs_ = now;
            unsigned long long lagMs = 0;
            int depth = 0;
            if (source_) {
                lagMs = pid_ > 0 && lastFrameNs_ != 0 &&
                                now > lastFrameNs_
                            ? (now - lastFrameNs_) / 1000000ULL
                            : 0;
                depth = source_->depth();
            }
            logger_.Info("线程 %s | CPU %s | 帧龄 %llu 队 %d",
                         sampler_.describe().c_str(), cpu_.describe().c_str(),
                         lagMs, depth);
        }

        if (lastLogNs_ == 0 || now - lastLogNs_ < kLogNs) return;
        lastLogNs_ = now;
        logger_.Info("目标 %d | 实测 %.1f | 控制 %+.0f kHz | util %.2f | "
                     "负载 %.0f%% | fas %d kHz | 最大帧 %.1fms | jank %d big %d",
                     *target_, currentFps(), lastControl_, util_,
                     cpu_.maxLoad(), cpu_.target(), maxFrameMs_,
                     jankCount_, bigJankCount_);
        jankCount_ = bigJankCount_ = 0;
        maxFrameMs_ = 0;
    }

    double currentFps() const {
        if (buffers_.empty()) return 0;
        return 1000.0 * static_cast<double>(buffers_.size()) / bufferTotalMs_;
    }

    void prune(const std::uint64_t now) {
        while (!frameTimes_.empty() &&
               frameTimes_.front() + kPruneNs < now) {
            bufferTotalMs_ -= buffers_.front();
            frameTimes_.pop_front();
            buffers_.pop_front();
        }
        if (bufferTotalMs_ < 0) bufferTotalMs_ = 0;
    }

    static constexpr std::uint64_t kWarmNs = 1000000000ULL;
    static constexpr std::uint64_t kReleaseNs = 3500000000ULL;
    static constexpr std::uint64_t kPruneNs = 3000000000ULL;
    static constexpr std::uint64_t kCalcIntervalNs = 100000000ULL;
    static constexpr std::uint64_t kApplyNs = 50000000ULL;
    static constexpr std::uint64_t kDetailNs = 1000000000ULL;
    static constexpr std::uint64_t kLogNs = 5000000000ULL;
    static constexpr std::uint64_t kLogThrottleNs = 1000000000ULL;
    // 切档防抖：3s驻留/升0.5s/降2s
    static constexpr std::uint64_t kMinDwellNs = 3000000000ULL;
    static constexpr std::uint64_t kRiseConfirmNs = 500000000ULL;
    static constexpr std::uint64_t kFallConfirmNs = 2000000000ULL;
    // 试探降频间隔
    static constexpr std::uint64_t kAboveSettleNs = 2000000000ULL;
    static constexpr std::uint64_t kDescendSettleNs = 1500000000ULL;
    static constexpr int kTargetFrames = 20;
    static constexpr int kApplyFrames = 60;   // 至少 60 帧
    // 与原版和 eBPF 参考实现一致：静默间隙最多计入 100ms。

    const Config& config_;
    FasLogger& logger_;
    CpuRuntime& cpu_;
    ProcessSampler& sampler_;
    FrameSource* source_ = nullptr;

    int pid_ = -1;
    Game game_;
    std::vector<int> candidates_;
    std::string mode_ = "balance";
    std::deque<double> buffers_;
    std::deque<std::uint64_t> frameTimes_;
    double bufferTotalMs_ = 0;
    std::optional<int> target_;

    std::uint64_t usable_ = 0;
    std::uint64_t controlStartNs_ = 0;
    std::uint64_t lastCalcNs_ = 0;
    std::uint64_t lastApplyNs_ = 0;
    std::uint64_t lastFrameNs_ = 0;
    double util_ = 0;
    std::set<int> cores_;
    std::uint64_t lastLogNs_ = 0;
    std::uint64_t lastDetailNs_ = 0;
    std::uint64_t lastJankLogNs_ = 0;
    // 切档状态
    std::optional<int> pendingNext_;
    std::uint64_t pendingSinceNs_ = 0;
    std::uint64_t lastSwitchNs_ = 0;
    // 缓慢降频
    std::uint64_t aboveSinceNs_ = 0;
    std::uint64_t lastDescendNs_ = 0;
    double lastControl_ = 0;
    bool janked_ = false;
    bool disabled_ = true;
    bool released_ = false;
    int jankCount_ = 0;
    int bigJankCount_ = 0;
    int jankStreak_ = 0;
    double maxFrameMs_ = 0;
};

}  // namespace fas
