#include "apps.h"
#include "ui.h"
#include "config.h"
#include "net.h"
#include "store.h"
#include "online.h"
#include "keyboard.h"
#include "httpcache.h"
#include "imap.h"
#include "component.h"
#include <Preferences.h>
#include <SD_MMC.h>
#include <WiFi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

// ============================== 公共 ==============================
static const int TB_X1 = 4, TB_X2 = 68, TB_Y = 18, TB_W = 60, TB_H = 24;
COMPONENT_ASSERT_TOUCHABLE(TB_W, TB_H);

static bool freshSince(uint32_t sinceMs, uint32_t ttlMs) {
  uint32_t now = millis();
  return now >= sinceMs && (now - sinceMs) < ttlMs;
}

static void drawTopButtons(Canvas& c, Button* b1, Button* b2) {
  if (b1) b1->draw(c, false);
  if (b2) b2->draw(c, false);
}

// ============================== GitHub 动态 ==============================
// HTTPS + SD 持久化缓存/状态：
//   /github.txt        user\n<token>\n（token 为空即匿名，填写 PAT 后限流 5000 次/时）
//   /github_state.txt  user\npages\n（已加载页数，重启后继续往下翻）
//   /github_cache.txt  已加载事件（每行 | 分隔，离线兜底，最多 180 条）
// API: https://api.github.com/users/<user>/events/public?per_page=20&page=N
// 支持向下连续翻页、点按查看详情、Token 登录；所有缓存与状态均写 SD 卡。
enum GhPhase : uint8_t {
  GH_LOAD, GH_IDLE, GH_LOAD_MORE, GH_ERR, GH_DETAIL,
  GH_REPOS_LOAD, GH_REPOS, GH_REPO_LOAD, GH_REPO, GH_FILE_LOAD, GH_FILE
};

struct GhItem {
  String type;     // 中文类型
  String rawType;
  String repo;
  String when;
  String actor;
  String title;    // payload 摘要（提交信息 / 标题 / 正文）
  String detail;   // 详情文本
};

struct GhRepo {
  String name;     // owner/repo
  String desc;
  String lang;
  int stars = 0;
  String branch;
};

struct GhFile {
  String name;
  String path;
  bool isDir = false;
  int size = 0;
};

struct GithubState {
  String user, token;
  String err;
  GhPhase phase = GH_LOAD;
  bool force = false;
  bool more = true;              // 是否还有下一页
  GhItem items[180];
  int n = 0;
  int first = 0;
  int pages = 0;
  int detailIdx = -1;
  ScrollView detailView;
  bool detailWrapped = false;
  // 仓库浏览
  GhRepo repos[30];
  int repoN = 0, repoFirst = 0;
  GhRepo curRepo;
  String curPath;                // 当前浏览的仓库子目录（空=根目录）
  GhFile files[30];
  int fileN = 0, fileFirst = 0;
  String fileContent;
  String pendingFile;            // 待读取文件路径
  ScrollView contentView;
  bool contentWrapped = false;
  SoftKeyboard kb;
  int editField = 0;             // 0=用户名
  Button* btnRefresh = nullptr;
  Button* btnRepos = nullptr;
  Button* btnUser = nullptr;
};

static const int GH_BTN_W = 60, GH_BTN_X[3] = {4, 70, 136};
static const int GH_Y0 = 60, GH_RH = 34, GH_ROWS = 4;
static const int GH_MAX_PAGES = 9;
static const char* kGhCfgFile = "/.act.data/github.txt";
static const char* kGhStateFile = "/.act.data/github_state.txt";
static const char* kGhCacheFile = "/.act.data/github_cache.txt";
COMPONENT_ASSERT_TOUCHABLE(GH_BTN_W, TB_H);

static const char* ghTypeCn(const String& t) {
  if (t == "PushEvent") return "推送";
  if (t == "IssuesEvent") return "议题";
  if (t == "IssueCommentEvent") return "评论";
  if (t == "PullRequestEvent") return "PR";
  if (t == "PullRequestReviewEvent") return "评审";
  if (t == "PullRequestReviewCommentEvent") return "评PR";
  if (t == "WatchEvent") return "标星";
  if (t == "ForkEvent") return "派生";
  if (t == "CreateEvent") return "创建";
  if (t == "DeleteEvent") return "删除";
  if (t == "ReleaseEvent") return "发布";
  if (t == "PublicEvent") return "公开";
  if (t == "MemberEvent") return "成员";
  return "动态";
}

// ---- SD 配置 / 状态 / 缓存（Token 一律从 /.act.data/github.txt 读取，禁止手填） ----
static void ghLoadCfg(GithubState* s) {
  s->user = "torvalds";
  s->token = "";
  String cfg;
  if (sdReadText(kGhCfgFile, cfg, 1024)) {
    int nl = cfg.indexOf('\n');
    String u = (nl >= 0) ? cfg.substring(0, nl) : cfg;
    String t = (nl >= 0) ? cfg.substring(nl + 1) : String("");
    u.trim(); t.trim();
    if (u.length()) s->user = u;
    s->token = t;
  }
}

static void ghSaveCfg(GithubState* s) {
  // 仅保存用户名；token 始终来自卡文件，不写入 NVS
  if (sdReady()) sdWriteText(kGhCfgFile, s->user + "\n" + s->token + "\n");
}

static void ghLoadState(GithubState* s) {
  String st;
  if (!sdReadText(kGhStateFile, st, 256)) return;
  int nl = st.indexOf('\n');
  String u = (nl >= 0) ? st.substring(0, nl) : st;
  u.trim();
  if (u == s->user && nl >= 0) {
    s->pages = constrain(st.substring(nl + 1).toInt(), 0, GH_MAX_PAGES);
  }
}

static void ghSaveState(GithubState* s) {
  if (sdReady()) sdWriteText(kGhStateFile, s->user + "\n" + String(s->pages) + "\n");
}

static String ghCell(const String& s) {
  String o;
  o.reserve(s.length());
  for (int i = 0; i < (int)s.length(); i++) {
    char c = s[i];
    if (c == '|' || c == '\n' || c == '\r') o += ' ';
    else o += c;
  }
  return o;
}

static void ghSaveCache(GithubState* s) {
  if (!sdReady()) return;
  String out;
  for (int i = 0; i < s->n; i++) {
    const GhItem& it = s->items[i];
    out += ghCell(it.type) + '|' + ghCell(it.rawType) + '|' + ghCell(it.repo) + '|' +
           ghCell(it.when) + '|' + ghCell(it.actor) + '|' + ghCell(it.title) + '|' +
           ghCell(it.detail) + '\n';
  }
  sdWriteText(kGhCacheFile, out);
}

static void ghBuildDetail(GhItem& it) {
  String d = "类型: " + it.type + "\n";
  if (it.repo.length()) d += "仓库: " + it.repo + "\n";
  if (it.actor.length()) d += "用户: " + it.actor + "\n";
  if (it.when.length()) d += "时间: " + it.when + "\n";
  if (it.title.length()) d += "摘要: " + it.title + "\n";
  if (it.repo.length()) d += "https://github.com/" + it.repo + "\n";
  it.detail = d;
}

static int ghLoadCache(GithubState* s) {
  String txt;
  if (!sdReadText(kGhCacheFile, txt, 40000) || txt.length() == 0) return 0;
  int n = 0;
  int p = 0;
  while (n < 180 && p < (int)txt.length()) {
    int nl = txt.indexOf('\n', p);
    if (nl < 0) nl = txt.length();
    String line = txt.substring(p, nl);
    p = nl + 1;
    if (line.length() == 0) continue;
    String f[7];
    int cur = 0, start = 0;
    for (int i = 0; i <= (int)line.length() && cur < 7; i++) {
      if (i == (int)line.length() || line[i] == '|') {
        f[cur++] = line.substring(start, i);
        start = i + 1;
      }
    }
    if (cur < 7 || f[1].length() == 0) continue;
    GhItem& it = s->items[n];
    it.type = f[0]; it.rawType = f[1]; it.repo = f[2]; it.when = f[3];
    it.actor = f[4]; it.title = f[5]; it.detail = f[6];
    if (it.detail.length() == 0) ghBuildDetail(it);
    n++;
  }
  return n;
}

