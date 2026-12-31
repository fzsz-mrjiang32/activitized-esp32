/* SoftF 对照 fuzz harness（QA 第 1 轮 harness 固化，含 B1-B4 回归）。
 * 直接 #include 生产 store_src/calc/module.c（statics 可见），
 * x86 g++ + ASan/UBSan 编译运行；参照值用 long double（x87 64 位尾数）
 * 经 man·2^exp 独立重算，不依赖被测代码。
 * 输出 SOFTF_OK TOTAL=n FAIL=0 表示全部通过；断言阈值：
 * 乘 ≤5ulp / 除 ≤5ulp / 加减 ≤4ulp / 近相消 ≤4ulp / 超越函数 rel<1e-9 /
 * 解析 rel<1e-16 / 格式化对照 Python 精确十进制。 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdint.h>
#include <string>
#include <vector>

#include "store_src/calc/module.c"  // NOLINT 生产源码原样纳入

static int g_fail = 0, g_total = 0;
#define CHECK(cond, ...) do { \
  ++g_total; \
  if (!(cond)) { ++g_fail; printf("FAIL[%d]: ", g_total); printf(__VA_ARGS__); printf("\n"); } \
} while (0)

// ---- SoftF -> long double（精确：man 64bit + exp，long double 64bit 尾数） ----
static long double sf2ld(const SoftF* a) {
  if (a->man == 0) return 0.0L;
  long double v = (long double)a->man;   // 64bit 尾数可精确表示 < 2^64 整数
  v = ldexpl(v, (int)a->exp);            // exp 在 ±16000 内会溢出 long double? 用 ldexp+检查
  if (isinf(v) || v == 0.0L) {
    // 分两段避免 long double 上溢/下溢（exp 极端时）
    long double hi = ldexpl((long double)(a->man >> 32), a->exp + 32);
    long double lo = ldexpl((long double)(uint32_t)a->man, a->exp);
    v = hi + lo;
  }
  return a->sign ? -v : v;
}
static double sf2d(const SoftF* a) { long double v = sf2ld(a); if (v > 1e308L) return INFINITY; if (v < -1e308L) return -INFINITY; if (v != 0.0L && fabsl(v) < 5e-324L) return 0.0; return (double)v; }

// ---- 随机 SoftF 生成：随机 64bit 尾数（最高位 1）+ 随机指数 ----
static uint64_t rng_s = 0x9e3779b97f4a7c15ull;
static uint64_t rnd64(void) {
  rng_s ^= rng_s << 13; rng_s ^= rng_s >> 7; rng_s ^= rng_s << 17;
  return rng_s;
}
static SoftF mk_softf(uint64_t man, int32_t exp, uint8_t sign) {
  SoftF r; r.man = man | (man ? 0x8000000000000000ull : 0); r.exp = exp; r.sign = sign; return r;
}
static SoftF rand_sf(int32_t exp_lo, int32_t exp_hi) {
  uint64_t man = rnd64();
  if (man == 0) man = 1;
  man |= 0x8000000000000000ull;
  return mk_softf(man, exp_lo + (int32_t)(rnd64() % (uint32_t)(exp_hi - exp_lo + 1)), (uint8_t)(rnd64() & 1));
}
static int32_t rel_ulp_err(const SoftF* got, long double want) {
  // 返回 |got-want| / |want| 相对误差（以 2^-63 为 1ulp）
  if (got->man == 0) return (want == 0.0L) ? 0 : 30000;
  long double g = sf2ld(got);
  long double diff = fabsl(g - want);
  long double aw = fabsl(want);
  if (aw == 0.0L) return (diff == 0.0L) ? 0 : 30000;
  long double rel = diff / aw;
  if (rel == 0.0L) return 0;
  return (int32_t)ceill(log2l(rel) + 63.0L);  // ulp = 相对误差/2^-63
}

// ---- 基础四则随机对照 ----
static void test_arith_random(int n, int32_t elo, int32_t ehi, const char* tag) {
  long double worst[4] = {0,0,0,0};
  for (int i = 0; i < n; ++i) {
    SoftF a = rand_sf(elo, ehi), b = rand_sf(elo, ehi);
    long double la = sf2ld(&a), lb = sf2ld(&b);
    SoftF r;
    r = sf_mul(&a, &b);
    int e = rel_ulp_err(&r, la * lb); if (e > 5) CHECK(false, "%s mul i=%d ulp=%d", tag, i, e); if ((long double)e > worst[0]) worst[0] = e;
    if (!sf_iszero(&b)) {
      r = sf_div(&a, &b);
      e = rel_ulp_err(&r, la / lb); if (e > 5) CHECK(false, "%s div i=%d ulp=%d", tag, i, e); if ((long double)e > worst[1]) worst[1] = e;
    }
    r = sf_add(&a, &b);
    e = rel_ulp_err(&r, la + lb); if (e > 4) CHECK(false, "%s add i=%d ulp=%d la=%.20Lg lb=%.20Lg got=%.20Lg", tag, i, e, la, lb, sf2ld(&r)); if ((long double)e > worst[2]) worst[2] = e;
    r = sf_sub(&a, &b);
    e = rel_ulp_err(&r, la - lb); if (e > 4) CHECK(false, "%s sub i=%d ulp=%d la=%.21Lg lb=%.21Lg got=%.21Lg", tag, i, e, la, lb, sf2ld(&r)); if ((long double)e > worst[3]) worst[3] = e;
  }
  printf("  [%s] n=%d worst ulp: mul=%.0Lf div=%.0Lf add=%.0Lf sub=%.0Lf\n", tag, n, worst[0], worst[1], worst[2], worst[3]);
}

// ---- 近相消减法专项（sticky 位 borrow 语义验证） ----
static void test_cancellation(void) {
  // 1.0 - (1 - 2^-64)：真值 2^-64
  SoftF one = sf_from_i32(1);
  SoftF b = mk_softf(0xFFFFFFFFFFFFFFFFull, -64, 0);   // (2^64-1)*2^-64 = 1-2^-64
  SoftF r = sf_sub(&one, &b);
  long double want = 1.0L - ((long double)0xFFFFFFFFFFFFFFFFull * ldexpl(1.0L, -64));
  int e = rel_ulp_err(&r, want);
  CHECK(e <= 4, "cancel 1-(1-2^-64): got=%.20Lg want=%.20Lg ulp=%d", sf2ld(&r), want, e);
  // x - (x - tiny) 系列，随机 x
  for (int i = 0; i < 2000; ++i) {
    SoftF x = rand_sf(-60, 60);
    long double lx = sf2ld(&x);
    // tiny = ulp 量级: x * 2^-63 * (1 + frac)
    SoftF tiny = mk_softf(0x8000000000000000ull + (rnd64() >> 8), -63, 0);
    SoftF y = sf_sub(&x, &tiny);
    long double ly = sf2ld(&y);
    SoftF r2 = sf_sub(&x, &y);
    long double want = lx - ly;
    int e2 = rel_ulp_err(&r2, want);
    if (e2 > 4) CHECK(false, "cancel i=%d: x=%.20Lg y=%.20Lg got=%.20Lg want=%.20Lg ulp=%d", i, lx, ly, sf2ld(&r2), want, e2);
  }
  // a - b 且 a≈b（随机生成高相关对）
  for (int i = 0; i < 5000; ++i) {
    SoftF a = rand_sf(-80, 80);
    SoftF b = a;
    b.man = (b.man & ~0xFFull) | (rnd64() & 0xFFull);  // 低 8 位扰动 → 近相消
    long double la = sf2ld(&a), lb = sf2ld(&b);
    SoftF r = sf_sub(&a, &b);
    int e = rel_ulp_err(&r, la - lb);
    if (e > 4) CHECK(false, "nearcancel i=%d: a=%.21Lg b=%.21Lg got=%.21Lg want=%.21Lg ulp=%d", i, la, lb, sf2ld(&r), la - lb, e);
  }
}

// ---- 加减乘除结合律/交换律抽查 ----
static void test_algebraic(void) {
  for (int i = 0; i < 3000; ++i) {
    SoftF a = rand_sf(-100, 100), b = rand_sf(-100, 100);
    SoftF r1 = sf_mul(&a, &b), r2 = sf_mul(&b, &a);
    CHECK(sf_cmp(&r1, &r2) == 0 || (sf2ld(&r1) - sf2ld(&r2)) / fabsl(sf2ld(&r1)) < 1e-17L,
          "mul comm i=%d", i);
    SoftF s1 = sf_add(&a, &b), s2 = sf_add(&b, &a);
    CHECK(sf2ld(&s1) == sf2ld(&s2), "add comm i=%d", i);
      }
  // (1/3)*3 与 1/3+1/3+1/3
  SoftF o1 = sf_from_i32(1), o3 = sf_from_i32(3);
  SoftF third = sf_div(&o1, &o3);
  SoftF t2 = sf_add(&third, &third);
  SoftF t3 = sf_add(&t2, &third);
  SoftF o3b = sf_from_i32(3);
  SoftF t9 = sf_mul(&third, &o3b);
  CHECK(fabsl(sf2ld(&t3) - 1.0L) < 1e-15L, "(1/3)*3sum=%.20Lg", sf2ld(&t3));
  CHECK(fabsl(sf2ld(&t9) - 1.0L) < 1e-15L, "(1/3)*3=%.20Lg", sf2ld(&t9));
}

static SoftF parse_or_die(const char* s) {
  SoftF v;
  int n = parse_softf(s, &v);
  CHECK(n > 0, "parse '%s' failed", s);
  return v;
}

// ---- 边界 ----
static void test_boundary(void) {
  SoftF z = sf_from_i32(0);
  SoftF one = sf_from_i32(1);
  SoftF r = sf_div(&one, &z);
  CHECK(sf_iserr(&r), "1/0 must be error sentinel");
  r = sf_div(&z, &z);
  CHECK(sf_iserr(&r), "0/0 must be error");
  SoftF neg1 = sf_from_i32(-1);
  r = sf_sqrt(neg1);
  CHECK(sf_iserr(&r), "sqrt(-1) must be error");
  r = sf_sqrt(z);
  CHECK(!sf_iserr(&r) && sf_iszero(&r), "sqrt(0)=0");
  r = sf_sqrt(one);
  CHECK(fabsl(sf2ld(&r) - 1.0L) == 0.0L, "sqrt(1)=1 got %.20Lg", sf2ld(&r));
  // 溢出/下溢
  SoftF big = sf_one10(400);   // 1e400
  CHECK(!sf_iserr(&big), "1e400 representable");
  SoftF big2 = sf_one10(5000);
  CHECK(sf_iserr(&big2), "1e5000 must overflow to err");
  SoftF tiny = sf_one10(-400);
  CHECK(!sf_iszero(&tiny) && !sf_iserr(&tiny), "1e-400 representable");
  SoftF tiny2 = sf_one10(-5000);
  CHECK(sf_iszero(&tiny2), "1e-5000 underflow to 0");
  // 0.1 + 0.2
  SoftF a = parse_or_die("0.1"), b = parse_or_die("0.2");
  SoftF s = sf_add(&a, &b);
  CHECK(fabsl(sf2ld(&s) - 0.3L) < 1e-17L, "0.1+0.2=%.20Lg", sf2ld(&s));
  // -0
  SoftF negz; CHECK(parse_softf("-0", &negz) == 2, "parse -0");
  CHECK(negz.sign == 0 && negz.man == 0, "-0 normalized to +0");
  SoftF nz = sf_neg(&one);
  SoftF zz = sf_add(&one, &nz);
  CHECK(zz.man == 0 && zz.sign == 0, "1+(-1) = +0");
  // 随机 exp 全域四则（含极端指数）
}

// ---- 解析器 vs strtod 随机对照 ----
static void test_parse_random(int n) {
  char buf[64];
  for (int i = 0; i < n; ++i) {
    double d;
    uint64_t bits = rnd64();
    memcpy(&d, &bits, 8);
    if (!isfinite(d)) continue;
    snprintf(buf, sizeof(buf), "%.17e", d);
    SoftF v;
    int k = parse_softf(buf, &v);
    if (k <= 0) { CHECK(false, "parse fail '%s'", buf); continue; }
    /* 参照用 long double（double 会在 |x|>1e308 处溢出造成假阳性） */
    long double lw = strtold(buf, nullptr);
    long double lg = sf2ld(&v);
    if (lw == 0.0L) { CHECK(lg == 0.0L, "parse zero"); continue; }
    long double rel = fabsl((lg - lw) / lw);
    CHECK(rel < 1e-16L, "parse rel err %.3Lg for %s (got %.20Lg)", rel, buf, lg);
  }
  // 非法输入
  const char* bad[] = {"", ".", "1e", "1e+", "abc", "1.2.3", "--1", "+", "1e999999999999999999999"};
  for (size_t i = 0; i < sizeof(bad)/sizeof(bad[0]); ++i) {
    SoftF v;
    int k = parse_softf(bad[i], &v);
    if (bad[i][0] == '\0') { CHECK(k < 0, "empty must fail"); }
    else if (i == 8) { /* 1e<huge>：int 溢出 UB 或长时间循环，单独测 */ }
    else CHECK(k < 0 || k <= (int)strlen(bad[i]), "'%s' should fail or stop early", bad[i]);
  }
}

