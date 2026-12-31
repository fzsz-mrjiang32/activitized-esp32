/* 计算器驻留 ELF App（ABI v2，原内置版 apps_calc.cpp 外置化）。
 * 表达式递归下降求值 + 双页键盘（基本/科学），坐标与交互和内置版一致：
 *   BOOT 单击 = 计算；PWR 单击 = 基本/科学页切换；BOOT 双击 = 返回（BACK 未消费）。
 *
 * freestanding 数值层定稿：QEMU 8.2 xtensa linux-user 未解码 muluh，libgcc 软浮点
 * __muldf3 含 muluh（QEMU 实测 SIGSEGV），因此模块自带纯整数软浮点 SoftF：
 * 64 位尾数 + 32 位指数的二进制浮点，乘法用 4x32 位部分积、除法用牛顿迭代求倒数
 * （纯乘法）、加减用指数对齐移位；不含任何浮点指令与 muluh/quou。
 * 截断舍入单次误差 <= 2^-63（约 1.1e-19），远优于科学函数 1e-9 的精度目标。
 * 字符串转数值/格式化输出亦为自有实现（无 strtod/snprintf，非 2 幂整数除法一律回避）。
 *
 * API 消耗面：draw_fill_rect/draw_rect/draw_text/text_width + 4 必需符号（无键盘）。 */
#include "act_module_api.h"

/* ================= v2 能力探测唯一范式 ================= */
static int api_is_v2(const ActModuleApi* api) {
  return api && api->abi_version >= 2u &&
         api->struct_size >= __builtin_offsetof(ActModuleApi, kb_close) +
                             sizeof(ActAppKbCloseFn);
}

/* ================= 纯整数软浮点 SoftF =================
 * 值 = sign * man * 2^exp；man 规格化在 [2^63, 2^64)；man==0 表示零。
 * exp >= 16000 为溢出哨兵（inf 语义，调用方按错误处理）。 */
typedef struct { uint64_t man; int32_t exp; uint8_t sign; } SoftF;

static const int32_t SF_INF_EXP = 16000;
static const uint64_t SF_TOPBIT = 0x8000000000000000ull;

static int sf_iszero(const SoftF* a) { return a->man == 0u; }
static int sf_iserr(const SoftF* a) { return a->exp >= SF_INF_EXP; }

static SoftF sf_sub(const SoftF* a, const SoftF* b);   /* 前置声明：sf_recip/sf_div 使用 */
static SoftF sf_add(const SoftF* a, const SoftF* b);   /* 前置声明：sf_div 残差校正使用 */
static int sf_cmp(const SoftF* a, const SoftF* b);     /* 前置声明：sf_recip 收敛判据使用 */

/* 规格化：man 左移到最高位；sticky 为被丢弃低位的进给（仅影响 1ulp） */
static void sf_norm(SoftF* x, uint64_t sticky) {
  if (x->man == 0u) return;
  while ((x->man & SF_TOPBIT) == 0u) {
    x->man = (x->man << 1) | (sticky >> 63);
    sticky <<= 1;
    --x->exp;
    if (x->exp < -16000) { x->man = 0u; x->exp = 0; x->sign = 0u; return; }  /* 下溢为 0 */
  }
}

static SoftF sf_from_i32(int32_t v) {
  SoftF r;
  r.sign = v < 0 ? 1u : 0u;
  uint32_t a = v < 0 ? (uint32_t)(-(v + 1)) + 1u : (uint32_t)v;
  r.man = (uint64_t)a;
  r.exp = 0;
  if (r.man == 0u) r.sign = 0u;
  sf_norm(&r, 0u);
  return r;
}

/* 32x32 -> 64 位乘（16 位 limb 手工实现；32 位乘只取低 32 位 -> 仅 mull 指令） */
static uint32_t sf_mul32full(uint32_t a, uint32_t b, uint32_t* lo) {
  uint32_t a0 = a & 0xFFFFu, a1 = a >> 16u;
  uint32_t b0 = b & 0xFFFFu, b1 = b >> 16u;
  uint32_t p00 = a0 * b0;              /* < 2^32，仅低 32 位乘法 */
  uint32_t p01 = a0 * b1;
  uint32_t p10 = a1 * b0;
  uint32_t p11 = a1 * b1;
  uint64_t mid = (uint64_t)p01 + (uint64_t)p10 + (uint64_t)(p00 >> 16);
  *lo = (uint32_t)(mid << 16) | (p00 & 0xFFFFu);
  return (uint32_t)((uint64_t)p11 + (mid >> 16));
}

/* 64x64 -> 128 位乘（纯 32 位 mull + 64 位加法，全程无 muluh/quou） */
static void sf_mul64wide(uint64_t a, uint64_t b, uint64_t* hi, uint64_t* lo) {
  uint32_t al = (uint32_t)a, ah = (uint32_t)(a >> 32);
  uint32_t bl = (uint32_t)b, bh = (uint32_t)(b >> 32);
  uint32_t ll, hah, hl, hh;
  uint32_t pll = sf_mul32full(al, bl, &ll);
  uint32_t pah = sf_mul32full(al, bh, &hah);
  uint32_t phl = sf_mul32full(ah, bl, &hl);
  uint32_t phh = sf_mul32full(ah, bh, &hh);
  /* 位域装配：bits0..31=ll, 32..63=hl+hah+pll, 64..95=hh+phl+pah+进位,
   * 96..127=phh+进位 */
  uint64_t t1 = (uint64_t)hl + (uint64_t)hah + (uint64_t)pll;
  uint64_t t2 = (uint64_t)hh + (uint64_t)phl + (uint64_t)pah + (t1 >> 32);
  uint64_t t3 = (uint64_t)phh + (uint32_t)(t2 >> 32);
  *lo = ((uint64_t)(uint32_t)t1 << 32) | (uint64_t)ll;
  *hi = ((uint64_t)(uint32_t)t3 << 32) | (uint32_t)t2;
}

static SoftF sf_mul(const SoftF* a, const SoftF* b) {
  SoftF r;
  if (sf_iszero(a) || sf_iszero(b)) { r.man = 0u; r.exp = 0; r.sign = 0u; return r; }
  if (sf_iserr(a) || sf_iserr(b)) { r.man = 0u; r.exp = SF_INF_EXP; r.sign = 0u; return r; }
  uint64_t hi, lo;
  sf_mul64wide(a->man, b->man, &hi, &lo);
  r.man = hi;
  r.exp = a->exp + b->exp + 64;
  r.sign = a->sign ^ b->sign;
  sf_norm(&r, lo);
  return r;
}

/* 倒数：牛顿迭代 y_{n+1} = y*(2 - d*y)，纯乘法。
 * B1：初值取线性插值 1/u ≈ 1.5 - u/2（u = d.man·2^-63 ∈ [1,2)），相对误差
 * |e0| ≤ 1/8（原指数构造法 |e0|→1 不收敛）；牛顿平方收敛 7 次内达 2^-63，
 * 上限 8 并加 dy≈1 / y 不动双收敛判据防死点停滞。 */
