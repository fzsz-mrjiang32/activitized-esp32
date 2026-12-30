#include "apps.h"
#include "ui.h"
#include "config.h"
#include "store.h"
#include "audio.h"
#include "keyboard.h"
#include <stdio.h>

static bool isTextFile(const String& n) {
  String l = n; l.toLowerCase();
  return l.endsWith(".txt") || l.endsWith(".md") || l.endsWith(".log") ||
         l.endsWith(".cfg") || l.endsWith(".ini") || l.endsWith(".csv") ||
         l.endsWith(".json");
}

static bool isMp3(const String& n) {
  String l = n; l.toLowerCase();
  return l.endsWith(".mp3");
}

static bool isSshKey(const String& n) {
  String l = n; l.toLowerCase();
  return l.endsWith(".pem") || l.endsWith(".key") || l.endsWith(".id_rsa") ||
         l == "id_ed25519" || l == "id_rsa" || l == "id_ecdsa";
}

bool g_selectSshKeyMode = false;
String g_selectedSshKeyPath;
bool g_sshKeyResultValid = false;

static String parentOf(const String& dir) {
  if (dir == SD_ROOT || dir.length() <= 1) return String(SD_ROOT);
  int i = dir.lastIndexOf('/');
  if (i <= 0) return String(SD_ROOT);
  return dir.substring(0, i);
}

static String joinPath(const String& dir, const String& name) {
  if (dir.endsWith("/")) return dir + name;
  return dir + "/" + name;
}

static void formatSize(uint32_t sz, char* out, size_t n) {
  if (sz >= 1024UL * 1024UL) snprintf(out, n, "%luM", (unsigned long)((sz + 1024UL * 512UL) / (1024UL * 1024UL)));
  else if (sz >= 1024UL) snprintf(out, n, "%luk", (unsigned long)((sz + 511UL) / 1024UL));
  else snprintf(out, n, "%luB", (unsigned long)sz);
}

// ================================ Files ================================
enum FileMode : uint8_t { FM_LIST, FM_TEXT };

struct FilesState {
  FileMode mode = FM_LIST;
  String cwd = SD_ROOT;
  SdEntry entries[32];
  int n = 0;
  int first = 0;
  String textTitle;
  String text;
  String notice;
  ScrollView view;
  bool needWrap = false;
};

static const int FL_ROWS = 6;
static const int FL_Y0 = 33;
static const int FL_RH = 24;

static void filesLoadDir(FilesState* s, const String& dir) {
  s->cwd = dir;
  s->n = 0;
  s->first = 0;
  s->notice = "";
  if (!sdReady()) return;
  if (dir != SD_ROOT) {
    s->entries[s->n].name = "..";
    s->entries[s->n].isDir = true;
    s->entries[s->n].size = 0;
    s->n++;
  }
  SdEntry tmp[30];
  int k = sdList(dir, tmp, 30);
  for (int i = 0; i < k && s->n < 32; i++) {
    if (g_selectSshKeyMode && !tmp[i].isDir && !isSshKey(tmp[i].name)) continue;
    s->entries[s->n++] = tmp[i];
  }
  if (s->n == (dir != SD_ROOT ? 1 : 0)) s->notice = "（空目录）";
}

static void* filesCreate() {
  FilesState* s = new FilesState();
  filesLoadDir(s, SD_ROOT);
  return s;
}

static void filesDestroy(void* p) { delete (FilesState*)p; }

static void filesOpenText(FilesState* s, const String& path, const String& title) {
  s->textTitle = title;
  s->text = "";
  if (!sdReadText(path, s->text, 12000)) s->text = "（读取失败）";
  if (s->text.length() == 0) s->text = "（空文件）";
  s->mode = FM_TEXT;
  s->view.reset();
  s->needWrap = true;
}

