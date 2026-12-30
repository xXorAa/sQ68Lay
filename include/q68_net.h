/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef Q68_NET_H
#define Q68_NET_H
#include <stdbool.h>
#include <stdint.h>
int q68_net_open(const char* backend, const char* mac, int hostfwd_count,
    const char* const* hostfwd);
void q68_net_close(void);
bool q68_net_address(uint32_t);
uint8_t q68_net_read(uint32_t);
void q68_net_write(uint32_t, uint8_t);
void q68_net_advance(uint64_t elapsed_ns);
void q68_net_service(bool paused);
uint8_t q68_net_gate(void);
bool q68_net_irq(void);
#endif