static SoftF sf_recip(const SoftF* d) {
  SoftF y;
  /* M0 = (1.5 - u/2)·2^63 = 3·2^62 - d.man>>1（截断误差 ≤2^-62 可忽略） */
  y.man = (3ull << 62) - (d->man >> 1);
  y.exp = -126 - d->exp;    /* 值 = M0·2^(-126-d.exp) = (1.5-u/2)·2^(-63-d.exp) */
  y.sign = d->sign;
  sf_norm(&y, 0u);
  SoftF two = sf_from_i32(2);
  SoftF one = sf_from_i32(1);
  for (int i = 0; i < 8; ++i) {
    SoftF dy = sf_mul(d, &y);
    if (sf_cmp(&dy, &one) == 0) break;    /* d*y == 1：已收敛 */
    SoftF t = sf_sub(&two, &dy);
    SoftF ny = sf_mul(&y, &t);
    if (sf_cmp(&ny, &y) == 0) break;      /* y 不再变化：停滞即收敛 */
    y = ny;
    if (sf_iserr(&y) || sf_iszero(&y)) break;
  }
  return y;
}

static SoftF sf_div(const SoftF* a, const SoftF* b) {
  if (sf_iszero(b)) { SoftF z = {0u, SF_INF_EXP, 0u}; return z; }  /* 除零按错误哨兵 */
  if (sf_iszero(a)) { SoftF z = {0u, 0, 0}; return z; }
  /* q0 = a·(1/b) 后做一步残差校正 q = q0 + (a - q0·b)/b：
   * 相近相减精确 + 校正项相对量级 = recip 误差，总误差压回 ≤1ulp（QA 阈值 ≤2ulp） */
  SoftF recip = sf_recip(b);
  SoftF q = sf_mul(a, &recip);
  SoftF qb = sf_mul(&q, b);
  SoftF rem = sf_sub(a, &qb);
  SoftF dq = sf_mul(&rem, &recip);
  return sf_add(&q, &dq);
}

/* 指数对齐加减：subtract=0 同号相加，1 异号相减（大减小） */
static SoftF sf_addmag(const SoftF* a, const SoftF* b, int subtract) {
  const SoftF* big = a;
  const SoftF* small = b;
  int sign = a->sign;
  if (b->exp > a->exp || (b->exp == a->exp && b->man > a->man)) {
    big = b;
    small = a;
    sign = b->sign;
  }
  SoftF r;
  int32_t ediff = big->exp - small->exp;
  if (ediff >= 64) {
    r = *big;   /* 小数比大数小 2^-64 以上：加法取大数，减法丢弃不足 1ulp */
    return r;
  }
  uint64_t sticky = ediff ? (small->man << (64 - ediff)) : 0u;
  uint64_t sm = small->man >> ediff;
  if (!subtract) {
    uint64_t sum = big->man + sm;
    r.man = sum;
    r.exp = big->exp;
    r.sign = (uint8_t)sign;
    if (sum < big->man) {
      /* 64 位溢出：右移一位（丢最低位进 sticky） */
      sticky |= (sum & 1u) << 63;
      r.man = (sum >> 1) | SF_TOPBIT;
      r.exp += 1;
    }
    sf_norm(&r, sticky);
  } else {
    /* B3：减法真值 = (big.man - sm - f)·2^big.exp，f = small 被移出的小数
     * （sticky 原按加法语义拼接会得 diff+f，近相消最高 3 倍错）。
     * 补数语义：D=diff≥1 且 f>0 时真值 = (D-1 + (1-f))·2^big.exp，
     * 其中 1-f 的 2^-64 网格位流 = ((1<<ediff)-lowbits) << (64-ediff)。 */
    uint64_t lowbits = ediff ? (small->man & (((uint64_t)1 << ediff) - 1u)) : 0u;
    uint64_t diff = big->man - sm;
    if (diff == 0u && lowbits == 0u) { r.man = 0u; r.sign = 0u; return r; }
    if (diff == 0u) {
      /* 整数部分相消：真值 = ±lowbits·2^small.exp（small 略大，符号取 small） */
      r.man = lowbits;
      r.exp = small->exp;
      r.sign = small->sign;
      sf_norm(&r, 0u);
      return r;
    }
    r.sign = (uint8_t)sign;
    if (lowbits == 0u) {
      r.man = diff;                       /* 无被移出小数：精确整数 */
      r.exp = big->exp;
      sf_norm(&r, 0u);
      return r;
    }
    /* 真值 = (D-1)·2^E + (1-f)·2^E，两段同号经 sticky 加法精确拼接：
     * hi_part = (D-1)·2^E；frac = (2^ediff - lowbits)·2^(E-ediff) = (1-f)·2^E。 */
    SoftF hi_part, frac;
    hi_part.man = diff - 1u;
    hi_part.exp = big->exp;
    hi_part.sign = (uint8_t)sign;
    sf_norm(&hi_part, 0u);
    frac.man = (((uint64_t)1 << ediff) - lowbits);
    frac.exp = big->exp - ediff;
    frac.sign = (uint8_t)sign;
    sf_norm(&frac, 0u);
    if (sf_iszero(&hi_part)) return frac;   /* D=1：结果就是 (1-f)·2^E */
    return sf_addmag(&hi_part, &frac, 0);
  }
  return r;
}

static SoftF sf_add(const SoftF* a, const SoftF* b) {
  if (sf_iszero(a)) return *b;
  if (sf_iszero(b)) return *a;
  if (sf_iserr(a) || sf_iserr(b)) { SoftF z = {0u, SF_INF_EXP, 0u}; return z; }
  if (a->sign == b->sign) return sf_addmag(a, b, 0);
  return sf_addmag(a, b, 1);
}

static SoftF sf_sub(const SoftF* a, const SoftF* b) {
  SoftF nb = *b;
  if (nb.man != 0u) nb.sign ^= 1u;
  return sf_add(a, &nb);
}

static SoftF sf_neg(const SoftF* a) {
  SoftF r = *a;
  if (r.man != 0u) r.sign ^= 1u;
  return r;
}

static SoftF sf_abs(SoftF x) { x.sign = 0u; return x; }

/* 全序比较：1 = a>b, -1 = a<b, 0 = a==b */
static int sf_cmp(const SoftF* a, const SoftF* b) {
  int za = sf_iszero(a), zb = sf_iszero(b);
  if (za && zb) return 0;
  if (za) return b->sign ? 1 : -1;
  if (zb) return a->sign ? -1 : 1;
  if (a->sign != b->sign) return a->sign ? -1 : 1;
  if (a->exp != b->exp) return a->exp > b->exp ? 1 : -1;
  if (a->man != b->man) return a->man > b->man ? 1 : -1;
  return 0;
}

/* 截断取整到 int32（超范围钳位） */
static int32_t sf_to_i32(const SoftF* a) {
  if (sf_iszero(a) || sf_iserr(a)) return 0;
  int32_t shift = -a->exp;             /* man * 2^exp，man 最高位为 1 */
  if (shift >= 64) return 0;
  uint64_t v = a->man >> shift;
  if (v > 2147483647u) return a->sign ? (-2147483647 - 1) : 2147483647;
  int32_t r = (int32_t)v;
  return a->sign ? -r : r;
}

/* x * 10^p（p 可为负）；溢出返回错误哨兵、下溢返回 0 */
static SoftF sf_scale10(const SoftF* x, int32_t p) {
  SoftF r = *x;
  SoftF ten = sf_from_i32(10);
  while (p > 0) {
    r = sf_mul(&r, &ten);
    if (sf_iserr(&r)) return r;
    --p;
  }
  if (p < 0) {
    SoftF one = sf_from_i32(1);
    SoftF inv = sf_div(&one, &ten);    /* 0.1 */
    while (p < 0) {
      r = sf_mul(&r, &inv);
      if (sf_iszero(&r)) return r;
      ++p;
    }
  }
  return r;
}

/* ================= 常数 ================= */