// ---- JSON 解析（深度感知，避免嵌套同名字段串扰） ----
static int ghFindKey(const String& s, int a, int b, const char* key, int depthWant) {
  int depth = 0;
  bool inStr = false, esc = false;
  String pat = String("\"") + key + "\"";
  int kl = pat.length();
  for (int i = a; i < b; i++) {
    char c = s[i];
    if (inStr) {
      if (esc) { esc = false; continue; }
      if (c == '\\') { esc = true; continue; }
      if (c == '"') inStr = false;
      continue;
    }
    if (c == '"') {
      if (depth == depthWant && i + kl <= b && s.substring(i, i + kl) == pat) {
        int k = i + kl;
        while (k < b && (s[k] == ' ' || s[k] == '\t')) k++;
        if (k < b && s[k] == ':') return i;
      }
      inStr = true;
      continue;
    }
    if (c == '{' || c == '[') depth++;
    else if (c == '}' || c == ']') depth--;
  }
  return -1;
}

static String ghStrAfter(const String& s, int keyPos, int b) {
  // keyPos 是 ghFindKey 返回的 key 起始引号位置（例如 "type":"PushEvent" 的第一个 "）
  int p = keyPos;
  if (p >= b || s[p] != '"') return "";
  p++;                                   // 跳过 key 起始引号
  while (p < b && s[p] != '"') {         // 跳过 key 名本身（含转义）
    if (s[p] == '\\') p++;
    p++;
  }
  if (p >= b) return "";
  p++;                                   // 跳过 key 结束引号
  while (p < b && (s[p] == ':' || s[p] == ' ' || s[p] == '\t')) p++;
  if (p >= b || s[p] != '"') return "";  // 只解析字符串值
  p++;                                   // 跳过 value 起始引号
  String out;
  while (p < b) {
    char c = s[p++];
    if (c == '"') break;
    if (c == '\\' && p < b) {
      char e = s[p++];
      if (e == 'n' || e == 't') out += ' ';
      else if (e == 'r') continue;
      else out += e;
    } else out += c;
  }
  return out;
}

static String ghField(const String& s, int a, int b, const char* key, int depthWant) {
  int k = ghFindKey(s, a, b, key, depthWant);
  return k < 0 ? String("") : ghStrAfter(s, k, b);
}

static int ghParseEvents(const String& body, GhItem* out, int max, int pageOffset) {
  // 找到顶层事件数组的 '['
  int arr = -1;
  for (int i = 0; i < (int)body.length(); i++) {
    if (body[i] == '[') { arr = i; break; }
  }
  if (arr < 0) return 0;
  int n = 0, depth = 0, objStart = -1;
  bool inStr = false, esc = false;
  for (int i = arr; i < (int)body.length() && n < max; i++) {
    char c = body[i];
    if (inStr) {
      if (esc) { esc = false; continue; }
      if (c == '\\') { esc = true; continue; }
      if (c == '"') inStr = false;
      continue;
    }
    if (c == '"') { inStr = true; continue; }
    if (c == '{') {
      if (depth == 0) objStart = i;
      depth++;
    } else if (c == '}') {
      depth--;
      if (depth == 0 && objStart >= 0) {
        int a = objStart, b = i + 1;
        String rawType = ghField(body, a, b, "type", 1);
        if (rawType.length()) {
          GhItem& it = out[n];
          it.rawType = rawType;
          it.type = ghTypeCn(rawType);
          // 定位嵌套对象（如 "repo":{...} / "actor":{...} / "payload":{...}）的起止范围
          auto nestedObj = [&](int keyPos, const char* key, int& oa, int& ob) {
            oa = keyPos; ob = b;
            int klen = (int)strlen(key) + 2;
            for (int q = keyPos + klen; q < b; q++) {
              if (body[q] == '{') { oa = q; break; }
              if (body[q] == '}' || body[q] == ',') return false;
            }
            if (body[oa] != '{') return false;
            int d2 = 0;
            for (int q = oa; q < b; q++) {
              if (body[q] == '{') d2++;
              else if (body[q] == '}') { d2--; if (d2 == 0) { ob = q + 1; break; } }
            }
            return true;
          };
          int rp = ghFindKey(body, a, b, "repo", 1);
          if (rp >= 0) {
            int ra, rb;
            if (nestedObj(rp, "repo", ra, rb)) it.repo = ghField(body, ra, rb, "name", 1);
          }
          int at = ghFindKey(body, a, b, "actor", 1);
          if (at >= 0) {
            int aa, ab;
            if (nestedObj(at, "actor", aa, ab)) it.actor = ghField(body, aa, ab, "login", 1);
          }
          String created = ghField(body, a, b, "created_at", 1);
          // "2026-12-30T12:23:45Z" -> "12-30 12:23"
          if (created.length() >= 16) {
            it.when = created.substring(5, 10) + " " + created.substring(11, 16);
          } else it.when = created;
          // payload 摘要：PushEvent 取 commits[0].message（如 "feat: xxx"），
          // 其余取 payload.message / title / body / ref / action
          int pk = ghFindKey(body, a, b, "payload", 1);
          String title;
          if (pk >= 0) {
            int ps, pe;
            if (nestedObj(pk, "payload", ps, pe)) {
              int ck = ghFindKey(body, ps, pe, "commits", 1);
              if (ck >= 0) {
                int cs = -1, ce = pe;
                for (int q = ck + 9; q < pe; q++) {
                  if (body[q] == '{') { cs = q; break; }
                  if (body[q] == ']') break;
                }
                if (cs >= 0) {
                  int d2 = 0;
                  for (int q = cs; q < pe; q++) {
                    if (body[q] == '{') d2++;
                    else if (body[q] == '}') { d2--; if (d2 == 0) { ce = q + 1; break; } }
                  }
                  title = ghField(body, cs, ce, "message", 1);
                }
              }
              static const char* keys[] = {"message", "title", "body", "ref", "action"};
              for (int ki = 0; ki < 5 && title.length() == 0; ki++) {
                title = ghField(body, ps, pe, keys[ki], 1);
              }
            }
          }
          if (title.length() > 120) title = title.substring(0, 120);
          title.replace('\n', ' ');
          it.title = title;
          ghBuildDetail(it);
          n++;
        }
        objStart = -1;
      }
    }
  }
  (void)pageOffset;
  return n;
}

static void ghFetchPage(GithubState* s, int page, bool append) {
  if (!netConnected()) {
    if (s->n == 0) { s->err = "未连接 WiFi（可查看 SD 缓存）"; s->phase = GH_ERR; }
    else { s->phase = GH_IDLE; }
    return;
  }
  String url = String("https://api.github.com/users/") + urlEncode(s->user) +
               "/events/public?per_page=20&page=" + String(page);
  String headers = "User-Agent: Activitized-ePaper\nAccept: application/vnd.github+json\n";
  if (s->token.length()) headers += "Authorization: Bearer " + s->token + "\n";
  String body;
  int code = 0;
  bool ok = httpGetCached(url, headers, 300UL * 1000UL, body, s->force, &code);
  s->force = false;
  if (!ok) {
    if (code == 404) s->err = String("用户不存在: ") + s->user;
    else if (code == 401 || code == 403) s->err = "未授权或 API 限流（检查 Token）";
    else if (code == 0) s->err = "HTTPS 连接失败";
    else { char eb[32]; snprintf(eb, sizeof(eb), "请求失败 HTTP %d", code); s->err = eb; }
    s->phase = (s->n > 0 && append) ? GH_IDLE : GH_ERR;
    if (append) s->more = false;
    return;
  }
  int cap = 180 - (append ? s->n : 0);
  if (cap < 0) cap = 0;
  GhItem tmp[20];
  int got = ghParseEvents(body, tmp, 20, page);
  if (!append) s->n = 0;
  for (int i = 0; i < got && s->n < 180; i++) s->items[s->n++] = tmp[i];
  s->pages = page;
  s->more = (got == 20 && s->n < 180 && page < GH_MAX_PAGES);
  s->err = "";
  s->phase = GH_IDLE;
  ghSaveState(s);
  ghSaveCache(s);
  Serial.printf("[github] page=%d +%d total=%d more=%d\n", page, got, s->n, (int)s->more);
}