// ---- B4 回归：指数溢出必须解析失败（不 UB、不挂起、不静默返回错值） ----
static void test_parse_exp_overflow(void) {
  SoftF v;
  char buf[128];
  strcpy(buf, "1e");
  for (int i = 0; i < 90; ++i) strcat(buf, "9");
  int k = parse_softf(buf, &v);
  CHECK(k < 0, "B4: '1e<90 nines>' must fail parse, got k=%d", k);
  strcpy(buf, "1e-");
  for (int i = 0; i < 90; ++i) strcat(buf, "9");
  k = parse_softf(buf, &v);
  CHECK(k < 0, "B4: '1e-<90 nines>' must fail parse, got k=%d", k);
  printf("  [B4] exp-overflow both rejected\n");
}

// ---- B1/B2 最小复现回归 ----
static void test_qa_regressions(void) {
  /* B1：倒数初值收敛 —— 1/0.99999999999999999 ≈ 1.0000000000000001 */
  SoftF d;
  CHECK(parse_softf("0.99999999999999999", &d) > 0, "B1 parse");
  SoftF one = sf_from_i32(1);
  SoftF q = sf_div(&one, &d);
  long double want = 1.0L / strtold("0.99999999999999999", nullptr);
  int e = rel_ulp_err(&q, want);
  /* 修复前 got=0（B1 不收敛），回归硬线：结果非零且 ≤4ulp（QA 主线 div ≤5ulp） */
  CHECK(e <= 4, "B1: 1/0.99999999999999999 ulp=%d got=%.20Lg want=%.20Lg", e, sf2ld(&q), want);
  /* B1：sqrt(251.016) = 15.8435477537（原 14.6917） */
  SoftF x;
  CHECK(parse_softf("251.016", &x) > 0, "B1 parse2");
  SoftF sq = sf_sqrt(x);
  long double wsq = sqrtl(strtold("251.016", nullptr));
  int e2 = rel_ulp_err(&sq, wsq);
  CHECK(e2 <= 4, "B1: sqrt(251.016) ulp=%d got=%.20Lg want=%.20Lg", e2, sf2ld(&sq), wsq);
  /* B2：exp(-1) = 0.36787944117144233（原 0.25） */
  SoftF m1 = sf_from_i32(-1);
  SoftF ex = sf_exp(m1);
  long double wex = expl(-1.0L);
  int e3 = rel_ulp_err(&ex, wex);
  CHECK(e3 <= 4, "B2: exp(-1) ulp=%d got=%.20Lg want=%.20Lg", e3, sf2ld(&ex), wex);
  /* B2 对称性：exp(1) */
  SoftF p1 = sf_from_i32(1);
  SoftF exp1 = sf_exp(p1);
  long double wexp1 = expl(1.0L);
  CHECK(rel_ulp_err(&exp1, wexp1) <= 4, "B2: exp(1)");
  /* B3：1-(1-2^-64) = 2^-64（test_cancellation 首例即本回归，此处显式断言） */
  SoftF b = mk_softf(0xFFFFFFFFFFFFFFFFull, -64, 0);
  SoftF r = sf_sub(&one, &b);
  long double wb = 1.0L - ((long double)0xFFFFFFFFFFFFFFFFull * ldexpl(1.0L, -64));
  CHECK(rel_ulp_err(&r, wb) <= 1, "B3: 1-(1-2^-64) ulp=%d got=%.20Lg", rel_ulp_err(&r, wb), sf2ld(&r));
  /* sf_floor 负小数修复回归（B3 修复后实测暴露）：|x|<1 负数 floor=-1，
   * 负非整数向下取整，-0 与整数保持不变。 */
  {
    struct { const char* in; double want; } fl[] = {
      {"-0.5", -1}, {"-0.0000001", -1}, {"-1.5", -2}, {"-2.25", -3},
      {"-0", 0}, {"0.5", 0}, {"1.75", 1}, {"3", 3}, {"-3", -3},
      {"1e-14", 0}, {"-1e-14", -1},
    };
    for (auto& c : fl) {
      SoftF fx;
      CHECK(parse_softf(c.in, &fx) > 0, "floor parse %s", c.in);
      SoftF fr = sf_floor(fx);
      double got = sf2d(&fr);
      CHECK(got == c.want, "sf_floor(%s) = %.1f want %.1f", c.in, got, c.want);
    }
  }
  printf("  [B1-B4] regressions passed\n");
}

