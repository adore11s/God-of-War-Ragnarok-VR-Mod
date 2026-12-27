cmake_minimum_required(VERSION 3.20)
project(gowrvr LANGUAGES CXX ASM_MASM)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
  message(FATAL_ERROR "gowrvr must be built for x64 (GoWR.exe is PE32+)")
endif()

execute_process(COMMAND git -C ${CMAKE_SOURCE_DIR} describe --always --dirty
                OUTPUT_VARIABLE GOWVR_GIT OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
if(NOT GOWVR_GIT)
  string(TIMESTAMP GOWVR_GIT "dev-%Y%m%d-%H%M")
endif()

# The release's default gowrvr.ini, built into the DLL: the mod writes it next to GoWR.exe on its first start (GoW 2018
# owner 2026-10-17: no launcher needed). It is files/gowrvr.ini of the release folder (public source: ../files, the
# developer's tree: ../GOWR_VR_MOD/files); none found = an empty default (the mod's built-in values).
set(GOWVR_DEFAULT_INI "")
foreach(p "${CMAKE_CURRENT_SOURCE_DIR}/../files/gowrvr.ini" "${CMAKE_CURRENT_SOURCE_DIR}/../GOWR_VR_MOD/files/gowrvr.ini")
  if(NOT GOWVR_DEFAULT_INI AND EXISTS "${p}")
    set(GOWVR_DEFAULT_INI "${p}")
  endif()
endforeach()
set(GOWVR_INI_TEXT "")
if(GOWVR_DEFAULT_INI)
  file(READ "${GOWVR_DEFAULT_INI}" GOWVR_INI_TEXT)
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${GOWVR_DEFAULT_INI}")
endif()
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/gen/default_ini.inc" "R\"GOWVRINI(${GOWVR_INI_TEXT})GOWVRINI\"
")
# GoW 2018 D-317 / D-317b (v0.3.0): the VR panel's and the welcome windows' font, Montserrat (SIL Open Font License 1.1,
# assets/fonts/OFL.txt), built in as RCDATA 3101 Bold, 3102 SemiBold, 3103 Regular - never a system font
set(GOWVR_FONTS "${CMAKE_CURRENT_SOURCE_DIR}/assets/fonts")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/gen/fonts.rc"
  "3101 RCDATA \"${GOWVR_FONTS}/Montserrat-Bold.ttf\"\n3102 RCDATA \"${GOWVR_FONTS}/Montserrat-SemiBold.ttf\"\n3103 RCDATA \"${GOWVR_FONTS}/Montserrat-Regular.ttf\"\n")

