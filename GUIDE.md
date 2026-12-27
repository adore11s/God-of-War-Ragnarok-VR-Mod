# God of War Ragnarök VR Mod — Guide

Everything beyond the basics in the [README](README.md).

- [What the mod does](#what-the-mod-does)
- [Game settings](#game-settings)
- [Controls](#controls)
- [VR settings panel](#vr-settings-panel)
- [Settings file (gowrvr.ini)](#settings-file-gowrvrini)
- [PS VR2: adaptive triggers and haptics](#ps-vr2-adaptive-triggers-and-haptics)
- [What the mod changes on your PC](#what-the-mod-changes-on-your-pc)
- [Troubleshooting](#troubleshooting)

---

## What the mod does

- **Real stereo 3D.** Every frame is drawn twice, once per eye, with full head tracking (turning and leaning). Or, with **AFR** (`afr_rendering=1` in `gowrvr.ini`), one eye per frame, the eyes taking turns.
- **A separate picture per eye.** DLSS keeps its own history and camera motion for each eye.
- **No depth-of-field blur** while VR is on, so nothing blurs where you look.
- **Menus, videos and loading screens** show on a big screen floating in front of you, with the VR settings panel next to it while the pause menu is open.
- **First person (gameplay and cutscenes).**
  - The view sits at Kratos' eyes; his head is hidden in the drawing only (the game, its lights and its effects keep it).
  - The drawn body turns to where you look, about his eyes, so his head always stays under your view.
  - The arms follow your controllers, his fingers your finger sensing / grips / triggers, and whatever the game puts in his hands (axe, Blades, shield) follows the drawn hand.
  - Everything hanging on Kratos (the axe on his back, Mimir, the talisman) stays on the turned body.
  - The same for Atreus while you play him (his bow, arrows and Mask by hand); while he is the bear or the wolf the game's own camera is used.
  - The body stays under your head when you lean or step in your room, and crouches when you crouch (`body_follows_head` / `physical_crouch`).
- **Xbox or PlayStation button icons.** In PlayStation mode the game sees a PlayStation controller (handy with PSVR2 Sense controllers). No extra drivers are needed.
- **Rumble.** The game's controller vibration plays on your VR controllers, in both modes.

---

## Game settings

`Install VR mod.cmd` sets these in the game's `settings.ini` (and asks whether you use DLSS); if it could not, it lists what to set yourself in the game's graphics settings. The uninstaller puts your old values back.

| Setting | Set to | Why |
|---|---|---|
| Display mode | Windowed | Needed for the square VR picture and the small window |
| VSync | Off | The headset sets the pace; VSync to your monitor holds VR back |
| Frame rate limit | Off | A cap below the headset's refresh rate makes VR judder |
| Frame generation | Off | Generated frames are not drawn for each eye |
| Dynamic resolution | Off | The picture size is set for the headset |
| Upscaler | DLSS Performance (NVIDIA cards) or TAA | Your choice in the installer; VR draws a picture per eye, Performance keeps the frame rate up |
| Graphics preset | Low (all nine quality settings Low) | VR draws the game twice, at the headset's rate - raise them in the game if you have headroom |

Set these two yourself once in the game (they are not in the settings file): **Motion blur 0**, **HDR off**.

**The VR picture size** - the square picture the game draws for each eye while VR runs, whatever your monitor's resolution - is set in the **VR settings panel** or as `render_size` in `gowrvr.ini`. By default it is **Auto**: the size your headset asks for (SteamVR: its resolution setting; Virtual Desktop: its VR Graphics Quality). Pick a fixed size instead if the game runs too slowly. While it runs, the game's window on your monitor is a smaller HD window, 1280 x 720 (`desktop_window`); the headset still gets the full picture. You can resize that window by dragging its edges or corners, or maximize it: it always stays 16:9, the 3D view fills it with no black bars (the headset still shows more above and below), it shows the left eye steadily with the HUD, and the mod remembers your size for the next time. Your own window comes back when VR ends.

---

## Controls

### Keyboard

These work while the game window or a SteamVR window is in front.

| Key | What it does |
|---|---|
| `F9` | VR on / off |
| `F8` | Recenter your view (SteamVR's own recenter works too) |
| `F10` | Xbox button icons (the game sees an Xbox controller) |
| `F11` | PlayStation button icons (the game sees a PlayStation controller) |

### VR controllers in third person (like a gamepad)

| Controller | Does |
|---|---|
| Left stick / right stick | Move / camera |
| Left trigger | Aim |
| Right trigger | Heavy attack |
| Right grip | Light attack |
| Left grip | Shield / block |
| Right lower / upper face button | ✕ / ○ (A / B) |
| Left lower / upper face button | □ / △ (X / Y) |
| Left stick click / right stick click | L3 / R3 |
| Right stick click **+ push** | D-pad (the click has to start with the stick in the middle) |
| ○ (PS VR2) / B (Meta Quest, Index) **next to your head** | First person on / off - press it while walking for gameplay, during a cutscene for cutscenes |

**Menus:** tap all four face buttons together (Meta: A X Y B, PlayStation: ✕ ○ □ △) for Options / ☰; hold them for the game menu (map, skills, inventory). On Meta Quest the left controller's ☰ button is Options / ☰ too. Supported controllers: PSVR2 Sense, Meta Quest / Rift (Touch), Valve Index, HTC Vive wands, Windows Mixed Reality and HP Reverb G2.

### First person: motion controls

| Motion | Does |
|---|---|
| Swing the right controller (axe in hand) | Light attack |
| Punch with your fingers resting on the grip buttons (no weapon in that hand) | Fist attack - either hand |
| Bring both hands down hard together | Heavy attack (R2) - the Spartan Rage heavy |
| Right trigger | Heavy attack (R2) |
| Left trigger (aim) + a throwing motion forward | Throw the axe |
| Left upper button (△ / Y) | Recall the axe |
| Squeeze your left grip firmly | Shield |
| Either hand's grip over your right shoulder | The axe (D-pad right, `grab_right_button`) |
| Either hand's grip over your left shoulder | The Blades of Chaos (D-pad left, `grab_left_button`) |
| Left trigger (aim) + a throwing motion forward, the Blades out | Throw the Blades: they fly from your hands (your hands open) on their chains and come back into them |
| △ / Y with the Blades | The Blades' spin: they whirl round your hands on their chains |
| A swing of your right hand while the Blades spin (△ / Y) | The spin's finisher (R2 - its own attack; `blades_twirl_swing_button` 1 = the R1 one, 0 = off) |
| **Hold ✕ / A** (right lower button) | The Draupnir Spear: equip it, or put it away when it is out (a short press stays ✕ / A for the game) |
| Left trigger (aim) + a throwing motion forward, the spear in hand | Throw a spear |
| **Atreus:** either hand's grip over your right shoulder | His bow: draw it into your right hand / put it away (it is in your hand at once) |
| **Atreus:** swing the right hand (the bow in it) | Bow attack (light only); its effects and hits follow the bow in your hand; without the bow his hands do not attack |
| **Atreus:** left **trigger** over your left shoulder, bring the hand to the bow, pull back, let go of the trigger | Take an arrow, nock it (the string at rest), draw it - the string follows your hand and the game aims only from 64 % of a full draw (`archery_aim_at`) - and shoot. Let go before that: no shot. Like Valve's Longbow |
| **Atreus:** left trigger at the string, no arrow in the hand | Pull the string itself: it snaps back when you let go (no aim, no shot) |
| **Manual rowing** (VR settings), in the boat | Hold the paddle with both hands - it stays in your hands the way Kratos holds it, and your controllers aim it; △ / Y flips it to the other side. Dip the blade into the water and move it through - every stroke pushes the boat ahead, and it glides on for a few seconds. The left stick turns the boat. A strong buzz on each counted stroke; in the boat your view turns with the boat |

In first person the grips make fists instead of pressing R1 / L1 (the left one firmly squeezed is the shield). With the axe, the Blades or the spear every swing is a light attack (no heavy attacks; `f1_axe_heavy` / `f1_blades_heavy` / `f1_spear_heavy` bring them back). The Blade of Olympus (the Rage of Olympus) is held in your right hand like the spear and feels the heaviest: every swing is a light attack, nothing presses R2 (no heavy attacks; `f1_boo_heavy` 1 = the other weapons' rules), its effects, trail and hits follow the sword in your hand along its whole blade. The Blades stay in your fists in their normal attacks, and their chains run from your hands. **Meta Quest** (no finger sensing on the grips): **hold Y** for fists in both hands; Y is not sent to the game then, except to recall a thrown axe.

A swing has to move fast enough (`swing_speed`, 2.8 m/s) and far enough (`swing_travel`, 0.32 m); bringing your arm back after a swing never counts as another one, and a punch moving mostly up or down is not a punch (so blocking and uppercut-like moves don't attack).

---

## VR settings panel

Open the game's **pause menu**: the panel appears to the right of the floating screen. Point a controller at an option and pull its trigger. Every choice is saved in `gowrvr.ini` at once.

| Row | Choices |
|---|---|
| First person (walking) / First person (cutscenes) | On / Off |
| Finishers perspective | First person / Third person |
| Motion controls (first person) | On / Off (off: the controllers work like a gamepad) |
| Hand angle (tilt the hands and the axe) | 5° a click |
| Manual climbing (first person) | On / Off |
| Manual rowing (first person) | On / Off |
| Compass (first person) | Always (the game's own compass) / Hand at head (the compass shows only while you hold your left hand at the left side of your head) |
| Aiming mode (left trigger) | Hold / Press |
| Wall collision (first person) | On / Off (not working yet) |
| Turning (first person) | Smooth / Snap |
| Turning speed / Snap angle | 20 % … 100 % / 15° … 90° |
| Camera closer (third person) | Off … 5 m (default 25 cm): the game's camera moved toward your character |
| Controller buttons | Xbox / PlayStation (PlayStation also shows a window with the PlayStation-only buttons) |
| VR picture size (per eye) | 1440 … 2816, or Auto |
| Rendering method | Native (default) / Mono |
| VR controls (first person) | Show again: the FIRST PERSON, ATREUS' BOW and VR CONTROLS windows, right away |

**ENABLE CHEATS** (the window on the left, whenever the VR settings panel shows):

| Row | Choices |
|---|---|
| Damage multiplier (your hits on enemies) | 100 % (the game's) … 200 %, or Invincible: every hit takes an enemy down to the lowest its health can go |
| Health multiplier (the hits you take) | 100 % (the game's) … 200 % (each hit takes half), or Invincible: you cannot be killed, except by a fall |
| Restore to default | Both back to the game's 100 % |

---

## Settings file (gowrvr.ini)

`gowrvr.ini` sits next to `GoWR.exe`.
- Every setting has a short note explaining it.
- Changes you save while the game runs are picked up.
- The mod creates it the first time the game starts, and never overwrites it.
- The mod also stores things it learns there, such as which way the right stick turns the camera. Leave keys you don't know alone.

| Setting | Default | Meaning |
|---|---|---|
| `autovr` | 1 | 0 = start flat and press F9 for VR |
| `first_person_walking` / `first_person_cutscenes` | 1 / 0 | First person in gameplay / cutscenes (the VR settings panel and the head button save them) |
| `turn_snap` / `turn_speed` / `snap_turn_degrees` | 0 / 1.0 / 45 | First-person turning: smooth at a speed, or snap turns |
| `afr_rendering` | 0 | 1 = AFR: one eye per frame, the eyes alternating; 0 = the VR settings panel's choice (Native / Mono) |
| `afr_reproject` | 2 | AFR: the eye not drawn this frame is turned to your head's newest pose before it goes to the headset (the Quest / Virtual Desktop shaking fix). 2 = on every runtime but SteamVR, 1 = always, 0 = never |
| `compass_fp` | 0 | Compass in first person: 0 = Always, 1 = Head (the VR settings panel) |
| `compass_head` | 1 | The compass at the top of the HUD shows the direction you look with your head, in first and third person - its letters and quest markers turn with your head (0 = the game camera's direction, as in the flat game). Read while the game runs |
| `boss_bar_up` | 2.5 | The boss health bar (with the boss's name) moved this many UI units higher in VR (the screen is 18 high); 0 = where the game puts it |
| `hud_bars_seen_ms` | 400 | First person: the bars go onto your left hand only while the game draws Kratos' own health / Rage HUD (anything else in those corners stays at the head) |
| `hud_compass_move` / `hud_compass_down` | 1 / 0.05 | The compass (top middle of the HUD) moved lower toward the middle of your view, in first and third person / by how much of the HUD's height |
| `hud_dlc_whole` | 1 | While the Valhalla challenge list / challenge tracker (the top of the HUD) or the upgrade choice cards (also the chest compare cards) are on screen, the headset's HUD is not split into its moved parts there - it is shown as the game lays it out (the challenge HUD: the top of the HUD only, the bars stay on your hand). 0 = always split |
| `row_paddle_in_hands` / `row_low_in` | 1 / 0.10 | Rowing by hand: the paddle is in both your hands, held the way Kratos holds it (0 = your hands are fists and the paddle stays where the game has it) / how much nearer (metres) your lower hand sits to the top one than in Kratos' own hold |
| `row_water_below_eye` | 1.11 | Rowing by hand: how far under your view the water is (metres) - where the game's own rowing dips the blade; `row_water_m` moves it up / down |
| `index_grip_force` / `index_grip_on` / `index_grip_off` | 1 / 0.35 / 0.20 | Valve Index: the grip is the squeeze force (not the hand around the handle) / how hard a squeeze counts / lets go |
| `pad_mode` | 0 | 0 = Xbox icons, 1 = PlayStation icons (F10 / F11 change it) |
| `render_size_auto` / `render_size` | 1 / 2048 | The picture size Auto (what the headset asks for), else this size per side |
| `square_picture` | 1 | 0 = the game's own size and window in VR |
| `desktop_window` | 720 | The game's window on your monitor while VR runs: its height in pixels (720 = 1280 x 720, 16:9; 0 = leave it). Resizing it by hand is remembered as `desktop_window_w` / `desktop_window_h` |
| `desktop_crop` / `desktop_fit` / `desktop_one_eye` | 1 / 1 / 1 | That window: the 3D view cropped to fill it (0 = black bars) / the picture fitted to its shape at all (0 = stretched) / one eye steadily (0 = both eyes as they come) |
| `ui_size_shop` | 0.81 | Size of the shop's screens, money included (1 = as before) |
| `touch_window_ms` | 800 | Touchpad: how long after a right stick click a push up counts as the touchpad |
| `welcome_seen` | - | Written when you press START on the last welcome window (delete the line to see them again) |
| `finisher_third_person` | 0 | 1 = finishers play in the game's own camera |
| `finisher_r3_table` | 1 | The Finishers perspective (VR settings panel) is used for what R3 really plays on ordinary enemies - the finishers read from the game's own move data, Kratos' and Atreus'. Bosses (Thor, Odin, Heimdall and Gulltoppr, Garm, the Valkyries, the bear, the Berserker Souls, Grýla ...) and any fight with a boss health bar up play R3 as a cutscene (the cutscene setting). The ogre ride, the troll beatdown and the Ancient climb take R1 / R2 on the right grip / trigger, no motion controls. 0 = the older rule (every "cs" sync move) |
| `desktop_eyes` | 2 | The desktop window while VR runs: 2 = both eyes' combined view as one centred wide picture (with the HUD), 3 = both eyes side by side, 1 = the left eye only |
| `ride_rule` | 1 | First person while Atreus rides (Angrboda's yak, the wolf sled, the summoned ibex) and while Kratos rides the Kelpie: the view at his eyes on the mount, his body facing the mount's way, the arms on your controllers (getting on / off from the animation; on the Kelpie no swings); Kratos driving the wolf sled: both arms from the animation, no motion controls, the right grip / trigger plain R1 / R2. 0 = off |
| `animal_form_third_person` | 1 | While Atreus is the bear or the wolf, the game's own camera (first person comes back when he changes back). 1 = whoever you play, 2 = only while you play Atreus, 0 = off |
| `body_follow` / `arms_f1` | 1 / 1 | First person: the body turns with your head / the arms follow your controllers |
| `body_follows_head` / `physical_crouch` | 1 / 1 | First person (walking): Kratos' / Atreus' body stays under your head when you lean or step in your room (up to 0.5 m) / the body crouches when you physically crouch - lower than where you recentered, the legs bend with the feet on the floor, as deep as the legs allow. Not on mounts, in the boat, climbing or in interactions. Read while the game runs; 0 = off |
| `hand_smoothing` | 1 | Smooths small hand jitter (fast moves are not slowed). 0 = off |
| `hand_pitch_quest` / `_psvr2` / `_index` / `_other` | 25 / 30 / 0 / 0 | How far Kratos' hands are tilted against your controllers, degrees, per controller type (the VR settings panel's Hand angle row changes it) |
| `hand_wrist_back` / `hand_wrist_in` | 0.07 / 0.02 | Where his wrist sits behind the controller's grip (metres) |
| `fist_on_y` | 1 | Controllers without finger sensing (Meta Quest): hold Y for fists. 0 = a light grip squeeze |
| `swing_speed` / `swing_travel` | 2.8 / 0.32 | How fast (m/s) and how far (m) a swing must move |
| `f1_blades_heavy` | 0 | First person with the Blades: 1 = heavy attacks (hard chops, swings with the right trigger held, the two-handed slam); 0 = light attacks only, as with the axe |
| `blades_follow_spins` / `blades_throw_open_hands` | 1 / 1 | The Blades' spinning moves (△ / Y) whirl them round your hands (0 = they stay in your fists) / the throwing hand opens while its Blade is out |
| `blades_throw_left_stays` | 1 | The Blade throw in first person (left trigger held + throw gesture): the left Blade stays in your hand and only the right one flies out (0 = the left one leaves your hand too) |
| `blades_chain_drawn` | 1 | The Blades' loose chain runs from your hand to the Blade you see (0 = from Kratos' animated hand) |
| `spear_button` / `spear_hold_ms` | 1 / 350 | The spear on ✕ / A in first person: 1 = held this long (a shorter press stays the game's ✕ / A), 2 = a press (✕ / A then never reaches the game in first person), 0 = off |
| `bow_hand` / `archery` | 1 / 1 | Atreus' bow in your right hand, arrows in your left (0 = the other way round, as the game holds it) / the arrow-by-hand shooting (0 = off) |
| `archery_nock_dist` / `archery_max_pull` / `archery_aim_at` | 0.28 / 0.44 / 0.64 | How near the bow hand the arrow hand nocks while the bow is not drawn yet (metres between the controllers; once it is drawn, the arrow nocks when Atreus' drawn arrow reaches the drawn string), a full draw of the string (metres), and how much of it turns the game's aim on (0.64 = 64 %; it goes off again below `archery_aim_off`, 0.61) |
| `bow_string` / `bow_turn` | 1 / 0 | Atreus' bow string drawn to your hand, the arrow in your hand and on the string (0 = the game's own string and arrow) / turn the bow in your hand about its vertical (degrees, e.g. 180) |
| `bow_flip_y` | 180 | The bow turned in your fist about its handle (degrees): 180 = its top limb up when you hold the controller thumb-up, the arrow resting on your index finger; 0 = the game's own hold (the arrow then passes under the fist) |
| `archery_charge` | 1 | Holding the drawn string at the aim charges the shot, the longer the more - as holding the shot button does in the game; let go to shoot (0 = a plain shot when you let go) |
| `archery_runic_button` | 1 | Pull the trigger of your bow hand (the right controller) at any moment before the string reaches the aim point: that arrow is a runic one - its charge and shot are the game's R2 runic attack; without it the arrow is the normal R1 shot. 2 = the right grip button instead, 3 = the left grip button, 0 = always the normal shot (`archery_runic_grip` 0 also turns it off) |
| `bow_arrow_fx` | 1 | The charge glow and the shot's effects sit on the arrow in your hands, not on the arrow of Atreus' animation (0 = where the game has them) |
| `bow_root_fx` | 1 | The sparks and glow around the bow while a shot charges (R1 or R2) sit on the bow in your hand, not on the bow of Atreus' animation (0 = where the game has them) |
| `bow_charge_exit` | 1 | Easing the bowstring off below the aim point gives the shot up, also while it is charging (0 = the game's own rule: it shoots) |
| `native_smooth` | 2 | Native rendering with DLSS: 90 pictures a second from 45 rendered pairs - between two pairs the last one is moved on by half a step (2 = and every pair is turned to the latest head pose, 1 = without that, 0 = off). Runs only where native alone does not reach the headset's rate |
| `dlss_mv_moving` | 1 | Native rendering with DLSS: your arms and other moving things keep their detail while you walk (0 = the older rule: they break up and ghost) |
| `dlss_mv_items` | 1 | Native rendering with DLSS: what you hold (the axe, the Blades, the shield, the spear, the bow) keeps its detail while you swing it - no ghost of the weapon (0 = like everything else) |
| `atreus_block_hold` | 1 | Atreus' block (L1) does not turn his body: it keeps the pose it had when you raised the shield, the shield itself still appears and disappears (0 = his body plays the game's block stance) |
| `bow_grab_middle` / `bow_hook_pose` | 1 / 1 | The string is always taken at its middle: your hand goes there wherever you grab it and the string is drawn straight back (0 = the string bends to your fingers wherever you take it) / while the string is in your hand Atreus' fingers hook round it like an archer's, the string in their last crease (0 = a plain half-closed hand) |
| `atreus_shield_fx` / `atreus_shield_game` | 0 / 1 | 1 = the extra magic of Atreus' block (L1) plays in first person too (0 = only the shield disc and its own glow) / the shield's own particles and pulse follow your left hand with it (0 = they stay where the game has the shield) |
| `bow_arrow_hide_empty` / `bow_shot_arrow_game` | 1 / 1 | While your hands hold no arrow (after a shot), Atreus' own arrow is only shown resting in his quiver - never left in your hand (0 = the older rule) / a shot arrow is never carried along by your hands (0 = the older rule) |
| `bow_turn_rule` / `bow_aim_override` | 1 / 0 | The bow stays still in your hand while you only touch the string and turns into line with your drawing hand as you pull, together with the hand that holds it (0 = the bow stays as your controller holds it) / 1 = the shot flies along the drawn arrow instead of where the game aims |
| `bow_fast_shots` | 1 | Shoot as fast as you can draw: the game's own wait between two shots is shortened while you play Atreus in first person with motion controls (0 = the game's timing) |
| `atreus_shield_hand` / `shield_tilt` / `shield_fwd` | 1 / 15 / 0.08 | Atreus' magic shield (L1) on your left hand, facing where your hand points (0 = in front of his chest as the game has it) / how far it is tilted toward your thumb (degrees) / how far in front of your wrist (metres) |
| `chest_arm_cloth` | 1 | Cloth that hangs on the arm stays on the arm (Atreus' forearm strap; 0 = the older rule, which stretched it toward the chest) |
| `fist_impact_sounds` | 1 | The impact sounds of fist and shield hits play (0 = muted as before); the punches' shield swing sounds stay muted either way |
| `fist_hit_sound` | 1 | First person with motion controls: a punch that hits an enemy plays the punch impact of the game's second R1 combo hit (the game gives the first hit, the one a motion punch always is, a shield-bash impact). Punching the air sounds as before; a real shield bash (block held) keeps its sound (0 = the game's) |
| `bow_toggle_function` | 1 | Over the right shoulder Atreus' bow is drawn / put away by the game's own weapon function (0 = by a button press) |
| `bow_toggle_instant` | 1 | Over the right shoulder the bow is out / away at once, like Kratos' axe and Blades (0 = with the game's draw / put-away animation) |
| `bow_toggle_by_weapons` / `bow_arrow_show` | 0 / 1 | Over the right shoulder the bow is drawn or put away by where it is - in his hand or on his back (1 = by the game's weapons list, the old rule) / Atreus' arrow is shown in your hand and on the string the whole time (0 = only while the game aims) |
| `weapon_mode_function` | 1 | The spear (✕ / A held) and putting the axe / Blades away over the shoulder use the game's own weapon switch (0 = button presses) |
| `blades_rule` | 3 | The Blades: 3 = held on a grip learned from the game's own idle hold, out of your hands only for throws, the Y spin plays on the right arm; 2 / 1 = the older rules |
| `blades_grapple_anim` | 1 | The Blades' grapple and rappel play the game's animation on both arms, no motion controls (0 = off) |
| `chain_jump_anim` | 1 | The jumps across with the Blades' chains (✕ / A at a gap: the chain swing, the climbing walls' chain jumps and entries), the long gap jumps and Atreus' ledge grapple play the game's animation on both arms, no motion controls, no swings (0 = the arms stay on your controllers) |
| `spear_swing_anim` | 1 | Hopping on the spears Kratos threw into a wall (swinging on them, pulling up, jumping to a ledge or crack): first person stays, both arms play the game's animation, no motion controls, no swings (0 = the older rules) |
| `scene_moves` | 1 | These play like a cutscene (the First person (cutscenes) setting: at the eyes with the body from the animation, or the game's camera) with the plain controller - the right grip = R1, the right trigger = R2: carrying Freyr (his axe swings on R1 / R2), Thor's jumps with Atreus, Atreus' "R2 HOLD" shots in Asgard, the train ride with Freya in Svartalfheim and the cable ferry out of the Applecore (hold both triggers to pull), choosing where to travel (the fast travel's realm choice), being down at 0 health and the companion's revive with getting up again. 0 = off. Read while the game runs |
| `cheat_damage` / `cheat_health` | 100 / 100 | The ENABLE CHEATS window (left of the screen whenever the VR panel shows): how hard your hits on enemies are and how much health you have, in percent - 125 / 150 / 175 / 200, and -1 = Invincible (damage: every hit takes an enemy down to the lowest its health can go - a boss between phases stays on its floor; health: no hit takes your health and you cannot be killed - only a fall into a pit still kills, so you are never stuck falling). 100 = the game's (the window's Restore button). Health 200 % = each hit takes half. Read while the game runs |
| `cheats_window` | 1 | 0 = no ENABLE CHEATS window next to the VR panel (the gowrvr.ini values above still apply) |
| `aim_head_atreus` | 1 | While the game aims Atreus' bow by itself (his aim, his charge, the "R2 HOLD" shots - also without the left trigger) the arrow goes where your head looks through the aiming icon (0 = only while the left trigger aims) |
| `mask_hip` | 1 | As Atreus: reach to your left hip and grip to take out / put away the Mask (the game's own Mask button); while he holds it, the Mask is in your hand with the game's own grip (0 = off). The hip: `mask_hip_up_lo` / `mask_hip_up_hi` -1.05 / -0.45 (metres below your eyes), `mask_hip_right_lo` / `mask_hip_right_hi` -0.50 / -0.08 (to your right: your left side), `mask_hip_behind_lo` / `mask_hip_behind_hi` -0.30 / 0.35 (behind your face) |
| `sprint_attacks_f1` | 1 | Attacks while sprinting with every weapon in first person (0 = only the spear) |
| `spear_cloth_hand` / `sprint_attacks_spear` | 1 / 1 | Your left hand pushes and grabs (grip) the spear's cloth / spear attacks while sprinting (0 = off) |
| `holster_haptic` | 0.4 | A quick vibration when a hand reaches over a shoulder (where the grip draws / puts away a weapon); strength, 0 = off |
| `chest_pin_clavicle` / `chest_stable_right` | 1 / 1 | Keep the chest strap / buckles and the weapons on your back steady on the chest when your arms move (0 = off) |
| `blades_chain_rest` / `blades_chain_rest_drawn` | 1 / 1 | With the Blades put away, their chains run from your hands to the Blades on your back (0 = off) |
| `blades_chain_carry` | 1 | The Blades' chains are drawn where your hands are this frame, also while you walk or run (0 = one frame behind) |
| `atreus_shoulder_slide_max` | 0.15 | Playing Atreus: his shoulder reaches forward up to this far (metres) when your arm is longer than his, so his hand (and the bow in it) stays on your controller (0 = off) |
| `gpu_time` | 1 | A line in gowrvr.log every 10 s with the GPU time per picture, the mod's share and the video memory - send it with a lag report (0 = off) |
| `spear_cloth` / `spear_aim_flip` | 1 / 1 | The spear's cloth hangs and swings with your hand, also when you roll it (0 = carried stiffly with the spear) / while you aim, the spear turns over the way the game holds it for the throw, and back when you let go (0 = it keeps its normal hold) |
| `spear_hit_reach` / `boo_hit_reach` | 2.5 / 2.5 | The spear and the Blade of Olympus hit along their whole length, grip to point, out to this far from your hand (metres): the spear about 0.94 m round it, the sword about 0.10 m round its 2.4 m blade (the other weapons use `hit_radius`, 1.0) |
| `desktop_hud_scale` | 1.00 | The HUD's size in the desktop window (1 = right to the window's edges; smaller = a margin all round) |
| `welcome_delay_s` | 0 | Seconds the welcome windows wait after the headset first shows the game (then they stay up on every screen, also the flat ones, until you press START) |
| `swing_cooldown_long_ms` | 150 | First person: the shortest time between two light attacks with the spear / the Blade of Olympus (other weapons: `swing_cooldown_ms`, 300) |
| `hud_auto_shot` | 1 | Once a session in VR gameplay: the HUD's picture saved to gowrvr_logs/shots/hud_target.png and its size logged (0 = off) |
| `f1_spear_heavy` / `spear_fixed_grip` | 0 / 1 | First person with the spear: 1 = heavy attacks / the spear held in your hand the way the game holds it in its idle (learned once and saved as `grip_spear_*`) |
| `f1_boo_heavy` / `boo_fixed_grip` | 0 / 1 | First person with the Blade of Olympus: 1 = R2 / heavy attacks by the other weapons' rules / the sword held in your hand the way the game holds it in its idle (learned and saved as `grip_boo_*`) |
| `boo_handoff_stays_right` | 1 | First person with the Blade of Olympus: during a light attack the game passes the sword to Kratos' left wrist for a moment - 1 keeps it in your right hand (0 = it follows your left hand then) |
| `boo_weight_hz` / `boo_weight_rot_hz` | 2.6 / 2.0 | How heavy the Blade of Olympus feels: how quickly your drawn hand follows the controller and turns with it (lower = heavier; the axe is 6.0 / 4.8) |
| `grab_right_button` / `grab_left_button` | 8 / 4 | The button a shoulder grab presses (XInput: 1 D-pad up, 2 down, 4 left, 8 right) |
| `hit_reaction_freeze` | 1 | First person: Kratos' body and your view stay still when he is hit. 0 = off |
| `scripted_as_cutscene` / `shop_third_person` | 1 / 1 | Scripted scenes (death, narrative moves) as cutscenes; the shop in third person |
| `fp_forward` / `fp_right` / `fp_down` | 0 / 0 / 0 | The first-person view relative to Kratos' eyes (metres) |
| `rumble_strength` / `rumble_mix` | 1.0 / 0.5 | Controller rumble strength (0 = off), and how much of the other motor each hand gets |
| `ui_scale` | 0.18 | HUD size in the headset (read live: change it while playing) |
| `screen_dist` / `screen_width` | 2.2 / 3.4 | Distance and size of the floating screen, in metres |
| `xr_loader` | 1 | 0 = start the VR runtime directly instead of through the official OpenXR loader (only if VR stopped starting) |
| `crop_to_eye_fov` | 2 | Each eye's picture in exactly the shape the headset asks for (Quest Link). 2 = every runtime but SteamVR, 1 = always, 0 = never |
| `xr_dither` | 1 | 0 = no dithering of the picture into the headset (dark gradients may band) |
| `hold_bad_poses` | 1 | When the headset loses tracking for a moment, the view holds still instead of jumping. 0 = off |

---

## PS VR2: adaptive triggers and haptics

This is optional.

Sony's own PC driver for the PS VR2 does not support the Sense controllers' adaptive triggers (nor the advanced haptics), so the mod
cannot use them on its own. The free, open-source **[PSVR2Toolkit](https://github.com/BnuuySolutions/PSVR2Toolkit)** (MIT licence,
not made by Sony or by this mod) replaces that driver with one that can.

1. Install PSVR2Toolkit **v1.0.0 Experimental #3 or newer** (`PSVR2TK-win64-Windows.zip` from its
   [releases](https://github.com/BnuuySolutions/PSVR2Toolkit/releases)) by following its
   **[Installation guide](https://github.com/BnuuySolutions/PSVR2Toolkit/wiki/Installation)**. Afterwards the folder
   `Steam\steamapps\common\PlayStation VR2 App\SteamVR_Plug-In\bin\win64` holds `driver_playstation_vr2.dll`,
   `driver_playstation_vr2_orig.dll`, `libcrossipc.dll`, `libusb-1.0.dll` and `psvr2_toolkit_capi.dll`.
   Adaptive triggers and haptics need **no** headset jailbreak (only some of the toolkit's other features do).
   An older toolkit (v0.1 to v0.2.1: only one `driver_playstation_vr2.dll` in that folder) still gives you the adaptive
   triggers, but not the haptics.
2. Start SteamVR, then the game. Choose **PlayStation** in the VR settings panel (**Controller buttons**) or press **F11**: the game
   only sends trigger effects to a PlayStation controller.
3. The mod finds the toolkit by itself. `gowrvr_logs\gowrvr.log` then says `psvr2tk: connected to the PSVR2Toolkit driver`
   (with an older toolkit: `connected to an older PSVR2Toolkit`).

With toolkit v1.0.0 or newer you also get **the game's DualSense haptics** on the Sense controllers' haptic motors: both the effects
the game makes with its own haptics engine and the ones its sound designers made in its audio engine (Wwise Motion). No
DualSense is needed. In `gowrvr.ini`, `haptics_pcm = 0` turns the haptics off, `haptics_wwise_motion = 0` turns off only the
audio-engine ones, and `haptics_pcm_gain` (1.0) makes them stronger or weaker.

Without toolkit v1.0.0 you feel the game's normal rumble instead of the haptics. Without any toolkit (or with Xbox controls) the trigger effects are felt as short vibrations on PS VR2 controllers, and
other controllers are not affected. In `gowrvr.ini`, `trigger_haptics = 0` turns the effects off, and `psvr2_toolkit = 0` keeps
the mod from using the toolkit.

---

## What the mod changes on your PC

Nothing in the game is replaced or patched on disk.
- The mod is one file, `xinput1_4.dll`, next to `GoWR.exe`. Windows loads it into the game when it starts.
- Another mod's `xinput1_4.dll` in the same place is never overwritten - the installer stops and tells you.

| File / folder | What it is |
|---|---|
| `xinput1_4.dll` | The mod |
| `gowrvr.ini` | The mod's settings |
| `gowrvr_logs\` | The mod's log (`gowrvr.log`, the run before: `gowrvr.prev.log`) |
| `settings.ini` | The game's own settings: the installer changes the ones in [Game settings](#game-settings) and records your old values; the uninstaller puts them back |

---

## Troubleshooting

**The game runs flat, not in the headset**
- Is SteamVR running and the headset tracking? VR turns on as soon as the game starts; if it did not, press **F9**.
- Open `gowrvr_logs\gowrvr.log`: `xr: setup failed` means the VR runtime did not answer (the mod keeps trying every 3 seconds); `WARNING session in state ...` says why the runtime is not showing the game.

**Playing with Virtual Desktop (VDXR), Meta / Oculus or another OpenXR runtime instead of SteamVR**
- The mod uses the active OpenXR runtime, through the official OpenXR loader.
- Virtual Desktop: in the Streamer app set the OpenXR runtime to **VDXR**, connect the headset, then start the game.
- To use a runtime for this game only: set the `XR_RUNTIME_JSON` environment variable to that runtime's `.json` file.

**The picture in the headset is blurry or low resolution**
Set the **VR picture size** in the VR settings panel to **Auto** (one step above the largest size), and raise your runtime's resolution (SteamVR's resolution setting, or Virtual Desktop's VR Graphics Quality).

**Kratos' hands don't match your controllers**
Use the VR settings panel's **Hand angle** row (5 degrees a click), or change `hand_pitch_<type>` (tilt) in `gowrvr.ini` for your controller type (`quest` 25, `psvr2` 30, `index` 0, `other` 0) - in degrees, read while the game runs. The log's line `fp: arms follow the controllers` says which type was detected.

**Button icons look wrong**
Press **F10** (Xbox) or **F11** (PlayStation), or pick them in the VR settings panel.

**Something else**
Send `gowrvr_logs\gowrvr.log` (see the README). It lists the runtime, headset, controllers, every fix that was on, and - in first person - Kratos' animations as they play (`anim:` lines), which is how the first-person rules are tuned.
