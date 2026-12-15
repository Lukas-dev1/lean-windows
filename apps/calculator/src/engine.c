/* engine.c - calculator logic. Plain C, no Win32. Included by main.c and test.c.
 *
 * Numbers are IEEE doubles, displayed at 15 significant digits.
 * ponytail: double precision, ceiling is ~15 digits / 1e308; swap in a decimal
 * bignum if arbitrary precision (like Windows Calculator's 32 digits) is ever needed. */
#define _CRT_SECURE_NO_WARNINGS
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define PI 3.14159265358979323846
#define E_NUM 2.71828182845904523536
#define MAXS 64
#define MAXPAREN 25
#define MAXDIGITS 15

enum {
    /* 0..9 are digits */
    K_DOT = 10, K_NEG, K_BACK, K_CE, K_CLEAR, K_EQ, K_PCT, K_LPAR, K_RPAR, K_EXP,
    K_ADD, K_SUB, K_MUL, K_DIV, K_POW, K_ROOT, K_MOD, K_LOGY,              /* binary */
    K_INV, K_SQR, K_SQRT, K_CUBE, K_CBRT, K_ABS, K_FACT,                    /* unary  */
    K_POW10, K_POW2, K_LOG, K_LN, K_EXPE,
    K_SIN, K_COS, K_TAN, K_ASIN, K_ACOS, K_ATAN,
    K_SINH, K_COSH, K_TANH, K_ASINH, K_ACOSH, K_ATANH,
    K_PI, K_E,
    K_MC, K_MR, K_MS, K_MADD, K_MSUB,
    K_COUNT
};

static const wchar_t E_DIV0[] = L"Cannot divide by zero";
static const wchar_t E_UNDEF[] = L"Result is undefined";
static const wchar_t E_INVALID[] = L"Invalid input";
static const wchar_t E_OVERFLOW[] = L"Overflow";

static wchar_t g_dec = L'.', g_grp = L',';  /* locale separators, set by the UI */

typedef struct {
    double v[MAXS]; int nv;            /* operand stack */
    int op[MAXS], pp[MAXS]; int no;    /* operator stack; pp = expr offset of each '(' */
    double cur;                        /* value on display */
    wchar_t entry[48]; int typing;     /* number being typed, '.' as decimal point */
    wchar_t expr[1024];                /* committed expression line */
    wchar_t opnd[1024];                /* text of cur when it came from a function or (group) */
    int opPos;                         /* expr length before the last operator symbol */
    int lastWasOp, afterEq;
    int lastOp; double lastArg;        /* repeated '=' */
    const wchar_t *err;
    int sci, angle;                    /* sci: operator precedence; angle: 0 deg, 1 rad, 2 grad */
    double mem; int hasMem;
    int eqCount;                       /* bumps on every successful '=', UI uses it for history */
} Calc;

static void cat(wchar_t *d, size_t cap, const wchar_t *s) {
    size_t n = wcslen(d);
    while (*s && n + 1 < cap) d[n++] = *s++;
    d[n] = 0;
}

/* Plain number text: "1234.5", "-0.001", "1.5e+20". Always '.' decimal, no grouping. */
static void fmt_plain(double x, wchar_t *o, size_t cap) {
    wchar_t s[48], *e;
    int ex;
    if (x == 0) { wcscpy(o, L"0"); return; }
    swprintf(s, 48, L"%.14e", x);
    e = wcschr(s, L'e');
    ex = _wtoi(e + 1);
    if (ex >= -5 && ex < 15) {
        swprintf(o, cap, L"%.*f", 14 - ex, x);
        if (wcschr(o, L'.')) {
            size_t n = wcslen(o);
            while (o[n - 1] == L'0') o[--n] = 0;
            if (o[n - 1] == L'.') o[--n] = 0;
        }
        return;
    }
    *e = 0;
    { size_t n = wcslen(s);
      while (s[n - 1] == L'0') s[--n] = 0;
      if (s[n - 1] == L'.') s[--n] = 0; }
    swprintf(o, cap, L"%se%+d", s, ex);
}

/* Locale form: digit grouping in the integer part, locale decimal separator. */
static void group(const wchar_t *p, wchar_t *o) {
    size_t n = 0, ilen, i;
    if (*p == L'-') o[n++] = *p++;
    ilen = wcsspn(p, L"0123456789");
    for (i = 0; i < ilen; i++) {
        if (i && (ilen - i) % 3 == 0 && g_grp) o[n++] = g_grp;
        o[n++] = p[i];
    }
    for (p += ilen; *p; p++) o[n++] = *p == L'.' ? g_dec : *p;
    o[n] = 0;
}

