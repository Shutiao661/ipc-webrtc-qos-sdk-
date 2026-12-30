/* 启用 POSIX 扩展接口（保证 clock_gettime、usleep 在 C99 下正常声明） */
#define _POSIX_C_SOURCE 200809L

#include <com/amazonaws/kinesis/video/webrtcclient/Include.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <time.h>

/* 判定为“卡顿帧”的帧间隔阈值：30fps 理论间隔 33.3ms，超过 100ms（约 3 帧）计为一次卡顿 */
#define FREEZE_THRESHOLD_MS 100.0
/* 最多保留用于排序计算 P50/P95 的帧间隔样本数 */
#define MAX_LATENCY_SAMPLES 10000

/* 全局运行状态、建连完成标志与退出保护标志 */
static volatile int g_running = 1;
static volatile int g_connected = 0;
/* 正在清理资源标志：防止销毁 PeerConnection 时后台线程仍触发回调造成野指针崩溃 */
static volatile int g_closing = 0;

/* 接收端上下文：保存输出文件、CSV 日志文件与统计指标 */
typedef struct {
    FILE *out_fp;                                /* 接收端落盘的 H.264 视频文件 */
    FILE *csv_fp;                                /* 每帧指标 CSV 日志文件 */
    UINT64 frames_recv;                          /* 累计收到的完整帧数 */
    UINT64 bytes_recv;                           /* 累计收到的字节数 */
    UINT64 freeze_count;                         /* 卡顿次数（帧间隔 > 100ms） */
    double first_recv_ms;                        /* 首帧到达的单调时钟时间戳（ms） */
    double last_recv_ms;                         /* 上一帧到达的时间戳（ms） */
    double max_inter_ms;                         /* 最大帧间隔（ms，反映最严重卡顿） */
    double inter_samples[MAX_LATENCY_SAMPLES];   /* 帧间隔数组，用于计算 P50/P95 */
    size_t sample_count;                         /* 已记录的帧间隔样本数 */
} RecvCtx;

/* 获取单调递增时间戳（毫秒），不受系统时间手动调整影响 */
static double now_monotonic_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

/* qsort 升序比较函数，用于计算帧间隔百分位数 P50 / P95 */
static int cmp_double(const void *a, const void *b) {
    double da = *(const double *)a;
    double db = *(const double *)b;
    return (da > db) - (da < db);
}

/* Ctrl+C 信号处理：优雅退出并刷新 CSV 与统计汇总 */
static void sig_handler(int sig) {
    (void)sig;
    g_running = 0;
}

/* ICE Candidate 回调：直接把本地候选地址交给对端（替代 AWS 云信令） */
static VOID on_ice_candidate(UINT64 customData, PCHAR candidateJson) {
    /* 如果进入销毁阶段，直接忽略后续异步回调，避免访问已释放内存 */
    if (g_closing) {
        return;
    }
    PRtcPeerConnection peer = (PRtcPeerConnection)customData;
    if (peer != NULL && candidateJson != NULL) {
        addIceCandidate(peer, candidateJson);
    }
}

/* 连接状态变化回调：监听 ICE/DTLS 握手完成与断连事件 */
static VOID on_conn_state(UINT64 customData, RTC_PEER_CONNECTION_STATE newState) {
    if (g_closing) {
        return;
    }
    const char *role = (const char *)customData;
    printf("[%s] Connection state: %d\n", role, (int)newState);
    if (newState == RTC_PEER_CONNECTION_STATE_CONNECTED) {
        g_connected = 1;
    } else if (newState == RTC_PEER_CONNECTION_STATE_FAILED ||
               newState == RTC_PEER_CONNECTION_STATE_CLOSED) {
        g_running = 0;
    }
}

