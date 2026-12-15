// Media Foundation playback (IMFMediaEngine in frame-server mode) drawn into a window through
// Direct3D 11 + Direct2D on a render thread. The picture, subtitles, short notices, the audio
// view (cover + tags) and the empty/error message are all drawn here.
#pragma once
#include <windows.h>
#include <string>
#include <vector>
#include "logic.h"

struct IWICBitmap;

// Posted to the notify window. wParam = MF_MEDIA_ENGINE_EVENT, lParam = param2 of the event
// (the HRESULT for MF_MEDIA_ENGINE_EVENT_ERROR).
#define WM_APP_MEDIA (WM_APP + 1)

enum class ViewMode { Message, Video, Audio };

// "Segoe Fluent Icons" on Windows 11, else "Segoe MDL2 Assets".
const wchar_t* iconFontName();
// True when the file holds a video stream, whether or not Windows can decode it.
bool fileHasVideoStream(const std::wstring& path);

class Player {
public:
    bool init(HWND video, HWND notify);   // false when Direct3D or Media Foundation isn't available
    void shutdown();

    bool open(const std::wstring& path);   // loads asynchronously; progress comes as WM_APP_MEDIA
    void unload();                          // stops and releases the file
    bool loaded() const;

    void play();
    void pause();
    bool paused() const;
    bool ended() const;
    double position() const;
    double duration() const;
    void seek(double seconds, bool approximate = false);
    void frameStep(bool forward);
    void setVolume(double v);               // 0..1 (perceptual; squared before it reaches the engine)
    void setMuted(bool m);
    void setRate(double r);
    double rate() const;
    bool hasVideo() const;
    bool hasAudio() const;
    bool videoSize(unsigned& w, unsigned& h, double& par) const;
    unsigned short errorCode() const { return m_errCode; }   // MF_MEDIA_ENGINE_ERR
    long errorHr() const { return m_errHr; }
    unsigned long framesShown() const { return m_frames; }

    // Drawing state (any thread).
    void setMode(ViewMode m);
    void setSubtitles(std::vector<Cue> cues);
    void setSubtitlesVisible(bool on);
    void showToast(const std::wstring& text);
    void setMessage(const std::wstring& glyph, const std::wstring& title, const std::wstring& detail);
    void setAudioInfo(const std::wstring& title, const std::wstring& detail, IWICBitmap* coverPbgra);
    void resized();
    void invalidate();
    // Automation: writes the next drawn frame (picture + overlays) to a 32-bit .bmp file.
    void dumpNextFrame(const std::wstring& bmpPath);

    // internal, used by the engine callback
    void onEngineError(unsigned short code, long hr) { m_errCode = code; m_errHr = hr; }

private:
    struct Impl;
    Impl* m = nullptr;
    volatile unsigned short m_errCode = 0;
    volatile long m_errHr = 0;
    volatile unsigned long m_frames = 0;
    void renderLoop();
    static DWORD WINAPI threadProc(void* p);
    bool createEngine();
};
