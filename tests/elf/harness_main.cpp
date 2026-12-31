/* QEMU Xtensa linux-user 测试 harness：与固件共用 src/elf_loader.cpp 核心。 */
#include <stddef.h>
#include <stdint.h>
#include "act_module_api.h"
#include "elf_loader.h"
#include "cases_blob.h"

extern "C" {
int32_t act_sys_write(uint32_t fd, const void* buf, uint32_t len);
int32_t act_sys_exit(int32_t code);
int32_t act_sys_brk(uint32_t addr);
int32_t act_sys_mprotect(uint32_t addr, uint32_t len, uint32_t prot);
int harness_main(int argc, const char** argv);
}

/* freestanding 内存函数：提供 GCC 代码生成可能引用的符号，避免链接 newlib。 */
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

static constexpr uint32_t kSlotCount = 16u;
static constexpr uint32_t kSlotStride = 0x100000u; /* 每槽 1MB 虚拟区间 */
static constexpr uint32_t kPage = 0x1000u;
static constexpr uint32_t kDataOff = kPage;
static constexpr uint32_t kDataWindow = kSlotStride - 2u * kPage;
static constexpr uint8_t kCanaryByte = 0xA5u;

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
static bool g_canary_ok = true;
static bool g_alloc_error = false;

static uint8_t g_log[1024];
static uint32_t g_log_len = 0;
static bool g_log_overflow = false;
static const char* g_cur_arg = nullptr;
static uint32_t g_cur_arg_len = 0;
static uint32_t g_host_counter_words[2] = {41u, 99u};
static ElfExportSymbol g_exports[1];
static bool g_force_low_stack = false;

static void write_all(const char* s, uint32_t n) {
  uint32_t done = 0;
  while (done < n) {
    int32_t r = act_sys_write(1u, s + done, n - done);
    if (r <= 0) return;
    done += (uint32_t)r;
  }
}

static void write_str(const char* s) {
  if (s) write_all(s, (uint32_t)strlen(s));
}

/* QEMU 8.2 xtensa linux-user 未实现 muluh，十进制转换避免常数除法魔数。 */
static uint32_t divmod10(uint32_t v, uint32_t* rem_out) {
  uint32_t rem = 0;
  uint32_t q = 0;
  for (int i = 0; i < 32; ++i) {
    rem = (rem << 1) | (v >> 31);
    v <<= 1;
    q <<= 1;
    if (rem >= 10u) {
      rem -= 10u;
      q |= 1u;
    }
  }
  *rem_out = rem;
  return q;
}

static void write_u32(uint32_t v) {
  char buf[12];
  uint32_t pos = 12;
  do {
    uint32_t rem = 0;
    v = divmod10(v, &rem);
    buf[--pos] = (char)('0' + rem);
  } while (v != 0);
  write_all(buf + pos, 12u - pos);
}

static void write_i32(int32_t v) {
  if (v < 0) {
    write_str("-");
    uint32_t u = (uint32_t)(-(v + 1)) + 1u;
    write_u32(u);
  } else {
    write_u32((uint32_t)v);
  }
}

static void write_hex(uint32_t v) {
  static const char kHex[] = "0123456789abcdef";
  char buf[10];
  buf[0] = '0';
  buf[1] = 'x';
  for (int i = 0; i < 8; ++i) {
    buf[2 + i] = kHex[(v >> (28 - i * 4)) & 0x0fu];
  }
  write_all(buf, 10);
}

static bool streq(const char* a, const char* b) {
  if (!a || !b) return false;
  while (*a && *b) {
    if (*a != *b) return false;
    ++a;
    ++b;
  }
  return *a == *b;
}

