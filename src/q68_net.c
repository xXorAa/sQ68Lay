/* SPDX-License-Identifier: GPL-2.0-only */
#include "q68_net.h"
#include "cp2200.h"
#include "net_slirp.h"
#include <stdlib.h>
#include <string.h>
static cp2200_t device;
static net_slirp_t* backend;
static uint8_t gate;
static bool opened;
static uint64_t virtual_ns;
static void transmit(void* opaque, const uint8_t* buf, size_t len)
{
  (void)opaque;
  net_slirp_input(backend, buf, len);
}
static void receive(void* opaque, const uint8_t* buf, size_t len)
{
  (void)opaque;
  cp2200_receive(&device, buf, len);
}
static int hex(char c)
{
  if (c >= '0' && c <= '9')
    return c - '0';
  if (c >= 'a' && c <= 'f')
    return c - 'a' + 10;
  if (c >= 'A' && c <= 'F')
    return c - 'A' + 10;
  return -1;
}
static int add_hostfwd(const char* spec)
{
  char* end;
  unsigned long host_port, guest_port;
  bool udp;
  if (!spec || (strncmp(spec, "tcp:", 4) && strncmp(spec, "udp:", 4)))
    return -1;
  udp = spec[0] == 'u';
  host_port = strtoul(spec + 4, &end, 10);
  if (end == spec + 4 || *end != ':' || host_port == 0 || host_port > 65535)
    return -1;
  const char* guest = end + 1;
  guest_port = strtoul(guest, &end, 10);
  if (end == guest || *end || guest_port == 0 || guest_port > 65535)
    return -1;
  return net_slirp_hostfwd(backend, udp, (uint16_t)host_port,
      (uint16_t)guest_port);
}
int q68_net_open(const char* name, const char* text, int hostfwd_count,
    const char* const* hostfwd)
{
  uint8_t mac[6];
  if (!name || !text || strlen(text) != 17)
    return -1;
  if (strcmp(name, "none") && strcmp(name, "slirp"))
    return -1;
  for (unsigned i = 0; i < 6; i++) {
    int h = hex(text[i * 3]), l = hex(text[i * 3 + 1]);
    if (h < 0 || l < 0 || (i < 5 && text[i * 3 + 2] != ':'))
      return -1;
    mac[i] = (h << 4) | l;
  }
  if ((mac[0] & 1) || !memcmp(mac, "\0\0\0\0\0\0", 6))
    return -1;
  q68_net_close();
  cp2200_init(&device, mac, transmit, NULL);
  virtual_ns = 0;
  gate = 0;
  if (!strcmp(name, "slirp")) {
    backend = net_slirp_open(receive, NULL);
    if (!backend)
      return -1;
    for (int i = 0; i < hostfwd_count; i++) {
      if (add_hostfwd(hostfwd[i])) {
        q68_net_close();
        return -1;
      }
    }
  } else if (hostfwd_count) {
    return -1;
  }
  opened = true;
  return 0;
}
void q68_net_close(void)
{
  net_slirp_close(backend);
  backend = NULL;
  opened = false;
  gate = 0;
}
bool q68_net_address(uint32_t addr)
{
  return addr == 0x1c040 || (addr >= 0x1d000 && addr < 0x1d400);
}
uint8_t q68_net_read(uint32_t addr)
{
  if (!opened)
    return 0;
  /* Gate readback is not established for the FPGA; return open bus zero. */
  if (addr >= 0x1d000 && addr < 0x1d400 && !(addr & 3))
    return cp2200_read(&device, (addr - 0x1d000) / 4);
  return 0;
}
void q68_net_write(uint32_t addr, uint8_t value)
{
  if (!opened)
    return;
  if (addr == 0x1c040)
    gate = value;
  else if (addr >= 0x1d000 && addr < 0x1d400 && !(addr & 3))
    cp2200_write(&device, (addr - 0x1d000) / 4, value);
}
void q68_net_advance(uint64_t elapsed_ns)
{
  if (opened) {
    virtual_ns += elapsed_ns;
    cp2200_poll(&device, virtual_ns);
  }
}
void q68_net_service(bool paused)
{
  net_slirp_poll(backend, !paused);
}
uint8_t q68_net_gate(void) { return gate; }
bool q68_net_irq(void) { return opened && gate != 0 && cp2200_irq(&device); }
