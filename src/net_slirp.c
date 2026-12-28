/* SPDX-License-Identifier: GPL-2.0-only */
#define _POSIX_C_SOURCE 200809L
#include "net_slirp.h"
#include <poll.h>
#include <slirp/libslirp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* All entry points and callbacks run on the SDL main thread. No host waits. */
struct net_slirp {
  Slirp* slirp;
  SlirpCb callbacks;
  net_receive_fn receive;
  void* opaque;
  struct pollfd fds[256];
  unsigned nfds, first, count;
  struct {
    size_t len;
    uint8_t bytes[1514];
  } queue[32];
};
static int64_t clock_ns(void* opaque)
{
  (void)opaque;
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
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
    e |= POLLIN;
  if (events & SLIRP_POLL_OUT)
    e |= POLLOUT;
  if (events & SLIRP_POLL_PRI)
    e |= POLLPRI;
  s->fds[i] = (struct pollfd) { .fd = fd, .events = e, .revents = 0 };
  return (int)i;
}
static int revents(int idx, void* opaque)
{
  net_slirp_t* s = opaque;
  if (idx < 0 || (unsigned)idx >= s->nfds)
    return 0;
  short e = s->fds[idx].revents;
  int r = 0;
  if (e & POLLIN)
    r |= SLIRP_POLL_IN;
  if (e & POLLOUT)
    r |= SLIRP_POLL_OUT;
  if (e & POLLPRI)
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
    free(s);
    return NULL;
  }
  return s;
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
  int r = poll(s->fds, s->nfds, 0);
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
    free(s);
  }
}
