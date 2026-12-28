#include "glfall.h"
#include <SDL.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <netdb.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <time.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* ============ Thread-safe Ring Buffer ============ */

bool glfall_ring_init(GlfallRing *r, uint32_t capacity_pow2) {
    memset(r, 0, sizeof(*r));
    if (capacity_pow2 < 1024 || (capacity_pow2 & (capacity_pow2 - 1)) != 0) {
        return false;
    }
    r->data = (float *)calloc(capacity_pow2, sizeof(float));
    if (!r->data) return false;

    pthread_mutex_t *mtx = (pthread_mutex_t *)malloc(sizeof(pthread_mutex_t));
    if (!mtx) {
        free(r->data);
        r->data = NULL;
        return false;
    }
    pthread_mutex_init(mtx, NULL);
    r->mutex = mtx;
    r->capacity = capacity_pow2;
    r->mask = capacity_pow2 - 1;
    return true;
}

void glfall_ring_free(GlfallRing *r) {
    if (!r) return;
    if (r->mutex) {
        pthread_mutex_t *mtx = (pthread_mutex_t *)r->mutex;
        pthread_mutex_destroy(mtx);
        free(mtx);
        r->mutex = NULL;
    }
    free(r->data);
    memset(r, 0, sizeof(*r));
}

void glfall_ring_clear(GlfallRing *r) {
    if (!r || !r->mutex) return;
    pthread_mutex_t *mtx = (pthread_mutex_t *)r->mutex;
    pthread_mutex_lock(mtx);
    r->head = 0;
    r->tail = 0;
    pthread_mutex_unlock(mtx);
}

uint32_t glfall_ring_available(GlfallRing *r) {
    if (!r || !r->mutex) return 0;
    pthread_mutex_t *mtx = (pthread_mutex_t *)r->mutex;
    pthread_mutex_lock(mtx);
    uint32_t avail = r->head - r->tail;
    pthread_mutex_unlock(mtx);
    return avail;
}

uint32_t glfall_ring_push(GlfallRing *r, const float *src, uint32_t count) {
    if (!r || !r->mutex || !src || count == 0) return 0;
    pthread_mutex_t *mtx = (pthread_mutex_t *)r->mutex;
    pthread_mutex_lock(mtx);

    /* If incoming exceeds capacity, keep only the newest capacity samples */
    if (count > r->capacity) {
        src += (count - r->capacity);
        r->dropped += (count - r->capacity);
        count = r->capacity;
    }

    uint32_t used = r->head - r->tail;
    uint32_t free_space = r->capacity - used;
    if (count > free_space) {
        uint32_t drop = count - free_space;
        r->tail += drop;
        r->dropped += drop;
    }

    uint32_t pos = r->head & r->mask;
    uint32_t first = r->capacity - pos;
    if (first > count) first = count;
    memcpy(r->data + pos, src, first * sizeof(float));
    if (count > first) {
        memcpy(r->data, src + first, (count - first) * sizeof(float));
    }
    r->head += count;

    pthread_mutex_unlock(mtx);
    return count;
}

uint32_t glfall_ring_pop(GlfallRing *r, float *dst, uint32_t count) {
    if (!r || !r->mutex || !dst || count == 0) return 0;
    pthread_mutex_t *mtx = (pthread_mutex_t *)r->mutex;
    pthread_mutex_lock(mtx);

    uint32_t avail = r->head - r->tail;
    if (avail < count) {
        pthread_mutex_unlock(mtx);
        return 0;
    }
    /* If ring fell behind by > 4 frames, jump forward to stay low-latency */
    if (avail > count * 4) {
        uint32_t skip = avail - count * 2;
        r->tail += skip;
        r->dropped += skip;
    }

    uint32_t pos = r->tail & r->mask;
    uint32_t first = r->capacity - pos;
    if (first > count) first = count;
    memcpy(dst, r->data + pos, first * sizeof(float));
    if (count > first) {
        memcpy(dst + first, r->data, (count - first) * sizeof(float));
    }
    r->tail += count;

    pthread_mutex_unlock(mtx);
    return count;
}

uint32_t glfall_ring_peek_hop(GlfallRing *r, float *dst, uint32_t n_frames, uint32_t hop_frames) {
    if (!r || !r->mutex || !dst || n_frames == 0) return 0;
    if (hop_frames == 0) hop_frames = n_frames;
    if (hop_frames > n_frames) hop_frames = n_frames;

    pthread_mutex_t *mtx = (pthread_mutex_t *)r->mutex;
    pthread_mutex_lock(mtx);

    uint32_t avail = r->head - r->tail;
    if (avail < n_frames) {
        pthread_mutex_unlock(mtx);
        return 0;
    }

    /* Stay low-latency if the producer ran far ahead, same policy as pop,
       but keep the skip aligned to the hop so overlap phase is preserved. */
    if (avail > n_frames * 4u) {
        uint32_t skip = avail - n_frames * 2u;
        if (hop_frames > 1u) skip -= skip % hop_frames;
        r->tail += skip;
        r->dropped += skip;
    }

    uint32_t pos = r->tail & r->mask;
    uint32_t first = r->capacity - pos;
    if (first > n_frames) first = n_frames;
    memcpy(dst, r->data + pos, first * sizeof(float));
    if (n_frames > first) {
        memcpy(dst + first, r->data, (n_frames - first) * sizeof(float));
    }
    r->tail += hop_frames;

    pthread_mutex_unlock(mtx);
    return n_frames;
}

/* ============ rtl_tcp Command Encoder ============ */

void glfall_rtltcp_encode_cmd(uint8_t cmd, uint32_t param, uint8_t out[5]) {
    out[0] = cmd;
    out[1] = (uint8_t)((param >> 24) & 0xFFu);
    out[2] = (uint8_t)((param >> 16) & 0xFFu);
    out[3] = (uint8_t)((param >> 8) & 0xFFu);
    out[4] = (uint8_t)(param & 0xFFu);
}


/* ============ Partial-read carry (odd/short reads) ============ */

void glfall_carry_init(GlfallByteCarry *c) {
    if (!c) return;
    memset(c->carry, 0, sizeof(c->carry));
    c->carry_len = 0;
}

