// The twelve apps and the Windows programs they can take over. Shared by the setup and the redirector.
#include "setup.h"

const AppInfo kApps[] = {
    {L"Kalkylator", L"kalkylator.exe", L"Calculator", L"Fast, light calculator", L""},
    {L"Kalkylark", L"kalkylark.exe", L"Excel", L"Spreadsheet for .xlsx and .csv files", L".xlsx .csv"},
    {L"Skrivark", L"skrivark.exe", L"Word", L"Word processor for .docx and .rtf files", L".docx .rtf"},
    {L"Bildspel", L"bildspel.exe", L"PowerPoint", L"Presentations in .pptx files", L".pptx .pptm"},
    {L"Anteckna", L"anteckna.exe", L"Notepad", L"Plain-text editor that opens huge files instantly",
     L".txt .log .ini .cfg .conf .md .json .xml .yaml .yml .csv .tsv"},
    {L"Aktivitet", L"aktivitet.exe", L"Task Manager", L"Light task manager", L""},
    {L"Dokvy", L"dokvy.exe", L"PDF in Edge", L"PDF reader that can fill in and sign", L".pdf"},
    {L"Bildvy", L"bildvy.exe", L"Photos", L"Instant picture viewer",
     L".jpg .jpeg .jpe .jfif .png .gif .bmp .dib .tif .tiff .webp .heic .heif .avif .ico"},
    {L"Hitta", L"hitta.exe", L"Windows Search (files)", L"Instant file-name search", L""},
    {L"Klipp", L"klipp.exe", L"Snipping Tool", L"Screenshots with mark-up", L".png .jpg .jpeg .bmp"},
    {L"Spela", L"spela.exe", L"Media Player", L"Quick-starting audio and video player",
     L".mp4 .m4v .mkv .webm .avi .mov .wmv .mpg .mpeg .ts .m2ts .3gp .mka .mp3 .m4a .aac .flac .wav .ogg .oga .opus .wma"},
    {L"Packa", L"packa.exe", L"Explorer's zip", L"Fast zip, 7z, rar and tar tool",
     L".zip .7z .rar .tar .gz .tgz .bz2 .tbz2 .xz .txz .cab .iso"},
};
const int kAppCount = int(sizeof kApps / sizeof kApps[0]);

const Takeover kTakeovers[] = {
    {OPT_TASKMGR, L"taskmgr.exe", L"Aktivitet"},
    {OPT_NOTEPAD, L"notepad.exe", L"Anteckna"},
    {OPT_CALC, L"calc.exe", L"Kalkylator"},
    {OPT_CALC, L"CalculatorApp.exe", L"Kalkylator"},
    {OPT_SNIP, L"SnippingTool.exe", L"Klipp"},
    {OPT_PHOTOS, L"Photos.exe", L"Bildvy"},
    {OPT_MEDIA, L"Microsoft.Media.Player.exe", L"Spela"},
    {OPT_MEDIA, L"wmplayer.exe", L"Spela"},
    {OPT_MEDIA, L"Video.UI.exe", L"Spela"},
};
const int kTakeoverCount = int(sizeof kTakeovers / sizeof kTakeovers[0]);

const AppInfo* findApp(const wchar_t* name) {
    for (int i = 0; i < kAppCount; i++)
        if (!_wcsicmp(kApps[i].name, name)) return &kApps[i];
    return nullptr;
}

std::wstring appDir(const Ctx& c, const AppInfo& a) { return c.root + L"\\" + a.name; }
std::wstring appExe(const Ctx& c, const AppInfo& a) { return appDir(c, a) + L"\\" + a.exe; }
