// SPDX-License-Identifier: MIT
// Receive one ordinary IPv4 iPerf 2 stream at a time using BSD sockets.
// The laptop initiates every connection. No reverse tests or payload echo.
#include "benchmark.h"

#include <arpa/inet.h>
#include <errno.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define SECOND INT64_C(1000000)
#define IDLE_US (3 * SECOND)
#define REPORT_BYTES 128

static uint8_t buffer[4096];

static int64_t now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * SECOND + ts.tv_nsec / 1000;
}

static int listener(int type, const struct sockaddr_in *bind_addr)
{
    int fd = socket(AF_INET, type, 0);
    if (fd >= 0) {
        int yes = 1;
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
        if (bind(fd, (const struct sockaddr *)bind_addr, sizeof(*bind_addr)) ||
            (type == SOCK_STREAM && listen(fd, 1))) {
            int error = errno;
            close(fd);
            errno = error;
            return -1;
        }
    }
    return fd;
}

static bool local_peer(const struct sockaddr_in *peer, uint32_t address, uint32_t mask)
{
    return peer->sin_family == AF_INET && mask && peer->sin_port &&
           ((peer->sin_addr.s_addr ^ address) & mask) == 0;
}

static void receive_tcp(int fd, uint16_t port, int64_t end)
{
    uint64_t bytes = 0;
    int64_t start = 0;
    const struct timeval timeout = {.tv_sec = 3};
    if (setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout))) {
        printf("BENCH ERROR TCP timeout errno=%d\n", errno);
        return;
    }
    while (now_us() < end) {
        ssize_t n = recv(fd, buffer, sizeof(buffer), 0);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            printf("BENCH ERROR TCP recv errno=%d\n", errno);
            return;
        }
        if (!n) {
            if (bytes) {
                // FIN confirms the full stream has reached the receiving socket.
                printf("BENCH TCP bytes=%" PRIu64 " usec=%" PRId64 " port=%u\n",
                       bytes, now_us() - start, port);
            }
            return;
        }
        if (!bytes) {
            start = now_us();
        }
        bytes += n;
    }
    printf("BENCH ERROR TCP window expired\n");
}

typedef struct {
    struct sockaddr_in peer;
    int64_t start, last, last_sent, jitter16;
    uint64_t bytes, seen;
    uint32_t highest, received, reordered, repeated;
    bool finished;
    uint32_t report[REPORT_BYTES / sizeof(uint32_t)];
} udp_session_t;

// Track the most recent 64 datagrams. Filling a gap reduces loss, whereas
// duplicate packets and arrivals outside the window add no delivered bytes.
static bool account(udp_session_t *s, uint32_t id)
{
    if (id > s->highest) {
        uint32_t gap = id - s->highest;
        s->seen = gap < 64 ? (s->seen << gap) | 1 : 1;
        s->highest = id;
    } else {
        uint32_t back = s->highest - id;
        if (back >= 64 || (s->seen & (UINT64_C(1) << back))) {
            ++s->repeated;
            return false;
        }
        s->seen |= UINT64_C(1) << back;
        ++s->reordered;
    }
    ++s->received;
    return true;
}

static void finish_udp(udp_session_t *s)
{
    uint32_t lost = s->highest - s->received;
    int64_t elapsed = s->last - s->start;
    int64_t jitter = (s->jitter16 + 8) / 16;
    // iPerf 2's version-1 server header follows the 16-byte UDP header.
    // The final datagram counts toward both the sequence and the byte total.
    s->report[4] = htonl(UINT32_C(0x80000000));
    s->report[5] = htonl(s->bytes >> 32);
    s->report[6] = htonl((uint32_t)s->bytes);
    s->report[7] = htonl(elapsed / SECOND);
    s->report[8] = htonl(elapsed % SECOND);
    s->report[9] = htonl(lost);
    s->report[10] = htonl(s->reordered);
    s->report[11] = htonl(s->highest);
    s->report[12] = htonl(jitter / SECOND);
    s->report[13] = htonl(jitter % SECOND);
    s->finished = true;
    printf("BENCH UDP bytes=%" PRIu64 " usec=%" PRId64 " port=%u total=%" PRIu32
           " lost=%" PRIu32 " reordered=%" PRIu32 " ignored=%" PRIu32 " jitter_us=%" PRId64 "\n",
           s->bytes, elapsed, ntohs(s->peer.sin_port), s->highest, lost, s->reordered,
           s->repeated, jitter);
}