// 读取 JSON 对象范围内的数值字段（如 stargazers_count / size）
static int ghNumField(const String& s, int a, int b, const char* key, int depthWant) {
  int k = ghFindKey(s, a, b, key, depthWant);
  if (k < 0) return 0;
  int kl = (int)strlen(key) + 2;
  int p = k + kl;
  while (p < b && (s[p] == ' ' || s[p] == '\t' || s[p] == ':')) p++;
  int v = 0;
  while (p < b && s[p] >= '0' && s[p] <= '9') { v = v * 10 + (s[p] - '0'); p++; }
  return v;
}

// 遍历顶层数组内的每个对象，回调处理 [a,b)
template <typename Fn>
static void ghEachObj(const String& body, Fn fn, int max) {
  int arr = -1;
  for (int i = 0; i < (int)body.length(); i++) {
    if (body[i] == '[') { arr = i; break; }
  }
  if (arr < 0) return;
  int n = 0, depth = 0, objStart = -1;
  bool inStr = false, esc = false;
  for (int i = arr; i < (int)body.length() && n < max; i++) {
    char c = body[i];
    if (inStr) {
      if (esc) { esc = false; continue; }
      if (c == '\\') { esc = true; continue; }
      if (c == '"') inStr = false;
      continue;
    }
    if (c == '"') { inStr = true; continue; }
    if (c == '{') { if (depth == 0) objStart = i; depth++; }
    else if (c == '}') {
      depth--;
      if (depth == 0 && objStart >= 0) {
        fn(objStart, i + 1);
        n++;
        objStart = -1;
      }
    }
  }
}

static String ghApiHeaders(GithubState* s) {
  String h = "User-Agent: Activitized-ePaper\nAccept: application/vnd.github+json\n";
  if (s->token.length()) h += "Authorization: Bearer " + s->token + "\n";
  return h;
}

// 拉取用户仓库列表
static void ghFetchRepos(GithubState* s) {
  if (!netConnected()) { s->err = "未连接 WiFi（可查看 SD 缓存）"; s->phase = GH_ERR; return; }
  String url = String("https://api.github.com/users/") + urlEncode(s->user) +
               "/repos?sort=updated&per_page=30";
  String body;
  int code = 0;
  bool ok = httpGetCached(url, ghApiHeaders(s), 600UL * 1000UL, body, s->force, &code);
  s->force = false;
  if (!ok) {
    char eb[40]; snprintf(eb, sizeof(eb), "仓库获取失败 HTTP %d", code);
    s->err = eb; s->phase = GH_REPOS; return;
  }
  s->repoN = 0; s->repoFirst = 0;
  ghEachObj(body, [&](int a, int b) {
    GhRepo& r = s->repos[s->repoN];
    r.name = ghField(body, a, b, "full_name", 1);
    r.desc = ghField(body, a, b, "description", 1);
    r.lang = ghField(body, a, b, "language", 1);
    r.stars = ghNumField(body, a, b, "stargazers_count", 1);
    r.branch = ghField(body, a, b, "default_branch", 1);
    if (r.branch.length() == 0) r.branch = "main";
    if (r.name.length()) s->repoN++;
  }, 30);
  s->err = "";
  s->phase = GH_REPOS;
}

// 拉取仓库详情 + 根目录文件列表
static void ghFetchRepo(GithubState* s, const GhRepo& repo) {
  if (!netConnected()) { s->err = "未连接 WiFi"; s->phase = GH_REPO; return; }
  s->curRepo = repo;
  String url = String("https://api.github.com/repos/") + repo.name;
  String body;
  int code = 0;
  if (httpGetCached(url, ghApiHeaders(s), 600UL * 1000UL, body, s->force, &code)) {
    s->curRepo.desc = ghField(body, 0, body.length(), "description", 1);
    s->curRepo.lang = ghField(body, 0, body.length(), "language", 1);
    s->curRepo.stars = ghNumField(body, 0, body.length(), "stargazers_count", 1);
    String br = ghField(body, 0, body.length(), "default_branch", 1);
    if (br.length()) s->curRepo.branch = br;
  }
  s->force = false;
  String curl = String("https://api.github.com/repos/") + repo.name + "/contents/";
  if (s->curPath.length()) curl += s->curPath;   // path 来自 API，保留 '/' 层级
  curl += "?ref=" + urlEncode(s->curRepo.branch);
  String cbody;
  code = 0;
  if (httpGetCached(curl, ghApiHeaders(s), 600UL * 1000UL, cbody, false, &code)) {
    s->fileN = 0; s->fileFirst = 0;
    ghEachObj(cbody, [&](int a, int b) {
      GhFile& f = s->files[s->fileN];
      f.name = ghField(cbody, a, b, "name", 1);
      f.path = ghField(cbody, a, b, "path", 1);
      String tp = ghField(cbody, a, b, "type", 1);
      f.isDir = (tp == "dir");
      f.size = ghNumField(cbody, a, b, "size", 1);
      if (f.name.length()) s->fileN++;
    }, 30);
  }
  s->err = "";
  s->phase = GH_REPO;
}

// 读取仓库文本文件
static void ghFetchFile(GithubState* s, const GhFile& f) {
  if (!netConnected()) { s->err = "未连接 WiFi"; s->phase = GH_REPO; return; }
  String url = String("https://raw.githubusercontent.com/") + s->curRepo.name + "/" +
               urlEncode(s->curRepo.branch) + "/" + f.path;
  String body;
  int code = 0;
  String h = ghApiHeaders(s);
  bool ok = httpsGetRaw(url, h, body, &code, 8000);
  s->fileContent = ok ? body.substring(0, 12000) : String("（读取失败，可能是二进制或大文件）");
  if (ok && body.length() == 0) s->fileContent = "（空文件）";
  s->contentWrapped = false;
  s->contentView.reset();
  s->phase = GH_FILE;
}

static void ghStartLoad(GithubState* s, bool force) {
  s->force = force;
  s->err = "";
  s->more = true;
  s->pages = 0;
  s->n = 0;
  s->first = 0;
  s->phase = GH_LOAD;
}

static void* ghCreate() {
  GithubState* s = new GithubState();
  ghLoadCfg(s);
  ghLoadState(s);
  s->n = ghLoadCache(s);             // 离线秒开：先显示 SD 缓存
  s->btnRefresh = new Button(CBox(GH_BTN_X[0], TB_Y, GH_BTN_W, TB_H), "刷新",
                             [s]() { ghStartLoad(s, true); }, 0, false, TF_SMALL,
                             Button::ALIGN_CENTER);
  s->btnRepos = new Button(CBox(GH_BTN_X[1], TB_Y, GH_BTN_W, TB_H), "仓库",
                           [s]() { s->err = ""; s->phase = GH_REPOS_LOAD; },
                           1, false, TF_SMALL, Button::ALIGN_CENTER);
  s->btnUser = new Button(CBox(GH_BTN_X[2], TB_Y, GH_BTN_W, TB_H), "用户",
                          [s]() { s->editField = 0; s->kb.open("GitHub 用户名", s->user.c_str(), 39, false); },
                          2, false, TF_SMALL, Button::ALIGN_CENTER);
  // 有缓存时先展示，后台 TICK 再增量刷新；无缓存则显示加载态
  s->phase = s->n > 0 ? GH_IDLE : GH_LOAD;
  return s;
}

static void ghDestroy(void* p) {
  GithubState* s = (GithubState*)p;
  delete s->btnRefresh;
  delete s->btnRepos;
  delete s->btnUser;
  delete s;
}

static void ghDrawTop(GithubState* s, Canvas& c) {
  for (int i = 0; i < 3; i++) {
    Button* b = (i == 0) ? s->btnRefresh : (i == 1) ? s->btnRepos : s->btnUser;
    b->setBox(CBox(GH_BTN_X[i], TB_Y, GH_BTN_W, TB_H));
    b->draw(c, false);
  }
  c.drawLine(0, 44, SCR_W - 1, 44, 1);
  char st[48];
  snprintf(st, sizeof(st), "@%s  %d条  %d页", s->user.c_str(), s->n, s->pages);
  String line = txtEllipsize(c, String(st), 192, TF_SMALL);
  txtDraw(c, 6, 56, line.c_str(), TF_SMALL);
  c.drawLine(0, GH_Y0 - 2, SCR_W - 1, GH_Y0 - 2, 1);
}

