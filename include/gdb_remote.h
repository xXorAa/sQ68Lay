#pragma once
#include <stddef.h>

int gdb_rsp_dispatch(const char *request, char *reply, size_t reply_size);
int gdb_remote_open(int port, int wait_for_client);
void gdb_remote_poll(void);
void gdb_remote_close(void);
int gdb_remote_instruction_hook(unsigned int pc);
int gdb_remote_is_paused(void);
int gdb_remote_take_resume(void);