/* 1 * 10^p（p 可为负），替代散落的 sf_scale10(&sf_from_i32(1), p) 临时量 */
static SoftF sf_one10(int32_t p) {
  SoftF one = sf_from_i32(1);
  return sf_scale10(&one, p);
}

/* 常数构造：无符号整数 v * 10^p10（部分常数超过 int32，须走 u64 通道） */
static SoftF sf_const_u64(uint64_t v, int32_t p10) {
  SoftF r;
  r.man = v;
  r.exp = 0;
  r.sign = 0u;
  sf_norm(&r, 0u);
  return sf_scale10(&r, p10);
}

static SoftF sf_pi(void)     { return sf_const_u64(3141592653589793238ull, -18); }
static SoftF sf_halfpi(void) { SoftF p = sf_pi(); SoftF two = sf_from_i32(2); return sf_div(&p, &two); }
static SoftF sf_ln2(void)    { return sf_const_u64(6931471805599453094ull, -19); }
static SoftF sf_ln10(void)   { return sf_const_u64(2302585092994045684ull, -18); }
static SoftF sf_e(void)      { return sf_const_u64(2718281828459045235ull, -18); }

/* ================= 数学函数 ================= */

static SoftF sf_floor(SoftF x) {
  if (sf_iszero(&x) || sf_iserr(&x)) return x;
  if (x.exp > 0) return x;                       /* 已是整数 */
  int32_t shift = -x.exp;
  if (shift >= 64) {
    /* |x|<1：正数 floor=0；负数（含小数部分）floor=-1（B3 后实测暴露） */
    if (x.sign) { SoftF m1 = sf_from_i32(-1); return m1; }
    SoftF z = {0u, 0, 0};
    return z;
  }
  uint64_t ip = x.man >> shift;
  SoftF r;
  r.man = ip;
  r.exp = 0;
  r.sign = x.sign;
  sf_norm(&r, 0u);
  if (x.sign) {
    /* 负数截断向零，floor 需再减 1（存在被丢弃的小数位时） */
    uint64_t lost = shift ? (x.man & (((uint64_t)1 << shift) - 1u)) : 0u;
    if (lost) {
      SoftF one = sf_from_i32(1);
      r = sf_sub(&r, &one);
    }
  }
  return r;
}

static SoftF sf_sqrt(SoftF x) {
  if (sf_iszero(&x)) return x;
  if (x.sign || sf_iserr(&x)) { SoftF z = {0u, SF_INF_EXP, 0u}; return z; }
  SoftF two = sf_from_i32(2);
  SoftF g;
  g.man = x.man >> 1;
  g.exp = (x.exp >> 1) - 1;
  g.sign = 0u;
  sf_norm(&g, 0u);
  SoftF one = sf_from_i32(1);
  SoftF eps = sf_scale10(&one, -18);   /* 1e-18 */
  for (int i = 0; i < 60; ++i) {
    SoftF q = sf_div(&x, &g);
    SoftF sum = sf_add(&g, &q);
    SoftF n = sf_div(&sum, &two);
    SoftF d = sf_abs(sf_sub(&n, &g));
    g = n;
    SoftF ga = sf_abs(g);
    SoftF rel = sf_div(&d, &ga);
    if (sf_cmp(&rel, &eps) < 0) break;
  }
  return g;
}

static SoftF sf_exp(SoftF x) {
  SoftF ln2 = sf_ln2();
  SoftF two = sf_from_i32(2);
  /* k = floor(x/ln2)，r = x - k*ln2 ∈ [-ln2/2, ln2/2] */
  SoftF q = sf_div(&x, &ln2);
  SoftF k = sf_floor(q);
  SoftF kln = sf_mul(&k, &ln2);
  SoftF r = sf_sub(&x, &kln);
  /* 除法截断可能使 r 越界：把 r 拉回 [-ln2/2, ln2/2]（等价调整 k） */
  {
    SoftF two_e = sf_from_i32(2);
    SoftF half_ln2 = sf_div(&ln2, &two_e);
    SoftF one = sf_from_i32(1);
    while (sf_cmp(&r, &half_ln2) > 0) {
      r = sf_sub(&r, &ln2);
      k = sf_add(&k, &one);
    }
    SoftF neg_half = sf_neg(&half_ln2);
    while (sf_cmp(&r, &neg_half) < 0) {
      r = sf_add(&r, &ln2);
      k = sf_sub(&k, &one);
    }
  }
  /* Taylor 14 项：0.347^15/15! ~ 1e-19 */
  SoftF term = sf_from_i32(1);
  SoftF sum = sf_from_i32(1);
  for (int i = 1; i <= 14; ++i) {
    SoftF fi = sf_from_i32(i);
    term = sf_mul(&term, &r);
    term = sf_div(&term, &fi);
    sum = sf_add(&sum, &term);
    if (sf_iszero(&term)) break;
  }
  /* 2^k 平方-乘（base 从 2 起反复自乘，按位累乘到 p；p*=2 逐位是错的） */
  int32_t kk = sf_to_i32(&k);
  SoftF p = sf_from_i32(1);
  SoftF base = two;
  int neg = kk < 0;
  uint32_t a = neg ? (uint32_t)(-kk) : (uint32_t)kk;
  if (a > 1100u) { SoftF z = {0u, SF_INF_EXP, 0u}; return z; }
  while (a) {
    if (a & 1u) p = sf_mul(&p, &base);
    base = sf_mul(&base, &base);
    a >>= 1;
    if (sf_iserr(&p) || sf_iserr(&base)) break;
  }
  if (neg) {
    /* B2：1/2^k 还须乘 Taylor 和 e^r（原漏乘系统性丢 e^r ∈ [0.707,1.414] 因子） */
    SoftF one = sf_from_i32(1);
    SoftF inv = sf_div(&one, &p);
    return sf_mul(&inv, &sum);
  }
  return sf_mul(&sum, &p);
}

static SoftF sf_ln(SoftF x) {
  if (sf_iszero(&x) || x.sign || sf_iserr(&x)) {
    SoftF z = {0u, SF_INF_EXP, 0u};
    return z;
  }
  SoftF two = sf_from_i32(2);
  SoftF v15 = sf_from_i32(15);
  SoftF v75 = sf_from_i32(75);
  SoftF half15 = sf_scale10(&v15, -1);   /* 1.5 */
  SoftF p75 = sf_scale10(&v75, -2);      /* 0.75 */
  SoftF r = x;
  int32_t k = 0;
  while (sf_cmp(&r, &half15) >= 0) { r = sf_div(&r, &two); ++k; }
  while (sf_cmp(&r, &p75) < 0) { r = sf_mul(&r, &two); --k; }
  /* ln(m) = 2*atanh(z), z=(m-1)/(m+1)，m ∈ [0.75,1.5) -> |z| <= 0.2 */
  SoftF one = sf_from_i32(1);
  SoftF num = sf_sub(&r, &one);
  SoftF den = sf_add(&r, &one);
  SoftF z = sf_div(&num, &den);
  SoftF z2 = sf_mul(&z, &z);
  SoftF p = z;
  SoftF sum = sf_from_i32(0);
  for (int i = 0; i < 12; ++i) {
    SoftF fi = sf_from_i32(2 * i + 1);
    SoftF t = sf_div(&p, &fi);
    sum = sf_add(&sum, &t);
    p = sf_mul(&p, &z2);
    if (sf_iszero(&p)) break;
  }
  SoftF lnm = sf_mul(&sum, &two);
  SoftF kk = sf_from_i32(k);
  SoftF l2 = sf_ln2();
  SoftF kln = sf_mul(&kk, &l2);
  return sf_add(&lnm, &kln);
}