static void filesDraw(void* p, Canvas& c) {
  FilesState* s = (FilesState*)p;
  c.fillScreen(0);

  if (s->mode == FM_TEXT) {
    String t = txtEllipsize(c, s->textTitle, 186, TF_SMALL);
    txtDraw(c, 6, 27, t.c_str(), TF_SMALL);
    c.drawLine(0, 30, SCR_W - 1, 30, 1);
    if (s->needWrap) {
      s->view.wrap(c, s->text, 180, TF_BODY);
      s->needWrap = false;
    }
    s->view.draw(c, 8, 33, 192, 166, 20, TF_BODY);
    return;
  }

  // 列表模式
  String path = s->cwd;
  if (path.length() == 0) path = "/";
  String title = g_selectSshKeyMode ? String("选择密钥 ") + path : String("文件 ") + path;
  title = txtEllipsize(c, title, 186, TF_SMALL);
  txtDraw(c, 6, 27, title.c_str(), TF_SMALL);
  c.drawLine(0, 30, SCR_W - 1, 30, 1);

  if (!sdReady()) {
    txtCenter(c, SCR_W / 2, 96, "SD 卡未挂载", TF_MID);
    return;
  }

  int rowOff = 0;
  if (g_selectSshKeyMode) {
    txtDraw(c, 28, FL_Y0 + 17, "不使用密钥（密码登录）", TF_BODY);
    c.drawLine(8, FL_Y0 + FL_RH - 2, 192, FL_Y0 + FL_RH - 2, 1);
    rowOff = 1;
  }

  if (s->n == 0 && !g_selectSshKeyMode) {
    String nt = s->notice.length() ? s->notice : String("（空目录）");
    txtCenter(c, SCR_W / 2, 96, nt.c_str(), TF_BODY);
    return;
  }

  int vis = FL_ROWS - rowOff;
  for (int i = 0; i < vis; i++) {
    int idx = s->first + i;
    if (idx >= s->n) break;
    const SdEntry& en = s->entries[idx];
    int y = FL_Y0 + (i + rowOff) * FL_RH;
    // 文件夹/文件图标来自网络图标包，禁止手绘
    uiIconScaled(c, en.isDir ? IC_FOLDER : IC_FILE, 8, y + 5, 14);
    String name = en.name;
    if (en.isDir && name != "..") name += "/";
    int16_t reserve = en.isDir ? 6 : 34;
    String shown = txtEllipsize(c, name, 192 - 28 - reserve, TF_BODY);
    txtDraw(c, 28, y + 17, shown.c_str(), TF_BODY);
    if (!en.isDir) {
      char sz[12];
      formatSize(en.size, sz, sizeof(sz));
      txtRight(c, 194, y + 16, sz, TF_SMALL);
    }
    c.drawLine(8, y + FL_RH - 2, 192, y + FL_RH - 2, 1);
  }
  uiScrollBar(c, FL_Y0 + rowOff * FL_RH, vis * FL_RH, s->n, vis, s->first);
}

static bool filesTapList(FilesState* s, int16_t x, int16_t y) {
  if (!sdReady()) { s->notice = ""; return true; }
  if (y < FL_Y0 || y >= FL_Y0 + FL_ROWS * FL_RH) return false;
  int row = (y - FL_Y0) / FL_RH;
  if (g_selectSshKeyMode) {
    if (row == 0) {
      g_selectedSshKeyPath = "";
      g_sshKeyResultValid = true;
      g_selectSshKeyMode = false;
      mgr.pop();
      return true;
    }
    row -= 1;
  }
  int idx = s->first + row;
  if (idx < 0 || idx >= s->n) return false;
  SdEntry en = s->entries[idx];
  if (en.isDir) {
    filesLoadDir(s, en.name == ".." ? parentOf(s->cwd) : joinPath(s->cwd, en.name));
    return true;
  }
  String full = joinPath(s->cwd, en.name);
  if (g_selectSshKeyMode) {
    g_selectedSshKeyPath = full;
    g_sshKeyResultValid = true;
    g_selectSshKeyMode = false;
    mgr.pop();
    return true;
  }
  if (isMp3(en.name)) {
    musicPlay(full.c_str());
    mgr.push(&musicApp);
    return true;
  }
  if (isTextFile(en.name)) {
    filesOpenText(s, full, en.name);
    return true;
  }
  // 其他文件：也按文本预览（最多 12KB，控制字符会被过滤）
  filesOpenText(s, full, en.name);
  return true;
}

