# StroudBowl lane control

The Windows app opens on the **Streams** tab. Use **Scene editor** to set up cameras, microphones and overlays. Switch back to **Streams** to operate the broadcasts.

## What it does

- Five stream cards to start. Choose **Add stream** to create another independent RTMP/RTMPS output. Open **Stream settings** on the dashboard, select the lane, and choose **Remove stream** followed by **Save changes** to remove an idle card. Each scene collection remembers its own cards.
- Live scene previews, per-lane status, elapsed time, measured upload bitrate and dropped frames.
- A separate microphone/source, an OBS audio mix (1–6), or silence for each stream.
- Independent stream volume and mute, with an output audio meter.
- Individual Start/Stop and Start all / Stop all.
- Automatic reconnect (60 attempts, three seconds apart).
- Separate H.264 encoders, resolutions and bitrates per lane; AAC audio at 160 kbps.
- Settings saved with the scene collection. Stream keys are protected using Windows DPAPI for the current Windows user.
- No stream starts automatically on launch or scene-collection load.

## Windows download

Download the x64 **Setup.exe** from the fork's [GitHub releases](https://github.com/Muhanad03/obs-studio-StroudBowl/releases). Run setup, then open **StroudBowl** from Start. The installer includes the app, plugins and Visual C++ runtime. A fresh installation starts with empty lane settings.

## First setup

1. Open **StroudBowl** from Start. For a development package, start it with **Launch-StroudBowl.cmd**, or use **build-aux/launch-stroudbowl.ps1** after building from source. Both use portable configuration beside the executable. On another PC, install the Microsoft Visual C++ 2015–2022 x64 Redistributable if Windows reports a missing runtime DLL.
2. Click **Configure** on a stream. Its assigned scene opens in the OBS editor. The first time you configure an unassigned stream, the app creates a blank scene named for it. Use **Sources → +** to add its camera, graphics and overlays.
3. Set **Settings → Video → Common FPS Values** to 30 for the initial trial.
4. To assign another scene, create or select it in **Scenes**, then click **Use selected scene**. Changes to the assigned scene’s sources appear on the stream immediately. With a stream running, **Switch live scene** cuts its video to the selected scene and keeps its audio routing.
5. Open **Stream settings** on the Streams dashboard. Select a lane from the **Stream** dropdown to edit its audio source, encoder, resolution, frame rate, bitrate, server and key. You can switch lanes and click **Save changes** once for all your edits. Prefer **NVIDIA NVENC H.264** when available.
6. Open **Streams → Set up YouTube → Create broadcasts**. Sign in to the venue channel if prompted. Select the stopped lanes you need, enter a title for each new broadcast, and choose privacy, audience and local start time. Privacy starts at **private**. **Go live when the lane starts sending video** is checked by default.
7. Click **Create and link**. The app links an existing event already using a lane’s saved key, reuses a saved key for a new event, or creates a reusable key for a lane with an empty key. Each completed lane is saved immediately. If setup stops partway through, reopen **Create broadcasts** with the same titles to finish the remaining lanes. Review the event details if offered an existing unassigned broadcast.
8. Check the linked events in **Set up YouTube**, then start each lane or use **Start all** when ready. New events with auto-start enabled go live when YouTube receives video. Existing events retain their own visibility and auto-start settings.

A **Sending** card means OBS connected to the ingest server. Use **Set up YouTube → Refresh broadcasts** to see YouTube’s broadcast status. For events configured for manual start, use **Go live** in YouTube’s Live Control Room after the preview arrives.

Unique broadcast titles that match a lane name are suggested automatically for unassigned lanes. You can skip lanes, change suggestions, and swap broadcasts between stopped lanes. If a selection fails, correct it and save again; the previous assignments are kept.

### YouTube broadcast editor

After setup, click **YouTube** on a lane card to edit its linked broadcast directly. **Save draft** stores the title, description, privacy, optional start time and thumbnail file path with this lane. The image stays on the operator’s computer.

