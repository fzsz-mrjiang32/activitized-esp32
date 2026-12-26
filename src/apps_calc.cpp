#include "apps.h"
#include "ui.h"
#include "config.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

// ================================ Calc ================================
// 科学计算器：表达式输入 + 递归下降求值。
// 支持 + - * / ^ % ( )，sin/cos/tan/asin/acos/atan/ln/log/sqrt/abs，
// 常数 pi/e，ANS；DEG/RAD 切换；两页键盘（基本 / 科学）。
// BOOT 单击 = 计算，PWR 短按 = 切换基本/科学页，BOOT 双击 = 返回。

static const double kPi = 3.14159265358979323846;
static const double kE  = 2.71828182845904523536;

struct ExprParser {
  const char* p = nullptr;
  bool err = false;
  bool deg = true;

  void skip() { while (*p == ' ') p++; }
  double toRad(double x) const { return deg ? x * kPi / 180.0 : x; }
  double fromRad(double x) const { return deg ? x * 180.0 / kPi : x; }

  double parseExpr() {
    double v = parseTerm();
    while (!err) {
      skip();
      if (*p == '+') { p++; v += parseTerm(); }
      else if (*p == '-') { p++; v -= parseTerm(); }
      else break;
    }
    return v;
  }

  double parseTerm() {
    double v = parseUnary();
    while (!err) {
      skip();
      if (*p == '*') { p++; v *= parseUnary(); }
      else if (*p == '/') {
        p++;
        double d = parseUnary();
        if (d == 0) { err = true; return 0; }
        v /= d;
      } else if (*p == '(' || isalpha((unsigned char)*p)) {
        // 隐式乘法：2pi / 2sin(30) / 2(3+4)
        v *= parseUnary();
      } else {
        break;
      }
    }
    return v;
  }

  double parseUnary() {
    skip();
    if (*p == '-') { p++; return -parseUnary(); }
    if (*p == '+') { p++; return parseUnary(); }
    return parsePower();
  }

  double parsePower() {
    double base = parsePostfix();
    skip();
    if (*p == '^') {
      p++;
      double ex = parseUnary();
      base = pow(base, ex);
      if (isnan(base) || isinf(base)) err = true;
    }
    return base;
  }

  double parsePostfix() {
    double v = parsePrimary();
    skip();
    while (*p == '%') {
      p++;
      v /= 100.0;
      skip();
    }
    return v;
  }

  double parsePrimary() {
    skip();
    if (*p == '(') {
      p++;
      double v = parseExpr();
      skip();
      if (*p != ')') { err = true; return 0; }
      p++;
      return v;
    }
    if (isdigit((unsigned char)*p) || *p == '.') {
      char* end = nullptr;
      double v = strtod(p, &end);
      if (end == p) { err = true; return 0; }
      p = end;
      return v;
    }
    if (isalpha((unsigned char)*p)) {
      char name[16];
      int n = 0;
      while (isalpha((unsigned char)*p) && n < 15) name[n++] = (char)tolower((unsigned char)*p++);
      name[n] = 0;
      if (strcmp(name, "pi") == 0) return kPi;
      if (strcmp(name, "e") == 0) return kE;
      skip();
      if (*p != '(') { err = true; return 0; }
      p++;
      double a = parseExpr();
      skip();
      if (*p != ')') { err = true; return 0; }
      p++;
      if (strcmp(name, "sin") == 0) return sin(toRad(a));
      if (strcmp(name, "cos") == 0) return cos(toRad(a));
      if (strcmp(name, "tan") == 0) return tan(toRad(a));
      if (strcmp(name, "asin") == 0) { if (a < -1 || a > 1) { err = true; return 0; } return fromRad(asin(a)); }
      if (strcmp(name, "acos") == 0) { if (a < -1 || a > 1) { err = true; return 0; } return fromRad(acos(a)); }
      if (strcmp(name, "atan") == 0) return fromRad(atan(a));
      if (strcmp(name, "ln") == 0)   { if (a <= 0) { err = true; return 0; } return log(a); }
      if (strcmp(name, "log") == 0)  { if (a <= 0) { err = true; return 0; } return log10(a); }
      if (strcmp(name, "sqrt") == 0) { if (a < 0) { err = true; return 0; } return sqrt(a); }
      if (strcmp(name, "abs") == 0)  return fabs(a);
      if (strcmp(name, "exp") == 0)  return exp(a);
      err = true;
      return 0;
    }
    err = true;
    return 0;
  }
};

static String calcFmt(double v) {
  if (isnan(v) || isinf(v)) return "Error";
  if (fabs(v) < 1e-13) v = 0;
  double av = fabs(v);
  char buf[40];
  if (av < 1e12 && v == round(v)) snprintf(buf, sizeof(buf), "%.0f", v);
  else if (av != 0 && (av < 1e-4 || av >= 1e12)) snprintf(buf, sizeof(buf), "%.6g", v);
  else snprintf(buf, sizeof(buf), "%.10g", v);
  return String(buf);
}