static bool filesEvent(void* p, const Event& e) {
  FilesState* s = (FilesState*)p;
  int vis = FL_ROWS - (g_selectSshKeyMode ? 1 : 0);
  int maxFirst = s->n > vis ? s->n - vis : 0;
  if (e.type == Event::BACK) {
    if (g_selectSshKeyMode) {
      g_selectSshKeyMode = false;
      g_selectedSshKeyPath = "";
      g_sshKeyResultValid = true;
      return true;
    }
    if (s->mode == FM_TEXT) {
      s->mode = FM_LIST;
      return true;
    }
    if (s->cwd != SD_ROOT) {
      filesLoadDir(s, parentOf(s->cwd));
      return true;
    }
    return false;
  }
  // SD 未挂载：点按 / BOOT 重新尝试挂载
  if (!sdReady()) {
    if (e.type == Event::TAP || e.type == Event::KEY) {
      sdRemount();
      filesLoadDir(s, s->cwd);
      return true;
    }
    return false;
  }
  if (e.type == Event::SWIPE) {
    if (s->mode == FM_TEXT) {
      s->view.scrollBy(e.dy < 0 ? 3 : -3);
    } else {
      int step = e.dy < 0 ? 3 : -3;
      s->first = constrain(s->first + step, 0, maxFirst);
    }
    return true;
  }
  if (e.type == Event::KEY || e.type == Event::KEY2) {
    int dir = (e.type == Event::KEY) ? -1 : 1;   // BOOT 向上翻，PWR 向下翻
    if (s->mode == FM_TEXT) {
      s->view.scrollBy(dir * 5);
    } else {
      int step = dir * 3;
      s->first = constrain(s->first + step, 0, maxFirst);
    }
    return true;
  }
  if (e.type == Event::TAP) {
    if (s->mode == FM_TEXT) {
      s->view.scrollBy(e.y > 110 ? 4 : -4);
      return true;
    }
    return filesTapList(s, e.x, e.y);
  }
  return false;
}

const App filesApp = {
  "files", filesCreate, filesDestroy, nullptr, nullptr,
  filesDraw, filesEvent, 0
};

// ================================ Reader ================================
struct ReaderState {
  ScrollView view;
  String text;
  bool wrapped = false;
};

static const char* kReaderFallback =
    "欢迎使用墨水电纸阅读器！\n\n"
    "把想要阅读的文本放到 SD 卡的 /readme.txt（FAT32 格式），重新打开本应用即可显示。\n\n"
    "操作方式：\n"
    "· 上下滑动：滚动画布\n"
    "· BOOT 单击：向下翻页\n"
    "· PWR 短按：向上翻页\n"
    "· BOOT 双击：返回\n\n"
    "SD 卡文件说明：\n"
    "· /totp.txt：身份验证器令牌，每行一个\n"
    "  示例：GitHub:JBSWY3DPEHPK3PXP\n"
    "  或 otpauth://totp/... 链接\n"
    "· /notes.txt：笔记应用保存的文件\n"
    "· *.mp3：音乐应用中可播放\n\n"
    "网络与时间：\n"
    "在 WiFi 应用中扫描并连接网络（支持中文热点名称），联网后自动 NTP 对时并写入 RTC，断电也能保留时间。\n\n"
    "天气：\n"
    "天气应用通过 Open-Meteo 获取实时天气与三天预报，点击城市名称可用中文输入法修改城市。\n\n"
    "音乐：\n"
    "音乐应用支持播放 SD 卡中的 MP3，也可在线搜索网易云音乐并流式播放。\n\n"
    "关机：\n"
    "长按 PWR 约 1.5 秒关机；电池供电时会释放电源锁存，彻底断电。\n";

