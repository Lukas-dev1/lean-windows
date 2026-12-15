// test.cpp - engine, format and file round-trip self-test. Exit code = number of failures.
#include "model.h"
#include "../vendor/miniz.h"
#include <cmath>
#include <cstdio>
#include <windows.h>
#include <algorithm>
#include <cstring>

static int fails;
static Workbook wb;

static void put(const char *ref, const char *text, int sheet = 0) {
    int r, c;
    parseCellName(ref, r, c);
    setCellInput(wb, sheet, r, c, text);
}
static Value get(const char *ref, int sheet = 0) {
    int r, c;
    parseCellName(ref, r, c);
    const Cell *cl = wb.sheets[sheet].get(r, c);
    return cl ? cl->v : Value();
}
static std::string show(const Value &v) {
    switch (v.t) {
    case VT::Num: return numberToText(v.n);
    case VT::Str: return "\"" + v.s + "\"";
    case VT::Bool: return v.n ? "TRUE" : "FALSE";
    case VT::Err: return v.s;
    default: return "<empty>";
    }
}
static void num(const char *formula, double want) {
    put("Z100", formula);
    wb.recalc();
    Value v = get("Z100");
    if (v.t != VT::Num || fabs(v.n - want) > 1e-9 * std::max(1.0, fabs(want))) {
        printf("FAIL %s = %s, want %.15g\n", formula, show(v).c_str(), want);
        fails++;
    }
}
static void str(const char *formula, const char *want) {
    put("Z100", formula);
    wb.recalc();
    Value v = get("Z100");
    std::string got = v.t == VT::Str || v.t == VT::Err ? v.s : show(v);
    if (got != want) { printf("FAIL %s = %s, want %s\n", formula, show(v).c_str(), want); fails++; }
}
static void eq(const std::string &got, const std::string &want, const char *what) {
    if (got != want) { printf("FAIL %s: got [%s] want [%s]\n", what, got.c_str(), want.c_str()); fails++; }
}

// --dump file.xlsx prints every cell (for comparing with Excel); --save file.xlsx keeps the sample workbook.
static int dump(const char *path) {
    Workbook w;
    std::string err;
    int n = MultiByteToWideChar(CP_UTF8, 0, path, -1, nullptr, 0);
    std::wstring p(n, 0);
    MultiByteToWideChar(CP_UTF8, 0, path, -1, &p[0], n);
    p.resize(n - 1);
    if (!loadXlsx(p, w, err)) { printf("load failed: %s\n", err.c_str()); return 1; }
    w.recalc();
    for (auto &sh : w.sheets) {
        std::vector<uint64_t> keys;
        for (auto &kv : sh.cells) keys.push_back(kv.first);
        std::sort(keys.begin(), keys.end());
        for (auto k : keys) {
            const Cell &c = sh.cells.at(k);
            if (c.v.t == VT::Empty && c.f.empty()) continue;
            printf("%s!%s\t%s\t%s\t%s\n", sh.name.c_str(), cellName(krow(k), kcol(k)).c_str(), c.f.c_str(), show(c.v).c_str(),
                   formatValue(c.v, w.styles[c.style].fmt).c_str());
        }
    }
    return 0;
}