static SoftF sf_log10(SoftF x) {
  SoftF l10 = sf_ln10();
  SoftF l = sf_ln(x);
  return sf_div(&l, &l10);
}

static SoftF sf_pow(SoftF a, SoftF b) {
  SoftF zero = sf_from_i32(0);
  SoftF two = sf_from_i32(2);
  SoftF one = sf_from_i32(1);
  if (sf_cmp(&a, &zero) == 0) {
    if (b.sign) { SoftF z = {0u, SF_INF_EXP, 0u}; return z; }
    return zero;
  }
  if (a.sign) {
    /* 负底数仅支持整数指数（覆盖 x^2 / ^-1 用例） */
    SoftF bf = sf_floor(b);
    if (sf_cmp(&bf, &b) != 0) { SoftF z = {0u, SF_INF_EXP, 0u}; return z; }
    SoftF pa = sf_abs(a);
    SoftF r = sf_pow(pa, b);
    /* 奇指数取反：奇偶位 = bf - 2*floor(bf/2) */
    SoftF half = sf_div(&bf, &two);
    SoftF fh = sf_floor(half);
    SoftF fh2 = sf_mul(&fh, &two);
    SoftF rem2 = sf_sub(&bf, &fh2);
    if (sf_cmp(&rem2, &one) == 0) r = sf_neg(&r);
    return r;
  }
  SoftF lna = sf_ln(a);
  SoftF bl = sf_mul(&b, &lna);
  return sf_exp(bl);
}

/* sin 核（Taylor，输入已约到 [-pi,pi]） */
static SoftF sf_sin_core(SoftF x) {
  SoftF term = x;
  SoftF sum = x;
  SoftF x2 = sf_mul(&x, &x);
  for (int i = 1; i <= 15; ++i) {
    SoftF fi = sf_from_i32(2 * i * (2 * i + 1));
    term = sf_mul(&term, &x2);
    term = sf_neg(&term);
    term = sf_div(&term, &fi);
    sum = sf_add(&sum, &term);
    if (sf_iszero(&term)) break;
  }
  return sum;
}

static SoftF sf_sin_reduce(SoftF x) {
  SoftF pi = sf_pi();
  SoftF twopi = sf_add(&pi, &pi);
  SoftF xp = sf_add(&x, &pi);
  SoftF n = sf_floor(sf_div(&xp, &twopi));
  SoftF nt = sf_mul(&n, &twopi);
  return sf_sub(&x, &nt);
}

static SoftF sf_sin(SoftF x) {
  return sf_sin_core(sf_sin_reduce(x));
}

static SoftF sf_cos(SoftF x) {
  SoftF halfpi = sf_halfpi();
  SoftF r = sf_sin_reduce(x);
  SoftF c = sf_sub(&halfpi, &r);
  return sf_sin_core(sf_sin_reduce(c));
}

static SoftF sf_tan(SoftF x) {
  SoftF c = sf_cos(x);
  if (sf_iszero(&c) || sf_iserr(&c)) { SoftF z = {0u, SF_INF_EXP, 0u}; return z; }
  SoftF s = sf_sin(x);
  return sf_div(&s, &c);
}

static SoftF sf_atan(SoftF x) {
  int neg = x.sign;
  x.sign = 0u;
  SoftF one = sf_from_i32(1);
  SoftF acc = sf_from_i32(0);
  if (sf_cmp(&x, &one) > 0) {
    SoftF ix = sf_div(&one, &x);
    SoftF inner = sf_atan(ix);
    SoftF hp = sf_halfpi();
    acc = sf_sub(&hp, &inner);
  } else {
    /* 恒等式 atan(x)=atan(0.25)+atan((x-0.25)/(1+0.25x)) 缩到 |x|<=0.25 */
    SoftF v25 = sf_from_i32(25);
    SoftF c = sf_scale10(&v25, -2);
    /* atan(0.25) = 0.24497866312686415417：u64 通道构造（超 int32） */
    SoftF q = sf_const_u64(2449786631268641542ull, -19);
    int guard = 0;
    while (sf_cmp(&x, &c) > 0 && guard++ < 24) {
      SoftF num = sf_sub(&x, &c);
      SoftF cx = sf_mul(&c, &x);
      SoftF den = sf_add(&one, &cx);
      x = sf_div(&num, &den);
      acc = sf_add(&acc, &q);
    }
    /* Taylor 10 项（终值 |x|<=0.25，配合缩减满足 1e-9 精度目标） */
    SoftF p = x;
    SoftF sum = sf_from_i32(0);
    SoftF x2 = sf_mul(&x, &x);
    int sign = 1;
    for (int i = 0; i < 10; ++i) {
      SoftF fi = sf_from_i32(2 * i + 1);
      SoftF t = sf_div(&p, &fi);
      if (sign > 0) sum = sf_add(&sum, &t);
      else          sum = sf_sub(&sum, &t);
      p = sf_mul(&p, &x2);
      sign = -sign;
    }
    acc = sf_add(&acc, &sum);
  }
  return neg ? sf_neg(&acc) : acc;
}

static SoftF sf_asin(SoftF x) {
  SoftF one = sf_from_i32(1);
  SoftF one_neg = sf_from_i32(1);
  SoftF none = sf_neg(&one_neg);
  SoftF ax = sf_abs(x);
  if (sf_cmp(&ax, &one) > 0) { SoftF z = {0u, SF_INF_EXP, 0u}; return z; }
  if (sf_cmp(&x, &one) == 0) return sf_halfpi();
  if (sf_cmp(&x, &none) == 0) { SoftF hp = sf_halfpi(); return sf_neg(&hp); }
  SoftF x2 = sf_mul(&x, &x);
  SoftF t = sf_sub(&one, &x2);
  SoftF rt = sf_sqrt(t);
  SoftF inner = sf_div(&x, &rt);
  return sf_atan(inner);
}

static SoftF sf_acos(SoftF x) {
  SoftF a = sf_asin(x);
  if (sf_iserr(&a)) return a;
  SoftF hp2 = sf_halfpi();
  return sf_sub(&hp2, &a);
}

/* ================= 字符分类与自有 str->SoftF ================= */

static int c_isdigit(char c) { return c >= '0' && c <= '9'; }
static int c_isalpha(char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}
static char c_lower(char c) {
  return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
}