static void ghDrawBackHeader(Canvas& c, const String& title) {
  txtDraw(c, 6, 30, "<", TF_BODY);
  txtDraw(c, 26, 30, txtEllipsize(c, title, 166, TF_SMALL).c_str(), TF_SMALL);
  c.drawLine(0, 36, SCR_W - 1, 36, 1);
}

static void ghDraw(void* p, Canvas& c) {
  GithubState* s = (GithubState*)p;
  c.fillScreen(0);
  if (s->kb.isOpen()) { s->kb.draw(c); return; }

  if (s->phase == GH_DETAIL) {
    if (s->detailIdx >= 0 && s->detailIdx < s->n) {
      const GhItem& it = s->items[s->detailIdx];
      String t = txtEllipsize(c, it.type + "  " + it.repo, 186, TF_SMALL);
      txtDraw(c, 6, 26, t.c_str(), TF_SMALL);
      c.drawLine(0, 32, SCR_W - 1, 32, 1);
      if (!s->detailWrapped) {
        s->detailView.wrap(c, it.detail, 186, TF_SMALL);
        s->detailWrapped = true;
      }
      s->detailView.draw(c, 6, 38, 188, 152, 15, TF_SMALL);
      txtRight(c, 196, 197, "点仓库名可浏览", TF_SMALL);
    }
    return;
  }
  if (s->phase == GH_FILE_LOAD || s->phase == GH_FILE) {
    String fn = s->pendingFile;
    int sl = fn.lastIndexOf('/');
    if (sl >= 0) fn = fn.substring(sl + 1);
    ghDrawBackHeader(c, s->phase == GH_FILE_LOAD ? String("读取中") : fn);
    if (s->phase == GH_FILE_LOAD) {
      txtCenter(c, SCR_W / 2, 110, "正在读取文件...", TF_BODY);
      return;
    }
    if (!s->contentWrapped) {
      s->contentView.wrap(c, s->fileContent, 186, TF_SMALL);
      s->contentWrapped = true;
    }
    s->contentView.draw(c, 6, 42, 188, 152, 14, TF_SMALL);
    return;
  }
  if (s->phase == GH_REPO_LOAD || s->phase == GH_REPO) {
    ghDrawBackHeader(c, s->curRepo.name);
    String meta = String(s->curRepo.lang) + "  ★" + String(s->curRepo.stars);
    txtDraw(c, 6, 50, txtEllipsize(c, meta, 186, TF_SMALL).c_str(), TF_SMALL);
    if (s->curRepo.desc.length()) {
      std::vector<String> dl;
      txtWrap(c, s->curRepo.desc, 186, TF_SMALL, dl);
      for (int i = 0; i < 2 && i < (int)dl.size(); i++) {
        txtDraw(c, 6, 66 + i * 14, dl[i].c_str(), TF_SMALL);
      }
    }
    c.drawLine(0, 94, SCR_W - 1, 94, 1);
    if (s->phase == GH_REPO_LOAD) {
      txtCenter(c, SCR_W / 2, 130, "正在获取文件...", TF_BODY);
      return;
    }
    const int FY0 = 98, FRH = 20, FROWS = 5;
    for (int i = 0; i < FROWS; i++) {
      int idx = s->fileFirst + i;
      if (idx >= s->fileN) break;
      int y = FY0 + i * FRH;
      const GhFile& f = s->files[idx];
      String nm = f.name + (f.isDir ? "/" : "");
      txtDraw(c, 8, y + 14, txtEllipsize(c, nm, 168, TF_SMALL).c_str(), TF_SMALL);
      if (!f.isDir) {
        char sz[12];
        if (f.size >= 1024) snprintf(sz, sizeof(sz), "%uk", f.size / 1024);
        else snprintf(sz, sizeof(sz), "%d", f.size);
        txtRight(c, 194, y + 14, sz, TF_SMALL);
      }
      uiDivider(c, y + FRH - 2);
    }
    uiScrollBar(c, FY0, FROWS * FRH, s->fileN, FROWS, s->fileFirst);
    return;
  }
  if (s->phase == GH_REPOS_LOAD || s->phase == GH_REPOS) {
    ghDrawTop(s, c);
    char st[48];
    snprintf(st, sizeof(st), "@%s  %d个仓库", s->user.c_str(), s->repoN);
    txtDraw(c, 6, 56, txtEllipsize(c, String(st), 192, TF_SMALL).c_str(), TF_SMALL);
    c.drawLine(0, GH_Y0 - 2, SCR_W - 1, GH_Y0 - 2, 1);
    if (s->phase == GH_REPOS_LOAD) {
      txtCenter(c, SCR_W / 2, 120, "正在获取仓库...", TF_BODY);
      return;
    }
    for (int i = 0; i < GH_ROWS; i++) {
      int idx = s->repoFirst + i;
      if (idx >= s->repoN) break;
      int y = GH_Y0 + i * GH_RH;
      const GhRepo& r = s->repos[idx];
      char stars[16];
      snprintf(stars, sizeof(stars), "★%d", r.stars);
      int sw = txtWidth(c, stars, TF_SMALL);
      txtDraw(c, 6, y + 14, txtEllipsize(c, r.name, 188 - sw - 4, TF_SMALL).c_str(), TF_SMALL);
      txtRight(c, 194, y + 14, stars, TF_SMALL);
      String sub = r.desc.length() ? r.desc : r.lang;
      txtDraw(c, 6, y + 29, txtEllipsize(c, sub, 184, TF_SMALL).c_str(), TF_SMALL);
      uiDivider(c, y + GH_RH - 2);
    }
    uiScrollBar(c, GH_Y0, GH_ROWS * GH_RH - 2, s->repoN, GH_ROWS, s->repoFirst);
    return;
  }

  ghDrawTop(s, c);
  if ((s->phase == GH_LOAD || s->phase == GH_LOAD_MORE) && s->n == 0) {
    txtCenter(c, SCR_W / 2, 104, "正在获取 GitHub 动态...", TF_BODY);
    return;
  }
  if (s->phase == GH_ERR && s->n == 0) {
    txtCenter(c, SCR_W / 2, 96, "获取失败", TF_MID);
    String em = txtEllipsize(c, s->err, 182, TF_BODY);
    txtCenter(c, SCR_W / 2, 122, em.c_str(), TF_BODY);
    txtCenter(c, SCR_W / 2, 150, "点按重试  SD 缓存可离线查看", TF_SMALL);
    return;
  }
  if (s->n == 0) {
    txtCenter(c, SCR_W / 2, 108, "暂无公开动态", TF_BODY);
  } else {
    for (int i = 0; i < GH_ROWS; i++) {
      int idx = s->first + i;
      if (idx >= s->n) break;
      int y = GH_Y0 + i * GH_RH;
      const GhItem& it = s->items[idx];
      uiOutlined(c, 4, y, 36, 18);
      txtCenter(c, 22, y + 13, it.type.c_str(), TF_SMALL);
      // 仓库名宽度随右侧时间动态收缩，避免 "MM-DD HH:MM" 与长仓库名重叠
      int whenW = txtWidth(c, it.when.c_str(), TF_SMALL);
      int repoMax = 196 - whenW - 4 - 44;
      if (repoMax < 24) repoMax = 24;
      String r = txtEllipsize(c, it.repo, repoMax, TF_SMALL);
      txtDraw(c, 44, y + 13, r.c_str(), TF_SMALL);
      txtRight(c, 196, y + 13, it.when.c_str(), TF_SMALL);
      // 第二行：提交说明 / 事件标题（如 "feat: xxx"）
      String msg = it.title.length() ? it.title : String("·");
      txtDraw(c, 6, y + 29, txtEllipsize(c, msg, 184, TF_SMALL).c_str(), TF_SMALL);
      uiDivider(c, y + GH_RH - 2);
    }
    uiScrollBar(c, GH_Y0, GH_ROWS * GH_RH - 2, s->n, GH_ROWS, s->first);
    if (s->phase == GH_LOAD_MORE) {
      txtCenter(c, SCR_W / 2, 198, "加载下一页...", TF_SMALL);
    } else if (s->more) {
      txtRight(c, 196, 198, "下翻加载更多", TF_SMALL);
    }
  }
}