int main(int argc, char **argv) {
    SetConsoleOutputCP(CP_UTF8);
    if (argc == 3 && strcmp(argv[1], "--dump") == 0) return dump(argv[2]);
    const char *keep = argc == 3 && strcmp(argv[1], "--save") == 0 ? argv[2] : nullptr;
    wb.sheets.resize(2);
    wb.sheets[0].name = "Sheet1";
    wb.sheets[1].name = "Data Sheet";
    for (int i = 1; i <= 5; i++) {
        char r[8], v[8];
        snprintf(r, 8, "A%d", i); snprintf(v, 8, "%d", i);
        put(r, v);                                  // A1:A5 = 1..5
        snprintf(r, 8, "B%d", i); snprintf(v, 8, "%d", i * 10);
        put(r, v);                                  // B1:B5 = 10..50
    }
    put("C1", "apple"); put("C2", "banana"); put("C3", "cherry"); put("C4", "apple"); put("C5", "date");
    put("A1", "1", 1); put("A2", "2", 1);

    // arithmetic and precedence
    num("=1+2*3", 7);
    num("=(1+2)*3", 9);
    num("=-2^2", 4);
    num("=2^3^2", 64);
    num("=10%", 0.1);
    num("=0.1+0.2", 0.3);
    str("=1/0", "#DIV/0!");
    str("=\"a\"&\"b\"&1", "ab1");
    num("=TRUE+1", 2);
    str("=1<2", "TRUE");
    str("=\"abc\"=\"ABC\"", "TRUE");
    str("=FOO(1)", "#NAME?");

    // ranges and aggregates
    num("=SUM(A1:A5)", 15);
    num("=SUM(A:A)", 15);
    num("=SUM(A1:B2)", 33);
    num("=AVERAGE(A1:A5)", 3);
    num("=MIN(B1:B5)+MAX(B1:B5)", 60);
    num("=COUNT(A1:C5)", 10);
    num("=COUNTA(A1:C5)", 15);
    num("=COUNTBLANK(A1:A10)", 5);
    num("=COUNTIF(C1:C5,\"apple\")", 2);
    num("=COUNTIF(A1:A5,\">2\")", 3);
    num("=COUNTIF(C1:C5,\"*an*\")", 1);
    num("=SUMIF(C1:C5,\"apple\",B1:B5)", 50);
    num("=SUMIFS(B1:B5,A1:A5,\">1\",A1:A5,\"<5\")", 90);
    num("=AVERAGEIF(A1:A5,\">=3\")", 4);
    num("=MAXIFS(B1:B5,C1:C5,\"apple\")", 40);
    num("=SUMPRODUCT(A1:A5,B1:B5)", 550);
    num("=SUMPRODUCT((A1:A5>2)*B1:B5)", 120);
    num("=MEDIAN(A1:A5)", 3);
    num("=STDEV(A1:A5)", 1.5811388300841898);
    num("=LARGE(B1:B5,2)", 40);
    num("=RANK(4,A1:A5)", 2);
    num("=PRODUCT(A1:A4)", 24);
    num("='Data Sheet'!A1+'Data Sheet'!A2", 3);

    // math
    num("=ROUND(2.675,2)", 2.68);
    num("=ROUND(-1.5,0)", -2);
    num("=ROUNDUP(1.21,1)", 1.3);
    num("=ROUNDDOWN(-1.29,1)", -1.2);
    num("=INT(-1.5)", -2);
    num("=MOD(-3,2)", 1);
    num("=ABS(-4)+SQRT(16)", 8);
    num("=POWER(2,10)", 1024);
    num("=CEILING(4.1,1)", 5);
    num("=FLOOR(4.9,2)", 4);
    num("=GCD(12,18)", 6);
    num("=FACT(5)", 120);

    // logic
    num("=IF(A1>0,10,20)", 10);
    num("=IF(AND(A1=1,B1=10),1,0)", 1);
    num("=IF(OR(A1=2,B1=2),1,0)", 0);
    num("=IFERROR(1/0,7)", 7);
    str("=IFS(A1=2,\"two\",A1=1,\"one\")", "one");
    str("=SWITCH(2,1,\"a\",2,\"b\",\"c\")", "b");
    num("=CHOOSE(2,5,6,7)", 6);
    str("=NOT(TRUE)", "FALSE");

    // text
    num("=LEN(\"hello\")", 5);
    num("=LEN(\"åäö\")", 3);
    str("=UPPER(\"åbc\")", "ÅBC");
    str("=LEFT(\"hello\",2)&RIGHT(\"hello\",2)&MID(\"hello\",2,3)", "heloell");
    str("=TRIM(\"  a   b  \")", "a b");
    str("=PROPER(\"hello wORLD\")", "Hello World");
    str("=SUBSTITUTE(\"a-b-c\",\"-\",\"+\")", "a+b+c");
    str("=SUBSTITUTE(\"a-b-c\",\"-\",\"+\",2)", "a-b+c");
    str("=REPLACE(\"abcdef\",2,3,\"X\")", "aXef");
    num("=FIND(\"l\",\"hello\")", 3);
    num("=SEARCH(\"L*O\",\"hello\")", 3);
    str("=CONCAT(C1:C2,\"!\")", "applebanana!");
    str("=TEXTJOIN(\", \",TRUE,C1:C3)", "apple, banana, cherry");
    str("=TEXT(1234.5,\"#,##0.00\")", "1,234.50");
    str("=TEXT(0.256,\"0.0%\")", "25.6%");
    str("=TEXT(45306,\"yyyy-mm-dd\")", "2024-01-15");
    num("=VALUE(\"1,234.5\")", 1234.5);
    str("=REPT(\"ab\",3)", "ababab");

    // lookup
    num("=VLOOKUP(3,A1:B5,2,FALSE)", 30);
    num("=VLOOKUP(3.5,A1:B5,2)", 30);
    str("=VLOOKUP(9,A1:B5,2,FALSE)", "#N/A");
    num("=MATCH(\"cherry\",C1:C5,0)", 3);
    num("=INDEX(B1:B5,4)", 40);
    num("=INDEX(A1:B5,2,2)", 20);
    num("=SUM(INDEX(A1:B5,0,2))", 150);
    num("=XLOOKUP(\"date\",C1:C5,B1:B5)", 50);
    str("=XLOOKUP(\"zzz\",C1:C5,B1:B5,\"none\")", "none");
    num("=SUM(OFFSET(A1,1,0,2,1))", 5);
    num("=INDIRECT(\"B\"&3)", 30);
    num("=ROW(A7)+COLUMN(C1)", 10);
    num("=ROWS(A1:B5)*COLUMNS(A1:B5)", 10);
    num("=HLOOKUP(10,A1:B5,2,FALSE)", 20);
    str("=ADDRESS(2,3)", "$C$2");

    // dates
    num("=DATE(2024,1,15)", 45306);
    num("=DATE(2024,14,1)", 45689);
    num("=YEAR(45306)*10000+MONTH(45306)*100+DAY(45306)", 20240115);
    num("=DATE(1900,3,1)", 61);
    num("=WEEKDAY(45306)", 2);
    num("=EOMONTH(DATE(2024,1,15),1)", 45351);
    num("=EDATE(DATE(2024,1,31),1)", 45351);
    num("=DATEDIF(DATE(2020,5,10),DATE(2024,1,15),\"Y\")", 3);
    num("=NETWORKDAYS(DATE(2024,1,1),DATE(2024,1,12))", 10);
    num("=HOUR(0.75)+MINUTE(0.5+1/1440)", 19);

    // financial
    num("=PMT(0.05/12,360,200000)", -1073.6432460242797);
    num("=FV(0.05,10,-100)", 1257.7892535548839);
    num("=NPV(0.1,100,100)", 173.55371900826447);
    num("=IRR({-100,60,60})", 0.13066238629180732);

    // circular reference
    put("D1", "=D2+1"); put("D2", "=D1+1");
    wb.recalc();
    if (!wb.circular) { printf("FAIL circular reference not detected\n"); fails++; }
    put("D1", ""); put("D2", "");
    wb.recalc();

    // reference rewriting
    eq(shiftFormula("A1+$B$2+B$3+$C4+SUM(A1:B2)", 1, 2), "C2+$B$2+D$3+$C5+SUM(C2:D3)", "shift");
    eq(shiftFormula("A1", -1, 0), "#REF!", "shift off sheet");
    eq(adjustFormula("SUM(A1:A10)+A12", "Sheet1", "Sheet1", true, 4, 2), "SUM(A1:A12)+A14", "insert rows");
    eq(adjustFormula("SUM(A1:A10)+A5", "Sheet1", "Sheet1", true, 4, -1), "SUM(A1:A9)+#REF!", "delete row");
    eq(adjustFormula("'Data Sheet'!B2+B2", "Sheet1", "Data Sheet", false, 0, 1), "'Data Sheet'!C2+B2", "insert col other sheet");
    eq(renameInFormula("'Data Sheet'!A1*2", "Data Sheet", "Data"), "Data!A1*2", "rename sheet");
    eq(formulaForFile("XLOOKUP(1,A:A,B:B)+SUM(A1)"), "_xlfn.XLOOKUP(1,A:A,B:B)+SUM(A1)", "xlfn");
    if (checkFormula("SUM(A1") || !checkFormula("SUM(A1:B2)*2")) { printf("FAIL checkFormula\n"); fails++; }

    // formats
    eq(formatValue(Value::num(1234567.891), "#,##0.00"), "1,234,567.89", "fmt thousands");
    eq(formatValue(Value::num(-5), "0.00;(0.00)"), "(5.00)", "fmt negative section");
    eq(formatValue(Value::num(0.5), "0%"), "50%", "fmt pct");
    eq(formatValue(Value::num(12345), "0.00E+00"), "1.23E+04", "fmt sci");
    eq(formatValue(Value::num(1500000), "#,##0,\"k\""), "1,500k", "fmt scale");
    eq(formatValue(Value::num(45306.5), "yyyy-mm-dd hh:mm"), "2024-01-15 12:00", "fmt datetime");
    eq(formatValue(Value::num(45306), "d mmm yyyy"), "15 Jan 2024", "fmt mmm");
    eq(formatValue(Value::num(45306), "dddd"), "Monday", "fmt dddd");
    eq(formatValue(Value::num(0.5625), "h:mm AM/PM"), "1:30 PM", "fmt ampm");
    eq(formatValue(Value::num(1.25), "[h]:mm"), "30:00", "fmt elapsed");
    eq(formatValue(Value::num(-3), "[Red]0;[Blue]-0"), "-3", "fmt color");
    eq(formatValue(Value::num(1234.5), "#,##0.00 \"kr\""), "1,234.50 kr", "fmt kr");
    eq(formatValue(Value::str("x"), "\"<\"@\">\""), "<x>", "fmt text");
    eq(generalNumber(1234567.891234), "1234567.891", "general");
    eq(generalNumber(123456789012345.0), "1.23457E+14", "general big");
    eq(generalNumber(0.1 + 0.2), "0.3", "general float");
    eq(numberToText(1e20), "1E+20", "number text");

    // typed input
    {
        Value v; std::string f;
        if (!parseInput("1,234.5", v, f) || v.n != 1234.5 || f != "#,##0.0") { printf("FAIL input grouped (%s)\n", f.c_str()); fails++; }
        if (!parseInput("12.5%", v, f) || fabs(v.n - 0.125) > 1e-15 || f != "0.0%") { printf("FAIL input pct\n"); fails++; }
        if (!parseInput("2024-01-15", v, f) || v.n != 45306 || f != "yyyy-mm-dd") { printf("FAIL input date\n"); fails++; }
        if (!parseInput("13:30", v, f) || fabs(v.n - 0.5625) > 1e-12) { printf("FAIL input time\n"); fails++; }
        if (parseInput("12abc", v, f) || parseInput("1,23", v, f)) { printf("FAIL input text accepted as number\n"); fails++; }
    }

    // files: xlsx and csv round-trip
    {
        wchar_t dir[MAX_PATH];
        GetTempPathW(MAX_PATH, dir);
        std::wstring x = std::wstring(dir) + L"kalkylark_test.xlsx", c = std::wstring(dir) + L"kalkylark_test.csv";
        Style st; st.bold = true; st.fill = 0x01FFFF00; st.fmt = "0.00%";
        wb.sheets[0].at(0, 0).style = wb.styleId(st);
        wb.sheets[0].colW[2] = 150;
        wb.sheets[0].merges.push_back({6, 0, 7, 1});
        wb.sheets[0].freezeR = 1;
        put("E1", "=SUM(A1:A5)*2");
        put("E2", "=XLOOKUP(\"date\",C1:C5,B1:B5)");
        put("E3", "Text, with \"quotes\"");
        wb.recalc();
        std::string err;
        if (!saveXlsx(x, wb, err)) { printf("FAIL save xlsx: %s\n", err.c_str()); fails++; }
        Workbook w2;
        if (!loadXlsx(x, w2, err)) { printf("FAIL load xlsx: %s\n", err.c_str()); fails++; }
        else {
            w2.recalc();
            const Cell *e1 = w2.sheets[0].get(0, 4), *e2 = w2.sheets[0].get(1, 4), *a1 = w2.sheets[0].get(0, 0);
            if (w2.sheets.size() != 2 || w2.sheets[1].name != "Data Sheet") { printf("FAIL xlsx sheets\n"); fails++; }
            if (!e1 || e1->f != "SUM(A1:A5)*2" || e1->v.n != 30) { printf("FAIL xlsx formula\n"); fails++; }
            if (!e2 || e2->v.n != 50) { printf("FAIL xlsx xlookup\n"); fails++; }
            if (!a1 || !(w2.styles[a1->style].bold && w2.styles[a1->style].fill == 0x01FFFF00 && w2.styles[a1->style].fmt == "0.00%")) { printf("FAIL xlsx style\n"); fails++; }
            if (fabs(w2.sheets[0].cw(2) - 150) > 2) { printf("FAIL xlsx col width %g\n", w2.sheets[0].cw(2)); fails++; }
            if (w2.sheets[0].merges.size() != 1 || w2.sheets[0].freezeR != 1) { printf("FAIL xlsx merge/freeze\n"); fails++; }
            const Cell *e3 = w2.sheets[0].get(2, 4);
            if (!e3 || e3->v.s != "Text, with \"quotes\"") { printf("FAIL xlsx text\n"); fails++; }
        }
        {   // openpyxl-style package: extended-properties listed after the workbook, absolute targets, inline strings
            mz_zip_archive z{};
            mz_zip_writer_init_heap(&z, 0, 0);
            auto add = [&](const char *n, const char *s) { mz_zip_writer_add_mem(&z, n, s, strlen(s), MZ_DEFAULT_COMPRESSION); };
            add("_rels/.rels", "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
                "<Relationship Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument\" Target=\"xl/workbook.xml\" Id=\"rId1\"/>"
                "<Relationship Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/extended-properties\" Target=\"docProps/app.xml\" Id=\"rId3\"/></Relationships>");
            add("docProps/app.xml", "<Properties xmlns=\"http://schemas.openxmlformats.org/officeDocument/2006/extended-properties\"/>");
            add("xl/workbook.xml", "<workbook xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\"><sheets>"
                "<sheet xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\" name=\"L\xC3\xA4s f\xC3\xB6rst\" sheetId=\"1\" r:id=\"rId1\"/></sheets></workbook>");
            add("xl/_rels/workbook.xml.rels", "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
                "<Relationship Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/worksheet\" Target=\"/xl/worksheets/sheet1.xml\" Id=\"rId1\"/></Relationships>");
            add("xl/worksheets/sheet1.xml", "<worksheet xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\"><sheetData>"
                "<row r=\"1\"><c r=\"A1\" t=\"inlineStr\"><is><t>hej</t></is></c><c r=\"B1\"><v>7</v></c></row></sheetData></worksheet>");
            void *buf; size_t n;
            mz_zip_writer_finalize_heap_archive(&z, &buf, &n);
            std::wstring o = std::wstring(dir) + L"kalkylark_openpyxl.xlsx";
            HANDLE h = CreateFileW(o.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
            DWORD wr; WriteFile(h, buf, (DWORD)n, &wr, nullptr); CloseHandle(h);
            mz_zip_writer_end(&z);
            Workbook w4;
            if (!loadXlsx(o, w4, err)) { printf("FAIL openpyxl-style load: %s\n", err.c_str()); fails++; }
            else {
                const Cell *a = w4.sheets[0].get(0, 0), *b = w4.sheets[0].get(0, 1);
                if (w4.sheets[0].name != "L\xC3\xA4s f\xC3\xB6rst" || !a || a->v.s != "hej" || !b || b->v.n != 7) { printf("FAIL openpyxl-style content\n"); fails++; }
            }
            DeleteFileW(o.c_str());
        }
        if (!saveCsv(c, wb, 0, ',', err)) { printf("FAIL save csv: %s\n", err.c_str()); fails++; }
        Workbook w3;
        char delim = 0;
        if (!loadCsv(c, w3, err, &delim)) { printf("FAIL load csv: %s\n", err.c_str()); fails++; }
        else {
            const Cell *e3 = w3.sheets[0].get(2, 4), *b2 = w3.sheets[0].get(1, 1);
            if (delim != ',' || !e3 || e3->v.s != "Text, with \"quotes\"") { printf("FAIL csv quoting\n"); fails++; }
            if (!b2 || b2->v.t != VT::Num || b2->v.n != 20) { printf("FAIL csv number\n"); fails++; }
        }
        if (keep) {
            int n = MultiByteToWideChar(CP_UTF8, 0, keep, -1, nullptr, 0);
            std::wstring k(n, 0);
            MultiByteToWideChar(CP_UTF8, 0, keep, -1, &k[0], n);
            k.resize(n - 1);
            MoveFileExW(x.c_str(), k.c_str(), MOVEFILE_REPLACE_EXISTING);
        }
        DeleteFileW(x.c_str());
        DeleteFileW(c.c_str());
    }

    printf(fails ? "%d test(s) failed\n" : "all tests passed\n", fails);
    return fails;
}
