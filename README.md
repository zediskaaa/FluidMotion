# FluidMotion

A Windows desktop application that turns ordinary video into smooth slow motion. It uses classical motion estimation and runs entirely on your own computer: no AI models, no cloud services, no account.

## Install

Run `FluidMotion-1.5.3-setup.exe`. It installs for the current user without administrator rights and needs no other software. `FluidMotion-1.5.3-portable.zip` contains the same files; unpack it anywhere and start `FluidMotion.exe`.

Requires 64-bit Windows 10 (1809) or later. 8 GB of memory is enough for 1080p, 16 GB is recommended for 4K.

Neither the installer nor the program is code-signed, so Windows SmartScreen may ask for confirmation on first run.

### Android

Copy `FluidMotion-Android-1.0.0.apk` to the phone, open it there and allow the installation. It needs Android 10 or later and a 64-bit ARM phone. It is the same engine with a touch interface: speed, trim, keyframes with graph and presets, *Wipe*, *Customize* and exporting several videos. Videos can also be opened with *Share* from the gallery. Exports go on in the background and are saved in `Movies/FluidMotion`.

## Use

1. Drop a video on the window, or press Ctrl+O.
2. Set the speed with the 1×, 0.5×, 0.25× and 0.1× buttons or the slider, from 0.05× to 1.00×. The preview renders with the same engine as the export.
3. Drag the purple handles on the timeline to trim.
4. Press **Export**.

**Auto and Customize.** *Auto* picks the rest for each video with fixed rules: optical flow, 60 fps (the source rate if nothing is slowed down), source size, and H.264, or HEVC for 10-bit video. *Customize* shows every setting. *Reset* returns to Auto at 0.25× and keeps trim, audio and output folder. A note appears when a speed leaves fewer than two real frames per second.

Drop several files at once, or press **Batch**, to queue them all with the current settings. In Auto each video gets its own.

**Keyframes.** Slow down one moment and leave the rest at normal speed:

1. Put the playhead where slow motion should start and press **◆+** beside the volume button, or K.
2. Do the same where it should end.
3. Choose the speed.

Only the part between the two keyframes changes. Add as many pairs as you like. What you change is always the part with the playhead; it is outlined under the timeline.

- The graph shows that part. Drag its line up or down for the speed, and its yellow handles sideways to make the change more gradual or sudden. The buttons below it are ready-made shapes; on a part that is still at 1× they also slow it down to 0.25×.
- The arrows beside Play jump from keyframe to keyframe, and to the start and end. The Left and Right keys still step single frames.
- Drag a keyframe to move it, or a slow part to move it whole. ◆+ turns into ◆− on a keyframe and removes it. Delete also removes a whole slow part.
- **Add slow part** (S) does all three steps at the playhead. **Presets** replace everything with a ready-made pattern.
- Ctrl+Z and Ctrl+Y undo and redo.

1× is the fastest speed; video is not sped up. In a batch, the keyframes are stretched to the length of each video.

**Comparing.** *Wipe* puts the original and the processed picture on either side of a line you can drag. *Side by side* shows both in full. The original side holds each source frame, which is what slow motion looks like without interpolation.

| Key | Action |
| --- | --- |
| Space | Play or pause |
| Left / Right | Previous or next output frame |
| Shift+Left / Shift+Right | Back or forward one second |
| Home / End | Start or end of the trimmed range |
| I / O | Trim start or end at the playhead |
| M | Mute the preview |
| K | Add or remove a keyframe at the playhead |
| Shift+K / Ctrl+K | Previous or next keyframe |
| S | Add a slow part at the playhead |
| Delete | Remove the keyframe or slow part at the playhead |
| Ctrl+Z / Ctrl+Y | Undo or redo changes to the speed curve |
| Ctrl+E | Export |
| Wheel, Shift+wheel | Zoom or pan the timeline |

### Interpolation methods

| Method | How it works | Best for |
| --- | --- | --- |
| Optical flow | Dense inverse search (DIS) flow for every pixel, in both directions | Most footage |
| Motion compensated | Hierarchical block matching with sub-pixel refinement | Pans and rigid motion |
| Frame blending | Crossfade between neighbouring frames | Speed, or a soft look |
| Frame repetition | Holds each source frame | Exact frames, no synthesis |

*Fast*, *Balanced* and *High* set the resolution at which motion is measured (360, 540 or 1080 lines). The picture itself is always warped at full output resolution.

## Build from source

Development targets Visual Studio Code on Windows 10 or 11 with MSVC, CMake, Ninja and vcpkg. In PowerShell, from the project folder:

```powershell
scripts\setup.ps1 -CheckOnly   # report what is missing, with install commands
scripts\setup.ps1              # install the tools and compile Qt, FFmpeg and OpenCV
scripts\build.ps1 -Test        # build and run the engine tests
scripts\package.ps1            # create dist\FluidMotion, the portable zip and the installer
```

If script execution is disabled, prefix a command with `powershell -ExecutionPolicy Bypass -File`.

`setup.ps1` installs Visual Studio 2022 Build Tools (Windows asks for elevation), Inno Setup 6, and vcpkg in `C:\vcpkg`. Set `VCPKG_ROOT` to use another clone, but keep the path short, because Qt's build tree exceeds the Windows path limit under long folders. Library versions are pinned by `builtin-baseline` in `vcpkg.json`. The first run downloads about 1 GB and compiles for a while; later builds reuse the result.