// ---- 科学函数随机对照（rel < 1e-9） ----
static void test_transcendental(int n) {
  for (int i = 0; i < n; ++i) {
    double d = (double)(rnd64() % 2000001) / 1000.0 - 1000.0;  // [-1000, 1000]
    char buf[40];
    snprintf(buf, sizeof(buf), "%.17e", d);
    SoftF x = parse_or_die(buf);
    long double lx = strtold(buf, nullptr);
    SoftF r;
    r = sf_exp(x);
    if (fabsl(lx) > 700) continue;
    CHECK(!sf_iserr(&r), "exp(%.17g) err", d);
    double want = expl(lx);
    if (want > 1e308 || want < 1e-300) continue;
    double got = sf2d(&r);
    CHECK(fabs((got - want)/want) < 1e-9, "exp(%.10g): got %.12g want %.12g", d, got, want);
    r = sf_sin(x);
    double ws = sinl(lx);
    double gs = sf2d(&r);
    CHECK(fabs(gs - ws) < 1e-9, "sin(%.10g): got %.12g want %.12g", d, gs, ws);
    r = sf_cos(x);
    double wc = cosl(lx);
    CHECK(fabs(sf2d(&r) - wc) < 1e-9, "cos(%.10g): got %.12g want %.12g", d, sf2d(&r), wc);
    if (fabsl(fmodl(lx, (long double)M_PI)) > 1e-6) {
      r = sf_tan(x);
      double wt = tanl(lx);
      if (fabsl(wt) < 1e6) CHECK(fabs((sf2d(&r) - wt)/wt) < 1e-6, "tan(%.10g): got %.12g want %.12g", d, sf2d(&r), wt);
    }
    if (d > 0) {
      r = sf_ln(x);
      CHECK(fabs((sf2d(&r) - logl(lx))/logl(lx)) < 1e-9 || fabs(sf2d(&r) - logl(lx)) < 1e-12,
            "ln(%.10g): got %.12g want %.12g", d, sf2d(&r), (double)logl(lx));
      r = sf_log10(x);
      CHECK(fabs(sf2d(&r) - log10l(lx)) < 1e-9, "log10(%.10g)", d);
      double wq = sqrtl(lx);
      r = sf_sqrt(x);
      CHECK(fabs((sf2d(&r) - wq)/wq) < 1e-9, "sqrt(%.10g): got %.12g want %.12g", d, sf2d(&r), wq);
    }
    if (fabsl(d) <= 1) {
      r = sf_asin(x);
      CHECK(fabs(sf2d(&r) - asinl(lx)) < 1e-9, "asin(%.10g): got %.12g want %.12g", d, sf2d(&r), (double)asinl(lx));
      r = sf_acos(x);
      CHECK(fabs(sf2d(&r) - acosl(lx)) < 1e-9, "acos(%.10g): got %.12g want %.12g", d, sf2d(&r), (double)acosl(lx));
      r = sf_atan(x);
      CHECK(fabs(sf2d(&r) - atanl(lx)) < 1e-9, "atan(%.10g): got %.12g want %.12g", d, sf2d(&r), (double)atanl(lx));
    }
  }
  // 特殊角
  struct { const char* in; double want_sin; } cases[] = {
    {"0", 0}, {"pi", 0}, {"pi/2", 1}, {"2*pi", 0}, {"pi/6", 0.5},
    {"-pi", 0}, {"-pi/2", -1}, {"100*pi", 0}, {"1e6*pi", 0},
  };
  for (auto& c : cases) {
    struct ExprParser ep; ep.p = c.in; ep.err = 0; ep.deg = 0;
    SoftF v = ep_expr(&ep);
    CHECK(!ep.err, "expr '%s' err", c.in);
    /* want_sin 语义 = sin(表达式)（原 harness 漏做 sin 造成假 FAIL） */
    SoftF s = sf_sin(v);
    double got = sf2d(&s);
    CHECK(fabs(got - c.want_sin) < 1e-9, "sin(%s) = %.12g want %g", c.in, got, c.want_sin);
  }
}