static const wchar_t *fmt(double x, wchar_t *o) {   /* o: >= 64 chars */
    wchar_t t[48];
    fmt_plain(x, t, 48);
    group(t, o);
    return o;
}

static void fail(Calc *c, const wchar_t *e) { if (!c->err) c->err = e; }

static double check(Calc *c, double x) {
    if (isnan(x)) fail(c, E_INVALID);
    else if (isinf(x)) fail(c, E_OVERFLOW);
    return c->err ? 0 : x;
}

static void reset(Calc *c) {
    Calc k = *c;
    memset(c, 0, sizeof *c);
    c->sci = k.sci; c->angle = k.angle; c->mem = k.mem; c->hasMem = k.hasMem; c->eqCount = k.eqCount;
}

static int prec(Calc *c, int op) {
    if (!c->sci) return 1;                      /* standard mode: strictly left to right */
    if (op == K_ADD || op == K_SUB) return 1;
    if (op == K_MUL || op == K_DIV || op == K_MOD) return 2;
    return 3;
}

static double apply(Calc *c, int op, double a, double b) {
    double r;
    switch (op) {
    case K_ADD: case K_SUB:
        r = op == K_ADD ? a + b : a - b;
        /* binary rounding residue (0.1+0.2-0.3) is cancellation, not a value */
        if (fabs(r) < 1e-15 * fmax(fabs(a), fabs(b))) r = 0;
        return r;
    case K_MUL: return a * b;
    case K_DIV:
        if (b == 0) { fail(c, a == 0 ? E_UNDEF : E_DIV0); return 0; }
        return a / b;
    case K_POW:
        if (a == 0 && b < 0) { fail(c, E_DIV0); return 0; }
        return pow(a, b);
    case K_ROOT:
        if (b == 0) { fail(c, E_INVALID); return 0; }
        if (a < 0 && fabs(fmod(b, 2)) == 1) return -pow(-a, 1 / b);   /* odd root of negative */
        return pow(a, 1 / b);
    case K_MOD:
        if (b == 0) { fail(c, E_UNDEF); return 0; }
        return fmod(a, b);
    case K_LOGY:
        if (a <= 0 || b <= 0 || b == 1) { fail(c, E_INVALID); return 0; }
        return log(a) / log(b);
    }
    return b;
}

static void reduce(Calc *c, int p, int rightAssoc) {
    while (c->no && c->op[c->no - 1] != K_LPAR && !c->err) {
        int t = c->op[c->no - 1], pt = prec(c, t);
        double b;
        if (pt < p || (pt == p && rightAssoc)) break;
        c->no--;
        b = c->v[--c->nv];
        c->v[c->nv - 1] = check(c, apply(c, t, c->v[c->nv - 1], b));
        c->lastOp = t; c->lastArg = b;
    }
}

static const wchar_t *opSym(int k) {
    switch (k) {
    case K_ADD: return L" + "; case K_SUB: return L" \x2212 "; case K_MUL: return L" \xD7 ";
    case K_DIV: return L" \xF7 "; case K_POW: return L" ^ "; case K_ROOT: return L" yroot ";
    case K_MOD: return L" mod "; case K_LOGY: return L" log base ";
    }
    return L" ? ";
}

/* Leave the after-'=' state: the next thing starts a new expression. */
static void fresh(Calc *c) {
    if (c->afterEq) { c->expr[0] = 0; c->afterEq = 0; }
}

static void commit(Calc *c) {   /* push cur as an operand */
    wchar_t t[64];
    c->v[c->nv++] = c->cur;
    cat(c->expr, 1024, c->opnd[0] ? c->opnd : fmt(c->cur, t));
    c->opnd[0] = 0;
    c->typing = 0;
}

static void setValue(Calc *c, double x) {   /* constants, memory recall, history recall */
    fresh(c);
    c->cur = x; c->typing = 0; c->opnd[0] = 0; c->lastWasOp = 0;
}

static void startEntry(Calc *c) {
    if (c->afterEq) reset(c);
    if (!c->typing) { wcscpy(c->entry, L"0"); c->typing = 1; c->opnd[0] = 0; c->lastWasOp = 0; }
}