static size_t carry_frame_bytes(GlfallSampleFormat fmt) {
    return (fmt == FMT_CF32) ? 8u : 2u;
}

static size_t decode_frame(GlfallSampleFormat fmt, const uint8_t *frame, float *out, size_t out_cap, size_t produced) {
    if (fmt == FMT_S16) {
        if (produced + 1u > out_cap) return produced;
        int16_t v = 0;
        memcpy(&v, frame, sizeof(v));
        out[produced++] = (float)v * (1.0f / 32768.0f);
        return produced;
    }
    if (fmt == FMT_CF32) {
        if (produced + 2u > out_cap) return produced;
        float iq[2];
        memcpy(iq, frame, sizeof(iq));
        out[produced++] = iq[0];
        out[produced++] = iq[1];
        return produced;
    }
    /* FMT_U8 interleaved I/Q */
    if (produced + 2u > out_cap) return produced;
    out[produced++] = ((float)frame[0] - 127.5f) * (1.0f / 127.5f);
    out[produced++] = ((float)frame[1] - 127.5f) * (1.0f / 127.5f);
    return produced;
}

size_t glfall_carry_feed(GlfallByteCarry *c, GlfallSampleFormat fmt,
                        const uint8_t *data, size_t n,
                        float *out, size_t out_cap) {
    if (!c || !out || out_cap == 0) return 0;
    if (n > 0 && !data) return 0;

    const size_t fb = carry_frame_bytes(fmt);
    size_t produced = 0;
    size_t pos = 0;

    while (pos < n) {
        if (c->carry_len > 0 || (n - pos) < fb) {
            size_t need = fb - c->carry_len;
            size_t take = n - pos;
            if (take > need) take = need;
            memcpy(c->carry + c->carry_len, data + pos, take);
            c->carry_len += take;
            pos += take;
            if (c->carry_len < fb) break;
            produced = decode_frame(fmt, c->carry, out, out_cap, produced);
            c->carry_len = 0;
        } else {
            produced = decode_frame(fmt, data + pos, out, out_cap, produced);
            pos += fb;
        }
    }
    return produced;
}

/* ============ Source Implementation ============ */

struct GlfallSource {
    GlfallSourceKind kind;
    GlfallSampleFormat fmt;
    double freq_hz;
    double rate_hz;
    double gain_db;
    bool auto_gain;

    char tcp_host[256];
    int tcp_port;
    int rtl_index;
    char vlf_device[256];
    bool vlf_device_set;
    bool rate_explicit;

    /* Continuous VLF sim history so 50% overlap is a real sliding window. */
    float vlf_hist[GLFALL_MAX_FFT];
    int vlf_hist_fft;

    GlfallRing ring;

    /* Thread / IO state */
    pthread_t thread;
    bool thread_running;
    _Atomic int stop_flag;
    _Atomic int connected;

    int sock_fd;
    pthread_mutex_t sock_mtx;

    pid_t child_pid;
    pthread_mutex_t child_mtx;
    int pipe_fd;

    SDL_AudioDeviceID audio_dev;
    SDL_AudioFormat audio_fmt;

    pthread_mutex_t status_mtx;
    char status[320];

    /* Sim state */
    uint64_t rng;
    double sim_time;
    double phase[8];
};

static void set_status(GlfallSource *s, const char *msg) {
    pthread_mutex_lock(&s->status_mtx);
    snprintf(s->status, sizeof(s->status), "%s", msg ? msg : "");
    pthread_mutex_unlock(&s->status_mtx);
}

static uint32_t xorshift32(uint64_t *st) {
    uint64_t x = *st;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    *st = x;
    return (uint32_t)(x & 0xFFFFFFFFu);
}

static float rand_uniform(uint64_t *st) {
    return (float)(xorshift32(st) >> 8) * (1.0f / 16777216.0f);
}

static float rand_gauss(uint64_t *st) {
    /* Fast Irwin-Hall approximation (mean 0, var 1) */
    float s = 0.0f;
    for (int i = 0; i < 6; i++) s += rand_uniform(st);
    return (s - 3.0f) * 1.41421356f;
}

/* ---- rtl_tcp helpers ---- */

static bool send_all_locked(int fd, const uint8_t *buf, size_t len) {
    if (fd < 0) return false;
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = send(fd, buf + sent, len - sent, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
        sent += (size_t)n;
    }
    return true;
}

static bool rtltcp_send_cmd(GlfallSource *s, uint8_t cmd, uint32_t param) {
    uint8_t pkt[5];
    glfall_rtltcp_encode_cmd(cmd, param, pkt);
    pthread_mutex_lock(&s->sock_mtx);
    bool ok = send_all_locked(s->sock_fd, pkt, sizeof(pkt));
    pthread_mutex_unlock(&s->sock_mtx);
    return ok;
}

static int connect_tcp_timeout(const char *host, int port, int timeout_ms, _Atomic int *stop_flag) {
    char port_str[16];
    snprintf(port_str, sizeof(port_str), "%d", port);

    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;

    struct addrinfo *res = NULL;
    if (getaddrinfo(host, port_str, &hints, &res) != 0) {
        return -1;
    }

    int fd = -1;
    for (struct addrinfo *rp = res; rp != NULL; rp = rp->ai_next) {
        if (atomic_load(stop_flag)) break;
        int sfd = socket(rp->ai_family, rp->ai_socktype, rp->ai_protocol);
        if (sfd < 0) continue;
        int fdflags = fcntl(sfd, F_GETFD, 0);
        if (fdflags >= 0) fcntl(sfd, F_SETFD, fdflags | FD_CLOEXEC);

        int flags = fcntl(sfd, F_GETFL, 0);
        if (flags >= 0) fcntl(sfd, F_SETFL, flags | O_NONBLOCK);

        int rc = connect(sfd, rp->ai_addr, rp->ai_addrlen);
        if (rc == 0) {
            fd = sfd;
            break;
        }
        if (errno == EINPROGRESS) {
            struct pollfd pfd;
            pfd.fd = sfd;
            pfd.events = POLLOUT;
            pfd.revents = 0;
            int pr = poll(&pfd, 1, timeout_ms);
            if (pr > 0) {
                int err = 0;
                socklen_t elen = sizeof(err);
                if (getsockopt(sfd, SOL_SOCKET, SO_ERROR, &err, &elen) == 0 && err == 0) {
                    fd = sfd;
                    break;
                }
            }
        }
        close(sfd);
    }

    freeaddrinfo(res);
    return fd;
}

