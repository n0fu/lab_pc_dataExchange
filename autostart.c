/* Linux native launcher. No external commands or runtime library dependencies. */
#include "autostart.h"
#include "ethernet.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <net/if_arp.h>
#include <poll.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

#define SEC UINT64_C(1000000000)
#define MAC_FMT "%02x:%02x:%02x:%02x:%02x:%02x"
#define MAC_ARG(a) (a)[0], (a)[1], (a)[2], (a)[3], (a)[4], (a)[5]

struct member {
    uint8_t mac[MAC_LEN];
    char name[IFNAMSIZ];
    bool confirmed;
};

static struct {
    int fd, old_mtu;
    char name[IFNAMSIZ];
    bool changed_mtu, raised;
} port = {.fd = -1};

static const uint8_t broadcast[MAC_LEN] = {255,255,255,255,255,255};

static bool valid_name(const char *s)
{
    size_t n = strnlen(s, IFNAMSIZ);
    if (!n || n >= IFNAMSIZ || s[0] == '-' || s[0] == '.')
        return false;
    for (size_t i = 0; i < n; ++i)
        if (!isalnum((unsigned char)s[i]) && !strchr("_.-", s[i]))
            return false;
    return true;
}

static bool wired(int fd, const char *name, uint8_t *mac)
{
    if (!valid_name(name))
        return false;
    char path[128];
    snprintf(path, sizeof path, "/sys/class/net/%s/wireless", name);
    if (access(path, F_OK) == 0)
        return false;
    struct ifreq r = {0};
    strcpy(r.ifr_name, name);
    if (ioctl(fd, SIOCGIFHWADDR, &r) < 0 || r.ifr_hwaddr.sa_family != ARPHRD_ETHER)
        return false;
    memcpy(mac, r.ifr_hwaddr.sa_data, MAC_LEN);
    return !(mac[0] & 1) && memcmp(mac, (uint8_t[MAC_LEN]){0}, MAC_LEN);
}

int list_interfaces(void)
{
    struct if_nameindex *list = if_nameindex();
    int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (!list || fd < 0) {
        perror("Ethernet");
        if (list) if_freenameindex(list);
        if (fd >= 0) close(fd);
        return 1;
    }
    puts("Интерфейсы Ethernet на этом ПК");
    unsigned found = 0;
    for (struct if_nameindex *i = list; i->if_index; ++i) {
        uint8_t mac[MAC_LEN];
        if (!wired(fd, i->if_name, mac))
            continue;
        struct ifreq r = {0};
        strcpy(r.ifr_name, i->if_name);
        bool ready = !ioctl(fd, SIOCGIFFLAGS, &r) && (r.ifr_flags & IFF_RUNNING);
        printf("  %-16s " MAC_FMT "   %s\n", i->if_name, MAC_ARG(mac),
               ready ? "есть соединение" : "нет соединения");
        ++found;
    }
    if_freenameindex(list);
    close(fd);
    if (!found)
        fputs("Не найдена проводная сетевая карта.\n", stderr);
    return !found;
}

/* Save only the two fields we touch. Preserve other flag changes on exit. */
static void restore_port(void)
{
    if (port.fd < 0)
        return;
    struct ifreq r = {0};
    strcpy(r.ifr_name, port.name);
    bool ok = true;
    if (port.raised) {
        if (ioctl(port.fd, SIOCGIFFLAGS, &r) < 0) {
            ok = false;
        } else {
            r.ifr_flags &= ~IFF_UP;
            if (ioctl(port.fd, SIOCSIFFLAGS, &r) < 0)
                ok = false;
        }
    }
    if (port.changed_mtu) {
        r.ifr_mtu = port.old_mtu;
        if (ioctl(port.fd, SIOCSIFMTU, &r) < 0)
            ok = false;
    }
    if (!ok)
        fprintf(stderr, "Проверьте %s вручную. Исходный MTU %d, порт был %s.\n",
                port.name, port.old_mtu, port.raised ? "выключен" : "включён");
    else if (port.changed_mtu || port.raised)
        printf("Настройки %s восстановлены, MTU %d.\n", port.name, port.old_mtu);
    close(port.fd);
    port.fd = -1;
}