static void typed(Calc *c) {
    c->cur = wcstod(c->entry, NULL);
    if (isinf(c->cur)) fail(c, E_OVERFLOW);
}

static void digit(Calc *c, int d) {
    wchar_t *e, *x;
    size_t n;
    startEntry(c);
    e = c->entry;
    n = wcslen(e);
    x = wcschr(e, L'e');
    if (x) {
        if (wcslen(x + 2) >= 3) return;          /* exponent digits */
    } else {
        int digits = 0;
        const wchar_t *p = e + (*e == L'-');
        if (wcscmp(p, L"0") == 0) { e[n - 1] = (wchar_t)(L'0' + d); typed(c); return; }
        if (*p == L'0') digits--;                 /* leading "0." does not count */
        for (; *p; p++) digits += *p >= L'0' && *p <= L'9';
        if (digits >= MAXDIGITS) return;
    }
    e[n] = (wchar_t)(L'0' + d); e[n + 1] = 0;
    typed(c);
}

static void unaryText(Calc *c, const wchar_t *name) {
    wchar_t inner[1024], t[64];
    wcscpy(inner, c->opnd[0] ? c->opnd : fmt(c->cur, t));
    fresh(c);
    swprintf(c->opnd, 1024, L"%s(%s)", name, inner);
}

static double toRad(Calc *c, double x) { return c->angle == 0 ? x * PI / 180 : c->angle == 2 ? x * PI / 200 : x; }
static double fromRad(Calc *c, double x) { return c->angle == 0 ? x * 180 / PI : c->angle == 2 ? x * 200 / PI : x; }

static double trig(Calc *c, int k, double x) {
    double r;
    if (c->angle != 1) {   /* exact zeros / poles at quarter turns in deg and grad */
        double q = c->angle == 0 ? 90 : 100;
        x = fmod(x, 4 * q);
        if (k != K_COS && fmod(x, 2 * q) == 0) return 0;
        if (k != K_SIN && fmod(x - q, 2 * q) == 0) {
            if (k == K_TAN) fail(c, E_INVALID);
            return 0;
        }
    }
    r = k == K_SIN ? sin(toRad(c, x)) : k == K_COS ? cos(toRad(c, x)) : tan(toRad(c, x));
    /* ponytail: sin(pi) is 1.2e-16 in doubles; snap that residue to the 0 it means */
    if (fabs(r) < 1e-14 && fabs(x) >= 1) r = 0;
    return r;
}

static double fact(Calc *c, double x) {
    double r = 1;
    if (x == floor(x)) {
        if (x < 0) { fail(c, E_INVALID); return 0; }
        if (x > 170) { fail(c, E_OVERFLOW); return 0; }
        while (x > 1) r *= x--;
        return r;
    }
    return tgamma(x + 1);
}

