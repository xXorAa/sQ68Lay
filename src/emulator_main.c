/*
 * Copyright (c) 2022 Graeme Gregory
 *
 * SPDX: GPL-2.0-only
 */

#include <SDL3/SDL_init.h>
#define SDL_MAIN_USE_CALLBACKS 1
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <stdio.h>

#include "emulator_events.h"
#include "emulator_mainloop.h"
#include "emulator_memory.h"
#include "emulator_options.h"
#ifdef SQ68LAY_SLIRP
#include "q68_net.h"
#endif
#include "emulator_screen.h"
#include "emulator_trace.h"
#ifdef SQ68LAY_MCP_BRIDGE
#include "mcp_bridge.h"
#endif
#ifdef SQ68LAY_GDB
#include "gdb_remote.h"
#endif

#if __EMSCRIPTEN__
#include <emscripten/emscripten.h>
#endif

SDL_AppResult SDL_AppInit(void** appstate, int argc, char* argv[])
{
  emulatorOptionParse(argc, argv);

  SDL_SetAppMetadata(EMU_STR " emulator for the Sinclair QL", "0.1",
      "https://github.com/xXorAa/sQ68Lay/");

  if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS | SDL_INIT_AUDIO)) {
    SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "SDL_Init Error: %s",
        SDL_GetError());
    return SDL_APP_FAILURE;
  }

  // set the framerate limit
  emulatorSetRefresh(false);

  // BUG: workaround https://github.com/libsdl-org/SDL/issues/12805
#if __EMSCRIPTEN__
  SDL_SetHint(SDL_HINT_RENDER_VSYNC, "1");
#endif

  if (emulatorInitMemory()) {
    return SDL_APP_FAILURE;
  }
  emulatorInitScreen(1);

  emulatorTraceInit();

  *appstate = emulatorInitEmulation();
  if (!*appstate) {
    SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
        "Failed Emulation Init");
    return SDL_APP_FAILURE;
  }

#ifdef SQ68LAY_MCP_BRIDGE
  mcp_bridge_open();
#endif
#ifdef SQ68LAY_GDB
  if (gdb_remote_open(emulatorOptionInt("gdb-port"),
          emulatorOptionInt("gdb-wait")) != 0) {
    SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "Could not open GDB port");
    return SDL_APP_FAILURE;
  }
#endif

  return SDL_APP_CONTINUE;
}

SDL_AppResult SDL_AppIterate(void* appstate)
{
  (void)appstate;

#ifdef SQ68LAY_GDB
  gdb_remote_poll();
#endif

#ifdef SQ68LAY_MCP_BRIDGE
  if (!mcp_bridge_poll()) {
    return SDL_APP_SUCCESS;
  }
#endif

#ifdef SQ68LAY_SLIRP
  bool net_paused = false;
#ifdef SQ68LAY_GDB
  net_paused = gdb_remote_is_paused();
#endif
  q68_net_service(net_paused);
#endif

#ifdef SQ68LAY_GDB
  if (gdb_remote_is_paused()) {
    return SDL_APP_CONTINUE;
  }
#endif

  emulatorInteration(appstate);

  return SDL_APP_CONTINUE;
}

SDL_AppResult SDL_AppEvent(void* appstate, SDL_Event* event)
{
  (void)appstate;
  if (emulatorProcessEvents(event)) {
    return SDL_APP_CONTINUE;
  }
  return SDL_APP_SUCCESS;
}

void SDL_AppQuit(void* appstate, SDL_AppResult result)
{
  (void)appstate;
  (void)result;

#ifdef SQ68LAY_MCP_BRIDGE
  mcp_bridge_close();
#endif
#ifdef SQ68LAY_GDB
  gdb_remote_close();
#endif

#ifdef SQ68LAY_SLIRP
  q68_net_close();
#endif
  SDL_Quit();
}
