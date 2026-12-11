<p align="center">
  <img src="OctaveBanner.png"/>
</p>

 # Octave-libogc

Octave-libogc is a fork of the [Octave 3D Game Engine](https://github.com/mholtkamp/octave) that focuses exclusively on GameCube's build environment. The GameCube is its only game target; the editor runs on Windows.

> **Why this fork?**
> - Stays on the original **libogc** — upstream Octave now requires libogc2 and a third-party package repository.
> - A stock devkitPro install (`gamecube-dev`) is all you need for the GameCube.
> - No Docker required — everything builds natively on Windows.

[Tutorial Video](https://youtu.be/0CHLn0ie-DY)

[Lua Documentation](Documentation/Lua/README.md)

[Editor Hotkeys](Documentation/Info/Editor.md)

**Check out the Releases page for precompiled standalone builds.**

---

Instructions for building from source below.

## Windows Compiling

1. Download and Install:
   - Visual Studio Community 2022 (with C++ support)
   - Vulkan SDK version 1.3.275.0 (During install select "Shader Toolchain Debug Symbols - 64 bit" and deselect all other options)
   - devkitPPC for GameCube development (or [gekko-toolchain](https://github.com/myuu-151/gekko-toolchain): devkitPro's GameCube toolchain in one zip;
     the builder's **GameCube toolchain** switch picks between them)
   - Instructions for installing the devkitPro toolchains can be found in the devkitPro wiki [here](https://devkitpro.org/wiki/Getting_Started)
2. For GameCube development, install the standard devkitPro libraries (libogc):
   - Open your Start Menu and launch `devkitPro > MSys2`
   - `pacman -S gamecube-dev`
   - Restart computer if you've opened Visual Studio prior to installing to make sure the environment variables are found.
3. **The easy way:** double-click **`Build Octave.bat`**. The builder window checks the tools
   above and builds what the release ships, each part a tick box:
   - ffmpeg and ffprobe, unzipped into `External/ffmpeg/bin` (packaging needs them);
   - the shaders (`Engine/Shaders/GLSL/bin`);
   - the editor, `Octave.exe` at the root, which also packages games;
   - the GameCube engine library (`Engine/Build/GCN/libEngine.a`).

   Visual Studio builds two projects at a time and make two files at a time, at low priority,
   so the machine stays usable. Each step shows how far it is, and nothing opens a window of its
   own. The full log is in `builder.log`. To work in Visual Studio instead, go on from step 4.

   ![The builder](Documentation/Info/builder.png)
4. Build shaders by running compile.bat in `/Engine/Shaders/GLSL`, then open Octave.sln.
5. Switch to the DebugEditor solution configuration.
6. Set the Standalone project as the Startup Project.
7. In the debug settings for Standalone, change the working directory to $(SolutionDir).
8. Build and run Standalone. This is the standalone level editor if you were making a game with Lua script only.

## Packaging

1. Packaging (GameCube only) needs Msys2 so that its shell commands can be executed. This comes packaged along with devkitPro libraries, so if you install the devkitPro libraries, you shouldn't need to worry about this.

## Video (ffmpeg)

Video import and playback need **ffmpeg**: the editor cooks a video into a `VideoClip`
(baseline JPEG frames plus 16-bit PCM audio) with `ffmpeg`, reading its properties with
`ffprobe`.

The release zip ships them in `External/ffmpeg/bin/`. In a source checkout they're in git
zipped, `External/ffmpeg/ffmpeg.zip` and `ffprobe.zip` (each exe is over GitHub's 100 MB a file):
the builder (`Build Octave.bat`) unzips them into `bin/`, or unzip them there yourself. They're an
LGPL build from [BtbN/FFmpeg-Builds](https://github.com/BtbN/FFmpeg-Builds/releases) (`win64-lgpl`).
Alternatively set `OCTAVE_FFMPEG` / `OCTAVE_FFPROBE` to their paths, or have them on your `PATH`.

# Special Thanks

- Octave logo designed by overcookedchips.
