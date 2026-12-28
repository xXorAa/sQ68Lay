#include "gdb_remote.h"

#include <SDL3/SDL.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET gdb_socket;
#define GDB_INVALID_SOCKET INVALID_SOCKET
#define gdb_socket_close closesocket
static bool winsock_started;
#else
typedef int gdb_socket;
#define GDB_INVALID_SOCKET (-1)
#define gdb_socket_close close
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif
#include "emulator_memory.h"
#include "m68k.h"

#define RSP_MAX 4096
#define BP_MAX 128
static gdb_socket listen_fd = GDB_INVALID_SOCKET, client_fd = GDB_INVALID_SOCKET;
static bool no_ack, paused = true, stop_pending, detach_requested, resume_pending;
static int step_state;
static unsigned int breakpoints[BP_MAX];
static size_t bp_count;
static bool skip_current_once;
static unsigned int skip_pc;
static char input[RSP_MAX];
static size_t input_used;
static char rx_pending[1024];
static size_t pending_used, pending_pos;
static unsigned rx_sum;
static int rx_state;
static int rx_hi;
#if !defined(__EMSCRIPTEN__)
static char tx_buffer[RSP_MAX + 32];
static size_t tx_used;
#endif

static char hx(unsigned v) { return "0123456789abcdef"[v & 15]; }
static int unhex(char c) { if(c>='0'&&c<='9')return c-'0'; if(c>='a'&&c<='f')return c-'a'+10; if(c>='A'&&c<='F')return c-'A'+10; return -1; }
static void put32(char *p, uint32_t v)
{
  for (int i = 0; i < 8; i++) {
    p[i] = hx(v >> ((7 - i) * 4));
  }
}
static uint32_t getbe(const char *p) { uint32_t v=0; for(int i=0;i<8;i++){int n=unhex(p[i]);if(n<0)return 0;v=(v<<4)|(unsigned)n;}return v; }
static void encbytes(char *out,const uint8_t *p,size_t n){for(size_t i=0;i<n;i++){out[i*2]=hx(p[i]>>4);out[i*2+1]=hx(p[i]);}}
static int decbytes(const char *p,uint8_t *out,size_t n){for(size_t i=0;i<n;i++){int a=unhex(p[i*2]),b=unhex(p[i*2+1]);if(a<0||b<0)return 0;out[i]=(uint8_t)((a<<4)|b);}return 1;}
static uint32_t regget(unsigned i){if(i<8)return m68k_get_reg(NULL,M68K_REG_D0+i);if(i<16)return m68k_get_reg(NULL,M68K_REG_A0+i-8);if(i==16)return m68k_get_reg(NULL,M68K_REG_SR);return m68k_get_reg(NULL,M68K_REG_PC);}
static void regset(unsigned i,uint32_t v){if(i<8)m68k_set_reg(M68K_REG_D0+i,v);else if(i<16)m68k_set_reg(M68K_REG_A0+i-8,v);else if(i==16)m68k_set_reg(M68K_REG_SR,v&0xffff);else if(i==17)m68k_set_reg(M68K_REG_PC,v);}
static void stop_reply(char *r,size_t n){snprintf(r,n,"T05thread:1;pc:%08x;",m68k_get_reg(NULL,M68K_REG_PC));}
int gdb_rsp_dispatch(const char *q,char *r,size_t n){
 if(!q||!r||!n) return -1;
 r[0]=0;
 if(!strcmp(q,"?")){stop_reply(r,n);return 0;}
 if(!strncmp(q,"qSupported",10)){snprintf(r,n,"PacketSize=%x;QStartNoAckMode+;swbreak+;hwbreak+;qXfer:features:read+",RSP_MAX);return 0;}
 if(!strcmp(q,"QStartNoAckMode")){snprintf(r,n,"OK");return 0;}
 if(!strcmp(q,"qAttached")){snprintf(r,n,"1");return 0;}
 if(!strcmp(q,"qC")){snprintf(r,n,"QC1");return 0;}
 if(!strcmp(q,"qfThreadInfo")){snprintf(r,n,"m1");return 0;}
 if(!strcmp(q,"qsThreadInfo")){snprintf(r,n,"l");return 0;}
 if(q[0]=='T'){snprintf(r,n,"OK");return 0;}
 if(!strcmp(q,"vCont?")){snprintf(r,n,"vCont;c;s");return 0;}
 if(!strcmp(q,"g")){if(n<18*8+1)return -1;for(unsigned i=0;i<18;i++)put32(r+i*8,regget(i));r[18*8]=0;return 0;}
 if(q[0]=='p'){char *e;unsigned long i=strtoul(q+1,&e,16);if(*e||i>=18||n<9)return -1;put32(r,regget((unsigned)i));r[8]=0;return 0;}
 if(q[0]=='P'){const char *eq=strchr(q,'=');if(!eq)return -1;char tmp[24];size_t z=(size_t)(eq-q-1);if(z>=sizeof(tmp))return -1;memcpy(tmp,q+1,z);tmp[z]=0;char *e;unsigned long i=strtoul(tmp,&e,16);if(e==tmp||*e||i>=18||strlen(eq+1)!=8)return -1;for(int k=0;k<8;k++)if(unhex(eq[1+k])<0)return -1;regset((unsigned)i,getbe(eq+1));snprintf(r,n,"OK");return 0;}
 if(!strncmp(q,"m",1)||!strncmp(q,"M",1)){char *end;uint32_t a=(uint32_t)strtoul(q+1,&end,16);if(*end!=',')return -1;uint32_t len=(uint32_t)strtoul(end+1,&end,16);if(len>1024||n<len*2+1)return -1;uint8_t mem[1024];if(q[0]=='m'){if(!emulatorDebugRead(a,mem,len))return -1;encbytes(r,mem,len);r[len*2]=0;}else{if(*end!=':'||strlen(end+1)!=len*2||!decbytes(end+1,mem,len)||!emulatorDebugWrite(a,mem,len))return -1;snprintf(r,n,"OK");}return 0;}
 if(q[0]=='Z'||q[0]=='z'){const char *comma=strchr(q,',');if(!comma)return -1;char *end;uint32_t a=(uint32_t)strtoul(comma+1,&end,16);if(q[1]!='0'&&q[1]!='1'){snprintf(r,n,"E22");return 0;}size_t i;for(i=0;i<bp_count&&breakpoints[i]!=a;i++){}if(q[0]=='Z'){if(i==bp_count&&bp_count<BP_MAX)breakpoints[bp_count++]=a;else if(i==bp_count){snprintf(r,n,"E22");return 0;}}else if(i<bp_count){breakpoints[i]=breakpoints[--bp_count];}snprintf(r,n,"OK");return 0;}
 if(q[0]=='c'||q[0]=='s'||!strncmp(q,"vCont;",6)){step_state=(q[0]=='s'||strstr(q,";s"))?1:0;skip_pc=m68k_get_reg(NULL,M68K_REG_PC);skip_current_once=true;paused=false;resume_pending=true;stop_pending=false;r[0]=0;return 0;}
 if(q[0]=='D'){paused=false;resume_pending=true;bp_count=0;detach_requested=true;snprintf(r,n,"OK");return 0;}
 if(q[0]=='H'||q[0]=='!'){snprintf(r,n,"OK");return 0;}
 if(q[0]=='q'&&strstr(q,"Xfer:features:read:target.xml:")){const char *xml="<?xml version=\"1.0\"?><target><architecture>m68k</architecture><feature name=\"org.gnu.gdb.m68k.core\"><reg name=\"d0\" bitsize=\"32\" regnum=\"0\"/><reg name=\"d1\" bitsize=\"32\" regnum=\"1\"/><reg name=\"d2\" bitsize=\"32\" regnum=\"2\"/><reg name=\"d3\" bitsize=\"32\" regnum=\"3\"/><reg name=\"d4\" bitsize=\"32\" regnum=\"4\"/><reg name=\"d5\" bitsize=\"32\" regnum=\"5\"/><reg name=\"d6\" bitsize=\"32\" regnum=\"6\"/><reg name=\"d7\" bitsize=\"32\" regnum=\"7\"/><reg name=\"a0\" bitsize=\"32\" regnum=\"8\"/><reg name=\"a1\" bitsize=\"32\" regnum=\"9\"/><reg name=\"a2\" bitsize=\"32\" regnum=\"10\"/><reg name=\"a3\" bitsize=\"32\" regnum=\"11\"/><reg name=\"a4\" bitsize=\"32\" regnum=\"12\"/><reg name=\"a5\" bitsize=\"32\" regnum=\"13\"/><reg name=\"fp\" bitsize=\"32\" regnum=\"14\"/><reg name=\"sp\" bitsize=\"32\" regnum=\"15\"/><reg name=\"ps\" bitsize=\"32\" regnum=\"16\"/><reg name=\"pc\" bitsize=\"32\" regnum=\"17\"/></feature></target>";const char *colon=strrchr(q,':');unsigned long off=strtoul(colon+1,NULL,16);const char *comma=strchr(colon+1,',');size_t ask=comma?strtoul(comma+1,NULL,16):0;size_t len=strlen(xml);if(off>=len){snprintf(r,n,"l");return 0;}if(ask>len-off)ask=len-off;if(ask+2>n)return -1;r[0]=(off+ask<len)?'m':'l';memcpy(r+1,xml+off,ask);r[ask+1]=0;return 0;}
 if(q[0]=='k')return 0;
 if(q[0]=='X'){return 0;}
 if(q[0]=='q'||q[0]=='Q'||q[0]=='v'){r[0]=0;return 0;}snprintf(r,n,"E01");return 0;
}