static void unary(Calc *c, int k) {
    static const wchar_t *names[K_COUNT];
    double x = c->cur, r = 0;
    if (!names[K_INV]) {
        names[K_INV] = L"1/"; names[K_SQR] = L"sqr"; names[K_SQRT] = L"\x221A"; names[K_CUBE] = L"cube";
        names[K_CBRT] = L"cuberoot"; names[K_ABS] = L"abs"; names[K_FACT] = L"fact"; names[K_POW10] = L"10^";
        names[K_POW2] = L"2^"; names[K_LOG] = L"log"; names[K_LN] = L"ln"; names[K_EXPE] = L"e^";
        names[K_SIN] = L"sin"; names[K_COS] = L"cos"; names[K_TAN] = L"tan";
        names[K_ASIN] = L"sin\x207B\xB9"; names[K_ACOS] = L"cos\x207B\xB9"; names[K_ATAN] = L"tan\x207B\xB9";
        names[K_SINH] = L"sinh"; names[K_COSH] = L"cosh"; names[K_TANH] = L"tanh";
        names[K_ASINH] = L"sinh\x207B\xB9"; names[K_ACOSH] = L"cosh\x207B\xB9"; names[K_ATANH] = L"tanh\x207B\xB9";
        names[K_NEG] = L"negate";
    }
    switch (k) {
    case K_NEG:   r = -x; break;
    case K_INV:   if (x == 0) fail(c, E_DIV0); else r = 1 / x; break;
    case K_SQR:   r = x * x; break;
    case K_SQRT:  if (x < 0) fail(c, E_INVALID); else r = sqrt(x); break;
    case K_CUBE:  r = x * x * x; break;
    case K_CBRT:  r = cbrt(x); break;
    case K_ABS:   r = fabs(x); break;
    case K_FACT:  r = fact(c, x); break;
    case K_POW10: r = pow(10, x); break;
    case K_POW2:  r = pow(2, x); break;
    case K_EXPE:  r = exp(x); break;
    case K_LOG: case K_LN:
        if (x <= 0) fail(c, E_INVALID); else r = k == K_LOG ? log10(x) : log(x);
        break;
    case K_SIN: case K_COS: case K_TAN: r = trig(c, k, x); break;
    case K_ASIN: case K_ACOS:
        if (fabs(x) > 1) { fail(c, E_INVALID); break; }
        r = fromRad(c, k == K_ASIN ? asin(x) : acos(x));
        break;
    case K_ATAN:  r = fromRad(c, atan(x)); break;
    case K_SINH:  r = sinh(x); break;
    case K_COSH:  r = cosh(x); break;
    case K_TANH:  r = tanh(x); break;
    case K_ASINH: r = asinh(x); break;
    case K_ACOSH: if (x < 1) fail(c, E_INVALID); else r = acosh(x); break;
    case K_ATANH: if (fabs(x) >= 1) fail(c, E_INVALID); else r = atanh(x); break;
    }
    unaryText(c, names[k]);
    c->cur = check(c, r);
    if (c->cur == 0) c->cur = 0;   /* no -0 */
    c->typing = 0; c->lastWasOp = 0;
}

static void binary(Calc *c, int k) {
    int right = c->sci && (k == K_POW || k == K_ROOT);
    if (c->no >= MAXS - 2) return;
    if (c->lastWasOp && c->no && c->op[c->no - 1] != K_LPAR) {
        c->no--;                                   /* operator pressed twice: replace it */
        c->expr[c->opPos] = 0;
    } else {
        fresh(c);
        commit(c);
    }
    reduce(c, prec(c, k), right);
    if (c->err) return;
    c->cur = c->v[c->nv - 1];
    c->opPos = (int)wcslen(c->expr);
    cat(c->expr, 1024, opSym(k));
    c->op[c->no++] = k;
    c->lastWasOp = 1; c->typing = 0;
}

static int openParens(Calc *c) {
    int i, n = 0;
    for (i = 0; i < c->no; i++) n += c->op[i] == K_LPAR;
    return n;
}

static void equals(Calc *c) {
    wchar_t t[64], u[64];
    if (!c->no && !c->nv) {
        if (c->lastOp) {   /* repeat: 2 + 3 = = = */
            c->expr[0] = 0;
            cat(c->expr, 1024, c->opnd[0] ? c->opnd : fmt(c->cur, t));
            cat(c->expr, 1024, opSym(c->lastOp));
            cat(c->expr, 1024, fmt(c->lastArg, u));
            c->cur = check(c, apply(c, c->lastOp, c->cur, c->lastArg));
        } else {
            wcscpy(c->expr, c->opnd[0] ? c->opnd : fmt(c->cur, t));
        }
    } else {
        commit(c);
        for (;;) {
            reduce(c, 0, 0);
            if (c->err || !c->no) break;
            c->no--;                               /* close any open '(' */
            cat(c->expr, 1024, L")");
        }
        c->cur = c->v[0];
    }
    cat(c->expr, 1024, L" =");
    if (c->cur == 0) c->cur = 0;
    c->nv = c->no = 0;
    c->typing = 0; c->opnd[0] = 0; c->lastWasOp = 0; c->afterEq = 1;
    if (!c->err) c->eqCount++;
}

void calc_value(Calc *c, double x) { if (!c->err) setValue(c, x); }