/* [+-]?digits[.digits][(e|E)[+-]digits]；返回结束位置（-1 = 非法） */
static int parse_softf(const char* s, SoftF* out) {
  const char* p = s;
  int neg = 0;
  if (*p == '+' || *p == '-') { neg = (*p == '-'); ++p; }
  const char* intstart = p;
  while (c_isdigit(*p)) ++p;
  int has_dot = 0;
  if (*p == '.') { has_dot = 1; ++p; }
  const char* fracstart = p;
  while (c_isdigit(*p)) ++p;
  if (p == intstart && (!has_dot || p == fracstart)) return -1;
  SoftF v = sf_from_i32(0);
  SoftF ten = sf_from_i32(10);
  for (const char* q = intstart; q < p && *q != '.'; ++q) {
    SoftF d = sf_from_i32(*q - '0');
    v = sf_mul(&v, &ten);
    v = sf_add(&v, &d);
  }
  if (has_dot) {
    SoftF f = sf_from_i32(0);
    SoftF one_c = sf_from_i32(1);
    SoftF tenth = sf_scale10(&one_c, -1);   /* 0.1 */
    SoftF w = tenth;
    for (const char* q = fracstart; q < p; ++q) {
      SoftF d = sf_from_i32(*q - '0');
      SoftF dw = sf_mul(&d, &w);
      f = sf_add(&f, &dw);
      w = sf_mul(&w, &tenth);
    }
    v = sf_add(&v, &f);
  }
  if (*p == 'e' || *p == 'E') {
    ++p;
    int eneg = 0;
    if (*p == '+' || *p == '-') { eneg = (*p == '-'); ++p; }
    if (!c_isdigit(*p)) return -1;
    int e = 0;
    while (c_isdigit(*p)) {
      e = e * 10 + (*p - '0');
      if (e > 99999) return -1;   /* B4：钳位防 signed 溢出 UB 与 sf_scale10 巨循环 */
      ++p;
    }
    SoftF one_e = sf_from_i32(1);
    SoftF m = sf_scale10(&one_e, eneg ? -e : e);
    if (sf_iserr(&m)) return -1;
    v = sf_mul(&v, &m);
    if (sf_iserr(&v)) return -1;
  }
  *out = neg ? sf_neg(&v) : v;
  return (int)(p - s);
}

/* ================= 表达式递归下降求值（移植自内置 ExprParser） ================= */

struct ExprParser {
  const char* p;
  int err;
  int deg;
};

static SoftF ep_expr(struct ExprParser* ep);

static SoftF ep_to_rad(struct ExprParser* ep, SoftF x) {
  if (!ep->deg) return x;
  SoftF pi = sf_pi();
  SoftF num = sf_mul(&x, &pi);
  SoftF den = sf_from_i32(180);
  return sf_div(&num, &den);
}

static SoftF ep_from_rad(struct ExprParser* ep, SoftF x) {
  if (!ep->deg) return x;
  SoftF pi = sf_pi();
  SoftF v180 = sf_from_i32(180);
  SoftF num = sf_mul(&x, &v180);
  return sf_div(&num, &pi);
}

static void ep_skip(struct ExprParser* ep) { while (*ep->p == ' ') ++ep->p; }

static SoftF ep_unary(struct ExprParser* ep);

static SoftF ep_primary(struct ExprParser* ep) {
  ep_skip(ep);
  if (*ep->p == '(') {
    ++ep->p;
    SoftF v = ep_expr(ep);
    ep_skip(ep);
    if (*ep->p != ')') { ep->err = 1; return v; }
    ++ep->p;
    return v;
  }
  if (c_isdigit(*ep->p) || *ep->p == '.') {
    SoftF v;
    int n = parse_softf(ep->p, &v);
    if (n <= 0) { ep->err = 1; return sf_from_i32(0); }
    ep->p += n;
    return v;
  }
  if (c_isalpha(*ep->p)) {
    char name[16];
    int n = 0;
    while (c_isalpha(*ep->p) && n < 15) name[n++] = c_lower(*ep->p++);
    name[n] = '\0';
    if (name[0] == 'p' && name[1] == 'i' && name[2] == '\0') return sf_pi();
    if (name[0] == 'e' && name[1] == '\0') return sf_e();
    ep_skip(ep);
    if (*ep->p != '(') { ep->err = 1; return sf_from_i32(0); }
    ++ep->p;
    SoftF a = ep_expr(ep);
    ep_skip(ep);
    if (*ep->p != ')') { ep->err = 1; return a; }
    ++ep->p;
    if (!ep->err) {
      if (name[0]=='s' && name[1]=='i' && name[2]=='n' && name[3]=='\0') return sf_sin(ep_to_rad(ep, a));
      if (name[0]=='c' && name[1]=='o' && name[2]=='s' && name[3]=='\0') return sf_cos(ep_to_rad(ep, a));
      if (name[0]=='t' && name[1]=='a' && name[2]=='n' && name[3]=='\0') return sf_tan(ep_to_rad(ep, a));
      if (name[0]=='a' && name[1]=='s' && name[2]=='i' && name[3]=='n' && name[4]=='\0') {
        SoftF one = sf_from_i32(1);
        SoftF aa = sf_abs(a);
        if (sf_cmp(&aa, &one) > 0) { ep->err = 1; return a; }
        return ep_from_rad(ep, sf_asin(a));
      }
      if (name[0]=='a' && name[1]=='c' && name[2]=='o' && name[3]=='s' && name[4]=='\0') {
        SoftF one = sf_from_i32(1);
        SoftF aa2 = sf_abs(a);
        if (sf_cmp(&aa2, &one) > 0) { ep->err = 1; return a; }
        return ep_from_rad(ep, sf_acos(a));
      }
      if (name[0]=='a' && name[1]=='t' && name[2]=='a' && name[3]=='n' && name[4]=='\0') return ep_from_rad(ep, sf_atan(a));
      if (name[0]=='l' && name[1]=='n' && name[2]=='\0') {
        SoftF zero = sf_from_i32(0);
        if (sf_cmp(&a, &zero) <= 0) { ep->err = 1; return a; }
        return sf_ln(a);
      }
      if (name[0]=='l' && name[1]=='o' && name[2]=='g' && name[3]=='\0') {
        SoftF zero = sf_from_i32(0);
        if (sf_cmp(&a, &zero) <= 0) { ep->err = 1; return a; }
        return sf_log10(a);
      }
      if (name[0]=='s' && name[1]=='q' && name[2]=='r' && name[3]=='t' && name[4]=='\0') {
        SoftF zero = sf_from_i32(0);
        if (sf_cmp(&a, &zero) < 0) { ep->err = 1; return a; }
        return sf_sqrt(a);
      }
      if (name[0]=='a' && name[1]=='b' && name[2]=='s' && name[3]=='\0') return sf_abs(a);
      if (name[0]=='e' && name[1]=='x' && name[2]=='p' && name[3]=='\0') return sf_exp(a);
      ep->err = 1;
    }
    return a;
  }
  ep->err = 1;
  return sf_from_i32(0);
}

static SoftF ep_postfix(struct ExprParser* ep) {
  SoftF v = ep_primary(ep);
  ep_skip(ep);
  while (*ep->p == '%') {
    ++ep->p;
    SoftF hundred = sf_from_i32(100);
    v = sf_div(&v, &hundred);
    ep_skip(ep);
  }
  return v;
}

static SoftF ep_power(struct ExprParser* ep) {
  SoftF base = ep_postfix(ep);
  ep_skip(ep);
  if (*ep->p == '^') {
    ++ep->p;
    SoftF ex = ep_unary(ep);
    base = sf_pow(base, ex);
    if (sf_iserr(&base)) ep->err = 1;
  }
  return base;
}

static SoftF ep_unary(struct ExprParser* ep) {
  ep_skip(ep);
  if (*ep->p == '-') { ++ep->p; SoftF inner = ep_unary(ep); return sf_neg(&inner); }
  if (*ep->p == '+') { ++ep->p; return ep_unary(ep); }
  return ep_power(ep);
}

static SoftF ep_term(struct ExprParser* ep) {
  SoftF v = ep_unary(ep);
  while (!ep->err) {
    ep_skip(ep);
    if (*ep->p == '*') { ++ep->p; SoftF r = ep_unary(ep); v = sf_mul(&v, &r); }
    else if (*ep->p == '/') {
      ++ep->p;
      SoftF d = ep_unary(ep);
      SoftF zero = sf_from_i32(0);
      if (sf_cmp(&d, &zero) == 0) { ep->err = 1; return v; }
      v = sf_div(&v, &d);
    } else if (*ep->p == '(' || c_isalpha(*ep->p)) {
      /* 隐式乘法：2pi / 2sin(30) / 2(3+4) */
      SoftF r = ep_unary(ep);
      v = sf_mul(&v, &r);
    } else {
      break;
    }
  }
  return v;
}

