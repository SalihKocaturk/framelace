# Capture card mode: continuing on Windows

Handoff for a Claude session on the owner's Windows laptop (Radeon 780M + RTX 4060).
Read this first, then the code.

## What capture card mode is
The picture comes from an HDMI capture card on the computer instead of PS5
Remote Play: PS5 → HDMI → card → USB → computer → frame generation → screen.
The controller stays plugged into the console, so nothing is sent back.
A PS5 sends 60 Hz even for 30 fps games, so every frame arrives twice.
Framelace drops the repeats, and frame generation turns the real 30 fps into 60.

## State (10 Dec 2026)
- Branch `capture-card`, PR #32 against `framegen`. Not merged. The owner decides on merging and releasing.
- **macOS: done and tested** with OBS Virtual Camera standing in for a card (an M4 Mac mini, local build).
  - Results: 60 fps in, 30.0 unique fps, frame generation about 58.6 fps, interpolation under 5 ms.
  - A stalled card is reopened after 3 s.
  - Sound works through BlackHole.
  - Esc asks Quit / Cancel.
- **Windows: written, never run.** It only compiles in CI. This session's job is to make it work on Windows.
- No real capture card has been tried on any platform yet.

## How it works (files)
- `gui/include/capturesource.h`: `CaptureSource` interface.
  - `Devices()`, `AudioDevices()`.
  - `Start(device, audio_device, frame_cb, error_cb, audio_cb)`.
  - Frames are NV12 `AVFrame`s in system memory.
- `gui/src/capturesource_ffmpeg.cpp`: **the Windows implementation.**
  - Input: FFmpeg's DirectShow input (`dshow`, through libavdevice).
  - Lists devices with `avdevice_list_input_sources`, which shows UVC cards and OBS Virtual Camera.
  - Opens `video=<id>[:audio=<id>]`. It asks for 1920x1080 at 60 first, then falls back to defaults, and finally tries without audio.
  - Decodes raw or MJPEG video, converts to NV12 with swscale, and runs the read loop on its own thread.
  - Sound is decoded to s16 stereo with swresample and passed to `audio_cb`.
  - The audio device is matched by name, or chosen in the menu. It never falls back to another microphone.
- `gui/src/capturesource_mac.mm`: the macOS implementation (AVFoundation). Not used on Windows.
- `gui/src/capturesource_stub.cpp`: used when FFmpeg has no avdevice, swscale or swresample. Then the button is hidden.
- `gui/CMakeLists.txt`: on WIN32, uses `capturesource_ffmpeg.cpp` if the targets `FFMPEG::avdevice`, `FFMPEG::swscale` and `FFMPEG::swresample` exist (`cmake/FindFFMPEG.cmake` now looks for avdevice). Otherwise it prints a CMake warning and uses the stub.
- `gui/src/streamsession.cpp`, at the end ("Capture card mode"):
  - Capture mode skips the whole Remote Play session.
  - `CaptureFrameIsRepeat` is the cadence-aware repeat detector.
  - `CaptureWatchdog` reopens the card after 3 s without frames, and ends the session if the device is gone.
  - `OnCaptureAudio` plays the card's sound through the session's SDL audio output.
- `gui/src/qmlbackend.cpp`:
  - `captureDevices`, `connectToCaptureDevice`, `captureAudioDevices`, `setCaptureAudioDevice`.
  - `closeRequested` asks Quit / Cancel in capture mode.
- `gui/src/qml/MainView.qml`: the **Capture card** button, its device menu and the **Sound** submenu.
- `gui/src/qmlmainwindow.cpp` `handleShortcut`: Esc in capture mode opens the stop dialog.
- Logs:
  - The start line looks like `Capture: <device>, <mode>, sound from ..., repeated frames dropped`.
  - Every 10 s: `[capture] in=.. fps unique=.. fps`.
  - Frame generation stats: `[framegen] produced=...`.
  - Log folder: `%APPDATA%\Framelace\Framelace\log`.

## Windows checklist
1. **CI.** Did "Build Framelace windows x64 (VC)" pass on PR #32?
   - Look in its configure log for the warning `capture card input disabled`. It means the FFmpeg zip has no avdevice, swscale or swresample, and the button will be hidden.
   - The zip is streetpea's `ffmpeg-n9.0-latest-win64-gpl-shared`, a full build, which should include them.
2. **Run** the portable zip artifact (`framelace-windows-x64-portable.zip`), not the installer, so the installed app stays as it is.
   - The DLL list is found from imports (`dumpbin`), so `avdevice-*.dll` and its dependencies should be included. Check that the app starts.
3. **OBS test:**
   - Install OBS. Its virtual camera is built in on Windows.
   - Add a Media Source with the test clip, looping. Settings > Video: 1920x1080 at 60 fps. Start Virtual Camera.
   - In Framelace: **Capture card > OBS Virtual Camera**.
   - Expect `in=60 unique=30` in the log, and frame generation to run.
   - Then try Esc > Quit, starting again, and stopping and restarting the virtual camera (the watchdog should reopen it).
4. **Sound** (optional): OBS's virtual camera has no sound.
   - Install VB-Cable (a virtual audio cable; it needs admin, so the owner installs it).
   - In OBS: Settings > Audio > Advanced > Monitoring device = CABLE Input. Set the clip's audio monitoring to Monitor Only.
   - In Framelace: **Capture card > Sound > CABLE Output**.
   - The test clip beeps once a second and shows a white square at the top left at the same moment, to judge A/V sync.
5. **Likely trouble spots:**
   - `video_size` / `framerate` options rejected by the device (the fallbacks should cover it).
   - OBS Virtual Camera's pixel format (swscale handles it).
   - DirectShow buffering adding delay: `rtbufsize` is 256M; the size is not the delay, but check the latency.
   - Combined video+audio open failing (it falls back to video only).

## Test clip
`gta-30in60-sesli.mp4` (about 100 MB, not in git): a 30 fps GTA drive at 1080p60, so every frame repeats, with a sync beep and a white square every second.
The owner copies it from the Mac (`~/Documents/framelace-work/capture-test/`).

## The owner's rules
- Write in Turkish, casually, and keep replies short. **No emoji**, ever.
- Never push to `framegen` directly. Use branches and PRs. Merge only with explicit approval. Release only after an explicit "yayınla" / "release et".
- Never kill or update the owner's running Framelace while it is in use.
- Never print PSN tokens or signing secrets, and do not dump the settings store. Read only specific non-secret keys.
- Commits end with `Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>`. PR bodies end with `🤖 Generated with [Claude Code](https://claude.com/claude-code)`.
- Plan agreed so far: once Windows works with OBS, release capture card mode as **experimental** (probably 1.7.0), since no real card has been tried.