static void *rtltcp_thread(void *arg) {
    GlfallSource *s = (GlfallSource *)arg;
    uint8_t raw[16384];
    float fbuf[16384];
    GlfallByteCarry carry;
    glfall_carry_init(&carry);

    char msg[320];
    snprintf(msg, sizeof(msg), "TCP connecting %s:%d...", s->tcp_host, s->tcp_port);
    set_status(s, msg);

    int fd = connect_tcp_timeout(s->tcp_host, s->tcp_port, 2500, &s->stop_flag);
    if (fd < 0) {
        snprintf(msg, sizeof(msg), "TCP failed %s:%d", s->tcp_host, s->tcp_port);
        set_status(s, msg);
        atomic_store(&s->connected, 0);
        return NULL;
    }

    /* Read 12-byte RTL0 header with a bounded overall timeout. */
    uint8_t hdr[12];
    size_t got = 0;
    struct timespec t0;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    const long header_timeout_ms = 5000;
    while (got < sizeof(hdr) && !atomic_load(&s->stop_flag)) {
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        long elapsed_ms = (now.tv_sec - t0.tv_sec) * 1000L +
                          (now.tv_nsec - t0.tv_nsec) / 1000000L;
        if (elapsed_ms >= header_timeout_ms) break;
        int wait_ms = (int)(header_timeout_ms - elapsed_ms);
        if (wait_ms > 250) wait_ms = 250;
        if (wait_ms < 1) wait_ms = 1;

        struct pollfd pfd = { fd, POLLIN, 0 };
        int pr = poll(&pfd, 1, wait_ms);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (pr == 0) continue;
        ssize_t n = recv(fd, hdr + got, sizeof(hdr) - got, 0);
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
            break;
        }
        if (n == 0) break;
        got += (size_t)n;
    }

    if (got < sizeof(hdr) || memcmp(hdr, "RTL0", 4) != 0) {
        close(fd);
        snprintf(msg, sizeof(msg), "TCP bad RTL0 hdr %s:%d", s->tcp_host, s->tcp_port);
        set_status(s, msg);
        atomic_store(&s->connected, 0);
        return NULL;
    }

    pthread_mutex_lock(&s->sock_mtx);
    s->sock_fd = fd;
    pthread_mutex_unlock(&s->sock_mtx);

    /* Send initial tuning commands */
    rtltcp_send_cmd(s, RTLTCP_CMD_SET_RATE, (uint32_t)s->rate_hz);
    rtltcp_send_cmd(s, RTLTCP_CMD_SET_FREQ, (uint32_t)s->freq_hz);
    rtltcp_send_cmd(s, RTLTCP_CMD_SET_GAIN_MODE, s->auto_gain ? 0u : 1u);
    if (!s->auto_gain) {
        rtltcp_send_cmd(s, RTLTCP_CMD_SET_GAIN, (uint32_t)(s->gain_db * 10.0));
    }

    atomic_store(&s->connected, 1);
    snprintf(msg, sizeof(msg), "RTL-TCP %s:%d", s->tcp_host, s->tcp_port);
    set_status(s, msg);

    while (!atomic_load(&s->stop_flag)) {
        struct pollfd pfd = { fd, POLLIN, 0 };
        int pr = poll(&pfd, 1, 100);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (pr == 0) continue;

        ssize_t n = recv(fd, raw, sizeof(raw), 0);
        if (n <= 0) {
            if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) {
                continue;
            }
            break;
        }
        size_t count = glfall_carry_feed(&carry, FMT_U8, raw, (size_t)n,
                                        fbuf, sizeof(fbuf) / sizeof(fbuf[0]));
        if (count > 0) glfall_ring_push(&s->ring, fbuf, (uint32_t)count);
    }

    pthread_mutex_lock(&s->sock_mtx);
    if (s->sock_fd >= 0) {
        close(s->sock_fd);
        s->sock_fd = -1;
    }
    pthread_mutex_unlock(&s->sock_mtx);
    atomic_store(&s->connected, 0);
    if (!atomic_load(&s->stop_flag)) {
        snprintf(msg, sizeof(msg), "TCP disconnected %s:%d", s->tcp_host, s->tcp_port);
        set_status(s, msg);
    }
    return NULL;
}

/* ---- Direct rtl_sdr child pipe ---- */

static void sleep_ms(long ms) {
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (ms % 1000) * 1000000L;
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {
    }
}

/* Reap rtl_sdr if it has already exited. Leaves child_pid set if still running. */
static void reap_rtl_child_if_exited(GlfallSource *s) {
    pthread_mutex_lock(&s->child_mtx);
    if (s->child_pid > 0) {
        int status = 0;
        pid_t r;
        do {
            r = waitpid(s->child_pid, &status, WNOHANG);
        } while (r < 0 && errno == EINTR);
        if (r == s->child_pid || (r < 0 && errno == ECHILD)) {
            s->child_pid = -1;
        }
    }
    pthread_mutex_unlock(&s->child_mtx);
}

static void stop_rtl_child(GlfallSource *s) {
    if (s->pipe_fd >= 0) {
        close(s->pipe_fd);
        s->pipe_fd = -1;
    }

    pthread_mutex_lock(&s->child_mtx);
    pid_t pid = s->child_pid;
    pthread_mutex_unlock(&s->child_mtx);
    if (pid <= 0) return;

    kill(pid, SIGTERM);

    bool reaped = false;
    for (int i = 0; i < 50; i++) {
        int status = 0;
        pid_t r;
        do {
            r = waitpid(pid, &status, WNOHANG);
        } while (r < 0 && errno == EINTR);
        if (r == pid || (r < 0 && errno == ECHILD)) {
            reaped = true;
            break;
        }
        if (r < 0) break;
        sleep_ms(10);
    }

    if (!reaped) {
        kill(pid, SIGKILL);
        int status = 0;
        pid_t r;
        do {
            r = waitpid(pid, &status, 0);
        } while (r < 0 && errno == EINTR);
        (void)r;
    }

    pthread_mutex_lock(&s->child_mtx);
    if (s->child_pid == pid) s->child_pid = -1;
    pthread_mutex_unlock(&s->child_mtx);
}