// 表达式求值；自动补齐右侧缺失的 ')'；成功返回 true
static bool calcEval(const String& src, bool deg, double& out) {
  String e = src;
  e.trim();
  if (e.length() == 0) return false;
  int open = 0;
  for (int i = 0; i < (int)e.length(); i++) {
    if (e[i] == '(') open++;
    else if (e[i] == ')') open--;
  }
  while (open > 0) { e += ')'; open--; }
  ExprParser ep;
  ep.p = e.c_str();
  ep.deg = deg;
  double v = ep.parseExpr();
  ep.skip();
  if (ep.err || *ep.p != 0) return false;
  if (isnan(v) || isinf(v)) return false;
  out = v;
  return true;
}

struct CKey {
  const char* label;
  const char* ins;
  uint8_t act;
};
enum : uint8_t { CA_INS, CA_AC, CA_DEL, CA_EQ, CA_PAGE, CA_DEG };

static const CKey kBasicKeys[20] = {
  {"7", "7", CA_INS}, {"8", "8", CA_INS}, {"9", "9", CA_INS}, {"/", "/", CA_INS}, {"DEL", "", CA_DEL},
  {"4", "4", CA_INS}, {"5", "5", CA_INS}, {"6", "6", CA_INS}, {"*", "*", CA_INS}, {"(", "(", CA_INS},
  {"1", "1", CA_INS}, {"2", "2", CA_INS}, {"3", "3", CA_INS}, {"-", "-", CA_INS}, {")", ")", CA_INS},
  {"0", "0", CA_INS}, {".", ".", CA_INS}, {"AC", "", CA_AC}, {"+", "+", CA_INS}, {"=", "", CA_EQ},
};

static const CKey kSciKeys[20] = {
  {"sin", "sin(", CA_INS}, {"cos", "cos(", CA_INS}, {"tan", "tan(", CA_INS}, {"asin", "asin(", CA_INS}, {"acos", "acos(", CA_INS},
  {"atan", "atan(", CA_INS}, {"ln", "ln(", CA_INS}, {"log", "log(", CA_INS}, {"sqrt", "sqrt(", CA_INS}, {"x^2", "^2", CA_INS},
  {"1/x", "^-1", CA_INS}, {"%", "%", CA_INS}, {"pi", "pi", CA_INS}, {"e", "e", CA_INS}, {"ANS", "ANS", CA_INS},
  {"abs", "abs(", CA_INS}, {"^", "^", CA_INS}, {"(", "(", CA_INS}, {")", ")", CA_INS}, {"123", "", CA_PAGE},
};

struct CalcState {
  String expr;
  String result;
  bool showResult = false;
  bool error = false;
  bool hasAns = false;
  bool deg = true;
  int page = 0;
};

static void* calcCreate() { return new CalcState(); }
static void  calcDestroy(void* p) { delete (CalcState*)p; }

static const CKey* calcTable(const CalcState* s) {
  return s->page == 0 ? kBasicKeys : kSciKeys;
}

static void calcBackspace(CalcState* s) {
  if (s->error) { s->error = false; s->showResult = false; }
  if (s->showResult) s->showResult = false;
  if (s->expr.length() == 0) return;
  static const char* fns[] = {
    "asin(", "acos(", "atan(", "sqrt(", "sin(", "cos(", "tan(", "log(", "abs(", "ln("
  };
  for (const char* f : fns) {
    if (s->expr.endsWith(f)) {
      s->expr.remove(s->expr.length() - strlen(f));
      return;
    }
  }
  s->expr.remove(s->expr.length() - 1);
}

static void calcInsert(CalcState* s, const String& rawTok) {
  if (s->error) return;             // 出错后必须先 AC
  String tok = rawTok;
  if (tok == "ANS") {
    tok = s->hasAns ? ("(" + s->result + ")") : String("0");
  }
  bool isOp = (tok == "+" || tok == "-" || tok == "*" || tok == "/" || tok == "^" ||
               tok == "^2" || tok == "^-1" || tok == "%");
  bool isDigit = (tok.length() == 1 && ((tok[0] >= '0' && tok[0] <= '9') || tok[0] == '.'));
  if (s->showResult) {
    if (isOp && s->hasAns)       s->expr = s->result + tok;
    else if (isDigit)            s->expr = (tok == ".") ? "0." : tok;
    else                         s->expr = tok;       // 函数 / 括号 / 常数
    s->showResult = false;
    if (s->expr.length() > 70) s->expr = s->expr.substring(0, 70);
    return;
  }
  if (s->expr.length() == 0 && tok == ".") tok = "0.";
  if (s->expr.length() + tok.length() > 70) return;
  s->expr += tok;
}

static void calcEvaluate(CalcState* s) {
  if (s->error) return;
  if (s->expr.length() == 0) return;
  double v = 0;
  if (!calcEval(s->expr, s->deg, v)) {
    s->error = true;
    s->result = "Error";
    s->showResult = true;
    return;
  }
  s->result = calcFmt(v);
  s->hasAns = (s->result != "Error");
  s->showResult = true;
}

