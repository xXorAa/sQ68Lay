#pragma once

#ifndef EMULATOR_MAINLOOP_H
#define EMULATOR_MAINLOOP_H

#include <SDL3/SDL.h>
#include <stdbool.h>
#include <stdint.h>

uint64_t cycles(void);
void* emulatorInitEmulation(void);
int emulatorInteration(void* state);

extern unsigned int extraCycles;
extern SDL_Semaphore* emulator50hz;

#endif /* EMULATOR_MAINLOOP_H */