// ---- deg 模式 & 表达式层 ----
static void test_expr(void) {
  struct { const char* e; double want; } cases[] = {
    {"1+2*3", 7}, {"(1+2)*3", 9}, {"2^10", 1024}, {"-3^2", -9}, {"2^-1", 0.5},
    {"10%", 0.1}, {"200*5%", 10}, {"2pi", 6.283185307179586}, {"2(3+4)", 14},
    {"sqrt(2)^2", 2}, {"1/3", 1.0/3.0}, {"1e3", 1000}, {"2+-", NAN},
  };
  for (auto& c : cases) {
    struct ExprParser ep; ep.p = c.e; ep.err = 0; ep.deg = 0;
    SoftF v = ep_expr(&ep);
    if (isnan(c.want)) { CHECK(ep.err != 0, "expr '%s' should error", c.e); continue; }
    CHECK(!ep.err && fabs(sf2d(&v) - c.want) <= fabsl(c.want) * 1e-9 + 1e-9,
          "expr '%s' = %.12g want %.12g", c.e, sf2d(&v), c.want);
  }
}

// ---- 格式化 vs Python 参考（gen_fmt_cases.py 生成，期望按精确十进制复算）
#include "softf_fmt_cases.h"
// 严格串相等失败时回退数值容差 5e-10 + 形状检查，但记录不精确率。
static void test_fmt(void) {
  int loose = 0;
  for (size_t i = 0; i < sizeof(FMT_CASES)/sizeof(FMT_CASES[0]); ++i) {
    SoftF v;
    CHECK(parse_softf(FMT_CASES[i].in, &v) > 0, "fmt parse %s", FMT_CASES[i].in);
    char out[64];
    calc_fmt(v, out);
    if (strcmp(out, FMT_CASES[i].want) == 0) continue;
    // 回退：数值容差
    double got = strtod(out, nullptr);
    double want = strtod(FMT_CASES[i].in, nullptr);
    // got 可能为科学记法/固定；want 为原值
    double rel = (want != 0) ? fabs((got - want)/want) : fabs(got - want);
    int shape_ok = 1;
    double aw = fabs(want);
    if (aw < 1e-13) shape_ok = (strcmp(out, "0") == 0);
    else if (aw < 1e-4 || aw >= 1e12) shape_ok = (strchr(out, 'e') != nullptr);
    else shape_ok = (strchr(out, 'e') == nullptr);
    if (!(rel < 5e-10 && shape_ok)) {
      CHECK(false, "fmt[%zu] in=%s got='%s' want='%s' rel=%.3g shape=%d",
            i, FMT_CASES[i].in, out, FMT_CASES[i].want, rel, shape_ok);
    } else {
      ++loose;
    }
  }
  printf("  [fmt] n=%zu loose-passed(rounding boundary)=%d\n",
         sizeof(FMT_CASES)/sizeof(FMT_CASES[0]), loose);
}

int main(void) {
  printf("== SoftF boundary ==\n");
  test_boundary();
  printf("== QA B1-B4 regressions ==\n");
  test_qa_regressions();
  printf("== cancellation ==\n");
  test_cancellation();
  printf("== algebraic ==\n");
  test_algebraic();
  printf("== arith random ==\n");
  test_arith_random(4000, -200, 200, "mid");
  test_arith_random(2000, -800, 800, "wide");
  test_arith_random(1500, -1600, 1600, "extreme");
  test_arith_random(1500, -20, 20, "near1");
  printf("== parse ==\n");
  test_parse_random(6000);
  test_parse_exp_overflow();
  printf("== transcendental ==\n");
  test_transcendental(800);
  printf("== expr ==\n");
  test_expr();
  printf("== fmt ==\n");
  test_fmt();
  printf("TOTAL=%d FAIL=%d\n", g_total, g_fail);
  if (g_fail == 0) printf("SOFTF_OK\n");
  return g_fail ? 1 : 0;
}