#if !defined(__EMSCRIPTEN__)
/* Keep transport differences out of the RSP parser. */
static bool socket_retry(void)
{
#ifdef _WIN32
  int error = WSAGetLastError();
  return error == WSAEWOULDBLOCK || error == WSAEINTR;
#else
  return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
#endif
}

static int prepare_socket(gdb_socket fd)
{
#ifdef _WIN32
  u_long nonblocking = 1;
  return ioctlsocket(fd, FIONBIO, &nonblocking);
#else
#ifdef SO_NOSIGPIPE
  int one = 1;
  if (setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one)) < 0) return -1;
#endif
  int flags = fcntl(fd, F_GETFL);
  return flags < 0 ? -1 : fcntl(fd, F_SETFL, flags | O_NONBLOCK);
#endif
}

static int queue_data(const char *data, size_t size)
{
  if (size > sizeof(tx_buffer) - tx_used) return 0;
  memcpy(tx_buffer + tx_used, data, size);
  tx_used += size;
  return 1;
}

static void drop_client(void)
{
  if (client_fd != GDB_INVALID_SOCKET) gdb_socket_close(client_fd);
  client_fd = GDB_INVALID_SOCKET;
  tx_used = 0;
  pending_used = pending_pos = 0;
  detach_requested = false;
  paused = true;
  input_used = 0;
  rx_state = 0;
  stop_pending = false;
}

