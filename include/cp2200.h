/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef CP2200_H
#define CP2200_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef void (*cp2200_send_fn)(void*, const uint8_t*, size_t);
typedef struct {
  uint8_t reg[256], flash_mac[6], tx[2048];
  uint8_t rx[4096];
  struct {
    uint16_t addr, len;
    uint8_t info;
  } packet[8];
  unsigned rx_first, rx_count, rx_used, rx_tail, rx_pos;
  uint16_t mac[256];
  uint64_t now, reset_due, phy_due;
  cp2200_send_fn send;
  void* opaque;
} cp2200_t;
void cp2200_init(cp2200_t*, const uint8_t[6], cp2200_send_fn, void*);
void cp2200_poll(cp2200_t*, uint64_t now_ns);
uint8_t cp2200_read(cp2200_t*, uint8_t);
void cp2200_write(cp2200_t*, uint8_t, uint8_t);
bool cp2200_receive(cp2200_t*, const uint8_t*, size_t);
bool cp2200_irq(const cp2200_t*);
#endif