static bool spawn_rtl_child(GlfallSource *s) {
    int pfd[2];
    if (pipe(pfd) != 0) return false;
    for (int i = 0; i < 2; i++) {
        int fdflags = fcntl(pfd[i], F_GETFD, 0);
        if (fdflags >= 0) fcntl(pfd[i], F_SETFD, fdflags | FD_CLOEXEC);
    }

    pid_t pid = fork();
    if (pid < 0) {
        close(pfd[0]);
        close(pfd[1]);
        return false;
    }
    if (pid == 0) {
        close(pfd[0]);
        dup2(pfd[1], STDOUT_FILENO);
        close(pfd[1]);
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            dup2(devnull, STDERR_FILENO);
            close(devnull);
        }
        char dev_s[32], freq_s[32], rate_s[32], gain_s[32];
        snprintf(dev_s, sizeof(dev_s), "%d", s->rtl_index);
        snprintf(freq_s, sizeof(freq_s), "%.0f", s->freq_hz);
        snprintf(rate_s, sizeof(rate_s), "%.0f", s->rate_hz);
        if (!s->auto_gain) {
            snprintf(gain_s, sizeof(gain_s), "%.1f", s->gain_db);
            char *argv[] = {
                "rtl_sdr", "-d", dev_s, "-f", freq_s, "-s", rate_s, "-g", gain_s, "-", NULL
            };
            execvp("rtl_sdr", argv);
        } else {
            char *argv[] = {
                "rtl_sdr", "-d", dev_s, "-f", freq_s, "-s", rate_s, "-", NULL
            };
            execvp("rtl_sdr", argv);
        }
        _exit(127);
    }

    close(pfd[1]);
    int flags = fcntl(pfd[0], F_GETFL, 0);
    if (flags >= 0) fcntl(pfd[0], F_SETFL, flags | O_NONBLOCK);
    pthread_mutex_lock(&s->child_mtx);
    s->child_pid = pid;
    pthread_mutex_unlock(&s->child_mtx);
    s->pipe_fd = pfd[0];
    return true;
}

static void *rtl_direct_thread(void *arg) {
    GlfallSource *s = (GlfallSource *)arg;
    uint8_t raw[16384];
    float fbuf[16384];
    GlfallByteCarry carry;
    glfall_carry_init(&carry);

    if (!spawn_rtl_child(s)) {
        set_status(s, "RTL-SDR spawn failed");
        atomic_store(&s->connected, 0);
        return NULL;
    }

    atomic_store(&s->connected, 1);
    char msg[320];
    snprintf(msg, sizeof(msg), "RTL-SDR #%d", s->rtl_index);
    set_status(s, msg);

    while (!atomic_load(&s->stop_flag)) {
        if (s->pipe_fd < 0) break;
        struct pollfd pfd = { s->pipe_fd, POLLIN, 0 };
        int pr = poll(&pfd, 1, 100);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (pr == 0) continue;

        ssize_t n = read(s->pipe_fd, raw, sizeof(raw));
        if (n <= 0) {
            if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
            break;
        }
        size_t count = glfall_carry_feed(&carry, FMT_U8, raw, (size_t)n,
                                        fbuf, sizeof(fbuf) / sizeof(fbuf[0]));
        if (count > 0) glfall_ring_push(&s->ring, fbuf, (uint32_t)count);
    }

    /* Child closed the pipe (self-exit or crash): reap so it cannot linger as a zombie. */
    reap_rtl_child_if_exited(s);

    atomic_store(&s->connected, 0);
    if (!atomic_load(&s->stop_flag)) {
        set_status(s, "RTL-SDR stream ended");
    }
    return NULL;
}

/* ---- Stdin pipe reader ---- */

static void *stdin_thread(void *arg) {
    GlfallSource *s = (GlfallSource *)arg;
    uint8_t raw[16384];
    float fbuf[16384];
    GlfallByteCarry carry;
    glfall_carry_init(&carry);

    /* Never mutate STDIN_FILENO flags. poll() keeps stop_flag responsive. */
    atomic_store(&s->connected, 1);
    set_status(s, s->fmt == FMT_CF32 ? "STDIN cf32" :
                  s->fmt == FMT_S16  ? "STDIN s16" : "STDIN u8");

    while (!atomic_load(&s->stop_flag)) {
        struct pollfd pfd = { STDIN_FILENO, POLLIN, 0 };
        int pr = poll(&pfd, 1, 50);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (pr == 0) continue;

        ssize_t n = read(STDIN_FILENO, raw, sizeof(raw));
        if (n <= 0) {
            if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
            break;
        }

        size_t count = glfall_carry_feed(&carry, s->fmt, raw, (size_t)n,
                                        fbuf, sizeof(fbuf) / sizeof(fbuf[0]));
        if (count > 0) glfall_ring_push(&s->ring, fbuf, (uint32_t)count);
    }

    atomic_store(&s->connected, 0);
    if (!atomic_load(&s->stop_flag)) set_status(s, "STDIN EOF");
    return NULL;
}

/* ---- SDL2 VLF Audio Capture ---- */

static void vlf_audio_callback(void *userdata, Uint8 *stream, int len) {
    GlfallSource *s = (GlfallSource *)userdata;
    if (!s || !stream || len <= 0) return;

    if (s->audio_fmt == AUDIO_F32SYS) {
        uint32_t count = (uint32_t)(len / (int)sizeof(float));
        glfall_ring_push(&s->ring, (const float *)stream, count);
    } else if (s->audio_fmt == AUDIO_S16SYS) {
        uint32_t count = (uint32_t)(len / (int)sizeof(int16_t));
        const int16_t *in = (const int16_t *)stream;
        float tmp[4096];
        uint32_t off = 0;
        while (off < count) {
            uint32_t chunk = count - off;
            if (chunk > 4096) chunk = 4096;
            for (uint32_t i = 0; i < chunk; i++) {
                tmp[i] = (float)in[off + i] * (1.0f / 32768.0f);
            }
            glfall_ring_push(&s->ring, tmp, chunk);
            off += chunk;
        }
    }
}