static void flush_tx(void)
{
  while (tx_used > 0 && client_fd != GDB_INVALID_SOCKET) {
    int flags = 0;
#ifdef MSG_NOSIGNAL
    flags = MSG_NOSIGNAL;
#endif
    /* Buffers are bounded well below INT_MAX (Winsock takes int lengths). */
    int sent = (int)send(client_fd, tx_buffer, (int)tx_used, flags);
    if (sent < 0 && socket_retry()) return;
    if (sent <= 0) {
      drop_client();
      return;
    }
    tx_used -= (size_t)sent;
    memmove(tx_buffer, tx_buffer + sent, tx_used);
  }
}

static int send_packet(const char *payload)
{
  char packet[RSP_MAX + 8];
  size_t length = strlen(payload);
  if (length > RSP_MAX) return 0;
  unsigned sum = 0;
  for (size_t i = 0; i < length; ++i) sum = (sum + (unsigned char)payload[i]) & 0xff;
  int packet_size = snprintf(packet, sizeof(packet), "$%s#%02x", payload, sum);
  return packet_size > 0 && queue_data(packet, (size_t)packet_size);
}
#endif
int gdb_remote_open(int port, int wait)
{
#if !defined(__EMSCRIPTEN__)
  if (port <= 0) {
    return 0;
  }
  if (port > 65535) {
    return -1;
  }
  gdb_remote_close();
#ifdef _WIN32
  WSADATA data;
  if (WSAStartup(MAKEWORD(2, 2), &data) != 0) return -1;
  winsock_started = true;
#endif
  listen_fd = socket(AF_INET, SOCK_STREAM, 0);
  if (listen_fd == GDB_INVALID_SOCKET) {
    gdb_remote_close();
    return -1;
  }
  int one = 1;
  if (setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, (const char *)&one, sizeof(one)) < 0) {
    gdb_remote_close();
    return -1;
  }
  struct sockaddr_in address = { 0 };
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  address.sin_port = htons((uint16_t)port);
  if (bind(listen_fd, (struct sockaddr *)&address, sizeof(address)) < 0
      || listen(listen_fd, 1) < 0) {
    gdb_remote_close();
    return -1;
  }
  if (prepare_socket(listen_fd) < 0) {
    gdb_remote_close();
    return -1;
  }
  paused = wait != 0;
  SDL_Log("GDB remote listening on 127.0.0.1:%d", port);
  return 0;
#else
  (void)port;
  (void)wait;
  return -1;