1. For the first connection, enable **YouTube Data API v3** in your Google Cloud project, configure the OAuth consent screen and create an OAuth client of type **Desktop app**. Download the client JSON. For an external app in testing, add the operator’s Google account as a test user. See [Google’s desktop OAuth guide](https://developers.google.com/identity/protocols/oauth2/native-app).
2. Click **Connect YouTube**, select that JSON file, and authorize the account that manages the venue’s channel in your browser. Windows protects the remembered sign-in for the current user. **Forget sign-in** clears the local credentials.
3. **Find broadcasts** lists upcoming and live events on the connected channel. Select the matching event and click **Use for this lane**. The app fetches the event’s bound encoder stream, saves its RTMPS address and encrypted key, and remembers the broadcast. Linking never starts streaming. If two lane events share the same YouTube key, assign distinct keys in Studio first. If you prepared a draft, choose **Use saved draft** after selecting the event.
4. Edit the broadcast title, description or privacy. For an upcoming event, **Change start** uses the PC’s local time. **Choose image** previews a JPEG or PNG up to 2 MB. **Clear selection** keeps the existing YouTube thumbnail.
5. Click **Update YouTube** to send the edits. If Studio changed the details or stream binding, reload before updating. If only the thumbnail fails, the editor reports the saved metadata separately and you can retry the image. The [broadcast update reference](https://developers.google.com/youtube/v3/live/docs/liveBroadcasts/update) and [thumbnail upload reference](https://developers.google.com/youtube/v3/docs/thumbnails/set) describe YouTube’s supported operations.

The resolution choices are 1080p and 720p. In **Stream settings → Frame rate (FPS)**, **Match OBS** uses the frame rate in **Settings → Video**. Each stopped lane can also encode every second through sixth frame. At 60 fps, choosing **OBS ÷ 2 (30 fps)** sends 30 fps for that lane. Changing the OBS rate updates the resulting lane rates. The initial 8 Mbps bitrate is a configurable starting point, not a guarantee of capacity or image quality. Check YouTube's current encoder guidance for your selected format.

### Audio

Selecting a source isolates that source from unrelated microphones and desktop audio. The source's own mute and volume are respected; the card's volume and mute affect only that stream.

To combine a lane microphone with shared commentary, assign them to an OBS audio track in **Advanced Audio Properties**, then choose that mix on the card. The same commentary source can be assigned to all five lane tracks. Use an OBS mix when relying on OBS's audio sync-offset settings.

Audio meters show audio actually being sent while streaming. A silent lane still sends AAC silence for a valid A/V stream.

### Operation

Streams continue while you use the scene editor. Exiting OBS, changing profiles or changing scene collections stops lane outputs. You can edit scenes, switch video, and adjust volume and mute while live. Stop the lane to change its stream key, encoder or audio routing.

A removed scene or audio source stops the affected lane and displays an error. Other lanes continue. Start-all checks for missing scene assignments, missing keys and duplicate destinations before starting. An encoder/network failure on one lane is reported independently; successful lanes remain running.

DPAPI keys cannot be transferred to another Windows account or computer. Re-enter them after copying a scene collection. The normal OBS log is available for encoder diagnostics; don't share logs containing other private settings without reviewing them.

## Build

Requirements: Visual Studio 2022 with Desktop development with C++, MSVC v143 14.44, Windows SDK, Git with submodules, and CMake 3.28 or newer. The helper script prefers the CMake bundled with Visual Studio. OBS downloads its pinned prebuilt dependencies during configuration.

From the repository root:

```powershell
.\build-aux\build-stroudbowl.ps1
.\build-aux\launch-stroudbowl.ps1
```

The build helper defaults to the camera/streaming modules and disables browser sources, VLC, DeckLink, AJA, WebRTC, VST and scripting. Use **-Browser** to include OBS browser sources and its larger Chromium download. Re-enable other optional modules through normal OBS CMake options if the camera hardware needs them.

The executable is **build_stroudbowl/rundir/RelWithDebInfo/bin/64bit/obs64.exe**. Keep the whole runtime folder together; the executable alone is insufficient.

To create the Windows installer, install NSIS 3, build with tests disabled, then run **.\build-aux\package-stroudbowl.ps1 -Version 1.0.0**. The installer is written to **build_stroudbowl/releases**.

## Validation

```powershell
.\build-aux\build-stroudbowl.ps1 -Tests
& .\build_stroudbowl\rundir\RelWithDebInfo\bin\64bit\stroudbowl-loopback.exe
```

The integration test opens only localhost ports 19360–19365. It encodes six synthetic scenes and distinct audio tones to H.264/AAC, decodes the received streams, checks video/audio isolation, per-lane mute/volume, reconnect after receiver loss, removed-source handling and independent Stop. It also verifies key encryption and invalid-URL rejection. By default it uses x264 at 640×360. Add **--mixed-fps** to verify simultaneous 60, 30 and 15 fps outputs from their RTMP timestamps. Pass **--nvenc** to test six 1920×1080, 30 fps NVENC streams at 8 Mbps each. The development machine used an RTX 3060 Ti. These short synthetic tests verify functionality, not sustained camera performance or GTX 1650 capacity.

With tests enabled, setting **STROUDBOWL_UI_TEST_DIR** to an absolute folder before launching the portable build runs an automated UI smoke test, writes screenshots and a result file, and exits. Run it only with disposable portable configuration: it creates synthetic scenes and changes lane settings. This hook is absent when building without **-Tests**.

Before venue use, run five private/unlisted YouTube broadcasts with the actual cameras for several hours. Confirm audio sync, restart/reconnect behaviour, GPU encoding headroom and the desired frame rate. A GTX 1650 capacity test has not been performed here.

## Implementation

The bundled **plugins/stroud-bowl** module uses libobs views and separate output/encoder objects. It does not require Branch Output or any other third-party plugin. Audio capture is isolated per lane; selecting a mix uses OBS's raw audio mix callback. OBS's ordinary editing interface remains available.

The fork remains under OBS's GPL-2.0-or-later licensing. This is an initial venue-specific implementation, not an upstream OBS release.