static SoftF ep_expr(struct ExprParser* ep) {
  SoftF v = ep_term(ep);
  while (!ep->err) {
    ep_skip(ep);
    if (*ep->p == '+') { ++ep->p; SoftF r = ep_term(ep); v = sf_add(&v, &r); }
    else if (*ep->p == '-') { ++ep->p; SoftF r = ep_term(ep); v = sf_sub(&v, &r); }
    else break;
  }
  return v;
}

/* ================= 数字格式化（复刻内置 calcFmt 语义） ================= */

static void fmt_error(char* out) {
  out[0] = 'E'; out[1] = 'r'; out[2] = 'r'; out[3] = 'o'; out[4] = 'r'; out[5] = '\0';
}

/* 整数（|v| <= 1e12）转十进制，返回长度 */
static int fmt_uint_digits(SoftF d, char* out) {
  char tmp[24];
  int n = 0;
  SoftF ten = sf_from_i32(10);
  SoftF one = sf_from_i32(1);
  while (sf_cmp(&d, &one) >= 0) {
    /* 除法有 <=1ulp 误差，floor(d/10) 用乘法自校正到 b*10 <= d < b*10+10 */
    SoftF scaled = sf_div(&d, &ten);
    SoftF b = sf_floor(scaled);
    SoftF bt = sf_mul(&b, &ten);
    if (sf_cmp(&bt, &d) > 0) {
      b = sf_sub(&b, &one);
      bt = sf_mul(&b, &ten);
    }
    SoftF upper = sf_add(&bt, &ten);
    if (sf_cmp(&d, &upper) >= 0) {
      b = sf_add(&b, &one);
      bt = sf_mul(&b, &ten);
    }
    SoftF rem = sf_sub(&d, &bt);
    int digit = sf_to_i32(&rem);
    if (digit > 9) digit = 9;
    if (digit < 0) digit = 0;
    tmp[n++] = (char)('0' + digit);
    d = b;
  }
  for (int i = 0; i < n; ++i) out[i] = tmp[n - 1 - i];
  out[n] = '\0';
  return n;
}

/* 取 nsig 位有效数字与十进制指数（规格化到 [1,10)）。
 * 逐位提取（floor/减法对相近数是精确的），最后一位按剩余部分四舍五入并进位。 */
static void sig_digits(SoftF av, int nsig, char* digits, int* dlen, int* exp10) {
  int e = 0;
  SoftF ten = sf_from_i32(10);
  SoftF tenth = sf_one10(-1);
  SoftF one = sf_from_i32(1);
  int guard = 0;
  /* 规格化到 [1,10)：av>=10 时除 10 并 e++；av<1 时乘 10 并 e-- */
  while (guard++ < 400) {
    if (sf_cmp(&av, &ten) < 0) break;
    SoftF t = sf_mul(&av, &tenth);
    if (sf_iszero(&t)) break;
    av = t;
    ++e;
  }
  guard = 0;
  while (guard++ < 400) {
    if (sf_cmp(&av, &one) >= 0) break;
    SoftF t = sf_mul(&av, &ten);
    if (sf_iszero(&t)) break;
    av = t;
    --e;
  }
  /* 逐位提取 nsig 位（av 每次乘 10 的截断误差 ~1ulp，10 位累计 << 1e-16） */
  int produced = 0;
  while (produced < nsig) {
    SoftF ip = sf_floor(av);
    int digit = sf_to_i32(&ip);
    if (digit < 0) digit = 0;
    if (digit > 9) digit = 9;
    digits[produced++] = (char)('0' + digit);
    SoftF dip = sf_from_i32(digit);
    SoftF frac = sf_sub(&av, &dip);
    av = sf_mul(&frac, &ten);
  }
  /* 四舍五入：剩余 av >= 5 则进位传播 */
  SoftF five = sf_from_i32(5);
  if (sf_cmp(&av, &five) >= 0) {
    int i = produced - 1;
    while (i >= 0 && digits[i] == '9') { digits[i] = '0'; --i; }
    if (i >= 0) {
      ++digits[i];
    } else {
      /* 全 9 进位：整体右移一位，首位 1，指数 +1 */
      for (int j = produced; j > 0; --j) digits[j] = digits[j - 1];
      digits[0] = '1';
      ++e;
      ++produced;
    }
  }
  digits[produced] = '\0';
  *dlen = produced;
  *exp10 = e;
}

static void calc_fmt(SoftF v, char* out) {
  if (sf_iserr(&v)) { fmt_error(out); return; }
  SoftF va = sf_abs(v);
  SoftF eps13 = sf_one10(-13);
  if (sf_cmp(&va, &eps13) < 0) {
    out[0] = '0'; out[1] = '\0';
    return;
  }
  SoftF av = sf_abs(v);
  int neg = v.sign;
  char* o = out;
  if (neg) *o++ = '-';

  /* 整数判定：floor(v) == v 且 |v| < 1e12 */
  SoftF fl = sf_floor(v);
  SoftF lim = sf_one10(12);
  if (sf_cmp(&fl, &v) == 0 && sf_cmp(&av, &lim) < 0) {
    fmt_uint_digits(av, o);
    return;
  }
  SoftF eps4 = sf_one10(-4);
  int small_or_big = (sf_cmp(&av, &eps4) < 0 ||
                      sf_cmp(&av, &lim) >= 0);
  int nsig = small_or_big ? 6 : 10;
  char digits[24];
  int dlen = 0, e = 0;
  sig_digits(av, nsig, digits, &dlen, &e);
  if (dlen == 0) { out[0] = '0'; out[1] = '\0'; return; }
  if (small_or_big) {
    /* 指数记法：d.ddd e±ee（复刻 %.6g 信息量，去多余零与加号） */
    *o++ = digits[0];
    int nz = dlen;
    while (nz > 1 && digits[nz - 1] == '0') --nz;
    if (nz > 1) {
      *o++ = '.';
      for (int i = 1; i < nz; ++i) *o++ = digits[i];
    }
    *o++ = 'e';
    if (e < 0) *o++ = '-';
    int ea = e < 0 ? -e : e;
    o += fmt_uint_digits(sf_from_i32(ea), o);
    *o = '\0';
    return;
  }
  /* 固定记法：指数 e 处放置小数点 */
  if (e >= dlen - 1) {
    for (int i = 0; i < dlen; ++i) *o++ = digits[i];
    for (int i = dlen; i <= e; ++i) *o++ = '0';
    *o = '\0';
  } else if (e >= 0) {
    for (int i = 0; i <= e; ++i) *o++ = digits[i];
    int nz = dlen;
    while (nz > e + 1 && digits[nz - 1] == '0') --nz;
    if (nz > e + 1) {
      *o++ = '.';
      for (int i = e + 1; i < nz; ++i) *o++ = digits[i];
    }
    *o = '\0';
  } else {
    *o++ = '0'; *o++ = '.';
    for (int i = 0; i < -e - 1; ++i) *o++ = '0';
    int nz = dlen;
    while (nz > 0 && digits[nz - 1] == '0') --nz;
    for (int i = 0; i < nz; ++i) *o++ = digits[i];
    *o = '\0';
  }
}