static bool prepare_port(struct member *me, unsigned size, const volatile sig_atomic_t *stop)
{
    port.fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (port.fd < 0 || !wired(port.fd, me->name, me->mac)) {
        fprintf(stderr, "Проверьте имя проводной карты %s.\n", me->name);
        return false;
    }
    strcpy(port.name, me->name);
    struct ifreq r = {0};
    strcpy(r.ifr_name, me->name);
    if (ioctl(port.fd, SIOCGIFMTU, &r) < 0)
        goto error;
    port.old_mtu = r.ifr_mtu;
    if (ioctl(port.fd, SIOCGIFFLAGS, &r) < 0)
        goto error;
    short flags = r.ifr_flags;
    if (port.old_mtu < (int)size - ETH_HEADER) {
        r.ifr_mtu = size - ETH_HEADER > 3000 ? (int)size - ETH_HEADER : 3000;
        printf("Временно меняю MTU с %d на %d.\n", port.old_mtu, r.ifr_mtu);
        if (ioctl(port.fd, SIOCSIFMTU, &r) < 0)
            goto error;
        port.changed_mtu = true;
    }
    if (!(flags & IFF_UP)) {
        r.ifr_flags = flags | IFF_UP;
        if (ioctl(port.fd, SIOCSIFFLAGS, &r) < 0)
            goto error;
        port.raised = true;
    }
    for (unsigned i = 0; i < 60 && !*stop; ++i) {
        if (ioctl(port.fd, SIOCGIFFLAGS, &r) < 0)
            goto error;
        if ((r.ifr_flags & IFF_RUNNING) && (r.ifr_flags & IFF_UP))
            return true;
        usleep(250000);
    }
    if (!*stop)
        fputs("Нет соединения. Проверьте кабель и коммутатор.\n", stderr);
    return false;
error:
    perror("Ошибка настройки Ethernet");
    return false;
}

static int by_mac(const void *a, const void *b)
{
    return memcmp(((const struct member *)a)->mac, ((const struct member *)b)->mac, MAC_LEN);
}

static bool announce_member(int fd, int index, uint8_t *packet, unsigned len,
                            const uint8_t *dest, const char *magic)
{
    struct sockaddr_ll sa = {.sll_family = AF_PACKET, .sll_protocol = htons(ETH_TYPE),
                             .sll_ifindex = index, .sll_halen = MAC_LEN};
    memcpy(sa.sll_addr, dest, MAC_LEN);
    memcpy(packet, dest, MAC_LEN);
    memcpy(packet + 14, magic, 6);
    ssize_t n = sendto(fd, packet, len, 0, (struct sockaddr *)&sa, sizeof sa);
    if (n == (ssize_t)len || (n < 0 && (errno == EAGAIN || errno == ENOBUFS || errno == EINTR)))
        return true;
    perror("Отправка служебного кадра");
    return false;
}

/* A small advertisement carries the interface name. Unicast probes carry
   the MACs of the two other members in sorted order and test the full MTU. */
