#pragma once
// GoWR owner 2026-11-28 ("lets implement for atreus bow combat: find and look at how Valve's Longbow has done its bow
// implementation ... shooting with bow you need to reach over left shoulder to grab an arrow and then you need to insert
// it into the bow (like bring it near the bow) and then you can manually extend the string by doing the pulling bow
// string gesture with vr controllers it will activate the aiming mode and then letting go of the grip makes it shoot and
// exit the aiming mode"). Atreus' archery as pure logic, shared by input/vrmap_gowr.cpp (the game's pad: L2 = aim, R1 =
// shoot) and the offline tests tools/archerytest / tools/bowtest (the same code on scripted controller paths).
//
// GoWR owner 2026-11-29 (the rules now):
//  "you grab with trigger from left shoulder (not grip cuz thats the shield button) the arrow" - the arrow hand's TRIGGER
//   held is the arrow in the hand (vrmap: the trigger with a 0.55 / 0.35 hysteresis); its grip stays the game's L1;
//  "when you put the arrow neare the bow it makes the position of holding both hands on bow, string not pulled only the
//   arrow innit" - nocked = the arrow on the string at rest, NO aim (the 2026-11-28 rule pressed L2 at the nock: the game's
//   aim animation then showed the string fully drawn at once - "when he starts aiming he already has his string fully
//   pulled");
//  "when i start pulling it moves the string, and only actiavtes the aiming mode once im like 90 pulled" - the string
//   follows the hand (fp/bowrules.h); the game's aim (L2) only from aimAt (90 %) of a full draw, let go again below aimOff
//   (75 %) - the hysteresis keeps a held full draw from flickering;
//  "once i release trigger it will shoot from bow" - letting go of the trigger while aiming = the shot (R1, once the game
//   aims - else R1 would be his bow melee); let go before the aim = no shot, the arrow back in the quiver;
//  "make it so that you can pull the string you know without the arrow but obviously it wont shoot anything or actiavcte
//   aim mode when pulling on it or shooting it" - no arrow in the hand, the bow in his hand: the trigger closed at the
//   string takes the STRING (StringHeld): it follows the pull as a drawn one does, never the game's aim, never R1; let go,
//   it snaps back and twangs (DryReleased, fp/bowrules.h) with a lighter thump - nothing is shot.
//
// GoWR owner 2026-11-30:
//  "the bow starts shaking and there is an offset once i start pulling the string, like just touching the string" - the
//   arrow was nocked / the string taken by the CONTROLLERS' distance (0.28 m): his log has the drawn arrow 0.17 .. 0.39 m
//   from the drawn string then. Now by the drawn hand and the drawn string (In.visualNock / visualString of the last hero
//   copy): the arrow's nock within nockNear of the string's, or the hand within stringNear of the string. The controllers'
//   distance only while those are not known (offline, the bow not drawn yet);
//  "make it so that i can spam the bow shooting cuz rn i think there is a bit of cooldown between shooting and then again
//   shooting, might be because of the animations or idk" - three waits, all gone: a new arrow only 0.5 s after a shot
//   (Longbow's EnableArrowSpawn) AND only once the last shot's aim was let go again (~350 ms), both on the trigger's press
//   only (his log: shot at 566.793, the trigger at the quiver at 567.240 - 447 ms later - did nothing); and 160 ms of aim
//   before R1. Now the hand and the shot are apart: the next arrow can be taken at once (a press up to takeEarlyMs before
//   the hand got to the quiver counts), the shots wait in a queue, R1 goes as soon as the game is SEEN aiming
//   (In.gameAiming: his anim is BowAim*; his log: 11 ms after L2 every time) and for firePulseMs only - the game looses the
//   arrow when R1 is let go (BowChargeShotEnter -> BowAimShot, kind 8; STATIC). The game's own cadence between two shots
//   (0.4 .. 0.8 s of its moves): fp/fastshots.h.
//
// GoWR owner 2026-11-30 23:00 ("make the atreus bow so that when i pull the string 80 percent or more and dont shoot like keep
// on pulling and then stop pulling like less than 80 percent, then make it so that it will not shoot, cuz rn when i get under
// 80 percent it will shoot because maybe the aiming mode turns off"). His 2248 log: eased off, L2 went up and the game's aim
// ended 164 .. 177 ms later - right behind the R1 the mod let go 150 ms after L2: that R1 was the shot (the game's charge
// moves leave on R1 up into a shot whatever L2 does; none of them had a way out on L2 - fp/chargeexit.h adds the plain aim's
// own). Now:
//  - the aim goes off below 77 % (aimOff; 80 % turns it on - the 3 % between keep a held 80 % from flickering). Eased below
//    it with the trigger held: NO shot. L2 and R1 / R2 go up TOGETHER, in the same pad sample: the game builds its button
//    word once a frame from one sample (FUN_14070d020), the exit (priority 990) beats "R1 up -> a shot" (6 .. 8) there - and
//    an R1 still down would start his hold-R1 attack (FUN_140d98ff0 runs the standing list in the same frame the aim ends:
//    "R1 held, L2 up" 0x38dbf0; tools/chargetest case 7). Both stay up giveUpOffMs before the aim can come on again;
//  - the trigger let go below it = no shot (the state is not Aiming any more), drawn past 80 % again = a new aim, a new
//    charge, a shot as always;
//  - a real release: the trigger opens over 30 .. 120 ms and the hand falls forward meanwhile. From the moment it starts to
//    open (openBy of its travel below its most closed of the last peakMs) the draw of THAT moment decides, for openGraceMs;
//  - the shot's aim (L2) is kept until the game is seen out of the charge (at most shotWaitMs): the exit must not eat a shot
//    in a slow frame;
//  - the exit not in the game's data (In.chargeExit false - another build, bow_charge_exit 0): eased below, both buttons stay
//    DOWN (no shot) until the string is drawn again or the trigger let go.
// Valve's Longbow (SteamVR Unity plugin, InteractionSystem/Longbow/Scripts Longbow.cs + ArrowHand.cs, read 2026-11-28):
// a haptic pulse on both hands every 1 cm of draw (stronger with the draw), random strain ticks every 0.1 .. 0.5 s at a
// full draw, a fading release thump on the bow hand (1500, 800, 500, 300 us, 50 ms apart).
//
// The draw: in the game the DRAWN string's own pull (fp/drawbody_gowr: the string at the arrow hand's nock, the last hero
// copy - In.visualPull), so the 90 % is the 90 % the player sees; offline / before the bow is drawn an estimate from the
// controllers: the arrow hand's distance along the arrow line from the nock height (the nock sits nockHeight 0.11 m above
// the bow grip, across the line: sqrt(d^2 - h^2)) minus the brace 0.175 m (tools/bowtest: a straight-line distance minus a
// constant put the string at 99 % when it said 90 %, and 3 cm drawn when it said "at rest"). maxPull = the string's full
// draw (fp/bowrules.h maxPull 0.44 m: the arrow's tip stays in front of the grip).
#include "../core/vec3.h"
#include <cmath>
#include <cstdint>

