// SPDX-License-Identifier: MIT
// One Linux monitor interface, one ESP-NOW peer. No association or IP.
#include "monitor.h"
#include <arpa/inet.h>
#include <linux/filter.h>
#include <linux/if_ether.h>
#include <net/if.h>
#include <net/if_arp.h>
#include <netpacket/packet.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

static void fail(const char *message)
{
    perror(message);
    exit(1);
}

static bool unicast(const uint8_t mac[6])
{
    return !(mac[0] & 1) && memcmp(mac, (uint8_t[6]){0}, 6);
}

static int digit(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

static bool decode(const char *s, uint8_t *out, size_t len, bool mac)
{
    for (size_t i = 0; i < len; ++i) {
        if (i && mac && *s++ != ':') {
            return false;
        }
        int hi = digit(*s++), lo = digit(*s++);
        if (hi < 0 || lo < 0) {
            return false;
        }
        out[i] = (hi << 4) | lo;
    }
    return true;
}

static int open_monitor(const char *name, monitor_t *link)
{
    int fd = socket(AF_PACKET, SOCK_RAW | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        fail("AF_PACKET");
    }
    struct ifreq req = {0};
    if (strlen(name) >= sizeof(req.ifr_name)) {
        fprintf(stderr, "Interface name too long\n");
        exit(2);
    }
    strcpy(req.ifr_name, name);
    if (ioctl(fd, SIOCGIFINDEX, &req) < 0) {
        fail("interface index");
    }
    struct sockaddr_ll addr = {
        .sll_family = AF_PACKET, .sll_protocol = htons(ETH_P_ALL), .sll_ifindex = req.ifr_ifindex,
    };
    if (ioctl(fd, SIOCGIFHWADDR, &req) < 0) {
        fail("interface address");
    }
    memcpy(link->local, req.ifr_hwaddr.sa_data, 6);
    if (req.ifr_hwaddr.sa_family != ARPHRD_IEEE80211_RADIOTAP ||
        !unicast(link->local) || !memcmp(link->local, link->peer, 6)) {
        fprintf(stderr, "Expected a radiotap monitor with a distinct unicast address\n");
        exit(2);
    }
    // Keep ordinary Wi-Fi traffic out of the socket queue. X is the
    // little-endian radiotap length. Recheck the whole frame in userspace.
    struct sock_filter code[] = {
        BPF_STMT(BPF_LD | BPF_B | BPF_ABS, 3),
        BPF_STMT(BPF_ALU | BPF_LSH | BPF_K, 8),
        BPF_STMT(BPF_MISC | BPF_TAX, 0),
        BPF_STMT(BPF_LD | BPF_B | BPF_ABS, 2),
        BPF_STMT(BPF_ALU | BPF_ADD | BPF_X, 0),
        BPF_STMT(BPF_MISC | BPF_TAX, 0),
        BPF_STMT(BPF_LD | BPF_B | BPF_IND, 0),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 0xd0, 0, 3),
        BPF_STMT(BPF_LD | BPF_W | BPF_IND, NOW_HEADER),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 0x7f18fe34, 0, 1),
        BPF_STMT(BPF_RET | BPF_K, 0xffffffff),
        BPF_STMT(BPF_RET | BPF_K, 0),
    };
    struct sock_fprog filter = {.len = sizeof(code) / sizeof(code[0]), .filter = code};
    if (setsockopt(fd, SOL_SOCKET, SO_ATTACH_FILTER, &filter, sizeof(filter)) < 0) {
        fail("ESP-NOW socket filter");
    }
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        fail("bind monitor");
    }
    return fd;
}

static void transmit(int fd, const monitor_t *link, const uint8_t *data, size_t len)
{
    uint32_t random;
    uint8_t packet[MONITOR_TX];
    if (getrandom(&random, sizeof(random), 0) != sizeof(random)) {
        fail("getrandom");
    }
    size_t n = monitor_encode(link, packet, random, data, len);
    if (!n || send(fd, packet, n, 0) != (ssize_t)n) {
        fail("send ESP-NOW");
    }
    // Only the receiving application can confirm payload delivery.
    printf("QUEUED %zu\n", len);
}

