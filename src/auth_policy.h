#pragma once
#include <stdint.h>
#include <stddef.h>

// 纯 C++17 认证与配对策略：不依赖 Arduino，不持有全局可变状态。
enum SshAuthMethod : uint8_t { SSH_AUTH_PASS = 0, SSH_AUTH_KEY = 1 };
enum AuthAction : uint8_t { USE_PASSWORD = 0, USE_KEY = 1, REJECT = 2 };
enum AuthErr : uint8_t {
  AUTH_ERR_OK = 0,
  AUTH_ERR_EMPTY_PASSWORD = 1,
  AUTH_ERR_KEY_PATH_EMPTY = 2,
  AUTH_ERR_KEY_NOT_LOADED = 3,
  AUTH_ERR_METHOD_INVALID = 4,
  AUTH_ERR_COUNT = 5
};

struct AuthInput {
  uint8_t authMethod;
  bool hasPassword;
  bool hasKeyPath;
  bool keyLoaded;
};
struct AuthDecision {
  uint8_t action;
  uint8_t errCode;
};

AuthDecision sshAuthDecide(const AuthInput& in);
const char* authErrText(uint8_t errCode);
constexpr bool sshAuthMayFallbackToPassword() { return false; }

enum AdbPairAction : uint8_t { ADB_PAIR_DIRECT = 0, ADB_PAIR_RUN = 1, ADB_PAIR_INVALID = 2 };
uint8_t adbPairDecide(const char* code);
bool adbPairExtractCode(const char* code, char out6[7]);

enum SshKeyPickStatus : uint8_t {
  SSH_PICK_APPLIED = 0,
  SSH_PICK_UNCHANGED_CANCEL = 1,
  SSH_PICK_KEEP_OLD_BAD_KEY = 2
};
struct SshAuthKeyState {
  uint8_t authMethod;
  bool keyLoaded;
  char keyPath[128];
};

SshKeyPickStatus sshKeyPickApply(SshAuthKeyState& st, bool ok,
                                 const char* pickedPath, bool newKeyLoaded);
void sshAuthClearKey(SshAuthKeyState& st);
uint8_t sshAuthMigrateMethod(uint8_t nvsRaw, bool hasKeyPath);

static_assert(SSH_AUTH_PASS == 0 && SSH_AUTH_KEY == 1, "auth method values");
static_assert(USE_PASSWORD == 0 && USE_KEY == 1 && REJECT == 2, "auth action values");
static_assert(AUTH_ERR_OK == 0 && AUTH_ERR_COUNT > 1 && AUTH_ERR_COUNT <= 16,
              "auth err range");
static_assert(ADB_PAIR_DIRECT == 0 && ADB_PAIR_RUN == 1 && ADB_PAIR_INVALID == 2,
              "adb pair enum");
static_assert(sizeof(((SshAuthKeyState*)nullptr)->keyPath) == 128, "key path cap");
