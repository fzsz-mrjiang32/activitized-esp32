#include "store.h"
#include "config.h"
#include "totp.h"
#include <SD_MMC.h>
#include <Preferences.h>
#include <vector>
#include <dirent.h>
#include <sys/stat.h>

static bool s_sdReady = false;
static bool s_sdTried = false;

static void sortEntries(SdEntry* a, int n) {
  // 目录在前，然后按名字不区分大小写
  for (int i = 1; i < n; i++) {
    SdEntry key = a[i];
    int j = i - 1;
    auto less = [](const SdEntry& x, const SdEntry& y) {
      if (x.isDir != y.isDir) return x.isDir;
      return strcasecmp(x.name.c_str(), y.name.c_str()) < 0;
    };
    while (j >= 0 && less(key, a[j])) {
      a[j + 1] = a[j];
      j--;
    }
    a[j + 1] = key;
  }
}

static bool mountTry(bool formatOnFail) {
  SD_MMC.setPins(PIN_SD_CLK, PIN_SD_CMD, PIN_SD_D0);
  static const int kFreqs[] = {20000, 10000, 4000, 1000, 400};
  for (int i = 0; i < 5; i++) {
    if (SD_MMC.begin(SD_MOUNT, true, formatOnFail && i == 4, kFreqs[i], 5)) {
      Serial.printf("[sd] mounted at %d kHz\n", kFreqs[i]);
      return true;
    }
    SD_MMC.end();
    delay(80);
  }
  return false;
}

bool sdBegin() {
  if (s_sdTried) return s_sdReady;
  s_sdTried = true;
  s_sdReady = mountTry(false);
  if (!s_sdReady) Serial.println("[sd] mount failed (FAT32 required; exFAT unsupported)");
  else actMigrate();
  return s_sdReady;
}

bool sdRemount() {
  SD_MMC.end();
  delay(100);
  s_sdReady = mountTry(false);
  s_sdTried = true;
  if (s_sdReady) actMigrate();
  return s_sdReady;
}

// 递归删除一个 POSIX 路径下的所有内容（含隐藏文件/目录）
static bool removeTree(const String& fsPath) {
  struct stat st;
  if (stat(fsPath.c_str(), &st) != 0) return false;
  if (S_ISDIR(st.st_mode)) {
    DIR* d = opendir(fsPath.c_str());
    if (!d) return false;
    std::vector<String> kids;
    struct dirent* de;
    while ((de = readdir(d)) != nullptr) {
      if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
      kids.push_back(fsPath + "/" + de->d_name);
    }
    closedir(d);
    for (const String& k : kids) removeTree(k);
    return rmdir(fsPath.c_str()) == 0;
  }
  return unlink(fsPath.c_str()) == 0;
}

bool sdFormat() {
  // Arduino ESP32 的 format_if_mount_failed 仅在“挂载失败”时才格式化，
  // 卡上文件仍可读时它什么都不会做（表现就是“格式化后文件还在”）。
  // 因此这里显式递归删除卡上全部内容，再重新挂载，确保空间真正释放。
  Serial.println("[sd] formatting (erase all files)...");
  if (!s_sdReady) {
    if (!sdBegin()) return false;
  }
  String root = String(SD_MOUNT) + "/";
  DIR* d = opendir(root.c_str());
  if (d) {
    std::vector<String> kids;
    struct dirent* de;
    while ((de = readdir(d)) != nullptr) {
      if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
      kids.push_back(root + de->d_name);
    }
    closedir(d);
    for (const String& k : kids) removeTree(k);
  }
  SD_MMC.end();
  delay(100);
  s_sdReady = mountTry(false);
  s_sdTried = true;
  if (s_sdReady) sdMkdir(ACT_ROOT);
  return s_sdReady;
}

bool sdReady() { return s_sdReady; }

const char* sdStatusText() {
  if (s_sdReady) return "SD 已挂载";
  return "SD 挂载失败（需 FAT32，不支持 exFAT）";
}

uint32_t sdSizeMB() {
  if (!s_sdReady) return 0;
  return (uint32_t)(SD_MMC.cardSize() / (1024ULL * 1024ULL));
}

uint32_t sdUsedMB() {
  if (!s_sdReady) return 0;
  return (uint32_t)(SD_MMC.usedBytes() / (1024ULL * 1024ULL));
}

bool sdExists(const String& path) {
  if (!s_sdReady) return false;
  return SD_MMC.exists(path);
}

bool sdMkdir(const String& path) {
  if (!s_sdReady) return false;
  return SD_MMC.mkdir(path);
}

