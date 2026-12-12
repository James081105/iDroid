// SPDX-License-Identifier: GPL-3.0-or-later
// Look up guest dyld addresses with the exact UIKitCore version on the device.
#include <dlfcn.h>
#include <errno.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#import <objc/runtime.h>
#if __has_feature(ptrauth_calls)
#include <ptrauth.h>
#endif

struct frames {
  uintptr_t addr, nearest;
  const char *cls, *sel;
  int is_class;
};

static void consider(Class cls, const char *name, int is_class, struct frames *targets, size_t n) {
  if (!cls) return;
  unsigned count = 0;
  Method *methods = class_copyMethodList(cls, &count);
  for (unsigned i = 0; i < count; ++i) {
    IMP imp = method_getImplementation(methods[i]);
#if __has_feature(ptrauth_calls)
    imp = ptrauth_strip(imp, ptrauth_key_function_pointer);
#endif
    uintptr_t entry = (uintptr_t)imp;
    for (size_t j = 0; j < n; ++j) {
      if (!entry || entry > targets[j].addr || entry <= targets[j].nearest) continue;
      targets[j].nearest = entry;
      targets[j].cls = name;
      targets[j].sel = sel_getName(method_getName(methods[i]));
      targets[j].is_class = is_class;
    }
  }
  free(methods);
}

int main(int argc, char **argv) {
  static const char image[] = "/System/Library/PrivateFrameworks/UIKitCore.framework/UIKitCore";
  enum { kMaxAddresses = 48 };
  if (argc < 2 || argc > kMaxAddresses + 1) {
    fprintf(stderr, "usage: uikit-frames address ... (up to %d)\n", kMaxAddresses);
    return 2;
  }
  struct frames targets[kMaxAddresses] = {};
  for (int i = 1; i < argc; ++i) {
    errno = 0;
    char *end;
    unsigned long long a = strtoull(argv[i], &end, 16);
    if (errno || argv[i] == end || *end || !a || a > UINTPTR_MAX) return 2;
    targets[i - 1].addr = (uintptr_t)a;
  }
  if (!dlopen(image, RTLD_LAZY | RTLD_LOCAL)) {
    fprintf(stderr, "UIKitCore could not be loaded: %s\n", dlerror());
    return 1;
  }
  unsigned count = 0;
  const char **classes = objc_copyClassNamesForImage(image, &count);
  if (!count) {
    fprintf(stderr, "No UIKitCore class metadata\n");
    free(classes);
    return 1;
  }
  printf("UIKitCore classes=%u; nearest lower IMP is not a function-boundary guarantee\n", count);
  for (unsigned i = 0; i < count; ++i) {
    Class cls = objc_lookUpClass(classes[i]);
    if (!cls) continue;
    consider(cls, classes[i], 0, targets, argc - 1);
    consider(object_getClass(cls), classes[i], 1, targets, argc - 1);
  }
  for (int i = 0; i < argc - 1; ++i) {
    struct frames *t = &targets[i];
    Dl_info d = {};
    if (!dladdr((void *)t->addr, &d) || !d.dli_fname) {
      printf("0x%" PRIxPTR " outside a loaded image\n", t->addr);
      continue;
    }
    printf("0x%" PRIxPTR " %s", t->addr, d.dli_fname);
    if (d.dli_sname && d.dli_saddr)
      printf(" %s+0x%" PRIxPTR, d.dli_sname, t->addr - (uintptr_t)d.dli_saddr);
    if (t->nearest && !strcmp(d.dli_fname, image) && d.dli_fbase && t->nearest >= (uintptr_t)d.dli_fbase &&
        t->addr - t->nearest < 4096)
      printf(" nearest %c[%s %s]+0x%" PRIxPTR, t->is_class ? '+' : '-', t->cls, t->sel,
             t->addr - t->nearest);
    putchar('\n');
  }
  free(classes);
  puts("done");
  return 0;
}
