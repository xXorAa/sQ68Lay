/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef NET_SLIRP_H
#define NET_SLIRP_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef struct net_slirp net_slirp_t;
typedef void (*net_receive_fn)(void*, const uint8_t*, size_t);
net_slirp_t* net_slirp_open(net_receive_fn, void*);
void net_slirp_input(net_slirp_t*, const uint8_t*, size_t);
void net_slirp_poll(net_slirp_t*, bool deliver);
void net_slirp_close(net_slirp_t*);
#endif
