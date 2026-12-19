#ifndef RAW3_ETHERNET_H
#define RAW3_ETHERNET_H

#include "config.h"
#include <linux/if_packet.h>
#include <stddef.h>

enum { ETH_TYPE = 0x88b5, ETH_HEADER = 14, DATA_HEADER = 48 };
enum kind { HELLO = 1, READY, GO, DATA, ACK, FIN };

struct link {
    int fd;
    struct sockaddr_ll addr[NODES];
    const struct config *cfg;
    unsigned local;
    uint64_t session;
    uint8_t tx[MAX_FRAME];
    uint8_t *ring;
    size_t ring_length;
    unsigned stride, cursor;
    uint64_t go_time;
};

struct packet {
    enum kind type;
    unsigned from;
    uint64_t session, target;
    uint32_t seq;
    uint64_t stamp;
    uint64_t rx_mono, rx_tai;
    bool compatible;
};

uint64_t monotonic_ns(void);
uint64_t tai_ns(void);
bool open_link(struct link *l, const struct config *cfg, unsigned local);
void close_link(struct link *l);
/* 1 = sent/received, 0 = would block or ignored, -1 = fatal error */
int send_packet(struct link *l, unsigned to, uint64_t target, enum kind type,
                uint32_t seq, uint64_t *tx_mono);
int receive_packet(struct link *l, struct packet *p);

#endif
