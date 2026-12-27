/* Private connection to an MCP launcher. No listening socket. */
#include "mcp_bridge.h"

#include <SDL3/SDL.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "emulator_keyboard.h"
#include "emulator_memory.h"
#include "emulator_screen.h"

enum {
  MCP_KEY = MCP_BRIDGE_OP_KEY,
  MCP_MEMORY = MCP_BRIDGE_OP_MEMORY,
  MCP_SCREENSHOT = MCP_BRIDGE_OP_SCREENSHOT,
  MCP_QUIT = MCP_BRIDGE_OP_QUIT,
};
enum {
  MCP_OK = MCP_BRIDGE_STATUS_OK,
  MCP_INVALID = MCP_BRIDGE_STATUS_INVALID,
  MCP_UNAVAILABLE = MCP_BRIDGE_STATUS_UNAVAILABLE,
};
enum { MCP_MAX_CHORD = 8, MCP_MAX_KEYS = MCP_MAX_CHORD + 3 };

enum { MOD_ALT = 1, MOD_CTRL = 2, MOD_SHIFT = 4 };

static int bridge_fd = -1;
static uint8_t request[12 + 64];
static size_t request_used;
static uint8_t response[8];
static size_t response_sent;
static uint8_t* payload;
static size_t payload_size;
static bool replying;
static bool quit_requested;
static SDL_Keycode held_keys[MCP_MAX_KEYS];
static int held_count;
static Uint64 release_at;

static uint32_t get_word(const uint8_t* bytes)
{
  return ((uint32_t)bytes[0] << 24) | ((uint32_t)bytes[1] << 16)
      | ((uint32_t)bytes[2] << 8) | bytes[3];
}

static void put_word(uint8_t* bytes, uint32_t value)
{
  bytes[0] = value >> 24;
  bytes[1] = value >> 16;
  bytes[2] = value >> 8;
  bytes[3] = value;
}

void mcp_bridge_open(void)
{
  const char* value = getenv("SQLUX_MCP_FD");
  if (!value) {
    return;
  }

  char* end;
  long fd = strtol(value, &end, 10);
  if (*value && !*end && fd > STDERR_FILENO && fd <= INT_MAX) {
    int flags = fcntl((int)fd, F_GETFL);
    int type;
    socklen_t length = sizeof(type);
    if (flags >= 0
        && getsockopt((int)fd, SOL_SOCKET, SO_TYPE, &type, &length) == 0
        && type == SOCK_STREAM
        && fcntl((int)fd, F_SETFL, flags | O_NONBLOCK) == 0
        && fcntl((int)fd, F_SETFD, FD_CLOEXEC) == 0) {
      bridge_fd = (int)fd;
    }
  }
  unsetenv("SQLUX_MCP_FD");
}

static void release_held_keys(void)
{
  while (held_count > 0) {
    SDL_Keycode key = held_keys[--held_count];
    emulatorProcessKey(key, SDL_GetScancodeFromKey(key, NULL), false);
  }
}

void mcp_bridge_close(void)
{
  release_held_keys();
  if (bridge_fd >= 0) {
    close(bridge_fd);
    bridge_fd = -1;
  }
  free(payload);
  payload = NULL;
}

static void set_response(unsigned status, uint32_t size)
{
  put_word(response, status);
  put_word(response + 4, size);
  payload_size = size;
  response_sent = 0;
  replying = true;
}

static int retry_io(void)
{
  return errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK;
}

static int parse_chord(char* text, SDL_Keycode* keys)
{
  int count = 0;
  char* name = text;

  while (name) {
    char* separator = strpbrk(name, "+,");
    if (separator) {
      *separator = '\0';
    }
    while (*name == ' ' || *name == '\t') {
      ++name;
    }
    char* end = name + strlen(name);
    while (end > name && (end[-1] == ' ' || end[-1] == '\t')) {
      *--end = '\0';
    }
    if (!*name) {
      return 0;
    }

    SDL_Keycode key = SDL_GetKeyFromName(name);
    if (key == SDLK_UNKNOWN || (key >= SDLK_LCTRL && key <= SDLK_RGUI)
        || count == MCP_MAX_CHORD) {
      return 0;
    }
    for (int i = 0; i < count; ++i) {
      if (keys[i] == key) {
        return 0;
      }
    }
    keys[count++] = key;
    name = separator ? separator + 1 : NULL;
  }
  return count;
}

