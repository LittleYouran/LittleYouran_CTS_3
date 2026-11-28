#define _GNU_SOURCE 1


// 帧探针，注入 SF

#include <android/api-level.h>
#include <android/log.h>
#include <dlfcn.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <dobby/dobby.h>

#define TAG_HOOK  "FAS_HOOK"
#define TAG_BATCH "FAS_BATCH"

#define LOGI(tag, ...) __android_log_print(ANDROID_LOG_INFO, tag, __VA_ARGS__)
#define LOGE(tag, ...) __android_log_print(ANDROID_LOG_ERROR, tag, __VA_ARGS__)

#define BATCH_MAX_FRAMES 8
#define BATCH_MAX_NS     (50ULL * 1000000ULL)
#define BATCH_TEXT       1024

static char batchText[BATCH_TEXT];
static size_t batchLen;
static int batchFrames;
static uint64_t batchStartNs;

typedef void (*TraceBeginFn)(uint64_t category, const char* name);

static TraceBeginFn realTraceBegin;
static uint64_t (*realTags)(void);
static void (*realBeginBody)(const char*);

static pthread_mutex_t stateMutex = PTHREAD_MUTEX_INITIALIZER;

static char marker[64];
static atomic_int markerIndex = ATOMIC_VAR_INIT(-1);
static atomic_int resetFrameStart = ATOMIC_VAR_INIT(0);
static atomic_int hookActive = ATOMIC_VAR_INIT(0);
static atomic_int hookReady = ATOMIC_VAR_INIT(0);
static int started;
static uint64_t lastNs;
static unsigned sequence;
static int recent[3] = {40, 40, 40};

#define SAMPLE_N 16
#define CAND_MAX 8
struct Cand {
    char name[56];
    int markerIndex;
    uint64_t lastNs;
    uint64_t win[SAMPLE_N];
    int count;
    int banned;
};
static struct Cand cand[CAND_MAX];
static int candCount;

static const char* markers[] = {
    "composite ",
    "GameEdr_frameEnd",
    "commit ",
    "postComposition",
    "onPostComposition",
    "postCompositionLocked",
    "onMessageRefresh",
    "doComposition",
};

