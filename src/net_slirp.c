/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#include "net_slirp.h"
#include <slirp/libslirp.h>
#ifndef _WIN32
#include <poll.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
/* POLLIN includes out-of-band data on Windows; POLLPRI is unsupported. */
#define NET_POLL_IN POLLRDNORM
#define NET_POLL_PRI POLLRDBAND
#else
#define NET_POLL_IN POLLIN
#define NET_POLL_PRI POLLPRI
#endif

/* All entry points and callbacks run on the SDL main thread. No host waits. */
struct net_slirp {
  Slirp* slirp;
  SlirpCb callbacks;
  net_receive_fn receive;
  void* opaque;
#ifdef _WIN32
  WSAPOLLFD fds[256]; /* SOCKET is pointer-sized, not an int on Win64. */
#else
  struct pollfd fds[256];
#endif
  unsigned nfds, first, count;
  struct {
    size_t len;
    uint8_t bytes[1514];
  } queue[32];
};
static int64_t clock_ns(void* opaque)
{
  (void)opaque;
#ifdef _WIN32
  /* Millisecond precision is sufficient for libslirp's protocol timers. */
  return (int64_t)GetTickCount64() * 1000000;
#else
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
#endif
}
static slirp_ssize_t send_packet(const void* buf, size_t len, void* opaque)
{
  net_slirp_t* s = opaque;
  if (len <= 1514 && s->count < 32) {
    unsigned i = (s->first + s->count) % 32;
    memcpy(s->queue[i].bytes, buf, len);
    s->queue[i].len = len;
    s->count++;
  }
  /* Drops are intentional when the guest is stopped or its queue is full. */
  return (slirp_ssize_t)len;
}
static void guest_error(const char* msg, void* opaque)
{
  (void)opaque;
  fprintf(stderr, "slirp: %s\n", msg);
}
static void socket_notify(slirp_os_socket fd, void* opaque)
{
  (void)fd;
  (void)opaque;
}
static void notify(void* opaque) { (void)opaque; }
/* IPv6 is disabled, so libslirp does not create RA timers. */
static void* timer_new(SlirpTimerCb cb, void* cb_opaque, void* opaque)
{
  (void)cb;
  (void)cb_opaque;
  (void)opaque;
  return NULL;
}
static void timer_free(void* timer, void* opaque)
{
  (void)timer;
  (void)opaque;
}
static void timer_mod(void* timer, int64_t expiry, void* opaque)
{
  (void)timer;
  (void)expiry;
  (void)opaque;
}
static int add_poll(slirp_os_socket fd, int events, void* opaque)
{
  net_slirp_t* s = opaque;
  if (s->nfds == 256)
    return -1;
  unsigned i = s->nfds++;
  short e = 0;
  if (events & SLIRP_POLL_IN)
    e |= NET_POLL_IN;
  if (events & SLIRP_POLL_OUT)
    e |= POLLOUT;
  if (events & SLIRP_POLL_PRI)
    e |= NET_POLL_PRI;
  s->fds[i].fd = fd;
  s->fds[i].events = e;
  s->fds[i].revents = 0;
  return (int)i;
}
static int revents(int idx, void* opaque)
{
  net_slirp_t* s = opaque;
  if (idx < 0 || (unsigned)idx >= s->nfds)
    return 0;
  short e = s->fds[idx].revents;
  int r = 0;
  if (e & NET_POLL_IN)
    r |= SLIRP_POLL_IN;
  if (e & POLLOUT)
    r |= SLIRP_POLL_OUT;
  if (e & NET_POLL_PRI)
    r |= SLIRP_POLL_PRI;
  if (e & (POLLERR | POLLNVAL))
    r |= SLIRP_POLL_ERR;
  if (e & POLLHUP)
    r |= SLIRP_POLL_HUP;
  return r;
}
net_slirp_t* net_slirp_open(net_receive_fn receive, void* opaque)
{
  net_slirp_t* s = calloc(1, sizeof *s);
  if (!s)
    return NULL;
#ifdef _WIN32
  WSADATA data;
  if (WSAStartup(MAKEWORD(2, 2), &data) != 0) {
    free(s);
    return NULL;
  }
#endif
  s->receive = receive;
  s->opaque = opaque;
  s->callbacks = (SlirpCb) { .send_packet = send_packet, .guest_error = guest_error, .clock_get_ns = clock_ns, .timer_new = timer_new, .timer_free = timer_free, .timer_mod = timer_mod, .register_poll_socket = socket_notify, .unregister_poll_socket = socket_notify, .notify = notify };
  SlirpConfig cfg = { .version = 6, .restricted = 0, .in_enabled = true, .in6_enabled = false, .disable_host_loopback = true, .enable_emu = false, .if_mtu = 1500, .if_mru = 1500 };
  inet_pton(AF_INET, "10.0.2.0", &cfg.vnetwork);
  inet_pton(AF_INET, "255.255.255.0", &cfg.vnetmask);
  inet_pton(AF_INET, "10.0.2.2", &cfg.vhost);
  inet_pton(AF_INET, "10.0.2.15", &cfg.vdhcp_start);
  inet_pton(AF_INET, "10.0.2.3", &cfg.vnameserver);
  s->slirp = slirp_new(&cfg, &s->callbacks, s);
  if (!s->slirp) {
#ifdef _WIN32
    WSACleanup();
#endif
    free(s);
    return NULL;
  }
  return s;
}
int net_slirp_hostfwd(net_slirp_t* s, bool udp, uint16_t host_port,
    uint16_t guest_port)
{
  struct in_addr host_addr, guest_addr;
  if (!s || !host_port || !guest_port ||
      inet_pton(AF_INET, "127.0.0.1", &host_addr) != 1 ||
      inet_pton(AF_INET, "10.0.2.15", &guest_addr) != 1)
    return -1;
  return slirp_add_hostfwd(s->slirp, udp, host_addr, host_port, guest_addr,
      guest_port);
}
void net_slirp_input(net_slirp_t* s, const uint8_t* buf, size_t len)
{
  if (s && len >= 14 && len <= 1514)
    slirp_input(s->slirp, buf, (int)len);
}
void net_slirp_poll(net_slirp_t* s, bool deliver)
{
  if (!s)
    return;
  s->nfds = 0;
  uint32_t timeout = 0;
  slirp_pollfds_fill_socket(s->slirp, &timeout, add_poll, s);
#ifdef _WIN32
  /* WSAPoll rejects an empty set; it is a successful no-op for us. */
  int r = s->nfds ? WSAPoll(s->fds, s->nfds, 0) : 0;
#else
  int r = poll(s->fds, s->nfds, 0);
#endif
  slirp_pollfds_poll(s->slirp, r < 0, revents, s);
  if (deliver) {
    /* Snapshot bounds callback work even if later implementations enqueue. */
    unsigned budget = s->count;
    while (budget--) {
      unsigned i = s->first;
      if (s->receive)
        s->receive(s->opaque, s->queue[i].bytes, s->queue[i].len);
      s->first = (s->first + 1) % 32;
      s->count--;
    }
  }
}
void net_slirp_close(net_slirp_t* s)
{
  if (s) {
    slirp_cleanup(s->slirp);
#ifdef _WIN32
    WSACleanup();
#endif
    free(s);
  }
}