# GoWR port of gowvr (God of War 2018 VR). Modules are added here as their engine anchors are re-derived for GoWR.exe
# (docs/ADDRESS_REGISTRY.md). The 2018 sources that are not yet ported stay in src/ unbuilt.
add_library(gowrvr SHARED
  src/dllmain.cpp
  "${CMAKE_CURRENT_BINARY_DIR}/gen/fonts.rc"
  src/proxy/proxy.cpp
  src/proxy/xinput_stubs.asm
  src/proxy/xinput1_4.def
  src/core/log.cpp
  src/core/target.cpp
  src/core/patch.cpp
  src/core/detour.cpp
  src/core/addr.cpp
  src/core/config.cpp
  src/core/perf.cpp
  src/frame/d3d12_hooks.cpp
  src/frame/d3d12slots.cpp
  src/stereo/hud12.cpp
  src/stereo/foveated12.cpp
  src/diag/cmd_gowr.cpp
  src/vr/xr.cpp
  src/vr/blit12.cpp
  src/stereo/rvseam.cpp
  src/diag/shot12.cpp
  src/stereo/r1gowr.cpp
  src/diag/crash_gowr.cpp
  src/diag/loaddiag.cpp
  src/diag/watch.cpp
  src/stereo/headcam_gowr.cpp
  src/stereo/eyes12.cpp
  src/stereo/postfx_gowr.cpp
  src/stereo/sleyes.cpp
  src/stereo/mvfix12.cpp
  src/stereo/warp12.cpp
  src/stereo/skinprev.cpp
  src/stereo/audio_gowr.cpp
  src/input/vpad_gowr.cpp
  src/input/vrmap_gowr.cpp
  src/input/psvr2tk.cpp
  src/input/hapticsfwd.cpp
  src/fp/combat_gowr.cpp
  src/fp/cheats_gowr.cpp
  src/stereo/framealloc.cpp
  src/fp/fp_gowr.cpp
  src/fp/walls_gowr.cpp
  src/fp/drawbody_gowr.cpp
  src/fp/manual_gowr.cpp
  src/fp/prompts_gowr.cpp
  src/vr/panel_gowr.cpp
  src/vr/welcome_draw.cpp
  src/vr/notice.cpp
  src/frame/rendersize_gowr.cpp
  src/frame/desktopview12.cpp
  src/frame/gputime12.cpp
)
set_target_properties(gowrvr PROPERTIES OUTPUT_NAME "xinput1_4")
target_include_directories(gowrvr PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/gen")  # default_ini.inc
target_compile_definitions(gowrvr PRIVATE GOWVR_VERSION="${GOWVR_GIT}" WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
target_compile_options(gowrvr PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/W4 /permissive- /utf-8>)
target_link_libraries(gowrvr PRIVATE d3d12 dxgi dxguid psapi bcrypt windowscodecs ole32 gdi32 user32 d2d1 dwrite)  # d2d1 dwrite: the welcome windows (GoW 2018 D-318)
# GoW 2018 owner 2026-10-19 (Meta Link: "VR doesn't work at all"): the official OpenXR loader, static (vcpkg
# x64-windows-static, no extra DLL), finds and starts the runtime like every OpenXR game. Without it (a build machine with
# no vcpkg) the runtime is loaded directly, as before.
list(APPEND CMAKE_PREFIX_PATH "C:/vcpkg/installed/x64-windows-static")
find_package(OpenXR CONFIG QUIET)
if(TARGET OpenXR::openxr_loader)
  target_link_libraries(gowrvr PRIVATE OpenXR::openxr_loader)
  target_compile_definitions(gowrvr PRIVATE GOWVR_OPENXR_LOADER=1)
  message(STATUS "gowrvr: official OpenXR loader linked (static)")
else()
  message(STATUS "gowrvr: OpenXR loader not found - the runtime is loaded directly")
endif()
# release builds keep symbols (xinput1_4.pdb, archived per build by tools/install.ps1) so a crash offset in the mod
# maps to a function; /Zi does not change code generation, /OPT:REF /OPT:ICF keep the release linker settings
target_compile_options(gowrvr PRIVATE $<$<AND:$<CONFIG:Release>,$<COMPILE_LANGUAGE:CXX>>:/Zi>)
# /PDBALTPATH: the dll names its symbols file by name only, never by the folder it was built in
target_link_options(gowrvr PRIVATE $<$<CONFIG:Release>:/DEBUG /OPT:REF /OPT:ICF /PDBALTPATH:xinput1_4.pdb>)

# D-187 (2026-12-27, any build of the game): addrtest.exe runs the mod's own address search (src/core/addr.cpp) and hook
# length count (src/core/prologue.h) over GoWR.exe and over altered copies of its code (tools/re/buildsim.py). build
# target addrtest
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tools/addrtest/addrtest.cpp")
  add_executable(addrtest EXCLUDE_FROM_ALL tools/addrtest/addrtest.cpp src/core/addr.cpp)
  target_compile_definitions(addrtest PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
  target_compile_options(addrtest PRIVATE /W4 /utf-8 /O2)
endif()

# GoW 2018 D-328 (v0.3.0): welcome_preview.exe - every welcome window drawn by the mod's own code (src/vr/welcome_draw.cpp
# + the built-in fonts) saved as PNGs in docs/visuals; build target welcome_preview, run build/Release/welcome_preview.exe
add_executable(welcome_preview EXCLUDE_FROM_ALL tools/welcome_preview/welcome_preview.cpp src/vr/welcome_draw.cpp
  src/vr/notice.cpp
  "${CMAKE_CURRENT_BINARY_DIR}/gen/fonts.rc")
target_compile_definitions(welcome_preview PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN
  GOWVR_VISUALS_DIR=L"${CMAKE_CURRENT_SOURCE_DIR}/docs/visuals")
target_compile_options(welcome_preview PRIVATE /utf-8)
target_link_libraries(welcome_preview PRIVATE windowscodecs ole32 d2d1 dwrite)

# playbook 11 (GoW 2018's offline panel render): panel_preview.exe - the VR settings panel drawn by src/vr/panel_gowr.cpp
# itself (game callbacks stubbed) saved as docs/visuals/panel.png / panel_hover.png; build target panel_preview
add_executable(panel_preview EXCLUDE_FROM_ALL tools/panel_preview/panel_preview.cpp src/vr/welcome_draw.cpp
  "${CMAKE_CURRENT_BINARY_DIR}/gen/fonts.rc")
target_compile_definitions(panel_preview PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN
  GOWVR_VISUALS_DIR=L"${CMAKE_CURRENT_SOURCE_DIR}/docs/visuals")
target_compile_options(panel_preview PRIVATE /utf-8)
target_link_libraries(panel_preview PRIVATE windowscodecs ole32 d2d1 dwrite gdi32 user32)
# The offline test tools below (tools/<name>/, the developer tree only - the published source has the two previews
# above, not these): each test target exists only where its folder does
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tools/bladetest/bladetest.cpp")
# GoWR owner 2026-11-28 ("fix blades combat ... test the code offline on visualisations"): bladetest.exe runs the
# first-person Blades rules (src/fp/bladerules.h, the code drawbody_gowr AttachBlades2 runs) on a Blades trace (the
# mod's gowrvr_logs\bladetrace.bin or a synthetic one) and checks them; tools/re/bladeviz_gowr.py draws the result.
# build target bladetest
add_executable(bladetest EXCLUDE_FROM_ALL tools/bladetest/bladetest.cpp)
target_compile_options(bladetest PRIVATE /utf-8)
# GoWR owner 2026-11-28 (Atreus' bow, Longbow-like): archerytest.exe runs src/input/archery.h (vrmap_gowr ArcheryTick's
# rules) on scripted controller paths and checks them; tools/re/bowviz_gowr.py draws them. build target archerytest
add_executable(archerytest EXCLUDE_FROM_ALL tools/archerytest/archerytest.cpp)
target_compile_options(archerytest PRIVATE /utf-8)
# GoWR owner 2026-11-28 late ("the arrow isnt even inside the bow while aiming or the string doesnt get pulled at all"):
# bowtest.exe runs src/fp/bowrules.h (drawbody_gowr's string / limbs / Longbow aim / arrow) driven by archery.h on a
# scripted take - nock - draw - shoot path and checks it; tools/re/bowmodels_gowr.py draws its key frames with the game's
# models. build target bowtest
add_executable(bowtest EXCLUDE_FROM_ALL tools/bowtest/bowtest.cpp)
target_compile_options(bowtest PRIVATE /utf-8)
# GoWR owner 2026-11-29 (the spear: the pennant with motion controls, the aim flip): speartest.exe runs
# src/fp/spearcloth.h + src/fp/speargrip.h (drawbody_gowr's spear pennant and grip rules) on scripted spear motions
# and checks them; tools/re/spearviz_gowr.py draws its key frames. build target speartest
add_executable(speartest EXCLUDE_FROM_ALL tools/speartest/speartest.cpp)
target_compile_options(speartest PRIVATE /utf-8)
# GoWR owner 2026-11-29 ("the right chest keeps getting moved by right arm thats motion controlled"): chesttest.exe runs
# src/fp/chestrules.h (drawbody_gowr's chest pins) on the owner's armour decoded by tools/re/bodyskin_gowr.py. build target
# chesttest
add_executable(chesttest EXCLUDE_FROM_ALL tools/chesttest/chesttest.cpp)
target_compile_options(chesttest PRIVATE /utf-8)
# GoWR owner 2026-12-09 (the ENABLE CHEATS window): cheatstest.exe runs src/fp/cheatrules.h (the meter-setter hook's maths)
# through a model of the game's setter clamp. build target cheatstest
add_executable(cheatstest EXCLUDE_FROM_ALL tools/cheatstest/cheatstest.cpp)
target_compile_options(cheatstest PRIVATE /utf-8)
# GoWR owner 2026-12-09: scenetest.exe runs src/fp/scenerules.h (the Freyr carry, Thor's jump, Atreus' R2 HOLD shots, the
# realm travel, getting up again, the cable cars; Atreus' game aim), src/fp/traverserules.h SpearSwingMove and src/stereo/compasshead.h (the
# compass read from the head) on the decoded move names (tools/scenetest/names.txt, tools/re/scenemoves_gowr.py), the
# owner's logs and head poses. build target scenetest
add_executable(scenetest EXCLUDE_FROM_ALL tools/scenetest/scenetest.cpp)
target_compile_options(scenetest PRIVATE /utf-8)
target_compile_features(scenetest PRIVATE cxx_std_17)
# GoWR owner 2026-12-09 (the Blade of Olympus in first person): bootest.exe runs src/fp/boorules.h, src/input/swingrules.h
# (no R2 with the sword) and drawbody_gowr's grip / reads / hit segment (src/fp/speargrip.h) on the decoded sword
# (tools/re/boomoves_gowr.py -> tools/bootest/names.txt, rig.txt), and the weight's spring; tools/re/booviz_gowr.py draws its
# key frames with the game's model. build target bootest
add_executable(bootest EXCLUDE_FROM_ALL tools/bootest/bootest.cpp)
target_compile_options(bootest PRIVATE /utf-8)
target_compile_features(bootest PRIVATE cxx_std_17)
# GoWR owner 2026-12-10 ("fix rowing and being in boat ... visualisations of the stick paddle in hands"): rowtest.exe runs
# src/fp/paddlerules.h (the paddle in the VR hands, GoW 2018 D-308b..e with the game's own hold, src/fp/paddlegrips.h), the
# stroke point / water line of fp/manual_gowr and the boat's view height / yaw rules of fp/fp_gowr on Kratos' decoded boat
# clips (tools/re/paddle_gowr.py -> tools/rowtest/clips.txt); tools/re/rowviz_gowr.py draws its output with the game's
# paddle. rowtest <tools/rowtest dir> <out dir>; build target rowtest
add_executable(rowtest EXCLUDE_FROM_ALL tools/rowtest/rowtest.cpp)
target_compile_options(rowtest PRIVATE /utf-8)
target_compile_features(rowtest PRIVATE cxx_std_17)
target_compile_definitions(rowtest PRIVATE _CRT_SECURE_NO_WARNINGS)
# GoWR owner 2026-12-10 ("the hud ui is broken when in dlc ... the selecting of of upgrades ui is messed up"): hudcuttest.exe runs
# src/vr/hudcuts.h (the headset HUD's cuts around the DLC's challenge HUDs and choice cards - xr.cpp, hud12's boss box, drawbody
# HudCutNote) on the pieces decoded from r_ui.wad (tools/re/hudcuts_gowr.py -> tools/hudcuttest/pieces.txt).
# hudcuttest <tools/hudcuttest dir> <out dir>; build target hudcuttest
add_executable(hudcuttest EXCLUDE_FROM_ALL tools/hudcuttest/hudcuttest.cpp)
target_compile_options(hudcuttest PRIVATE /utf-8)
target_compile_features(hudcuttest PRIVATE cxx_std_17)
target_compile_definitions(hudcuttest PRIVATE _CRT_SECURE_NO_WARNINGS)
# GoWR owner 2026-12-09 ("the welcome cards showed up late ... not in main menu"): welcometest.exe runs src/vr/welcomerules.h on
# the owner's sessions replayed from their logs. welcometest <owner_20261209_1612.log> <owner_20261209_1743.log> <out prefix>; target welcometest
add_executable(welcometest EXCLUDE_FROM_ALL tools/welcometest/welcometest.cpp)
target_compile_options(welcometest PRIVATE /utf-8)
target_compile_features(welcometest PRIVATE cxx_std_17)
# GoWR owner 2026-11-30: fixtest.exe runs src/frame/gpurules.h, src/input/triggerrules.h, src/fp/traverserules.h and
# src/fp/objnamerules.h (the GPU line, the PS VR2 triggers, the Blades grapple, the object names). build target fixtest
add_executable(fixtest EXCLUDE_FROM_ALL tools/fixtest/fixtest.cpp)
target_compile_options(fixtest PRIVATE /utf-8)
# GoWR owner 2026-11-30 21:38 (the crash at closing): closetest.exe replays the game's close-time swap-chain calls on a
# destroyed window (ResizeBuffers, GetBuffer x3, Present) with and without the resize. build target closetest
add_executable(closetest EXCLUDE_FROM_ALL tools/closetest/closetest.cpp)
target_link_libraries(closetest PRIVATE d3d12 dxgi)
# GoWR owner 2026-11-30 ("make it so that i can spam the bow shooting"): fastshotstest.exe runs src/fp/fastshots.h
# (combat_gowr FastShotsTick's rules: Atreus' shot cadence in his move data) on the decompressed wad_r_atreus00.dcb and
# checks the edits, the cadence before / after and the undo. build target fastshotstest
add_executable(fastshotstest EXCLUDE_FROM_ALL tools/fastshotstest/fastshotstest.cpp)
target_compile_options(fastshotstest PRIVATE /utf-8)
# GoWR owner 2026-11-30 23:00 ("when i get under 80 percent it will shoot"): chargetest.exe runs src/input/archery.h against
# the game's own move data (the decompressed wad_r_atreus00.dcb, walked with the game's branch rules) with and without
# src/fp/chargeexit.h. build target chargetest
add_executable(chargetest EXCLUDE_FROM_ALL tools/chargetest/chargetest.cpp)
target_compile_options(chargetest PRIVATE /utf-8)
# GoWR owner 2026-11-30 23:00 ("the sky image on bow when aiming isnt fixed"): handcarrytest.exe runs src/fp/handcarry.h on
# the game's model sizes (tools/handcarrytest/models.txt) and the aim clip's hand positions. build target handcarrytest
add_executable(handcarrytest EXCLUDE_FROM_ALL tools/handcarrytest/handcarrytest.cpp)
target_compile_options(handcarrytest PRIVATE /utf-8)
# a stand-in OpenXR runtime (90 Hz, no headset) for testing the mod's VR frame loop in the real game: target fakexr
add_library(fakexr SHARED EXCLUDE_FROM_ALL tools/fakexr/fakexr.cpp)
target_compile_options(fakexr PRIVATE /utf-8)
target_link_libraries(fakexr PRIVATE d3d12 dxgi)
# GoWR owner 2026-11-30 23:00 ("make the native rendering actually smooth"): warptest.exe runs the space warp's own shaders and
# matrices (stereo/warpshader.h, stereo/warpmath.h) on this PC's GPU on a scene whose right answer is known. target warptest
add_executable(warptest EXCLUDE_FROM_ALL tools/warptest/warptest.cpp)
target_compile_options(warptest PRIVATE /utf-8)
# GoWR owner 2026-12-01 ("in Native rendering with dlss while walking I can see ghosting on my motion controlled arms"): armghosttest.exe
# runs the arms (the game's model) through stereo/mvfixshader.h and the space warp on this PC's GPU, against the truth; with the game's
# folder as a third argument also through the game's real DLSS. target armghosttest
add_executable(armghosttest EXCLUDE_FROM_ALL tools/armghosttest/armghosttest.cpp)
target_compile_options(armghosttest PRIVATE /utf-8)
target_compile_definitions(armghosttest PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS)
# GoWR owner 2026-12-01 ~13:00 ("just the motion controlled axe has ghosting"): axeghosttest.exe holds and swings the game's Leviathan
# Axe (tools/re/axemesh_gowr.py -> axe.bin) through stereo/mvfixshader.h (the held items' own step), the space warp and the game's real
# DLSS, and runs stereo/prevtable.h (the right eye's previous-pose table). target axeghosttest
add_executable(axeghosttest EXCLUDE_FROM_ALL tools/axeghosttest/axeghosttest.cpp)
target_compile_options(axeghosttest PRIVATE /utf-8)
target_compile_definitions(axeghosttest PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS)
# GoWR owner 2026-11-30 (Atreus' arrow in the hand, his block shield, the forearm cloth): atreustest.exe runs
# src/fp/arrowshow.h, src/fp/atreusshield.h and the arm part of src/fp/chestrules.h on Atreus' and Kratos' rigs
# (tools/re/atreustestdata_gowr.py). build target atreustest
add_executable(atreustest EXCLUDE_FROM_ALL tools/atreustest/atreustest.cpp)
target_compile_options(atreustest PRIVATE /utf-8)
# GoWR 2026-12-07: the R3 finisher table (fp/finisherrules.h, tools/re/finishers_gowr.py) and the chain jump rule -
# [ROOMSCALE 2026-12-09] roomscaletest.exe runs src/fp/roomscalerules.h (the body follows the head + physical crouch,
# Detroit VR's rules) on modelled head poses and the game's leg rigs (reverse_engineering/data_cache/legrigs.txt from
# tools/re/bodyfollow_gowr.py export). roomscaletest <legrigs.txt> <out csv>; build target roomscaletest
add_executable(roomscaletest EXCLUDE_FROM_ALL tools/roomscaletest/roomscaletest.cpp)
target_compile_options(roomscaletest PRIVATE /utf-8)
target_compile_features(roomscaletest PRIVATE cxx_std_17)

# finishertest <gowrvr_logs folder> <out csv>
add_executable(finishertest EXCLUDE_FROM_ALL tools/finishertest/finishertest.cpp)
target_compile_options(finishertest PRIVATE /utf-8)
target_compile_features(finishertest PRIVATE cxx_std_17)
endif()

# GoW 2018 D-330: the owner's local developer tools (git-ignored dev/ folder, never part of the release) - built only
# where the folder exists
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/dev/CMakeLists.txt")
  add_subdirectory(dev)
endif()
