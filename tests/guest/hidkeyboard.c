// Compare the emulator's keyboard payload with the iOS IOKit serializer.
// This probe only constructs and parses events; it never dispatches them.
#include <CoreFoundation/CoreFoundation.h>
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>

typedef struct __IOHIDEvent *HidEvent;
typedef HidEvent (*CreateKey)(CFAllocatorRef, uint64_t, uint16_t, uint16_t, Boolean, uint32_t);
typedef HidEvent (*Parse)(CFAllocatorRef, const uint8_t *, CFIndex);
typedef CFDataRef (*Serialize)(CFAllocatorRef, HidEvent);
typedef CFIndex (*GetInteger)(HidEvent, uint32_t);
typedef uint32_t (*GetType)(HidEvent);

struct KeyData {
  uint32_t size, type, options;
  uint8_t depth, reserved[3];
  uint16_t usage_page, usage;
  uint32_t down, flags, press_count;
};
struct __attribute__((packed)) Message {
  uint64_t timestamp, sender;
  uint32_t options, attribute_length, event_count;
  struct KeyData key;
};
_Static_assert(sizeof(struct Message) == 60, "wire frame size changed");

static void dump(const char *label, const uint8_t *data, CFIndex len) {
  printf("%s (%ld):", label, len);
  for (CFIndex i = 0; i < len; ++i) printf(" %02x", data[i]);
  puts("");
}

int main(void) {
  void *lib = dlopen("/System/Library/Frameworks/IOKit.framework/IOKit", RTLD_LAZY | RTLD_LOCAL);
  if (!lib) { puts(dlerror()); return 1; }
  CreateKey create = (CreateKey)dlsym(lib, "IOHIDEventCreateKeyboardEvent");
  Parse parse = (Parse)dlsym(lib, "IOHIDEventCreateWithBytesInternal");
  Serialize serialize = (Serialize)dlsym(lib, "IOHIDEventCreateData");
  GetInteger get = (GetInteger)dlsym(lib, "IOHIDEventGetIntegerValue");
  GetType type = (GetType)dlsym(lib, "IOHIDEventGetType");
  if (!create || !parse || !serialize || !get || !type) { puts("required IOKit symbols missing"); return 1; }
  int ok = 1;
  for (unsigned down = 0; down <= 1; ++down) {
    const struct Message q = {
      .timestamp = 1234, .options = 1, .event_count = 1,
      .key = {.size = 32, .type = 3, .options = 1, .usage_page = 7, .usage = 4,
              .down = down, .press_count = 1},
    };
    HidEvent real = create(kCFAllocatorDefault, 1234, 7, 4, (Boolean)down, 1);
    CFDataRef bytes = real ? serialize(kCFAllocatorDefault, real) : NULL;
    if (!bytes) { puts("keyboard serializer did not return bytes"); return 1; }
    dump("IOKit", CFDataGetBytePtr(bytes), CFDataGetLength(bytes));
    dump("panel", (const uint8_t *)&q, sizeof q);
    HidEvent decoded = parse(kCFAllocatorDefault, (const uint8_t *)&q, sizeof q);
    if (decoded) {
      const unsigned t = type(decoded);
      const long page = get(decoded, 0x30000), usage = get(decoded, 0x30001), pressed = get(decoded, 0x30002);
      printf("panel parse: type=%u page=%ld usage=%ld down=%ld expected=%u\n", t, page, usage, pressed, down);
      ok &= t == 3 && page == 7 && usage == 4 && pressed == down;
      CFRelease(decoded);
    } else {
      puts("panel parse: rejected");
      ok = 0;
    }
    CFRelease(bytes);
    CFRelease(real);
  }
  if (ok) puts("done");
  return !ok;
}