In VS Code, install the recommended extensions. Ctrl+Shift+B builds, F5 debugs, and *Tasks: Run Task* lists the rest. The debug build is unoptimised with full symbols but links the release libraries, which halves the dependency build time.

### Android app

Needs the setup above for vcpkg, a JDK 21, and the Android SDK with NDK 28.2.13676358 and CMake 3.31.6.

```powershell
scripts\android-deps.ps1 -Abi arm64      # compile FFmpeg and OpenCV for phones; add x64 for the emulator
cd android
.\gradlew :app:assembleRelease          # app\build\outputs\apk\release\app-release.apk
.\gradlew :app:connectedDebugAndroidTest -Pemulator   # render on a device and measure how even the motion is
```

A release build is signed with the key that `android\signing.properties` names (`file`, `storePassword`, `alias`, `keyPassword`), otherwise with the debug key of the PC. Android only installs an update that has the same key as the version before.

### Layout

| Path | Contents |
| --- | --- |
| `src/core` | Engine: decoding, motion estimation, interpolation, audio, encoding |
| `src/app` | Qt interface |
| `android` | Android app: Kotlin interface in `app`, connection to the engine in `native` |
| `src/cli` | `fluidmotion-cli`, the same engine for scripts (`--help` lists the options) |
| `tests` | Engine tests and a test that drives the real window |
| `scripts`, `installer` | Setup, build and packaging |
| `overlay-ports` | x265 built with 8-bit and 10-bit support |

### How a frame is made

1. `VideoReader` decodes on the GPU (D3D11VA) or CPU into planar YUV at 8 or 10 bits. Working in YUV avoids colour conversion losses.
2. `TimeMap` converts each output time to a source time. `SpeedCurve` holds the keyframes and turns them into ramps that lie inside the slower of two neighbouring parts. Each ramp is a cubic Bézier on a logarithmic speed axis, cut into short pieces of linear speed, whose integral and inverse are exact, so nothing drifts. Source frames are located by their real timestamps, so variable-frame-rate video works.
3. `FrameFeed` prepares the source for slow motion. It drops repeated frames (24 fps film in a 30 fps file repeats every fifth) and spreads the rest evenly, because each repeat would become a visible stop. Around a cut it stretches the neighbouring frames instead of freezing the last one. Timestamps move by less than two source frames and never accumulate. Real pauses and *Frame repetition* are left untouched.
4. `sceneCutScore` combines a histogram difference with the part of the change that motion cannot explain. Frames are never interpolated across a cut.
5. `analysePair` estimates motion in both directions and marks pixels whose forward and backward vectors disagree as hidden. It also marks regions that motion cannot explain, such as flares and explosions. Those are dissolved instead of warped.
6. `interpolate` projects both motion fields to the wanted moment, fills the gaps, and warps both frames there. Areas visible in only one frame are taken from that frame. Where the two still disagree, artifact reduction favours the more reliable one instead of showing a double image, and it pins detail that stays in place, such as captions.
7. `AudioStretcher` reads audio through the same `TimeMap`, so sound follows the picture through speed curves.

`RenderPipeline` spreads this work over all cores and limits the frames in flight by memory. `Encoder` writes to a temporary name that becomes the final file only when the export succeeds. The result is then measured with ffprobe and compared with what was requested. When the computer is too busy for a 60 fps preview, the preview lowers its own frame rate; exports are not affected.

## Measured

On a Ryzen 5 5600G with its integrated graphics, optical flow at *Balanced*, 0.25x to 60 fps, including decoding and H.264 encoding: about 51 fps at 1080p and 23 fps at 4K 10-bit, with a 4K peak of about 1.8 GB of memory. On synthetic footage with known in-between frames, optical flow reached 52.0 dB PSNR, block matching 51.7 dB, blending 37.9 dB and repetition 33.6 dB. *Optical flow on the GPU* was slightly slower than the CPU on this integrated chip, so it is off by default.

## Limits

- Interpolation cannot invent what neither frame shows. Very fast, blurred or crossing motion can still show artifacts; a lower *Artifact reduction* or *Frame blending* is sometimes the better choice.
- Interlaced video is not deinterlaced. FluidMotion marks such files in the title bar.
- Audio with more than two channels is mixed down to stereo.
- At very low speeds a sound can start slightly before its picture, by up to 12 ms of source time (about 0.25 s at 0.05x), because pitch-preserving stretching works on short overlapping pieces. *Lower pitch* is exact.
- 10-bit HEVC on AMD graphics needs driver 23.30 or later. FluidMotion uses the CPU encoder otherwise.
- HDR video keeps its 10-bit data and colour tags only in HEVC and ProRes. The preview is not tone-mapped.
- The Android app writes MP4 with H.264 or HEVC only. 10-bit video is encoded by the app itself, which is slower than the encoder of the phone. It was tested in the Android 14 emulator, not yet on a phone.

## Licences

FluidMotion is licensed under GPL-3.0-or-later, see [LICENSE](LICENSE).

FFmpeg is built with x264 and x265, which are under the GPL. Qt is used under the LGPL and OpenCV under Apache 2.0, which is compatible with version 3 of the GPL. The installed `licenses` folder holds the text for every component. H.264 and HEVC may need patent licences for commercial distribution in some countries.
