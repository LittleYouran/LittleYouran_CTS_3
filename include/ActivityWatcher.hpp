#pragma once

#include <csignal>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <functional>
#include <string>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

// 焦点应用监听
class ActivityWatcher {
public:
    using Callback = std::function<void(const std::string&)>;

    void start(Callback callback) {
        callback_ = std::move(callback);
        std::thread([this] { loop(); }).detach();
    }

private:
    // 起 logcat 子进程
    int spawn() {
        int pipes[2];
        if (pipe(pipes) != 0) return -1;

        const pid_t pid = fork();
        if (pid < 0) {
            close(pipes[0]);
            close(pipes[1]);
            return -1;
        }
        if (pid == 0) {
            dup2(pipes[1], STDOUT_FILENO);
            dup2(pipes[1], STDERR_FILENO);
            const int devNull = open("/dev/null", O_RDONLY);
            if (devNull >= 0) {
                dup2(devNull, STDIN_FILENO);
                close(devNull);
            }
            close(pipes[0]);
            close(pipes[1]);
            execlp("logcat", "logcat", "-b", "events", "-v", "time",
                   "-s", "input_focus:I", "wm_on_resume_called:I",
                   static_cast<char*>(nullptr));
            _exit(127);
        }

        close(pipes[1]);
        fd_ = pipes[0];
        return pid;
    }

    void loop() {
        while (true) {
            const pid_t pid = spawn();
            if (pid <= 0) {
                usleep(1000000);
                continue;
            }

            // 直接读管道，避开 stdio 缓冲
            std::string pending;
            char chunk[2048];
            while (true) {
                const ssize_t length = read(fd_, chunk, sizeof(chunk) - 1);
                if (length <= 0) break;
                chunk[length] = '\0';
                pending.append(chunk, static_cast<std::size_t>(length));

                std::size_t start = 0;
                std::size_t pos = 0;
                while ((pos = pending.find('\n', start)) != std::string::npos) {
                    handle(pending.substr(start, pos - start).c_str());
                    start = pos + 1;
                }
                if (start > 0) pending.erase(0, start);
                if (pending.size() > 8192) pending.clear();
            }

            close(fd_);
            kill(pid, SIGKILL);
            waitpid(pid, nullptr, 0);
            usleep(500000);          // 断开后重连
        }
    }

    // 行里取包名
    void handle(const char* line) {
        // 丢掉回放的历史行
        int hh = 0;
        int mm = 0;
        int ss = 0;
        if (sscanf(line, "%*d-%*d %d:%d:%d", &hh, &mm, &ss) == 3) {
            struct tm local {};
            const time_t now = time(nullptr);
            localtime_r(&now, &local);
            const int nowSec = local.tm_hour * 3600 + local.tm_min * 60 + local.tm_sec;
            const int lineSec = hh * 3600 + mm * 60 + ss;
            const int gap = nowSec > lineSec ? nowSec - lineSec : lineSec - nowSec;
            if (gap > 5) return;
        }

        // 从右找，跳过 tag 的 I/
        const char* slash = strrchr(line, '/');
        if (!slash) return;

        const char* begin = slash;
        while (begin > line &&
               (std::isalnum(static_cast<unsigned char>(begin[-1])) ||
                begin[-1] == '.' || begin[-1] == '_'))
            --begin;
        if (begin == slash) return;

        std::string package(begin, slash);
        if (package.find('.') == std::string::npos) return;
        if (package == last_) return;    // 去重
        last_ = package;
        if (callback_) callback_(package);
    }

    Callback callback_;
    std::string last_;
    int fd_ = -1;
};