bool sdRemove(const String& path) {
  if (!s_sdReady) return false;
  String fp = path.startsWith(SD_MOUNT) ? path : (String(SD_MOUNT) + path);
  struct stat st;
  if (stat(fp.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) {
    return rmdir(fp.c_str()) == 0;   // 空目录
  }
  return SD_MMC.remove(path);
}

bool sdRename(const String& from, const String& to) {
  if (!s_sdReady) return false;
  String a = from.startsWith(SD_MOUNT) ? from : (String(SD_MOUNT) + from);
  String b = to.startsWith(SD_MOUNT) ? to : (String(SD_MOUNT) + to);
  return rename(a.c_str(), b.c_str()) == 0;
}

String actPath(const String& rel) {
  String r = rel;
  while (r.startsWith("/")) r.remove(0, 1);
  return String(ACT_ROOT) + r;
}

void actMigrate() {
  if (!s_sdReady) return;
  String fsAct = String(ACT_FS_ROOT);
  // 已有 .act.data 目录则不迁移（用户数据目录已就位）
  struct stat st;
  if (stat(fsAct.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) {
    // 确保 cache 子目录存在
    struct stat cst;
    if (stat(ACT_CACHE_FS_ROOT, &cst) != 0) SD_MMC.mkdir(ACT_CACHE_DIR);
    return;
  }
  if (!SD_MMC.mkdir(ACT_DIR)) {
    Serial.println("[sd] mkdir /.act.data failed");
    return;
  }
  SD_MMC.mkdir(ACT_CACHE_DIR);
  Serial.println("[sd] migrating root files into /.act.data ...");
  String root = String(SD_MOUNT) + "/";
  DIR* d = opendir(root.c_str());
  if (!d) return;
  std::vector<String> kids;
  struct dirent* de;
  while ((de = readdir(d)) != nullptr) {
    const char* nm = de->d_name;
    if (!nm[0] || !strcmp(nm, ".") || !strcmp(nm, "..")) continue;
    if (!strcmp(nm, ".act.data")) continue;
    // 跳过卷标/系统目录
    if (!strcasecmp(nm, "System Volume Information") || !strcasecmp(nm, "$RECYCLE.BIN")) continue;
    kids.push_back(String(nm));
  }
  closedir(d);
  int moved = 0;
  for (const String& nm : kids) {
    String from = root + nm;
    String to = fsAct + "/" + nm;
    if (rename(from.c_str(), to.c_str()) == 0) moved++;
    else Serial.printf("[sd] migrate failed: %s\n", nm.c_str());
  }
  Serial.printf("[sd] migrated %d entries to /.act.data\n", moved);
}

// 用 POSIX opendir/readdir/stat 直接列目录：
// Arduino FS 的 File::openNextFile() 会为每个条目 new 一个 VFSFileImpl 并 fopen 一次，
// 既慢又会因 FATFS 返回 d_type=DT_UNKNOWN 而把整个目录的文件全部过滤掉
// （表现就是“SD 卡已挂载但看不到文件”）。
int sdList(const String& dir, SdEntry* out, int max, bool onlyDirs) {
  if (!s_sdReady || !out || max <= 0) return 0;
  String fd;
  if (dir.startsWith(SD_MOUNT)) fd = dir;
  else fd = String(SD_MOUNT) + (dir.startsWith("/") ? dir : (String("/") + dir));
  if (!fd.endsWith("/")) fd += "/";
  DIR* d = opendir(fd.c_str());
  if (!d) {
    Serial.printf("[sd] opendir failed: %s\n", fd.c_str());
    return 0;
  }
  int n = 0;
  struct dirent* de;
  while (n < max && (de = readdir(d)) != nullptr) {
    const char* nm = de->d_name;
    if (!nm || !nm[0]) continue;
    if (nm[0] == '.' && strcmp(nm, ".act.data")) continue;  // 仅显示统一数据目录
    String p = fd + nm;
    struct stat st;
    bool isDir = false;
    if (stat(p.c_str(), &st) == 0) {
      isDir = S_ISDIR(st.st_mode);
    } else if (de->d_type == DT_DIR || de->d_type == DT_REG) {
      isDir = (de->d_type == DT_DIR);
    } else {
      continue;
    }
    if (onlyDirs && !isDir) continue;
    out[n].name = nm;
    out[n].isDir = isDir;
    out[n].size = isDir ? 0 : (uint32_t)st.st_size;
    n++;
  }
  closedir(d);
  sortEntries(out, n);
  return n;
}

bool sdReadText(const String& path, String& out, size_t maxBytes) {
  if (!s_sdReady) return false;
  File f = SD_MMC.open(path, FILE_READ);
  if (!f || f.isDirectory()) return false;
  out = "";
  out.reserve(min((size_t)f.size(), maxBytes) + 16);
  char buf[1024];
  while (out.length() < maxBytes) {
    int want = (int)sizeof(buf);
    if ((int)(maxBytes - out.length()) < want) want = (int)(maxBytes - out.length());
    int n = f.read((uint8_t*)buf, want);
    if (n <= 0) break;
    for (int i = 0; i < n && out.length() < maxBytes; i++) {
      if (buf[i] == '\r') continue;
      if (buf[i] == '\t') { out += ' '; continue; }
      if ((uint8_t)buf[i] < 0x20 && buf[i] != '\n') continue;
      out += buf[i];
    }
  }
  f.close();
  return true;
}

bool sdWriteText(const String& path, const String& text) {
  if (!s_sdReady) return false;
  File f = SD_MMC.open(path, FILE_WRITE);
  if (!f) return false;
  size_t n = f.print(text);
  f.close();
  return n == text.length();
}

// ======================= TOTP 令牌 =======================
static std::vector<TotpItem> s_tokens;

static String trimStr(const String& s) {
  int a = 0, b = (int)s.length() - 1;
  while (a <= b && (s[a] == ' ' || s[a] == '\t')) a++;
  while (b >= a && (s[b] == ' ' || s[b] == '\t')) b--;
  return s.substring(a, b + 1);
}

static String urlDecode(String s) {
  s.replace("+", " ");
  String o;
  for (int i = 0; i < (int)s.length(); i++) {
    if (s[i] == '%' && i + 2 < (int)s.length()) {
      char h[3] = {s[i + 1], s[i + 2], 0};
      o += (char)strtol(h, nullptr, 16);
      i += 2;
    } else {
      o += s[i];
    }
  }
  return o;
}

static bool parseQuery(const String& q, const char* key, String& val) {
  String k = String(key) + "=";
  int i = q.indexOf(k);
  if (i < 0) return false;
  int start = i + k.length();
  int end = q.indexOf('&', start);
  if (end < 0) end = q.length();
  val = urlDecode(q.substring(start, end));
  return true;
}

static void addToken(const String& issuer, const String& secret, uint8_t digits, uint8_t period) {
  if (secret.length() < 8) return;
  if (s_tokens.size() >= 32) return;
  TotpItem it;
  it.issuer = issuer.length() ? issuer : String("TOKEN");
  it.secret = secret;
  it.secret.replace(" ", "");
  it.digits = digits;
  it.period = period;
  s_tokens.push_back(it);
}

static void loadDefaults() {
  s_tokens.clear();
  addToken("DEMO-A", "JBSWY3DPEHPK3PXP", 6, 30);
  addToken("DEMO-B", "GEZDGNBVGY3TQOJQ", 6, 30);
}

int totpLoadFromSD() {
  s_tokens.clear();
  String txt;
  if (!sdReady() || !sdReadText(actPath("totp.txt"), txt, 8192) || txt.length() == 0) {
    loadDefaults();
    return (int)s_tokens.size();
  }
  int pos = 0;
  while (pos < (int)txt.length()) {
    int nl = txt.indexOf('\n', pos);
    if (nl < 0) nl = txt.length();
    String line = trimStr(txt.substring(pos, nl));
    pos = nl + 1;
    if (line.length() == 0 || line.startsWith("#")) continue;
    if (line.startsWith("otpauth://")) {
      String secret, issuer, dig, per;
      int qm = line.indexOf('?');
      String query = qm >= 0 ? line.substring(qm + 1) : String("");
      String path = qm >= 0 ? line.substring(0, qm) : line;
      parseQuery(query, "secret", secret);
      parseQuery(query, "issuer", issuer);
      if (issuer.length() == 0) {
        int slash = path.lastIndexOf('/');
        issuer = urlDecode(path.substring(slash + 1));
      }
      uint8_t digits = 6, period = 30;
      if (parseQuery(query, "digits", dig)) digits = (uint8_t)constrain(dig.toInt(), 6, 8);
      if (parseQuery(query, "period", per)) period = (uint8_t)constrain(per.toInt(), 10, 120);
      addToken(issuer, secret, digits, period);
    } else {
      // Issuer:Secret 或 Issuer|Secret 或 Issuer,Secret
      int sep = -1;
      const char seps[] = {':', '|', ',', ';'};
      for (char ch : seps) {
        if (ch == 0) continue;
        int i = line.indexOf(ch);
        if (i > 0) { sep = i; break; }
      }
      if (sep > 0) {
        addToken(trimStr(line.substring(0, sep)), trimStr(line.substring(sep + 1)), 6, 30);
      } else {
        addToken("TOKEN", line, 6, 30);
      }
    }
  }
  if (s_tokens.empty()) loadDefaults();
  return (int)s_tokens.size();
}

int totpCount() { return (int)s_tokens.size(); }
const TotpItem* totpAt(int i) {
  if (i < 0 || i >= (int)s_tokens.size()) return nullptr;
  return &s_tokens[i];
}

// ======================= 密码 =======================
String authPinGet() {
  Preferences p;
  p.begin("auth", true);
  String v = p.getString("pin", "");
  p.end();
  return v;
}

void authPinSet(const String& pin) {
  Preferences p;
  p.begin("auth", false);
  p.putString("pin", pin);
  p.end();
}

void authPinClear() {
  Preferences p;
  p.begin("auth", false);
  p.remove("pin");
  p.end();
}