/* 接收端帧回调：每次 SDK 组完一帧完整 H.264 视频帧后触发 */
static VOID on_frame_received(UINT64 customData, PFrame pFrame) {
    /* 如果进入销毁阶段，直接忽略后续异步回调，避免写入已关闭文件 */
    if (g_closing) {
        return;
    }
    RecvCtx *ctx = (RecvCtx *)customData;
    if (!ctx || !pFrame || !pFrame->frameData || pFrame->size == 0) {
        return;
    }

    double now_ms = now_monotonic_ms();
    double rel_ms = 0.0;
    double inter_ms = 0.0;
    int is_freeze = 0;
    int is_key = (pFrame->flags & FRAME_FLAG_KEY_FRAME) ? 1 : 0;

    if (ctx->frames_recv == 0) {
        /* 记录首帧到达时刻作为相对时间零点 */
        ctx->first_recv_ms = now_ms;
    } else {
        rel_ms = now_ms - ctx->first_recv_ms;
        inter_ms = now_ms - ctx->last_recv_ms;
        if (inter_ms > ctx->max_inter_ms) {
            ctx->max_inter_ms = inter_ms;
        }
        /* 超过阈值记为一次卡顿 */
        if (inter_ms > FREEZE_THRESHOLD_MS) {
            is_freeze = 1;
            ctx->freeze_count++;
        }
        /* 存入样本数组，供结束时统计 P50/P95 */
        if (ctx->sample_count < MAX_LATENCY_SAMPLES) {
            ctx->inter_samples[ctx->sample_count++] = inter_ms;
        }
    }
    ctx->last_recv_ms = now_ms;

    /* 写入 H.264 裸流文件，方便事后用 ffplay 肉眼检查是否花屏 */
    if (ctx->out_fp) {
        fwrite(pFrame->frameData, 1, pFrame->size, ctx->out_fp);
    }

    ctx->frames_recv++;
    ctx->bytes_recv += pFrame->size;

    /* 估算当前帧对应的瞬时码率（kbps）：bytes * 8 / interval_ms */
    double inst_kbps = (inter_ms > 0.1) ? (pFrame->size * 8.0 / inter_ms) : 0.0;

    /* 逐帧写入 CSV，方便后续 Python 绘制定量对比曲线 */
    if (ctx->csv_fp) {
        fprintf(ctx->csv_fp, "%llu,%.2f,%.2f,%u,%d,%d,%.1f\n",
                (unsigned long long)ctx->frames_recv,
                rel_ms, inter_ms, pFrame->size,
                is_key, is_freeze, inst_kbps);
    }

    /* 每收到 30 帧（约 1 秒）在终端打印一次进度 */
    if (ctx->frames_recv % 30 == 0) {
        printf("[RECEIVER] frames=%llu bytes=%llu last_inter=%.1fms freezes=%llu\n",
               (unsigned long long)ctx->frames_recv,
               (unsigned long long)ctx->bytes_recv,
               inter_ms,
               (unsigned long long)ctx->freeze_count);
    }
}

/* 在 Annex-B 码流中查找下一个起始码（00 00 01 或 00 00 00 01） */
static size_t find_start_code(const uint8_t *buf, size_t len, size_t offset) {
    for (size_t i = offset; i + 3 < len; i++) {
        if (buf[i] == 0 && buf[i + 1] == 0 &&
            (buf[i + 2] == 1 || (buf[i + 2] == 0 && buf[i + 3] == 1))) {
            return i;
        }
    }
    return len;
}

/* 判断当前 NALU 是否为关键帧或参数集（5=IDR, 7=SPS, 8=PPS） */
static int is_key_nalu(const uint8_t *data, size_t len) {
    size_t off = (len > 3 && data[2] == 1) ? 3 : 4;
    if (off >= len) return 0;
    uint8_t nalu_type = data[off] & 0x1F;
    return (nalu_type == 5 || nalu_type == 7 || nalu_type == 8);
}

/* 打印实验结束后的汇总指标（P50/P95 帧间隔、卡顿率、平均码率） */
static void print_summary(RecvCtx *ctx, const char *out_path, const char *csv_path) {
    double duration_s = (ctx->frames_recv > 1)
                        ? (ctx->last_recv_ms - ctx->first_recv_ms) / 1000.0
                        : 0.0;
    double avg_kbps = (duration_s > 0.0) ? (ctx->bytes_recv * 8.0 / 1000.0 / duration_s) : 0.0;
    double freeze_rate = (ctx->frames_recv > 1)
                         ? (ctx->freeze_count * 100.0 / (ctx->frames_recv - 1))
                         : 0.0;
    double p50 = 0.0, p95 = 0.0;

    if (ctx->sample_count > 0) {
        qsort(ctx->inter_samples, ctx->sample_count, sizeof(double), cmp_double);
        p50 = ctx->inter_samples[(size_t)(ctx->sample_count * 0.50)];
        size_t p95_idx = (size_t)(