static void* readerCreate() {
  ReaderState* s = new ReaderState();
  String t;
  if (sdReady() && sdReadText(actPath("readme.txt"), t, 12000) && t.length() > 0) {
    s->text = t;
  } else {
    s->text = kReaderFallback;
  }
  return s;
}

static void readerDestroy(void* p) { delete (ReaderState*)p; }

static void readerDraw(void* p, Canvas& c) {
  ReaderState* s = (ReaderState*)p;
  c.fillScreen(0);
  if (!s->wrapped) {
    s->view.wrap(c, s->text, 180, TF_BODY);
    s->wrapped = true;
  }
  s->view.draw(c, 8, 22, 192, 176, 20, TF_BODY);
}

static bool readerEvent(void* p, const Event& e) {
  ReaderState* s = (ReaderState*)p;
  if (e.type == Event::SWIPE) {
    s->view.scrollBy(e.dy < 0 ? 3 : -3);
    return true;
  }
  if (e.type == Event::TAP) {
    s->view.scrollBy(e.y > 100 ? 5 : -5);
    return true;
  }
  if (e.type == Event::KEY)  { s->view.scrollBy(-5); return true; }   // BOOT 向上
  if (e.type == Event::KEY2) { s->view.scrollBy(5);  return true; }   // PWR 向下
  return false;
}

const App readerApp = {
  "reader", readerCreate, readerDestroy, nullptr, nullptr,
  readerDraw, readerEvent, 0
};

// ================================ Notes ================================
static String s_notesFallback;

struct NotesState {
  String text;
  ScrollView view;
  bool wrapped = false;
  SoftKeyboard kb;
};

static void* notesCreate() {
  NotesState* s = new NotesState();
  String t;
  if (sdReady() && sdReadText(actPath("notes.txt"), t, 4000)) {
    s->text = t;
  } else if (s_notesFallback.length()) {
    s->text = s_notesFallback;
  } else {
    s->text = "点按屏幕开始编辑，支持中文拼音输入。\n内容保存在 SD 卡 /notes.txt";
  }
  // 去掉末尾换行避免多出空行
  s->text.trim();
  return s;
}

static void notesDestroy(void* p) { delete (NotesState*)p; }

static void notesDraw(void* p, Canvas& c) {
  NotesState* s = (NotesState*)p;
  c.fillScreen(0);
  if (s->kb.isOpen()) {
    s->kb.draw(c);
    return;
  }
  if (!s->wrapped) {
    s->view.wrap(c, s->text, 180, TF_BODY);
    s->wrapped = true;
  }
  s->view.draw(c, 8, 22, 192, 176, 20, TF_BODY);
}

static bool notesEvent(void* p, const Event& e) {
  NotesState* s = (NotesState*)p;
  if (s->kb.isOpen()) {
    int r = s->kb.handleEvent(e);
    if (r == 2) {
      s->text = String(s->kb.text());
      s->kb.close();
      s->wrapped = false;
      if (s->text.length() == 0) s->text = " ";
      bool ok = sdReady() && sdWriteText(actPath("notes.txt"), s->text);
      if (!ok) s_notesFallback = s->text;
      return true;
    }
    if (r < 0) { s->kb.close(); return true; }
    return r != 0;
  }
  if (e.type == Event::BACK) return false;
  if (e.type == Event::SWIPE) {
    s->view.scrollBy(e.dy < 0 ? 3 : -3);
    return true;
  }
  if (e.type == Event::KEY)  { s->view.scrollBy(-4); return true; }   // BOOT 向上
  if (e.type == Event::KEY2) { s->view.scrollBy(4);  return true; }   // PWR 向下
  if (e.type == Event::TAP) {
    String one = s->text;
    one.replace("\n", " ");
    s->kb.open("编辑笔记", one.c_str(), 120, false);
    return true;
  }
  return false;
}

const App notesApp = {
  "notes", notesCreate, notesDestroy, nullptr, nullptr,
  notesDraw, notesEvent, 0
};
