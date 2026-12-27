#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "emulator_options.h"
#include "emulator_trace.h"
#include "m68k.h"
#ifdef SQ68LAY_GDB
#include "gdb_remote.h"
#endif

int emu_hook_pc(unsigned int pc)
{
  (void)pc;
  emulatorTrace();
#ifdef SQ68LAY_GDB
  return gdb_remote_instruction_hook(pc);
#else
  return 0;
#endif
}