static bool join(int fd, struct member *m, const struct config *cfg,
                 const volatile sig_atomic_t *stop)
{
    int index = (int)if_nametoindex(m[0].name);
    struct sockaddr_ll sa = {.sll_family = AF_PACKET, .sll_protocol = htons(ETH_TYPE),
                             .sll_ifindex = index};
    if (!index || bind(fd, (struct sockaddr *)&sa, sizeof sa) < 0) {
        perror("Привязка к интерфейсу");
        return false;
    }
    uint8_t tx[MAX_FRAME] = {0}, rx[MAX_FRAME];
    memcpy(tx + 6, m[0].mac, MAC_LEN);
    tx[12] = ETH_TYPE >> 8;
    tx[13] = ETH_TYPE & 255;
    uint32_t settings[] = {htonl(cfg->frame_bytes), htonl(cfg->duration_s),
                           htonl(cfg->period_us), htonl(cfg->limit_us),
                           htonl(cfg->clock_error_ns)};
    memcpy(tx + 36, settings, sizeof settings);
    memset(tx + MIN_FRAME, 0xa5, cfg->frame_bytes - MIN_FRAME);
    unsigned count = 1;
    uint64_t deadline = monotonic_ns() + 120*SEC, next = 0, finish = 0;
    puts("Жду ещё два ПК. Запустите start.sh на них в течение двух минут.");
    while (!*stop) {
        uint64_t now = monotonic_ns();
        if (finish && now >= finish)
            return true;
        if (!finish && now >= deadline) {
            if (count < NODES)
                fprintf(stderr, "Найдено %u из 3 ПК. Проверьте порты, кабели и версию start.sh.\n", count);
            else
                fprintf(stderr, "Проверьте Jumbo Frames. Не все кадры %u байт проходят.\n",
                        cfg->frame_bytes);
            return false;
        }
        if (now >= next) {
            memcpy(tx + 20, m[0].name, IFNAMSIZ);
            if (!announce_member(fd, index, tx, MIN_FRAME, broadcast, "R3J003"))
                return false;
            if (count == NODES) {
                unsigned first = by_mac(&m[1], &m[2]) < 0 ? 1 : 2;
                memcpy(tx + 20, m[first].mac, MAC_LEN);
                memcpy(tx + 26, m[3-first].mac, MAC_LEN);
                memset(tx + 32, 0, 4);
                for (unsigned i = 1; i < NODES; ++i)
                    if (!announce_member(fd, index, tx, cfg->frame_bytes, m[i].mac, "R3T003"))
                        return false;
            }
            next = now + SEC / 5;
        }
        struct pollfd p = {.fd = fd, .events = POLLIN};
        int ready = poll(&p, 1, 50);
        if (ready < 0 && errno == EINTR)
            continue;
        if (ready < 0 || (p.revents & (POLLERR | POLLHUP | POLLNVAL))) {
            fputs("Ошибка сокета при согласовании запуска.\n", stderr);
            return false;
        }
        if (!ready)
            continue;
        ssize_t n = recv(fd, rx, sizeof rx, MSG_TRUNC);
        if (n < 0 && errno != EINTR && errno != EAGAIN) {
            perror("Приём служебного кадра");
            return false;
        }
        if (n < MIN_FRAME || n > MAX_FRAME || memcmp(rx + 12, tx + 12, 2))
            continue;
        const uint8_t *src = rx + 6;
        if (src[0] & 1 || !memcmp(src, m[0].mac, MAC_LEN) ||
            !memcmp(src, (uint8_t[MAC_LEN]){0}, MAC_LEN))
            continue;
        unsigned i = 1;
        while (i < count && memcmp(src, m[i].mac, MAC_LEN))
            ++i;
        if (n == MIN_FRAME && !memcmp(rx, broadcast, MAC_LEN) && !memcmp(rx+14, "R3J003", 6)) {
            if (memcmp(rx + 36, settings, sizeof settings)) {
                fputs("Разные настройки raw3.conf на трёх ПК.\n", stderr);
                return false;
            }
            if (i != count || !valid_name((char *)rx + 20))
                continue;
            if (count == NODES) {
                fputs("Найдено больше трёх участников. Используйте отдельную сеть.\n", stderr);
                return false;
            }
            memcpy(m[i].mac, src, MAC_LEN);
            strcpy(m[i].name, (char *)rx + 20);
            printf("Участников %u/3. Подключился " MAC_FMT ".\n", ++count, MAC_ARG(src));
        } else if (count == NODES && i < count && n == (ssize_t)cfg->frame_bytes &&
                   !memcmp(rx, m[0].mac, MAC_LEN) && !memcmp(rx+14, "R3T003", 6) &&
                   !memcmp(rx + 36, settings, sizeof settings)) {
            unsigned other = 3-i;
            const uint8_t *a = m[0].mac, *b = m[other].mac;
            if (memcmp(a, b, MAC_LEN) > 0) {
                a = m[other].mac;
                b = m[0].mac;
            }
            if (!memcmp(rx+20, a, MAC_LEN) && !memcmp(rx+26, b, MAC_LEN))
                m[i].confirmed = true;
            if (m[1].confirmed && m[2].confirmed && !finish)
                finish = now + 1200000000ULL;
        }
    }
    return false;
}

