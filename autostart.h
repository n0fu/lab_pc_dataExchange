#ifndef RAW3_AUTOSTART_H
#define RAW3_AUTOSTART_H

#include "config.h"
#include <signal.h>

int auto_setup(int argc, char **argv, struct options *opt, struct config *cfg,
               const volatile sig_atomic_t *stop);
int list_interfaces(void);

#endif