static bool init_allocator() {
  if (g_alloc_ready) return true;
  int32_t cur = act_sys_brk(0u);
  if (cur <= 0) return false;
  uint32_t base = ((uint32_t)cur + kPage - 1u) & ~(kPage - 1u);
  uint32_t total = kSlotCount * kSlotStride;
  int32_t nb = act_sys_brk(base + total);
  if ((uint32_t)nb != base + total) return false;
  /* 整片先设为 PROT_NONE；每次 alloc 仅把数据页恢复为 RWX，guard 恒为 PROT_NONE。 */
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

static TrackSlot* find_slot_by_base(void* p) {
  for (uint32_t i = 0; i < kSlotCount; ++i) {
    if (g_slots[i].active && g_slots[i].block_base == p) return &g_slots[i];
  }
  return nullptr;
}

static bool redzone_intact(const TrackSlot* s) {
  const uint8_t* b = static_cast<const uint8_t*>(s->block_base);
  for (uint32_t i = 1; i <= 64u; ++i) {
    if (b[-(int32_t)i] != kCanaryByte) return false;
  }
  for (uint32_t i = 0; i < 64u; ++i) {
    if (b[s->block_size + i] != kCanaryByte) return false;
  }
  return true;
}

static void* hook_alloc_exec(void* ctx, uint32_t size, uint32_t align) {
  (void)ctx;
  if (!g_alloc_ready || size == 0 || align > 64u) return nullptr;
  uint32_t needed = (size + 128u + kPage - 1u) & ~(kPage - 1u);
  if (needed > kDataWindow) return nullptr;
  for (uint32_t i = 0; i < kSlotCount; ++i) {
    TrackSlot& s = g_slots[i];
    if (s.active) continue;
    uintptr_t data_start = s.region_base + kDataOff;
    if (act_sys_mprotect((uint32_t)data_start, needed, 7u) != 0) return nullptr;
    s.block_base = reinterpret_cast<void*>(data_start + 64u);
    s.block_size = size;
    s.data_pages = needed;
    s.active = true;
    uint8_t* b = static_cast<uint8_t*>(s.block_base);
    for (uint32_t k = 0; k < 64u; ++k) {
      b[-(int32_t)(64u - k)] = kCanaryByte;
      b[size + k] = kCanaryByte;
    }
    ++g_live_blocks;
    ++g_alloc_calls;
    return s.block_base;
  }
  return nullptr;
}

static void hook_free_exec(void* ctx, void* ptr, uint32_t size) {
  (void)ctx;
  TrackSlot* s = find_slot_by_base(ptr);
  if (!s) {
    g_alloc_error = true;
    return;
  }
  if (!redzone_intact(s) || s->block_size != size) g_canary_ok = false;
  uintptr_t data_start = s->region_base + kDataOff;
  if (act_sys_mprotect((uint32_t)data_start, s->data_pages, 0u) != 0) {
    g_alloc_error = true;
  }
  s->active = false;
  s->block_base = nullptr;
  s->block_size = 0;
  s->data_pages = 0;
  --g_live_blocks;
  ++g_free_calls;
}

static bool hook_prepare_exec(void* ctx, void* base, uint32_t size) {
  (void)ctx;
  if (!base || size == 0) return false;
  uintptr_t lo = reinterpret_cast<uintptr_t>(base) & ~(uintptr_t)(kPage - 1u);
  uintptr_t hi = (reinterpret_cast<uintptr_t>(base) + size + kPage - 1u) &
                 ~(uintptr_t)(kPage - 1u);
  if (hi <= lo) return false;
  return act_sys_mprotect((uint32_t)lo, (uint32_t)(hi - lo), 7u) == 0;
}

static uint32_t hook_stack_free(void* ctx) {
  (void)ctx;
  if (g_force_low_stack) return 512u;
  return 65536u; /* Linux 主栈默认数 MB，保守报告 64KB 可用水位 */
}

static void host_log_write(const uint8_t* data, uint32_t len) {
  if (len > 0u && !data) return;
  uint32_t room = sizeof(g_log) - g_log_len;
  uint32_t n = len < room ? len : room;
  for (uint32_t i = 0; i < n; ++i) g_log[g_log_len + i] = data[i];
  g_log_len += n;
  if (n < len) g_log_overflow = true;
}

static uint32_t host_mix(uint32_t a, uint32_t b) {
  return (a * 0x45d9f3bU) ^ (b + 0x9e3779b9U);
}

static const uint8_t* host_arg_view(uint32_t* out_len) {
  if (out_len) *out_len = g_cur_arg_len;
  return reinterpret_cast<const uint8_t*>(g_cur_arg);
}

static ActModuleApi g_api = {
  (uint32_t)sizeof(ActModuleApi),
  (uint32_t)ACT_MODULE_API_VERSION,
  host_log_write,
  host_mix,
  host_arg_view,
};

static ElfPlatformHooks g_hooks = {
  hook_alloc_exec,
  hook_free_exec,
  hook_prepare_exec,
  hook_stack_free,
  nullptr,
};

struct Counters {
  uint32_t alloc_calls;
  uint32_t free_calls;
  int32_t live;
};

static Counters counters_now() {
  Counters c = {g_alloc_calls, g_free_calls, g_live_blocks};
  return c;
}

static bool counters_clean(const Counters& before) {
  return g_live_blocks == before.live &&
         g_alloc_calls - before.alloc_calls == g_free_calls - before.free_calls &&
         g_canary_ok && !g_alloc_error;
}

static void emit_log_line(const char* case_name) {
  static const char kHex[] = "0123456789abcdef";
  static char line[1100];
  uint32_t pos = 0;
  const char* prefix = "LOG_HEX case=";
  while (prefix[pos]) { line[pos] = prefix[pos]; ++pos; }
  for (uint32_t i = 0; case_name[i] && pos < 900; ++i) line[pos++] = case_name[i];
  const char* mid = " len=";
  for (uint32_t i = 0; mid[i]; ++i) line[pos++] = mid[i];
  uint32_t v = g_log_len;
  char num[12];
  uint32_t np = 12;
  do {
    uint32_t rem = 0;
    v = divmod10(v, &rem);
    num[--np] = (char)('0' + rem);
  } while (v);
  while (np < 12) line[pos++] = num[np++];
  line[pos++] = ' ';
  line[pos++] = 'h'; line[pos++] = 'e'; line[pos++] = 'x'; line[pos++] = '=';
  for (uint32_t i = 0; i < g_log_len && pos + 3 < sizeof(line); ++i) {
    line[pos++] = kHex[(g_log[i] >> 4) & 0x0f];
    line[pos++] = kHex[g_log[i] & 0x0f];
  }
  line[pos++] = '\n';
  write_all(line, pos);
}

static void write_safe_token(const char* s) {
  if (!s || !s[0]) {
    write_str("-");
    return;
  }
  char buf[64];
  uint32_t n = 0;
  while (s[n] && n < 63u) {
    char c = s[n];
    if (c >= 32 && c <= 126 && c != ' ' && c != '=') buf[n] = c;
    else buf[n] = '_';
    ++n;
  }
  buf[n] = 0;
  write_str(buf);
}

static void emit_result(const char* name, const char* outcome, ElfError err,
                        int32_t rc, const ElfErrorDetail& d,
                        bool entry_called, bool ok_internal) {
  write_str("RESULT case=");
  write_str(name);
  write_str(" outcome=");
  write_str(outcome);
  write_str(" err=");
  write_i32((int32_t)err);
  write_str(" err_name=");
  write_str(elfErrorName(err));
  write_str(" rc=");
  write_i32(rc);
  write_str(" aux=");
  write_u32(d.aux);
  write_str(" detail=");
  write_safe_token(d.name);
  write_str(" live=");
  write_i32(g_live_blocks);
  write_str(" canary=");
  write_u32(g_canary_ok ? 1u : 0u);
  write_str(" entry_called=");
  write_u32(entry_called ? 1u : 0u);
  write_str("\n");
  if (ok_internal) {
    write_str("CASE_OK ");
    write_str(name);
    write_str("\n");
  }
}

static void emit_elf_info(const char* name, const EmbeddedCase& c, uint32_t span_lo,
                          uintptr_t exec_lo, uintptr_t exec_hi, uintptr_t entry,
                          uintptr_t bias, uint32_t block_size) {
  uint16_t etype = (uint16_t)(c.data[16] | ((uint16_t)c.data[17] << 8));
  uint16_t mach = (uint16_t)(c.data[18] | ((uint16_t)c.data[19] << 8));
  write_str("ELF_INFO case=");
  write_str(name);
  write_str(" sha256=");
  write_str(c.sha256);
  write_str(" etype=");
  write_u32(etype);
  write_str(" machine=");
  write_u32(mach);
  write_str(" span_lo=");
  write_hex(span_lo);
  write_str(" exec_lo=");
  write_hex((uint32_t)exec_lo);
  write_str(" exec_hi=");
  write_hex((uint32_t)exec_hi);
  write_str(" entry=");
  write_hex((uint32_t)entry);
  write_str(" load_bias=");
  write_hex((uint32_t)bias);
  write_str(" blocksz=");
  write_u32(block_size);
  write_str("\n");
}

static void make_case_limits(const EmbeddedCase& c, ElfLimits* lim) {
  actelf::elfDefaultLimits(lim);
  switch (c.limit_mode) {
    case 1: lim->max_file_bytes = c.limit_arg; break;
    case 2: lim->max_load_segments = (uint8_t)c.limit_arg; break;
    case 3: lim->max_image_bytes = c.limit_arg; break;
    default: break;
  }
}

static int run_positive(const EmbeddedCase& c) {
  static const char kArg[] = "arg42";
  ElfLimits lim;
  make_case_limits(c, &lim);
  ElfErrorDetail detail;
  actelf::elfClearDetail(&detail);
  actelf::ElfImageInfo info;
  ElfError ierr = actelf::elfInspect(c.data, c.size, &lim, &info, &detail);
  if (ierr != actelf::ELF_OK) {
    emit_result(c.name, "inspect_failed", ierr, 0, detail, false, false);
    return 61;
  }

  volatile uint32_t guard[16];
  for (int i = 0; i < 16; ++i) guard[i] = 0x51c3a5u ^ (uint32_t)i;
  Counters before = counters_now();
  g_log_len = 0;
  g_log_overflow = false;
  g_cur_arg = kArg;
  g_cur_arg_len = (uint32_t)(sizeof(kArg) - 1u);

  if (c.mode == 2u) {
    actelf::ElfRunResult rr;
    ElfError err = actelf::elfRun(&g_hooks, &lim, c.data, c.size,
                                  g_exports, 1u, &g_api, kArg, g_cur_arg_len,
                                  &rr, &detail);
    g_cur_arg = nullptr;
    g_cur_arg_len = 0;
    bool all_g = true;
    for (int i = 0; i < 16; ++i) {
      if (guard[i] != (0x51c3a5u ^ (uint32_t)i)) all_g = false;
    }
    bool ok = (err == actelf::ELF_OK && rr.error == actelf::ELF_OK &&
               rr.exit_code == c.expected_rc && rr.entry_called &&
               counters_clean(before) && all_g && !g_log_overflow);
    emit_elf_info(c.name, c, 0, rr.exec_lo, rr.exec_hi, rr.entry_addr, 0, rr.block_size);
    emit_log_line(c.name);
    emit_result(c.name, err == actelf::ELF_OK ? "ran" : "call_failed", err,
                rr.exit_code, detail, rr.entry_called, ok);
    return ok ? 0 : 62;
  }

  int rounds = (c.mode == 1u) ? 2 : 1;
  int32_t rcs[2] = {0, 0};
  bool load_ok = true, call_ok = true;
  uintptr_t exec_lo = 0, exec_hi = 0, entry = 0, bias = 0;
  uint32_t block_sz = 0, span_lo = 0;
  ElfError last_err = actelf::ELF_OK;

  for (int r = 0; r < rounds; ++r) {
    actelf::ElfLoadedImage img;
    ElfError err = actelf::elfLoad(&g_hooks, &lim, c.data, c.size,
                                   g_exports, 1u, &img, &detail);
    if (err != actelf::ELF_OK) {
      load_ok = false;
      last_err = err;
      break;
    }
    if (r == 0) {
      exec_lo = img.exec_lo;
      exec_hi = img.exec_hi;
      entry = img.entry_addr;
      bias = img.load_bias;
      block_sz = img.block_size;
      span_lo = img.span_lo_vaddr;
      emit_elf_info(c.name, c, span_lo, exec_lo, exec_hi, entry, bias, block_sz);
    }
    int32_t rc = 0;
    ElfError cerr = actelf::elfCallEntry(&img, &g_hooks, &g_api, kArg,
                                         g_cur_arg_len, &rc, &detail);
    if (cerr != actelf::ELF_OK) {
      call_ok = false;
      last_err = cerr;
    }
    rcs[r] = rc;
    actelf::elfUnload(&g_hooks, &img);
    actelf::elfUnload(&g_hooks, &img); /* 第二次幂等调用验证不会重复释放 */
  }

  g_cur_arg = nullptr;
  g_cur_arg_len = 0;
  bool all_g = true;
  for (int i = 0; i < 16; ++i) {
    if (guard[i] != (0x51c3a5u ^ (uint32_t)i)) all_g = false;
  }
  bool ok = load_ok && call_ok && all_g && counters_clean(before) &&
            !g_log_overflow && rcs[0] == c.expected_rc;
  if (rounds == 2) {
    ok = ok && rcs[1] == c.expected_rc;
    write_str("REPEAT_OK first_rc=");
    write_i32(rcs[0]);
    write_str(" second_rc=");
    write_i32(rcs[1]);
    write_str("\n");
  }
  emit_log_line(c.name);
  emit_result(c.name, ok ? "ran" : (load_ok ? "mismatch" : "load_failed"),
              load_ok && call_ok ? actelf::ELF_OK : last_err,
              rcs[0], detail, load_ok && call_ok, ok);
  return ok ? 0 : 63;
}

static int run_negative(const EmbeddedCase& c) {
  ElfLimits lim;
  make_case_limits(c, &lim);
  ElfErrorDetail detail;
  actelf::elfClearDetail(&detail);
  Counters before = counters_now();
  actelf::ElfLoadedImage img;
  ElfError err = actelf::elfLoad(&g_hooks, &lim, c.data, c.size,
                                 g_exports, 1u, &img, &detail);
  if (err != actelf::ELF_OK) {
    actelf::elfUnload(&g_hooks, &img);
    bool ok = (err == c.expected_err) && counters_clean(before) &&
              g_live_blocks == 0;
    emit_result(c.name, "reject", err, 0, detail, false, ok);
    return ok ? 0 : 64;
  }
  actelf::elfUnload(&g_hooks, &img);
  emit_result(c.name, "ran_unexpected", actelf::ELF_OK, 0, detail, false, false);
  return 90;
}

static int run_call_reject(const EmbeddedCase& c) {
  ElfErrorDetail detail;
  actelf::elfClearDetail(&detail);
  Counters before = counters_now();
  actelf::ElfLoadedImage img;
  ElfError err = actelf::elfLoad(&g_hooks, nullptr, c.data, c.size,
                                 g_exports, 1u, &img, &detail);
  if (err != actelf::ELF_OK) {
    emit_result(c.name, "load_failed", err, 0, detail, false, false);
    return 67;
  }
  if (c.mode == 6u) g_force_low_stack = true;
  ActModuleApi bad_api = g_api;
  const ActModuleApi* api_ptr = &g_api;
  if (c.mode == 7u) {
    bad_api.abi_version = 0u;
    api_ptr = &bad_api;
  }
  int32_t rc = -999;
  ElfError cerr = actelf::elfCallEntry(&img, &g_hooks, api_ptr, nullptr, 0u,
                                       &rc, &detail);
  g_force_low_stack = false;
  actelf::elfUnload(&g_hooks, &img);
  bool ok = (cerr == c.expected_err) && counters_clean(before) && g_live_blocks == 0;
  emit_result(c.name, cerr == c.expected_err ? "reject" : "call_mismatch",
              cerr, rc, detail, false, ok);
  return ok ? 0 : 68;
}

static int run_self_error_text(const EmbeddedCase& c) {
  bool ok = true;
  for (int i = 0; i <= 39; ++i) {
    const char* n = actelf::elfErrorName((actelf::ElfError)i);
    const char* t = actelf::elfErrorText((actelf::ElfError)i);
    if (!n || !n[0] || !t || !t[0]) ok = false;
    for (int j = i + 1; j <= 39; ++j) {
      if (streq(n, actelf::elfErrorName((actelf::ElfError)j))) ok = false;
    }
  }
  ElfErrorDetail d;
  actelf::elfClearDetail(&d);
  write_str("SELF_INFO err_names_checked=40\n");
  emit_result(c.name, ok ? "ran" : "self_failed", actelf::ELF_OK, 0, d, false, ok);
  return ok ? 0 : 65;
}

/* 简单确定性强伪随机数（避免 % 触发不支持的 muluh）。 */
static uint32_t fuzz_next(uint32_t* state) {
  uint32_t x = *state;
  x ^= x << 13;
  x ^= x >> 17;
  x ^= x << 5;
  *state = x;
  return x;
}

static uint32_t mod_u32(uint32_t v, uint32_t m) {
  if (m == 0) return 0;
  uint32_t rem = 0;
  for (int i = 0; i < 32; ++i) {
    rem = (rem << 1) | (v >> 31);
    v <<= 1;
    if (rem >= m) rem -= m;
  }
  return rem;
}

/* 仅测试解析/加载/卸载路径，绝不把随机变异后的机器码跳进去执行。 */
static int run_fuzz(const EmbeddedCase& c) {
  static uint8_t buf[16384];
  const uint32_t cap = sizeof(buf);
  const uint32_t base_n = c.size < cap ? c.size : cap;
  uint32_t seed = 0xC0FFEE11u;
  ElfLimits lim;
  elfDefaultLimits(&lim);
  Counters before = counters_now();
  uint32_t rejected = 0, loaded_ok = 0;

  for (uint32_t round = 0; round < 103u; ++round) {
    uint32_t n = 0;
    if (round == 0u) {
      n = 0;  // 空文件
    } else if (round == 1u || round == 2u) {
      n = (round == 1u) ? 52u : 2048u;
      for (uint32_t i = 0; i < n; ++i) buf[i] = 0xffu;
    } else {
      uint32_t rnd = fuzz_next(&seed);
      if ((round & 3u) == 0u) {
        n = mod_u32(rnd, 96u);  // 极短/截断输入
      } else if ((round & 3u) == 1u) {
        uint32_t lo = base_n > 64u ? base_n - 64u : 1u;
        n = lo + mod_u32(rnd, 193u);  // 基础大小附近
      } else {
        n = 1u + mod_u32(rnd, base_n + 1024u);
      }
      if (n > cap) n = cap;
      for (uint32_t i = 0; i < n; ++i) {
        buf[i] = i < base_n ? c.data[i] : static_cast<uint8_t>(fuzz_next(&seed));
      }
      uint32_t edits = 1u + mod_u32(fuzz_next(&seed), 12u);
      for (uint32_t e = 0; e < edits && n > 0; ++e) {
        uint32_t r = fuzz_next(&seed);
        uint32_t off = ((round & 1u) == 0u && n > 256u)
                           ? mod_u32(r, 256u)
                           : mod_u32(r, n);
        if (off >= n) off = n - 1u;
        uint32_t kind = (fuzz_next(&seed) >> 29) & 3u;
        if (kind == 0u) {
          buf[off] ^= 0xffu;
        } else if (kind == 1u) {
          buf[off] = 0u;
        } else if (off + 4u <= n) {
          uint32_t v = fuzz_next(&seed);
          for (uint32_t b = 0; b < 4u; ++b) buf[off + b] = (uint8_t)(v >> (8u * b));
        } else {
          buf[off] = 0xffu;
        }
      }
    }

    ElfErrorDetail d1, d2;
    elfClearDetail(&d1);
    elfClearDetail(&d2);
    ElfImageInfo info;
    ElfError ierr = elfInspect(buf, n, &lim, &info, &d1);
    ElfLoadedImage img;
    ElfError lerr = elfLoad(&g_hooks, &lim, buf, n, g_exports, 1u, &img, &d2);
    bool clean = true;
    if (ierr < ELF_OK || ierr > ELF_ERR_ENTRY_RANGE || d1.code != ierr) clean = false;
    if (lerr < ELF_OK || lerr > ELF_ERR_PREPARE_EXEC || d2.code != lerr) clean = false;
    if (lerr != ELF_OK && (img.loaded || img.block_base != nullptr)) clean = false;
    elfUnload(&g_hooks, &img);
    elfUnload(&g_hooks, &img);
    if (!counters_clean(before) || g_live_blocks != 0) clean = false;
    if (ierr != ELF_OK) ++rejected;
    if (lerr == ELF_OK) ++loaded_ok;
    if (!clean) {
      write_str("FUZZ_FAIL round=");
      write_u32(round);
      write_str(" size=");
      write_u32(n);
      write_str(" ierr=");
      write_i32((int32_t)ierr);
      write_str(" lerr=");
      write_i32((int32_t)lerr);
      write_str(" live=");
      write_i32(g_live_blocks);
      write_str("\n");
      emit_result(c.name, "fuzz_failed", lerr, (int32_t)round, d2, false, false);
      return 71;
    }
  }
  write_str("FUZZ_OK rounds=103 rejected=");
  write_u32(rejected);
  write_str(" loaded_ok=");
  write_u32(loaded_ok);
  write_str("\n");
  ElfErrorDetail d;
  elfClearDetail(&d);
  emit_result(c.name, "ran", ELF_OK, 103, d, false, true);
  return 0;
}

static int run_self_guard_check(const EmbeddedCase& c) {
  Counters before = counters_now();
  bool ok = init_allocator();
  void* p = hook_alloc_exec(nullptr, 4096u, 64u);
  ok = ok && p != nullptr;
  if (p) {
    uint8_t* b = static_cast<uint8_t*>(p);
    b[0] = 1u;
    b[4095] = 2u;
    hook_free_exec(nullptr, p, 4096u);
  }
  ok = ok && counters_clean(before) && g_live_blocks == 0;
  ElfErrorDetail d;
  actelf::elfClearDetail(&d);
  write_str("SELF_INFO guard_prot_none_configured=1\n");
  emit_result(c.name, ok ? "ran" : "guard_failed", actelf::ELF_OK, 0, d, false, ok);
  return ok ? 0 : 66;
}

static int run_custom_limits(const EmbeddedCase& c) {
  static const char kArg[] = "arg42";
  const uint32_t kArgLen = (uint32_t)(sizeof(kArg) - 1u);
  Counters before = counters_now();
  ElfErrorDetail detail;
  actelf::elfClearDetail(&detail);
  actelf::ElfLoadedImage img;
  ElfError load_err = actelf::elfLoad(&g_hooks, nullptr, c.data, c.size,
                                       g_exports, 1u, &img, &detail);
  if (load_err != actelf::ELF_OK) {
    emit_result(c.name, "load_failed", load_err, 0, detail, false, false);
    return 91;
  }

  ElfLimits lim;
  actelf::elfDefaultLimits(&lim);
  lim.min_stack_free_bytes = 70000u;  // 高于 harness 报告的 65536B 可用栈
  int32_t rc = -1;
  ElfError e_stack = actelf::elfCallEntry(&img, &g_hooks, &g_api, kArg, kArgLen,
                                           &rc, &detail, &lim);

  actelf::elfDefaultLimits(&lim);
  lim.max_arg_bytes = 2u;  // 严格于默认 4096B
  ElfError e_arg = actelf::elfCallEntry(&img, &g_hooks, &g_api, kArg, kArgLen,
                                         &rc, &detail, &lim);
  actelf::elfUnload(&g_hooks, &img);

  actelf::ElfRunResult rr;
  ElfError e_run = actelf::elfRun(&g_hooks, &lim, c.data, c.size, g_exports, 1u,
                                  &g_api, kArg, kArgLen, &rr, &detail);
  bool ok = (e_stack == actelf::ELF_ERR_STACK_BUDGET &&
             e_arg == actelf::ELF_ERR_ARG &&
             e_run == actelf::ELF_ERR_ARG && rr.error == actelf::ELF_ERR_ARG &&
             !rr.entry_called && counters_clean(before) && g_live_blocks == 0);
  if (ok) {
    write_str("LIMITS_INFO stack_custom=1 arg_custom=1 run_forward=1\n");
  }
  emit_result(c.name, ok ? "ran" : "limits_not_enforced", actelf::ELF_OK, 0,
              detail, false, ok);
  return ok ? 0 : 92;
}

/* elfFindSymbol 正反例：入口函数按名命中且地址等于 entry_addr；
 * 数据符号（STT_OBJECT）与未定义名字必须被过滤返回 nullptr。 */
static int run_findsym(const EmbeddedCase& c) {
  ElfErrorDetail detail;
  actelf::elfClearDetail(&detail);
  Counters before = counters_now();
  actelf::ElfLoadedImage img;
  ElfError err = actelf::elfLoad(&g_hooks, nullptr, c.data, c.size,
                                 g_exports, 1u, &img, &detail);
  if (err != actelf::ELF_OK) {
    emit_result(c.name, "load_failed", err, 0, detail, false, false);
    return 93;
  }
  bool ok = true;
  void* fn = actelf::elfFindSymbol(&img, "act_module_entry");
  uintptr_t entry_saved = img.entry_addr;
  if (!fn || (uintptr_t)fn != entry_saved) ok = false;

  void* data_sym = actelf::elfFindSymbol(&img, "g_findsym_probe_data");
  if (data_sym != nullptr) ok = false;   /* STT_OBJECT 必须被类型过滤拒绝 */

  void* missing = actelf::elfFindSymbol(&img, "no_such_symbol_qq");
  if (missing != nullptr) ok = false;

  if (actelf::elfFindSymbol(nullptr, "act_module_entry") != nullptr) ok = false;
  if (actelf::elfFindSymbol(&img, nullptr) != nullptr) ok = false;
  actelf::elfUnload(&g_hooks, &img);

  if (!counters_clean(before) || g_live_blocks != 0) ok = false;
  write_str("FINDSYM_OK entry_match=");
  write_u32(fn && (uintptr_t)fn == entry_saved ? 1u : 0u);
  write_str(" data_rejected=");
  write_u32(data_sym == nullptr ? 1u : 0u);
  write_str(" missing_null=");
  write_u32(missing == nullptr ? 1u : 0u);
  write_str(" live=");
  write_i32(g_live_blocks);
  write_str("\n");
  emit_result(c.name, ok ? "ran" : "findsym_failed", actelf::ELF_OK, 0, detail, false, ok);
  return ok ? 0 : 94;
}

static int run_one(const EmbeddedCase& c) {
  switch (c.mode) {
    case 3: return run_negative(c);
    case 4: return run_self_error_text(c);
    case 5: return run_self_guard_check(c);
    case 6:
    case 7: return run_call_reject(c);
    case 8: return run_fuzz(c);
    case 9: return run_custom_limits(c);
    case 10: return run_findsym(c);
    default: return run_positive(c);
  }
}

}  // namespace

