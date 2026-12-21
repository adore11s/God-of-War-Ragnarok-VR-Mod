#pragma once
// The weapons' weight in the motion-controlled hand (stereo/headcam_gowr WeaponWeight, GoW 2018 D-295 / D-297): the drawn hand
// follows its controller through a damped spring - position at kHz, rotation at kRotHz, damping 0.6 (axe_weight_damping). At a
// steady hand speed v the drawn hand trails 2 zeta v / omega behind (omega = 2 pi Hz) and the rotation the same way: the
// trail and the slow turn go as 1 / Hz, the overshoot at a stop stays the same share of the trail (zeta unchanged).
// Pure, shared with tools/bootest (D. the weight). Per weapon gowrvr.ini <axe|blades|spear|bow|boo>_weight_hz / _rot_hz.
namespace gowvr::stereo::weaponweight {

// [kind]: 1 the axe, 2 a Blade, 3 the spear, 4 Atreus' bow, 5 the Blade of Olympus (0 none)
//  - D-297 (2018 owner after D-295: "add a bit more weight to the axe"): the axe 3.8 / 3 Hz (were 5 / 4);
//  - GoWR owner 2026-11-30 14:00 ("add more bit more weight to all weapons"): every spring x 0.8 - the axe 3.0 / 2.4, the
//    Blades 4.4 / 3.7, the spear 3.6 / 2.7, the bow 5.2 / 4.4;
//  - GoWR owner 2026-12-09 (the Blade of Olympus, "dont forget to add some weight to the olympus"): 2.6 / 2.0 - the axe's
//    springs of that day (3.0 / 2.4) x 0.87 / x 0.83;
//  - GoWR owner 2026-12-10 ("make the weight of axe 50% less"): the axe 6.0 / 4.8 Hz (were 3.0 / 2.4) - its trail behind the
//    controller and its slow turn halved (at 2 m/s 0.064 m, was 0.127 m; turning at 180 deg/s 11.3 deg, was 22.5 deg), the
//    same small swing past a stop in proportion. The other weapons unchanged.
constexpr float kHz[6] = {0.f, 6.0f, 4.4f, 3.6f, 5.2f, 2.6f};
constexpr float kRotHz[6] = {0.f, 4.8f, 3.7f, 2.7f, 4.4f, 2.0f};
constexpr float kAxeHzBefore = 3.0f, kAxeRotHzBefore = 2.4f;  // (the 2026-11-30 .. 2026-12-09 axe, for tools/bootest)
constexpr float kDamping = 0.6f;

}  // namespace gowvr::stereo::weaponweight