static bool receive(int fd, monitor_t *link, now_message_t *msg)
{
    uint8_t buf[2048];
    ssize_t n = recv(fd, buf, sizeof(buf), MSG_TRUNC | MSG_DONTWAIT);
    if (n < 0) {
        fail("receive ESP-NOW");
    }
    return (size_t)n <= sizeof(buf) && monitor_receive(link, buf, n, msg);
}

static int64_t milliseconds(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) < 0) {
        fail("clock");
    }
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int ping(int fd, monitor_t *link)
{
    uint8_t data[12] = "PING";
    if (getrandom(data + 4, 8, 0) != 8) {
        fail("getrandom");
    }
    int64_t start = milliseconds();
    transmit(fd, link, data, sizeof(data));
    data[1] = 'O';
    struct pollfd rx = {.fd = fd, .events = POLLIN};
    for (;;) {
        int64_t left = start + 2000 - milliseconds();
        if (left <= 0) {
            fprintf(stderr, "Timed out waiting for matching PONG\n");
            return 1;
        }
        if (poll(&rx, 1, left) < 0) {
            fail("poll");
        }
        now_message_t msg;
        if (rx.revents && receive(fd, link, &msg) &&
            msg.len == sizeof(data) && !memcmp(msg.data, data, sizeof(data))) {
            printf("PONG %ld ms\n", (long)(milliseconds() - start));
            return 0;
        }
    }
}

static int console(int fd, monitor_t *link)
{
    struct pollfd fds[] = {{.fd = fd, .events = POLLIN}, {.fd = STDIN_FILENO, .events = POLLIN}};
    char line[2 * NOW_MAX_DATA];
    size_t used = 0;
    for (;;) {
        if (poll(fds, 2, -1) < 0) {
            fail("poll");
        }
        now_message_t msg;
        if (fds[0].revents && receive(fd, link, &msg)) {
            printf("RX ");
            for (size_t i = 0; i < msg.len; ++i) {
                printf("%02x", msg.data[i]);
            }
            puts("");
        }
        if (fds[1].revents) {
            char buf[1024];
            ssize_t n = read(STDIN_FILENO, buf, sizeof(buf));
            if (n < 0) {
                fail("read stdin");
            }
            if (!n) {
                if (used) {
                    fprintf(stderr, "Unterminated hex payload\n");
                    return 2;
                }
                return 0;
            }
            for (ssize_t i = 0; i < n; ++i) {
                if (buf[i] == '\n') {
                    uint8_t data[NOW_MAX_DATA];
                    if (!used || used % 2 || !decode(line, data, used / 2, false)) {
                        fprintf(stderr, "Expected one nonempty hex payload per line\n");
                        return 2;
                    }
                    transmit(fd, link, data, used / 2);
                    used = 0;
                } else if (used < sizeof(line)) {
                    line[used++] = buf[i];
                } else {
                    fprintf(stderr, "Payload exceeds %d bytes\n", NOW_MAX_DATA);
                    return 2;
                }
            }
        }
    }
}

int main(int argc, char **argv)
{
    monitor_t link = {0};
    if ((argc != 3 && argc != 4) || (argc == 4 && strcmp(argv[3], "ping")) ||
        strlen(argv[2]) != 17 || !decode(argv[2], link.peer, 6, true) || !unicast(link.peer)) {
        fprintf(stderr, "Usage: %s MONITOR PEER_MAC [ping]\n", argv[0]);
        return 2;
    }
    int fd = open_monitor(argv[1], &link);
    setvbuf(stdout, NULL, _IOLBF, 0);
    printf("READY ");
    for (unsigned i = 0; i < 6; ++i) {
        printf("%02x", link.local[i]);
    }
    puts("");
    int result = argc == 4 ? ping(fd, &link) : console(fd, &link);
    close(fd);
    return result;
}