void glfall_list_audio_devices(void) {
    if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) {
        fprintf(stderr, "SDL audio init failed: %s\n", SDL_GetError());
        return;
    }
    int count = SDL_GetNumAudioDevices(1);
    printf("VLF Audio Capture Devices (%d):\n", count > 0 ? count : 0);
    for (int i = 0; i < count; i++) {
        const char *name = SDL_GetAudioDeviceName(i, 1);
        printf("  [%d] %s\n", i, name ? name : "(unknown)");
    }
    if (count <= 0) {
        printf("  (none detected)\n");
    }
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
}

/* Returns true on success. *out_name is NULL for the default device.
   If the user explicitly named a device and nothing matches, returns false. */
static bool resolve_audio_device(const char *spec, bool spec_set, const char **out_name) {
    if (!out_name) return false;
    *out_name = NULL;
    if (!spec_set || !spec || spec[0] == '\0') return true; /* default device */
    int count = SDL_GetNumAudioDevices(1);
    if (count <= 0) return false;

    /* Check if numeric index */
    char *end = NULL;
    long idx = strtol(spec, &end, 10);
    if (end && *end == '\0' && idx >= 0 && idx < count) {
        *out_name = SDL_GetAudioDeviceName((int)idx, 1);
        return *out_name != NULL;
    }

    /* Substring match (case-insensitive) */
    size_t slen = strlen(spec);
    for (int i = 0; i < count; i++) {
        const char *name = SDL_GetAudioDeviceName(i, 1);
        if (!name) continue;
        size_t nlen = strlen(name);
        if (slen > nlen) continue;
        for (size_t j = 0; j + slen <= nlen; j++) {
            bool match = true;
            for (size_t k = 0; k < slen; k++) {
                char a = name[j + k];
                char b = spec[k];
                if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
                if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
                if (a != b) { match = false; break; }
            }
            if (match) {
                *out_name = name;
                return true;
            }
        }
    }
    return false;
}

/* ---- Synthetic RF & VLF Generators ---- */

static void gen_sim_rf_frame(GlfallSource *s, float *iq, int n) {
    double dt = 1.0 / s->rate_hz;
    double t0 = s->sim_time;
    double frame_dur = (double)n * dt;

    /* Slow modulation / meteor / burst parameters evaluated per frame */
    double sweep_hz = 0.72e6 + 0.18e6 * sin(t0 * 0.45);
    /* Meteor scatter pings: periodic ionized bursts with sharp rise & exponential tail */
    double m1_cyc = fmod(t0, 4.2);
    float m1_amp = (m1_cyc < 0.95) ? (0.14f * expf((float)(-m1_cyc * 3.2))) : 0.0f;
    double m2_cyc = fmod(t0 + 2.1, 5.7);
    float m2_amp = (m2_cyc < 0.75) ? (0.11f * expf((float)(-m2_cyc * 3.8))) : 0.0f;

    /* CW Morse-like beacon keying */
    int cw_slot = (int)(t0 * 5.0) % 16;
    float cw_amp = (cw_slot == 0 || cw_slot == 1 || cw_slot == 3 ||
                    cw_slot == 6 || cw_slot == 7 || cw_slot == 8 ||
                    cw_slot == 11) ? 0.16f : 0.01f;

    /* Occasional short burst transient */
    double b_cyc = fmod(t0 + 0.8, 3.1);
    float burst_amp = (b_cyc < 0.12) ? 0.09f : 0.0f;

    /* Narrowband FM modulation frequency */
    double fm_dev = 65e3 * sin(t0 * 9.5) + 32e3 * sin(t0 * 23.0);

    double f_fm   = -0.76e6 + fm_dev;
    double f_cw   = -0.18e6;
    double f_m1   = -0.44e6 + 1500.0 * m1_cyc; /* slight Doppler */
    double f_m2   =  0.11e6 - 1200.0 * m2_cyc;
    double f_swp  = sweep_hz;
    double f_bst  = -0.02e6 + 40e3 * sin(t0 * 40.0);

    /* Wideband digital block: 8 subcarriers spanning +0.26 to +0.50 MHz */
    for (int i = 0; i < n; i++) {
        double ti = (double)i * dt;

        /* Base complex Gaussian noise (~ -82 dB in 1024-pt FFT) */
        float re = rand_gauss(&s->rng) * 0.0028f;
        float im = rand_gauss(&s->rng) * 0.0028f;

        /* 1. Strong FM broadcast carrier */
        double a0 = s->phase[0] + 2.0 * M_PI * f_fm * ti;
        re += 0.13f * (float)cos(a0);
        im += 0.13f * (float)sin(a0);

        /* 2. Keyed CW beacon */
        double a1 = s->phase[1] + 2.0 * M_PI * f_cw * ti;
        re += cw_amp * (float)cos(a1);
        im += cw_amp * (float)sin(a1);

        /* 3. Sweeping beacon */
        double a2 = s->phase[2] + 2.0 * M_PI * f_swp * ti;
        re += 0.085f * (float)cos(a2);
        im += 0.085f * (float)sin(a2);

        /* 4. Meteor scatter pings */
        if (m1_amp > 0.002f) {
            double a3 = s->phase[3] + 2.0 * M_PI * f_m1 * ti;
            re += m1_amp * (float)cos(a3);
            im += m1_amp * (float)sin(a3);
        }
        if (m2_amp > 0.002f) {
            double a4 = s->phase[4] + 2.0 * M_PI * f_m2 * ti;
            re += m2_amp * (float)cos(a4);
            im += m2_amp * (float)sin(a4);
        }

        /* 5. Wideband OFDM-like block (+0.26..+0.48 MHz) */
        for (int k = 0; k < 7; k++) {
            double fk = 0.27e6 + (double)k * 32e3;
            double ak = s->phase[5] + 2.0 * M_PI * fk * ti + (double)k * 1.1;
            float amp = 0.022f * (0.7f + 0.3f * (float)sin(t0 * 11.0 + k * 2.3));
            re += amp * (float)cos(ak);
            im += amp * (float)sin(ak);
        }

        /* 6. Short burst transient */
        if (burst_amp > 0.0f) {
            double a6 = s->phase[6] + 2.0 * M_PI * f_bst * ti;
            re += burst_amp * (float)cos(a6);
            im += burst_amp * (float)sin(a6);
        }

        iq[2 * i]     = re;
        iq[2 * i + 1] = im;
    }

    s->phase[0] = fmod(s->phase[0] + 2.0 * M_PI * f_fm * frame_dur, 2.0 * M_PI);
    s->phase[1] = fmod(s->phase[1] + 2.0 * M_PI * f_cw * frame_dur, 2.0 * M_PI);
    s->phase[2] = fmod(s->phase[2] + 2.0 * M_PI * f_swp * frame_dur, 2.0 * M_PI);
    s->phase[3] = fmod(s->phase[3] + 2.0 * M_PI * f_m1 * frame_dur, 2.0 * M_PI);
    s->phase[4] = fmod(s->phase[4] + 2.0 * M_PI * f_m2 * frame_dur, 2.0 * M_PI);
    s->phase[5] = fmod(s->phase[5] + 2.0 * M_PI * 0.27e6 * frame_dur, 2.0 * M_PI);
    s->phase[6] = fmod(s->phase[6] + 2.0 * M_PI * f_bst * frame_dur, 2.0 * M_PI);
    /* Advance simulated time at ~60 fps visual cadence (0.025 s/frame) */
    s->sim_time += 0.025;
}