static void calcActivate(CalcState* s, const CKey& k) {
  switch (k.act) {
    case CA_INS:  calcInsert(s, String(k.ins)); break;
    case CA_AC:
      s->expr = "";
      s->showResult = false;
      s->error = false;
      break;
    case CA_DEL:  calcBackspace(s); break;
    case CA_EQ:   calcEvaluate(s); break;
    case CA_PAGE: s->page ^= 1; break;
    case CA_DEG:  s->deg = !s->deg; break;
  }
}

static const int CK_X0 = 4, CK_Y0 = 96, CK_W = 36, CK_H = 23, CK_G = 2;

static String tailFit(Canvas& c, const String& s, int16_t maxW, const GFXfont* f) {
  if (uiTextW(c, s.c_str(), f) <= maxW) return s;
  String t = s;
  while (t.length() > 1 && uiTextW(c, (".." + t).c_str(), f) > maxW) t.remove(0, 1);
  return ".." + t;
}

static void calcDraw(void* p, Canvas& c) {
  CalcState* s = (CalcState*)p;
  c.fillScreen(0);

  // 自定义标题栏：Calc | DEG/RAD | 页切换
  c.fillRect(0, STATUS_H, SCR_W, 18, 0);
  uiText(c, 4, 32, "Calc", &FreeSans9pt7b);
  c.drawRoundRect(84, 19, 42, 15, 2, 1);
  uiCenter(c, 105, 23, s->deg ? "DEG" : "RAD", nullptr, 1);
  c.drawRoundRect(154, 19, 42, 15, 2, 1);
  uiCenter(c, 175, 23, s->page == 0 ? "f(x)" : "123", nullptr, 1);
  c.drawLine(0, 36, SCR_W - 1, 36, 1);

  // 表达式行（右对齐，过长保留尾部）
  String ex = s->expr.length() ? s->expr : String("0");
  ex = tailFit(c, ex, 190, &FreeSans9pt7b);
  int16_t ew = uiTextW(c, ex.c_str(), &FreeSans9pt7b);
  uiText(c, 196 - ew, 55, ex.c_str(), &FreeSans9pt7b);

  // 结果行
  if (s->showResult) {
    String rr = tailFit(c, s->result, 190, &FreeSans12pt7b);
    int16_t rw = uiTextW(c, rr.c_str(), &FreeSans12pt7b);
    uiText(c, 196 - rw, 86, rr.c_str(), &FreeSans12pt7b);
  }

  // 键盘
  const CKey* tab = calcTable(s);
  for (int i = 0; i < 20; i++) {
    int row = i / 5, col = i % 5;
    int x = CK_X0 + col * (CK_W + CK_G);
    int y = CK_Y0 + row * (CK_H + CK_G);
    const CKey& k = tab[i];
    bool accent = (k.act == CA_EQ);
    c.fillRect(x, y, CK_W, CK_H, accent ? 1 : 0);
    c.drawRoundRect(x, y, CK_W, CK_H, 3, 1);
    uint8_t sz = (strlen(k.label) == 1) ? 2 : 1;
    int16_t tw = (int16_t)strlen(k.label) * (sz == 2 ? 12 : 6);
    c.setFont((const GFXfont*)nullptr);
    c.setTextSize(sz);
    c.setTextColor(accent ? 0 : 1);
    c.setCursor(x + (CK_W - tw) / 2, y + (CK_H - (sz == 2 ? 14 : 8)) / 2);
    c.print(k.label);
  }
  c.setTextColor(1);
  c.setTextSize(1);
  c.setFont((const GFXfont*)nullptr);
}

static bool calcEvent(void* p, const Event& e) {
  CalcState* s = (CalcState*)p;
  if (e.type == Event::KEY) {          // BOOT 单击 = 计算
    calcEvaluate(s);
    return true;
  }
  if (e.type == Event::KEY2) {         // PWR 短按 = 切页
    s->page ^= 1;
    return true;
  }
  if (e.type != Event::TAP) return false;

  // 标题栏：DEG/RAD、页切换
  if (e.y >= STATUS_H && e.y <= 38) {
    if (e.x >= 82 && e.x <= 130) { s->deg = !s->deg; return true; }
    if (e.x >= 150 && e.x <= 198) { s->page ^= 1; return true; }
    return false;
  }
  // 键盘
  if (e.y < CK_Y0) return false;
  int row = (e.y - CK_Y0) / (CK_H + CK_G);
  int col = (e.x - CK_X0) / (CK_W + CK_G);
  if (row < 0 || row >= 4 || col < 0 || col >= 5) return false;
  int kx = CK_X0 + col * (CK_W + CK_G);
  int ky = CK_Y0 + row * (CK_H + CK_G);
  if (e.x >= kx + CK_W || e.y >= ky + CK_H) return false;   // 点中缝隙
  calcActivate(s, calcTable(s)[row * 5 + col]);
  return true;
}

const App calcApp = {
  "calc", calcCreate, calcDestroy, nullptr, nullptr,
  calcDraw, calcEvent, 0
};
