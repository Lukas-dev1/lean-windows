// System Media Transport Controls: the media flyout, lock screen and media keys talk to Spela
// through these, also when another window has focus.
#include "smtc.h"
#include <wrl.h>
#include <wrl/wrappers/corewrappers.h>
#include <windows.media.h>
#include <systemmediatransportcontrolsinterop.h>

#pragma comment(lib, "runtimeobject.lib")

using namespace Microsoft::WRL;
using namespace Microsoft::WRL::Wrappers;
using namespace ABI::Windows::Media;
using namespace ABI::Windows::Foundation;

namespace {
ComPtr<ISystemMediaTransportControls> g_smtc;
EventRegistrationToken g_token = {};
}

namespace smtc {

bool init(HWND hwnd) {
    ComPtr<ISystemMediaTransportControlsInterop> interop;
    if (FAILED(RoGetActivationFactory(HStringReference(RuntimeClass_Windows_Media_SystemMediaTransportControls).Get(),
                                      IID_PPV_ARGS(&interop))) ||
        FAILED(interop->GetForWindow(hwnd, IID_PPV_ARGS(&g_smtc))))
        return false;
    auto handler = Callback<ITypedEventHandler<SystemMediaTransportControls*, SystemMediaTransportControlsButtonPressedEventArgs*>>(
        [hwnd](ISystemMediaTransportControls*, ISystemMediaTransportControlsButtonPressedEventArgs* args) -> HRESULT {
            SystemMediaTransportControlsButton b;
            if (SUCCEEDED(args->get_Button(&b))) PostMessageW(hwnd, WM_APP_SMTC, (WPARAM)b, 0);
            return S_OK;
        });
    g_smtc->add_ButtonPressed(handler.Get(), &g_token);
    g_smtc->put_IsPlayEnabled(true);
    g_smtc->put_IsPauseEnabled(true);
    g_smtc->put_IsStopEnabled(true);
    g_smtc->put_PlaybackStatus(MediaPlaybackStatus_Closed);
    g_smtc->put_IsEnabled(false);   // enabled once something is open
    return true;
}

bool ready() { return g_smtc != nullptr; }

void setStatus(Status s) {
    if (!g_smtc) return;
    g_smtc->put_IsEnabled(s != Status::Closed);
    g_smtc->put_PlaybackStatus((MediaPlaybackStatus)s);
}

void setNav(bool prev, bool next) {
    if (!g_smtc) return;
    g_smtc->put_IsPreviousEnabled(prev);
    g_smtc->put_IsNextEnabled(next);
}

void setInfo(bool music, const std::wstring& title, const std::wstring& artist, const std::wstring& album) {
    if (!g_smtc) return;
    ComPtr<ISystemMediaTransportControlsDisplayUpdater> du;
    if (FAILED(g_smtc->get_DisplayUpdater(&du))) return;
    du->ClearAll();
    auto hs = [](const std::wstring& s) { return HStringReference(s.c_str(), (unsigned)s.size()); };
    if (music) {
        du->put_Type(MediaPlaybackType_Music);
        ComPtr<IMusicDisplayProperties> mp;
        if (SUCCEEDED(du->get_MusicProperties(&mp))) {
            mp->put_Title(hs(title).Get());
            mp->put_Artist(hs(artist).Get());
            ComPtr<IMusicDisplayProperties2> mp2;
            if (SUCCEEDED(mp.As(&mp2))) mp2->put_AlbumTitle(hs(album).Get());
        }
    } else {
        du->put_Type(MediaPlaybackType_Video);
        ComPtr<IVideoDisplayProperties> vp;
        if (SUCCEEDED(du->get_VideoProperties(&vp))) {
            vp->put_Title(hs(title).Get());
            vp->put_Subtitle(hs(artist).Get());
        }
    }
    du->Update();
}

void shutdown() {
    if (!g_smtc) return;
    g_smtc->remove_ButtonPressed(g_token);
    g_smtc->put_IsEnabled(false);
    g_smtc.Reset();
}

}  // namespace smtc
