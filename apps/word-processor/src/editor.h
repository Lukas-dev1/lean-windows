// editor.h - moving documents in and out of the RichEdit control.
#pragma once
#include "doc.h"
#include <windows.h>

HWND editorCreate(HWND parent, int id, DWORD style);
std::string editorStreamOut(HWND re, UINT format);                  // SF_RTF or SF_TEXT|SF_UNICODE, optionally |SFF_SELECTION
void editorStreamIn(HWND re, const std::string &data, UINT format);
void editorSetDoc(HWND re, const Doc &d);        // replaces the content; clears undo
void editorGetDoc(HWND re, Doc &d);              // fills d.blocks/d.images from the control
std::vector<long> editorParagraphs(HWND re);     // start positions of paragraphs outside tables
int editorStyleAt(HWND re, const Doc &d, long cp);
void editorSetStyleAt(HWND re, const Doc &d, long cp, int style);
std::wstring editorText(HWND re);                // raw text, table delimiters included
std::wstring withoutPictureTags(const std::wstring &t);   // text minus the hidden picture tags
void editorPrepareImages(Doc &d);                // call before docToRtf for anything streamed into the control
std::string editorPictureRtf(const Image &picture);   // RTF that inserts one picture at the selection
