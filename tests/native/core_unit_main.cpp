// 纯核心双跑单元测试：x86 ASan/UBSan 与 Xtensa QEMU freestanding 共用同一套断言。
// 只调用生产 auth_policy / act_meta / store_proto / ssh_crypto 实现；mutant 仅存在于本测试文件。
#include <stdint.h>
#include <stddef.h>
#include <string.h>

#include "auth_policy.h"
#include "act_meta.h"
#include "store_proto.h"
#include "ssh_crypto.h"

#if defined(__XTENSA__)
extern "C" {
int32_t act_sys_write(uint32_t fd, const void* buf, uint32_t len);
int32_t act_sys_exit(int32_t code);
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
extern "C" int strcmp(const char* a, const char* b) {
  size_t i = 0;
  while (a[i] && a[i] == b[i]) ++i;
  return (int)(uint8_t)a[i] - (int)(uint8_t)b[i];
}
#else
#include <stdio.h>
#include <stdlib.h>
#endif

namespace {

int g_failures = 0;
uint32_t g_checks = 0;
int g_metaCases = 0;
int g_indexCases = 0;
int g_urlCases = 0;
int g_fuzzRuns = 0;

size_t sLen(const char* s) {
  size_t n = 0;
  if (!s) return 0;
  while (s[n]) ++n;
  return n;
}

bool strEq(const char* a, const char* b) {
  if (!a || !b) return false;
  size_t i = 0;
  while (a[i] && a[i] == b[i]) ++i;
  return a[i] == b[i];
}

void writeRaw(const char* s, size_t n) {
#if defined(__XTENSA__)
  act_sys_write(1u, s, (uint32_t)n);
#else
  fwrite(s, 1, n, stdout);
#endif
}

void writeStr(const char* s) { writeRaw(s, sLen(s)); }

unsigned int udiv10(unsigned int u) {
  unsigned int q = 0;
  unsigned int bit = 0x80000000u;
  unsigned int rem = 0;
  // 二进制长除法（只含移位/减法/比较，不生成 muluh 或除法调用）。
  for (int i = 31; i >= 0; --i) {
    rem = (rem << 1) | ((u >> i) & 1u);
    q <<= 1;
    if (rem >= 10u) { rem -= 10u; q |= 1u; }
  }
  (void)bit;
  return q;
}

void writeInt(int v) {
  char tmp[16];
  int k = 0;
  unsigned int u = v < 0 ? (unsigned int)(-v) : (unsigned int)v;
  if (v < 0) writeStr("-");
  do {
    unsigned int q = udiv10(u);
    tmp[k++] = (char)('0' + (u - q * 10u));
    u = q;
  } while (u);
  while (k > 0) writeRaw(&tmp[--k], 1u);
}
void reportFail(int line, const char* expr) {
  ++g_failures;
  writeStr("CHECK_FAIL line=");
  writeInt(line);
  writeStr(" expr=");
  writeStr(expr);
  writeStr("\n");
}

#define CHECK(cond) do { ++g_checks; if (!(cond)) reportFail(__LINE__, #cond); } while (0)

void appendStr(char* dst, size_t cap, size_t& pos, const char* s) {
  size_t n = sLen(s);
  if (pos + n >= cap) n = cap - 1u - pos;
  for (size_t i = 0; i < n; ++i) dst[pos++] = s[i];
  dst[pos] = '\0';
}

void appendChar(char* dst, size_t cap, size_t& pos, char c) {
  if (pos + 1u >= cap) return;
  dst[pos++] = c;
  dst[pos] = '\0';
}

void appendInt(char* dst, size_t cap, size_t& pos, int v) {
  char tmp[16];
  int k = 0;
  unsigned int u = (unsigned int)v;
  do {
    unsigned int q = udiv10(u);
    tmp[k++] = (char)('0' + (u - q * 10u));
    u = q;
  } while (u);
  while (k > 0) appendChar(dst, cap, pos, tmp[--k]);
}

void shaHex(const uint8_t* data, size_t len, char outHex[65]) {
  static const char kHex[] = "0123456789abcdef";
  uint8_t d[32];
  ssh::sha256(data, len, d);
  for (int i = 0; i < 32; ++i) {
    outHex[i * 2] = kHex[d[i] >> 4];
    outHex[i * 2 + 1] = kHex[d[i] & 15u];
  }
  outHex[64] = '\0';
}

void put16(uint8_t* p, uint16_t v) {
  p[0] = (uint8_t)(v & 0xFFu);
  p[1] = (uint8_t)(v >> 8);
}
void put32(uint8_t* p, uint32_t v) {
  p[0] = (uint8_t)(v & 0xFFu);
  p[1] = (uint8_t)((v >> 8) & 0xFFu);
  p[2] = (uint8_t)((v >> 16) & 0xFFu);
  p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

const char* kGoodMeta =
    "{\"format_version\":1,\"id\":\"hello_demo\",\"name\":\"Hello 示例\",\"version\":\"1.0.0\","
    "\"author\":\"activitized\",\"description\":\"示例描述\\n第二行\","
    "\"entry\":\"act_module_entry\",\"abi\":1,\"icon\":\"inline:.act.icon\"}";

// 在固定缓冲中构造最小 ELF32 Xtensa 文件（含 .shstrtab 与可选 .act.meta/.act.icon）。
struct ElfBuildOpt {
  bool hasMeta;
  bool hasIcon;
  bool dupMeta;
  bool dupIcon;
  uint32_t metaType;
  uint32_t iconType;
  uint32_t metaFlags;
  uint32_t iconFlags;
  uint32_t metaAddr;
  uint32_t iconSizeOverride;  // 0 表示用 200
  bool addPtLoadOverMeta;
  bool breakShstrNul;
};

uint32_t buildTestElf(uint8_t* buf, uint32_t cap, const uint8_t* meta, uint32_t metaLen,
                      const uint8_t icon[200], const ElfBuildOpt& o) {
  (void)cap;
  memset(buf, 0, 8192);
  const char shstr[] = "\0.shstrtab\0.act.meta\0.act.icon\0";
  const uint32_t shstrLen = (uint32_t)sizeof(shstr);
  uint32_t pos = 128u;
  uint32_t shstrOff = pos;
  memcpy(buf + pos, shstr, shstrLen);
  pos += shstrLen;
  pos = (pos + 3u) & ~3u;
  uint32_t metaOff = pos;
  if (o.hasMeta) {
    memcpy(buf + pos, meta, metaLen);
    pos += metaLen;
  }
  pos = (pos + 3u) & ~3u;
  uint32_t iconOff = pos;
  if (o.hasIcon) {
    uint32_t isz = o.iconSizeOverride ? o.iconSizeOverride : 200u;
    uint32_t icPos = 0; for (uint32_t i = 0; i < isz; ++i) { buf[iconOff + i] = icon[icPos]; ++icPos; if (icPos >= 200u) icPos = 0; }
    pos += isz;
  }
  pos = (pos + 3u) & ~3u;
  uint32_t shoff = pos;

  uint16_t shnum = 1;  // null 节
  uint16_t strIdx = shnum++;
  (void)strIdx;
  uint16_t metaIdx = 0, iconIdx = 0, dupMetaIdx = 0, dupIconIdx = 0;
  if (o.hasMeta) metaIdx = shnum++;
  if (o.hasIcon) iconIdx = shnum++;
  if (o.dupMeta && o.hasMeta) dupMetaIdx = shnum++;
  if (o.dupIcon && o.hasIcon) dupIconIdx = shnum++;

  uint8_t* eh = buf;
  eh[0] = 0x7F; eh[1] = 'E'; eh[2] = 'L'; eh[3] = 'F';
  eh[4] = 1; eh[5] = 1; eh[6] = 1;
  put16(eh + 16, 3);
  put16(eh + 18, 94);
  put32(eh + 20, 1);
  uint16_t phnum = o.addPtLoadOverMeta ? 1u : 0u;
  put32(eh + 28, 52);
  put32(eh + 32, shoff);
  put16(eh + 40, 52);
  put16(eh + 42, 32);
  put16(eh + 44, phnum);
  put16(eh + 46, 40);
  put16(eh + 48, shnum);
  put16(eh + 50, 1);

  if (phnum) {
    uint8_t* ph = buf + 52;
    put32(ph + 0, 1);  // PT_LOAD
    put32(ph + 4, 0);
    put32(ph + 16, iconOff + 200u);  // 覆盖 meta 区间
    put32(ph + 20, iconOff + 200u);
    put32(ph + 24, 4);
    put32(ph + 28, 4);
  }

  uint8_t* s1 = buf + shoff + 40u * strIdx;
  put32(s1 + 0, 1);
  put32(s1 + 4, 3);  // SHT_STRTAB
  put32(s1 + 16, shstrOff);
  put32(s1 + 20, shstrLen);

  if (metaIdx) {
    uint8_t* s = buf + shoff + 40u * metaIdx;
    put32(s + 0, 11);
    put32(s + 4, o.metaType);
    put32(s + 8, o.metaFlags);
    put32(s + 12, o.metaAddr);
    put32(s + 16, metaOff);
    put32(s + 20, metaLen);
  }
  if (iconIdx) {
    uint8_t* s = buf + shoff + 40u * iconIdx;
    put32(s + 0, 21);
    put32(s + 4, o.iconType);
    put32(s + 8, o.iconFlags);
    put32(s + 12, 0);
    put32(s + 16, iconOff);
    put32(s + 20, o.iconSizeOverride ? o.iconSizeOverride : 200u);
  }
  if (dupMetaIdx) {
    uint8_t* s = buf + shoff + 40u * dupMetaIdx;
    put32(s + 0, 11);
    put32(s + 4, 1);
    put32(s + 16, metaOff);
    put32(s + 20, metaLen);
  }
  if (dupIconIdx) {
    uint8_t* s = buf + shoff + 40u * dupIconIdx;
    put32(s + 0, 21);
    put32(s + 4, 1);
    put32(s + 16, iconOff);
    put32(s + 20, 200u);
  }
  if (o.breakShstrNul) {
    buf[shstrOff + shstrLen - 1u] = 'X';
    put32(buf + shoff + 40u * strIdx + 0, shstrLen - 1u);
  }
  return shoff + 40u * shnum;
}

ElfBuildOpt defaultElfOpt() {
  ElfBuildOpt o;
  o.hasMeta = true; o.hasIcon = true; o.dupMeta = false; o.dupIcon = false;
  o.metaType = 1; o.iconType = 1; o.metaFlags = 0; o.iconFlags = 0;
  o.metaAddr = 0; o.iconSizeOverride = 0; o.addPtLoadOverMeta = false;
  o.breakShstrNul = false;
  return o;
}

// ---------------- 认证与配对矩阵 ----------------

using AuthDecideFn = AuthDecision (*)(const AuthInput&);
using PickFn = SshKeyPickStatus (*)(SshAuthKeyState&, bool, const char*, bool);
using PairFn = uint8_t (*)(const char*);

AuthDecision badAuthDecide(const AuthInput& in) {
  if (in.authMethod == SSH_AUTH_KEY && (!in.hasKeyPath || !in.keyLoaded)) {
    AuthDecision d{USE_PASSWORD, AUTH_ERR_OK};  // 坏策略：私钥不可用静默回退密码
    return d;
  }
  return sshAuthDecide(in);
}

SshKeyPickStatus badPickApply(SshAuthKeyState& st, bool ok,
                              const char* pickedPath, bool newKeyLoaded) {
  if (!ok || !pickedPath || !pickedPath[0]) {
    st.keyPath[0] = '\0';  // 坏策略：取消清空原路径
    st.keyLoaded = false;
    st.authMethod = SSH_AUTH_PASS;
    return SSH_PICK_UNCHANGED_CANCEL;
  }
  return sshKeyPickApply(st, ok, pickedPath, newKeyLoaded);
}

void runAuthMatrix(AuthDecideFn decideFn, PickFn pickFn) {
  for (int m = 0; m <= 1; ++m) {
    for (int pw = 0; pw <= 1; ++pw) {
      for (int kp = 0; kp <= 1; ++kp) {
        for (int kl = 0; kl <= 1; ++kl) {
          AuthInput in{(uint8_t)m, pw != 0, kp != 0, kl != 0};
          AuthDecision d = decideFn(in);
          uint8_t expAct = REJECT;
          uint8_t expErr = AUTH_ERR_OK;
          if (m == SSH_AUTH_PASS) {
            if (pw) { expAct = USE_PASSWORD; } else { expAct = REJECT; expErr = AUTH_ERR_EMPTY_PASSWORD; }
          } else {
            if (!kp) { expAct = REJECT; expErr = AUTH_ERR_KEY_PATH_EMPTY; }
            else if (!kl) { expAct = REJECT; expErr = AUTH_ERR_KEY_NOT_LOADED; }
            else { expAct = USE_KEY; }
          }
          CHECK(d.action == expAct);
          CHECK(d.errCode == expErr);
          if (m == SSH_AUTH_KEY && (!kp || !kl)) {
            CHECK(d.action != USE_PASSWORD);
            CHECK(d.action == REJECT);
          }
        }
      }
    }
  }
  uint8_t badMethods[4] = {2u, 7u, 200u, 255u};
  for (int i = 0; i < 4; ++i) {
    for (int kp = 0; kp <= 1; ++kp) {
      AuthInput in{badMethods[i], true, kp != 0, true};
      AuthDecision d = decideFn(in);
      CHECK(d.action == REJECT);
      CHECK(d.errCode == AUTH_ERR_METHOD_INVALID);
    }
  }
  for (uint8_t e = 0; e < AUTH_ERR_COUNT; ++e) CHECK(authErrText(e) != nullptr);
  CHECK(!sshAuthMayFallbackToPassword());

  // 私钥选择 3 状态 + 迁移 + 二次确认清除
  SshAuthKeyState st;
  memcpy(st.keyPath, "/keys/old.pem", 14);
  st.keyPath[13] = '\0';
  st.authMethod = SSH_AUTH_KEY;
  st.keyLoaded = true;

  CHECK(pickFn(st, false, "", false) == SSH_PICK_UNCHANGED_CANCEL);
  CHECK(strEq(st.keyPath, "/keys/old.pem"));
  CHECK(st.authMethod == SSH_AUTH_KEY && st.keyLoaded);

  CHECK(pickFn(st, true, nullptr, true) == SSH_PICK_UNCHANGED_CANCEL);
  CHECK(strEq(st.keyPath, "/keys/old.pem") && st.authMethod == SSH_AUTH_KEY);

  CHECK(pickFn(st, true, "/keys/bad.pem", false) == SSH_PICK_KEEP_OLD_BAD_KEY);
  CHECK(strEq(st.keyPath, "/keys/old.pem") && st.authMethod == SSH_AUTH_KEY && st.keyLoaded);

  char longPath[140];
  memset(longPath, 'a', sizeof(longPath) - 1u);
  longPath[0] = '/';
  longPath[sizeof(longPath) - 1u] = '\0';
  CHECK(pickFn(st, true, longPath, true) == SSH_PICK_KEEP_OLD_BAD_KEY);
  CHECK(strEq(st.keyPath, "/keys/old.pem"));

  CHECK(pickFn(st, true, "/keys/new_key.pem", true) == SSH_PICK_APPLIED);
  CHECK(strEq(st.keyPath, "/keys/new_key.pem") && st.authMethod == SSH_AUTH_KEY && st.keyLoaded);

  sshAuthClearKey(st);
  CHECK(st.keyPath[0] == '\0' && !st.keyLoaded && st.authMethod == SSH_AUTH_PASS);

  CHECK(sshAuthMigrateMethod(0, false) == SSH_AUTH_PASS);
  CHECK(sshAuthMigrateMethod(1, false) == SSH_AUTH_KEY);
  CHECK(sshAuthMigrateMethod(0xFFu, true) == SSH_AUTH_KEY);
  CHECK(sshAuthMigrateMethod(0xFFu, false) == SSH_AUTH_PASS);
  CHECK(sshAuthMigrateMethod(9, true) == SSH_AUTH_KEY);
}

struct PairCountCtx {
  int pairCalls;
  int connectCalls;
  bool pairOk;
};

int applyPairFlow(PairFn pairFn, PairCountCtx& pc, const char* code) {
  uint8_t act = pairFn(code);
  if (act == ADB_PAIR_INVALID) return -1;
  if (act == ADB_PAIR_DIRECT) {
    ++pc.connectCalls;
    return 1;
  }
  ++pc.pairCalls;
  if (!pc.pairOk) return 2;
  ++pc.connectCalls;
  return 3;
}

void runPairMatrix(PairFn pairFn) {
  const char* goodCases[] = {"", "   ", "\t\n", "000000", "123456", " 123456 ", "\t654321\r\n"};
  for (int i = 0; i < 7; ++i) CHECK(pairFn(goodCases[i]) == (i < 3 ? ADB_PAIR_DIRECT : ADB_PAIR_RUN));
  const char* badCases[] = {"12345", "1234567", "12a456", "12 3456", "abcdef", "00000a", "+12345"};
  for (int i = 0; i < 7; ++i) CHECK(pairFn(badCases[i]) == ADB_PAIR_INVALID);

  char six[7] = {0};
  CHECK(adbPairExtractCode(" 482910\n", six) && strEq(six, "482910"));
  CHECK(!adbPairExtractCode("12345", six));
  CHECK(!adbPairExtractCode(nullptr, six));
  CHECK(pairFn(nullptr) == ADB_PAIR_DIRECT);

  PairCountCtx pc1{0, 0, true};
  CHECK(applyPairFlow(pairFn, pc1, "12345") == -1 && pc1.pairCalls == 0 && pc1.connectCalls == 0);
  PairCountCtx pc2{0, 0, true};
  CHECK(applyPairFlow(pairFn, pc2, "") == 1 && pc2.pairCalls == 0 && pc2.connectCalls == 1);
  PairCountCtx pc3{0, 0, true};
  CHECK(applyPairFlow(pairFn, pc3, "123456") == 3 && pc3.pairCalls == 1 && pc3.connectCalls == 1);
  PairCountCtx pc4{0, 0, false};
  CHECK(applyPairFlow(pairFn, pc4, "123456") == 2 && pc4.pairCalls == 1 && pc4.connectCalls == 0);
}

// ---------------- 元数据解析与模糊测试 ----------------

static uint8_t s_elfBuf[8192];
static uint8_t s_mutBuf[32768];
static uint8_t s_icon[200];

template <typename RngFn>
uint32_t randBelowT(RngFn nextFn, uint32_t n) {
  if (n <= 1u) return 0u;
  for (;;) {
    uint32_t v = nextFn() & 0xFFFFu;
    while (v >= n) v = nextFn() & 0xFFFFu;
    return v;
  }
}
#define randBelow(fn, n) randBelowT([&]() -> uint32_t { return fn(); }, (uint32_t)(n))

void runMetaSuite() {
  for (int i = 0; i < 200; ++i) s_icon[i] = (uint8_t)((i * 37u) ^ 0x5Au);
  uint32_t baseLen = (uint32_t)sLen(kGoodMeta);

  auto runCase = [&](const ElfBuildOpt& o, const uint8_t* m, uint32_t mlen,
                    ActMetaStatus expStatus, ActMetaErr expErr, bool exactErr) -> ActMetaStatus {
    uint32_t n = buildTestElf(s_elfBuf, sizeof(s_elfBuf), m, mlen, s_icon, o);
    ActPkgMeta meta;
    uint8_t icon[ACT_ICON_BYTES];
    uint32_t flags = 0xFFFFFFFFu;
    ActMetaErr err = ACT_META_ERR_OK;
    ActMetaStatus st = actMetaParse(s_elfBuf, n, meta, icon, flags, err);
    ++g_metaCases;
    CHECK(st == expStatus);
    if (exactErr) CHECK(err == expErr);
    if (st == ACT_META_OK) {
      CHECK(flags == (ACT_META_FLAG_HAS_META | ACT_META_FLAG_HAS_ICON));
      CHECK(actMetaIdValid(meta.id) && actMetaVersionValid(meta.version));
      CHECK(memcmp(icon, s_icon, 200u) == 0);
    } else if (st == ACT_META_INVALID) {
      CHECK(err != ACT_META_ERR_OK && err < ACT_META_ERR_COUNT);
      CHECK(flags == 0);
      CHECK(meta.id[0] == '\0' && meta.name[0] == '\0' && meta.description[0] == '\0');
      for (int i = 0; i < 200; ++i) CHECK(icon[i] == 0);
    } else if (st == ACT_META_NO_EMBED) {
      CHECK(flags == 0 && meta.id[0] == '\0');
    }
    return st;
  };

  ElfBuildOpt def = defaultElfOpt();
  uint32_t nFull = buildTestElf(s_elfBuf, sizeof(s_elfBuf), (const uint8_t*)kGoodMeta, baseLen, s_icon, def);
  {
    ActPkgMeta meta;
    uint8_t icon[ACT_ICON_BYTES];
    uint32_t flags = 0;
    ActMetaErr err = ACT_META_ERR_OK;
    CHECK(actMetaParse(s_elfBuf, nFull, meta, icon, flags, err) == ACT_META_OK);
    CHECK(strEq(meta.id, "hello_demo") && strEq(meta.version, "1.0.0"));
    CHECK(strEq(meta.author, "activitized"));
    CHECK(flags == 3u && err == ACT_META_ERR_OK);
    ++g_metaCases;
  }

  ElfBuildOpt o = def;
  o.hasIcon = false;
  runCase(o, (const uint8_t*)kGoodMeta, baseLen, ACT_META_META_ONLY, ACT_META_ERR_OK, true);
  o = def; o.hasMeta = false;
  runCase(o, (const uint8_t*)kGoodMeta, baseLen, ACT_META_ICON_ONLY, ACT_META_ERR_OK, true);
  o = def; o.hasMeta = false; o.hasIcon = false;
  runCase(o, (const uint8_t*)kGoodMeta, baseLen, ACT_META_NO_EMBED, ACT_META_ERR_OK, true);
  o = def; o.dupMeta = true;
  runCase(o, (const uint8_t*)kGoodMeta, baseLen, ACT_META_INVALID, ACT_META_ERR_DUP_SECTION, true);
  o = def; o.dupIcon = true;
  runCase(o, (const uint8_t*)kGoodMeta, baseLen, ACT_META_INVALID, ACT_META_ERR_DUP_SECTION, true);
  o = def; o.metaFlags = 0x2u;
  runCase(o, (const uint8_t*)kGoodMeta, baseLen, ACT_META_INVALID, ACT_META_ERR_SECTION_ALLOC, true);
  o = def; o.iconFlags = 0x2u;
  runCase(o, (const uint8_t*)kGoodMeta, baseLen, ACT_META_INVALID, ACT_META_ERR_SECTION_ALLOC, true);
  o = def; o.metaType = 8u;
  runCase(o, (const uint8_t*)kGoodMeta, baseLen, ACT_META_INVALID, ACT_META_ERR_SECTION_TYPE, true);
  o = def; o.metaAddr = 0x1000u;
  runCase(o, (const uint8_t*)kGoodMeta, baseLen, ACT_META_INVALID, ACT_META_ERR_SECTION_ADDR, true);
  o = def; o.addPtLoadOverMeta = true;
  runCase(o, (const uint8_t*)kGoodMeta, baseLen, ACT_META_INVALID, ACT_META_ERR_SECTION_IN_LOAD, true);
  o = def; o.breakShstrNul = true;
  runCase(o, (const uint8_t*)kGoodMeta, baseLen, ACT_META_INVALID, ACT_META_ERR_SHSTR, true);
  o = def; o.iconSizeOverride = 199u;
  runCase(o, (const uint8_t*)kGoodMeta, baseLen, ACT_META_INVALID, ACT_META_ERR_SECTION_SIZE, true);
  runCase(def, (const uint8_t*)"{}", 2u, ACT_META_INVALID, ACT_META_ERR_FIELD_MISSING, true);
  runCase(def, (const uint8_t*)"x", 1u, ACT_META_INVALID, ACT_META_ERR_SECTION_SIZE, true);

  struct JsonNeg { const char* json; ActMetaErr err; };
  const char* negList[] = {
    "{\"format_version\":1,\"format_version\":1,\"id\":\"ab\",\"name\":\"n\",\"version\":\"1\",\"abi\":1}",
    "\xEF\xBB\xBF{\"format_version\":1,\"id\":\"ab\",\"name\":\"n\",\"version\":\"1\",\"abi\":1}",
    "{\"format_version\":1,\"id\":\"ab\\u0000\",\"name\":\"n\",\"version\":\"1\",\"abi\":1}",
    "{\"format_version\":1,\"id\":\"ab\",\"name\":\"\\xC0\\xAF\",\"version\":\"1\",\"abi\":1}",
    "{\"format_version\":1,\"id\":\"ab\",\"name\":\"\\uD800\",\"version\":\"1\",\"abi\":1}",
    "{\"format_version\":1,\"id\":\"ab\",\"name\":\"\\uDC00\",\"version\":\"1\",\"abi\":1}",
    "{\"format_version\":1,\"id\":\"ab\",\"name\":\"\\xED\\xA0\\x80\",\"version\":\"1\",\"abi\":1}",
    "{\"format_version\":1.0,\"id\":\"ab\",\"name\":\"n\",\"version\":\"1\",\"abi\":1}",
    "{\"format_version\":1,\"id\":\"ab\",\"name\":\"n\",\"version\":\"1\",\"abi\":1} trailing",
    "{\"format_version\":2,\"id\":\"ab\",\"name\":\"n\",\"version\":\"1\",\"abi\":1}",
    "{\"format_version\":1,\"id\":\"A!\",\"name\":\"n\",\"version\":\"1\",\"abi\":1}",
    "{\"format_version\":1,\"id\":\"ab\",\"name\":\"\",\"version\":\"1\",\"abi\":1}",
    "{\"format_version\":1,\"id\":\"ab\",\"name\":\"a\\nb\",\"version\":\"1\",\"abi\":1}",
    "{\"format_version\":1,\"id\":\"ab\",\"name\":\"n\",\"version\":\"bad ver\",\"abi\":1}",
    "{\"format_version\":1,\"id\":\"ab\",\"name\":\"n\",\"version\":\"1\",\"abi\":0}",
    "{\"format_version\":1,\"id\":\"ab\",\"name\":\"n\",\"version\":\"1\",\"abi\":3}",
    "{\"format_version\":1,\"id\":\"ab\",\"name\":\"n\",\"version\":\"1\",\"abi\":1,\"entry\":\"other\"}",
    "{\"format_version\":1,\"id\":\"ab\",\"name\":\"n\",\"version\":\"1\",\"abi\":1,\"icon\":\"remote.png\"}",
    "{\"format_version\":1,\"id\":\"ab\",\"name\":\"n\",\"version\":\"1\",\"abi\":1,\"author\":\"a\\nb\"}",
    "{\"format_version\":1,\"id\":\"ab\",\"name\":\"n\",\"version\":\"1\",\"abi\":1,\"description\":\"a\\tb\"}",
    "{\"format_version\":1,\"id\":\"ab\",\"name\":\"n\",\"version\":\"1\",\"abi\":\"1\"}",
  };
  for (uint32_t i = 0; i < sizeof(negList) / sizeof(negList[0]); ++i) {
    runCase(def, (const uint8_t*)negList[i], (uint32_t)sLen(negList[i]),
            ACT_META_INVALID, ACT_META_ERR_OK, false);
  }

  // 合法代理对、Unicode 转义 id、可选字段默认值、未知嵌套字段忽略
  const char* goodSurrogate =
      "{\"format_version\":1,\"id\":\"\\u0068ello_demo\",\"name\":\"\\uD83D\\uDE00 图标\","
      "\"version\":\"v1.2-rc+1\",\"abi\":1,\"extra\":[1,{\"k\":true,\"arr\":[null,\"\\u0009\"]}]}";
  uint32_t gsLen = (uint32_t)sLen(goodSurrogate);
  uint32_t gsN = buildTestElf(s_elfBuf, sizeof(s_elfBuf), (const uint8_t*)goodSurrogate, gsLen, s_icon, def);
  {
    ActPkgMeta meta;
    uint8_t icon[ACT_ICON_BYTES];
    uint32_t flags = 0;
    ActMetaErr err = ACT_META_ERR_OK;
    CHECK(actMetaParse(s_elfBuf, gsN, meta, icon, flags, err) == ACT_META_OK);
    CHECK(strEq(meta.id, "hello_demo") && strEq(meta.name, "\xF0\x9F\x98\x80 图标"));
    CHECK(strEq(meta.author, "") && strEq(meta.description, ""));
    ++g_metaCases;
  }

  // ABI 放宽后 abi=2 与 abi=1 均合法；abi=0/3 仍拒绝（上方负例已覆盖）
  {
    const char* metaAbi2 =
        "{\"format_version\":1,\"id\":\"ab\",\"name\":\"n\",\"version\":\"1\",\"abi\":2}";
    uint32_t n2 = buildTestElf(s_elfBuf, sizeof(s_elfBuf), (const uint8_t*)metaAbi2,
                               (uint32_t)sLen(metaAbi2), s_icon, def);
    ActPkgMeta meta;
    uint8_t icon[ACT_ICON_BYTES];
    uint32_t flags = 0;
    ActMetaErr err = ACT_META_ERR_OK;
    CHECK(actMetaParse(s_elfBuf, n2, meta, icon, flags, err) == ACT_META_OK);
    CHECK(strEq(meta.id, "ab"));
    ++g_metaCases;
  }

  // 嵌套超深（>16 层）拒绝
  char deep[256];
  size_t dp = 0;
  appendStr(deep, sizeof(deep), dp, "{\"format_version\":1,\"id\":\"ab\",\"name\":\"n\",\"version\":\"1\",\"abi\":1,\"x\":");
  for (int i = 0; i < 20; ++i) appendChar(deep, sizeof(deep), dp, '[');
  appendChar(deep, sizeof(deep), dp, '1');
  for (int i = 0; i < 20; ++i) appendChar(deep, sizeof(deep), dp, ']');
  appendChar(deep, sizeof(deep), dp, '}');
  runCase(def, (const uint8_t*)deep, (uint32_t)dp, ACT_META_INVALID, ACT_META_ERR_JSON_DEPTH, false);

  // 非 NUL 切片安全：meta 后紧跟非零哨兵字节
  {
    static const char rawMeta[] = "{\"format_version\":1,\"id\":\"ab\",\"name\":\"n\",\"version\":\"1\",\"abi\":1}";
    uint8_t sliceBuf[128];
    memcpy(sliceBuf, rawMeta, sizeof(rawMeta) - 1u);
    memset(sliceBuf + sizeof(rawMeta) - 1u, 'Z', 64u);
    actjson::Parser jp;
    CHECK(actjson::init(jp, sliceBuf, sizeof(rawMeta) - 1u));
  }

  // 全前缀截断（合法内嵌 ELF 与合法 meta JSON 每个 cut point）
  for (uint32_t cut = 0; cut < nFull; ++cut) {
    ActPkgMeta meta;
    uint8_t icon[ACT_ICON_BYTES];
    uint32_t flags = 0;
    ActMetaErr err = ACT_META_ERR_OK;
    ActMetaStatus st = actMetaParse(s_elfBuf, cut, meta, icon, flags, err);
    CHECK(st != ACT_META_OK);
    ++g_fuzzRuns;
  }
  for (uint32_t cut = 0; cut <= baseLen; ++cut) {
    actjson::Parser jp;
    bool ok = actjson::init(jp, (const uint8_t*)kGoodMeta, cut);
    if (cut < baseLen) CHECK(!ok || cut > 0);
    ++g_fuzzRuns;
  }

  // 固定种子 xorshift32：meta JSON 与带 meta 的 ELF 分别各 >=2000 次变异
  uint32_t rng = 0x5eed1234u;
  auto nextRand = [&]() -> uint32_t {
    rng ^= (rng << 13);
    rng ^= (rng >> 17);
    rng ^= (rng << 5);
    return rng;
  };
  uint32_t elfCorpusLen = nFull;
  uint8_t elfCorpus[4096];
  memcpy(elfCorpus, s_elfBuf, elfCorpusLen);

  for (int iter = 0; iter < 2200; ++iter) {
    memcpy(s_mutBuf, (const uint8_t*)kGoodMeta, baseLen);
    uint32_t flips = 1u + (nextRand() % 8u);
    for (uint32_t f = 0; f < flips; ++f) {
      s_mutBuf[randBelow(nextRand, baseLen)] ^= (uint8_t)(1u + (nextRand() & 0xFFu));
    }
    uint32_t useLen = ((iter & 7) == 0) ? randBelow(nextRand, baseLen + 1u) : baseLen;
    ElfBuildOpt fo = defaultElfOpt();
    uint32_t elfN = buildTestElf(s_elfBuf, sizeof(s_elfBuf), s_mutBuf, useLen, s_icon, fo);
    ActPkgMeta meta; uint8_t icon[ACT_ICON_BYTES]; uint32_t fl = 0; ActMetaErr me = ACT_META_ERR_OK;
    ActMetaStatus st = actMetaParse(s_elfBuf, elfN, meta, icon, fl, me);
    CHECK(st < ACT_META_STATUS_COUNT && me < ACT_META_ERR_COUNT);
    if (st == ACT_META_OK) CHECK(actMetaIdValid(meta.id) && actMetaVersionValid(meta.version));
    if (st == ACT_META_INVALID) CHECK(fl == 0 && meta.id[0] == '\0');
    // 同时直接走 actjson 游标路径验证随机输入
    actjson::Parser jp;
    bool ok = actjson::init(jp, s_mutBuf, useLen);
    if (ok) {
      bool hm = false; actjson::Slice ks; size_t vp = 0; size_t steps = 0;
      while (actjson::nextMember(jp, hm, ks, vp) && hm && steps < 32u) {
        size_t rp = vp; actjson::skipValue(jp, rp); ++steps;
      }
    }
    ++g_fuzzRuns;
  }

  for (int iter = 0; iter < 2200; ++iter) {
    memcpy(s_mutBuf, elfCorpus, elfCorpusLen);
    uint32_t flips = 1u + (nextRand() % 8u);
    for (uint32_t f = 0; f < flips; ++f) {
      s_mutBuf[randBelow(nextRand, elfCorpusLen)] ^= (uint8_t)(1u + (nextRand() & 0xFFu));
    }
    uint32_t useLen = ((iter & 7) == 0) ? randBelow(nextRand, elfCorpusLen + 1u) : elfCorpusLen;
    ActPkgMeta meta; uint8_t icon[ACT_ICON_BYTES]; uint32_t fl = 0; ActMetaErr me = ACT_META_ERR_OK;
    ActMetaStatus st = actMetaParse(s_mutBuf, useLen, meta, icon, fl, me);
    CHECK(st < ACT_META_STATUS_COUNT && me < ACT_META_ERR_COUNT);
    if (st == ACT_META_OK) CHECK(actMetaIdValid(meta.id) && actMetaVersionValid(meta.version));
    if (st == ACT_META_INVALID) CHECK(fl == 0 && meta.id[0] == '\0');
    ++g_fuzzRuns;
  }
  memcpy(s_elfBuf, elfCorpus, elfCorpusLen);
  // ELF 头与机器码负例
  {
    memcpy(s_elfBuf, s_elfBuf, 0);
    uint32_t nn = buildTestElf(s_elfBuf, sizeof(s_elfBuf), (const uint8_t*)kGoodMeta, baseLen, s_icon, def);
    uint32_t saveShoff = (uint32_t)s_elfBuf[32] | ((uint32_t)s_elfBuf[33] << 8) |
                         ((uint32_t)s_elfBuf[34] << 16) | ((uint32_t)s_elfBuf[35] << 24);
    s_elfBuf[0] = 0;
    ActPkgMeta m; uint8_t ic[200]; uint32_t fl = 0; ActMetaErr e = ACT_META_ERR_OK;
    CHECK(actMetaParse(s_elfBuf, nn, m, ic, fl, e) == ACT_META_INVALID);
    s_elfBuf[0] = 0x7F; s_elfBuf[18] = 62;
    CHECK(actMetaParse(s_elfBuf, nn, m, ic, fl, e) == ACT_META_INVALID && e == ACT_META_ERR_MACHINE);
    s_elfBuf[18] = 94;
    s_elfBuf[48] = 0; s_elfBuf[49] = 0;
    CHECK(actMetaParse(s_elfBuf, nn, m, ic, fl, e) == ACT_META_INVALID);
    s_elfBuf[48] = 4;
    CHECK(actMetaParse(s_elfBuf, nn, m, ic, fl, e) == ACT_META_OK);
    (void)saveShoff;
  }
}

// ---------------- SHA-256 FIPS 向量 ----------------

void runShaSuite() {
  char hx[65];
  shaHex((const uint8_t*)"", 0u, hx);
  CHECK(strEq(hx, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
  shaHex((const uint8_t*)"abc", 3u, hx);
  CHECK(strEq(hx, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
  const char* v3 = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
  shaHex((const uint8_t*)v3, sLen(v3), hx);
  CHECK(strEq(hx, "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"));

  ssh::Sha256 h;
  static uint8_t chunk[997];
  memset(chunk, 'a', sizeof(chunk));
  size_t left = 1000000u;
  while (left > 0u) {
    size_t take = left < sizeof(chunk) ? left : sizeof(chunk);
    h.update(chunk, take);
    left -= take;
  }
  uint8_t dig[32];
  h.finish(dig);
  static const char kHex[] = "0123456789abcdef";
  for (int i = 0; i < 32; ++i) { hx[i * 2] = kHex[dig[i] >> 4]; hx[i * 2 + 1] = kHex[dig[i] & 15u]; }
  hx[64] = '\0';
  CHECK(strEq(hx, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"));
}

// ---------------- 索引与 URL 测试 ----------------

void makeIndexOne(char* out, size_t cap, const char* id, const char* shaHexStr, uint32_t size,
                  const char* extra) {
  size_t p = 0;
  out[0] = '\0';
  appendStr(out, cap, p, "{\"format_version\":1,\"packages\":[{\"id\":\"");
  appendStr(out, cap, p, id);
  appendStr(out, cap, p, "\",\"name\":\"演示\",\"version\":\"1.0\",\"size\":");
  appendInt(out, cap, p, (int)size);
  appendStr(out, cap, p, ",\"sha256\":\"");
  appendStr(out, cap, p, shaHexStr);
  appendStr(out, cap, p, "\",\"url\":\"http://evil.example/x\"");
  if (extra) appendStr(out, cap, p, extra);
  appendStr(out, cap, p, "}]}");
}

void runIndexUrlSuite() {
  char shaGood[65];
  shaHex((const uint8_t*)"pkg", 3u, shaGood);
  char shaUpper[65];
  memcpy(shaUpper, shaGood, 65);
  for (int i = 0; i < 64; ++i) if (shaUpper[i] >= 'a' && shaUpper[i] <= 'f') shaUpper[i] -= 32;

  StoreItemMeta items[4];
  uint16_t count = 0;
  StoreErr err = STORE_OK;
  char js[2048];

  makeIndexOne(js, sizeof(js), "hello_demo", shaUpper, 300u, ",\"author\":\"a\",\"description\":\"b\"");
  CHECK(storeIndexParse((const uint8_t*)js, sLen(js), items, 64, count, err));
  CHECK(count == 1u && err == STORE_OK && items[0].size == 300u);
  CHECK(strEq(items[0].id, "hello_demo") && strEq(items[0].sha256Hex, shaGood));
  ++g_indexCases;

  makeIndexOne(js, sizeof(js), "hello_demo", shaGood, 300u, nullptr);
  CHECK(storeIndexParse((const uint8_t*)js, sLen(js), items, 64, count, err));  // url 未知字段忽略
  ++g_indexCases;

  const char* rawBadIdx[] = {
    "", "not json", "{}", "{\"format_version\":2,\"packages\":[]}",
    "{\"format_version\":1,\"packages\":{}}",
    "{\"format_version\":1,\"packages\":[{\"id\":\"ab\",\"id\":\"ab\",\"name\":\"n\",\"version\":\"1\",\"size\":52,\"sha256\":\"0000000000000000000000000000000000000000000000000000000000000000\"}]}",
    "{\"format_version\":1,\"packages\":[{\"id\":\"ab\",\"name\":\"n\",\"version\":\"1\",\"size\":51,\"sha256\":\"0000000000000000000000000000000000000000000000000000000000000000\"}]}",
    "{\"format_version\":1,\"packages\":[{\"id\":\"ab\",\"name\":\"n\",\"version\":\"1\",\"size\":52.5,\"sha256\":\"0000000000000000000000000000000000000000000000000000000000000000\"}]}",
    "{\"format_version\":1,\"packages\":[{\"id\":\"ab\",\"name\":\"n\",\"version\":\"1\",\"size\":52,\"sha256\":\"abcd\"}]}",
    "{\"format_version\":1,\"packages\":[{\"id\":\"ab\",\"name\":\"n\",\"version\":\"1\",\"size\":52,\"sha256\":\"0000000000000000000000000000000000000000000000000000000000000000\"},"
    "{\"id\":\"ab\",\"name\":\"n2\",\"version\":\"1\",\"size\":52,\"sha256\":\"0000000000000000000000000000000000000000000000000000000000000000\"}]}",
  };
  for (int i = 0; i < 10; ++i) {
    uint16_t c = 99;
    StoreErr e = STORE_OK;
    CHECK(!storeIndexParse((const uint8_t*)rawBadIdx[i], sLen(rawBadIdx[i]), items, 4, c, e));
    CHECK(c == 0u && e != STORE_OK && e < STORE_ERR_COUNT);
    ++g_indexCases;
  }
  // 超 maxItems、超 32KB、空数组合法
  {
    const char* emptyIdx = "{\"format_version\":1,\"packages\":[]}";
    CHECK(storeIndexParse((const uint8_t*)emptyIdx, sLen(emptyIdx), items, 4, count, err) && count == 0u);
    ++g_indexCases;
  }
  {
    makeIndexOne(js, sizeof(js), "ab", shaGood, 100u, nullptr);
    uint16_t c = 0;
    CHECK(!storeIndexParse((const uint8_t*)js, sLen(js), items, 0, c, err));
    ++g_indexCases;
  }
  {
    static uint8_t bigIdx[STORE_INDEX_MAX_BYTES + 16u];
    memset(bigIdx, ' ', sizeof(bigIdx));
    CHECK(!storeIndexParse(bigIdx, STORE_INDEX_MAX_BYTES + 1u, items, 4, count, err) &&
          err == STORE_ERR_INDEX_SIZE);
    ++g_indexCases;
  }

  // index 全前缀截断 + 2200 次变异
  makeIndexOne(js, sizeof(js), "hello_demo", shaGood, 300u, nullptr);
  size_t jsLen = sLen(js);
  for (size_t cut = 0; cut < jsLen; ++cut) {
    uint16_t c = 0; StoreErr e = STORE_OK;
    bool ok = storeIndexParse((const uint8_t*)js, cut, items, 4, c, e);
    CHECK(!ok);
    ++g_fuzzRuns;
  }
  uint32_t rng = 0x1234abcdU;
  auto nextCutIndex = [&](size_t len) -> uint32_t {
    uint32_t rv2 = rng & 0xFFFFu;
    while (rv2 > (uint32_t)len) { rng ^= (rng << 13); rng ^= (rng >> 17); rng ^= (rng << 5); rv2 = rng & 0xFFFFu; }
    return rv2;
  };
  for (int iter = 0; iter < 2200; ++iter) {
    memcpy(s_mutBuf, js, jsLen);
    uint32_t flips = 1u + (rng & 7u);
    for (uint32_t f = 0; f < flips; ++f) {
      rng ^= (rng << 13); rng ^= (rng >> 17); rng ^= (rng << 5);
      { uint32_t rv = rng & 0xFFFFu; while (rv >= jsLen) { rng ^= (rng << 13); rng ^= (rng >> 17); rng ^= (rng << 5); rv = rng & 0xFFFFu; } s_mutBuf[rv] ^= (uint8_t)(1u + (rng & 0xFFu)); }
    }
    rng ^= (rng << 13); rng ^= (rng >> 17); rng ^= (rng << 5);
    size_t useLen = ((iter & 7) == 0) ? nextCutIndex(jsLen) : jsLen;
    uint16_t c = 0; StoreErr e = STORE_OK;
    bool ok = storeIndexParse(s_mutBuf, useLen, items, 4, c, e);
    CHECK(e < STORE_ERR_COUNT);
    if (ok) {
      CHECK(c <= 4u && e == STORE_OK);
      for (uint16_t k = 0; k < c; ++k) CHECK(actMetaIdValid(items[k].id));
    } else {
      CHECK(c == 0u);
    }
    ++g_fuzzRuns;
  }

  // URL 与路径测试（>=15 例）
  char rawIdx[STORE_URL_MAX];
  char rawPkg[STORE_URL_MAX];
  char u1[STORE_URL_MAX], u2[STORE_URL_MAX], u3[STORE_URL_MAX];
  CHECK(storeBuildRawIndexUrl("fzsz-mrjiang32", "activitized-esp32", "main", rawIdx, sizeof(rawIdx)));
  CHECK(strEq(rawIdx, "https://raw.githubusercontent.com/fzsz-mrjiang32/activitized-esp32/main/store/index.json"));
  CHECK(storeBuildRawPkgUrl("fzsz-mrjiang32", "activitized-esp32", "main", "hello_demo", rawPkg, sizeof(rawPkg)));
  CHECK(strEq(rawPkg, "https://raw.githubusercontent.com/fzsz-mrjiang32/activitized-esp32/main/store/packages/hello_demo.elf"));
  ++g_urlCases; ++g_urlCases;

  CHECK(storeBuildUrl("", rawIdx, u1, sizeof(u1)) && strEq(u1, rawIdx));
  CHECK(storeBuildUrl("  ", rawIdx, u1, sizeof(u1)) && strEq(u1, rawIdx));
  ++g_urlCases;

  CHECK(storeBuildUrl("https://gh-proxy.com/", rawIdx, u1, sizeof(u1)));
  CHECK(strEq(u1, "https://gh-proxy.com/https://raw.githubusercontent.com/fzsz-mrjiang32/activitized-esp32/main/store/index.json"));
  CHECK(storeBuildUrl("https://gh-proxy.com///", rawIdx, u2, sizeof(u2)) && strEq(u1, u2));
  CHECK(storeBuildUrl("https://gh-proxy.com/", u1, u3, sizeof(u3)) && strEq(u1, u3));
  ++g_urlCases;

  CHECK(storeBuildUrl("https://ghproxy.net/", rawIdx, u2, sizeof(u2)));
  CHECK(strEq(u2, "https://ghproxy.net/https://raw.githubusercontent.com/fzsz-mrjiang32/activitized-esp32/main/store/index.json"));
  CHECK(storeBuildUrl("https://ghproxy.net/", u2, u3, sizeof(u3)) && strEq(u2, u3));
  ++g_urlCases;

  const char* badProxy[] = {
    "http://gh-proxy.com/", "ftp://proxy.example/", "https://raw.githubusercontent.com/",
    "https://proxy.example/store/", "https://proxy.example/..", "https://proxy example/",
    "https://proxy.example/?a=1", "https://proxy.example/#x", "http://",
  };
  for (int i = 0; i < 9; ++i) {
    CHECK(!storeBuildUrl(badProxy[i], rawIdx, u3, sizeof(u3)));
    ++g_urlCases;
  }
  CHECK(!storeBuildUrl("", "http://raw.githubusercontent.com/a/b/c", u3, sizeof(u3)));
  ++g_urlCases;

  const char* badOwner[] = {"", ".", "..", "a/b", "a?b", "a#b", "a@b", "a%20b", "a b"};
  for (int i = 0; i < 9; ++i) {
    CHECK(!storeValidateOwnerRepoRef(badOwner[i], "repo", "main"));
    ++g_urlCases;
  }
  const char* badRef[] = {"", "/main", "main/", "a//b", "a..b", "a b", "a?b", "a#b", "a@b", "a%b"};
  for (int i = 0; i < 10; ++i) {
    CHECK(!storeValidateOwnerRepoRef("owner", "repo", badRef[i]));
    ++g_urlCases;
  }
  CHECK(storeValidateOwnerRepoRef("owner", "repo", "refs/tags/v1.0_2-3"));

  CHECK(storeIsSafeAppPath("/.act.data/modules/a.elf", true));
  CHECK(!storeIsSafeAppPath("/sdcard/.act.data/modules/a.elf", true));
  CHECK(!storeIsSafeAppPath("/a/../b.elf", true));
  CHECK(!storeIsSafeAppPath("/a/a.elf.part", true));
  CHECK(storeIsModuleElfName("hello_demo.elf"));
  CHECK(!storeIsModuleElfName("hello_demo.elf.part"));
  CHECK(!storeIsModuleElfName(".hidden.elf"));
  CHECK(!storeIsModuleElfName("a..b.elf"));
  ++g_urlCases;

  CHECK(storeResolveRedirect("https://gh-proxy.com/a/b", "https://gh-proxy.com/c", u1, sizeof(u1)) &&
        strEq(u1, "https://gh-proxy.com/c"));
  CHECK(storeResolveRedirect("https://gh-proxy.com/a/b", "/next/path", u1, sizeof(u1)) &&
        strEq(u1, "https://gh-proxy.com/next/path"));
  CHECK(!storeResolveRedirect("https://gh-proxy.com/a/b", "http://gh-proxy.com/c", u1, sizeof(u1)));
  CHECK(!storeResolveRedirect("https://gh-proxy.com/a/b", "//evil.com/c", u1, sizeof(u1)));
  ++g_urlCases;
}

// ---------------- 固定容量内存 PkgFs 事务测试 ----------------

static const uint32_t kMemFileCap = 16384u;
struct MemFile {
  bool used;
  char path[128];
  uint32_t len;
  uint8_t data[kMemFileCap];
};
struct MemHandle {
  bool used;
  int slot;
};
struct MemFsCtx {
  MemFile files[20];
  MemHandle handles[12];
  bool ready;
  int writeCalls;
  int failWriteAt;      // 第 N 次 write 返回 -1（1 起），0 不注入
  int renameCalls;
  int failRenameAt;     // 第 N 次 rename 返回 false
  int closeCalls;
  int failCloseAt;      // 第 N 次 close 在关闭后返回 false
  uint32_t maxWriteChunk;  // 0 表示不限（模拟短写）
};

int findSlot(MemFsCtx* c, const char* p) {
  for (int i = 0; i < 20; ++i) if (c->files[i].used && strEq(c->files[i].path, p)) return i;
  return -1;
}

MemHandle* getHandle(MemFsCtx* c, PkgFd fd) {
  intptr_t idx = (intptr_t)fd;
  if (idx < 1 || idx > 12) return nullptr;
  MemHandle* h = &c->handles[idx - 1];
  return (h->used && h->slot >= 0) ? h : nullptr;
}

PkgFd allocHandle(MemFsCtx* c, int slot) {
  for (int i = 0; i < 12; ++i) {
    if (!c->handles[i].used) {
      c->handles[i].used = true;
      c->handles[i].slot = slot;
      return (PkgFd)(intptr_t)(i + 1);
    }
  }
  return nullptr;
}

bool mReady(void* ctx) { return static_cast<MemFsCtx*>(ctx)->ready; }
bool mEnsureDir(void* ctx, const char*) { return static_cast<MemFsCtx*>(ctx)->ready; }
bool mExists(void* ctx, const char* p) { return findSlot(static_cast<MemFsCtx*>(ctx), p) >= 0; }
int64_t mSize(void* ctx, const char* p) {
  int s = findSlot(static_cast<MemFsCtx*>(ctx), p);
  return s >= 0 ? (int64_t)static_cast<MemFsCtx*>(ctx)->files[s].len : -1;
}
PkgFd mOpenRead(void* ctx, const char* p) {
  MemFsCtx* c = static_cast<MemFsCtx*>(ctx);
  int s = findSlot(c, p);
  return s >= 0 ? allocHandle(c, s) : nullptr;
}
PkgFd mOpenWriteTrunc(void* ctx, const char* p) {
  MemFsCtx* c = static_cast<MemFsCtx*>(ctx);
  size_t pl = sLen(p);
  if (pl < 5u || !strEq(p + pl - 5u, ".part")) return nullptr;
  int s = findSlot(c, p);
  if (s < 0) {
    for (int i = 0; i < 20; ++i) if (!c->files[i].used) { s = i; break; }
    if (s < 0) return nullptr;
    c->files[s].used = true;
    memcpy(c->files[s].path, p, pl + 1u);
  }
  c->files[s].len = 0u;
  return allocHandle(c, s);
}
// 为 read 维护独立游标（MemHandle 增加偏移避免 static 串扰）
struct MemHandlePos { size_t pos; };
static size_t g_hpos[12];

int32_t mRead2(void* ctx, PkgFd fd, uint8_t* dst, uint32_t len) {
  MemFsCtx* c = static_cast<MemFsCtx*>(ctx);
  MemHandle* h = getHandle(c, fd);
  if (!h) return -1;
  intptr_t hi = (intptr_t)fd - 1;
  size_t pos = g_hpos[hi];
  size_t flen = c->files[h->slot].len;
  if (pos >= flen) return 0;
  size_t n = (size_t)len < flen - pos ? (size_t)len : flen - pos;
  memcpy(dst, c->files[h->slot].data + pos, n);
  g_hpos[hi] = pos + n;
  return (int32_t)n;
}
int32_t mWrite(void* ctx, PkgFd fd, const uint8_t* src, uint32_t len) {
  MemFsCtx* c = static_cast<MemFsCtx*>(ctx);
  MemHandle* h = getHandle(c, fd);
  if (!h) return -1;
  ++c->writeCalls;
  if (c->failWriteAt && c->writeCalls == c->failWriteAt) return -1;
  uint32_t n = len;
  if (c->maxWriteChunk && n > c->maxWriteChunk) n = c->maxWriteChunk;
  intptr_t hi = (intptr_t)fd - 1;
  size_t pos = g_hpos[hi];
  if (pos + n > kMemFileCap) return -1;
  memcpy(c->files[h->slot].data + pos, src, n);
  g_hpos[hi] = pos + n;
  if (g_hpos[hi] > c->files[h->slot].len) c->files[h->slot].len = g_hpos[hi];
  return (int32_t)n;
}
bool mClose(void* ctx, PkgFd fd) {
  MemFsCtx* c = static_cast<MemFsCtx*>(ctx);
  MemHandle* h = getHandle(c, fd);
  if (!h) return false;
  h->used = false; h->slot = -1;
  intptr_t hi = (intptr_t)fd - 1;
  g_hpos[hi] = 0;
  ++c->closeCalls;
  if (c->failCloseAt && c->closeCalls == c->failCloseAt) return false;
  return true;
}
bool mRename(void* ctx, const char* fromApp, const char* toApp) {
  MemFsCtx* c = static_cast<MemFsCtx*>(ctx);
  ++c->renameCalls;
  if (c->failRenameAt && c->renameCalls == c->failRenameAt) return false;
  int s = findSlot(c, fromApp);
  if (s < 0) return false;
  int dst = findSlot(c, toApp);
  if (dst >= 0) { c->files[dst].used = false; }
  size_t pl = sLen(toApp);
  memcpy(c->files[s].path, toApp, pl + 1u);
  return true;
}
bool mRemove(void* ctx, const char* p) {
  MemFsCtx* c = static_cast<MemFsCtx*>(ctx);
  int s = findSlot(c, p);
  if (s < 0) return false;
  c->files[s].used = false;
  c->files[s].len = 0u;
  return true;
}

PkgFs makeMemFs(MemFsCtx* c) {
  memset(c, 0, sizeof(MemFsCtx));
  memset(g_hpos, 0, sizeof(g_hpos));
  c->ready = true;
  PkgFs fs;
  fs.ctx = c;
  fs.ready = mReady;
  fs.ensureDir = mEnsureDir;
  fs.exists = mExists;
  fs.size = mSize;
  fs.openRead = mOpenRead;
  fs.openWriteTrunc = mOpenWriteTrunc;
  fs.read = mRead2;
  fs.write = mWrite;
  fs.close = mClose;
  fs.rename = mRename;
  fs.remove = mRemove;
  return fs;
}

// 打开句柄游标：open 时清零游标（包装一层确保读/写游标从 0 开始）
PkgFd mOpenReadPos(void* ctx, const char* p) {
  PkgFd fd = mOpenRead(ctx, p);
  if (fd) g_hpos[(intptr_t)fd - 1] = 0;
  return fd;
}
PkgFd mOpenWriteTruncPos(void* ctx, const char* p) {
  PkgFd fd = mOpenWriteTrunc(ctx, p);
  if (fd) g_hpos[(intptr_t)fd - 1] = 0;
  return fd;
}

struct MemHookCtx {
  bool precheckOk;
  ActMetaStatus forcedStatus;
  MemFsCtx* mfs;
};

bool mPrecheck(void* ctx, const char* appPath) {
  MemHookCtx* hc = static_cast<MemHookCtx*>(ctx);
  (void)appPath;
  return hc->precheckOk;
}
ActMetaStatus mReadMetaFs(void* ctx, const char* appPath, ActPkgMeta& meta,
                          uint8_t icon[ACT_ICON_BYTES], ActMetaErr& metaErr) {
  MemHookCtx* hc = static_cast<MemHookCtx*>(ctx);
  if (hc->forcedStatus != ACT_META_OK) {
    metaErr = hc->forcedStatus == ACT_META_NO_EMBED ? ACT_META_ERR_OK : ACT_META_ERR_ABI;
    return hc->forcedStatus;
  }
  int s = findSlot(hc->mfs, appPath);
  if (s < 0) { metaErr = ACT_META_ERR_ARG; return ACT_META_INVALID; }
  uint32_t fl = 0;
  return actMetaParse(hc->mfs->files[s].data, hc->mfs->files[s].len,
                      meta, icon, fl, metaErr);
}

void memPutFile(MemFsCtx* c, const char* path, const uint8_t* data, uint32_t len) {
  int s = findSlot(c, path);
  if (s < 0) {
    for (int i = 0; i < 20; ++i) if (!c->files[i].used) { s = i; break; }
  }
  c->files[s].used = true;
  memcpy(c->files[s].path, path, sLen(path) + 1u);
  memcpy(c->files[s].data, data, len);
  c->files[s].len = len;
}

int countSuffix(MemFsCtx* c, const char* suffix) {
  int n = 0;
  size_t sl = sLen(suffix);
  for (int i = 0; i < 20; ++i) {
    if (!c->files[i].used) continue;
    size_t pl = sLen(c->files[i].path);
    if (pl >= sl && strEq(c->files[i].path + pl - sl, suffix)) ++n;
  }
  return n;
}

bool hashMemFileHex(MemFsCtx* c, const char* path, char outHex[65]) {
  int s = findSlot(c, path);
  if (s < 0) return false;
  shaHex(c->files[s].data, c->files[s].len, outHex);
  return true;
}

struct FakeDlCtx {
  const uint8_t* body;
  uint32_t bodyLen;
  uint32_t sendLen;       // 实际发送字节数（<=bodyLen 模拟半包，>bodyLen 发送扩展区）
  const uint8_t* extra1;  // 多 1 字节时的附加字节来源
  uint32_t httpStatus;
  bool ok;
  bool timedOut;
  StoreErr err;
  int calls;
  int partWritesPerChunk;  // 0 单次；>0 拆段发送
  char lastUrl[STORE_URL_MAX];
};

StoreDownloadResult fakeGet(void* ctx, const char* httpsUrl, uint32_t maxBytes,
                            uint32_t timeoutMs, StoreByteSink* sink) {
  FakeDlCtx* d = static_cast<FakeDlCtx*>(ctx);
  ++d->calls;
  memcpy(d->lastUrl, httpsUrl, sLen(httpsUrl) + 1u);
  (void)maxBytes; (void)timeoutMs;
  StoreDownloadResult r;
  r.ok = d->ok;
  r.httpStatus = d->httpStatus;
  r.receivedBytes = 0u;
  r.timedOut = d->timedOut;
  r.err = d->err;

  if (!d->ok) return r;
  uint32_t total = d->sendLen;
  uint32_t chunk = d->partWritesPerChunk ? d->partWritesPerChunk : total;
  uint32_t off = 0;
  while (off < total) {
    uint32_t n = total - off < chunk ? total - off : chunk;
    const uint8_t* p = d->body + off;
    if (off >= d->bodyLen && d->extra1) p = d->extra1;
    if (!sink->write(sink->ctx, p, n)) { r.ok = false; r.err = STORE_ERR_PART_WRITE; return r; }
    r.receivedBytes += n;
    off += n;
  }
  return r;
}

StoreInspectHooks makeMemHooks(MemHookCtx* hc, MemFsCtx* mfs) {
  hc->mfs = mfs;
  StoreInspectHooks h;
  h.ctx = hc;
  h.elfPrecheck = mPrecheck;
  h.readMeta = mReadMetaFs;
  return h;
}

using InstallFn = bool (*)(const StoreItemMeta&, const char*, PkgFs&, StoreDownloader&,
                           StoreInspectHooks&, StoreInstallReport&);

// 坏策略 mutant：下载后不做 SHA-256/size 校验，直接把 .part 覆盖到正式目标。
bool badInstallNoSha(const StoreItemMeta& item, const char* finalPkgUrl,
                     PkgFs& fs, StoreDownloader& dl, StoreInspectHooks& hooks,
                     StoreInstallReport& report) {
  (void)hooks; (void)item;
  report.err = STORE_OK; report.kind = STORE_INST_NEW; report.installedSize = 0; report.message[0] = 0;
  char part[128], target[128];
  storePkgPartPath(item.id, part, sizeof(part));
  storePkgAppPath(item.id, target, sizeof(target));
  PkgFd fd = fs.openWriteTrunc(fs.ctx, part);
  if (!fd) { report.err = STORE_ERR_PART_OPEN; return false; }
  struct LocalSink { PkgFs* fs; PkgFd fd; } ls{&fs, fd};
  StoreByteSink sink{&ls, [](void* p, const uint8_t* d, uint32_t n) -> bool {
    LocalSink* s = static_cast<LocalSink*>(p);
    return s->fs->write(s->fs->ctx, s->fd, d, n) == (int32_t)n;
  }};
  StoreDownloadResult res = dl.get(dl.ctx, finalPkgUrl, STORE_MAX_PKG_BYTES, STORE_PKG_TIMEOUT_MS, &sink);
  fs.close(fs.ctx, fd);
  if (!res.ok) { fs.remove(fs.ctx, part); report.err = STORE_ERR_HTTP; return false; }
  if (fs.exists(fs.ctx, target)) fs.remove(fs.ctx, target);  // 先删旧包（坏策略）
  fs.rename(fs.ctx, part, target);
  report.err = STORE_OK;
  return true;
}

void runMemVfsTxnSuite(InstallFn installFn) {
  uint8_t pkgBuf[8192];
  ElfBuildOpt def = defaultElfOpt();
  uint32_t pkgLen = buildTestElf(pkgBuf, sizeof(pkgBuf), (const uint8_t*)kGoodMeta, sLen(kGoodMeta), s_icon, def);
  char pkgSha[65];
  shaHex(pkgBuf, pkgLen, pkgSha);

  StoreItemMeta item;
  memset(&item, 0, sizeof(item));
  item.size = pkgLen;
  memcpy(item.id, "hello_demo", 11u);
  memcpy(item.name, "Hello 示例", sLen("Hello 示例") + 1u);
  memcpy(item.version, "1.0.0", 6u);
  memcpy(item.sha256Hex, pkgSha, 65u);

  char finalUrl[STORE_URL_MAX];
  char rawPkg[STORE_URL_MAX];
  storeBuildRawPkgUrl(STORE_GH_DEFAULT_OWNER, STORE_GH_DEFAULT_REPO, STORE_GH_DEFAULT_REF, item.id, rawPkg, sizeof(rawPkg));
  storeBuildUrl(STORE_PROXY_DEFAULT, rawPkg, finalUrl, sizeof(finalUrl));

  // 1. 正常安装 -> 重复安装 SAME -> 损坏字节拒绝且旧包哈希不变 -> 半包/多 1B 拒绝
  {
    MemFsCtx mfs;
    PkgFs fs = makeMemFs(&mfs);
    fs.openRead = mOpenReadPos;
    fs.openWriteTrunc = mOpenWriteTruncPos;
    MemHookCtx hc{true, ACT_META_OK, &mfs};
    StoreInspectHooks hooks = makeMemHooks(&hc, &mfs);
    FakeDlCtx dl{pkgBuf, pkgLen, pkgLen, nullptr, 200u, true, false, STORE_OK, 0, 0, {0}};
    StoreDownloader downloader{&dl, fakeGet};
    StoreInstallReport rep;

    CHECK(installFn(item, finalUrl, fs, downloader, hooks, rep));
    CHECK(rep.err == STORE_OK && rep.kind == STORE_INST_NEW && dl.calls == 1);
    char t1[128], target[128], part[128], bak[128];
    storePkgPartPath(item.id, part, sizeof(part));
    storePkgAppPath(item.id, target, sizeof(target));
    storePkgBakPath(item.id, bak, sizeof(bak));
    (void)part; (void)bak;
    memcpy(t1, target, sizeof(t1));

    // 去重：不发包请求
    CHECK(storeInstallItem(item, finalUrl, fs, downloader, hooks, rep));
    CHECK(rep.kind == STORE_INST_SAME && dl.calls == 1);


    // 翻 1 bit 但长度不变 -> SHA 不符（生产策略拒绝；badInstallNoSha 会提交坏包）
    // 先构造目标 v2 条目（索引 sha 对应未篡改 v2），避免命中“已安装相同 sha”去重。
    char v2Meta[512];
    size_t p = 0;
    appendStr(v2Meta, sizeof(v2Meta), p, "{\"format_version\":1,\"id\":\"hello_demo\",\"name\":\"Hello 示例\",\"version\":\"2.0.0\",\"abi\":1}");
    uint8_t pkgV2[8192];
    uint32_t pkgV2Len = buildTestElf(pkgV2, sizeof(pkgV2), (const uint8_t*)v2Meta, (uint32_t)p, s_icon, def);
    StoreItemMeta it2 = item;
    it2.size = pkgV2Len;
    char v2Sha[65];
    shaHex(pkgV2, pkgV2Len, v2Sha);
    memcpy(it2.sha256Hex, v2Sha, 65u);
    memcpy(it2.version, "2.0.0", 6u);

    uint8_t tamper[8192];
    memcpy(tamper, pkgV2, pkgV2Len);
    tamper[100] ^= 0x01u;
    FakeDlCtx dlBad{tamper, pkgV2Len, pkgV2Len, nullptr, 200u, true, false, STORE_OK, 0, 0, {0}};
    StoreDownloader dlBadObj{&dlBad, fakeGet};
    char oldSha[65], nowSha[65];
    hashMemFileHex(&mfs, t1, oldSha);
    StoreInstallReport repBad;
    bool okBad = installFn(it2, finalUrl, fs, dlBadObj, hooks, repBad);
    hashMemFileHex(&mfs, t1, nowSha);
    CHECK(!okBad);
    CHECK(strEq(oldSha, nowSha));
    CHECK(countSuffix(&mfs, ".part") == 0 && countSuffix(&mfs, ".bak") == 0);

    // 写盘故障、close 故障、备份改名失败、提交改名失败回滚，旧包字节必须完全恢复。
    for (int mode = 0; mode < 5; ++mode) {
      MemFsCtx m2;
      PkgFs fs2 = makeMemFs(&m2);
      fs2.openRead = mOpenReadPos;
      fs2.openWriteTrunc = mOpenWriteTruncPos;
      MemHookCtx hc2{true, ACT_META_OK, &m2};
      StoreInspectHooks h2 = makeMemHooks(&hc2, &m2);
      FakeDlCtx d2{pkgV2, pkgV2Len, pkgV2Len, nullptr, 200u, true, false, STORE_OK, 0, 0, {0}};
      StoreDownloader dl2{&d2, fakeGet};
      StoreInstallReport r0, r1;
      FakeDlCtx dv1{pkgBuf, pkgLen, pkgLen, nullptr, 200u, true, false, STORE_OK, 0, 0, {0}};
      StoreDownloader dlV1{&dv1, fakeGet};
      CHECK(storeInstallItem(item, finalUrl, fs2, dlV1, h2, r0));
      char before[65], after[65];
      hashMemFileHex(&m2, t1, before);
      m2.renameCalls = 0; m2.closeCalls = 0; m2.writeCalls = 0;
      if (mode == 0) { m2.maxWriteChunk = 64u; m2.failWriteAt = 2; }
      if (mode == 1) m2.failCloseAt = 1;
      if (mode == 2) m2.failRenameAt = 2;  // target->bak 成功, part->target 失败, 回滚成功
      if (mode == 3) m2.failRenameAt = 1;  // target->bak 失败
      if (mode == 4) m2.failWriteAt = 1;
      bool okUp = storeInstallItem(it2, finalUrl, fs2, dl2, h2, r1);
      hashMemFileHex(&m2, t1, after);
      CHECK(!okUp);
      CHECK(strEq(before, after));
      CHECK(countSuffix(&m2, ".part") == 0 && countSuffix(&m2, ".bak") == 0);
    }

    // 短写循环验证（首次安装短写成功路径单独测）与半包/多 1 字节/HTTP/超时/SD/非 HTTPS
    {
      MemFsCtx ms;
      PkgFs fss = makeMemFs(&ms);
      fss.openRead = mOpenReadPos;
      fss.openWriteTrunc = mOpenWriteTruncPos;
      MemHookCtx hcs{true, ACT_META_OK, &ms};
      StoreInspectHooks hs = makeMemHooks(&hcs, &ms);
      ms.maxWriteChunk = 7u;
      FakeDlCtx dshort{pkgBuf, pkgLen, pkgLen, nullptr, 200u, true, false, STORE_OK, 0, 23, {0}};
      StoreDownloader dlshort{&dshort, fakeGet};
      StoreInstallReport rshort;
      CHECK(storeInstallItem(item, finalUrl, fss, dlshort, hs, rshort));
      char targetSha[65];
      hashMemFileHex(&ms, t1, targetSha);
      CHECK(strEq(targetSha, pkgSha));
    }

    FakeDlCtx half{pkgBuf, pkgV2Len, pkgV2Len / 2u, nullptr, 200u, true, false, STORE_OK, 0, 0, {0}};
    // 半包内容须来自 v2 前一半（对应 it2 的目标更新场景）
    FakeDlCtx half2{pkgV2, pkgV2Len, pkgV2Len / 2u, nullptr, 200u, true, false, STORE_OK, 0, 0, {0}};
    (void)half;
    StoreDownloader halfDl{&half2, fakeGet};
    uint8_t oneMoreByte = 0xEEu;
    FakeDlCtx extra{pkgV2, pkgV2Len, pkgV2Len + 1u, &oneMoreByte, 200u, true, false, STORE_OK, 0, 0, {0}};
    StoreDownloader extraDl{&extra, fakeGet};
    CHECK(!storeInstallItem(it2, finalUrl, fs, halfDl, hooks, rep) && rep.err == STORE_ERR_SIZE_MISMATCH);
    CHECK(!storeInstallItem(it2, finalUrl, fs, extraDl, hooks, rep) &&
          (rep.err == STORE_ERR_SIZE_MISMATCH || rep.err == STORE_ERR_TOO_LARGE));

    FakeDlCtx h404{pkgV2, pkgV2Len, pkgV2Len, nullptr, 404u, false, false, STORE_ERR_HTTP, 0, 0, {0}};
    StoreDownloader d404{&h404, fakeGet};
    CHECK(!storeInstallItem(it2, finalUrl, fs, d404, hooks, rep) && rep.err == STORE_ERR_HTTP);

    FakeDlCtx tout{pkgV2, pkgV2Len, pkgV2Len, nullptr, 0u, false, true, STORE_ERR_TIMEOUT, 0, 0, {0}};
    StoreDownloader dtout{&tout, fakeGet};
    CHECK(!storeInstallItem(it2, finalUrl, fs, dtout, hooks, rep) && rep.err == STORE_ERR_TIMEOUT);

    int beforeCalls = dl.calls;
    CHECK(!storeInstallItem(it2, "http://evil/a.elf", fs, downloader, hooks, rep) && dl.calls == beforeCalls);
    mfs.ready = false;
    CHECK(!storeInstallItem(it2, finalUrl, fs, downloader, hooks, rep) &&
          rep.err == STORE_ERR_SD_NOT_READY && dl.calls == beforeCalls);
    mfs.ready = true;
    hashMemFileHex(&mfs, t1, nowSha);
    CHECK(strEq(nowSha, pkgSha));

    // 卸载与恢复规则
    CHECK(storeUninstallPackage("hello_demo.elf", fs, rep));
    CHECK(!mExists(&mfs, t1));
    CHECK(!storeUninstallPackage("../outside.elf", fs, rep));
    CHECK(!storeUninstallPackage("x.elf.part", fs, rep));
    CHECK(storeRecoveryDecide(false, true, false) == PKG_REC_REMOVE_PART);
    CHECK(storeRecoveryDecide(false, false, true) == PKG_REC_RESTORE_BAK);
    CHECK(storeRecoveryDecide(true, true, true) == PKG_REC_REMOVE_PART_AND_BAK);
    CHECK(storeRecoveryDecide(true, false, false) == PKG_REC_NONE);

    // 本地导入（源在其它目录，保留源文件，自路径幂等）
    CHECK(storeImportLocal("/import_src/hello.elf", fs, hooks, rep) == false);  // 不存在
    memPutFile(&mfs, "/import_src/hello.elf", pkgBuf, pkgLen);
    CHECK(storeImportLocal("/import_src/hello.elf", fs, hooks, rep));
    CHECK(mExists(&mfs, "/import_src/hello.elf") && mExists(&mfs, t1));
    int wrBefore = mfs.writeCalls;
    CHECK(storeImportLocal(t1, fs, hooks, rep) && rep.kind == STORE_INST_SAME && mfs.writeCalls == wrBefore);
    CHECK(countSuffix(&mfs, ".part") == 0 && countSuffix(&mfs, ".bak") == 0);
  }
}

void runAllProductionSuites() {
  runAuthMatrix(sshAuthDecide, sshKeyPickApply);
  runPairMatrix(adbPairDecide);
  runMetaSuite();
  runIndexUrlSuite();
  runShaSuite();
  runMemVfsTxnSuite(storeInstallItem);
}

bool runOneMutant(const char* name) {
  int before = g_failures;
  if (strEq(name, "auth_fallback")) {
    runAuthMatrix(badAuthDecide, sshKeyPickApply);
  } else if (strEq(name, "pick_cancel_clear")) {
    runAuthMatrix(sshAuthDecide, badPickApply);
  } else if (strEq(name, "pair_invalid_direct")) {
    // 坏策略：5 位数字码当作直连处理
    auto badPair = [](const char* c) -> uint8_t {
      if (c && c[0] && c[0] != ' ' && c[1] && c[2] && c[3] && c[4] && !c[5] &&
          c[0] >= '0' && c[0] <= '9') return ADB_PAIR_DIRECT;
      return adbPairDecide(c);
    };
    runPairMatrix(badPair);
  } else if (strEq(name, "commit_no_sha")) {
    runMemVfsTxnSuite(badInstallNoSha);
  } else {
    writeStr("UNKNOWN_MUTANT ");
    writeStr(name);
    writeStr("\n");
    return false;
  }
  int caughtCount = g_failures - before;
  if (caughtCount > 0) {
    writeStr("MUTANT_CAUGHT ");
    writeStr(name);
    writeStr("\n");
    return true;
  }
  writeStr("MUTANT_SURVIVED ");
  writeStr(name);
  writeStr("\n");
  return false;
}

}  // namespace

#if defined(__XTENSA__)
extern "C" int harness_main(int argc, const char** argv) {
#else
int main(int argc, char** argv) {
#endif
  bool mutantMode = false;
  const char* oneMutant = nullptr;
  for (int i = 1; i < argc; ++i) {
    if (strcmp(argv[i], "--mutant") == 0) mutantMode = true;
    if (strcmp(argv[i], "--mutant-one") == 0 && i + 1 < argc) {
      mutantMode = true;
      oneMutant = argv[i + 1];
      ++i;
    }
  }

  if (mutantMode) {
    if (oneMutant) {
      bool ok = runOneMutant(oneMutant);
      return ok ? 0 : 1;
    }
    const char* names[4] = {"auth_fallback", "pick_cancel_clear", "pair_invalid_direct", "commit_no_sha"};
    int caught = 0;
    for (int i = 0; i < 4; ++i) if (runOneMutant(names[i])) ++caught;
    if (caught == 4) {
      writeStr("ALL_MUTANTS_CAUGHT 4\n");
      return 0;
    }
    writeStr("MUTANTS_MISSED ");
    writeInt(4 - caught);
    writeStr("\n");
    return 1;
  }

  runAllProductionSuites();
  if (g_failures == 0) {
    writeStr("CASES_PASSED ");
    writeInt((int)g_checks);
    writeStr(" META_CASES ");
    writeInt(g_metaCases);
    writeStr(" URL_CASES ");
    writeInt(g_urlCases);
    writeStr(" FUZZ_RUNS ");
    writeInt(g_fuzzRuns);
    writeStr(" ALL_OK\n");
  } else {
    writeStr("TESTS_FAILED ");
    writeInt(g_failures);
    writeStr("\n");
  }
  return g_failures ? 1 : 0;
}