static uint64_t nowNs(void) {
    struct timespec ts = {0, 0};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static void batchPush(const unsigned seq, const uint64_t ts,
                      const uint64_t frameUs, const int flags) {
    char entry[64];
    const int length = snprintf(entry, sizeof(entry), "%u %llu %llu %d", seq,
                                (unsigned long long)ts,
                                (unsigned long long)frameUs, flags);
    if (length <= 0 || length >= (int)sizeof(entry)) return;

    const size_t need = (size_t)length + (batchFrames ? 1 : 0);
    if (batchLen + need + 1 > sizeof(batchText)) return;

    if (batchFrames) batchText[batchLen++] = ';';
    memcpy(batchText + batchLen, entry, (size_t)length);
    batchLen += (size_t)length;
    batchText[batchLen] = '\0';
    ++batchFrames;
}

static int batchFlush(char* out, const size_t size) {
    if (batchFrames == 0) return 0;
    const size_t copy = batchLen < size - 1 ? batchLen : size - 1;
    memcpy(out, batchText, copy);
    out[copy] = '\0';

    const int frames = batchFrames;
    batchText[0] = '\0';
    batchLen = 0;
    batchFrames = 0;
    batchStartNs = 0;
    return frames;
}

static int nameMatch(const char* name, const char* key) {
    const size_t length = strlen(key);
    if (length == 0 || strncmp(name, key, length) != 0) return 0;
    const char next = name[length];
    if (next == '\0') return 1;
    if (key[length - 1] == ' ') return 1;
    return next == ' ' || next == '\n' || next == ':';
}

static int hookRunning(void) {
    return atomic_load_explicit(&hookActive, memory_order_acquire);
}

static void winSort(uint64_t* win, const int n) {
    for (int i = 1; i < n; ++i) {
        const uint64_t value = win[i];
        int j = i - 1;
        while (j >= 0 && win[j] > value) {
            win[j + 1] = win[j];
            --j;
        }
        win[j + 1] = value;
    }
}

// 判定候选，日志外抛
static int judge(struct Cand* c, char* out, const size_t size) {
    if (c->count < SAMPLE_N || c->banned) return 0;

    uint64_t win[SAMPLE_N];
    memcpy(win, c->win, sizeof(win));
    winSort(win, SAMPLE_N);
    const uint64_t lo = win[3];
    const uint64_t hi = win[12];
    const uint64_t med = (win[7] + win[8]) / 2;
    const int stable =
        med >= 2000000ULL && med <= 40000000ULL && hi <= lo * 2;

    if (stable) {
        snprintf(marker, sizeof(marker), "%s", c->name);
        atomic_store_explicit(&markerIndex, c->markerIndex, memory_order_release);
        started = 0;
        sequence = 0;
        recent[0] = recent[1] = recent[2] = 40;
        snprintf(out, size, "marker=%s 通过 med=%lluus", marker,
                 (unsigned long long)(med / 1000ULL));
        return 1;
    }

    c->banned = 1;
    int live = 0;
    for (int i = 0; i < candCount; ++i)
        if (!cand[i].banned) live = 1;
    if (!live && !marker[0]) {
        snprintf(marker, sizeof(marker), "%s", c->name);
        atomic_store_explicit(&markerIndex, c->markerIndex, memory_order_release);
        started = 0;
        snprintf(out, size, "候选全败 用 %s", marker);
        return 2;
    }
    return 0;
}

static struct Cand* candGet(const char* key, const int index) {
    for (int i = 0; i < candCount; ++i)
        if (!strcmp(cand[i].name, key)) return &cand[i];
    if (candCount >= CAND_MAX) return NULL;
    struct Cand* c = &cand[candCount++];
    memset(c, 0, sizeof(*c));
    snprintf(c->name, sizeof(c->name), "%s", key);
    c->markerIndex = index;
    return c;
}

static int candSample(struct Cand* c, const uint64_t now, char* out,
                      const size_t size) {
    if (c->banned) return 0;
    if (c->lastNs == 0) {
        c->lastNs = now;
        return 0;
    }
    const uint64_t delta = now - c->lastNs;
    c->lastNs = now;
    if (delta < 1000000ULL || delta > 120000000ULL) return 0;
    c->win[c->count % SAMPLE_N] = delta;
    ++c->count;
    if (c->count >= SAMPLE_N) {
        c->count = SAMPLE_N;
        return judge(c, out, size);
    }
    return 0;
}

#define LOCKED_N 32
static uint64_t lockedWin[LOCKED_N];
static int lockedCount;

// 健康检查，日志外抛
static int lockedHealth(const uint64_t delta, char* out, const size_t size) {
    lockedWin[lockedCount % LOCKED_N] = delta;
    ++lockedCount;
    if (lockedCount < LOCKED_N || lockedCount % LOCKED_N != 0) return 0;

    uint64_t win[LOCKED_N];
    memcpy(win, lockedWin, sizeof(win));
    winSort(win, LOCKED_N);
    const uint64_t lo = win[3];
    const uint64_t hi = win[28];
    const uint64_t med = (win[15] + win[16]) / 2;
    if (med >= 1500000ULL && med <= 130000000ULL && hi <= lo * 6) return 0;

    snprintf(out, size, "节奏失稳 med=%lluus 重开",
             (unsigned long long)(med / 1000ULL));
    marker[0] = '\0';
    atomic_store_explicit(&markerIndex, -1, memory_order_release);
    atomic_store_explicit(&resetFrameStart, 1, memory_order_release);
    started = 0;
    lockedCount = 0;
    batchText[0] = '\0';
    batchLen = 0;
    batchFrames = 0;
    batchStartNs = 0;
    for (int i = 0; i < candCount; ++i) {
        cand[i].count = 0;
        cand[i].lastNs = 0;
        cand[i].banned = 0;
    }
    return 2;
}

static void onTraceName(const char* name) {
    if (!name || !hookRunning()) return;

    const int selected = atomic_load_explicit(&markerIndex, memory_order_acquire);
    int keyIndex = selected;
    const char* key = selected >= 0 ? markers[selected] : NULL;
    if (selected >= 0) {
        if (!nameMatch(name, key)) return;
    } else {
        for (size_t i = 0; i < sizeof(markers) / sizeof(markers[0]); ++i) {
            if (!nameMatch(name, markers[i])) continue;
            key = markers[i];
            keyIndex = (int)i;
            break;
        }
        if (keyIndex < 0) return;
    }
    if (!hookRunning()) {
        atomic_store_explicit(&resetFrameStart, 1, memory_order_release);
        return;
    }

    char flushText[BATCH_TEXT];
    int flushFrames = 0;
    char hookText[160] = {0};
    int hookLevel = 0;

    pthread_mutex_lock(&stateMutex);
    if (atomic_exchange_explicit(&resetFrameStart, 0, memory_order_acq_rel))
        started = 0;
    const uint64_t now = nowNs();
    const int currentMarker =
        atomic_load_explicit(&markerIndex, memory_order_acquire);
    if (currentMarker >= 0) {
        if (keyIndex == currentMarker) {
            if (!started) {
                started = 1;
                lastNs = now;
            } else {
                const uint64_t frameUs = (now - lastNs) / 1000ULL;
                lastNs = now;
                // 上限放到 1 秒，卡顿不丢
                if (frameUs >= 1000 && frameUs <= 1000000ULL) {
                    // 健康窗只认正常帧
                    if (frameUs <= 130000)
                        hookLevel = lockedHealth(frameUs * 1000ULL, hookText,
                                                 sizeof(hookText));

                    const int frameMs = (int)(frameUs / 1000ULL);
                    int flags = 0;
                    const int average = (recent[0] + recent[1] + recent[2]) / 3;
                    if (frameMs > average * 2) flags = frameMs > 41 ? 2 : 1;
                    if (frameMs < 41) {
                        recent[0] = recent[1];
                        recent[1] = recent[2];
                        recent[2] = frameMs;
                    }
                    if (batchFrames == 0) batchStartNs = now;
                    batchPush(sequence++, now, frameUs, flags);
                    if (batchFrames >= BATCH_MAX_FRAMES ||
                        now - batchStartNs >= BATCH_MAX_NS)
                        flushFrames = batchFlush(flushText, sizeof(flushText));
                }
            }
        }
        pthread_mutex_unlock(&stateMutex);
        // 锁外打日志
        if (flushFrames > 0) LOGI(TAG_BATCH, "%s", flushText);
        if (hookLevel == 2) LOGE(TAG_HOOK, "%s", hookText);
        else if (hookLevel == 1) LOGI(TAG_HOOK, "%s", hookText);
        return;
    }
    if (key) {
        struct Cand* slot = candGet(key, keyIndex);
        if (slot) {
            const int verdict =
                candSample(slot, now, hookText, sizeof(hookText));
            if (verdict) hookLevel = verdict;
        }
    }
    pthread_mutex_unlock(&stateMutex);

    if (hookLevel == 2) LOGE(TAG_HOOK, "%s", hookText);
    else if (hookLevel == 1) LOGI(TAG_HOOK, "%s", hookText);
}

static void hookTraceBegin(uint64_t category, const char* name) {
    if (realTraceBegin) realTraceBegin(category, name);
    onTraceName(name);
}

static void hookBeginBody(const char* name) {
    if (realBeginBody) realBeginBody(name);
    onTraceName(name);
}

// 停用时不强制打开 graphics trace
static uint64_t hookTags(void) {
    const uint64_t tags = realTags ? realTags() : 0;
    return hookRunning() ? (tags | (1ULL << 1)) : tags;
}

static void* resolvePerfettoTraceBegin(void) {
    if (android_get_device_api_level() < 35) return NULL;

    static const char* symbol = "_ZN16tracing_perfetto10traceBeginEmPKc";
    void* address = DobbySymbolResolver(NULL, symbol);
    if (address) return address;

    void* handle = dlopen("libtracing_perfetto.so", RTLD_NOW | RTLD_NOLOAD);
    if (!handle) handle = dlopen("libtracing_perfetto.so", RTLD_NOW);
    if (!handle) return NULL;
    return dlsym(handle, symbol);
}

__attribute__((visibility("default")))
int fas_hook_init(void) {
    if (atomic_load_explicit(&hookReady, memory_order_acquire)) {
        atomic_store_explicit(&hookActive, 0, memory_order_release);
        return 0;
    }

    void* begin = resolvePerfettoTraceBegin();
    if (begin) {
        const int status = DobbyHook(begin, (void*)hookTraceBegin,
                                     (void**)&realTraceBegin);
        if (status == 0 && realTraceBegin) {
            LOGI(TAG_HOOK, "ready mode=perfetto traceBegin=%p", begin);
            atomic_store_explicit(&hookReady, 1, memory_order_release);
            return 0;
        }
        LOGE(TAG_HOOK, "perfetto hook failed status=%d", status);
    }

    void* tags = DobbySymbolResolver(NULL, "atrace_get_enabled_tags");
    begin = DobbySymbolResolver(NULL, "atrace_begin_body");
    if (!tags || !begin) {
        LOGE(TAG_HOOK, "resolve failed tags=%p begin=%p", tags, begin);
        return 1;
    }
    const int tagsStatus = DobbyHook(tags, (void*)hookTags, (void**)&realTags);
    if (tagsStatus != 0 || !realTags) {
        LOGE(TAG_HOOK, "atrace tags hook failed status=%d", tagsStatus);
        return 1;
    }
    const int beginStatus =
        DobbyHook(begin, (void*)hookBeginBody, (void**)&realBeginBody);
    if (beginStatus != 0 || !realBeginBody) {
        DobbyDestroy(tags);
        realTags = NULL;
        LOGE(TAG_HOOK, "atrace begin hook failed status=%d", beginStatus);
        return 1;
    }
    LOGI(TAG_HOOK, "ready mode=atrace tags=%p begin=%p", tags, begin);
    atomic_store_explicit(&hookReady, 1, memory_order_release);
    return 0;
}

__attribute__((visibility("default")))
int fas_hook_enable(void) {
    if (!atomic_load_explicit(&hookReady, memory_order_acquire)) return 1;
    pthread_mutex_lock(&stateMutex);
    started = 0;
    lockedCount = 0;
    recent[0] = recent[1] = recent[2] = 40;
    atomic_store_explicit(&resetFrameStart, 0, memory_order_release);
    atomic_store_explicit(&hookActive, 1, memory_order_release);
    pthread_mutex_unlock(&stateMutex);
    return 0;
}

__attribute__((visibility("default")))
int fas_hook_disable(void) {
    atomic_store_explicit(&hookActive, 0, memory_order_release);
    pthread_mutex_lock(&stateMutex);
    started = 0;
    lockedCount = 0;
    recent[0] = recent[1] = recent[2] = 40;
    batchText[0] = '\0';
    batchLen = 0;
    batchFrames = 0;
    batchStartNs = 0;
    pthread_mutex_unlock(&stateMutex);
    return 0;
}
