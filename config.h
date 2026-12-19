#ifndef RAW3_CONFIG_H
#define RAW3_CONFIG_H

#include <net/if.h>
#include <stdbool.h>
#include <stdint.h>

enum { NODES = 3, MAC_LEN = 6, MIN_FRAME = 60, MAX_FRAME = 9014 };
enum action { RUN, CHECK, HELP, CRASH };

struct options {
    const char *path;
    const char *output;
    int cpu;
    bool rt, samples;
    unsigned local;  /* zero-based, unlike the CLI and the wire format */
    enum action action;
};

struct config {
    char iface[NODES][IFNAMSIZ];
    uint8_t mac[NODES][MAC_LEN];
    uint32_t frame_bytes, duration_s, period_us, limit_us, clock_error_ns;
    uint32_t slots;
};

bool parse_args(int argc, char **argv, struct options *opt);
bool load_config(const char *path, struct config *cfg);
void usage(const char *program);

#endif
