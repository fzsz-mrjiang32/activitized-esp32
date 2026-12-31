// QEMU Xtensa 集成 harness：真实加载注入 .act.meta/.act.icon 的 v1/v2 ELF 并调用入口。
// 链接生产 src/elf_loader.cpp 与 src/act_meta.cpp；元数据在映射前与卸载后独立校验。
#include <stddef.h>
#include <stdint.h>
#include "elf_loader.h"
#include "act_meta.h"
#include "embedded_pkgs.h"

extern "C" {
int32_t act_sys_write(uint32_t fd, const void* buf, uint32_t len);
int32_t act_sys_exit(int32_t code);
int32_t act_sys_brk(uint32_t addr);
int32_t act_sys_mprotect(uint32_t addr, uint32_t len, uint32_t prot);
int harness_main(int argc, const char** argv);
}

extern "C" void* memcpy(void* dst, const void* src, size_t n) {
  uint8_t* d = static_cast<uint8_t*>(dst);
  const uint8_t* s = static_cast<const uint8_t*>(src);
  for (size_t i = 0; i < n; ++i) d[i] = s[i];
  return dst;
}
extern "C" void* memset(void* dst, int c, size_t n) {
  uint8_t* d = static_cast<uint8_t*>(dst);
  for (size_t i = 0; i < n; ++i) d[i] = (uint8_t)c;
  return dst;
}
extern "C" void* memmove(void* dst, const void* src, size_t n) {
  uint8_t* d = static_cast<uint8_t*>(dst);
  const uint8_t* s = static_cast<const uint8_t*>(src);
  if (d < s) {
    for (size_t i = 0; i < n; ++i) d[i] = s[i];
  } else if (d > s) {
    for (size_t i = n; i > 0; --i) d[i - 1u] = s[i - 1u];
  }
  return dst;
}
extern "C" int memcmp(const void* a, const void* b, size_t n) {
  const uint8_t* x = static_cast<const uint8_t*>(a);
  const uint8_t* y = static_cast<const uint8_t*>(b);
  for (size_t i = 0; i < n; ++i) {
    if (x[i] != y[i]) return (int)x[i] - (int)y[i];
  }
  return 0;
}
extern "C" size_t strlen(const char* s) {
  size_t n = 0;
  if (!s) return 0;
  while (s[n]) ++n;
  return n;
}

