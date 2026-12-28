/* SPDX-License-Identifier: GPL-2.0-only */
#include "cp2200.h"
#include <string.h>
static unsigned pair(cp2200_t* c, unsigned hi, unsigned lo)
{
  return ((unsigned)c->reg[hi] << 8) | c->reg[lo];
}
static void reset(cp2200_t* c, uint8_t source)
{
  memset(c->reg, 0, sizeof c->reg);
  memset(c->mac, 0, sizeof c->mac);
  c->reg[0x64] = 255;
  c->reg[0x7d] = 255;
  c->reg[0x10] = 12;
  c->reg[0x0e] = 4;
  c->reg[0x72] = 4;
  c->reg[0x73] = source;
  c->reg[0x7c] = 3;
  c->mac[0] = 0x8000;
  c->mac[5] = 1518;
  c->reset_due = c->now + 1000000;
  c->phy_due = 0;
  c->rx_first = c->rx_count = c->rx_used = c->rx_tail = c->rx_pos = 0;
}
void cp2200_init(cp2200_t* c, const uint8_t mac[6], cp2200_send_fn send, void* opaque)
{
  memset(c, 0, sizeof *c);
  memcpy(c->flash_mac, mac, 6);
  c->send = send;
  c->opaque = opaque;
  reset(c, 2);
}
void cp2200_poll(cp2200_t* c, uint64_t now)
{
  c->now = now;
  if (c->reset_due && now >= c->reset_due) {
    c->reg[0x63] |= 32;
    c->reset_due = 0;
  }
  if (c->phy_due && now >= c->phy_due) {
    c->reg[0x7f] |= 32;
    if ((c->reg[0x78] & 0xe0) == 0xe0) {
      if (!(c->reg[0x78] & 1))
        c->reg[0x7f] |= 0x10;
      c->reg[0x78] |= 1;
      if (c->reg[0x79] & 16) {
        c->reg[0x78] |= 16;
        c->reg[0x7f] |= 1;
      }
    }
    c->phy_due = 0;
  }
}
uint8_t cp2200_read(cp2200_t* c, uint8_t r)
{
  if (r == 0x0d) {
    unsigned v = c->mac[c->reg[10]];
    c->reg[11] = v >> 8;
    c->reg[12] = v;
    return 0;
  }
  if (r == 4) {
    unsigned a = pair(c, 8, 9);
    return a < 2048 ? c->tx[a] : 0;
  }
  if (r == 2)
    return c->rx[pair(c, 8, 9) & 4095];
  if (r == 0x1a)
    return c->rx_first;
  if (r == 0x1c) {
    unsigned v = 0;
    for (unsigned i = 0; i < c->rx_count; i++)
      v |= 1u << ((c->rx_first + i) % 8);
    return v;
  }
  if (r == 0x15 || r == 0x16)
    return r == 0x15 ? c->rx_tail >> 8 : c->rx_tail;
  if (r == 0x17 || r == 0x18) {
    unsigned a = (c->packet[c->rx_first].addr + c->rx_pos) & 4095;
    return r == 0x17 ? a >> 8 : a;
  }
  if (r >= 0x1d && r <= 0x22) {
    if (!c->rx_count)
      return 0;
    unsigned i = c->rx_first, n = c->packet[i].len, a = c->packet[i].addr;
    switch (r) {
    case 0x1d:
      return 128 | c->packet[i].info;
    case 0x1e:
      return 128;
    case 0x1f:
      return n >> 8;
    case 0x20:
      return n;
    case 0x21:
      return a >> 8;
    default:
      return a;
    }
  }
  if (r == 1) {
    if (!c->rx_count || c->rx_pos >= c->packet[c->rx_first].len)
      return 0;
    uint8_t v = c->rx[(c->packet[c->rx_first].addr + c->rx_pos++) & 4095];
    if (c->rx_pos == c->packet[c->rx_first].len) {
      c->reg[0x12] |= 2;
      c->reg[0x63] |= 128;
    }
    return v;
  }
  if (r == 0x76)
    return c->reg[0x63];
  if (r == 0x7e)
    return c->reg[0x7f];
  if (r == 0x63 || r == 0x7f) {
    uint8_t v = c->reg[r];
    c->reg[r] = 0;
    return v;
  }
  if (r == 5 || r == 6) {
    unsigned a = pair(c, 0x69, 0x68) & 8191;
    uint8_t v = a >= 0x1ffa ? c->flash_mac[a - 0x1ffa] : 255;
    if (r == 5) {
      a = (a + 1) & 8191;
      c->reg[0x69] = a >> 8;
      c->reg[0x68] = a;
    }
    return v;
  }
  return c->reg[r];
}
void cp2200_write(cp2200_t* c, uint8_t r, uint8_t v)
{
  if (r == 0x75) {
    if ((v & 4) && (c->reg[0x72] & 4))
      reset(c, 4);
    return;
  }
  if (r == 0x63 || r == 0x76 || r == 0x7e || r == 0x7f)
    return;
  if (r == 4 || r == 3) {
    unsigned a = r == 4 ? pair(c, 8, 9) : pair(c, 0x59, 0x5a);
    if (a < sizeof c->tx)
      c->tx[a] = v;
    if (r == 3 && a < sizeof c->tx) {
      c->reg[0x57] = a >> 8;
      c->reg[0x58] = a;
      a++;
      c->reg[0x59] = a >> 8;
      c->reg[0x5a] = a;
    }
    return;
  }
  if (r == 0x11) {
    c->reg[r] = v & 8;
    if (v & 1) {
      c->rx_first = c->rx_count = c->rx_used = c->rx_tail = c->rx_pos = 0;
      c->reg[0x12] = 0;
      c->reg[0x63] |= 64;
    } else if ((v & 2) || ((v & 4) && (c->reg[0x12] & 2))) {
      if (c->rx_count) {
        c->rx_used -= c->packet[c->rx_first].len;
        c->rx_first = (c->rx_first + 1) % 8;
        c->rx_count--;
      }
      c->rx_pos = 0;
      c->reg[0x12] = 0;
      if (!c->rx_count)
        c->reg[0x63] |= 64;
    }
    return;
  }
  if ((r >= 0x1d && r <= 0x22) || r == 0x12 || r == 0x54 || (r >= 0x5c && r <= 0x62))
    return;
  c->reg[r] = v;
  if (r == 0x53 && (v & 1)) {
    unsigned start = pair(c, 0x59, 0x5a), end = pair(c, 0x57, 0x58);
    c->reg[r] &= ~1;
    c->reg[0x5f] = 0;
    c->reg[0x60] = 0;
    if (start <= end && end < sizeof c->tx && (c->reg[0x78] & 0xc1) == 0xc1) {
      size_t n = end - start + 1;
      if (n > 1514) {
        c->reg[0x5f] = 64; /* Jumbo frames are not supported. */
        c->reg[0x63] |= 4;
        return;
      }
      unsigned cf = c->mac[1];
      bool pad = (v & 128) ? (v & 16) != 0 : (cf & 32) != 0;
      size_t minimum = (cf & 64) || ((cf & 128) && n >= 14 && c->tx[start + 12] == 0x81 && c->tx[start + 13] == 0) ? 64 : 60;
      if (pad && n < minimum) {
        uint8_t frame[64] = { 0 };
        memcpy(frame, c->tx + start, n);
        n = minimum;
        if (c->send)
          c->send(c->opaque, frame, n);
      } else if (c->send) {
        c->send(c->opaque, c->tx + start, n);
      }
      c->reg[0x60] = 128;
      c->reg[0x62] = n;
      c->reg[0x61] = n >> 8;
    } else
      c->reg[0x5f] = 128;
    c->reg[0x63] |= 4;
  }
  if (r == 0x78) {
    c->reg[r] = v & 0xf8;
    c->phy_due = (v & 128) ? c->now + 1000000 : 0;
  }
  if (r == 0x0d) {
    unsigned a = c->reg[0xa];
    c->mac[a] = (uint16_t)pair(c, 0xb, 0xc);
  }
}

