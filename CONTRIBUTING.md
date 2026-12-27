# Contributing

Thanks for wanting to improve the God of War Ragnarök VR Mod. It is open source under the [MIT license](LICENSE): fork it, fix it, publish your own builds. Pull requests and bug reports are welcome.

## Building

You need Windows, **Visual Studio 2022** (or its Build Tools) with the C++ workload, and **CMake 3.20+**.

```
cmake -S source -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
```

Released builds link the official **OpenXR loader** statically (needed for Meta's runtime over Link):
`vcpkg install openxr-loader:x64-windows-static` into `C:\vcpkg` (or point `CMAKE_PREFIX_PATH` at your vcpkg
`installed\x64-windows-static`). Without it the build still works and loads the VR runtime directly.

This produces `build\Release\xinput1_4.dll`. To try it, copy it next to `GoWR.exe` and start the game. On its first
start it writes the default `gowrvr.ini` (`files\gowrvr.ini`, built into the DLL).

There are no other dependencies: the OpenXR declarations are hand-written (`source/src/vr/xr_min.h`).

## How the mod works

- **Loading.** The mod is an `xinput1_4.dll` **proxy**: GoWR.exe imports `XINPUT1_4.dll` (ordinals 2 / 3), Windows finds ours next to the exe first, and our `DllMain` installs the hooks. `src/proxy` forwards everything else to System32; `src/input/vpad_gowr.cpp` implements XInputGetState / SetState itself (the VR controllers as the game's pad).
- **Finding the game's code.** The addresses in the source are only names. At start the mod finds where each one is in the running game from the code itself (`src/core/addr.cpp`): every address has several independent byte signatures (`src/core/addrsigs.inc`), each one that leads to exactly one place votes for it, and the place must be the right kind (a function's start, code, data). An address only one feature needs (`src/core/addropt.inc`) switches that feature off when it cannot be found; if one the VR picture or the first-person body needs is missing, nothing is installed and the game runs as it is. Every hook also checks the instructions it replaces (`src/core/detour.cpp`, `src/core/prologue.h`). `gowrvr_logs\gowrvr.log` says what was found (lines starting with `addr:`).
- **Stereo.** The engine's frame-graph "kick" runs **twice per frame**, once per eye, each a complete engine submit (`src/stereo/r1gowr.cpp`), with a per-eye camera written into a copy of the view the RenderView is built from (`src/stereo/rvseam.cpp`). The two eye images are captured (`src/stereo/eyes12.cpp`) and sent to the runtime through **OpenXR** on the game's D3D12 queue (`src/vr`).
- **First person.** Draw time only: the per-object render pose copy (the snapshot the skinning palette is built from) of Kratos gets his head hidden, the body turned, the arms bent onto the controllers and the fingers curled; every object hanging on him is moved by his joints' change (`src/fp/drawbody_gowr.cpp`). The game's own pose, physics and hit volumes are never written. The view, the turning and the plan for the drawing are in `src/fp/fp_gowr.cpp`.

| Folder | What is in it |
|---|---|
| `src/core` | logging, config (`gowrvr.ini`), hooking (detours, import patching), address signatures, matrices |
| `src/frame` | D3D12 / DXGI hooks: device, queue, swapchain, Present; the square VR picture |
| `src/vr` | OpenXR session, swapchains, head and controller tracking, haptics, the VR settings panel |
| `src/stereo` | the per-eye rendering (double kick / AFR, eye cameras, head tracking), per-eye DLSS, depth of field off |
| `src/fp` | first person: view, body, arm IK, fingers, items on the drawn body |
| `src/input` | the virtual pad (XInput and the game's PlayStation pad) and the VR controller mapping / gestures |
| `src/diag` | commands, crash log, probes used while reverse-engineering |

Files in `src` that are not in `CMakeLists.txt` are GoW (2018) sources kept for reference while they are ported.

### Debugging

- **Log.** Everything the mod does goes to `gowrvr_logs\gowrvr.log` next to `GoWR.exe` (the previous run: `gowrvr.prev.log`).
- **Commands.** Write lines into `gowrvr_logs\cmd.txt` while the game runs; they are executed within 0.1 s, e.g. `vr on`, `fp f1`, `fp status`, `afr on`, `turn snap 45`, `set hand_pitch_quest 20`. See the header of `src/diag/cmd_gowr.cpp` for the full list.
- **Crashes** inside the game or the mod are logged with registers and a stack (`CRASH` lines). Release builds keep `xinput1_4.pdb`, so an `XINPUT1_4.dll+0x...` offset maps to a function.

## Guidelines

- **Fail safe.** On anything unexpected (an address not found, guard bytes differ, a call fails), log it and leave the game as it is.
- **Threads.** The game runs its render thread, a main thread and many job threads; hooks are called from all of them. Keep shared state atomic or locked, never hold a lock across code that can fault, and never block the render thread on the game thread.
- **No game files.** Never add the game's files, decompiled game code or data extracted from the game to this repository.
- **Comments.** Explain *why*, and keep the reason for each fix next to the code.

## Making a release

1. Build Release.
2. Copy `xinput1_4.dll` into `files\` and update `files\BUILD.txt`.
3. Test on a clean game folder: `Install VR mod.cmd`, start the game, then `Uninstall VR mod.cmd` (it only moves the
   mod's own files to the Recycle Bin - never an .exe, a folder holding one, or the game folder).
4. The release zip holds this `GOWR_VR_MOD` folder.