namespace {

using namespace actelf;

static constexpr uint32_t kSlotCount = 8u;
static constexpr uint32_t kSlotStride = 0x100000u;
static constexpr uint32_t kPage = 0x1000u;
static constexpr uint32_t kDataOff = kPage;

struct TrackSlot {
  uintptr_t region_base;
  void* block_base;
  uint32_t block_size;
  uint32_t data_pages;
  bool active;
};

static TrackSlot g_slots[kSlotCount];
static bool g_alloc_ready = false;
static int32_t g_live_blocks = 0;
static uint32_t g_alloc_calls = 0;
static uint32_t g_free_calls = 0;
static uint8_t g_log[1024];
static uint32_t g_log_len = 0;
static const uint8_t* g_cur_arg = nullptr;
static uint32_t g_cur_arg_len = 0;

void writeStr(const char* s) {
  uint32_t n = 0;
  while (s[n]) ++n;
  uint32_t off = 0;
  while (off < n) {
    int32_t r = act_sys_write(1u, s + off, n - off);
    if (r <= 0) return;
    off += (uint32_t)r;
  }
}

bool initAllocator() {
  if (g_alloc_ready) return true;
  int32_t cur = act_sys_brk(0u);
  if (cur <= 0) return false;
  uint32_t base = ((uint32_t)cur + kPage - 1u) & ~(kPage - 1u);
  uint32_t total = kSlotCount * kSlotStride;
  int32_t nb = act_sys_brk(base + total);
  if ((uint32_t)nb != base + total) return false;
  if (act_sys_mprotect(base, total, 0u) != 0) return false;
  for (uint32_t i = 0; i < kSlotCount; ++i) {
    g_slots[i].region_base = base + i * kSlotStride;
    g_slots[i].block_base = nullptr;
    g_slots[i].block_size = 0;
    g_slots[i].data_pages = 0;
    g_slots[i].active = false;
  }
  g_alloc_ready = true;
  return true;
}

TrackSlot* findSlot(void* p) {
  for (uint32_t i = 0; i < kSlotCount; ++i) {
    if (g_slots[i].active && g_slots[i].block_base == p) return &g_slots[i];
  }
  return nullptr;
}

void* hookAllocExec(void*, uint32_t size, uint32_t align) {
  if (!g_alloc_ready || size == 0 || align > 64u) return nullptr;
  uint32_t needed = (size + 128u + kPage - 1u) & ~(kPage - 1u);
  for (uint32_t i = 0; i < kSlotCount; ++i) {
    TrackSlot& s = g_slots[i];
    if (s.active) continue;
    uintptr_t dataStart = s.region_base + kDataOff;
    if (act_sys_mprotect((uint32_t)dataStart, needed, 7u) != 0) return nullptr;
    s.block_base = reinterpret_cast<void*>(dataStart + 64u);
    s.block_size = size;
    s.data_pages = needed;
    s.active = true;
    ++g_live_blocks;
    ++g_alloc_calls;
    return s.block_base;
  }
  return nullptr;
}

void hookFreeExec(void*, void* ptr, uint32_t size) {
  TrackSlot* s = findSlot(ptr);
  if (!s || s->block_size != size) {
    act_sys_exit(90);
  }
  uintptr_t dataStart = s->region_base + kDataOff;
  if (act_sys_mprotect((uint32_t)dataStart, s->data_pages, 0u) != 0) {
    act_sys_exit(91);
  }
  s->active = false;
  s->block_base = nullptr;
  s->block_size = 0;
  s->data_pages = 0;
  --g_live_blocks;
  ++g_free_calls;
}

bool hookPrepareExec(void*, void* base, uint32_t size) {
  if (!base || size == 0) return false;
  uintptr_t lo = reinterpret_cast<uintptr_t>(base) & ~(uintptr_t)(kPage - 1u);
  uintptr_t hi = (reinterpret_cast<uintptr_t>(base) + size + kPage - 1u) & ~(uintptr_t)(kPage - 1u);
  if (hi <= lo) return false;
  return act_sys_mprotect((uint32_t)lo, (uint32_t)(hi - lo), 7u) == 0;
}

uint32_t hookStackFree(void*) { return 65536u; }

void hostLogWrite(const uint8_t* data, uint32_t len) {
  if (!data || len == 0) return;
  uint32_t room = sizeof(g_log) - g_log_len;
  uint32_t n = len < room ? len : room;
  for (uint32_t i = 0; i < n; ++i) g_log[g_log_len + i] = data[i];
  g_log_len += n;
}

uint32_t hostMix(uint32_t a, uint32_t b) { return (a * 0x45d9f3bU) ^ (b + 0x9e3779b9U); }
const uint8_t* hostArgView(uint32_t* outLen) {
  if (outLen) *outLen = g_cur_arg_len;
  return g_cur_arg;
}

ActModuleApi g_api = {
  (uint32_t)sizeof(ActModuleApi),
  (uint32_t)ACT_MODULE_API_VERSION,
  hostLogWrite, hostMix, hostArgView,
};

ElfPlatformHooks g_hooks = {hookAllocExec, hookFreeExec, hookPrepareExec, hookStackFree, nullptr};

bool containsBytes(const uint8_t* hay, uint32_t hn, const char* needle) {
  uint32_t nn = 0;
  while (needle[nn]) ++nn;
  if (nn == 0 || hn < nn) return false;
  for (uint32_t i = 0; i <= hn - nn; ++i) {
    uint32_t j = 0;
    while (j < nn && hay[i + j] == (uint8_t)needle[j]) ++j;
    if (j == nn) return true;
  }
  return false;
}

bool runOnePkg(const char* label, const uint8_t* elf, uint32_t elfSize,
               const char* expId, const char* expVer, const char* expName, int32_t expRc) {
  // 1) 先解析内嵌元数据：注入节不阻碍机器码预检
  ActPkgMeta meta;
  uint8_t icon[ACT_ICON_BYTES];
  uint32_t flags = 0;
  ActMetaErr merr = ACT_META_ERR_OK;
  ActMetaStatus mst = actMetaParse(elf, elfSize, meta, icon, flags, merr);
  if (mst != ACT_META_OK || merr != ACT_META_ERR_OK || flags != 3u) {
    writeStr("META_PARSE_FAIL "); writeStr(label); writeStr("\n");
    return false;
  }
  auto strEq = [](const char* a, const char* b) -> bool {
    int i = 0;
    while (a[i] && a[i] == b[i]) ++i;
    return a[i] == b[i];
  };
  if (!strEq(meta.id, expId) || !strEq(meta.version, expVer) || !strEq(meta.name, expName)) {
    writeStr("META_FIELD_MISMATCH\n"); return false;
  }
  if (memcmp(icon, kExpectedIcon, ACT_ICON_BYTES) != 0) {
    writeStr("ICON_MEMCMP_MISMATCH\n"); return false;
  }

  ElfImageInfo info;
  if (elfInspect(elf, elfSize, nullptr, &info, nullptr) != ELF_OK) {
    writeStr("ELF_INSPECT_FAIL\n"); return false;
  }

  static const char kArg[] = "Z";
  for (int loop = 0; loop < 20; ++loop) {
    g_log_len = 0;
    g_cur_arg = reinterpret_cast<const uint8_t*>(kArg);
    g_cur_arg_len = 1u;
    ElfLoadedImage img;
    ElfErrorDetail detail;
    ElfError lerr = elfLoad(&g_hooks, nullptr, elf, elfSize, nullptr, 0u, &img, &detail);
    if (lerr != ELF_OK) { writeStr("ELF_LOAD_FAIL "); writeStr(detail.name); writeStr("\n"); return false; }

    int32_t rc = -12345;
    ElfError cerr = elfCallEntry(&img, &g_hooks, &g_api, kArg, 1u, &rc, &detail);
    elfUnload(&g_hooks, &img);
    elfUnload(&g_hooks, &img);  // 幂等释放
    g_cur_arg = nullptr;
    g_cur_arg_len = 0u;

    if (cerr != ELF_OK || rc != expRc) {
      writeStr("CALL_FAIL rc="); writeStr("mismatch\n"); return false;
    }
    if (!containsBytes(g_log, g_log_len, "run")) {
      writeStr("LOG_MARKER_MISSING\n"); return false;
    }
    if (g_live_blocks != 0) {
      writeStr("LEAK_LIVE_BLOCKS\n"); return false;
    }
  }
  return true;
}

}  // namespace

extern "C" int harness_main(int, const char**) {
  if (!initAllocator()) { writeStr("ALLOC_INIT_FAIL\n"); return 10; }
  bool ok1 = runOnePkg("v1", kPkgV1, kPkgV1Size, "hello_demo", "1.0.0", kExpectedNameV1, kExpectedRcV1);
  bool ok2 = runOnePkg("v2", kPkgV2, kPkgV2Size, "hello_demo", "2.0.0", kExpectedNameV2, kExpectedRcV2);
  if (!ok1 || !ok2 || g_live_blocks != 0 || g_alloc_calls != g_free_calls) {
    writeStr("QEMU_META_ELF_FAIL\n");
    return 20;
  }
  writeStr("QEMU_META_ELF_OK loops=40 live_blocks=0\n");
  return 0;
}
