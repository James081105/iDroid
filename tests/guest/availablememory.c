// Run this probe both as a plain guest executable and from a test .app
// directory. With a healthy host, the latter should get positive headroom.
#include <os/proc.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv) {
  if (argc != 2 || (strcmp(argv[1], "app") && strcmp(argv[1], "tool"))) {
    fputs("usage: availablememory app|tool\n", stderr);
    return 2;
  }
  size_t value = os_proc_available_memory();
  printf("mode=%s available_memory=%zu bytes\n", argv[1], value);
  if (!strcmp(argv[1], "tool") ? value != 0 : (!value || value > (UINT64_C(2) << 30))) return 1;
  puts("done");
  return 0;
}