#endif
}
void gdb_remote_poll(void)
{
#if !defined(__EMSCRIPTEN__)
  if (listen_fd == GDB_INVALID_SOCKET) {
    return;
  }
  if (client_fd == GDB_INVALID_SOCKET) {
    client_fd = accept(listen_fd, NULL, NULL);
    if (client_fd != GDB_INVALID_SOCKET) {
      if (prepare_socket(client_fd) < 0) {
        drop_client();
        return;
      }
      tx_used = 0;
      no_ack = false;
      input_used = 0;
      pending_used = pending_pos = 0;
      rx_state = 0;
      paused = true;
    } else if (!socket_retry()) {
      return;
    }
  }
  flush_tx();
  if (client_fd != GDB_INVALID_SOCKET && tx_used == 0) {
    if (pending_pos == pending_used) {
      pending_used = pending_pos = 0;
      int received = (int)recv(client_fd, rx_pending, (int)sizeof(rx_pending), 0);
      if (received == 0 || (received < 0 && !socket_retry())) {
        drop_client();
      } else if (received > 0) {
        pending_used = (size_t)received;
      }
    }
    while (client_fd != GDB_INVALID_SOCKET && pending_pos < pending_used) {
        unsigned char c = (unsigned char)rx_pending[pending_pos++];
        if (c == 3) {
          paused = true;
          stop_pending = true;
          continue;
        }
        if (rx_state == 0) {
          if (c == '$') {
            input_used = 0;
            rx_sum = 0;
            rx_state = 1;
          }
          continue;
        }
        if (rx_state == 1) {
          if (c == '#') {
            input[input_used] = 0;
            rx_state = 2;
          } else if (input_used + 1 < sizeof(input)) {
            input[input_used++] = (char)c;
            rx_sum = (rx_sum + c) & 0xff;
          } else {
            rx_state = 0;
            input_used = 0;
          }
          continue;
        }
        if (rx_state == 2) {
          rx_hi = unhex((char)c);
          rx_state = 3;
          continue;
        }
        int lo = unhex((char)c);
        bool valid = rx_hi >= 0 && lo >= 0 && rx_sum == (unsigned)((rx_hi << 4) | lo);
        if (!no_ack) {
          (void)queue_data(valid ? "+" : "-", 1);
        }
        if (valid) {
          char reply[RSP_MAX];
          (void)gdb_rsp_dispatch(input, reply, sizeof(reply));
          bool resume = input[0] == 'c' || input[0] == 's'
              || strncmp(input, "vCont;", 6) == 0;
          if (!resume) {
            (void)send_packet(reply);
          }
          if (strcmp(input, "QStartNoAckMode") == 0) {
            no_ack = true;
          }
        }
        input_used = 0;
        rx_state = 0;
        break; /* Flush one reply before parsing another request. */
    }
  }
  if (stop_pending && client_fd != GDB_INVALID_SOCKET && tx_used == 0) {
    char reply[RSP_MAX];
    stop_reply(reply, sizeof(reply));
    (void)send_packet(reply);
    stop_pending = false;
  }
  flush_tx();
  if (detach_requested && client_fd != GDB_INVALID_SOCKET && tx_used == 0) {
    gdb_socket_close(client_fd);
    client_fd = GDB_INVALID_SOCKET;
    detach_requested = false;
  }
#endif
}

void gdb_remote_close(void)
{
#if !defined(__EMSCRIPTEN__)
  if (client_fd != GDB_INVALID_SOCKET) {
    gdb_socket_close(client_fd);
  }
  if (listen_fd != GDB_INVALID_SOCKET) {
    gdb_socket_close(listen_fd);
  }
#endif
  client_fd = GDB_INVALID_SOCKET;
  listen_fd = GDB_INVALID_SOCKET;
#ifdef _WIN32
  if (winsock_started) {
    WSACleanup();
    winsock_started = false;
  }
#endif
}
int gdb_remote_instruction_hook(unsigned int pc){
 if(listen_fd==GDB_INVALID_SOCKET||paused)return 0;
 if(skip_current_once){
  skip_current_once=false;
  if(pc==skip_pc){if(step_state==1)step_state=2;return 0;}
  /* An interrupt can move PC before the first instruction hook.  In that
     case the exception entry is the step: stop before the handler opcode. */
  if(step_state==1){step_state=0;paused=true;stop_pending=true;return 1;}
 }
 for(size_t i=0;i<bp_count;i++)if(breakpoints[i]==pc){paused=true;stop_pending=true;return 1;}
 if(step_state==2){step_state=0;paused=true;stop_pending=true;return 1;}
 return 0;
}
int gdb_remote_is_paused(void)
{
  return listen_fd != GDB_INVALID_SOCKET && paused;
}

int gdb_remote_take_resume(void)
{
  int result = resume_pending;
  resume_pending = false;
  return result;
}
