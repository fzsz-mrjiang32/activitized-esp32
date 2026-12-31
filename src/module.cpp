#include "module.h"
#include "module_elf.h"
#include "store.h"
#include "config.h"
#include <SD_MMC.h>
#include <dirent.h>
#include <string.h>

static ActModuleInfo s_mods[ACT_MODULE_MAX];
static int s_modCount = 0;

uint32_t moduleCrc32(const uint8_t* data, size_t len) {
  static uint32_t tab[256];
  static bool init = false;
  if (!init) {
    for (uint32_t i = 0; i < 256; i++) {
      uint32_t c = i;
      for (int k = 0; k < 8; k++) c = (c & 1) ? (0xEDB88320U ^ (c >> 1)) : (c >> 1);
      tab[i] = c;
    }
    init = true;
  }
  uint32_t crc = 0xFFFFFFFFU;
  for (size_t i = 0; i < len; i++) crc = tab[(crc ^ data[i]) & 0xFF] ^ (crc >> 8);
  return crc ^ 0xFFFFFFFFU;
}

bool moduleVerify(const char* path, ActModuleHeader* out, String* err) {
  if (!sdReady()) { if (err) *err = "SD 未挂载"; return false; }
  File f = SD_MMC.open(path, FILE_READ);
  if (!f) { if (err) *err = "无法打开模块"; return false; }
  ActModuleHeader h;
  if (f.read((uint8_t*)&h, sizeof(h)) != (int)sizeof(h)) {
    f.close();
    if (err) *err = "模块头不完整";
    return false;
  }
  uint32_t sz = f.size();
  f.close();
  if (h.magic != ACT_MODULE_MAGIC) { if (err) *err = "magic 不匹配"; return false; }
  if (h.abiVersion != ACT_MODULE_ABI) { if (err) *err = "ABI 版本不支持"; return false; }
  if (h.imageSize != sz || sz < sizeof(h)) { if (err) *err = "模块尺寸不符"; return false; }
  if (h.name[sizeof(h.name) - 1] != 0) { if (err) *err = "模块名未终止"; return false; }
  // CRC 从头之后开始算
  f = SD_MMC.open(path, FILE_READ);
  if (!f) { if (err) *err = "无法重读模块"; return false; }
  f.seek(sizeof(h));
  uint32_t crc = 0xFFFFFFFFU;
  static uint32_t tab[256];
  static bool init = false;
  if (!init) {
    for (uint32_t i = 0; i < 256; i++) {
      uint32_t c = i;
      for (int k = 0; k < 8; k++) c = (c & 1) ? (0xEDB88320U ^ (c >> 1)) : (c >> 1);
      tab[i] = c;
    }
    init = true;
  }
  uint8_t buf[256];
  int got;
  while ((got = f.read(buf, sizeof(buf))) > 0) {
    for (int i = 0; i < got; i++) crc = tab[(crc ^ buf[i]) & 0xFF] ^ (crc >> 8);
  }
  f.close();
  crc ^= 0xFFFFFFFFU;
  if (crc != h.crc32) { if (err) *err = "CRC 校验失败"; return false; }
  if (out) *out = h;
  return true;
}

void modulesScan() {
  s_modCount = 0;
  if (!sdReady()) return;
  String dir = String(ACT_FS_ROOT) + "/modules";
  DIR* d = opendir(dir.c_str());
  if (!d) return;
  struct dirent* de;
  while ((de = readdir(d)) != nullptr && s_modCount < ACT_MODULE_MAX) {
    const char* n = de->d_name;
    size_t l = strlen(n);
    if (l < 5) continue;
    bool is_bin = strcasecmp(n + l - 4, ".bin") == 0;
    bool is_elf = strcasecmp(n + l - 4, ".elf") == 0;
    if (!is_bin && !is_elf) continue;

    if (is_bin) {
      String full = dir + "/" + n;
      ActModuleHeader h;
      if (!moduleVerify(full.c_str(), &h, nullptr)) continue;
      ActModuleInfo& info = s_mods[s_modCount++];
      memset(&info, 0, sizeof(info));
      info.hdr = h;
      strncpy(info.path, full.c_str(), sizeof(info.path) - 1);
      info.path[sizeof(info.path) - 1] = 0;
      info.format = ACT_MODULE_FORMAT_BIN;
      info.verified = 1;
      info.fileSize = h.imageSize;
      strncpy(info.note, "ACTM 已校验", sizeof(info.note) - 1);
      info.note[sizeof(info.note) - 1] = 0;
      Serial.printf("[module] %s v%s kind=%u (verified)\n",
                    h.name, h.version, (unsigned)h.kind);
    } else {
      // .elf 独立路径：只读预检与展示，绝不伪造 ACTM 头或调用执行接口
      String app_path = String(ACT_MODULE_DIR) + n;
      ActModuleInfo& info = s_mods[s_modCount++];
      memset(&info, 0, sizeof(info));
      strncpy(info.path, app_path.c_str(), sizeof(info.path) - 1);
      info.path[sizeof(info.path) - 1] = 0;
      info.format = ACT_MODULE_FORMAT_ELF;
      uint32_t fsz = 0;
      String why;
      bool ok = elfModuleInspectFile(app_path.c_str(), &fsz, why);
      info.verified = ok ? 1 : 0;
      info.fileSize = fsz;
      strncpy(info.note, ok ? "ELF 校验通过" : why.c_str(), sizeof(info.note) - 1);
      info.note[sizeof(info.note) - 1] = 0;
      Serial.printf("[module] %s elf size=%lu verified=%u\n",
                    n, (unsigned long)fsz, (unsigned)info.verified);
    }
  }
  closedir(d);
}

int modulesCount() { return s_modCount; }

const ActModuleInfo& modulesAt(int i) {
  static const ActModuleInfo kEmpty{};
  return (i >= 0 && i < s_modCount) ? s_mods[i] : kEmpty;
}