static void gen_sim_vlf_samples(GlfallSource *s, float *out, int count, int frame_n) {
    if (count <= 0) return;
    if (frame_n < 1) frame_n = count;

    double dt = 1.0 / s->rate_hz;
    double t0 = s->sim_time;
    double nyq = s->rate_hz * 0.5;
    bool wide = (nyq > 25000.0);

    /* Two staggered Eckersley-dispersion whistlers: f(u) = (D / (u + u0))^2 */
    double w1_u = fmod(t0 + 0.4, 3.6);
    bool w1_on = (w1_u < 2.4);
    double w1_f = 0.0;
    float w1_amp = 0.0f;
    if (w1_on) {
        double denom = 0.85 + w1_u * 1.05;
        w1_f = 11500.0 / (denom * denom);
        float env = (float)sin(M_PI * (w1_u / 2.4));
        w1_amp = 0.085f * env;
    }

    double w2_u = fmod(t0 + 2.2, 4.5);
    bool w2_on = (w2_u < 2.0);
    double w2_f = 0.0;
    float w2_amp = 0.0f;
    if (w2_on) {
        double denom = 0.78 + w2_u * 1.15;
        w2_f = 14800.0 / (denom * denom);
        float env = (float)sin(M_PI * (w2_u / 2.0));
        w2_amp = 0.068f * env;
    }

    /* Lightning sferics: crisp broadband impulses occurring every ~0.35-0.75 s */
    int frame_idx = (int)(t0 * 40.0);
    bool sferic = ((frame_idx % 17) == 0) || ((frame_idx % 29) == 0) || ((frame_idx % 43) == 0);
    float sferic_gain = ((frame_idx % 29) == 0) ? 0.55f : 0.34f;
    int sferic_pos = (count / 3) + (int)(xorshift32(&s->rng) % (uint32_t)(count / 3 > 0 ? count / 3 : 1));

    /* VLF carriers. At 96 kHz (Nyquist 48 kHz) include the PNW MSK beacons:
       NPM 21.4, NAA 24.0, NLK 24.8 (Jim Creek), NML 25.2, plus 14.3 and NWC 19.8.
       At 48 kHz Nyquist is 24 kHz, so NLK/NML stay above Nyquist and the old
       ~24.0 kHz line is clamped just below Nyquist. */
    double f_143 = 14300.0;
    double f_198 = 19800.0;
    double f_214 = 21400.0;
    double f_240 = wide ? 24000.0 : ((nyq > 24100.0) ? 24000.0 : (nyq - 350.0));
    double f_248 = 24800.0;
    double f_252 = 25200.0;

    for (int i = 0; i < count; i++) {
        double ti = (double)i * dt;

        /* Atmospheric noise floor */
        float v = rand_gauss(&s->rng) * 0.0022f;

        /* Subtle 60 Hz hum harmonics (60, 180, 300, 420 Hz) */
        v += 0.018f * (float)sin(2.0 * M_PI * 60.0 * (t0 + ti));
        v += 0.012f * (float)sin(2.0 * M_PI * 180.0 * (t0 + ti));
        v += 0.009f * (float)sin(2.0 * M_PI * 300.0 * (t0 + ti));
        v += 0.006f * (float)sin(2.0 * M_PI * 420.0 * (t0 + ti));

        v += 0.055f * (float)sin(s->phase[0] + 2.0 * M_PI * f_143 * ti);
        v += 0.088f * (float)sin(s->phase[1] + 2.0 * M_PI * f_198 * ti);
        v += 0.072f * (float)sin(s->phase[2] + 2.0 * M_PI * f_240 * ti);

        if (wide) {
            if (f_214 < nyq - 200.0) {
                v += 0.060f * (float)sin(s->phase[5] + 2.0 * M_PI * f_214 * ti);
            }
            if (f_248 < nyq - 200.0) {
                v += 0.095f * (float)sin(s->phase[6] + 2.0 * M_PI * f_248 * ti);
            }
            if (f_252 < nyq - 200.0) {
                v += 0.050f * (float)sin(s->phase[7] + 2.0 * M_PI * f_252 * ti);
            }
        }

        /* Subtle FSK/MSK sideband shimmer on 19.8 kHz NWC */
        v += 0.018f * (float)sin(s->phase[1] + 2.0 * M_PI * (f_198 + 120.0 * sin(t0 * 14.0)) * ti);

        if (w1_on && w1_f > 400.0 && w1_f < nyq - 200.0) {
            v += w1_amp * (float)sin(s->phase[3] + 2.0 * M_PI * w1_f * ti);
        }
        if (w2_on && w2_f > 400.0 && w2_f < nyq - 200.0) {
            v += w2_amp * (float)sin(s->phase[4] + 2.0 * M_PI * w2_f * ti);
        }

        if (sferic) {
            int d = i - sferic_pos;
            if (d >= 0 && d < 18) {
                float decay = expf((float)(-d) * 0.35f);
                v += sferic_gain * decay * (float)sin((double)d * 1.15 + 0.5);
            }
        }

        out[i] = v;
    }

    double chunk_dur = (double)count * dt;
    s->phase[0] = fmod(s->phase[0] + 2.0 * M_PI * f_143 * chunk_dur, 2.0 * M_PI);
    s->phase[1] = fmod(s->phase[1] + 2.0 * M_PI * f_198 * chunk_dur, 2.0 * M_PI);
    s->phase[2] = fmod(s->phase[2] + 2.0 * M_PI * f_240 * chunk_dur, 2.0 * M_PI);
    s->phase[3] = fmod(s->phase[3] + 2.0 * M_PI * w1_f * chunk_dur, 2.0 * M_PI);
    s->phase[4] = fmod(s->phase[4] + 2.0 * M_PI * w2_f * chunk_dur, 2.0 * M_PI);
    s->phase[5] = fmod(s->phase[5] + 2.0 * M_PI * f_214 * chunk_dur, 2.0 * M_PI);
    s->phase[6] = fmod(s->phase[6] + 2.0 * M_PI * f_248 * chunk_dur, 2.0 * M_PI);
    s->phase[7] = fmod(s->phase[7] + 2.0 * M_PI * f_252 * chunk_dur, 2.0 * M_PI);

    /* Preserve the previous visual cadence: 0.025 s per full FFT frame. */
    s->sim_time += 0.025 * ((double)count / (double)frame_n);
}