void calc_press(Calc *c, int k) {
    if (c->err) {
        if (k == K_CLEAR || k == K_CE || k == K_BACK) { reset(c); return; }
        if (k > K_DOT) return;
        reset(c);
    }
    if (k >= 0 && k <= 9) { digit(c, k); return; }
    switch (k) {
    case K_DOT:
        startEntry(c);
        if (!wcschr(c->entry, L'.') && !wcschr(c->entry, L'e')) cat(c->entry, 48, L".");
        break;
    case K_EXP:
        startEntry(c);
        if (!wcschr(c->entry, L'e')) {
            size_t n = wcslen(c->entry);
            if (c->entry[n - 1] == L'.') c->entry[n - 1] = 0;
            cat(c->entry, 48, L"e+");
        }
        break;
    case K_BACK:
        if (c->typing) {
            wchar_t *e = c->entry;
            size_t n = wcslen(e) - 1;
            if (n >= 2 && (e[n - 1] == L'+' || e[n - 1] == L'-') && e[n - 2] == L'e') n -= 2;
            e[n] = 0;
            if (!n || wcscmp(e, L"-") == 0) wcscpy(e, L"0");
            typed(c);
        } else if (c->afterEq) {
            c->expr[0] = 0;
        }
        break;
    case K_NEG:
        if (c->typing) {
            wchar_t *e = c->entry, *x = wcschr(e, L'e');
            if (x) x[1] = x[1] == L'+' ? L'-' : L'+';
            else if (*e == L'-') memmove(e, e + 1, wcslen(e) * sizeof *e);
            else if (wcscmp(e, L"0")) { memmove(e + 1, e, (wcslen(e) + 1) * sizeof *e); *e = L'-'; }
            typed(c);
        } else {
            unary(c, K_NEG);
        }
        break;
    case K_CE:
        if (c->afterEq) reset(c);
        c->cur = 0; c->typing = 0; c->opnd[0] = 0;
        break;
    case K_CLEAR: reset(c); break;
    case K_EQ: equals(c); break;
    case K_PCT: {
        double r = 0;
        wchar_t t[64];
        int top = c->no ? c->op[c->no - 1] : 0;
        if (top == K_ADD || top == K_SUB) r = c->v[c->nv - 1] * c->cur / 100;
        else if (top == K_MUL || top == K_DIV) r = c->cur / 100;
        fresh(c);
        c->cur = check(c, r);
        wcscpy(c->opnd, fmt(c->cur, t));
        c->typing = 0; c->lastWasOp = 0;
        break;
    }
    case K_LPAR:
        if (openParens(c) >= MAXPAREN || c->no >= MAXS - 2) break;
        fresh(c);
        c->pp[c->no] = (int)wcslen(c->expr);
        c->op[c->no++] = K_LPAR;
        cat(c->expr, 1024, L"(");
        c->cur = 0; c->typing = 0; c->opnd[0] = 0; c->lastWasOp = 0;
        break;
    case K_RPAR: {
        int pos;
        if (!openParens(c)) break;
        commit(c);
        reduce(c, 0, 0);
        if (c->err) break;
        pos = c->pp[--c->no];
        cat(c->expr, 1024, L")");
        wcscpy(c->opnd, c->expr + pos);            /* the group becomes the current operand */
        c->expr[pos] = 0;
        c->cur = c->v[--c->nv];
        c->lastWasOp = 0;
        break;
    }
    case K_PI: setValue(c, PI); break;
    case K_E:  setValue(c, E_NUM); break;
    case K_MS:   c->mem = c->cur; c->hasMem = 1; c->typing = 0; break;
    case K_MADD: c->mem = check(c, c->mem + c->cur); c->hasMem = 1; c->typing = 0; break;
    case K_MSUB: c->mem = check(c, c->mem - c->cur); c->hasMem = 1; c->typing = 0; break;
    case K_MR:   if (c->hasMem) setValue(c, c->mem); break;
    case K_MC:   c->mem = 0; c->hasMem = 0; break;
    default:
        if (k >= K_ADD && k <= K_LOGY) binary(c, k);
        else if (k >= K_INV && k <= K_ATANH) unary(c, k);
    }
}

/* Big display text. grouped=0 gives the plain form for the clipboard. */
void calc_main_text(Calc *c, wchar_t *o, int grouped) {
    wchar_t t[64];
    if (c->err) { wcscpy(o, c->err); return; }
    if (c->typing) wcscpy(t, c->entry); else fmt_plain(c->cur, t, 64);
    if (grouped) { group(t, o); return; }
    wcscpy(o, t);
    if (wcschr(o, L'.')) *wcschr(o, L'.') = g_dec;
}

/* Small expression line above it. o: >= 2048 chars. */
void calc_expr_text(Calc *c, wchar_t *o) {
    wcscpy(o, c->expr);
    if (!c->typing && !c->afterEq) cat(o, 2048, c->opnd);
}