static bool ghEvent(void* p, const Event& e) {
  GithubState* s = (GithubState*)p;
  if (s->kb.isOpen()) {
    int r = s->kb.handleEvent(e);
    if (r == 2) {
      String v = String(s->kb.text());
      v.trim();
      s->kb.close();
      if (v.startsWith("@")) v.remove(0, 1);
      if (v.length()) {
        s->user = v;
        s->pages = 0;
        ghSaveCfg(s);
        ghStartLoad(s, true);
      }
      return true;
    }
    if (r < 0) { s->kb.close(); return true; }
    return r != 0;
  }
  if (e.type == Event::TICK) {
    switch (s->phase) {
      case GH_LOAD:       ghFetchPage(s, 1, false); return true;
      case GH_LOAD_MORE:  ghFetchPage(s, s->pages + 1, true); return true;
      case GH_REPOS_LOAD: ghFetchRepos(s); return true;
      case GH_REPO_LOAD:  ghFetchRepo(s, s->curRepo); return true;
      case GH_FILE_LOAD: {
        GhFile f;
        f.path = s->pendingFile;
        ghFetchFile(s, f);
        return true;
      }
      default: return false;
    }
  }
  if (s->phase == GH_DETAIL) {
    if (e.type == Event::BACK) { s->phase = GH_IDLE; return true; }
    if (e.type == Event::TAP && e.y >= 180 && s->detailIdx >= 0 && s->detailIdx < s->n) {
      // 从动态进入该仓库浏览
      String repo = s->items[s->detailIdx].repo;
      int sl = repo.indexOf('/');
      if (sl > 0) {
        GhRepo r;
        r.name = repo;
        s->curPath = "";
        s->curRepo = r;
        s->err = "";
        s->phase = GH_REPO_LOAD;
        return true;
      }
    }
    if (e.type == Event::SWIPE) { s->detailView.scrollBy(e.dy < 0 ? 4 : -4); return true; }
    if (e.type == Event::KEY)  { s->detailView.scrollBy(-4); return true; }
    if (e.type == Event::KEY2) { s->detailView.scrollBy(4);  return true; }
    if (e.type == Event::TAP)  { s->detailView.scrollBy(e.y > 100 ? 4 : -4); return true; }
    return false;
  }
  if (s->phase == GH_FILE_LOAD || s->phase == GH_FILE) {
    if (e.type == Event::BACK) { s->phase = GH_REPO; return true; }
    if (e.type == Event::SWIPE) { s->contentView.scrollBy(e.dy < 0 ? 4 : -4); return true; }
    if (e.type == Event::KEY)  { s->contentView.scrollBy(-4); return true; }
    if (e.type == Event::KEY2) { s->contentView.scrollBy(4);  return true; }
    if (e.type == Event::TAP && e.y >= 40) {
      s->contentView.scrollBy(e.y > 110 ? 5 : -5);
      return true;
    }
    return false;
  }
  if (s->phase == GH_REPO_LOAD || s->phase == GH_REPO) {
    const int FY0 = 98, FRH = 20, FROWS = 5;
    if (e.type == Event::BACK) {
      if (s->curPath.length()) {
        int sl = s->curPath.lastIndexOf('/');
        s->curPath = sl > 0 ? s->curPath.substring(0, sl) : String("");
        s->phase = GH_REPO_LOAD;
      } else s->phase = GH_REPOS;
      return true;
    }
    if (e.type == Event::TAP) {
      if (e.y < 36 && e.x < 40) {
        if (s->curPath.length()) {
          int sl = s->curPath.lastIndexOf('/');
          s->curPath = sl > 0 ? s->curPath.substring(0, sl) : String("");
          s->phase = GH_REPO_LOAD;
        } else s->phase = GH_REPOS;
        return true;
      }
      if (s->phase == GH_REPO && e.y >= FY0 && e.y < FY0 + FROWS * FRH) {
        int idx = s->fileFirst + (e.y - FY0) / FRH;
        if (idx >= 0 && idx < s->fileN) {
          GhFile f = s->files[idx];
          if (f.isDir) {
            s->curPath = f.path;
            s->phase = GH_REPO_LOAD;
          } else {
            s->pendingFile = f.path;
            s->fileContent = "";
            s->phase = GH_FILE_LOAD;
          }
          return true;
        }
      }
      return false;
    }
    int maxFirst = s->fileN - FROWS;
    if (maxFirst < 0) maxFirst = 0;
    if (e.type == Event::KEY)  { s->fileFirst = constrain(s->fileFirst - 1, 0, maxFirst); return true; }
    if (e.type == Event::KEY2) { s->fileFirst = constrain(s->fileFirst + 1, 0, maxFirst); return true; }
    if (e.type == Event::SWIPE) { s->fileFirst = constrain(s->fileFirst + (e.dy < 0 ? 2 : -2), 0, maxFirst); return true; }
    return false;
  }
  if (s->phase == GH_REPOS_LOAD || s->phase == GH_REPOS) {
    if (e.type == Event::BACK) { s->phase = GH_IDLE; return true; }
    if (e.type == Event::TAP) {
      if (s->btnRefresh->box().contains(e.x, e.y)) { s->force = true; s->phase = GH_REPOS_LOAD; return true; }
      if (s->btnRepos->box().contains(e.x, e.y)) { s->force = true; s->phase = GH_REPOS_LOAD; return true; }
      if (s->btnUser->box().contains(e.x, e.y)) return s->btnUser->activate();
      if (s->phase == GH_REPOS && e.y >= GH_Y0 && e.y < GH_Y0 + GH_ROWS * GH_RH) {
        int idx = s->repoFirst + (e.y - GH_Y0) / GH_RH;
        if (idx >= 0 && idx < s->repoN) {
          s->curRepo = s->repos[idx];
          s->curPath = "";
          s->err = "";
          s->phase = GH_REPO_LOAD;
          return true;
        }
      }
      return false;
    }
    int maxFirst = s->repoN - GH_ROWS;
    if (maxFirst < 0) maxFirst = 0;
    if (e.type == Event::KEY)  { s->repoFirst = constrain(s->repoFirst - 1, 0, maxFirst); return true; }
    if (e.type == Event::KEY2) { s->repoFirst = constrain(s->repoFirst + 1, 0, maxFirst); return true; }
    if (e.type == Event::SWIPE) { s->repoFirst = constrain(s->repoFirst + (e.dy < 0 ? 2 : -2), 0, maxFirst); return true; }
    return false;
  }
  if (e.type == Event::TAP) {
    if (s->btnRefresh->box().contains(e.x, e.y)) return s->btnRefresh->activate();
    if (s->btnRepos->box().contains(e.x, e.y)) return s->btnRepos->activate();
    if (s->btnUser->box().contains(e.x, e.y)) return s->btnUser->activate();
    if (s->phase == GH_ERR) { ghFetchPage(s, 1, false); return true; }
    if (s->phase == GH_IDLE && e.y >= GH_Y0 && e.y < GH_Y0 + GH_ROWS * GH_RH) {
      int row = (e.y - GH_Y0) / GH_RH;
      int idx = s->first + row;
      if (idx >= 0 && idx < s->n) {
        s->detailIdx = idx;
        s->detailWrapped = false;
        s->detailView.reset();
        s->phase = GH_DETAIL;
        return true;
      }
    }
    return false;
  }
  if (e.type == Event::CONFIRM) { ghStartLoad(s, true); return true; }
  if (s->phase != GH_IDLE) return false;
  int maxFirst = s->n - GH_ROWS;
  if (maxFirst < 0) maxFirst = 0;
  auto scroll = [&](int step) {
    int nf = constrain(s->first + step, 0, maxFirst);
    if (nf != s->first) { s->first = nf; return true; }
    // 触底且还有下一页 -> 连续加载
    if (s->more && s->phase == GH_IDLE && s->first == maxFirst && step > 0) {
      s->phase = GH_LOAD_MORE;
      return true;
    }
    return false;
  };
  if (e.type == Event::KEY) return scroll(-1);
  if (e.type == Event::KEY2) return scroll(1);
  if (e.type == Event::SWIPE) return scroll(e.dy < 0 ? 2 : -2);
  return false;
}

