#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include "emulator_memory.h"
#include "gdb_remote.h"
#include "m68k.h"

static uint8_t guest_memory[64];
static uint32_t regs[18];
uint8_t *emulatorMemorySpace(void) { return guest_memory; }
size_t emulatorMemorySize(void) { return sizeof(guest_memory); }
int emulatorDebugRead(uint32_t address, uint8_t *data, size_t size)
{
  if ((uint64_t)address + size > sizeof(guest_memory))
    return 0;
  memcpy(data, guest_memory + address, size);
  return 1;
}
int emulatorDebugWrite(uint32_t address, const uint8_t *data, size_t size)
{
  if ((uint64_t)address + size > sizeof(guest_memory))
    return 0;
  memcpy(guest_memory + address, data, size);
  return 1;
}
unsigned int m68k_get_reg(void *context, m68k_register_t reg)
{
  (void)context;
  if (reg >= M68K_REG_D0 && reg <= M68K_REG_D7)
    return regs[reg - M68K_REG_D0];
  if (reg >= M68K_REG_A0 && reg <= M68K_REG_A7)
    return regs[8 + reg - M68K_REG_A0];
  if (reg == M68K_REG_SR)
    return regs[16];
  if (reg == M68K_REG_PC)
    return regs[17];
  return 0;
}
void m68k_set_reg(m68k_register_t reg, unsigned int value)
{
  if (reg >= M68K_REG_D0 && reg <= M68K_REG_D7)
    regs[reg - M68K_REG_D0] = value;
  else if (reg >= M68K_REG_A0 && reg <= M68K_REG_A7)
    regs[8 + reg - M68K_REG_A0] = value;
  else if (reg == M68K_REG_SR)
    regs[16] = value;
  else if (reg == M68K_REG_PC)
    regs[17] = value;
}

static void dispatch(const char *request, char *reply, size_t size);

static void test_fragmented_tcp_packet(void)
{
  int probe = socket(AF_INET, SOCK_STREAM, 0);
  assert(probe >= 0);
  struct sockaddr_in address = { 0 };
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  address.sin_port = 0;
  assert(bind(probe, (struct sockaddr *)&address, sizeof(address)) == 0);
  socklen_t address_size = sizeof(address);
  assert(getsockname(probe, (struct sockaddr *)&address, &address_size) == 0);
  int port = ntohs(address.sin_port);
  close(probe);

  assert(gdb_remote_open(port, 0) == 0);
  int client = socket(AF_INET, SOCK_STREAM, 0);
  assert(client >= 0);
  struct timeval timeout = { 1, 0 };
  assert(setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) == 0);
  assert(connect(client, (struct sockaddr *)&address, sizeof(address)) == 0);
  gdb_remote_poll();

  char reply[64];
  regs[17] = 0x10;
  dispatch("Z0,20,2", reply, sizeof(reply));
  dispatch("c", reply, sizeof(reply));
  assert(gdb_remote_instruction_hook(0x10) == 0);
  assert(gdb_remote_instruction_hook(0x20) == 1);
  assert(gdb_remote_is_paused());
  regs[17] = 0x30;
  dispatch("s", reply, sizeof(reply));
  assert(gdb_remote_instruction_hook(0x30) == 0);
  assert(gdb_remote_instruction_hook(0x32) == 1);
  gdb_remote_poll();
  char stop_packet[128];
  assert(recv(client, stop_packet, sizeof(stop_packet), 0) > 0);

  // An interrupt may change PC before Musashi calls the instruction hook.
  // Stepping must stop at the handler entry, without executing its opcode.
  regs[17] = 0x40;
  dispatch("s", reply, sizeof(reply));
  assert(gdb_remote_instruction_hook(0x100) == 1);
  assert(gdb_remote_is_paused());
  gdb_remote_poll();
  assert(recv(client, stop_packet, sizeof(stop_packet), 0) > 0);

  const char *command = "qSupported";
  unsigned sum = 0;
  for (const char *p = command; *p; ++p)
    sum = (sum + (unsigned char)*p) & 0xff;
  char packet[64];
  snprintf(packet, sizeof(packet), "ported#%02x", sum);
  assert(send(client, "$qSup", 5, 0) == 5);
  gdb_remote_poll();
  assert(send(client, packet, strlen(packet), 0) == (ssize_t)strlen(packet));
  gdb_remote_poll();

  char response[512] = { 0 };
  ssize_t received = recv(client, response, sizeof(response) - 1, 0);
  assert(received > 0);
  response[received] = 0;
  if (strstr(response, "+$PacketSize=") == NULL) {
    ssize_t more = recv(client, response + received,
        sizeof(response) - (size_t)received - 1, 0);
    assert(more > 0);
    received += more;
    response[received] = 0;
  }
  assert(strstr(response, "+$PacketSize=") != NULL);
  close(client);
  gdb_remote_close();
}

static void dispatch(const char *request, char *reply, size_t size)
{
  assert(gdb_rsp_dispatch(request, reply, size) == 0);
}
int main(void)
{
  char reply[4096];
  regs[0] = 0x12345678;
  regs[16] = 0x2700;
  regs[17] = 0x00102030;

  dispatch("qSupported", reply, sizeof(reply));
  assert(strstr(reply, "PacketSize=") != NULL);
  dispatch("qXfer:features:read:target.xml:0,40", reply, sizeof(reply));
  assert(reply[0] == 'm' && strstr(reply, "<target>") != NULL);
  dispatch("g", reply, sizeof(reply));
  assert(!strncmp(reply, "12345678", 8));
  assert(strlen(reply) == 18 * 8);
  dispatch("p10", reply, sizeof(reply));
  assert(!strcmp(reply, "00002700"));
  dispatch("P0=deadbeef", reply, sizeof(reply));
  assert(!strcmp(reply, "OK") && regs[0] == 0xdeadbeef);

  guest_memory[3] = 0xab;
  guest_memory[4] = 0xcd;
  dispatch("m3,2", reply, sizeof(reply));
  assert(!strcmp(reply, "abcd"));
  dispatch("M3,2:0102", reply, sizeof(reply));
  assert(!strcmp(reply, "OK") && guest_memory[3] == 1 && guest_memory[4] == 2);
  dispatch("X3,0:", reply, sizeof(reply));
  assert(!strcmp(reply, ""));
  assert(gdb_rsp_dispatch("P0=deadc0xx", reply, sizeof(reply)) == -1);
  assert(gdb_rsp_dispatch("m3,ff", reply, sizeof(reply)) == -1);
  assert(gdb_rsp_dispatch("M3,2:xyz", reply, sizeof(reply)) == -1);

  dispatch("Z0,10,2", reply, sizeof(reply));
  assert(!strcmp(reply, "OK"));
  dispatch("z0,10,2", reply, sizeof(reply));
  assert(!strcmp(reply, "OK"));
  test_fragmented_tcp_packet();
  puts("gdb_rsp_test: ok");
  return 0;
}