extern "C" int harness_main(int argc, const char** argv) {
  write_str("INFO toolchain_abi=xtensa windowed=1\n");
  if (!init_allocator()) {
    write_str("FATAL allocator_init_failed\n");
    return 70;
  }
  g_exports[0].name = "act_host_counter";
  g_exports[0].address = reinterpret_cast<uintptr_t>(g_host_counter_words);
  g_exports[0].min_api_version = 1u;
  if (argc < 2) {
    write_str("usage: harness <list|all|case_name>\n");
    return 2;
  }
  const char* cmd = argv[1];
  if (streq(cmd, "list")) {
    for (uint32_t i = 0; i < kCaseCount; ++i) {
      write_str("CASE ");
      write_str(kCases[i].name);
      write_str("\n");
    }
    return 0;
  }
  if (streq(cmd, "all")) {
    int fails = 0;
    for (uint32_t i = 0; i < kCaseCount; ++i) {
      const char* n = kCases[i].name;
      if (streq(n, "spin") || streq(n, "oob")) {
        write_str("ISOLATED_FATAL ");
        write_str(n);
        write_str("\n");
        continue;
      }
      int rc = run_one(kCases[i]);
      if (rc == 0) {
        write_str("CASE_PASS ");
        write_str(n);
        write_str("\n");
      } else {
        ++fails;
      }
    }
    return fails == 0 ? 0 : 1;
  }
  for (uint32_t i = 0; i < kCaseCount; ++i) {
    if (streq(cmd, kCases[i].name)) return run_one(kCases[i]);
  }
  write_str("unknown case: ");
  write_str(cmd);
  write_str("\n");
  return 3;
}