/* ================= 状态与键盘表 ================= */

struct CKey {
  const char* label;
  const char* ins;
  unsigned char act;
};
enum { CA_INS = 0, CA_AC, CA_DEL, CA_EQ, CA_PAGE, CA_DEG };

static const struct CKey kBasicKeys[20] = {
  {"7","7",CA_INS},{"8","8",CA_INS},{"9","9",CA_INS},{"/","/",CA_INS},{"DEL","",CA_DEL},
  {"4","4",CA_INS},{"5","5",CA_INS},{"6","6",CA_INS},{"*","*",CA_INS},{"(","(",CA_INS},
  {"1","1",CA_INS},{"2","2",CA_INS},{"3","3",CA_INS},{"-","-",CA_INS},{")",")",CA_INS},
  {"0","0",CA_INS},{".",".",CA_INS},{"AC","",CA_AC},{"+","+",CA_INS},{"=","",CA_EQ},
};

static const struct CKey kSciKeys[20] = {
  {"sin","sin(",CA_INS},{"cos","cos(",CA_INS},{"tan","tan(",CA_INS},{"asin","asin(",CA_INS},{"acos","acos(",CA_INS},
  {"atan","atan(",CA_INS},{"ln","ln(",CA_INS},{"log","log(",CA_INS},{"sqrt","sqrt(",CA_INS},{"x^2","^2",CA_INS},
  {"1/x","^-1",CA_INS},{"%","%",CA_INS},{"pi","pi",CA_INS},{"e","e",CA_INS},{"ANS","ANS",CA_INS},
  {"abs","abs(",CA_INS},{"^","^",CA_INS},{"(","(",CA_INS},{")",")",CA_INS},{"123","",CA_PAGE},
};

static const int CK_X0 = 4, CK_Y0 = 96, CK_W = 36, CK_H = 23, CK_G = 2;

static struct {
  char expr[80];
  unsigned int exprLen;
  char result[48];
  unsigned char showResult;
  unsigned char error;
  unsigned char hasAns;
  unsigned char deg;
  unsigned char page;
} cs;

static const ActModuleApi* g_api = 0;

static void calc_text_center(int16_t cx, int16_t baseline, const char* s,
                             uint8_t font, uint8_t color) {
  if (!g_api || !g_api->draw_text || !s) return;
  uint32_t n = 0;
  while (s[n]) ++n;
  int16_t w = g_api->text_width ? g_api->text_width(s, n, font) : 0;
  g_api->draw_text((int16_t)(cx - w / 2), baseline, s, n, font, color);
}

/* txtRight 复刻 */
static void calc_text_right(int16_t rightX, int16_t baseline, const char* s,
                            uint8_t font, uint8_t color) {
  if (!g_api || !g_api->draw_text || !s) return;
  uint32_t n = 0;
  while (s[n]) ++n;
  int16_t w = g_api->text_width ? g_api->text_width(s, n, font) : 0;
  g_api->draw_text((int16_t)(rightX - w), baseline, s, n, font, color);
}

/* txtTailFit 复刻：超宽时从头截 UTF-8 字符，保留尾部 */
static void calc_tail_fit(char* buf, uint32_t cap, int16_t maxW, uint8_t font) {
  uint32_t len = 0;
  while (buf[len]) ++len;
  if (!g_api || !g_api->text_width) return;
  while (len > 0 && g_api->text_width(buf, len, font) > maxW) {
    uint32_t drop = 1;
    while (drop < len && ((unsigned char)buf[drop] & 0xC0u) == 0x80u) ++drop;
    for (uint32_t i = drop; i <= len; ++i) buf[i - drop] = buf[i];
    len -= drop;
  }
  (void)cap;
}

static void calc_clear(void) {
  cs.expr[0] = '\0';
  cs.exprLen = 0;
  cs.showResult = 0;
  cs.error = 0;
}

/* 表达式求值；自动补齐右侧缺失 ')'；成功返回 true */
static int calc_eval(const char* src, int deg, SoftF* out) {
  char clean[96];
  unsigned int m = 0;
  for (unsigned int i = 0; src[i] && i < 78u; ++i) {
    if (src[i] != ' ') clean[m++] = src[i];
  }
  clean[m] = '\0';
  if (m == 0) return 0;
  int open = 0;
  for (unsigned int i = 0; i < m; ++i) {
    if (clean[i] == '(') ++open;
    else if (clean[i] == ')') --open;
  }
  unsigned int len = m;
  while (open > 0 && len < 94u) { clean[len++] = ')'; --open; }
  clean[len] = '\0';
  struct ExprParser ep;
  ep.p = clean;
  ep.err = 0;
  ep.deg = deg;
  SoftF v = ep_expr(&ep);
  ep_skip(&ep);
  if (ep.err || *ep.p != '\0') return 0;
  if (sf_iserr(&v)) return 0;
  *out = v;
  return 1;
}

static void calc_evaluate(void) {
  if (cs.error) return;
  if (cs.exprLen == 0) return;
  SoftF v;
  if (!calc_eval(cs.expr, cs.deg ? 1 : 0, &v)) {
    cs.error = 1;
    fmt_error(cs.result);
    cs.showResult = 1;
    return;
  }
  calc_fmt(v, cs.result);
  cs.hasAns = 1;
  cs.showResult = 1;
}

static int tok_is_digit(const char* t) {
  return t[0] && !t[1] && (c_isdigit(t[0]) || t[0] == '.');
}

static int tok_is_op(const char* t) {
  static const char* ops[] = {"+","-","*","/","^","^2","^-1","%"};
  for (int i = 0; i < 8; ++i) {
    const char* a = ops[i];
    const char* b = t;
    int eq = 1;
    while (*a || *b) { if (*a != *b) { eq = 0; break; } ++a; ++b; }
    if (eq) return 1;
  }
  return 0;
}

static void calc_backspace(void) {
  if (cs.error) { cs.error = 0; cs.showResult = 0; }
  if (cs.showResult) cs.showResult = 0;
  if (cs.exprLen == 0) return;
  static const char* fns[] = {
    "asin(", "acos(", "atan(", "sqrt(", "sin(", "cos(", "tan(", "log(", "abs(", "ln("
  };
  for (int i = 0; i < 10; ++i) {
    const char* f = fns[i];
    unsigned int fl = 0;
    while (f[fl]) ++fl;
    if (cs.exprLen >= fl) {
      int eq = 1;
      for (unsigned int k = 0; k < fl; ++k) if (cs.expr[cs.exprLen - fl + k] != f[k]) { eq = 0; break; }
      if (eq) { cs.exprLen -= fl; cs.expr[cs.exprLen] = '\0'; return; }
    }
  }
  --cs.exprLen;
  cs.expr[cs.exprLen] = '\0';
}

