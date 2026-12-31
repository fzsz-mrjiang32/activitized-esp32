#include "auth_policy.h"

namespace {

bool isSpace(char c) {
  return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

void copyBounded(char* dst, size_t cap, const char* src, size_t n) {
  if (!dst || cap == 0) return;
  size_t take = n < cap - 1 ? n : cap - 1;
  for (size_t i = 0; i < take; ++i) dst[i] = src[i];
  dst[take] = '\0';
}

}  // namespace

AuthDecision sshAuthDecide(const AuthInput& in) {
  AuthDecision d{REJECT, AUTH_ERR_METHOD_INVALID};
  if (in.authMethod == SSH_AUTH_PASS) {
    if (in.hasPassword) {
      d.action = USE_PASSWORD;
      d.errCode = AUTH_ERR_OK;
    } else {
      d.action = REJECT;
      d.errCode = AUTH_ERR_EMPTY_PASSWORD;
    }
    return d;
  }
  if (in.authMethod == SSH_AUTH_KEY) {
    if (!in.hasKeyPath) {
      d.action = REJECT;
      d.errCode = AUTH_ERR_KEY_PATH_EMPTY;
    } else if (!in.keyLoaded) {
      d.action = REJECT;
      d.errCode = AUTH_ERR_KEY_NOT_LOADED;
    } else {
      d.action = USE_KEY;
      d.errCode = AUTH_ERR_OK;
    }
    return d;
  }
  return d;
}

const char* authErrText(uint8_t errCode) {
  switch (errCode) {
    case AUTH_ERR_OK: return "";
    case AUTH_ERR_EMPTY_PASSWORD: return "密码为空";
    case AUTH_ERR_KEY_PATH_EMPTY: return "私钥未加载或格式不支持（未选择私钥路径）";
    case AUTH_ERR_KEY_NOT_LOADED: return "私钥未加载或格式不支持";
    case AUTH_ERR_METHOD_INVALID: return "认证方式配置无效";
    default: return "认证参数错误";
  }
}

uint8_t adbPairDecide(const char* code) {
  if (!code) return ADB_PAIR_DIRECT;
  const char* s = code;
  while (*s && isSpace(*s)) ++s;
  const char* end = s;
  while (*end) ++end;
  while (end > s && isSpace(end[-1])) --end;
  size_t n = (size_t)(end - s);
  if (n == 0) return ADB_PAIR_DIRECT;
  if (n != 6) return ADB_PAIR_INVALID;
  for (size_t i = 0; i < 6; ++i) {
    if (s[i] < '0' || s[i] > '9') return ADB_PAIR_INVALID;
  }
  return ADB_PAIR_RUN;
}

bool adbPairExtractCode(const char* code, char out6[7]) {
  if (!out6) return false;
  out6[0] = '\0';
  if (adbPairDecide(code) != ADB_PAIR_RUN) return false;
  const char* s = code;
  while (*s && isSpace(*s)) ++s;
  for (int i = 0; i < 6; ++i) out6[i] = s[i];
  out6[6] = '\0';
  return true;
}

SshKeyPickStatus sshKeyPickApply(SshAuthKeyState& st, bool ok,
                                 const char* pickedPath, bool newKeyLoaded) {
  if (!ok || !pickedPath || pickedPath[0] == '\0') {
    return SSH_PICK_UNCHANGED_CANCEL;
  }
  size_t n = 0;
  while (n < sizeof(st.keyPath) && pickedPath[n]) ++n;
  if (n == 0 || n >= sizeof(st.keyPath) || !newKeyLoaded) {
    return SSH_PICK_KEEP_OLD_BAD_KEY;
  }
  copyBounded(st.keyPath, sizeof(st.keyPath), pickedPath, n);
  st.keyLoaded = true;
  st.authMethod = SSH_AUTH_KEY;
  return SSH_PICK_APPLIED;
}

void sshAuthClearKey(SshAuthKeyState& st) {
  st.keyPath[0] = '\0';
  st.keyLoaded = false;
  st.authMethod = SSH_AUTH_PASS;
}

uint8_t sshAuthMigrateMethod(uint8_t nvsRaw, bool hasKeyPath) {
  if (nvsRaw == SSH_AUTH_PASS || nvsRaw == SSH_AUTH_KEY) return nvsRaw;
  return hasKeyPath ? (uint8_t)SSH_AUTH_KEY : (uint8_t)SSH_AUTH_PASS;
}