static int begin_key_press(uint32_t duration, uint32_t modifiers, char* text)
{
  if (duration < 20 || duration > 1000 || modifiers > 7) {
    return 0;
  }

  SDL_Keycode keys[MCP_MAX_CHORD];
  int count = parse_chord(text, keys);
  if (!count) {
    return 0;
  }

  const SDL_Keycode modifier_keys[] = { SDLK_LALT, SDLK_LCTRL, SDLK_LSHIFT };
  const uint32_t modifier_bits[] = { MOD_ALT, MOD_CTRL, MOD_SHIFT };
  for (size_t i = 0; i < SDL_arraysize(modifier_keys); ++i) {
    if (modifiers & modifier_bits[i]) {
      SDL_Keycode key = modifier_keys[i];
      emulatorProcessKey(key, SDL_GetScancodeFromKey(key, NULL), true);
      held_keys[held_count++] = key;
    }
  }
  for (int i = 0; i < count; ++i) {
    emulatorProcessKey(keys[i], SDL_GetScancodeFromKey(keys[i], NULL), true);
    held_keys[held_count++] = keys[i];
  }
  release_at = SDL_GetTicks() + duration;
  return 1;
}

static int send_reply(void)
{
  size_t total = sizeof(response) + payload_size;
  const uint8_t* data = response;
  size_t end = sizeof(response);
  if (response_sent >= end && payload_size) {
    data = payload + response_sent - end;
    end = total;
  } else {
    data += response_sent;
  }

  int flags = 0;
#ifdef MSG_NOSIGNAL
  flags = MSG_NOSIGNAL;
#endif
  ssize_t sent = send(bridge_fd, data, end - response_sent, flags);
  if (sent <= 0) {
    return sent < 0 && retry_io();
  }
  response_sent += (size_t)sent;
  if (response_sent == total) {
    free(payload);
    payload = NULL;
    payload_size = 0;
    request_used = 0;
    response_sent = 0;
    replying = false;
  }
  return 1;
}

/* Runs on the SDL thread; all guest memory and key state stays single-threaded. */
int mcp_bridge_poll(void)
{
  if (bridge_fd < 0) {
    return 1;
  }

  if (quit_requested && !replying) {
    return 0;
  }

  if (held_count) {
    if (SDL_GetTicks() < release_at) {
      return 1;
    }
    release_held_keys();
    set_response(MCP_OK, 0);
  }

  if (replying) {
    return send_reply();
  }

  ssize_t received = recv(bridge_fd, request + request_used,
      sizeof(request) - request_used, 0);
  if (received <= 0) {
    return received < 0 && retry_io();
  }
  request_used += (size_t)received;
  if (request_used < sizeof(request)) {
    return 1;
  }

  uint32_t operation = get_word(request);
  uint32_t first = get_word(request + 4);
  uint32_t second = get_word(request + 8);
  if (operation == MCP_KEY) {
    request[sizeof(request) - 1] = 0;
    if (begin_key_press(first, second, (char*)request + 12)) {
      return 1;
    }
    set_response(MCP_INVALID, 0);
  } else if (operation == MCP_MEMORY) {
    size_t memory_size = emulatorMemorySize();
    if (first > memory_size || !second || second > 65536
        || second > memory_size - first) {
      set_response(MCP_INVALID, 0);
    } else {
      payload = malloc(second);
      if (!payload) {
        set_response(MCP_UNAVAILABLE, 0);
      } else {
        memcpy(payload, emulatorMemorySpace() + first, second);
        set_response(MCP_OK, second);
      }
    }
  } else if (operation == MCP_SCREENSHOT) {
    uint8_t* pixels = NULL;
    uint32_t width;
    uint32_t height;
    if (!emulatorCaptureScreen(&pixels, &width, &height)) {
      set_response(MCP_UNAVAILABLE, 0);
    } else {
      size_t pixel_size = (size_t)width * height * 4;
      payload = malloc(pixel_size + 8);
      if (!payload) {
        SDL_free(pixels);
        set_response(MCP_UNAVAILABLE, 0);
      } else {
        put_word(payload, width);
        put_word(payload + 4, height);
        memcpy(payload + 8, pixels, pixel_size);
        SDL_free(pixels);
        set_response(MCP_OK, (uint32_t)(pixel_size + 8));
      }
    }
  } else if (operation == MCP_QUIT) {
    quit_requested = true;
    set_response(MCP_OK, 0);
  } else {
    set_response(MCP_INVALID, 0);
  }
  return send_reply();
}