static void calc_insert(const char* rawTok) {
  if (cs.error) return;                    /* 出错后必须先 AC */
  char tok[64];
  int tl = 0;
  if (rawTok[0] == 'A' && rawTok[1] == 'N' && rawTok[2] == 'S' && rawTok[3] == '\0') {
    if (cs.hasAns) {
      tok[0] = '(';
      ++tl;
      const char* r = cs.result;
      while (*r && tl < 60) tok[tl++] = *r++;
      tok[tl++] = ')';
      tok[tl] = '\0';
    } else {
      tok[0] = '0'; tok[1] = '\0'; tl = 1;
    }
  } else {
    const char* r = rawTok;
    while (*r && tl < 62) tok[tl++] = *r++;
    tok[tl] = '\0';
  }
  int isOp = tok_is_op(tok);
  int isDigit = tok_is_digit(tok);
  if (cs.showResult) {
    cs.exprLen = 0;
    if (isOp && cs.hasAns) {
      const char* r = cs.result;
      while (*r && cs.exprLen < 78u) cs.expr[cs.exprLen++] = *r++;
    } else if (isDigit) {
      if (tok[0] == '.') { cs.expr[cs.exprLen++] = '0'; }
    } else {
      /* 函数 / 括号 / 常数：清空重来 */
    }
    const char* t = tok;
    while (*t && cs.exprLen < 78u) cs.expr[cs.exprLen++] = *t++;
    cs.expr[cs.exprLen] = '\0';
    cs.showResult = 0;
    return;
  }
  if (cs.exprLen == 0 && tok[0] == '.' && tok[1] == '\0') {
    cs.expr[cs.exprLen++] = '0';
  }
  unsigned int tokLen = 0;
  const char* t = tok;
  while (t[tokLen]) ++tokLen;
  if (cs.exprLen + tokLen > 70u) return;
  for (unsigned int i = 0; i < tokLen; ++i) cs.expr[cs.exprLen++] = tok[i];
  cs.expr[cs.exprLen] = '\0';
}

static void calc_activate(const struct CKey* k) {
  switch (k->act) {
    case CA_INS:  calc_insert(k->ins); break;
    case CA_AC:   calc_clear(); break;
    case CA_DEL:  calc_backspace(); break;
    case CA_EQ:   calc_evaluate(); break;
    case CA_PAGE: cs.page ^= 1u; break;
    case CA_DEG:  cs.deg ^= 1u; break;
  }
}

/* ================= 绘制（坐标常数照抄内置版） ================= */

void act_app_draw(const ActModuleApi* api) {
  if (!api_is_v2(api)) return;
  g_api = api;
  api->draw_fill_rect(0, 0, 200, 200, 0u);   /* 清屏（0=白） */

  /* 顶部小工具条：DEG/RAD、页切换 */
  api->draw_rect(104, 18, 44, 16, 1u);
  calc_text_center(126, 30, cs.deg ? "DEG" : "RAD", 0u, 1u);
  api->draw_rect(152, 18, 44, 16, 1u);
  calc_text_center(174, 30, cs.page == 0u ? "f(x)" : "123", 0u, 1u);
  api->draw_fill_rect(0, 36, 200, 1, 1u);

  /* 表达式行（右对齐，过长保留尾部） */
  char line[96];
  if (cs.exprLen) {
    unsigned int i = 0;
    for (; i < cs.exprLen && i < 90u; ++i) line[i] = cs.expr[i];
    line[i] = '\0';
  } else {
    line[0] = '0'; line[1] = '\0';
  }
  calc_tail_fit(line, sizeof(line), 190, 1u);
  calc_text_right(195, 56, line, 1u, 1u);

  /* 结果行 */
  if (cs.showResult) {
    char rline[56];
    unsigned int i = 0;
    for (; cs.result[i] && i < 50u; ++i) rline[i] = cs.result[i];
    rline[i] = '\0';
    calc_tail_fit(rline, sizeof(rline), 190, 2u);
    calc_text_right(195, 86, rline, 2u, 1u);
  }

  /* 5x4 键盘网格（= 键填充反白） */
  const struct CKey* tab = (cs.page == 0u) ? kBasicKeys : kSciKeys;
  for (int i = 0; i < 20; ++i) {
    int row = 0, col = 0;
    { /* 行列拆解避免非 2 幂除法 */
      int v = i;
      row = 0;
      while (v >= 5) { v -= 5; ++row; }
      col = v;
    }
    int x = CK_X0 + col * (CK_W + CK_G);
    int y = CK_Y0 + row * (CK_H + CK_G);
    const struct CKey* k = &tab[i];
    int accent = (k->act == CA_EQ);
    int single = 0;
    { const char* l = k->label; single = (l[0] && !l[1]); }
    if (accent) api->draw_fill_rect((int16_t)x, (int16_t)y, CK_W, CK_H, 1u);
    else        api->draw_rect((int16_t)x, (int16_t)y, CK_W, CK_H, 1u);
    calc_text_center((int16_t)(x + CK_W / 2), (int16_t)(y + (single ? 16 : 15)),
                     k->label, single ? 2u : 0u, accent ? 0u : 1u);
  }
}

/* ================= 事件 ================= */

int32_t act_app_event(const ActModuleApi* api, const ActAppEvent* ev) {
  if (!api_is_v2(api) || !ev) return 0;
  g_api = api;
  switch (ev->type) {
    case ACT_APP_EV_KEY:            /* BOOT 单击 = 计算 */
      calc_evaluate();
      return 1;
    case ACT_APP_EV_KEY2:           /* PWR 短按 = 切页 */
      cs.page ^= 1u;
      return 1;
    case ACT_APP_EV_TAP: {
      /* 顶部工具条：DEG/RAD、页切换 */
      if (ev->y >= 16 && ev->y <= 36) {
        if (ev->x >= 102 && ev->x <= 150) { cs.deg ^= 1u; return 1; }
        if (ev->x >= 150 && ev->x <= 198) { cs.page ^= 1u; return 1; }
        return 0;
      }
      if (ev->y < CK_Y0) return 0;
      int row = 0, col = 0;
      {
        int vy = ev->y - CK_Y0;
        while (vy >= (CK_H + CK_G)) { vy -= (CK_H + CK_G); ++row; }
        int vx = ev->x - CK_X0;
        while (vx >= (CK_W + CK_G)) { vx -= (CK_W + CK_G); ++col; }
      }
      if (row < 0 || row >= 4 || col < 0 || col >= 5) return 0;
      int kx = CK_X0 + col * (CK_W + CK_G);
      int ky = CK_Y0 + row * (CK_H + CK_G);
      if (ev->x >= kx + CK_W || ev->y >= ky + CK_H) return 0;   /* 点中缝隙 */
      const struct CKey* tab = (cs.page == 0u) ? kBasicKeys : kSciKeys;
      calc_activate(&tab[row * 5 + col]);
      return 1;
    }
    case ACT_APP_EV_BACK:
      return 0;   /* 未消费：宿主默认 finish 退出 */
    default:
      return 0;
  }
}

void act_app_destroy(const ActModuleApi* api) {
  (void)api;
  cs.exprLen = 0;
  cs.expr[0] = '\0';
  cs.result[0] = '\0';
  cs.showResult = 0;
  cs.error = 0;
  cs.hasAns = 0;
  cs.deg = 1;
  cs.page = 0;
}

ACT_MODULE_ENTRY int32_t act_module_entry(const ActModuleApi* api,
                                          const char* arg, uint32_t arg_len) {
  (void)arg; (void)arg_len;
  if (!api_is_v2(api)) return -1;   /* 非 v2 宿主拒绝驻留（一次性预检入口） */
  g_api = api;
  return 0;
}

/* 必需驻留符号：create 复位计算器状态；0 = 成功 */
int32_t act_app_create(const ActModuleApi* api, const char* arg, uint32_t arg_len) {
  (void)arg; (void)arg_len;
  if (!api_is_v2(api)) return -1;
  g_api = api;
  cs.exprLen = 0;
  cs.expr[0] = '\0';
  cs.result[0] = '\0';
  cs.showResult = 0;
  cs.error = 0;
  cs.hasAns = 0;
  cs.deg = 1;
  cs.page = 0;
  return 0;
}