namespace gowvr::input::archery {

struct Params {
    float nockDist = 0.28f;      // the arrow hand this near the bow hand = nocked (the controllers; only while the drawn bow's
                                 // own distances are not known)
    float nockNear = 0.15f;      // the drawn arrow's nock this near the drawn string's nock (m) = nocked
    float stringNear = 0.09f;    // ... or the drawn hand this near the drawn string
    float takeNear = 0.14f;      // the bare string: the drawn hand this near it as the trigger closes
    float nockHeight = 0.11f;    // the nock above the bow grip, across the arrow line (fp/bowrules.h nockZ)
    float brace = 0.175f;        // the string's rest in front of the grip (Bow00's brace)
    float minPull = 0.03f;       // drawn this far (m) = "drawing" (the string visibly follows; no aim yet)
    float maxPull = 0.44f;       // a full draw (m) - the string's (fp/bowrules.h)
    // GoWR owner 2026-11-30 12:41 ("make bow aiming mode actiavte 10% less pull you know so its less hard to shoot you dont
    // have to pull the string so much"): 80 % (was the owner's 90 % of 29 Nov). 23:00 ("less than 80 percent ... it will not
    // shoot"): off again below 77 % (was 65 %: between 80 and 65 % an eased string still shot when the trigger went)
    // GoWR owner 2026-12-01 ("make atreus pulling string easier by 20%"): 64 % (20 % less pull than 80 %), off below 61 %
    // (the same 3 % hysteresis)
    float aimAt = 0.64f;         // the game's aim (L2) from this much of a full draw
    float aimOff = 0.61f;        // ... let go again below this (hysteresis)
    float openBy = 0.15f;        // the trigger opened by this much of its travel within peakMs = it is being let go
    double peakMs = 250.0;
    double openGraceMs = 150.0;  // ... the draw does not turn the aim off for this long (the hand falls forward meanwhile)
    float tickStep = 0.01f;      // a draw tick every 1 cm (Longbow)
    float relaxBack = 0.4f;      // "drawing" ends again below minPull x this
    double takeEarlyMs = 250.0;  // the trigger pressed up to this long before the hand was at the quiver / the string
    double aimReadyMs = 35.0;    // the game SEEN aiming this long: R1
    double aimLeadMs = 160.0;    // not known whether it aims: this long after L2 (else R1 is a melee swing)
    double firePulseMs = 60.0;   // the R1 press (the game shoots when it is let go)
    double fireGapMs = 45.0;     // between two R1 presses
    double aimHoldAfterMs = 260; // the aim kept after the shot, then let go (the shot leaves while aiming)
    double rearmMs = 0.0;        // a new arrow after a shot (Longbow EnableArrowSpawn was 0.5 s)
    double releaseMs = 160.0;    // the hand after the release (the thump; a new arrow can be taken meanwhile)
    double dryMs = 380.0;        // a string let go without an arrow: its snap and twang (fp/bowrules.h ReleaseOverMs)
    double bowReadyMaxMs = 800;  // the shot waits for the GAME's bow in his hand at most this long after the aim began
    // GoWR owner 2026-11-30 14:00 ("make it so that the longer you hold the bow pulled it charges up in aiming mode yk, just
    // like the flat game"). STATIC (r_atreus00 move data, tools/re: the decoded branches): R1 pressed while aiming starts
    // BowChargeShotEnter; R1 let go there = BowAimShot (fp/fastshots.h: from its frame 0); R1 HELD to the end of it goes on to
    // BowAimIdleCharged (also BowAimEnter -> BowAimIdleCharged from its frame 7, the condition 0x34), where R1 let go =
    // BowAimChargedShot. The mod tapped R1 for 60 ms at the release, so nothing ever charged. Now R1 is HELD while the string
    // is held drawn at the aim (from the game seen aiming) and let go with the trigger: the longer the hold, the more the game
    // charges. Eased below the aim point without letting go: L2 and R1 up together, no shot (23:00, see above)
    bool charge = true;          // (gowrvr.ini archery_charge 0 = the 60 ms tap at the release, as before)
    double giveUpOffMs = 70.0;   // both buttons up at least this long after a charge given up (3 game frames at 45 Hz)
    double shotWaitMs = 1200.0;  // a shot's L2 kept while the game is still seen in the charge, at most this long
    // GoWR owner 2026-11-30 14:45 ("theres also r2, so make it so that if you hold the grip on left hand before pulling the
    // string 80% it will actiavte the r2 chrage attack, if you dont hold left grip before pulling the string at least 80% it
    // will activate the r1 attack"). STATIC (the same move graph): R2 in the aim -> BowChargeShotEnterRunic, held ->
    // BowAimIdleChargedRunic, let go -> BowAimRunicChargedShot (BowAimEnter's R2 let-go goes straight to the runic shot).
    // (15:00: "i meant hold the grip button", then "or no make it right grip button sorry") The RIGHT controller's GRIP
    // BUTTON (vrmap; PS VR2: R1) held at any moment from the arrow taken until its draw reaches the aim point picks R2 for
    // that arrow (the charge and the shot), else R1 - latched at the aim point, a press only after it changes nothing
    bool runicByGrip = true;     // (gowrvr.ini archery_runic_grip 0 = always R1)
};

enum State : int {
    Idle = 0, ArrowInHand = 1, Nocked = 2, Drawing = 3, Releasing = 4, Aiming = 5,
    StringHeld = 6,   // the string taken WITHOUT an arrow (owner 2026-11-29): it follows the pull - no aim, no shot
    DryReleased = 7   // ... let go: it snaps back and twangs, nothing is shot
};
inline const char* StateName(int s) {
    static const char* k[8] = {"idle", "arrow in hand", "nocked (the string at rest)", "drawing (the string follows, no aim)",
                               "released", "AIMING (drawn past the aim point - the game aims)",
                               "the string held WITHOUT an arrow (no aim, no shot)", "the string let go without an arrow"};
    return s >= 0 && s < 8 ? k[s] : "?";
}
inline bool OnString(int s) { return s == Nocked || s == Drawing || s == Aiming; }
// the string follows the arrow hand (an arrow on it, or the string held without one)
inline bool StringInHand(int s) { return OnString(s) || s == StringHeld; }

struct In {
    double ms = 0;
    bool enabled = false;          // gameplay first person, motion controls, Atreus
    V3 bowPos{}, arrowPos{};       // the bow hand / the arrow hand (the controllers' grips, world)
    bool bowActive = false, arrowActive = false;
    bool arrowHold = false;        // the arrow hand holds an arrow: its TRIGGER held (vrmap: 0.55 on / 0.35 off)
    bool arrowOverLeftShoulder = false;  // the arrow hand behind the head on the left side (the quiver)
    bool bowInHand = false;        // his bow in his hand (the string can be taken without an arrow only then)
    bool gameBowReady = true;      // the GAME's bow in his hand: its aim / shot need it (the VR bow may be out before it -
                                   // the shot (R1) waits for it, up to bowReadyMaxMs after the aim began)
    bool gameAimKnown = false;     // gameAiming is the game's own state (in the game; not offline)
    bool gameAiming = false;       // the game aims his bow now (his anim is BowAim* - or BowChargeShot*: it charges)
    bool gameCharged = false;      // the game's charged aim (its action's move: BowAimIdleCharged*)
    float arrowTrigger = -1.f;     // the arrow hand's trigger, 0 .. 1 (< 0 = not known: a release is seen at arrowHold only)
    bool gameActionKnown = false;  // gameCharge is the game's own (its action's move, fp/combat_gowr ActionTick)
    bool gameCharge = false;       // its action is one of the charge moves (fp/chargeexit.h)
    bool chargeExit = true;        // the exit is in those moves (only asked while gameActionKnown)
    float visualPull = -1.f;       // the drawn string's pull (m, fp/drawbody_gowr's last copy) - < 0 = not known (estimate)
    float visualNock = -1.f;       // the drawn arrow hand's hold -> the drawn string's nock at rest (m) - < 0 = not known
    float visualString = -1.f;     // the drawn arrow hand -> the drawn string at rest (m) - < 0 = not known
    bool runicHold = false;        // the runic button held: the bow hand's TRIGGER since 16:30 (vrmap archery_runic_button) - R2 for this arrow
};
struct Out {
    bool aim = false;              // hold L2
    bool fire = false;             // press R1
    bool aimDirValid = false;
    V3 aimDir{0, 0, 1};            // the arrow's line (world, unit): from the string hand through the bow hand
    float pull = 0.f;              // the string's draw (m behind its rest)
    float draw = 0.f;              // 0 .. 1 of maxPull
    float hapticBow = 0.f, hapticArrow = 0.f;  // a pulse this frame (0 = none), amplitude 0 .. 1
    int state = Idle;
    int pending = 0;               // shots let go that the game has not been given yet
    int event = 0;                 // 0 none, 1 arrow taken, 2 arrow put back, 3 nocked, 4 drawing, 5 shot, 6 let go before
                                   // the aim (no shot), 7 relaxed to the rest, 8 cancelled (disabled), 9 aim on (drawn to
                                   // aimAt), 10 aim off (eased below aimOff), 11 the string taken without an arrow, 12 the
                                   // string let go without an arrow (snaps back, nothing shot), 13 charging (R1 held while
                                   // aiming), 14 charged (the game's charged aim seen), 15 the charge given up (eased
                                   // below the aim point: L2 and R1 let go together - no shot), 16 ... the exit is not in
                                   // the game's data: both buttons stay down while eased
    bool charging = false;         // R1 held for the charge
    bool runic = false;            // fire = R2 (the runic charge / shot), else R1
};
struct St {
    int s = Idle;
    bool prevHold = false;
    double pressAt = -1e9;         // the arrow hand's trigger closed
    float lastTick = 0.f;
    float releasePull = 0.f;       // the draw (m) when the arrow was let go (the string's twang, fp/bowrules.h)
    double releasedAt = 0, lastShot = -1e9, nextStrain = 0;
    V3 lastDir{0, 0, 1};
    uint32_t rnd = 12345u;
    // the shots, apart from the hand: the game's L2 / R1
    int pending = 0;
    bool l2 = false;
    double l2At = 0, seenAt = -1, readyAt = -1;  // L2 went on / the game first seen aiming since / its bow seen in his hand
    double fireAt = -1e9, fireEnd = -1e9, nextFire = -1e9, holdUntil = -1e9;
    // the charge (GoWR 2026-11-30 14:00): R1 held while aiming, since chargeAt; the charged aim seen; a charge given up: L2
    // and R1 both up until offUntil; without the exit in the game's data both held while eased (heldEased); a shot's L2 kept
    // until shotWaitUntil while the game is still in the charge
    bool charging = false, chargedSeen = false, heldEased = false;
    double chargeAt = -1e9, offUntil = -1e9, shotWaitUntil = -1e9, nextChargeTick = 0;
    // the trigger being let go (23:00): its most closed of the last peakMs, opening since openAt
    float peak = 0.f, openPeak = 0.f;
    double peakAt = -1e9, openAt = -1e9;
    bool opening = false;
    bool runic = false;            // (14:45) the button down now: R2 - the grip held before the draw reached the aim point
    bool runicNext = false;        // ... the latest arrow's choice, taken when its button goes down
    bool runicSeen = false;        // (15:00) the grip button held at any moment since this arrow was taken, before the aim
};

inline float Rand01(St& st) {
    st.rnd = st.rnd * 1664525u + 1013904223u;
    return (float)((st.rnd >> 8) & 0xffff) / 65535.f;
}
// the string's draw (m) estimated from the controllers' distance d (the hand along the arrow line from the nock height,
// minus the brace)
inline float PullOf(const Params& p, float d) {
    const float along = sqrtf(fmaxf(d * d - p.nockHeight * p.nockHeight, 0.f));
    return fminf(fmaxf(along - p.brace, 0.f), p.maxPull + 0.2f);
}
// ... the drawn string's own pull when it is known (in the game), else that estimate
inline float PullNow(const Params& p, const In& in, float d) { return in.visualPull >= 0.f ? in.visualPull : PullOf(p, d); }
// the arrow hand at the string (with an arrow: its nock at the string's)
inline bool AtString(const Params& p, const In& in, float d, bool arrow) {
    if (in.visualNock < 0.f || in.visualString < 0.f) return d < p.nockDist;
    if (!arrow) return in.visualString < p.takeNear;
    return in.visualString < p.stringNear || in.visualNock < p.nockNear;
}

inline void Step(St& st, const In& in, const Params& p, Out* o) {
    *o = Out{};
    if (in.arrowHold && !st.prevHold) st.pressAt = in.ms;
    st.prevHold = in.arrowHold;
    const bool pressed = in.arrowHold && in.ms - st.pressAt <= p.takeEarlyMs;
    if (in.arrowTrigger >= 0.f) {
        if (in.arrowTrigger >= st.peak || in.ms - st.peakAt > p.peakMs) { st.peak = in.arrowTrigger; st.peakAt = in.ms; }
        if (st.opening && (in.arrowTrigger > st.openPeak - 0.5f * p.openBy || in.ms - st.openAt > p.openGraceMs)) {
            st.opening = false;  // (closed again, or only half let go: the draw decides again)
            st.peak = in.arrowTrigger;
            st.peakAt = in.ms;
        } else if (!st.opening && in.arrowHold && st.peak - in.arrowTrigger > p.openBy) {
            st.opening = true;
            st.openAt = in.ms;
            st.openPeak = st.peak;
        }
        if (!in.arrowHold) st.opening = false;
    }
    if (!in.enabled || !in.bowActive || !in.arrowActive) {
        if (st.s != Idle && st.s != Releasing && st.s != DryReleased) o->event = 8;
        if (st.s != Releasing && st.s != DryReleased) st.s = Idle;
        if (!in.enabled) { st.pending = 0; st.holdUntil = st.fireEnd = st.shotWaitUntil = -1e9; st.charging = st.heldEased = false; }
    }
    const float d = Len(in.arrowPos - in.bowPos);
    // the release's thump on the bow hand (Longbow: 0.9 / 0.6 / 0.4 / 0.25, 50 ms apart; a dry one lighter, by the draw)
    if (st.s == Releasing || st.s == DryReleased || in.ms - st.releasedAt < 200.0) {
        const double since = in.ms - st.releasedAt;
        static const float kShot[4] = {0.9f, 0.6f, 0.4f, 0.25f}, kDry[4] = {0.f, 0.35f, 0.2f, 0.f};
        const float k = st.s == DryReleased ? 0.3f + 0.7f * fminf(st.releasePull / p.maxPull, 1.f) : 1.f;
        const float* a = st.s == DryReleased ? kDry : kShot;
        if (st.s != Idle)
            for (int i = 0; i < 4; ++i)
                if (since >= 50.0 * i && since < 50.0 * i + 12.0) o->hapticBow = a[i] * k;
    }
    if (st.s == Releasing && in.ms - st.releasedAt >= p.releaseMs) st.s = Idle;
    if (st.s == DryReleased && in.ms - st.releasedAt >= p.dryMs) st.s = Idle;
    if (st.s != ArrowInHand && !OnString(st.s)) st.runicSeen = false;  // (no arrow in the hand: no choice yet)
    switch (st.s) {
    case Idle:
    case Releasing:     // (a new arrow right after the shot: nothing of the last one is waited for)
    case DryReleased:
        if (in.enabled && pressed && in.arrowOverLeftShoulder && in.ms - st.lastShot >= p.rearmMs) {
            st.s = ArrowInHand;
            st.pressAt = -1e9;
            st.runicSeen = in.runicHold;  // (a new arrow: its own choice)
            o->event = 1;
            o->hapticArrow = 0.5f;
        } else if (in.enabled && pressed && in.bowInHand && AtString(p, in, d, false)) {
            // no arrow: the string itself (owner 2026-11-29: "you can pull the string you know without the arrow")
            st.s = StringHeld;
            st.pressAt = -1e9;
            st.lastTick = 0.f;
            o->event = 11;
            o->hapticArrow = 0.45f;
            o->hapticBow = 0.2f;
        }
        break;
    case StringHeld: {
        const float pull = PullNow(p, in, d);
        o->pull = pull;
        o->draw = fminf(pull / p.maxPull, 1.f);
        if (!in.arrowHold || !in.bowInHand) {  // let go: it snaps back and twangs - no aim, no shot
            st.releasePull = pull;
            st.releasedAt = in.ms;
            st.s = DryReleased;
            o->event = 12;
            o->hapticBow = 0.25f + 0.45f * o->draw;
            break;
        }
        if (fabsf(pull - st.lastTick) >= p.tickStep) {  // Longbow's ticks, as a drawn arrow
            o->hapticBow = o->hapticArrow = 0.12f + 0.38f * o->draw;
            st.lastTick = pull;
        }
        if (pull >= p.maxPull && in.ms >= st.nextStrain) {
            o->hapticBow = o->hapticArrow = 0.4f;
            st.nextStrain = in.ms + 100.0 + 400.0 * Rand01(st);
        }
        break;
    }
    case ArrowInHand:
        if (in.runicHold) st.runicSeen = true;
        if (!in.arrowHold) {
            st.s = Idle;
            o->event = 2;
        } else if (AtString(p, in, d, true)) {
            // on the string at rest - no aim (owner 2026-11-29: "string not pulled only the arrow innit")
            st.s = Nocked;
            st.lastTick = 0.f;
            o->event = 3;
            o->hapticArrow = 0.6f;
            o->hapticBow = 0.3f;
            st.lastDir = Norm(in.bowPos - in.arrowPos, st.lastDir);
        }
        break;
    case Nocked:
    case Drawing:
    case Aiming: {
        if (in.runicHold && st.s != Aiming) st.runicSeen = true;  // (before the aim point only)
        const float pull = PullNow(p, in, d);
        o->pull = pull;
        o->draw = fminf(pull / p.maxPull, 1.f);
        const V3 dir = Norm(in.bowPos - in.arrowPos, st.lastDir);
        st.lastDir = dir;
        if (!in.arrowHold) {  // the trigger let go
            st.releasePull = pull;
            st.releasedAt = in.ms;
            if (st.s == Aiming) {
                st.s = Releasing;
                st.lastShot = in.ms;
                if (st.charging) {
                    // (R1 held for the charge: letting it go now IS the shot - the game's let-go branch; held at least
                    // firePulseMs so the game has seen the press, the aim kept aimHoldAfterMs after it)
                    st.charging = false;
                    st.fireEnd = st.chargeAt + p.firePulseMs;
                    st.nextFire = fmax(st.fireEnd, in.ms) + p.fireGapMs;
                    st.holdUntil = fmax(st.fireEnd, in.ms) + p.aimHoldAfterMs;
                    st.shotWaitUntil = fmax(st.fireEnd, in.ms) + p.shotWaitMs;
                } else if (st.pending < 3) {
                    ++st.pending;
                }
                o->event = 5;
                o->aimDirValid = true;
                o->aimDir = dir;
            } else {
                st.s = Idle;  // (not drawn to the aim: no shot - the arrow back in the quiver)
                o->event = 6;
            }
            break;
        }
        if (st.s == Nocked && pull > p.minPull) {
            st.s = Drawing;
            o->event = 4;
        } else if (st.s == Drawing && pull < p.minPull * p.relaxBack) {
            st.s = Nocked;
            o->event = 7;
        }
        if (st.s == Drawing && o->draw >= p.aimAt) {
            st.s = Aiming;
            o->event = 9;
            o->hapticBow = o->hapticArrow = 0.7f;  // (the aim point reached: a firmer click on both hands)
            // (GoWR 2026-11-30 14:45 / 15:00: R2 for this arrow if the grip button was held since it was taken - taken
            // when its button goes down, so a shot of the other kind still going out keeps its own)
            st.runicNext = p.runicByGrip && (st.runicSeen || in.runicHold);
        } else if (st.s == Aiming && o->draw < p.aimOff && !st.opening) {
            st.s = Drawing;  // (the trigger not being let go: eased - no shot)
            o->event = 10;
        }
        // Longbow's ticks: every tickStep of draw change, on both hands, stronger with the draw; strain at full draw
        if (o->event == 0 && fabsf(pull - st.lastTick) >= p.tickStep) {
            const float a = 0.12f + 0.38f * o->draw;
            o->hapticBow = o->hapticArrow = a;
            st.lastTick = pull;
        }
        if (pull >= p.maxPull && in.ms >= st.nextStrain) {
            o->hapticBow = o->hapticArrow = 0.4f;
            st.nextStrain = in.ms + 100.0 + 400.0 * Rand01(st);
        }
        if (st.s == Aiming) {
            o->aimDirValid = true;
            o->aimDir = dir;
        }
        break;
    }
    }
    // the charge given up: the state left the aim without letting go (eased below the aim point, a controller lost) - L2 and
    // R1 / R2 up together (23:00: the game's exit takes it, no shot); the exit not there: both stay down while eased
    if (st.charging && st.s != Aiming) {
        if (in.enabled && in.gameActionKnown && !in.chargeExit && OnString(st.s)) {
            if (!st.heldEased) o->event = 16;
            st.heldEased = true;
        } else {
            st.charging = st.heldEased = false;
            st.offUntil = in.ms + p.giveUpOffMs;
            st.holdUntil = st.fireEnd = st.shotWaitUntil = -1e9;
            if (o->event == 0 || o->event == 10) o->event = 15;
        }
    } else {
        st.heldEased = false;
    }
    // the game's pad: its aim (L2) while drawn past the aim point (owner: "only actiavtes the aiming mode once im like 90
    // pulled"), while a shot waits for it or is being pressed, and aimHoldAfterMs after it; R1 per shot, one at a time
    const bool firing = in.ms < st.fireEnd;
    const bool off = in.ms < st.offUntil;  // (a charge just given up: the game must see both buttons up)
    const bool shotWait = in.ms < st.shotWaitUntil && in.gameActionKnown && in.gameCharge;  // (its shot not left yet)
    const bool want = in.enabled && !off && (st.s == Aiming || st.heldEased || st.pending > 0 || firing || in.ms < st.holdUntil || shotWait);
    if (want && !st.l2) {
        st.l2At = in.ms;
        st.seenAt = st.readyAt = -1;
    }
    st.l2 = want;
    if (!want) st.seenAt = st.readyAt = -1;
    if (st.l2) {
        if (st.readyAt < 0 && in.gameBowReady) st.readyAt = in.ms;
        if (!in.gameAimKnown || !in.gameAiming) st.seenAt = -1;
        else if (st.seenAt < 0) st.seenAt = in.ms;
    }
    if (st.pending > 0 && !firing && in.ms >= st.nextFire && st.l2) {
        // the game seen aiming; not known: aimLeadMs of L2 with its bow in his hand (the VR bow may have been out before
        // it); neither: bowReadyMaxMs at most
        const bool seen = st.seenAt >= 0 && in.ms - st.seenAt >= p.aimReadyMs;
        const bool lead = !in.gameAimKnown && st.readyAt >= 0 && in.ms - fmax(st.l2At, st.readyAt) >= p.aimLeadMs;
        if (seen || lead || in.ms - st.l2At >= p.bowReadyMaxMs) {
            --st.pending;
            st.runic = st.runicNext;
            st.fireAt = in.ms;
            st.fireEnd = in.ms + p.firePulseMs;
            st.nextFire = st.fireEnd + p.fireGapMs;
            st.holdUntil = st.fireEnd + p.aimHoldAfterMs;
            st.shotWaitUntil = st.fireEnd + p.shotWaitMs;
        }
    }
    // the charge (GoWR 2026-11-30 14:00): the string held at the aim and the game seen aiming (as the shot's R1 waits for) -
    // R1 down and held until the trigger is let go (the shot) or the aim is given up
    if (p.charge && in.enabled && st.s == Aiming && !st.charging && !off && !st.opening && st.l2 && st.pending == 0 && !firing &&
        in.ms >= st.nextFire) {
        const bool seen = st.seenAt >= 0 && in.ms - st.seenAt >= p.aimReadyMs;
        const bool lead = !in.gameAimKnown && st.readyAt >= 0 && in.ms - fmax(st.l2At, st.readyAt) >= p.aimLeadMs;
        if (seen || lead) {
            st.charging = true;
            st.runic = st.runicNext;
            st.chargedSeen = false;
            st.chargeAt = in.ms;
            st.nextChargeTick = in.ms + 150.0;
            if (o->event == 0) o->event = 13;
        }
    }
    // ... felt: a light tick every 150 ms while it charges (stronger with the time held), a firm click once the game's charged
    // aim is seen
    if (st.charging) {
        if (in.gameCharged && !st.chargedSeen) {
            st.chargedSeen = true;
            o->hapticBow = o->hapticArrow = 0.8f;
            if (o->event == 0) o->event = 14;
        } else if (!st.chargedSeen && in.ms >= st.nextChargeTick) {
            const float k = fminf((float)((in.ms - st.chargeAt) / 1500.0), 1.f);
            o->hapticBow = fmaxf(o->hapticBow, 0.15f + 0.25f * k);
            o->hapticArrow = fmaxf(o->hapticArrow, 0.15f + 0.25f * k);
            st.nextChargeTick = in.ms + 150.0;
        }
    }
    o->fire = !off && (in.ms < st.fireEnd || st.charging);
    o->runic = st.runic;
    o->charging = st.charging;
    o->aim = st.l2;
    o->pending = st.pending;
    o->state = st.s;
}

}  // namespace gowvr::input::archery