static void handle_udp(int fd, udp_session_t *s, struct sockaddr_in peer, ssize_t n)
{
    socklen_t len = sizeof(peer);
    uint32_t header[4];
    memcpy(header, buffer, sizeof(header));
    uint32_t raw = ntohl(header[0]);
    uint32_t us = ntohl(header[2]);
    bool fin = (raw >> 31) != 0;
    uint32_t id = fin ? 0u - raw : raw;
    if (!id || id > INT32_MAX || us >= SECOND || ntohl(header[3]) != (fin ? UINT32_MAX : 0)) {
        return;
    }
    int64_t now = now_us();
    bool same = s->peer.sin_addr.s_addr == peer.sin_addr.s_addr && s->peer.sin_port == peer.sin_port;
    if (s->finished && same && fin && now - s->last < IDLE_US) {
        // A lost server report can cause the client to retransmit its FIN.
        sendto(fd, s->report, sizeof(s->report), 0, (struct sockaddr *)&peer, len);
        return;
    }
    if (!s->received || s->finished || now - s->last >= IDLE_US) {
        if (fin) {
            return;
        }
        *s = (udp_session_t){.peer = peer, .start = now};
    } else if (!same || (fin && id <= s->highest)) {
        return;
    }
    if (!account(s, id)) {
        return;
    }
    int64_t sent = (int64_t)ntohl(header[1]) * SECOND + us;
    if (s->received > 1) {
        // Smoothed absolute variation in transit times, in sixteenths of a
        // microsecond. Differences cancel the offset between the two clocks.
        int64_t delta = (now - s->last) - (sent - s->last_sent);
        s->jitter16 += (delta < 0 ? -delta : delta) - ((s->jitter16 + 8) / 16);
    }
    s->last = now;
    s->last_sent = sent;
    s->bytes += n;
    if (fin) {
        finish_udp(s);
        sendto(fd, s->report, sizeof(s->report), 0, (struct sockaddr *)&peer, len);
    }
}

void benchmark_run(uint32_t address, uint32_t mask, uint16_t port, unsigned seconds)
{
    const struct sockaddr_in local = {
        .sin_family = AF_INET, .sin_port = htons(port), .sin_addr.s_addr = address,
    };
    int tcp = listener(SOCK_STREAM, &local);
    int udp = tcp < 0 ? -1 : listener(SOCK_DGRAM, &local);
    const struct timeval burst_timeout = {.tv_usec = 20000};
    if (udp < 0 ||
        setsockopt(udp, SOL_SOCKET, SO_RCVTIMEO, &burst_timeout, sizeof(burst_timeout))) {
        printf("BENCH ERROR listener errno=%d\n", errno);
        if (udp >= 0) {
            close(udp);
        }
        if (tcp >= 0) {
            close(tcp);
        }
        return;
    }
    udp_session_t session = {0};
    int64_t end = now_us() + seconds * SECOND;
    printf("BENCH READY ip=%s port=%u seconds=%u\n", inet_ntoa(local.sin_addr), port, seconds);
    while (now_us() < end) {
        fd_set readfds;
        FD_ZERO(&readfds);
        FD_SET(tcp, &readfds);
        FD_SET(udp, &readfds);
        struct timeval wait = {.tv_sec = 1};
        int ready = select((tcp > udp ? tcp : udp) + 1, &readfds, NULL, NULL, &wait);
        if (ready < 0) {
            if (errno == EINTR) {
                continue;
            }
            printf("BENCH ERROR select errno=%d\n", errno);
            break;
        }
        if (ready && FD_ISSET(udp, &readfds)) {
            // A brief gap between A-MPDUs used to trigger a full select()
            // cycle. Wait up to 20 ms for the next datagram and check the
            // TCP listener after a FIN, a timeout or 32 reads.
            for (unsigned i = 0; i < 32 && now_us() < end; ++i) {
                struct sockaddr_in peer = {0};
                socklen_t len = sizeof(peer);
                ssize_t n = recvfrom(udp, buffer, sizeof(buffer), 0,
                                     (struct sockaddr *)&peer, &len);
                if (n < 0) {
                    break;
                }
                if (n >= REPORT_BYTES && n <= 1472 && local_peer(&peer, address, mask)) {
                    handle_udp(udp, &session, peer, n);
                    if (session.finished) {
                        break;
                    }
                }
            }
        }
        if (ready && FD_ISSET(tcp, &readfds)) {
            struct sockaddr_in peer = {0};
            socklen_t len = sizeof(peer);
            int fd = accept(tcp, (struct sockaddr *)&peer, &len);
            if (fd >= 0) {
                if (local_peer(&peer, address, mask)) {
                    receive_tcp(fd, ntohs(peer.sin_port), end);
                }
                close(fd);
            }
        }
    }
    close(tcp);
    close(udp);
    printf("BENCH CLOSED\n");
}