static void gen_sim_vlf_frame(GlfallSource *s, float *out, int n) {
    int hop = n / 2;
    if (hop < 1) hop = 1;

    if (s->vlf_hist_fft != n) {
        gen_sim_vlf_samples(s, s->vlf_hist, n, n);
        s->vlf_hist_fft = n;
    } else {
        memmove(s->vlf_hist, s->vlf_hist + hop, (size_t)(n - hop) * sizeof(float));
        gen_sim_vlf_samples(s, s->vlf_hist + (n - hop), hop, n);
    }
    memcpy(out, s->vlf_hist, (size_t)n * sizeof(float));
}

/* ============ Public Source API ============ */

GlfallSource *glfall_source_create(const GlfallConfig *cfg) {
    GlfallSource *s = (GlfallSource *)calloc(1, sizeof(GlfallSource));
    if (!s) return NULL;

    s->kind = cfg->source;
    s->fmt = cfg->stdin_format;
    s->freq_hz = cfg->center_freq_hz;
    s->rate_hz = cfg->sample_rate_hz;
    s->gain_db = cfg->gain_db;
    s->auto_gain = cfg->auto_gain;
    snprintf(s->tcp_host, sizeof(s->tcp_host), "%s", cfg->tcp_host);
    s->tcp_port = cfg->tcp_port;
    s->rtl_index = cfg->rtl_index;
    snprintf(s->vlf_device, sizeof(s->vlf_device), "%s", cfg->vlf_device);
    s->vlf_device_set = cfg->vlf_device_set;
    s->rate_explicit = cfg->rate_explicit;

    s->sock_fd = -1;
    s->child_pid = -1;
    s->pipe_fd = -1;
    s->rng = 0x5A17C0DE12345678ULL;

    pthread_mutex_init(&s->sock_mtx, NULL);
    pthread_mutex_init(&s->status_mtx, NULL);
    pthread_mutex_init(&s->child_mtx, NULL);

    if (!glfall_ring_init(&s->ring, GLFALL_RING_SAMPLES)) {
        glfall_source_destroy(s);
        return NULL;
    }

    if (s->kind == SRC_SIM_RF) {
        atomic_store(&s->connected, 1);
        set_status(s, "SIM RF");
    } else if (s->kind == SRC_SIM_VLF) {
        atomic_store(&s->connected, 1);
        set_status(s, "SIM VLF");
    } else if (s->kind == SRC_RTL_TCP) {
        if (pthread_create(&s->thread, NULL, rtltcp_thread, s) == 0) {
            s->thread_running = true;
        } else {
            set_status(s, "TCP thread error");
        }
    } else if (s->kind == SRC_RTL_DIRECT) {
        if (pthread_create(&s->thread, NULL, rtl_direct_thread, s) == 0) {
            s->thread_running = true;
        } else {
            set_status(s, "RTL thread error");
        }
    } else if (s->kind == SRC_STDIN) {
        if (pthread_create(&s->thread, NULL, stdin_thread, s) == 0) {
            s->thread_running = true;
        } else {
            set_status(s, "STDIN thread error");
        }
    } else if (s->kind == SRC_VLF_AUDIO) {
        if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) {
            set_status(s, "VLF audio init failed");
            return s;
        }
        const char *dev_name = NULL;
        if (!resolve_audio_device(s->vlf_device, s->vlf_device_set, &dev_name)) {
            char msg[320];
            snprintf(msg, sizeof(msg), "VLF audio device not found: %s", s->vlf_device);
            set_status(s, msg);
            atomic_store(&s->connected, 0);
            fprintf(stderr, "glfall: VLF audio device not found: %s\n", s->vlf_device);
            return s;
        }
        SDL_AudioSpec want, have;
        memset(&want, 0, sizeof(want));
        want.freq = (int)s->rate_hz;
        want.format = AUDIO_F32SYS;
        want.channels = 1;
        want.samples = 1024;
        want.callback = vlf_audio_callback;
        want.userdata = s;

        SDL_AudioDeviceID dev = SDL_OpenAudioDevice(dev_name, 1, &want, &have, 0);
        if (dev == 0) {
            want.format = AUDIO_S16SYS;
            dev = SDL_OpenAudioDevice(dev_name, 1, &want, &have, 0);
        }
        if (dev == 0) {
            int requested = want.freq;
            bool allow_fallback = (!s->rate_explicit) || (requested == 96000);
            if (allow_fallback && requested != 48000) {
                fprintf(stderr,
                        "glfall: VLF audio open at %d Hz failed (%s); falling back to 48000 Hz\n",
                        requested, SDL_GetError());
                want.freq = 48000;
                want.format = AUDIO_F32SYS;
                dev = SDL_OpenAudioDevice(dev_name, 1, &want, &have, 0);
                if (dev == 0) {
                    want.format = AUDIO_S16SYS;
                    dev = SDL_OpenAudioDevice(dev_name, 1, &want, &have, 0);
                }
                if (dev != 0) {
                    s->rate_hz = 48000.0;
                }
            }
        }
        if (dev == 0) {
            char msg[320];
            snprintf(msg, sizeof(msg), "VLF audio open failed");
            set_status(s, msg);
            atomic_store(&s->connected, 0);
        } else {
            s->audio_dev = dev;
            s->audio_fmt = have.format;
            if (have.freq > 0) s->rate_hz = (double)have.freq;
            atomic_store(&s->connected, 1);
            char msg[320];
            snprintf(msg, sizeof(msg), "VLF AUDIO %.1fkHz", s->rate_hz / 1000.0);
            set_status(s, msg);
            SDL_PauseAudioDevice(dev, 0);
        }
    }

    return s;
}

