#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdio.h>
#include <time.h>
#include <stdlib.h>
typedef int (*present_fn)(void *);
int SDL_RenderPresent(void *renderer) {
  static present_fn real_present;
  if (!real_present) real_present = (present_fn)dlsym(RTLD_NEXT, "SDL_RenderPresent");
  const char *path = getenv("SQ68LAY_RENDER_PROBE");
  if (path) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    FILE *f = fopen(path, "a");
    if (f) { fprintf(f, "%ld.%09ld\n", ts.tv_sec, ts.tv_nsec); fclose(f); }
  }
  return real_present(renderer);
}