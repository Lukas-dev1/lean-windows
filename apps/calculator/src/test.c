/* test.c - engine self-check. Built and run by build.bat; exit code = failures. */
#include "engine.c"

static Calc c;
static int fails;

/* Key script: digits . + - * / ^ ( ) = as-is, plus
 * N negate | B backspace | E CE | C clear | P % | X exp | Y yroot | M mod | Q sqrt | F n! | S sin | I 1/x */
static void run(int sci, const char *s) {
    reset(&c);
    c.nv = c.no = 0; c.sci = sci; c.angle = 0;
    c.hasMem = 0; c.mem = 0;
    for (; *s; s++) {
        const char *keys = ".NBEC=P()X+-*/^YM";
        int k = -1;
        if (*s >= '0' && *s <= '9') k = *s - '0';
        else if (*s == 'Q') k = K_SQRT;
        else if (*s == 'F') k = K_FACT;
        else if (*s == 'S') k = K_SIN;
        else if (*s == 'I') k = K_INV;
        else if (strchr(keys, *s)) k = K_DOT + (int)(strchr(keys, *s) - keys);
        calc_press(&c, k);
    }
}

static void num(int sci, const char *s, double want) {
    run(sci, s);
    if (c.err || fabs(c.cur - want) > 1e-12 * fmax(1, fabs(want))) {
        printf("FAIL %s %s: got %.17g%s%ls, want %.17g\n", sci ? "sci" : "std", s, c.cur,
               c.err ? " err " : "", c.err ? c.err : L"", want);
        fails++;
    }
}

static void err(int sci, const char *s, const wchar_t *want) {
    run(sci, s);
    if (c.err != want) { printf("FAIL %s: want error %ls, got %ls\n", s, want, c.err ? c.err : L"none"); fails++; }
}

static void text(int sci, const char *s, const wchar_t *main, const wchar_t *expr) {
    wchar_t m[128], e[2048];
    run(sci, s);
    calc_main_text(&c, m, 1);
    calc_expr_text(&c, e);
    if (wcscmp(m, main) || (expr && wcscmp(e, expr))) {
        printf("FAIL %s: shows [%ls] [%ls], want [%ls] [%ls]\n", s, m, e, main, expr ? expr : L"*");
        fails++;
    }
}

int main(void) {
    num(0, "2+3*4=", 20);              /* standard: left to right */
    num(1, "2+3*4=", 14);              /* scientific: precedence */
    num(1, "2^3^2=", 512);             /* right-assoc power */
    num(1, "2*(3+4)=", 14);
    num(1, "(2+3)*(4+5)=", 45);
    num(1, "2*(3+4=", 14);             /* unclosed paren closes on = */
    num(0, "0.1+0.2-0.3=", 0);
    num(0, "1/3*3=", 1);
    num(0, "2+3===", 11);              /* repeated equals */
    num(0, "2+=", 4);
    num(0, "2+*3=", 6);                /* operator replaced */
    num(1, "2+3*+1=", 6);
    num(0, "50+10P=", 55);
    num(0, "50*10P=", 5);
    num(0, "5N+2=", -3);
    num(0, "123B4=", 124);
    num(0, "9Q", 3);
    num(1, "5F", 120);
    num(1, "30S", 0.5);
    num(1, "180S", 0);
    num(1, "1X3+1=", 1001);
    num(1, "1X3N=", 0.001);
    num(1, "8NY3=", -2);              /* odd root of a negative */
    num(1, "7M3=", 1);
    num(0, "4I", 0.25);
    num(0, "12345678901234567", 123456789012345.0);   /* 15 digit entry limit */
    num(0, "5+3=E2=", 2);              /* CE after = starts over */
    err(0, "1/0=", E_DIV0);
    err(0, "0/0=", E_UNDEF);
    err(0, "4NQ", E_INVALID);
    err(0, "1X300*1X300=", E_OVERFLOW);
    num(0, "1/0=7+1=", 8);             /* digit clears an error */
    text(0, "0.1+0.2=", L"0.3", L"0.1 + 0.2 =");
    text(0, "1234567.5", L"1,234,567.5", L"");
    text(0, "12+3Q", L"1.73205080756888", L"12 + \x221A(3)");
    text(1, "1X20=", L"1e+20", NULL);
    text(1, "1/3=", L"0.333333333333333", NULL);
    text(0, "0.", L"0.", NULL);
    printf(fails ? "%d test(s) failed\n" : "all tests passed\n", fails);
    return fails;
}
