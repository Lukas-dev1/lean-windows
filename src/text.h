// File bytes <-> editor text. "Editor form" is the text as RichEdit stores it:
// every line break is a single '\r' and there are no NUL characters.
#pragma once
#include <string>

enum class Enc { Utf8, Utf8Bom, Utf16Le, Utf16Be, Ansi };
enum class Eol { Crlf, Lf, Cr };

struct Decoded {
    std::wstring text;   // editor form
    Enc enc;
    Eol eol;
    bool hadNul;         // NUL characters were replaced by spaces
};

Enc detectEncoding(const std::string& bytes);
std::wstring decodeAs(const std::string& bytes, Enc enc);   // skips a matching BOM
Eol detectEol(const std::wstring& s);                         // most common break, CRLF on a tie
std::wstring toEditorForm(const std::wstring& s, bool* hadNul = nullptr);
Decoded decodeFile(const std::string& bytes);

// lossy is set when an ANSI save cannot represent some characters.
std::string encodeFile(const std::wstring& editorText, Enc enc, Eol eol, bool* lossy = nullptr);

const wchar_t* encName(Enc e);
const wchar_t* eolName(Eol e);
