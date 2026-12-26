#include "store.h"
#include "config.h"
#include "totp.h"
#include <SD_MMC.h>
#include <Preferences.h>
#include <vector>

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
  return s_sdReady;
}

bool sdRemount() {
  SD_MMC.end();
  delay(100);
  s_sdReady = mountTry(false);
  s_sdTried = true;
  return s_sdReady;
}

bool sdFormat() {
  Serial.println("[sd] formatting FAT32...");
  SD_MMC.end();
  delay(100);
  s_sdReady = mountTry(true);
  s_sdTried = true;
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

static String baseNameOf(const String& p) {
  int idx = p.lastIndexOf('/');
  return idx >= 0 ? p.substring(idx + 1) : p;
}

int sdList(const String& dir, SdEntry* out, int max, bool onlyDirs) {
  if (!s_sdReady) return 0;
  File d = SD_MMC.open(dir);
  if (!d || !d.isDirectory()) return 0;
  int n = 0;
  File f = d.openNextFile();
  while (f && n < max) {
    String p = f.path();
    String nm = baseNameOf(p);
    if (nm.length() == 0) nm = baseNameOf(String(f.name()));
    if (nm.length() && !nm.startsWith(".")) {
      bool isDir = f.isDirectory();
      if (!onlyDirs || isDir) {
        out[n].name = nm;
        out[n].isDir = isDir;
        out[n].size = isDir ? 0 : (uint32_t)f.size();
        n++;
      }
    }
    f.close();
    f = d.openNextFile();
  }
  d.close();
  sortEntries(out, n);
  return n;
}

bool sdReadText(const String& path, String& out, size_t maxBytes) {
  if (!s_sdReady) return false;
  File f = SD_MMC.open(path, FILE_READ);
  if (!f || f.isDirectory()) return false;
  out = "";
  out.reserve(min((size_t)f.size(), maxBytes) + 16);
  char buf[256];
  while (out.length() < maxBytes) {
    int n = f.read((uint8_t*)buf, sizeof(buf));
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
  if (!sdReady() || !sdReadText(String(SD_ROOT) + "totp.txt", txt, 8192) || txt.length() == 0) {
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
