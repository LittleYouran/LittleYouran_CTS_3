#include "scheduler.hpp"

int main(void) {
    Schedule sched;
    // 真正挂起等信号, 不做定时轮询
    for (;;) {
        (void)pause();
    }
}
