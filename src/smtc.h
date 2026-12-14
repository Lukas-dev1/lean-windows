#pragma once
#include <windows.h>
#include <string>

// Posted when a button in the system media controls (or a media key routed there) is pressed.
// wParam = Windows::Media::SystemMediaTransportControlsButton (0 Play, 1 Pause, 2 Stop, 6 Next, 7 Previous).
#define WM_APP_SMTC (WM_APP + 2)

namespace smtc {
enum class Status { Closed = 0, Changing = 1, Stopped = 2, Playing = 3, Paused = 4 };
bool init(HWND hwnd);
bool ready();
void setStatus(Status s);
void setNav(bool prev, bool next);
void setInfo(bool music, const std::wstring& title, const std::wstring& artist, const std::wstring& album);
void shutdown();
}