const App githubApp = {
  "github", ghCreate, ghDestroy, nullptr, nullptr,
  ghDraw, ghEvent, 50
};

// ============================== 邮件（IMAP over TLS） ==============================
// 账号保存在 NVS "mail"（host/port/user/pass，pass 为邮箱授权码）。
// 内存缓存：邮件头 10 分钟、正文 30 分钟，重复进入/查看不重复登录收信。
enum MailPhase : uint8_t { ML_LIST, ML_LOAD, ML_ERR, ML_BODY_LOAD, ML_BODY, ML_CFG };

static const int ML_Y0 = 50, ML_RH = 34, ML_ROWS = 4;
static const int CFG_X = 5, CFG_Y0 = 20, CFG_W = 190, CFG_H = 28, CFG_ROW_H = 32;
COMPONENT_ASSERT_TOUCHABLE(CFG_W, CFG_H);

struct MailState {
  MailPhase phase = ML_LIST;
  MailConfig cfg;
  MailHeader hdr[16];
  int n = 0;
  int total = 0;
  int sel = 0;
  int first = 0;
  String err;
  bool bodyErr = false;
  bool forceHeaders = false;
  String body;
  String bodySubj;
  ScrollView view;
  bool wrapped = false;
  SoftKeyboard kb;
  int editField = 0;
  Button* btnRefresh = nullptr;
  Button* btnCfg = nullptr;
  ComponentPanel cfgPanel;
  Button* cfgBtns[5] = {nullptr};
};

// 跨界面 + SD 持久化缓存（重启后仍可离线查看邮件头与正文）
static MailHeader s_hdrCache[16];
static int s_hdrCount = 0;
static int s_hdrTotal = 0;
static uint32_t s_hdrMs = 0;
static bool s_hdrValid = false;
static int s_bodySeq = -1;
static String s_bodyText;
static uint32_t s_bodyMs = 0;

static const char* kMailHdrFile = "/.act.data/mail_hdr.txt";
static const char* kMailBodyPrefix = "/.act.data/mail_body_";

static String mailCell(const String& s) {
  String o;
  for (int i = 0; i < (int)s.length(); i++) {
    char c = s[i];
    o += (c == '|' || c == '\n' || c == '\r') ? ' ' : c;
  }
  return o;
}

static void mailSaveHdrCache() {
  if (!sdReady() || time(nullptr) < 1600000000L) return;
  uint32_t exp = (uint32_t)time(nullptr) + 600u;   // 10 分钟
  String out = String(exp) + "\n" + String(s_hdrTotal) + "\n";
  for (int i = 0; i < s_hdrCount; i++) {
    const MailHeader& h = s_hdrCache[i];
    out += String(h.seq) + '|' + mailCell(h.from) + '|' + mailCell(h.date) + '|' + mailCell(h.subject) + '\n';
  }
  sdWriteText(kMailHdrFile, out);
}

static bool mailLoadHdrCache() {
  if (!sdReady() || time(nullptr) < 1600000000L) return false;
  String txt;
  if (!sdReadText(kMailHdrFile, txt, 12000) || txt.length() == 0) return false;
  int nl1 = txt.indexOf('\n');
  if (nl1 < 0) return false;
  uint32_t exp = (uint32_t)txt.substring(0, nl1).toInt();
  if (exp <= (uint32_t)time(nullptr)) return false;
  int nl2 = txt.indexOf('\n', nl1 + 1);
  if (nl2 < 0) return false;
  int total = txt.substring(nl1 + 1, nl2).toInt();
  int n = 0, p = nl2 + 1;
  while (n < 16 && p < (int)txt.length()) {
    int nl = txt.indexOf('\n', p);
    if (nl < 0) nl = txt.length();
    String line = txt.substring(p, nl);
    p = nl + 1;
    String f[4];
    int cur = 0, st = 0;
    for (int i = 0; i <= (int)line.length() && cur < 4; i++) {
      if (i == (int)line.length() || line[i] == '|') { f[cur++] = line.substring(st, i); st = i + 1; }
    }
    if (cur < 4) continue;
    s_hdrCache[n].seq = f[0].toInt();
    s_hdrCache[n].from = f[1];
    s_hdrCache[n].date = f[2];
    s_hdrCache[n].subject = f[3];
    n++;
  }
  if (n == 0) return false;
  s_hdrCount = n;
  s_hdrTotal = total;
  s_hdrMs = millis();
  s_hdrValid = true;
  return true;
}

static String mailBodyCacheFile(int seq) {
  return String(kMailBodyPrefix) + String(seq) + ".txt";
}

static void mailSaveBodyCache(int seq, const String& body) {
  if (!sdReady() || time(nullptr) < 1600000000L) return;
  uint32_t exp = (uint32_t)time(nullptr) + 1800u;   // 30 分钟
  sdWriteText(mailBodyCacheFile(seq), String(exp) + "\n" + body);
}

static bool mailLoadBodyCache(int seq, String& body) {
  if (!sdReady() || time(nullptr) < 1600000000L) return false;
  String txt;
  if (!sdReadText(mailBodyCacheFile(seq), txt, 24000)) return false;
  int nl = txt.indexOf('\n');
  if (nl < 0) return false;
  uint32_t exp = (uint32_t)txt.substring(0, nl).toInt();
  if (exp <= (uint32_t)time(nullptr)) return false;
  body = txt.substring(nl + 1);
  return body.length() > 0;
}

static void mailStartLoad(MailState* s, bool force);
static void mailCfgActivate(MailState* s, int idx);
static void mailOpenSelected(MailState* s);

static void mailSyncCfg(MailState* s) {
  if (!s->cfgBtns[0]) return;
  s->cfgBtns[0]->setLabel(String("服务器  ") + s->cfg.host);
  s->cfgBtns[1]->setLabel(String("端口  ") + String((unsigned)s->cfg.port));
  s->cfgBtns[2]->setLabel(String("账号  ") + (s->cfg.user.length() ? s->cfg.user : String("(未设置)")));
  s->cfgBtns[3]->setLabel(String("授权码  ") + (s->cfg.pass.length() ? String("******") : String("(未设置)")));
  s->cfgBtns[4]->setLabel("保存并刷新邮件");
}

static void* mailCreate() {
  MailState* s = new MailState();
  mailLoadConfig(s->cfg);
  if (s->cfg.port == 0) s->cfg.port = 993;

  s->btnRefresh = new Button(CBox(TB_X1, TB_Y, TB_W, TB_H), "刷新",
                             [s]() { mailStartLoad(s, true); }, 0, false, TF_SMALL,
                             Button::ALIGN_CENTER);
  s->btnCfg = new Button(CBox(TB_X2, TB_Y, TB_W, TB_H), "配置",
                         [s]() {
                           s->phase = ML_CFG;
                           mailSyncCfg(s);
                           s->cfgPanel.focus(0);
                         },
                         1, false, TF_SMALL, Button::ALIGN_CENTER);

  for (int i = 0; i < 5; i++) {
    CBox b(CFG_X, CFG_Y0 + i * CFG_ROW_H, CFG_W, CFG_H);
    s->cfgBtns[i] = new Button(b, "", [s, i]() { mailCfgActivate(s, i); },
                               (uint8_t)i, false, TF_SMALL, Button::ALIGN_LEFT);
    s->cfgPanel.add(s->cfgBtns[i]);
  }
  mailSyncCfg(s);

  if (s_hdrValid && freshSince(s_hdrMs, 10UL * 60UL * 1000UL)) {
    s->n = s_hdrCount;
    s->total = s_hdrTotal;
    for (int i = 0; i < s->n; i++) s->hdr[i] = s_hdrCache[i];
    s->phase = ML_LIST;
  } else {
    s->phase = ML_LOAD;
  }
  return s;
}

static void mailDestroy(void* p) {
  MailState* s = (MailState*)p;
  delete s->btnRefresh;
  delete s->btnCfg;
  for (int i = 0; i < 5; i++) delete s->cfgBtns[i];
  delete s;
}