static bool save_config(const struct options *opt, const struct config *c)
{
    char path[PATH_MAX];
    int n = snprintf(path, sizeof path, "%s/run.conf", opt->output);
    if (n < 0 || (size_t)n >= sizeof path)
        return false;
    FILE *f = fopen(path, "wx");
    if (!f) {
        perror(path);
        return false;
    }
    for (unsigned i = 0; i < NODES; ++i)
        fprintf(f, "if%u=%s\nmac%u=" MAC_FMT "\n", i+1, c->iface[i], i+1, MAC_ARG(c->mac[i]));
    fprintf(f, "frame_bytes=%u\nduration_s=%u\nperiod_us=%u\nlimit_us=%u\nclock_error_ns=%u\n",
            c->frame_bytes, c->duration_s, c->period_us, c->limit_us, c->clock_error_ns);
    bool ok = !ferror(f);
    return !fclose(f) && ok;
}

int auto_setup(int argc, char **argv, struct options *opt, struct config *cfg,
               const volatile sig_atomic_t *stop)
{
    if (argc < 4 || !valid_name(argv[2]) || !*argv[3])
        return 2;
    *opt = (struct options){.action = RUN, .path = "raw3.conf", .output = argv[3],
                            .samples = true, .cpu = -1};
    cpu_set_t allowed;
    if (sched_getaffinity(0, sizeof allowed, &allowed) < 0) {
        perror("sched_getaffinity");
        return 1;
    }
    opt->rt = CPU_COUNT(&allowed) > 1;
    bool no_rt = false;
    for (int i = 4; i < argc; ++i) {
        if (!strcmp(argv[i], "--no-rt") && !no_rt) {
            opt->rt = false;
            no_rt = true;
        } else if (!strcmp(argv[i], "--cpu") && opt->cpu < 0 && i+1 < argc) {
            const char *s = argv[++i];
            char *end;
            long cpu = strtol(s, &end, 10);
            if (!*s || *end || cpu < 0 || cpu >= CPU_SETSIZE || !CPU_ISSET(cpu, &allowed)) {
                fprintf(stderr, "Недоступен CPU %s.\n", s);
                return 2;
            }
            opt->cpu = (int)cpu;
        } else {
            return 2;
        }
    }
    if (opt->cpu < 0)
        for (int i = 0; i < CPU_SETSIZE; ++i)
            if (CPU_ISSET(i, &allowed))
                opt->cpu = i;
    cfg->frame_bytes = 2074;
    cfg->period_us = 1000;
    cfg->limit_us = 200;
    struct member members[NODES] = {0};
    strcpy(members[0].name, argv[2]);
    if (atexit(restore_port) || !prepare_port(members, cfg->frame_bytes, stop))
        return *stop ? 130 : 1;
    int fd = socket(AF_PACKET, SOCK_RAW | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        perror("AF_PACKET");
        return 1;
    }
    bool ready = join(fd, members, cfg, stop);
    close(fd);
    if (*stop || !ready)
        return *stop ? 130 : 1;
    uint8_t own[MAC_LEN];
    memcpy(own, members[0].mac, MAC_LEN);
    qsort(members, NODES, sizeof *members, by_mac);
    for (unsigned i = 0; i < NODES; ++i) {
        strcpy(cfg->iface[i], members[i].name);
        memcpy(cfg->mac[i], members[i].mac, MAC_LEN);
        bool local = !memcmp(own, members[i].mac, MAC_LEN);
        if (local)
            opt->local = i;
        printf("ПК %u  " MAC_FMT "  %s%s\n", i+1, MAC_ARG(members[i].mac), members[i].name,
               local ? "  ← этот ПК" : "");
    }
    if (!save_config(opt, cfg))
        return 1;
    printf("Кадр %u байт проверен. Полезные данные 2048 байт.\n", cfg->frame_bytes);
    return 0;
}