bool cp2200_irq(const cp2200_t* c)
{
  return (c->reg[0x63] & c->reg[0x64]) || (c->reg[0x7f] & c->reg[0x7d]);
}

/* Backend frames exclude FCS and may omit Ethernet minimum padding. */
bool cp2200_receive(cp2200_t* c, const uint8_t* data, size_t len)
{
  if (!data || len < 14 || len > 1514 || !(c->mac[0] & 1) || (c->reg[0x78] & 0xa1) != 0xa1 || (c->reg[0x11] & 8))
    return false;
  bool broadcast = true;
  uint8_t own[6];
  for (unsigned i = 0; i < 6; i++) {
    if (data[i] != 255)
      broadcast = false;
    unsigned word = c->mac[0x12 - i / 2];
    own[i] = (i & 1) ? word >> 8 : word;
  }
  if (broadcast) {
    if (c->reg[0x10] & 2)
      return false;
  } else if (data[0] & 1) {
    if (c->reg[0x10] & 1)
      return false;
    uint32_t crc = 0xffffffff;
    for (unsigned i = 0; i < 6; i++) {
      unsigned b = data[i];
      for (unsigned j = 0; j < 8; j++, b >>= 1) {
        bool bit = ((crc >> 31) ^ (b & 1)) != 0;
        crc <<= 1;
        if (bit)
          /* Datasheet section 12.4 specifies this hash polynomial (not FCS). */
          crc ^= 0xc704dd7b;
      }
    }
    if (!(pair(c, 0x0e, 0x0f) & (1u << (crc & 15))))
      return false;
  } else if (memcmp(data, own, 6))
    return false;
  size_t padded = len < 60 ? 60 : len, n = padded + 4;
  if (n > c->mac[5])
    return false;
  if (c->rx_count == 8 || c->rx_used + n > 4096 || (c->reg[0x63] & 2)) {
    c->reg[0x63] |= 2;
    c->reg[0x5b] = c->rx_count == 8 ? 2 : 1;
    return false;
  }
  unsigned slot = (c->rx_first + c->rx_count) % 8, addr = c->rx_tail;
  c->packet[slot].addr = addr;
  c->packet[slot].len = n;
  c->packet[slot].info = broadcast ? 2 : (data[0] & 1);
  uint32_t crc = 0xffffffff;
  for (size_t i = 0; i < padded; i++) {
    uint8_t b = i < len ? data[i] : 0;
    c->rx[(addr + i) & 4095] = b;
    crc ^= b;
    for (unsigned j = 0; j < 8; j++)
      crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320 : 0);
  }
  crc = ~crc;
  for (unsigned i = 0; i < 4; i++)
    c->rx[(addr + padded + i) & 4095] = crc >> (8 * i);
  c->rx_tail = (addr + n) & 4095;
  c->rx_used += n;
  c->rx_count++;
  c->reg[0x63] |= 1;
  return true;
}