void glfall_source_destroy(GlfallSource *s) {
    if (!s) return;
    atomic_store(&s->stop_flag, 1);

    if (s->audio_dev != 0) {
        SDL_PauseAudioDevice(s->audio_dev, 1);
        SDL_CloseAudioDevice(s->audio_dev);
        s->audio_dev = 0;
    }

    if (s->thread_running) {
        pthread_join(s->thread, NULL);
        s->thread_running = false;
    }

    stop_rtl_child(s);

    pthread_mutex_lock(&s->sock_mtx);
    if (s->sock_fd >= 0) {
        close(s->sock_fd);
        s->sock_fd = -1;
    }
    pthread_mutex_unlock(&s->sock_mtx);

    glfall_ring_free(&s->ring);
    pthread_mutex_destroy(&s->sock_mtx);
    pthread_mutex_destroy(&s->status_mtx);
    pthread_mutex_destroy(&s->child_mtx);
    free(s);
}

bool glfall_source_is_vlf(const GlfallSource *src) {
    if (!src) return false;
    return src->kind == SRC_SIM_VLF || src->kind == SRC_VLF_AUDIO ||
           (src->kind == SRC_STDIN && src->fmt == FMT_S16);
}

double glfall_source_get_rate(const GlfallSource *src) {
    return src ? src->rate_hz : 0.0;
}

bool glfall_source_is_connected(const GlfallSource *src) {
    return src ? (atomic_load(&((GlfallSource *)src)->connected) != 0) : false;
}

void glfall_source_status_text(const GlfallSource *src, char *buf, size_t cap) {
    if (!buf || cap == 0) return;
    if (!src) {
        buf[0] = '\0';
        return;
    }
    GlfallSource *ms = (GlfallSource *)src;
    pthread_mutex_lock(&ms->status_mtx);
    snprintf(buf, cap, "%s", ms->status);
    pthread_mutex_unlock(&ms->status_mtx);
}

bool glfall_source_read_frame(GlfallSource *src, float *out_samples, int fft_size) {
    if (!src || !out_samples || fft_size <= 0) return false;

    if (src->kind == SRC_SIM_RF) {
        gen_sim_rf_frame(src, out_samples, fft_size);
        return true;
    }
    if (src->kind == SRC_SIM_VLF) {
        gen_sim_vlf_frame(src, out_samples, fft_size);
        return true;
    }

    uint32_t needed = glfall_source_is_vlf(src) ? (uint32_t)fft_size : (uint32_t)(fft_size * 2);
    uint32_t hop = needed;
    if (glfall_source_is_vlf(src)) {
        hop = needed / 2u;
        if (hop == 0) hop = 1;
    }
    return glfall_ring_peek_hop(&src->ring, out_samples, needed, hop) == needed;
}

bool glfall_source_set_freq(GlfallSource *src, double freq_hz) {
    if (!src || !isfinite(freq_hz) || freq_hz < 0.0) return false;
    src->freq_hz = freq_hz;

    if (src->kind == SRC_RTL_TCP) {
        if (freq_hz > 4294967295.0) freq_hz = 4294967295.0;
        return rtltcp_send_cmd(src, RTLTCP_CMD_SET_FREQ, (uint32_t)freq_hz);
    }
    if (src->kind == SRC_RTL_DIRECT) {
        /* Cleanly restart rtl_sdr child at new frequency */
        atomic_store(&src->stop_flag, 1);
        if (src->thread_running) {
            pthread_join(src->thread, NULL);
            src->thread_running = false;
        }
        stop_rtl_child(src);
        glfall_ring_clear(&src->ring);
        atomic_store(&src->stop_flag, 0);
        if (pthread_create(&src->thread, NULL, rtl_direct_thread, src) == 0) {
            src->thread_running = true;
            return true;
        }
        return false;
    }
    return true;
}

bool glfall_source_set_gain(GlfallSource *src, bool auto_gain, double gain_db) {
    if (!src) return false;
    src->auto_gain = auto_gain;
    src->gain_db = gain_db;
    if (src->kind == SRC_RTL_TCP) {
        rtltcp_send_cmd(src, RTLTCP_CMD_SET_GAIN_MODE, auto_gain ? 0u : 1u);
        if (!auto_gain) {
            double g = gain_db < 0.0 ? 0.0 : gain_db;
            rtltcp_send_cmd(src, RTLTCP_CMD_SET_GAIN, (uint32_t)(g * 10.0));
        }
    }
    return true;
}