static void mailInvalidateCache() {
  s_hdrValid = false;
  s_hdrCount = 0;
  s_bodySeq = -1;
  s_bodyText = "";
  s_bodyMs = 0;
  if (sdReady()) {
    SD_MMC.remove(kMailHdrFile);
    for (int i = 1; i <= 32; i++) SD_MMC.remove(mailBodyCacheFile(i).c_str());
  }
}

static void mailStartLoad(MailState* s, bool force) {
  s->forceHeaders = force;
  s->err = "";
  s->bodyErr = false;
  s->phase = ML_LOAD;
}

static String mailShortDate(const String& d) {
  // 例: Wed, 24 Dec 2026 12:34:56 +0800 -> 12-24 12:34
  int c = d.indexOf(',');
  String t = (c >= 0) ? d.substring(c + 1) : d;
  t.trim();
  int sp1 = t.indexOf(' ');
  if (sp1 <= 0) return d.length() > 12 ? d.substring(0, 12) : d;
  String day = t.substring(0, sp1);
  int m1 = sp1 + 1;
  int sp2 = t.indexOf(' ', m1);
  if (sp2 <= m1) return d.length() > 12 ? d.substring(0, 12) : d;
  String mon = t.substring(m1, sp2);
  int sp3 = t.indexOf(' ', sp2 + 1);
  if (sp3 < 0) return d.length() > 12 ? d.substring(0, 12) : d;
  int sp4 = t.indexOf(' ', sp3 + 1);
  String tm = (sp4 > 0) ? t.substring(sp3 + 1, sp4) : t.substring(sp3 + 1);
  if (tm.length() > 5) tm = tm.substring(0, 5);
  static const char* mons[12] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                 "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
  int mn = 0;
  for (int i = 0; i < 12; i++) {
    if (mon.startsWith(mons[i])) { mn = i + 1; break; }
  }
  if (mn == 0) return d.length() > 12 ? d.substring(0, 12) : d;
  char b[24];
  snprintf(b, sizeof(b), "%02d-%02d %s", mn, (int)day.toInt(), tm.c_str());
  return String(b);
}

static void mailEnsureVisible(MailState* s) {
  if (s->n <= 0) {
    s->sel = 0;
    s->first = 0;
    return;
  }
  if (s->sel < 0) s->sel = 0;
  if (s->sel >= s->n) s->sel = s->n - 1;
  if (s->sel < s->first) s->first = s->sel;
  if (s->sel >= s->first + ML_ROWS) s->first = s->sel - ML_ROWS + 1;
  int maxFirst = s->n - ML_ROWS;
  if (maxFirst < 0) maxFirst = 0;
  if (s->first > maxFirst) s->first = maxFirst;
  if (s->first < 0) s->first = 0;
}

static void mailDoLoad(MailState* s) {
  s->bodyErr = false;
  bool cacheOk = !s->forceHeaders && s_hdrValid && s_hdrCount >= 0 &&
                 freshSince(s_hdrMs, 10UL * 60UL * 1000UL);
  if (!cacheOk && !s->forceHeaders) cacheOk = mailLoadHdrCache();
  if (!cacheOk) {
    if (!netConnected()) {
      s->err = "未连接 WiFi（SD 缓存已过期）";
      s->phase = ML_ERR;
      return;
    }
    if (s->cfg.user.length() == 0) {
      s->err = "请先点配置填写邮箱账号";
      s->phase = ML_ERR;
      return;
    }
    MailHeader tmp[16];
    int count = 0, total = 0;
    String err;
    bool ok = mailFetchHeaders(s->cfg, tmp, 16, count, total, err);
    s->forceHeaders = false;
    if (!ok) {
      s->err = err.length() ? err : "收件箱读取失败";
      Serial.printf("[mail] fetch headers failed: %s\n", s->err.c_str());
      s->phase = ML_ERR;
      return;
    }
    if (count > 16) count = 16;
    for (int i = 0; i < count; i++) s_hdrCache[i] = tmp[i];
    s_hdrCount = count;
    s_hdrTotal = total;
    s_hdrMs = millis();
    s_hdrValid = true;
    s_bodySeq = -1;
    s_bodyText = "";
    mailSaveHdrCache();
    Serial.printf("[mail] headers: %d/%d\n", count, total);
  }
  s->n = s_hdrCount;
  s->total = s_hdrTotal;
  for (int i = 0; i < s->n; i++) s->hdr[i] = s_hdrCache[i];
  mailEnsureVisible(s);
  s->phase = ML_LIST;
}

static void mailOpenSelected(MailState* s) {
  if (s->sel < 0 || s->sel >= s->n) return;
  s->bodySubj = s->hdr[s->sel].subject.length() ? s->hdr[s->sel].subject : String("(无主题)");
  s->err = "";
  s->bodyErr = false;
  s->phase = ML_BODY_LOAD;
}

static void mailDoBody(MailState* s) {
  if (s->sel < 0 || s->sel >= s->n) {
    s->phase = ML_LIST;
    return;
  }
  int seq = s->hdr[s->sel].seq;
  if (s_bodySeq == seq && s_bodyText.length() &&
      freshSince(s_bodyMs, 30UL * 60UL * 1000UL)) {
    s->body = s_bodyText;
    s->wrapped = false;
    s->view.reset();
    s->phase = ML_BODY;
    return;
  }
  String body;
  if (mailLoadBodyCache(seq, body)) {
    s_bodySeq = seq; s_bodyText = body; s_bodyMs = millis();
    s->body = body; s->wrapped = false; s->view.reset(); s->phase = ML_BODY;
    return;
  }
  if (!netConnected()) {
    s->err = "未连接 WiFi（正文无 SD 缓存）";
    s->bodyErr = true;
    s->phase = ML_ERR;
    return;
  }
  String err;
  bool ok = mailFetchBody(s->cfg, seq, body, err);
  if (!ok) {
    s->err = err.length() ? err : "正文读取失败";
    s->bodyErr = true;
    s->phase = ML_ERR;
    Serial.printf("[mail] fetch body seq=%d failed: %s\n", seq, s->err.c_str());
    return;
  }
  s->body = body;
  s->wrapped = false;
  s->view.reset();
  s_bodySeq = seq;
  s_bodyText = body;
  s_bodyMs = millis();
  mailSaveBodyCache(seq, body);
  s->phase = ML_BODY;
}

static void mailApplyField(MailState* s, int field, String v) {
  v.trim();
  switch (field) {
    case 0: {
      v.replace("imaps://", "");
      v.replace("imap://", "");
      while (v.endsWith("/")) v.remove(v.length() - 1);
      if (v.length()) s->cfg.host = v;
      break;
    }
    case 1: {
      long p = v.toInt();
      if (p < 1 || p > 65535) {
        s->err = "端口须为 1-65535";   // M3：非法端口明确报错，不保存不静默改 993
        return;
      }
      s->cfg.port = (uint16_t)p;
      break;
    }
    case 2:
      s->cfg.user = v;
      break;
    case 3:
      s->cfg.pass = v;
      break;
  }
  mailSaveConfig(s->cfg);
  mailInvalidateCache();
  mailSyncCfg(s);
}

static void mailCfgActivate(MailState* s, int idx) {
  if (idx < 0 || idx >= 5) return;
  if (idx == 4) {
    // M3：端口合法性由 mailApplyField 显式校验（加载期遗留 0 值在 mailLoadConfig 后归一）
    mailSaveConfig(s->cfg);
    mailInvalidateCache();
    mailStartLoad(s, true);
    return;
  }
  s->editField = idx;
  const char* title = "IMAP 服务器";
  String init = s->cfg.host;
  uint8_t maxLen = 48;
  bool masked = false;
  switch (idx) {
    case 0: title = "IMAP 服务器"; init = s->cfg.host; maxLen = 48; break;
    case 1: title = "IMAP 端口"; init = String((unsigned)s->cfg.port); maxLen = 5; break;
    case 2: title = "邮箱账号"; init = s->cfg.user; maxLen = 48; break;
    case 3: title = "授权码"; init = s->cfg.pass; maxLen = 48; masked = true; break;
  }
  s->kb.open(title, init.c_str(), maxLen, masked);
}

static void mailDrawTopBar(MailState* s, Canvas& c) {
  drawTopButtons(c, s->btnRefresh, s->btnCfg);
  String info = s->total > 0 ? (String(s->total) + "封") : String("IMAP");
  info = txtEllipsize(c, info, 62, TF_SMALL);
  txtRight(c, 196, 34, info.c_str(), TF_SMALL);
}

static void mailDrawRows(MailState* s, Canvas& c) {
  if (s->n == 0) {
    txtCenter(c, SCR_W / 2, 96, "收件箱为空", TF_BODY);
    txtCenter(c, SCR_W / 2, 120, "点按刷新重新收取", TF_SMALL);
    return;
  }
  for (int i = 0; i < ML_ROWS; i++) {
    int idx = s->first + i;
    if (idx >= s->n) break;
    int y = ML_Y0 + i * ML_RH;
    const MailHeader& h = s->hdr[idx];
    if (idx == s->sel) c.fillRect(0, y + 3, 3, ML_RH - 7, 1);
    String from = h.from.length() ? h.from : String("(未知发件人)");
    from = txtEllipsize(c, from, 104, TF_SMALL);
    txtDraw(c, 10, y + 13, from.c_str(), TF_SMALL);
    String dt = mailShortDate(h.date);
    txtRight(c, 192, y + 13, dt.c_str(), TF_SMALL);
    String subj = h.subject.length() ? h.subject : String("(无主题)");
    subj = txtEllipsize(c, subj, 176, TF_SMALL);
    txtDraw(c, 10, y + 27, subj.c_str(), TF_SMALL);
    uiDivider(c, y + ML_RH - 1);
  }
  uiScrollBar(c, ML_Y0, ML_ROWS * ML_RH - 6, s->n, ML_ROWS, s->first);
}

static void mailDrawBody(MailState* s, Canvas& c) {
  String t = txtEllipsize(c, s->bodySubj, 184, TF_SMALL);
  txtDraw(c, 8, 28, t.c_str(), TF_SMALL);
  c.drawLine(0, 33, SCR_W - 1, 33, 1);
  if (!s->wrapped) {
    s->view.wrap(c, s->body.length() ? s->body : String("(无正文)"), 178, TF_SMALL);
    s->wrapped = true;
  }
  s->view.draw(c, 8, 37, 192, 160, 15, TF_SMALL);
}

static void mailDraw(void* p, Canvas& c) {
  MailState* s = (MailState*)p;
  c.fillScreen(0);
  if (s->kb.isOpen()) {
    s->kb.draw(c);
    return;
  }
  if (s->phase == ML_CFG) {
    mailSyncCfg(s);
    s->cfgPanel.draw(c);
    return;
  }
  if (s->phase == ML_BODY) {
    mailDrawBody(s, c);
    return;
  }
  if (s->phase == ML_BODY_LOAD) {
    String t = txtEllipsize(c, s->bodySubj, 184, TF_SMALL);
    txtDraw(c, 8, 28, t.c_str(), TF_SMALL);
    c.drawLine(0, 33, SCR_W - 1, 33, 1);
    txtCenter(c, SCR_W / 2, 100, "正在读取正文...", TF_BODY);
    txtCenter(c, SCR_W / 2, 124, "IMAP over TLS", TF_SMALL);
    return;
  }

  mailDrawTopBar(s, c);
  if (s->phase == ML_LOAD) {
    txtCenter(c, SCR_W / 2, 92, "正在收取邮件...", TF_BODY);
    txtCenter(c, SCR_W / 2, 116, "IMAP over TLS 993", TF_SMALL);
    return;
  }
  if (s->phase == ML_ERR) {
    txtCenter(c, SCR_W / 2, 86, s->bodyErr ? "正文读取失败" : "邮件收取失败", TF_MID);
    String em = txtEllipsize(c, s->err, 182, TF_BODY);
    txtCenter(c, SCR_W / 2, 112, em.c_str(), TF_BODY);
    txtCenter(c, SCR_W / 2, 142, s->bodyErr ? "点按返回列表" : "点按重试  BOOT双击返回", TF_SMALL);
    return;
  }
  mailDrawRows(s, c);
}

static bool mailEvent(void* p, const Event& e) {
  MailState* s = (MailState*)p;

  if (s->kb.isOpen()) {
    int r = s->kb.handleEvent(e);
    if (r == 2) {
      String v = String(s->kb.text());
      s->kb.close();
      mailApplyField(s, s->editField, v);
      return true;
    }
    if (r < 0) {
      s->kb.close();
      return true;
    }
    return r != 0;
  }

  if (e.type == Event::TICK) {
    if (s->phase == ML_LOAD) {
      mailDoLoad(s);
      return true;
    }
    if (s->phase == ML_BODY_LOAD) {
      mailDoBody(s);
      return true;
    }
    return false;
  }

  if (s->phase == ML_CFG) {
    if (e.type == Event::BACK) {
      s->phase = ML_LIST;
      return true;
    }
    if (e.type == Event::KEY || e.type == Event::KEY2 ||
        e.type == Event::CONFIRM || e.type == Event::TAP) {
      return s->cfgPanel.handle(e);
    }
    return false;
  }

  if (s->phase == ML_LOAD || s->phase == ML_BODY_LOAD) {
    if (e.type == Event::BACK) return false;   // 交给框架返回上一级
    return false;
  }

  if (s->phase == ML_BODY) {
    if (e.type == Event::BACK) {
      s->phase = ML_LIST;
      return true;
    }
    if (e.type == Event::SWIPE) {
      s->view.scrollBy(e.dy < 0 ? 4 : -4);
      return true;
    }
    if (e.type == Event::KEY) {
      s->view.scrollBy(-5);
      return true;
    }
    if (e.type == Event::KEY2) {
      s->view.scrollBy(5);
      return true;
    }
    if (e.type == Event::TAP) {
      s->view.scrollBy(e.y > 100 ? 3 : -3);
      return true;
    }
    return false;
  }

  if (e.type == Event::BACK) return false;

  if (s->phase == ML_ERR) {
    if (e.type == Event::TAP) {
      if (s->btnRefresh->box().contains(e.x, e.y)) return s->btnRefresh->activate();
      if (s->btnCfg->box().contains(e.x, e.y)) return s->btnCfg->activate();
      if (s->bodyErr) {
        s->bodyErr = false;
        s->phase = ML_LIST;
        return true;
      }
      mailStartLoad(s, true);
      return true;
    }
    return false;
  }

  // ML_LIST
  if (e.type == Event::TAP) {
    if (s->btnRefresh->box().contains(e.x, e.y)) return s->btnRefresh->activate();
    if (s->btnCfg->box().contains(e.x, e.y)) return s->btnCfg->activate();
    if (e.x >= 4 && e.x < 196 && e.y >= ML_Y0 && e.y < ML_Y0 + ML_ROWS * ML_RH) {
      int row = (e.y - ML_Y0) / ML_RH;
      int idx = s->first + row;
      if (idx >= 0 && idx < s->n) {
        s->sel = idx;
        mailEnsureVisible(s);
        mailOpenSelected(s);
        return true;
      }
    }
    return false;
  }
  if (e.type == Event::KEY) {              // BOOT 向上
    if (s->n > 0 && s->sel > 0) {
      s->sel--;
      mailEnsureVisible(s);
      return true;
    }
    return false;
  }
  if (e.type == Event::KEY2) {             // PWR 向下
    if (s->n > 0 && s->sel < s->n - 1) {
      s->sel++;
      mailEnsureVisible(s);
      return true;
    }
    return false;
  }
  if (e.type == Event::SWIPE) {
    if (s->n <= 0) return false;
    int step = e.dy < 0 ? 2 : -2;
    int ns = s->sel + step;
    if (ns < 0) ns = 0;
    if (ns >= s->n) ns = s->n - 1;
    if (ns == s->sel) return false;
    s->sel = ns;
    mailEnsureVisible(s);
    return true;
  }
  if (e.type == Event::CONFIRM) {
    if (s->n > 0) {
      mailOpenSelected(s);
      return true;
    }
    return false;
  }
  return false;
}

const App mailApp = {
  "mail", mailCreate, mailDestroy, nullptr, nullptr,
  mailDraw, mailEvent, 50
};
