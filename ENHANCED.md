# Jak Enhanced Trilogy

OpenGOAL's Jak and Daxter trilogy (Jak 1, 2 and 3) with a modern post-processing chain and a few gameplay changes, inspired by
Ratchet & Clank Enhanced. Everything is code: the game data comes from your own copies (PAL here).

## Build and run (Windows)

- VS 2022 with Clang (clang-cl), CMake and Ninja; NASM (`winget install NASM.NASM`, on the PATH).
- The tools find the project by a folder named `jak-project` in their path: work through a
  junction (`mklink /J ...\jak-project ...\jak-enhanced`) or name the checkout that way.
- `cmake --preset=Release-windows-clang` then `cmake --build out\build\Release`.
- ISO data in `iso_data/jak3_pal` (the custom test level still reads `iso_data/jak3`: junctions
  to the same folders work), `goal_src/user/<name>/repl-config.json` with
  `{"jak3": {"gameVersionFolder": "jak3_pal"}}` and `goal_src/user/user.txt` = `<name>`.
- Levels: `decompiler.exe ./decompiler/config/jak3/jak3_config.jsonc ./iso_data ./decompiler_out
  --version pal --config-override "{\"decompile_code\": false, \"levels_extract\": true}"`.
- Code: `goalc --user-auto --game jak3 --cmd "(mi)"` (this branch makes `--cmd` honor the REPL
  config, so the PAL folder is used).
- Play: `gk -v --game jak3 -- -boot -fakeiso -debug`.

## Fast dev loop (scripts/enhanced/dev_*.ps1, Jak 3)

Run each script with `& ([scriptblock]::Create([IO.File]::ReadAllText('<repo>\scripts\enhanced\<name>.ps1'))) <args>`.

- `dev_launch.ps1`: opens the game from a **shadow copy of the bin folder** (`dev_bin.ps1`:
  `local\run\<stamp>-<tag>\bin`, 63 MB in 0.05-0.3 s, idle copies pruned after an hour or beyond the
  last 5), so `build.bat` can always relink `out\build\Release\bin` while games run. `--proj-path`
  points at the main tree. Shader hot reload (`JAK_ENHANCED_SHADER_RELOAD=1`) is on. It also starts the
  instance's dev goalc. With no arguments it is the user's game (instance 0, own config); agents use
  `-Instance n` (n >= 1: ports +10n, a test config in the run dir, windowed 640x360), `-Headless`
  (`--no-display`), `-Start <continue>`, `-Env @{...}`, `-Wait`, `-Minimized`. `multi_run.ps1` uses a
  shadow copy too, and accepts an instance whose goalc port is held by that instance's dev goalc.
- `dev_goalc.ps1 -Instance n [-Wait|-Status|-Eval '<form>'|-Stop]` runs `dev_goalc.py`: one goalc per
  instance, kept running (the cold `(mi)` is paid once, 30-50 s, in the background; then `(lt)`).
  It answers on 127.0.0.1:8185+10n (JSON lines): each form goes through goalc's nREPL followed by a
  marker form that fails on purpose, whose error print flushes goalc's block-buffered stdout, so the
  answer is the text in between. goalc sits in a job object (dies with the daemon) and its stdin is an
  open pipe (no 100% core spin). Log: `local\run\goalc_i<n>.log`.
  `JAK_DEV_OWN_TREE=1` makes a worktree's goalc compile that worktree's own goal_src (it needs its own `out\jak3`).
- `dev_reload.ps1 -Instance n [-Files <.gc>...] [-All] [-Force] [-Mi] [-Lt]`: `(ml "<file>")` into the
  running game for each file that differs from HEAD (or untracked) and changed since the last
  `(mi)`/`(ml)`, reverted files included. Prints `OK <file> <ms>ms loaded`, `ERROR <file>:<line> <msg>`,
  `NEEDS <file> mi+restart (...)` (headers `*-h.gc`, `.gp`/`.gs`, a changed `deftype`/`defenum`; `-Force`
  loads them anyway), then `RESULT ok= error= needs= ms=`; `$LASTEXITCODE` 0/1. `-Mi` queues a
  background `(mi)` so the next boot has the change (an engine file cascades: ~30 s).
- Measured (Jak 3, headless instance): one-file change to running code went from 35-90 s ((mi) +
  gk restart) to **0.45-0.6 s** for `engine/target/logic-target.gc` (4859 lines, compile+load
  0.28-0.40 s) and **0.2 s** for a small file (0.12 s compile+load); a compile error comes back in
  0.37 s with file:line; a no-change call 0.17 s. Cold start (gk + dev goalc in parallel, bound by the cold `(mi)`): 34-46 s, once.
- Caveats: a hot load runs the file's top-level forms again (its `define`d globals are re-created); a
  process already inside a state keeps the old code until it enters the state again; type layouts can't
  change in a running game. **gk accepts one goalc connection per run** (`Deci2Server::accept_thread_func`
  returns after the first client): after a goalc restart, restart the game too. Keep the dev goalc and
  restart only gk instead; the dev goalc reconnects (`(lt)`) on the next reload.
- `dev_build.ps1 [-Targets auto|all|gk,goalc] [-Refresh]`: the C++ build without `build.bat`'s
  overhead. It runs ninja directly with the vcvars64 environment cached in `local\run\vcvars.env`
  (calling `vcvars64.bat` costs ~1.6 s per build), builds `gk` only unless `goalc/`, `common/` or
  `decompiler/` differ from HEAD (or goalc.exe is older than a goalc/ source), and prints the slowest
  steps from `.ninja_log`: `STEP <ms> <output>`, then `BUILD OK|FAIL targets= ms= steps= compile=`
  (on failure the compiler's error lines first). Games of the dev loop run from shadow bins, so the
  link never waits for a running game.
- C++ build time: `EnhancedPost.cpp` (7250 lines) is split, by moving whole functions only, into
  `EnhancedPost.cpp` (setup, auto quality, ocean, fires, debug window), `EnhancedPostScene.cpp`
  (`apply_to_scene`), `EnhancedPostLight.cpp` (grade and weather, focus, exposure, shafts, GI, shadow
  maps, mist, clouds), `EnhancedPostPasses.cpp` (SSAO, resize, prepare, ray traced cover, the composite's
  uniforms) and `EnhancedPostMenu.cpp` (the menus, settings, presets); what they share (world.json,
  the menu's widgets, the hand-placed lights, the sun) is in `EnhancedPostInternal.h`, inline in
  `namespace enh_post`, so each global is still one object. The dev build dir also precompiles the
  runtime's common headers (`game/enhanced_pch.h`: STL, fmt, json, FileUtil with windows.h), CMake
  option `ENHANCED_PCH`, off by default so release builds compile exactly as before; turn it on once
  with `cmake -DENHANCED_PCH=ON out/build/Release` (a full rebuild, ~3 min). `common/versions/revision.h`
  is rewritten only when the commit changes, so a CMake re-run (a CONFIGURE_DEPENDS glob seeing a new
  file) costs ~5 s instead of relinking everything.
- Measured (one-line change, quiet machine): `EnhancedPost.cpp` touched, `build.bat` 7.3-8.2 s
  (compile 5.4-6.2 s, of it 2.4 s parse) → `dev_build.ps1` **2.3-3.1 s** (compile 1.6-2.4 s for any of the
  five files); `EnhancedNotes.cpp` compile 3.0 → 2.1 s; no-op build 2.5 → 0.3 s. Not done: sccache (a
  compiler cache only helps rebuilds of unchanged content: branch switches, touch, worktrees; it is not
  installed, `winget install Mozilla.sccache` then `-DCMAKE_CXX_COMPILER_LAUNCHER=sccache`).
- `dev_test.ps1 -Scenario <name> | -Start <continue> [-Env @{...}] [-Headless|-Windowed] [-Expect <regex>...]
  [-Forbid <regex>...] [-Ready <regex>] [-Timeout s] [-Instance n] [-Keep] [-StopGoalc]`: one in-game
  check asserted on log lines. It boots a test game (dev_launch: shadow bin, instance >= 1, minimized)
  straight into the scenario, waits for the ready line (with a start point the first `[camera]` line with
  the camera placed: test boots log it every 2 s, headless too), runs the scenario's variants in the
  same game, then checks the regexes and closes the game. Scenarios are `scripts\enhanced\scenarios\*.json`
  (`desert-boot`, `tune-cycle`, `repl-cycle`; the keys are in the script's header): a variant sends a
  GOAL form through the dev goalc (`eval`, its output checked with `answer`), writes
  `local\tuning_i<n>.json` (`tune`, removed afterwards), expects log lines after it, takes a
  screenshot (`shot`, windowed, at most 4); `wait` lets game time pass before the variant acts, `settle`
  after it. A launch right after a game on the same instance waits up to 15 s for the gk port. Output: `PASS|FAIL <check> t=<s>`, then `RESULT pass= fail=`;
  `$LASTEXITCODE` 0/1. `-Headless` (`gk --no-display`) works for Jak 3: logic only (states, census,
  AI, REPL forms), no renderer, so no tuning, shaders, fps lines or shots.
- Measured: `desert-boot` headless 7.5 s from launch to RESULT; `tune-cycle` windowed (two tuning
  variants in one run) 18 s; `repl-cycle` headless ~55 s with a cold dev goalc (its first `(mi)`, by
  then idle Jak is in `target-stance-ambient`, which the check accepts), 9 s once it is warm. Before: a windowed boot per variant (14-20 s each) and a screenshot
  looked at by eye.

## Release gate (scripts/enhanced/release_gate.ps1, Jak 3)

Before a release, `release_gate.ps1` (run through `[scriptblock]::Create`, `-Repo <tree>`) boots the
built game once per scenario row and judges each row from the outside. Rows that only need log lines
run **headless** (`gk --no-display`, ~240 MB, `-Parallel 4` side by side); rows that need the renderer
(fps, weather, the menu, pictures, streamed cutscenes) or load a level after the boot run in a small
windowed test instance (`-Instances 1`; a headless gk logs "Adding level X" for a level asked mid-run
and never finishes loading it). Instance numbers stay in 6-12 (`-FirstInstance/-LastInstance`), each
row has its own config dir under `local\gate\<time>\cfg-<row>`, so the user's saves and settings are
never touched. Checks: gk alive at the end, no Application event 1000 for its PID, the levels in order
(the row's `Levels`, else its start point's level), frames coming (windowed: `[enhanced] average N fps
... in <level>`, average >= 20; headless: the test boot's `[camera] ... in <level>` every 2 s),
screenshots not black, and the row's `Expect` lines in order, each with its value (`(?<v>...)`) checked
against a range where the row gives one (hour reached ~23, nap hours ~6 from `nap start/end at <hour>`,
Ashelin's 37 shots with arm-along-shot >= 0.9, the reload and `reloaded 20`, Sig's gun-along-shot,
the orbs counted, the bright floor in the arena 0.8 % against 1.18 % measured). A row ends early
once all its checks are met for `-Settle` s (`-NoEarly`: full length). The test switches
`JAK_ENHANCED_MENU=<kind>:<value>`, `JAK_ENHANCED_MENU_SCRIPT` and `JAK_ENHANCED_NAP` run on the game's
thread (kmachine.cpp, `pc_enhanced_set_scene`), so they work headless too.

The rows (`-List`; `-Only a,b` picks some, `-Games` keeps room for Jak 1/II): boot at desert-start and
Spargus, the menu's hour picks at boot and in a burst, the nap and its window, the parked Hellcat
flown, desert to Spargus on foot and in the Hellcat, Spargus to the desert, the air train's cutscene
and the train itself, the arena's training orbs, the weather script in the desert and Spargus, the
menu open (log line only: the baseline compare is the picture check), a save loaded by a second boot,
and the playable characters: `player-jak|ashelin|sig` (`JAK_ENHANCED_PLAYER_TEST=run`: walk, run,
run-jump, jump, double jump, square, circle; the `[player-test] state <name> at <frame>` changes must
show target-walk, target-jump, target-double-jump, target-running-attack, target-attack (and the
characters' own moves over them: `[enhanced-move] ashelin-front-kick`, `sig-elbow`, `sig-spin-punch`);
and `[player-test] body-jump
run|jumps|attacks max <m>`: the drawn body's main joint against its root, most per frame, <= 0.4 m for
the skins, measured 0.07-0.16; for Jak himself data only, his main joint leaves his root by up to 3 m in
the walk/run blends) and their guns headless (`player-jak-gun`, `player-ashelin-gun`, `player-sig-gun`).

The gk tested: `-Bin <dir>`, else `$env:JAK_RELEASE_BIN`, else `out\build\Release\bin` (copied into the
run's folder). `release.ps1` passes `-Bin out\build\Release-static\bin` (the exe that ships), `-Version`
and `-MakeBaseline`, so every release adds its shots to its own baseline and the next one compares with it.

Screenshots against a baseline: `-MakeBaseline` adds the run's 320 px shots to
`local\gate\baseline\<version>\` (`-Version`, default `$env:JAK_RELEASE_VERSION` or git describe) as one
more rerun sample (the newest `-BaselineKeep` 4 kept; FAILed rows not added); run it 2-3 times on one
build to give the rows real limits. `-Baseline <dir|version|none>` (default: the newest other baseline)
compares each shot at 64x36 (mean luma difference, SSIM over 8x8 windows) with every sample and keeps the
best match, and a change past the limits makes the row **WARN** (it passes), with baseline and new side by
side in report.html. Limits per row and shot: from the samples (each one's best match among the others,
the worst of those, less a margin that shrinks with more samples: sim -0.10/-0.07/-0.06 and diff
+4/+3/+2.7 for 2/3/4 samples, clamped to 0.5-0.97 / 3-30; worked out at compare time), else carried over from the
baseline the one-sample baseline was made beside, else the row's `MinSim`/`MaxDiff` (default 0.85 / 6;
air train and desert-to-Spargus rows wider). Measured at 64x36: reruns of one build diff 0.2-5.8 / sim
0.81-1.00 (the minimap shown or not at 14 s, ground decals, pose; the air train scene at 10 s has two
looks, 0.63-0.99; after desert-to-Spargus Jak and the camera stop elsewhere each run, 0.59-0.99); a
magenta box over 20 % of the frame diff 7.4-9.4 / sim 0.76-0.79; the desert from another camera 0.50;
another level 0.15. The player shots can't tell Jak from Sig (0.90): their log lines check who is played.
A shot with no baseline counterpart gets an info line. Output: `GATE <row>
PASS|WARN|FAIL <fails; warns; every matched check with its value; info>`, `GATE RESULT pass= warn= fail=
minutes=`, report.txt (one line per matched Expect with its log line) and report.html in
`local\gate\<time>\`; numbers with dot decimals; exit code 1 on any FAIL. A full run: 15 min (15 windowed rows one
at a time beside 10 headless, 4 at once, most rows ending early), was ~40 min (25 windowed rows one by
one, full length).

## Graphics (game/graphics/opengl_renderer/EnhancedPost.*, shaders/enh_*)

All in one pass on the finished 3D scene, between the 3D buckets and the HUD (so minimap and text stay untouched); sliders under
"Renderer Debug" → "Enhanced Post" in the ImGui menu. About 0-2 fps at 2560x1600 on an RTX 5070
Laptop (the game stays at its 60 fps cap).

| Effect | How |
| --- | --- |
| Ambient occlusion | Depth buffer → view-space positions with the game's own projection (saved in `make_new_cam_mat`), Alchemy AO, depth-aware blur |
| Sun shadows | `pc-enhanced-set-sun` hands the time-of-day key light to the renderer; screen-space rays toward it, 3 m |
| Sun shadow map | Every frame the static geometry of the loaded levels (tfrag and tie, most detailed LOD; their vertex buffers are already in world space) is drawn depth-only from the sun into a 4096x4096 orthographic map over 160 m around the camera, snapped to whole texels; the passages cut into mhcitya/ctyport are cut here too. The composite darkens sun-facing surfaces the map says are blocked (normal offset, 4x4 hardware PCF, faded at the edge; 35 %), the screen-space sun shadows stay on for the characters, and the volumetric mist uses it for crisp light shafts. Characters and wind-blown trees cast into it too: Merc2 hands over each flush's bones (camera space) and opaque draws, the shadow pass skins them again (`enh_shadow_merc`) and puts them back in the world with the camera; the wind ties' instances are baked into world positions once per level (still matrices); alpha-tested textures cut out leaves and hair. Menu: "Ombre di personaggi e alberi" |
| Dynamic lights | The levels' own lamps (their light spheres, with the time-of-day palette: night lamps switch on at night) sent by the game each frame (`pc-enhanced-set-lights`, within 80 m of the camera), plus the glow sprites (lamps, torches, shots, explosions) recorded by the sprite renderer: up to 32 point lights (160 in Jak 3: Many lights below), nearest and brightest first, shaded in the composite with normals rebuilt from depth and a smooth falloff. No shadows from these lights |
| Many lights (Jak 3, Jak II's streets) | The composite takes up to 160 dynamic lights in Jak 3 (tuning `lights.max`: 0 = 160 in Jak 3 and, from dusk to dawn, in Jak II's streets; else 32; 32 = as before), not 32: Haven's port at night has some 270 lamps, lit signs and glowing textures in view, and those left out waited for a slot. The lights go to the shader in a uniform block (`EnhLights`, std140, binding 3: `light_pos[160]`, `light_color[160]`, `light_share[160]`, the lit signs' quads `sign_quad[96]`, `light_fx_bits`), no longer as uniform arrays: 32 of them held 64 of the 1024 constant registers NVIDIA gives a program, and the composite's main program has none to spare ("C6020: Constant register limit exceeded" with any more). Packed into the tiles' texture instead, a texel fetch a light, the same 21 lights cost 12.3 -> 13.2 ms; a block's member reads as fast as a uniform. Which lights a pixel goes through comes from the light tiles' texture (`tex_T28`, 32x39 (row 38: the streak columns of the damp streets) RGBA32UI now, the same sampler): rows 0-17, per 32x18 screen tile, the masks of the lights 0-63 (r, a) and of the beacons (g, b); rows 18-35 the lights 64-159 (r, g, b) and the signs' quads (a); rows 36-37 the lights by depth, 32 slices (4 an octave from 1 m), a column each. A surface's pixel takes the lights of its tile and of its depth slice together (the main loop, the metal highlights): a street's lamps stand in a row behind one another and all fall on the same tiles; the glow in the air runs along the whole ray and takes the tile's. A tile holds a light when the sphere's own outline on the screen touches it (per axis the two lines from the eye that touch it; before, the hull of its box's corners, about twice the tiles for a far light), the sphere grown to what the loops reach by the light's share of the main lights' effects (1 to 1.6 radii). `light_tiles_on` is a set of flags: 1 the lights' masks (only v0.17.4's shader reads it), 2 the beacons', 4 the depth slices (`lights.zbins`), 8 rows 18-35 hold something, 16 lights past 127. The effects that add up over the whole view stay with the main lights: the glow in the air, the lamps' image on the water and the dust for the best 28 lamps and 12 glowing surfaces (the first `light_count` of the list, 64 at most), the halos for the best 16 lamps. Each light is eased in and out of them over `lights.main_fade_s` (0.7 s, `light_share`) with the slots' hysteresis, so nothing switches as the order changes (the halos were the first 16 of the list: a place in it), and `light_fx_bits` tells the air's and the halos' loops which they are. Steady tracks as before: a light fades in and out in its slot, none is dropped at full strength; with more than 160 in view the weakest wait. Measured at 2560x1600, 22h, the composite pass, the camera still: the slums, v0.17.4's shader with its 28 lights 14.5 ms, this one with the same lights 14.5, the new default (42 lights, the signs' and up to 48 glow lights among them) 14.9; the port before the Hip Hog, 16.5, 16.7 and with 150 lights 17.3 (a tile's lights 26 on average, 119 at most; without the depth slices 18.3, without the tiles 26.2). The camera turning at the port: no light gone or dropped, one new where it was seen in 100 s (`newvis`; with 32 lights 3 in 40 s). `lights.stab_log` 1 prints, besides the pops, `game` (the light spheres the game sent), `tile` / `tilemax` (lights per screen tile, mean and most) and `quads`. To compare: v0.17.4's `enh_composite.frag` put in this one's place (shader hot reload) with `lights.max` 32 still runs, its uniform arrays are still sent |
| Lit signs (Jak 3, Jak II's streets) | Haven's posters, shop signs and neons (the slums' `sign-*`, `city-mark-hangsign`, the Baron's neon face `baron-neon-*-on`, the Hip Hog's `hiphog-exterior-*-on`, `hiphog-daxter-neon-on`, `hiphog-neon-clock`) light the walls and the street around them. They are neither level geometry nor actors but turned sprites of the `<level>-sprite` pages, so the glow lights' scan of the level's triangles missed them: the scan keeps each picture's hue, level and cover (its mean alpha), `Sprite3` hands over the quads it draws of them (`glow_sign`), and once a frame they are merged by place (3 m: both faces of a sign, a neon's tubes; a big sign one light every ~7 m) into steady glow lights (reach 5-13 m by size, kind 1.25: half wrapped, no shadow, no halo), kept 120 s while the sign is off screen (the game doesn't draw it then) and dropped when it is in view and no longer drawn. A poster's own picture is kept out of the glow lights: one hue laid over it tinted the whole picture (a blue guard on a yellow poster turned green). Three things lit it: the composite's main loop, its highlights on metal, and `Sprite3`'s own lighting of the sprites (the smoke lights of `sprite3_3d.vert`: `enh_sign` leaves the glow lights out for a sign's sprite). A sprite has no normal or depth of its own, so the posters' quads (cover over 0.6: a neon's thin tubes are not) go to the composite in the lights' block (the nearest 32, a tile mask of their own), and a pixel whose view ray crosses a quad at its surface or in front of it takes no glow light (`shaders.tune_glow_self` 1; 0 = lit by them as the wall behind); Jak standing before a sign is past the quad on the ray and stays lit. The slums at 22h: the wall beside a poster 13 -> 30 (of 255), its frame 19 -> 39, the poster's own colors kept. Tuning `glow.signs` (strength, 0 = off), `glow.max` (glow lights at most: 0 = 48 with the many lights, 10 with 32), `glow.log` 1 (a line every 2 s: sources, signs, quads, lights) |
| Fires | A warm glow (orange to yellow, flame sized) that keeps glowing at the same spot for a second, in most frames, is a fire (guns fired from where a guard stands glow there too, but in bursts; shots move on). Its light flickers on top of the game's own, and for the 4 nearest within 45 m the composite bends what's seen through the hot air above the flame and draws 18 embers each, rising, swaying and fading, hidden behind the scene. Menu "Fuochi (calore, braci)", `JAK_ENHANCED_FIRE=<scale>` (0 = off). A kept flame's hue is put back once more at the end of the composite, at the brightness the picture has there: after the first restore the lamps' glow in the air, the eye's adaptation and the lights still lay over it, and a torch's flame came out pale cream with lavender tips at night and under a roof (Spargus' wall torches); now the game's orange and yellow, never less saturated than the game's |
| Wakes | Jak's recent path (a point every 0.1 s while he moves, every 0.5 s standing, kept 2 s): each point near the water's height (his root is his feet: up to 2.5 m under swimming) starts a ring in the water's normals that spreads at 1.4 m/s and fades, so swimming and riding leave trails of rings. Debug slider, `JAK_ENHANCED_WAKE=<strength>` (0 = off) |
| Ride puffs off hover vehicles | Dust, wet-ground spray, water plumes and ruts come only off wheeled vehicles (the desert's `wvehicle`) and the board. A hover vehicle (zoomers, hover cars, the gunship, the Hellcat) leaves none: `logic-target.gc` `enhanced-piloting-hover?` sets player flag 8 (+4096), `EnhancedPostScene.cpp` skips its puffs and ruts. Before, a zoomer in Haven's rain trailed two big white-blue blobs (the wet-ground spray meant for wheels). The wake on the water stays. Off: tuning `water.hover_puffs` 1 (old plumes and ruts). Haven slums 14h rain, zoomer, `JAK_ENHANCED_PUFF_TEST`: composite 7.43 ms old vs 7.19 new (1280x720, 60 fps). No rain on them either: `Merc2.cpp` flags as DRY the draws of hover vehicles (bikea/b/c, newbike, cara/b/c, hellcat, kg-robot-transport: piloted, parked or in traffic) and, while Jak pilots one (flag 8), of Jak and Daxter: `enh_wet` -1 for that draw (no wet look in `merc2.frag`) and the normal tagged 0.36 instead of 0.45, which the composite reads as "no rain" (no scenery wet look, no `rain_chars`); other characters stay wet. Off: tuning `water.hover_dry` 0. Haven 14h rain: zoomer, parked zoomer and hover car back in their own colors, Jak on foot still wet |
| Puddles in real dips | The wet ground's puddles gather where the ground is lower than around it: `ground_hollow` reads the depth buffer on two rings (0.6 and 1.4 m, 12 taps) around each level wet pixel nearer than 70 m and averages the neighbors' height over it (hidden neighbors and walls over 25 cm count as level). A 1 cm dip is a full puddle: the foot of steps and curbs, the joints between flagstones, real hollows; level ground only in the noise's highest spots, more in a thunderstorm (the noise now only rags the rims). Past 50-70 m the noise as before. Ripples, splashes and reflections unchanged. Off: `shaders.tune_water_dbg` 42 (noise puddles everywhere, as before); 43 paints the puddles blue. Haven slums 14h rain: composite 8.59 ms old vs 8.79 new (1280x720, 4 interleaved pairs, 60 fps) |
| Damp streets at night (Jak 3, Jak II's streets) | Haven's streets are slightly wet on some nights with no rain. `world.json`, per zone: `"weather": {"damp": {"chance": 0.4, "from": 0.35, "to": 0.7}}` (the three Haven zones: the chance of a damp night and the level it takes between the two). Rolled with the evening (`pick_evening`, at boot and at 16:00) together with the night's layout of patches (8 of them); the level follows the night in and out, only with the automatic weather, outdoors, not over snow or under blown sand, and when it rains the rain's own soak takes over (`update_scene`, log line "damp streets", a line in the debug window). The composite gets layout + level in `town_glow.w` and runs the rain's wet ground on world-space patches 20-40 m across with ragged edges (level ground open to the sky, not the characters): darker and glossier, no puddles and no ripples, the screen-space reflection only where the sheen shows and traced short (12 steps of the depth pyramid, never the levels' traced fallback: a damp film mirrors what stands near). **Long lamp streaks**: on damp ground each lamp is drawn out toward the eye, an anisotropic lobe around the mirrored lamp (`tune_streak` 2, `tune_streak_w` 0.22 along the view / 0.025 across, the paving's relief breaks it up by `tune_streak_bump` 0.25, one hard tap of the lamp's shadow map; `tune_streak_rain` 0: none on rain-soaked ground, as before). Only the lamps whose streak can cross a pixel's column of the screen are tried: a bit list per column in the lights' tile texture (its row 38; the texture is 32x39 now, no new sampler). Tuning: `damp.on` 0 never, `damp.test` 0-1 that level anywhere outdoors, `damp.seed` 0-7 the patches, `damp.log`; `shaders.tune_damp` 0 off, `tune_damp_refl` 0.4, `tune_damp_dbg` 1 the patches blue, 2 the traced sheen red, 3 the streaks alone, 4 the lamps per column, 5 the long trace. A dry night costs nothing; a damp one +0.4-0.5 ms (slums plaza 22h, level 0.6, 2560x1600, composite + wet + tail, paired rounds); the full-length trace cost +2.4 ms and every lamp at every damp pixel 1.3 ms |
| Puddles and the characters' feet | `ground_hollow` took a character's boots for a curb: neighbors 3-25 cm above a wet pixel gathered a gutter at both rings' distance, a dozen shifted copies of the boots' outline as hard-edged dark puddles around Jak's feet on wet paving, in rain and for minutes after (the "broken shadow" at the feet). A neighbor that stands up and carries the characters' tag (the normal target, merc2.frag) now counts for nothing; `tune_water_dbg` 53: as before. No measurable cost (rain, 2560x1600: -0.03 ms, noise) |
| Lightning shadows | The bolt's light on the scene (`tune_bolt_scene`) now casts shadows: while a bolt flashes (`weather2.w` > 0.04, about 0.4 s; the same bolt event schedules the game's thunder, `pc-enhanced-thunder`) its direct share stops where the depth buffer has something between the point and the bolt's side of the sky (`light_blocked_by`, 6 m, 12 steps, faded out 60-120 m). Jak, posts and railings throw a hard shadow for the flash's instant. Off: `shaders.tune_water_dbg` 41; 44 paints the shadows red. Haven slums 21h thunderstorm, bolt held (`JAK_ENHANCED_BOLT_TEST=0.1`): composite 8.98 ms old vs 9.10 new, only while it flashes (60 fps) |
| Explosions | `explosion-init-by-other` tells the renderer (`pc-enhanced-explosion`: position, radius): a warm flash of light (the strongest light of the frame, fading in half a second) and a shockwave ring racing out from it that bends the picture; then 40 sparks fly out (mostly up, 7-20 m/s, drag and gravity, 0.5-1.4 s), drawn as short streaks along their motion from white-hot to orange, hidden behind the scene, and the hot air over the blast wobbles for a second. Debug slider "Explosions", `JAK_ENHANCED_BLAST=<strength>` (0 = off); menu "Explosion sparks", `JAK_ENHANCED_SPARKS=<strength>`. By day (`look.blast_day`, 0 = off) the fireball hides more of what is behind it, its core stays orange-yellow, its light within the highlights' room and its soot darker, and the flash added after the highlights' squeeze only fills the room the pixel has left (the rest as the fire's hue): no white blot over noon sand. `look.blast_punch` (0 = off): an orange-yellow fireball core (no lemon-white), its soot thinner and gone by 1 s, a darker, smaller, shorter dust ring; the game's grey puffs within reach of the last 4 explosions turned to darker, thinner soot that clears over `look.blast_soot_life` (4.5 s; `shaders.tune_soot_dark` / `tune_soot_thin`), their additive sprites (`shaders.tune_soot_flash`) and the game's glow (`look.blast_glow`: the near-white star with rays, worst by night) kept in the fire's orange; lit smoke brightens a puff at most `shaders.tune_smoke_soot_cap` (1.3x, the flash had taken it to 2.6x: milky white; `tune_smoke_soot` 0 = as before). Cost: a few ALU ops per sprite vertex, a loop over 4 blasts per glow on the CPU. With `look.blast_punch` the fireball is drawn past the grade (before it, the day's stop-down and the desert grade took it for lit sand: a see-through ring in the sand's color under the game's sprites): a solid ball standing on the ground, as thick as the ball itself (not as the slice of the ray over the ground), yellow-hot, then deep orange with darker folds, a red lumpy rim, then soot; finer folds as it grows (a vehicle's 10 m ball); its brightest channel held at 1, so no cream core by night. The dust ring stays before the grade. The flash's light dies at `look.blast_flash_fade` (11 /s; at 5 it stood past the ceiling for 0.3 s: a flat orange pool over the ground by day) |
| Gun shot ribbons | Each shot of Jak's guns leaves a ribbon along its path (red grenade streak, thin crackling blue, long yellow tracer, wide wavering dark), drawn with the sprites, depth tested, plus sparks where it hits. Jak 2/3's camera gives w < 0 in front, so the ribbon shader takes the sign the game's sprite shader uses (before, every ribbon was clipped away). By day (`look.shot_day`, 0 = off) a ribbon covers up to 85% of what's behind it with its color and is 1.6x wider, so it reads by hue over pale sand instead of clipping to white; at night it is added light, as before. Test: `JAK_ENHANCED_SHOT_TEST=1` fires a shot ahead of Jak every 0.6 s, each gun in turn |
| Dynamic light shadows | The 8 strongest dynamic lights cast screen-space shadows: 8 jittered steps through the depth buffer toward the light, up to 3 m and short of the light (lamps sit inside their housing), blocked where the depth is in front of the ray by less than 1.5 m. A fire in a barrel leaves the ground around it dark, Jak blocks a torch. Menu "Ombre delle luci", `JAK_ENHANCED_LIGHT_SHADOWS=<0-1>`. Shadow maps for lamps (tuning `lights.shadow_maps` 0-8, default 8: every shadow-casting lamp; the arrays hold that many cubes, 6 MB each, two arrays; two lights in one place share a map; only where the lights' shadows are on, the High preset): the strongest still lamps (`lights.shadow_still_frames` 30 within `lights.shadow_still_m` 0.5 of where first seen: flames jitter ~20 cm; a lamp with a map ranks `lights.shadow_keep_rank` 2 places higher, so flickering fires don't swap slots) get a cube map each (one 512² cube map array, `EnhancedPost::do_lamp_shadows`); the levels' geometry (the sun map's casters) is drawn once per lamp, 2 faces a frame, and kept; each frame only the faces with a character within `lights.shadow_chars_m` (12 m), or within `lights.shadow_chars_cam_m` (15 m) of the camera and in the lamp's reach (Jak under a far brazier), are copied back and get the characters (merc replay). Near plane `lights.shadow_near_m` 0.5 (the lamp's own housing doesn't cast). The composite reads them for those lights instead of the depth march (4 taps, `tune_lamp_map_soft`; `tune_lamp_map_dbg` shows map red / march green, `tune_lamp_map_dbg_slot` one slot only). 8 maps instead of 4: the temple's courtyard braziers (ranked 5th-8th behind lamps up the stairs) now get maps, and the wall's arches and pillars shade the firelight on it instead of a flat wash; slums 7 of 8 lamps, port 5 of 5; cost the same (0.04-0.25 ms GPU, 0.05-0.18 ms CPU, 60 fps). Port 21h: Jak and Daxter cast their real shape instead of a blur; 0.10 ms GPU, 0.09 ms CPU. Spargus 21h, temple braziers, slums 21h (414 character draws): no artifacts, 0.04-0.12 ms GPU, 0.06-0.12 ms CPU, 60 fps either way |
| Haven at night in Jak II | Jak 3's three night effects above run in Jak II's Haven too: the districts (`cty*`) and the stadium's square, from dusk to dawn (`m_town_lights`, `update_scene`). By day nothing changes (32 lights, no sign light, dry), nor in the rooms and out of the city. Jak II counts Jak as inside the Hip Hog (or another room off a street) from some 35 m before its door, so there the ceiling over him decides: `trace_cover` tells whose geometry is nearest above, the room's or the street's canopy. The street lamps' lights (`streets` entries) are off in the rooms too: they cast no shadow, and the district around a room would shine through its walls. Going indoors or at dawn the slots fall from 160 to 32 at 8 a second, never under the lights shown, so the lights over them fade out instead of being cut. At 32 a halo goes by the light's place in the list (the first 16), above by its share: across that limit, both ways, each halo eases over `lights.main_fade_s` from what it drew (`lights.list_ease` 0: switched in one frame; `lights.stab_log` counts such steps as `halopop`). Jak II's own pictures (`EnhancedGlowLights.cpp`): signs `sign-*`, the Baron's neon, the Hip Hog's front, the Praxis sign `praxis-*-on`, the tickers' red panel, the market's `fish-on`, `rugs-*`, `tools-neon-*`, only from the `cty*` pages (the Hip Hog's room has neons of its own); street lamps by texture (`streets` entries: generic districts, industrial, farms, market, palace, stadium), with no light at all by day. The lamp contact shadows ran in Jak II already. The Performance preset makes no depth copy for the composite, so it has no dark nights or damp streets in any of the games; its lamps come from a small pass of their own (next row). GPU at 2560x1600, Maximum, 22h, at the Hip Hog's door (two rounds): 32 lights 18.6-19.0 ms, 117-150 lights 19.5-20.3, with a damp street (0.6) 20.2-21.2 |
| Lamps in the Performance preset | Without the occlusion the composite has no depth copy, and with it went all its lights: at night Haven was black wherever only the lamps light it. Now, from dusk to dawn, the same list of lights and tiles as at Medium goes to a small pass with a depth copy of its own (`EnhancedPost::draw_lamps_lite`, `enh_lamps.frag`; the surfaces' normals as the levels wrote them, from the depth when multisampled). The composite adds its picture in the indirect light's place (unit 7, `gi_strength`: never in use without the occlusion), so `enh_composite.frag` is as it was and still takes the picture for one without depth: no morning veil, no stars over the buildings. The lamps reach as far and have the same hue as at Medium (`night_depth`), though the night isn't drawn darker; vehicles' headlights and Jak's lantern in the desert too. No shadows (nor at Medium), highlights, light on wet ground or in the air, no distant points of light. By day neither the list nor the pass is made. Nor in the caves, mines and temples (the indoor zones and `enclosed` of `world.json`): there the composite puts the game's own picture back wherever it finds no depth (`tune_sky_enclosed_keep`, meant for the sky in the windows), in this preset over the whole screen, so they look as the game drew them. On an RTX 5070 Laptop in the slums of Jak 3 at 22h it takes 0.2 ms and 0.06 for the depth copy at 1920x1080, 0.34 and 0.11 at 2560x1600, and about 0.1 ms of the CPU; the worst place found, Jak 3's bar with 150 lights in one room, makes the whole post 0.8 ms longer at 1920x1080 and 1.7 at 2560x1600, with 0.3 ms of the CPU. Tuning `lights.lite` 0: off. |
| Lamp contact shadows | By lamplight the characters' feet met the ground with no shadow of their own: a lamp's shadow map starts a few cm off the feet and the depth march is let go around Jak, so only the round ground occlusion darkened under them. Every shadow-casting lamp now gets a short contact shadow from the characters (`chr_lamp_contact`, `tune_lamp_contact` 0.8, 0 off): from the lit surface a ray of at most 80 cm along the floor and 1 m up toward the lamp, 8 jittered steps (5 cm apart at the feet, 15 at the end) through the map of the characters' lowest points (the ground occlusion's, `do_chr_occlusion`: 256², 6 m around Jak, seen from below). Where the ray passes over a character's underside that lamp's light is taken away, softer with the distance, each step blurred a little wider and turned every pixel and frame (the TAA averages it); never darker than what the lamp's map or march already give. It reads no depth buffer: nothing from Jak's own body, the bricks or the paving, no box and no dashes at the feet. `tune_lamp_map_dbg` 2 paints it blue. Cost: +0.06 to +0.4 ms depending on the run (slums plaza 22h, 2560x1600; +0.06 over 4 undisturbed paired rounds) |
| God rays | Bright sky smeared toward the sun's screen position (half resolution) |
| Depth of field | Light disk blur from 70 m to 350 m; sky, HUD and near objects stay sharp |
| Cutscene depth of field | The game says when a cutscene plays (`pc-enhanced-set-scene`, `movie?`): nine depth samples around the middle of the screen go into a pixel buffer and are read a frame later (no stall); the focus eases toward the nearest of them (log space). The composite gathers 24 samples over up to 9 px (1080p) with each sample's own blur (thin-lens style, from its distance to the focus): a sample counts where its blur reaches this pixel, something behind only as far as this pixel's own blur, so a sharp face doesn't smear over the background. Replaces the far depth of field while it runs. Menu "Cutscene depth of field"; `JAK_ENHANCED_CINE_TEST=1` turns it on outside cutscenes |
| Bloom | Soft-knee bright pass, 6-level dual-filter blur |
| Grading | Contrast-adaptive sharpen, highlight roll-off, saturation, S-curve, vignette. Per area: the game sends the level Jak is in and the hour every frame (`pc-enhanced-set-scene` from `update-time-of-day`); the level's name picks an area (Haven, desert and Spargus, forest, Metal Heads, underground, volcano, temples, `zone_of`), each with a day and a night look (shadows lifted toward a tint, highlights tinted, saturation, contrast, warmth; `kZoneLooks`), night from 19-21 h to 5-7 h; eased over 1.5 s. Menu "Color grade per area", `JAK_ENHANCED_GRADE=0`. A zone may also have an `"evening"` look (Haven: violet shade, amber light), eased in as the sun goes down (16:30-18:30) and out into the night; tuning `grade.evening` (0 = off) |
| Clouds | By day the sky is ours (`sky_color`: the fog's color at the horizon deepening to blue overhead, the sun's glow and disk, one grey when overcast), blended over the game's; the game's painted cloud cards kilometers out above the horizon (Haven) count as sky and go. Over it a cloud volume (`cloud_volume`): a slab 1100-2000 m up marched in 18 jittered steps through 3D noise (flat bottoms, heaped tops, cover from the weather), each step lit by the sun through two samples toward it, bright forward scattering, undersides in the sky's color, lit from inside by lightning, melting into the haze far out. Clear days (`look.sky_extras`, 0 = off): deeper overhead, a pale haze band hugging the horizon (warmer toward the sun, thicker in the desert) and the sun's aureole; the sun's disk stays the brightest of the sky (warm white, as far as the clouds let it through), not the dark disk it drew when the sky was brought under 0.9 |
| Night sky lights | By night the game's lights drawn over its own sky (Haven's tower beacon, the port towers' searchlights, lamps) are kept over our sky as drawn (game picture minus the game's sky), over its open sky and over its far cloud cards (z > 2.8 km). Before, a card pixel took the beam away with the card: the searchlights were slabs cut clean at the cards' edges, floating mid-air (the user's port shot: on main too, not lane2's WIP). Weighed by the brightest such light on two rings, 1.2% and 3.5% of the screen height (16 taps, sky and card pixels only), not by the pixel's own: per pixel the beams' soft edges and fading tips were squared away (dc * w(dc)). A fixed 10 px reach was too short for a close beam and drew a faint box at its edge. The stars are dimmed only behind the light itself. Faint light alone (rain streaks, card seams) is still let go. Where the level covered a light of the game's sky (the moon behind a card) the sky 3.9% of the height around is the reference. Also at dusk and dawn (the searchlights burn 19:00-7:00): the keep ran only in the game's share of the sky (0 at 19:00, full at 21:00), so the beams faded in over two hours, and at dawn the daytime sharpness keep put the game's pixel back (beam over its still night-dark sky): dark hatched slabs over our pale morning sky. While the sun is low (`dusk`) light drawn over the game's sky is added over ours too (minus what the sprites drew, already put back with the effects) instead of replacing the pixel. Off: `tune_sky_keep_night 0`; `2` = by night only (before the dusk fix); `-1` = per pixel, open sky only (old). Cost: composite 9.2-9.4 ms for -1 / 1 / 0 alike (Haven port under the tower, 22h, rain, 1920x1200); the dusk fix within noise (3.3-5.3 ms for 2 / 1 / 0 at 19.2h, 20h, 6.5h, 1280x720); at 17.8h (no searchlights) the frame diff new vs old is 6.2, under the moving clouds' own 6.9 |
| Sky glows' faint edge | Over our daytime sky the glow sprites' faintest light (their quad's edge) is let go by a soft gate (`smoothstep(0.5k, 1.5k)`, k = `tune_fx_sky_edge` 0.02), not by taking k off all of it: that thinned every halo (sun, moon, beacons) by as much, their middle too. `tune_fx_sky_edge` < 0 = the old subtraction, 0 = all of it kept. No square at the quad's edge (Haven port 16.5h, sun halo crop) |
| Weather | Menu "Weather" (short titles only, no descriptions or tooltips), in this order: Automatic (changes by area and over time), Clear, Partly cloudy, Cloudy, Windy, Drizzle, Rain, Heavy rain, Thunderstorm, Sandstorm, Dust haze, Light snow, Snow, Blizzard, Custom (the log prints it once: `[enhanced] weather menu: ...`). Saved settings, `JAK_ENHANCED_WEATHER=<id>` and `JAK_ENHANCED_WEATHER_SCRIPT` use ids that never change (`kWeatherPresets`, new ones appended): 0 Clear, 1 Automatic, 2 Rain, 3 Sandstorm, 4 Thunderstorm, 5 After rain, 6 Morning fog, 7 Partly cloudy, 8 Snow, 9 Cloudy, 10 Drizzle, 11 Heavy rain, 12 Foggy storm, 13 Light fog, 14 Heavy fog, 15 Dense fog, 16 Foggy rain, 17 Light snow, 18 Blizzard, 19 Dust haze, 20 Clearing, 21 Custom, 22 Windy; 5 and 20 are not in the menu (the automatic weather and scripts still use them); Light fog and Heavy fog close the list (after Custom), only where Enhanced's fog is on (Jak 3, the menu's Fog not Off: see "Fog and heat haze" below); the other foggy ones (6, 12, 15, 16) are not in the menu. Automatic: a four-minute cycle per area, `JAK_ENHANCED_WEATHER_PHASE=<s>` to start into it: in Haven and the forest sunny for the first minute, clouds build, rain at 80 s with a thunderstorm 110-150 s, the sun back out on the wet ground at 160 s, sunny again at 220; fog on early mornings; in the desert light dust that thickens into a storm, on top of the game's own. Automatic per zone (`world.json` "spells"): each zone rolls spells of weather, a new one every period (desert 4 min, Haven and its districts 5, the forest 5, Jak 1/2 outdoor zones 6-10; a new roll on every visit), by its odds times the season's: the desert mostly fair, windy (18%) and sandstorms (30%), a rare shower or storm; Haven fair, windy, overcast, showers and thunderstorms, never sand; indoor zones no weather (wind 0.1). Spells: fair (clouds drifting over, wind 0.1-0.35), windy (a dry gale: no rain or sand, broken clouds, wind 0.7-1.2, the palms and grass thrashing), overcast (0.3), shower (rain, the sun back on the wet ground, wind 0.3-0.6 while it rains), thunder (wind 0.35, 1.25 at the storm's height), fog (the heavy fog, rising and falling over the spell; an overcast spell where Enhanced's fog is off: Jak 1 and 2, or the menu's Fog Off), sandstorm (wind as hard as its sand; in Spargus the sand stays out, `weather.town_dust`, but the palms still bend and the wind still howls), snow (0.2-0.8). Seasons: windy x1.2 in spring, x0.8 in summer, x1.4 in autumn. The log prints one line per spell: `[enhanced] weather spell <name> in <level> (zone <zone>, strength x.xx, period N s)` (also on a zone change). With Automatic picked the menu shows under the Season combo what it is doing: `Now: sandstorm in desert, wind strong, changes in 2:10` (wind calm < 0.25, breezy < 0.6, windy < 1, strong), or `Now: indoors (no weather)`. Test switches (tuning): `weather.time_scale` (default 1) speeds the spells' clock (40: a 4-minute spell in 6 s); `weather.test_spell` holds a spell by id (0 fair, 1 overcast, 2 shower, 3 thunder, 4 fog, 5 sandstorm, 6 snow, 7 windy; -1 off) at `weather.test_phase` of it (default 0.5, its middle) and `weather.test_strength` (-1: the roll's); scenario `weather-auto` cycles them in one run. Wind is a weather quantity (0 still, 1 windy or a sandstorm, 1.5 a blizzard; the Custom mix has a "Wind" slider; settings from older builds with 9 mix values load with the default 0.15): each preset has its own (Clear 0.1, Partly cloudy 0.2, Cloudy 0.3, Rain 0.35, Heavy rain 0.6, Thunderstorm 0.9, Windy and Sandstorm 1), raised by storm, dust, rain and the game's own sandstorm, 0.1 indoors; it eases over ~2 s and sets how much grass, palms and trees sway (`EnhancedWind::gust` = (`weather.wind_calm` 0.45 + `weather.wind_gain` 2.2 x amount) x slow swells and faster surges, 0.3-3: Clear ~0.55-0.7, Windy/Sandstorm ~2.1-2.6), how fast the dust drifts (3 + 9 x amount m/s, the game storm's speed while it blows) and the storm-wind sound (from amount 0.4). Windy brings no sand or rain. Tuning `weather.wind_force` holds the amount (-1 = the weather's). The `[enhanced] wind now ...` log line prints it as `amount`. Sunny (the `vivid` setting): Jak 1's Sandover: saturation x1.38, warm gain, shadows lifted toward blue, a deep blue sky gradient where no cloud is, few clouds. Everything eases in over 4 s; the ground soaks in 6 s and dries in 90. Rain: drops in the world (a 2D DDA walk of grid cells along the view ray, each holding a column of falling streaks; three grids for near, mid and far), splashes on wet level ground, puddles in the dips of a world-space noise with raindrop rings, level ground reflects its surroundings (most in the puddles and at grazing angles), the dynamic lights glint on it and glow with halos in the wet air; characters darker with a tight highlight and the sky on their grazing sides (merc2, `enh_wet`). Thunderstorm (work in progress): darker clouds, a bolt every 1.5-5 s in the sky only (the leader steps down in 0.09 s, then the return stroke, two restrikes, branches), drawn and flashed after the grade so it stays white; the game's own thunder sounds (`thunder-a/b/c`) from the bolt's direction a moment later (`pc-enhanced-thunder`). Tests: `JAK_ENHANCED_BOLT_TEST=<age s>` holds a bolt ahead, `JAK_ENHANCED_RAINBOW_TEST=1` puts the sun behind the camera. After the rain: broken clouds, stronger sun shafts, richer colors, steam lying on the ground, a rainbow opposite the sun (primary and secondary bows). Ground fog: the height-fog integral along the ray, thickest just under the camera. Dust: the game's `desert-dust-storm` sends its intensity and wind every frame (`pc-enhanced-set-dust`); the composite marches 12 steps (jittered) through a volume of 3D noise stretched along that wind and carried by it (rolling clouds, low streamers near the camera, thicker near the ground), then the rest at the average; lit by the sun, brighter toward it |
| Soft shadows | PCSS on the sun shadow map: the same map bound again through a sampler without comparison (`m_shadow_raw_sampler`, unit 13), 12 taps over 1.5 m find the average depth of what's in the way; the penumbra is that gap x 0.02 (0.05 to 1.2 m), filtered with 16 hardware-compared taps on a Vogel disk turned per pixel and frame (the TAA smooths it), the bias growing with the filter. Menu "Soft shadows", `JAK_ENHANCED_SOFT_SHADOWS=<penumbra per m>` (0 = the 4x4 filter) |
| Anti-aliasing | TAA: the 3D world's shaders get a Halton(2,3) sub-pixel jitter per frame (wrapped `main()` in `Shader.cpp`, not the HUD or offscreen passes); `enh_taa` blends the frame into the history reprojected with the camera (depth for the world, rotation only for the sky), Catmull-Rom history fetch, variance clipping in YCoCg against trails, less history on fast pixels. Characters and vehicles (merc) carry their own motion vectors (`enh_motion`, `EnhancedPost::do_motion`, tuning `taa.motion`, default 1): each model of the frame (`EnhancedCasters::instances`) is found again in the last one by name and place (bones' mean, the camera's move taken out, within 3 m), skinned with both frames' bones into an RG16F uv offset where it is the front surface; the TAA takes the nearest pixel's offset instead of the camera's reprojection, so a running Jak or a flying Hellcat keeps its own history instead of smearing (0.09 ms at 2560x1600; `taa.dbg 1` shows them red, `taa.motion_log 1` lists the models). FXAA (Lottes' compact version) when TAA is off |
| Fog and heat haze | Enhanced's own fog, over the game's own (untouched). It gave trouble in all three games and was switched off on 2026-11-06 (`kFogOff`); since 2026-12-22 it is back in **Jak 3 only** (`enhanced_fog_game()`; in Jak 1 and 2 the weather never brings it and the menu doesn't offer it), in two strengths on one level, `m_fog` 0..1 (`fog_now()` turns it into numbers): up to `kFogLight` 0.3 the **light fog** fades in, past it the **heavy fog** thickens out of it. **Light, common**: only the composite's haze (no pass of its own, no measurable cost): the game's fog color, greyed and at night dimmed, over the distance (63% of its share by 420 m along level ground, thinning by e every 60 m up, the sky as if 2500 m away), at most a fifth of the picture. It comes with the zone's own fog spells (`world.json`, a zone's weather `"fog": {"period", "clear", "light", "light_amount"}`: every period a roll gives none, part or all of it; Haven 40/30/30% every 8 min, the desert 55/35/10%), a zone's `"morning_mist"`, and snow. **Heavy, rare**: the `fog` weather spell (`"spells"` odds 0.06 in Haven, 0.03 in the desert, 0.14 in the forest, times the season's; counted at `weather.time_scale` 1000: 10 of 113 spells in Haven, 5 of 158 in the desert): the haze to 150 m and 85% of the picture, the stars gone, the lamps' halos wider (`tune_fog_air`), the lights' bloom spread in the veil (`tune_fog_bloom`) and the volume pass' drifting mist (next row: +1.0 ms at 2560x1600; with "Volumetric mist" off, or shed by the auto quality, the haze stays). As a sandstorm, it hides the minimap while the weather affects play. Menu, "Sky and weather": **Fog** = With the weather / Off / Always light / Always heavy (`fog_mode`, saved; Off takes the morning's low fog too), the Weather combo's Light fog and Heavy fog, and the Custom mix's two sliders. It comes and goes in about half a minute (`fog.ease_s` 10), in a few seconds through a door or after a pick in the menu. Never under a roof: the indoor zones, the `"enclosed"` levels and the rooms of `world.json`'s `"no_fog"` (level name prefixes per game: the bars, the shooting range, Spargus' garage...). What went wrong before, and what stops it now: the low fog grew thicker under the camera and closed a harbour seen from a dock into a milky slab (the haze is never denser below the camera than at it; the heavy fog takes none of the low layer, `tune_fog_low` 0; the volume's mist lies on the ground Jak last stood on, in the world, `fog.world_ground`, and thins above and below it); at night it kept the day's color and washed the dark streets out (`tune_fog_night` 0.5 from the late dusk on, and the scene's own darkness); the game's sky-blue fog color read as paint under grey clouds (`tune_fog_grey`) and its dusky one lay on a bright dawn sky as smoke (`tune_fog_sky_lit`); the lamps' glow flooded a lit quay (`tune_fog_air` 0.5); the surfaces' relights, applied after it, turned the veil chalk white (`tune_fog_keep`: they let go where the fog hides them); the mist was a darker band along a bright horizon (`tune_mist_ambient` 1); fog in the rooms (the roofs above); the pass was shed whole by the auto quality (the haze is in the composite). Tests (tuning, live in one run): `fog.test` 0/1/2 = none/light/heavy whatever the weather and the menu say (-1 off), `fog.mode` 0-3 = the menu's Fog (-1: the menu's own), `fog.log` 1 prints its numbers and the game's fog color, and the log has `[enhanced] fog 0.35 (light 1.00, heavy 0.07; weather wants 1.00, menu 0[, under a roof]) in <level>` at every tenth of change; the numbers: `fog.light.range_m/height_m/amount` (420, 60, 0.2), `fog.heavy.range_m/height_m/amount/mist/volume` (150, 70, 0.85, 1, 1), `fog.moon` 0.12, `shaders.tune_fog_*`. Heat haze: shimmer over the far ground |
| Volumetric mist | `enh_volume`, half resolution: 24 steps along each view ray up to the depth (120 m). The mist is the heavy fog's (Jak 3, previous row; none in Jak 1 and 2, where the pass only does the lamps' glow): a layer on the ground Jak last stood on (in the world: it doesn't rise with the camera or a jump; `mist_ground` under the camera in a cutscene), thinning above it and half as fast below it, drifting as 3D noise in the world, lit by its own color (the composite's haze color: the game's fog color greyed, dimmed at night; `tune_mist_ambient` 1 = all of it, 0.6 was a darker band along a bright horizon) and the sun (Henyey-Greenstein forward scattering; at night the moon, `fog.moon` 0.12 of it); each step tests the sun through the depth buffer (8 steps toward it), so walls darken the mist behind them. Jittered per frame (the TAA smooths it), depth-aware upsample in the composite. The shafts stay soft: crisp ones need real sun shadow maps, which would replace the screen-space test. Lamps and fires glow in the air (`volume.local_lights`, on; 0 = off): the 8 nearest lights within 40 m scatter in a thin air of their own (`volume.light_air` 0.06/m, `volume.light_gain` 1), a soft halo around a torch at night. The halo is integrated along the ray in closed form (`volume.light_shape` 1): a2/(a2+d2) minus its value at the halo's reach (`volume.light_core_m` 1, `volume.light_halo_m` 6), clipped to the sphere, so it is exactly 0 from 6 m out and the dark between the lamps keeps its black; with no mist there is no march at all. `volume.light_shape` 0 = the old marched lobe (with `light_halo_m` 8), which summed to a pale veil over a lamp-lit alley |
| Vegetation density | `loader/EnhancedVegetation.cpp`: when a level loads, its grass and small plants (cutout shrubs of crossed cards, under 1.6 m, standing on the floor) get copies around them, turned, scaled and set down on the floor (the level's upward tfrag/tie triangles on a 2D grid; the floor must continue halfway, so no copies over edges or through walls). Then tufts: on the floor textures the game already grows grass on (under 3+ plants), crossed pairs of the nearest plant's own upright cards, up to 6 / m2 next to the plants and fading out within 4.5 m (patches get fuller, sand and paths stay bare), evenly thinned to a budget per level. Copies and tufts are extra shrub draws with a tier: Classic / Moderate (+1 per plant, a third of the tufts) / Lush (+3, all), switched live in the menu. The desert's height field (kept from the level that has it) counts as another level's ground only if at least half of that level's own small plants over it stand on it (desertb 85%, Spargus' wascitya 4%: it runs on above Spargus' streets, where the game never draws it, and its strewn stones and grass floated up to 8 m over them past the garage), and stones are strewn on it only where the level's own floor right there isn't 0.15-8 m above or below it |
| Climbing plants | `loader/EnhancedVegetation.cpp`: the level's own wall vines (shrubs with a `vine` texture lying flat on a wall: `city-slum-vine` in the slums, the farms' and the forest's) get copies on the other walls within 30 m, fewer further out: turned to face out of the new wall, as high above the floor in front of it as the original, a few cm off it. The wall is the upright tfrag/tie triangles in one plane chained up and down, so a vine only goes where the whole wall is tall enough (pipes and pillars too); one per 2 x 2 x 3 m cell, not next to an original, a budget of 4000 per level. Extra shrub draws: a third in Moderate, all in Lush; `JAK_ENHANCED_VINES=0` turns them off for A/B tests |
| Smoother characters | `loader/EnhancedSmoothMerc.cpp`: when a level loads, the listed models (Jak, Daxter, major allies, common enemies; Jak 3, lod0 and cutscene versions) get one pass of PN-triangle-style subdivision: each edge gets a midpoint curved by its two ends' normals, with UVs and colors per side and the bones of both ends (the 3 strongest), so the game's animations still apply. One midpoint per edge between welded vertices (same place, same bones): UV seams and hard edges stay closed; hard edges and sharp turns stay straight. The draws stay 1:1. Vertices the game moves on its own (`mod_draw`: blend-shape faces, ripple) and eyes keep their triangles, and the edges they share with the rest aren't split, so the join doesn't crack. Menu "Smoother characters" (after a restart), `JAK_ENHANCED_SMOOTH_CHARS=1`, saved as `smooth_chars`; off by default |
| Replacement characters (engine support) | `decompiler/level_extractor/merc_replacement.cpp`, `extract_merc.cpp`, `Merc2.cpp`: a rigged glb in `custom_assets/<game>/merc_replacements/` replaces one merc model at extraction, with `<model>.json` as its switch: joints matched by name to the game's skeleton, the game's eyes and blend-shape face kept on request (now also when no blend shape plays), lower lods sharing it. In Jak 3 such a model gets all its bones and isn't hidden by the old model's effect switches. Faces and animation fidelity are the risk: [docs/character-models.md](docs/character-models.md). Vehicles: [docs/vehicle-models.md](docs/vehicle-models.md). No model ships; untested with one |
| Detailed scenery on TIE | `loader/EnhancedScenery.cpp`: TIE protos (crates, barrels, lamps, small rocks) can be listed in `custom_assets/<game>/scenery/scenery.json` like shrub protos: the model takes each copy's place and turn, fitted into its height, its foot on the proto's foot, tinted toward the proto's texture and lit by the copy's time of day color; instanced and culled per frame, with far versions and impostors if present, dithered against the proto (flagged in the normal's 2 spare bits, `tfrag3.frag`), hidden when the game hides the proto. Not for protos in the wind, with an environment map, or in water. Collision and sun shadows stay the proto's. `JAK_ENHANCED_SCENERY_LIST=1` logs the level's TIE protos too; menu "Detailed scenery", `JAK_ENHANCED_SCENERY=<m>` |
| Trees on TIE (engine support) | `loader/EnhancedScenery.cpp` (`prepare_tie_tree`), `Tie3::render_tree_wind`, `tfrag3.vert/.frag`. A tree is several protos: `scenery.json` takes `"wind:<texture>"` keys (a TIE wind instance, by its texture's name) and `"with": {"<proto>": {"parts": ["<proto>", "wind:<texture>"], "radius": 30}}`: the copies of the parts that reach a copy of the proto through touching boxes (the head on the trunk, the leaves on the head; level by level from all trees at once, within the radius seen from above) are hidden with it, and its model stands upright on the trunk's foot, as tall as they all reached, swayed by its own wind weights, its leaves cut out. Static protos are hidden by the flag in the normal's 2 spare bits (01, or 11 for a tree whose model has a far picture: drawn, and its protos hidden, out to `kTreeReach` 1500 m whatever the level's other models have, `enh_lod_far`: the crossfade back to a tree of another shape shows as a doubled, stippled one); a wind instance goes by the reach of the model it stands with (`TieTree::enh_wind_replaced`, `enh_wind_far`) and hands over on the same dither (`enh_tie_band` in `tie_wind.vert/.frag`). Seen from below its horizon such a model keeps its `_lod1`, not the coarse version, out to `scenery.tilt_reach`. A tree's model is drawn opaque with its own cutout, not with the game's foliage draw's blending. `scenery.thin_size` (4 m; shared code, but Jak 1 and 2 have no `scenery.json`): impostors of bigger copies are never thinned out far away. `<model>_imp16.png` (+ `_nrm16.png`, `impostor_rebake.py --grid 16 --cell 128`): 16 x 16 views in place of 12 x 12. `JAK_ENHANCED_SCENERY_EXTRA=<file>` reads a second list after `scenery.json` (tests with the editor kit's models, which never ship). Nothing is listed in the shipped `scenery.json`: no tree or palm model made for the game's exists yet. Checked with stand-ins (oasis: 69 palms, 613 parts hidden; forest: 697 wind instances replaced, or 677 of them hidden as parts of their trunks). |
| Desert props | Four original models (tree, bush, boulder, scavenger cart) strewn around the desert start as placed objects (`placed.json`, group `desert_props`; models in `local/editor-kit/jak3/scenery/desprop_*`, not shipped yet): `scripts/enhanced/desert_props.py` cleans and sizes each one in Blender (merged doubles, degenerate triangles, specks; base color only, 1-2K), writes its wind weight in COLOR_0 (tree: leaves 0.6 + height 0.4; bush: height) and a `<model>_col.glb` stand-in collision (trunk cylinder, hull, box); `scenery_import.py` makes the far version and impostor; `desert_props_place.py` sets them on the dunes' height field (hfrag), away from the levels' geometry and the start, tilted a little with the slope. A placed model with its own weights sways by them (`shrub_inst.vert`, a few cm, the weather's wind: more in a sandstorm); placed objects cast sun shadows (their far versions, `enhanced_placed_shadow_draw`) |
| Palms and trees in the wind | Trunks nearly still, fronds and leaves swing, as hard as the weather's wind blows: each preset and each spell of Automatic has a wind amount (0 still, 1 windy or a sandstorm), storms, rain and dust add to it, and `EnhancedWind::now` = (`weather.wind_calm` 0.45 + `weather.wind_gain` 2.2 x amount) x slow swells, 0.3-3 (see Weather): Clear ~0.6, Windy and Sandstorm ~2.2-2.6. Below a light breeze the trees fade to still (`tune_tie_calm` 0.3: still under 0.3, full sway from 0.7), and past 1 the fronds swing more than in proportion (`tune_tie_frond_gale` 0.6 more per unit, wind ties too; was 0.15) and the base swing is `tune_tie_frond` 0.10 (was 0.03, too faint at full wind for the user), so a breeze (Clear) visibly sways, Windy reads as wind and a storm or sandstorm most, without tearing. Test switch: `weather.wind_force <amount>` in the tuning file holds the wind amount (-1 = the weather's); scenario `weather-palms` (desert-start, Clear, noon, photo camera, amounts 0 / 0.15 / 0.6 / 1.2 in one run, each checked on its `[enhanced] wind now` gust). Measured on a desertb palm crown (photo camera at 3862/59/388, mean pixel change between frames 0.4 s apart at 240x135, 4 pairs per level, one run): sway off 3.10 (noise: clouds, sea), amount 0 2.83 (calm: still), 0.15 (Clear, a breeze) 3.87, 0.4 5.17, 0.8 (Windy) 7.81, 1.2 (storm, sandstorm) 9.50; at 960x540 4.43 / 5.80 / 7.44 / 10.23 / 11.98; displacement paint: trunks dark, fronds red, no torn fronds at 1.2. Spargus: wind now follows the amount there too (0.62 at 0.15, 2.4-2.9 at 1.2, wind ties get the same calm fade and gale). Desert-start fps unchanged (58.4-60.0, vsync). Wind on grass and trees off: static TIE and tfrag get wind 0 (`enh_tie_wind.y`), wind ties none. Desert palms (desertb/e/h) are static TIE, Spargus' palms a static TIE trunk under a game wind tie (crown, fronds, beard: its origin up in the crown), Haven's slum trees game wind ties; static TIE and tfrag both get weights now. At load `EnhancedTieWind.cpp` classes each texture: trunk = trunk/bark/root/stump; leaves = a cutout with a plant's name, or any other part of a tree or palm (des-palm-top: the crown and frond stems, so the blades don't tear off them). A leaf vertex stores its height (dm) and its **reach**: meters to the nearest trunk point of its plant (trunk points thinned to 0.5 m, hashed in 2 m cells), or with no trunk near its height capped at 1.5 m (bushes, planters, hanging vines; they used to lean up to ~30 cm). `tfrag3.vert` (TIE and tfrag; TFragment now sets `enh_tie_wind`): the trunk leans `tune_tie_trunk` 0.006 m per meter of height (a 10 m palm: ~4 cm calm, ~18 cm in a sandstorm; was 0.0015), a leaf adds `tune_tie_frond` 0.10 m per meter of reach (downwind push and a bob, phased per plant: a 4 m frond tip ~20 cm calm, ~1.2 m in a sandstorm) plus the old 3.5 cm flutter; `tie_wind.vert` the same on the wind ties' leaves, reach = distance from the instance's axis, the wind turned into the instance's own axes (`enh_tie_frond`); their shear uses `tune_tie_trunk` too. Switches: `shaders.tune_tie_wind 0` still (as the game), `tune_tie_trunk 0.03` + `tune_tie_frond 0` = the old whole-tree lean; 10 paints the weights (trunks green by height, leaves blue by reach), >= 20 paints how far each vertex moves (red = 30 cm) at strength tune-19 (22 = a sandstorm's). `JAK_ENHANCED_TIE_WIND_LOG=1` logs classes, spots and wind ties per level. Verified at the desert-start oasis (displacement view, new vs old, calm and x3): trunks stay dark, crowns move; old: whole palms red. Load: desertb 90 ms. Cost at 1600x900: GPU 6.85 vs 6.80 ms off, 60 fps Wind ties (Spargus palm crowns on static trunks, Haven slum tree tops): one sway phase per tree (from its origin, so fronds don't stretch); a crown on a static trunk also moves at its origin by that trunk top's lean (the origin's height over the plants' foot field, 0-12 m, kept in `TieWindInstance::enh_lean_h`, not saved; `tie.crown_lean 0` off); `tie_wind.vert` paints like `tfrag3.vert` at tune_tie_wind 10 and >= 20 (`enh_tie_paint`). Verified with a held photo-mode camera (tuning `debug.photo 1` + `debug.view [x,y,z,yaw,pitch]`, game still, so frame pairs 0.5 s apart differ only by the wind): Spargus palm (wascityb 1770/-332) crown pixels changed 0% / 2.3% / 9.1% at tune 0 / 1 / 3, trunk 0.00-0.01%; Haven slum tree (ctyslumb 631/-252) crown 0.2% / 5.2% / 12.8%; the trunk/crown joint at x3 shows no gap (the beard covers it), with or without crown_lean. `tree.wind_leaf` marks both wind draws of wascityb (palm-leaf-worn, palm-beard) and ctyslumb/c (tree-top, flowerbed-flowers). Weather wind (`[enhanced] wind now` log): calm 0.71, desert sandstorm spell ~2.0 (not 3: speed/9 + 1.4 x dust, so tune_tie_wind 3 at calm ~ a sandstorm); Spargus streets and Haven get no sandstorm (town_dust 0, no dust in Haven), only rain/storm raise it there (0.96 seen). Sandstorm fps at 1280x720 with two other games running: desert 57-60, Spargus 59-60, Haven 57-58, wind on vs off within noise (GPU 16.5 vs 16.7, 15.5 vs 13.4-17.0 ms). |
| Grass that bends | The game sends Jak's position every frame (`pc-enhanced-set-player`) and up to 8 enemies, passers-by and vehicles within 30 m of him (`enhanced-update-pushers` in nav-enemy.gc: `enemy` 1.1 m, `rigid-body-object` 2.6 m); grass and leaves (cutout shrubs) near them lean away and press down, tips most, feet not at all, on top of the wind |
| Dense grass without a grid (v2) | `shrub_grass.vert` + `loader/EnhancedGrass.cpp`, the blade fields (painted zones and the forest's ground-class fields): each 4 m tile's R2 sequence turned one of 8 ways and every blade jittered by about its spacing (no diagonal rows, no seams at the tiles); patches, dry tips and the ragged border from a 256x256 noise texture (`enh_noise`, unit 14, 4 channels, made in `make_gl`) at rotated scales 1.7/5.3/11/35 m (no 4 m squares), the 35 m one varying height x0.75-1.25, density x0.7-1 and tone +-20%; soft clumps on a 0.9 m grid turned 31 degrees (0.6 m ground-class; blades drawn 12% / 10% toward them, sharing half their height, lean and tone); each blade its own reach on one curve through the levels' (18 m for the densest, 26 / 60 / 170 m at 640 / 160 / 0 of 1536), thinning blade by blade instead of a ring at 26 and 60 m, going blades get thinner, not shorter; gusts are two noises rolling downwind (no parallel stripes), short grass bends less; ground-class color bilinear between the half-meter spots (no 0.5 m squares), feet 0.65 instead of 0.35, per-blade shade 0.9-1.1 (no dark dots). The 64 m ground-class squares bake their lushness 2 m past their edge (the blur goes on into the neighbor) and a square with a little grass next to a full one gets a field too (no straight cuts). Switch: `shaders.tune_grass_v2` 0 = the old grass (live), `tune_grass_lod_near`, `tune_grass_clump`, `tune_grass_clump_ground`, `tune_grass_v2_foot`, `tune_grass_v2_gain`, `tune_grass_v2_up`, `tune_grass_v2_spot`. Forest field (foresta, photo camera -755/44/928): grass vs path floor luminance 0.93 (was 0.87). GPU at 1280x720 (v2 0 / 1 alternated in one run, another game sharing the GPU): forest 9.3 / 8.9 ms, oasis 7.5 / 6.4 ms, 60 fps both **By reach**: a tile draws only the blades whose own reach passes its nearest point (7 counts a level, `grass.by_reach`), brush zones draw their circle only (`grass.zone_clip`): 310k -> 172k blades in the oasis at 2560x1600 (Maximum), 0.67 ms with it (GPU not shared; without it about 1.1-1.25 ms, not cleanly measured; the shore's own cost not measured), pixel-equal within the frame-to-frame noise. **Shore** (Jak 3): over `grass.shore` (1.2 m) of height above a zone's water line the grass thins and shortens, the line itself moved by a noise (the oasis's line is 12 m up its pond's banks: full grass ended there as a cut carpet). `grass.edge_soft` (1.5 m) blurs the painted lushness, `grass.cover` (off) leaves out what lies under another ground. Tests: `[enhanced] spans` in the log (`EnhancedGpuSpan`: grass, scenery, shrub-all, tie-all, tie-wind; ms and blades or triangles a frame), `grass.test_off/test_lods/test_discard/test_time`, `JAK_ENHANCED_GRASS_PROBE="x0,z0,x1,z1[;...]"` (a zone's height, lushness and the floors along lines), `debug.travel` 12-16 (oasis, forest, volcano, stadium, rubble). |
| Varied meadows | `shrub_grass.vert`, the painted (non ground-class) v2 fields, e.g. the oasis meadow: by area, from three more noise-texture reads, each stretched with smoothstep(0.3, 0.7) (two smooth noises averaged bunch around 0.5: unstretched, the areas were hardly ever there): 16 m turned 31 deg: low lawn patches x0.55 (blades x2 wider, x1.4 denser, no wispy blades: they cover the sand; lighter, fresher green, lighter foot) and tall lush ones x1.5 (deeper, cooler green and foot, a slow extra swing), several of each across the oasis, blended over a smooth band; 30 x 4 m streaks turned 37 deg: dry straw streaks (smoothstep(0.6, 0.74), strength 0.8), warmer/cooler green, sway amount x0.7-1.35; 6.1 m: breaks their borders. Mean brightness about plain v2's (overview 88 vs 84 of 255): the contrast is between areas. Every blade picks a kind by chance, so the areas blend without edges: thin wispy (x0.5 wide, taller, sways x1.3 and faster, at most x1.6; up to 50% in their drifts, none in lawns), broad (x1.8 wide, shorter, deeper, stiffer), seed head (thin stalk x1.35, a tan spindle on its last 26%; not in lawns), a tiny flower (white / yellow / lilac bud just over the grass, 0.6% of the blades and up to 15% in flower patches, mostly in lawns; albedo held to 0.12-0.35, no glow at night); each blade also its own width x0.75-1.3, flutter speed and a lag of up to 0.8 m behind the gust. Heads and the stalks' extra height fade into plain blades from 33 to 51 m, before the tiles drop to 2 segments: no pop. Switch: `shaders.tune_grass_variety` 0 = plain v2, 1 varied, 2 debug paint (lawn red, lush blue, between green, dry yellow; tips: wispy white, broad black, seed head orange, flower magenta), live; `tune_grass_var_lawn`, `tune_grass_var_lush`, `tune_grass_var_kinds`, `tune_grass_var_flowers`, `tune_grass_var_dry`. Test hour: `debug.hour` only applies with `debug.photo` 0 (photo mode pauses the game), so set it, wait ~12 s, then photo. Oasis (Maximum preset, 1280x720, another game on the GPU, 0/1 alternated twice, 16 s each): GPU 12.5-14.1 / 8.1-13.2 ms, 60 fps either way, no measurable cost; motion (frame difference 0.25 s apart, 3 pairs): 7.8 / 7.6 of 255 |
| Footprints and ruts | The game sends whether Jak stands on soft ground (the ground's collision material: sand, dirt, snow, swamp) or drives (`pc-enhanced-set-player`, w); the renderer drops a print every 0.7 m of walking, left and right in turn, or a rut piece every 0.5 m of driving (two tracks 1.7 m apart), keeps 48 for 30 s, and the composite presses them into the flat, non-green ground around them: darker inside (the over-bright sand is brought to 1 there first), a lighter rim. Menu: "Impronte nella sabbia"; `JAK_ENHANCED_PRINTS=0` off, `JAK_ENHANCED_PRINTS_TEST=1` lays a row of each beside Jak every 10 s |
| Lit smoke | The 8 strongest dynamic lights of the last frame go back to world space (`g_enhanced_smoke_lights`); the particle renderer (Sprite3) brightens and tints the normally blended particles (smoke, dust, steam) near them per vertex, with the post pass's falloff: smoke over a fire glows orange, an explosion's lights its own cloud, lamps tint the steam at night. Menu: "Fumo illuminato"; `JAK_ENHANCED_LIT_SMOKE=<strength>` (0.8, 0 = off). The game draws its blended dust and smoke (Spargus' ground dust `dirtpuff`, the dust around walking citizens) at one fixed tan whatever the hour: in a dusk street they stayed noon-bright and glowed yellow-ochre over the darkened ground, flat sheets among the grass. Now the grey and tan ones (not flames, eco, magic, nor an explosion's soot) take the scene's light (`g_enhanced_fx.light` = 1 - night, `enh_scene_light`), the lamps' light added back on that shade: dark in the dark street, warm by a torch, as before at noon and golden hour. `shaders.tune_smoke_ambient` (1, 0 = as before), `tune_smoke_night_floor` (0.3 of the game's color at deep night); only the pictures named like dust or smoke (`bigpuff`, `dirtpuff01`: `EnhancedSpriteFx::is_dust`), so splashes, foam, glints (`tinyspeck`) and eco keep their color at night. The glow itself (golden hour, before the night darkening) was the composite's light effects: a thin puff's coverage in the copy's alpha (0.03..0.25) was below the dust mark, so its soft edges counted as light and came back ungraded with the effects' gain. The mark now takes any coverage from 0.005 to 0.06 (`shaders.tune_fx_dust0/1`, enh_composite and enh_bloom_down; 0.03/0.25 = as before): Spargus 18h, the dust's light-effect weight (`tune_fx_debug` 2) from ~2000 pixels to 0, explosions still glow |
| Far view | The background (tfrag, tie) no longer skips what the game's precomputed visibility leaves out for the camera's spot (coarse cells made for the PS2: buildings popped in round corners and over rooftops); everything in the view frustum is drawn, depth-tested as usual. Actors were already drawn at their best LOD with no distance limit on PC. About the same cost here (renderer ~3 ms/frame either way). Menu: "Distanza visiva estesa"; `JAK_ENHANCED_FAR_VIEW=0` for the game's culling |
| Softer load-in | A level that starts being drawn (loaded, or back after half a second away) dithers in over 0.4 s instead of popping in whole: its tfrag, TIE, shrubs, the detailed scenery and impostors on them, its grass fields and its characters and props (`background_common.cpp` `enhanced_level_fade_in`, the same 4x4 dither in `tfrag3.frag`, `shrub.frag`, `shrub_imp.frag`, `merc2.frag`). Only a gap of `bg.fade_gap` frames (30) restarts it: with 2 a level that skipped a few frames while Haven loaded dithered again and again. The placed objects have their own fade (they come back near a tree, `placed.fade_in` 0.4 s), and the last tenth of their 400 m reach fades them out instead of a cut (`placed.fade_edge` 0.1). Off: tuning `bg.fade_in 0` (all), `fg.fade_in 0` (characters), `bg.fade_scenery 0` (scenery and grass), `placed.fade_in 0`, `placed.fade_edge 0` |
| Load doors wait for the renderer | The game's load doors (`com-airlock` and its kinds: Spargus garage <-> desert, Spargus' airlocks, Haven's) open only when the game's levels behind them are loaded AND the renderer has them (`airlock.gc` `enhanced-door-render-ready?`, called from `destination-loaded?`): `pc-enhanced-level-ready "<bsp>"` (kmachine.cpp, from `Loader::publish_ready` once a frame) is 1 uploaded (all loader stages: geometry, textures with their HD and PBR maps, detailed scenery), 2 drawn and still fading in, 4 placed objects' models still loading. Door levels resolve aliases (`desert-game`) and borrowed levels. At most 8 s (`*enhanced-door-wait-max*`) past the game's own condition, then the soft fade stays as the fallback. Levels a door opened onto are shown whole, not dithered in (`pc-enhanced-level-whole`, `enhanced_level_fade_skip`). Log: "[enhanced] load door <name> ready after <s> s" (on a timeout also the level waited on). `*enhanced-door-wait*` #f turns it off. Measured (Spargus garage <-> desert, on foot via debug.route): 5.1 s extra wait on the first cold entry into Spargus, 0.0 s once warm; no dither after the door opens. |
| Test pad and routes (test runs) | Automated runs that really travel instead of teleporting, so levels stream in as in play (`game/sce/libpad.cpp`, pad 0 only, nothing when the keys are absent). Tuning `debug.pad` = [left x, left y, right x, right y, buttons]: sticks -1..1 (left y -1 forward), buttons a bit mask (X 16384, Triangle 4096), pressure full (the cars' throttle is X's pressure). `debug.route` = [x0, z0, x1, z1, ...] m: the left stick steers toward each point from the camera's view (on foot camera-relative, in a car the camera sits behind it), `debug.pad`'s buttons held meanwhile (X = gas); `debug.route_mode` 0 on foot (a jump when stuck 1.5 s), 1 vehicle; `debug.route_reach` 10 m; `debug.route_flip` 1 the other side. The log has "[enhanced] route ..." once a second and per point. With `debug.vehicle` 13 (Sand Shark) a desert drive from desert-start out to z 1760 m and back into the wasdoors garage, then a walk into Spargus. Placed objects log "[enhanced] placed objects fade in" each time their fade starts. |
| Metal and glass | `loader/EnhancedMaterials.h`: each level texture gets a material from its name (metal: metal, steel, pipe, chrome, iron, grate, gold, copper...; glossy: glass, window panes, marble, crystal, wet...; old or dirty ones stay plain; rougher classes in a step of the normal length that the composite still reads as plain scenery: wood and walls with less of a wet sheen, rusty metal without reflections, painted metal as a coat, tile softer than glass; `JAK_ENHANCED_MATERIALS=-1` paints the classes). TFragment/Tie3 set it per draw (`enh_material`), the background shaders write it in the normal target's 2-bit alpha (1 plain, 2/3 metal, 1/3 glossy). The composite gives metal a reflection of its surroundings (a short screen-space march, else the screen where the ray leaves) tinted by its own color plus a broad sun highlight, glossy surfaces an untinted Fresnel reflection and a tight highlight; faded out from 60 to 120 m. A screen hit on a surface's back (its level normal along the ray) is rejected and the ray goes on; the fallback (the screen where the ray vanishes) is trusted only where that pixel is sky or 40-150 m off, and an untrusted reflection keeps 0.3 of its weight (no smeared copy of Jak or a near wall, no flat fog color on walls facing the camera). The water's screen-space reflection (Hi-Z trace and its march) rejects back-face hits the same way (a dock's or crate's top seen from below); its fallback is unchanged. With ray-traced reflections on, the trust is 1 (unchanged). `shaders.tune_hiz_dbg` 3 = the old reflections (metal, glass and water), 4 = the trust in grey. Checked: ctyinda with Jak in front of the metal rail (the old fallback put a red copy of his scarf on it), dusk 18.6h and night 22h, the slums window panes at 12h and 19h, Haven port water at 18h, RT on; the cost is within noise (Haven port 18h 1600x900: composite 6.64 vs 6.66 ms, steady 60 fps). Menu: "Metallo e vetro riflettenti"; `JAK_ENHANCED_MATERIALS=<strength>` (0 off, -1 shows the map: metal red, glossy blue; 2 left half only) |
| Ray-traced reflections | `loader/EnhancedRayTrace.cpp`: when a level loads (loader thread), its static tfrag and tie geometry (most detailed LOD, world space; no water, glass or shrubs) goes into a bounding volume hierarchy (binned SAH, 4 triangles a leaf; Spargus 160k triangles in 0.06 s, 12 MB). Each triangle keeps its texture (a 64x64 layer of a texture array, mipmapped, sampled with its UVs; mean color as a fallback) and its first vertex's time-of-day color. The post pass uploads each level's hierarchy once and copies the levels in use into three shader storage buffers (OpenGL 4.3); the composite (`rt_trace` in enh_composite.frag) traces a ray through them where the screen-space reflection misses (off the screen, behind something): water within 200 m (faded out from 150 m, up to 400 m away), metal and glass (60 m). A hit is shaded like the game's background (time-of-day color at the current hour x 2 x the texture's mean color) with distance haze, so reflections are dark at night. Characters and actors aren't in it. Off by default for now (still has artifacts); menu "Ray-traced reflections"; `JAK_ENHANCED_RT_REFLECTIONS=0|1|2|3` (off, on, traced only, the traced color alone on the water with misses in magenta), `JAK_ENHANCED_RT=0` doesn't build the hierarchies. No hardware ray tracing: OpenGL has no access to it, so this is a software tracer in the fragment shader |
| Ray-traced ambient occlusion | `enh_ssao.frag` (`rt_occlusion`): 6 cosine-weighted rays of 3 m from each pixel within 80 m through the same hierarchies, a hit counting more the closer it is; the result is the darker of it and the screen-space occlusion (characters aren't traced, so their contact shadows stay screen-space), then the usual depth-aware blur. Off by default for now (too slow in play); menu "Ray-traced ambient occlusion", `JAK_ENHANCED_RT_AO=0`, `JAK_ENHANCED_RT_AO_LENGTH=<m>`, sliders in the debug window |
| Surface relief | The textures' light and dark read as small bumps (bright = raised): the composite tilts the surface normal along the brightness slope (screen-space tangents from the depth, not across depth edges) and shades it by the sun, within 30 m. No tessellation: the PS2 meshes are too coarse to displace, and the post pass can't move geometry. Menu: "Rilievo delle superfici"; `JAK_ENHANCED_RELIEF=<strength>` (0 off, 2 left half only) |
| Parallax relief | Rock and brick or stone walls (by texture name; solid ones, never cutouts, blended draws or decals) really stand out near the camera: the background shader marches the view ray through the texture's brightness as height (4-8 steps, full to 4 m, gone by 20 m), the picture moves, depth doesn't. Jak 3 for now. Slider "Relief (parallax)"; `JAK_ENHANCED_PARALLAX=<strength>` (0 off) |
| Walls repeat less | The terrain's anti-tile sampling for walls whose texture really repeats (uvs past one tile, per axis, checked when the level comes up), out to 60 m. In the background shader, not the composite: the post pass only has the finished picture. Offsets in quarter tiles, so courses of bricks stay in line. Jak 3 for now. "Walls repeat less"; `JAK_ENHANCED_WALL_NOTILE=0` off |
| Character light | `merc2.frag`: a rim of the key light around the silhouette and a soft highlight; light wrapped past the terminator, warm (skin and cloth scatter it), and a cool rim from the ambient light on the shadow side. Menu "Character lighting" |
| Level normals | The levels have no normals (their light is baked into the vertex colors): the loader computes smooth ones when it unpacks tfrag, tie and shrub (vertices welded by position, faces more than 60 degrees apart kept out of each other's average; envmapped ties keep the game's own). The level shaders write them to a second color target of the game's framebuffer (opaque, depth-writing draws only), taking the triangle's own face normal where the smooth one strays from it (hard edges). The post pass uses them for sun shadows, dynamic lights, the sun relight, SSAO and SSGI, and still rebuilds normals from depth for water and particles. Characters (merc) write theirs too, the same way (their smooth normals are in view space: turned to world, the face's where they stray) |
| Water reflections at the picture's sides | Every reflection on the water faded to the world's tone over the 8% of the picture's width by each side, whatever the view: a haze tied to the screen that ate the mirrored walls as the camera turned. Now `water_side_fade` (enh_composite.frag): 1.2% where the mirrored point is about as near the side as the pixel itself (the picture holds it up to the edge), widening to the old 8% the more the camera looks down (a narrow fade cuts there). Less of it, not gone: what stands past the picture's side still has to fade. Haven port, two views 8 degrees apart, change of the outer bands on Maximum: 12-19% less in 3 of 4 readings (noon both sides, 23h right), the same at 23h left. `tune_water_dbg` 84: the old fade |
| True PBR | `scripts/enhanced/pbr_maps.py` (run by `hd_setup.py` right after the 4x upscale, CPU, parallel, cached by key; 8 processes; Jak 3: 5644 maps in 30 s, 333 MB) makes a companion for every HD texture from its 4x picture: half its size, R G a tangent-space normal (height = the brightness high-passed from a texel to a sixteenth of the picture, set to a common contrast, Sobel), B a roughness offset (rougher where busy and in the hollows), indexed by `<tpage>/<name>` in `out/enhanced/pbr/<game>/index.txt`. `loader/EnhancedPbr.cpp` reads them on the loader thread with the level (kept only when half the HD texture's size: a texture whose HD version the decompiler refused isn't its) and uploads them with its textures; none installed: as before, but for a character's remade texture with a relief of its own, which gets the PBR light anyway (`pbr.on 0`: not). The background shader (`tfrag3.frag`, unit 11) tilts the level normal by the map with a cotangent frame from screen-space derivatives (the levels have no tangents), strength and roughness by material class (`PBR_K/PBR_R/PBR_RR`: rock most and polished, sand soft and rough, walls, wood matte, metal, glass none), and writes the roughness as 6 bits in the albedo target's spare low bits (10-bit target, 8-bit textures; albedo alpha 1 = coded, the other level shaders write under 2/3). The composite (constants only, `PBR_*`: no uniforms there) shades the map's bumps against the normal without them (`own_normal`: averaged over the 30 cm around the pixel that lie on its own flat face, by the depth; replacing the luminance relief there, gone by 40 m), adds the sun's GGX highlight (Smith, Schlick) to the plain classes with the sun's strength read back from the picture (lit color over the texture's own), takes the Fresnel's share out of the diffuse (a face never taken for more edge-on than its plane is: the smooth normals of a slab's rim lean up to 20 degrees out over the edge, and with them as they are both terms painted whole faces of Spargus' stone slabs near black, up to a hard edge), all through the sun shadow map and AO, out to 300 m; the lamps' highlights take the roughness (GGX's Blinn-Phong equivalent); metal and glass keep their reflections with the map's roughness, faded from 80 m (was 60). Characters (merc2, mode 3 of `enh_relief`): the map's normal and a GGX key-light highlight per part (skin, cloth, leather, metal tinted, hair). Menu "True PBR (normal and roughness maps)", `JAK_ENHANCED_PBR=0` (no maps read: as before), tuning `pbr.on 0` (off live). Jak 3's simulated cloth (scarf, tunic, skirts: prim strips, `generic.frag`) takes them too: normals made from the strips each frame and the wearer's key light (`EnhancedCloth.cpp`), tuning `pbr.cloth` 0 = as the game draws it, 1 = PBR without the post's lamps, 2 = and the post lights it as the body (default); Jak's animated textures (face, arms, hair) take the map of the slot's name (`pbr.anim_slots`); remade textures with a relief of their own keep it and get the PBR light. `pbr_maps.py` also covers the textures with a shine or holes in their alpha (`<model>-alpha3` in the cache; in the levels only the solid ones with a shine, by name neither water nor glass): Jak 3 now 5048 maps for 16405 textures (333 MB). `hd_setup.py --refresh` makes the missing maps once (`out/enhanced/pbr/<game>/set.txt`), only where the 4x pictures are still in the cache; a map whose picture is gone stays, and a list shorter than the old one isn't taken. `JAK_ENHANCED_PBR_DIR` reads the maps from another folder (tests). The albedo target (now 10-bit RGB10_A2) is on whenever PBR is, even with `lights.albedo` off (`albedo_on` 0.25 = PBR only); like the level normals it is filled only when SSAO runs, so the Performance preset (SSAO off) shows no PBR on the levels |
| Rock near and far alike | Desert rock and rocky ground (wascity-ground-01: Spargus outskirts by the torch bunker, desert-start) read the same as you walk toward them: before, far off a uniform pale yellow, close up covered in black speckles and cracks. Measured on rocky-ground pixels in distance bands, high-frequency detail over vanilla's: close up 3.6-6.4x, 20-40 m 0.8-1.3x. Causes, in order: (1) the PBR relief: the half-size maps' bumps lose ~5x of their slope to the mips by 40 m (RMS 0.28 at mip 0, 0.18 at 2, 0.11 at 3, 0.055 at 4), and close up the composite's shade, clamped at -0.5 x `PBR_RELIEF` 1.6, turned a pit facing away from a low sun to a fifth of its light; (2) the ground's sun relief, its slope taken over 6 cm, so each pebble texel shaded as a dark pit; (3) its pebble grain at full strength near, gone by 15-50 m. Fix: `tfrag3.frag` `enh_pbr_gain`: the map's relief x`tune_pbr_near` 0.5 at full size, (lost slope)^`tune_pbr_keep` 0.6 given back as the mip coarsens (anisotropic lod, slope capped at ~70 deg); `enh_composite.frag` (constants only, no uniforms): `PBR_RELIEF_DARK` 0.15 (the relief's dark side rolls off: at most ~24% darker), the ground's slope over at least two pixels, `GROUND_RELIEF_DARK` 0.7 (was 0.55), `GROUND_PEBBLE_NEAR` 0.4, `GROUND_DARK_SOFT` 0.4 (the grain's and the plates' dark side, near and far alike), its plates out to `GROUND_PLATES_FAR` 60-140 m and onto the far color, which also keeps `GROUND_FAR_GRADE` 0.7 of the near grade's darkening (`GROUND_MOTTLE_FAR` 0: the near mottling not carried far). Result, walking toward the same slab (Jak at ~45/25/12/3 m, cloud shadows off, detail over vanilla's): noon slab 0.82/2.21/2.24/2.08x -> 0.76/1.27/1.20/1.18x (near/far 2.5x -> 1.55x), its mean 0.67/0.62/0.56/0.57 of vanilla (3 m vs 25 m -8%), dark pixels at 3 m 23.5% -> 14.9%; noon ground 2.04/1.10/1.98/2.38x -> 1.48/0.83/1.04/1.41x, mean 0.65/0.63/0.67/0.70; 8:00 (low sun on the slab) slab 1.26/1.26/1.02/0.98x -> 1.24/1.09/0.76/0.74x, ground 2.29/1.18/2.25/2.49x -> 1.58/0.95/1.53/1.82x, ground mean 0.59/0.59/0.55/0.54. Light and shadow still read. Off: tuning `shaders.tune_pbr_even 0` (the maps as before; 2 = a one-frame A/B test, right half only, assumes a 1280 wide window), `shaders.tune_ground_fine -1.8` (the composite part as before): together they match the pre-change shaders (frame difference at noise level). Cost: none measurable, 60 fps at 1280x720 windowed, GPU 9.7-10.2 ms on vs 10.7 off, post 6.4-6.5 vs 7.0-7.2 ms. At 8:00 the slab close up is 24% darker than at 25 m in ours and in the old path: the sun shadow map marks its face unlit close up (`sun_lit` ~0.02) while vanilla lights it, not this change. Lane1's stronger `PBR_K` constants multiply with this gain: check them with it on |
| Sand detail material | A tileable PBR detail laid in world space over the desert sand: the game's HD sand keeps its color, the material adds grains and small ripples (normal), a roughness offset and a little AO. `scripts/enhanced/detail_materials.py` makes `game/assets/enhanced/materials/sand_detail.png` (512 RGBA: R G normal along world X/Z, B roughness offset, A AO; from our own seamless sand art, wrap-pad seam test, height = luminance band-passed at grain and ripple scale, Sobel) and `detail.json` says where it goes (rules by texture name and class, e.g. `des-sand-grass-01` on tfrag/TIE, and `"hfrag"`: the desert's dunes). 0.9 m tile plus a copy 2.7x as big turned 37 degrees, their weights varied by a slow noise; slopes added UDN-style to the level normal (tfrag3.frag after the PBR map's, hfrag.frag); full to 5 m, gone by 45 m (`shaders.tune_detail_fade`), mips flatten it farther. The dunes shade the fine normal themselves by the sun, its height capped at 55 degrees so the grain still reads at noon. Off: menu "Sand detail material", tuning `detail.on` 0, `JAK_ENHANCED_DETAIL=0` at boot (no file read); off in the Performance preset. Strength `shaders.tune_detail`, `tune_detail_shade`. |
| Rocky ground detail (desert-start's slab) | The big flat slab at desert-start (wascity-ground-01, rocky ground) read as a soft, blurry plane: its remade 1024 picture (`texture_remade/_all`) is smooth, and its PBR map (256) was made from the old HD picture, so no relief matched it; the composite's ground grain only shades brightness. A second detail material, `ground` (`ground_detail.png`, 512, from the composite's own generated rocky-ground art: stone plates, cracks, gravel; `detail_materials.py --only ground`, soft AO: min 0.8, else cracks read as black specks and the slab went 10% darker), is laid on it in world space through `detail.json` (rule by name + `"class": "ground"`; rules now take `rock` and `ground` classes), 2.2 m tile, normal 1.0, rough 0.25, ao 0.3. At desert-start, slab crop (high-frequency \|dx\| / mean luma, on vs off): noon 2.58 vs 2.05 (+26%), mean 108 vs 113; 8:00 3.07 vs 2.37 (+30%), 72 vs 78; at 16:30-18:30 the slab lies in the hill's shade (no change, as it should). Cost: two texture reads on that texture's draws only, 60 fps held; GPU on/off at 1600x900 within noise (another test game on the GPU). Off live: `shaders.tune_detail_rock 0` (the sand's material kept); with the sand's switches too. |
| Motion blur | Camera only: each pixel reprojected into the previous frame's camera; sharp within 10 m (Jak), skipped on cuts |
| Sea reflections | Screen-space rays on the far sea (depth kept right after OCEAN_MID_FAR) and the near sea (OceanNear made to write its surface, then the depth restored); ripples plus a long open-sea swell (normals only, calm in the shallows), Fresnel, sky fallback (a ray that lands on the game's far ocean with no sky over it keeps that fogged picture instead of the flat fog color, which drew light/olive blocks along the far sea by day; tune_water_dbg 52 = old); in shallow water the sea bed is bent by the waves (refraction, only where the bent ray still lands under water) and lit by drifting caustics. The flat see-through discs the game draws a few cm over the water (splashes, ripples) stay water, and the game's own color shows through wherever it is brighter than ours. Splashes: the game's sprites (foam, drops, ripple rings) are put back over our water from the copies around the sprite buckets (T23 before, T24 after, its alpha 1 - the blended sprites' coverage, capped by the color change): texture, alpha falloff and soft edges as drawn, only the foam lit like the wake's foam (dimmer at dusk: what the blended sprites covered and the pale, low-saturation spray), coloured light over the water (shots, their flash, eco, lamp glows, light beams) at the game's strength, out of the grade at gain 1 like the other effects over water. The splash's ripple mesh (`skel-generic-ripples`, warp bucket, drawn after T24, writes depth) is recognised where the picture changed since T24 near the water: it stays water (above the surface up to 3 m, under it with the depth before the near sea as the bed) and shows the picture before it, so the flat pale-blue hexagon of the game's water and the tan slab over a swimming Jak are gone. A jump into the water (falling > 5 m/s, then stopped) leaves a wake point marked as a splash (w + 20): a wide ring racing out with a thinner one behind and a broken foam line. Off: `tune_water_dbg 35` (shader, as before), tuning `water.splash_ring 0` (the ring); `tune_water_dbg 36` sprites only, `37` warp/water/disc mask, `38` every sprite dimmed (first version), `39` foam weight. From ~20.8h the dusk path fades into the old rule (copies stop at full night), no jump. Cost: composite 3.18 vs 3.19 ms at 1280x720 (Spargus sea), 3.34 vs 3.32 ms (Haven canal 18h). Shore foam (the sea's foam along the waterline) is lit like the wake's: full white in the noon sun, dimmer at dusk, night-dimmed, darker in the sun's shadow, never darker than the water under it (the old fixed white glowed along every shore after sunset). Off: `tune_water_dbg 40` (fixed white), `32` no shore foam. Spargus shallows (standing camera, 12h): foam cells +8 luma over none old, +4..7 new; composite 3.24 vs 3.26 ms (19.5h, 1280x720) Water look (2026-11): each place its own colors (desert: teal shallows, clear blue out; Haven: grey teal; tuning `water.place` 0 = the old ones), the body x`water.body` (1.5, Haven half as much more) by day, the grade's tint only 0.4 on the water (its brightness kept: the warm desert gain turned the teal olive-black), Fresnel f0 0.04, a 0.08 least reflection, sky scatter 0.06, grazing reflections up to a full mirror (the far sea takes the low sky's color), the sky's own color (not the fog's) where a ray lands on the sea, the sea's bed shows through 0.9 m (was 0.35), turquoise over sand, the shallows' clearness fades over 14-23 m with smootherstep (the light disc round the camera) and the far mirror over 40-140 m with the ripples calmed by it (the ring at 25-50 m), the small octaves warped by a slow noise field and turned by 0.61 rad (the noise table's 24.6 m repeat seen from above; the glitter too), two fine drifting ripple octaves (5.5 and 11 /m) with sharper sun sparkles on them, shore foam in bands running up the beach with a breathing waterline, a 15 cm wider wet edge. Constants `WATER_*` at the top of enh_composite.frag (no new uniforms); `tune_water_dbg` 60 = the whole old look (live A/B), 61 old colors, 62 full grade, 63 old fresnel/sky, 64 old clearness/near fade, 65 old mirror reach, 66 no warp, 67 no detail/sparkle, 68 still shore. Spargus sea swimming 12h: water luma 0.15 -> 0.34 (turquoise blue); Haven port 12h 0.16 -> 0.22, 18h 0.19 -> 0.26, 22h equal; motion between frames 0.5 s apart +49%; composite 2.53 vs 2.55 ms (Haven port 18h, 1280x720, Maximum); with another game running: Spargus sea 19.5h 7.11 vs 7.19-7.41 ms old, ctygenb canal 18h 7.65 vs 7.71 ms old. Ponds stay still and take no shore foam (only the wet edge). The dark polygons on the sea seen from high up are the sun shadow map's shade (tune_water_dbg 16 removes them), not the water look. Test boots need JAK_ENHANCED_PRESET=2: the Performance preset has no water reflections, so none of this. Jak 1: the game's own sea is the water's body (`water_unify` 0 there; tuning `water.jak1_unify` 1 = our body, as before; `tune_water_dbg` 80 swaps the two in a running game). Its sea is a bright turquoise, twice our body's brightness: the game's picture showed through all over it (the "brighter than ours" rule above), our dark body left as smudges that crawled in the darkest bands of its texture and of the reflections only the parts brighter than the sea, as loose bars. Now the mirror, the glints and the shore lie over the sea as the game drew it, every level and hour in its own colors, and the sky's share of the mirror is `WATER_GAME_SKY` 0.25 (what the traced ray finds mirrors in full; `tune_water_dbg` 82: the sky in full too, a milky pale sea). The game's picture has no day sky in Jak 1 (black, only the night's stars; test boots at least): a reflection that reads a black sky pixel where our day sky is drawn takes our sky's color there (`water_own_sky`; `tune_water_dbg` 81: off, the near sea mirrors black, to a hard line where the far part mirrors the far sea). Jak 1 only, and none of our sky under a roof. Past the edge of Jak 1's sea tiles its picture has a black plane with a depth far behind: seen from high up, the lake behind Sandover, Forbidden Jungle's river, a strip at Rock Village and behind Misty Island, all of Boggy Swamp's sea. There the body is ours in the fog's color (85% of it from 450 m), so it joins the far sea next to it (`tune_water_dbg` 83: off, near-black shapes). Pure black only: at midnight the game's sea was never under 7/255. Sentinel Beach 12h, 2560x1600, Maximum, another game on the same GPU: composite 6.14 ms vs 6.40 before (two 10 s windows each, alternated), GPU frame 25-27 ms both; luma range over 8 frames above 20/255 on 1.9% of a sea region's pixels vs 5.0% with our body |
| Desert sand | `scripts/enhanced/desert_sand.py`: the jak3-ue5 Tripo sand tile, color-matched to the Wang atlas, in `out/enhanced/desert_sand.png`; the hfrag dunes sample it in world space every 64 m instead of the Wang montage |
| HD textures | Made by each player from their own disc, never shipped: the launcher asks once per game and runs `scripts/enhanced/hd_setup.py` (pip, Real-ESRGAN downloaded into `out/tools`, texture dump, `hd_textures.py` 4x into `custom_assets/<game>/texture_replacements`, `--hud` and `minimap_maps.py` into `out/enhanced/hud`, levels extracted again). Decals/cutouts/glass keep their original alpha, and their colors are upscaled from an opaque copy (Real-ESRGAN blacks out the color under alpha 0, and many of them are drawn opaque with something else in their alpha: a face's gloss, eyelids, hair. Daxter's cutscene face was black); an update that changes how they are made redoes them once (`hd_setup.py --refresh`, the launcher after an update; `out/<game>/hd-version.txt`); the decompiler skips a replacement that doesn't match its texture scaled back down (texture names aren't unique). HUD and menu art is loaded at runtime with its texel scale (`EnhancedMapTextures.cpp`), so it needs no new extraction. The Tripo icons are new drawings and live in the repo (`game/assets/enhanced/hud`); their cells not redrawn are see-through magenta, filled from the game's own atlas |

**In-game menu: `\`** opens and closes it (EnhancedPost::draw_menu): every effect on/off, lamp
strength, population and the minimap (shown by default, `JAK_ENHANCED_MINIMAP=0` hides it:
`pc-enhanced-minimap?` in hud-map's update-values!; its size, `pc-enhanced-minimap-size`), the time of day (six hours, a slider, a frozen
clock) and quick travel to nine continue
points (the piazza, port, Hip Hog, slums, industrial zone, central sector, Metal Head city, Spargus,
desert). The renderer queues one request, the game polls it each frame
(`pc-enhanced-poll-request`, `enhanced-menu-update` in logic-target.gc). The cursor is freed from
the mouse camera while it's open.
Three presets at the top (Classic: the game as it was; Medium: the costly passes off, i.e. mist,
SSGI, depth of field, god rays, motion blur, the lights' shadows, refraction and caustics;
Maximum: everything). The menu is in English. The menu's choices (switches, vegetation, population, minimap) are saved to
`enhanced-settings.json` in the game's settings folder whenever they change and loaded at the next
start; the environment switches below still win over them, and are only written to the file if the
player then changes something in the menu.

Environment switches: `JAK_ENHANCED=0` (vanilla look; in a running game tuning `debug.classic` 1 applies the Classic preset and 0 puts the settings back, for ON/OFF shots in one run; `debug.hour` <0-23> holds that time of day while it is set, `debug.jak1_fy_old` 1 gives Jak 1's post passes the projection scale they ran with before (Jak II's and 3's, 512/416 x 0.5, where Jak 1's vertex shaders use 512/448: every position rebuilt from the depth 1.86x too tall, the sea mirroring the coast around a false horizon), for an A/B in one run, `debug.blast_every` <frames> sets off the test explosion in front of Jak every that many frames (0 stops), `debug.blast_radius` <m> draws every explosion at that size), `JAK_ENHANCED_TAA=0` (FXAA instead of TAA), `JAK_ENHANCED_SHADOWS=<strength>` (0 = screen-space shadows only), `JAK_ENHANCED_SHADOW_CASTERS=0` (only the static level geometry in the shadow map), `JAK_ENHANCED_MIST=<density /m>` (0 = off) and `JAK_ENHANCED_MIST_SUN=<x>`, `JAK_ENHANCED_LIGHTS=<strength>` (0 = no dynamic lights), `JAK_ENHANCED_HOUR=<0-23>` (set the time of day after boot, for testing), `JAK_ENHANCED_ENEMIES=0` (debug boots: keep the start-of-story city; by default they get the late-game factions, Krimson Guard and Metal Heads out in the streets), `JAK_ENHANCED_WATER_SIM=0` (no swell, refraction, caustics), `JAK_ENHANCED_TP=<x,y,z>[,yaw]` (test boots: move Jak there, meters/degrees), `JAK_ENHANCED_VEGETATION=0|1|2` (classic, moderate, lush: default), `JAK_ENHANCED_VINES=0` (no extra wall vines), `JAK_ENHANCED_POPULATION=0|1|2|3` (Haven's passers-by, traffic, guards and Metal Heads: half, the game's, double: default, 3.5x; the enemies, Metal Heads and KG robots, 6x and 10x instead; at most 40 of a kind, guards 16; also in the menu, live. The traffic engine keeps 40 inactive slots a kind (was 20) and 254 active per tracker (was 126), its spatial hash 509 objects; nav meshes take twice their `nav-max-users`, and a citizen whose mesh is full goes back inactive), `JAK_ENHANCED_CENSUS=1` (any game, also the full one: log every 5 s how many guards, Metal Heads and citizens are alive and where Jak is; `2` also every process type), `JAK_ENHANCED_GRASS_PUSH=<m>` (the radius grass bends away from Jak in, 0 = off), `JAK_ENHANCED_NORMALS=0` (normals from depth only; `2` shows them: left the ones used, level normals in color, right the depth-rebuilt ones), `JAK_ENHANCED_MENU=1` or `<kind>:<value>` (menu open from the start, plus one queued request: `1:23` hour, `2:<continue point>`, `3:x,y,z,yaw`, `4:0` frozen clock, `5:1` on the jetboard, `6:<0-3>` population, `7:<frames>` a harmless test explosion in front of Jak every so many frames, `8:<type>` into a vehicle), `JAK_ENHANCED_SUN_YAW=<deg>` (turn the sun around the up axis, for testing), `JAK_ENHANCED_AO_DEBUG=1` (occlusion and
shadows alone, logs the sun), `JAK_ENHANCED_SUN_FLIP=1` (mirror the sun, for testing). The renderer
logs `[enhanced] average N fps` every 5 s.

Rock lying on the dunes (the desert's flat tfrag rock patches, their rims painted as the sand): tfrag3.frag
reads the hfrag's height grid (Hfrag.cpp hands it over each frame with the dunes' mean time of day light)
and tags rock pixels within ~0.6 m of the dunes, facing up and lit like the dunes as "rock on sand"
(normal tag 0.756-0.82); the composite then grades them as sand, so no pale polygons ring the patches at
golden hour while the dark middles keep the rock grade. Off: `shaders.tune_rock_on_sand 0`; 2 shows the
weight (red rock, green sand), 3 the baked light (R 0.5 = as the dunes) and texture (G), with
`tune_raw_view 1`. Thresholds: `tune_rock_sand_h` (m), `tune_rock_sand_up`, `tune_rock_sand_lit`.
4 shows its three factors (R height, G facing up, B light), 5 the raw measures, 6/7 the same with the
other level draws hidden, 8 the blended draws by class, 9 the sand cover's alpha.

The pale wedges that still ringed those slabs were the game's blended sand layer painted over the rock
(sand in the game's picture): blended draws don't write the normal target, so the pixels kept the rock's
tag and the composite lit them as rock. Blended sand-class tfrag/tie draws (Jak 3) now blend their normal
and tag into the normal target by their coverage (rgb only, the class alpha kept; EnhancedMaterials.h
sets the mask and blend, tfrag3.frag's `enh_blended` 2 writes the coverage): those pixels grade as sand.
Off: `shaders.tune_sand_cover [0, 0]` (default `[0, 1]`: the alpha range from none to all). The composite's
rock-on-sand tag window reaches 0.85 for the blended tags.

Thin dark line along a ledge's edge (desert-start's slab at noon): the rim vertices' normals lean out over
the edge with the wall below; seen almost edge-on from above they crossed the view plane, the composite
(which turns normals toward the camera by their own sign) turned them down and the sun's light left 2-4 px
dark. tfrag3.frag keeps the written normal on its face's seen side. Off: `shaders.tune_normal_side 0`;
`tune_shadow_dbg 9` / `10` show the world normal / the meter-wide one the sun's light uses.

Parallel test games: `JAK_ENHANCED_INSTANCE=<n>` (1-99) moves gk's listener and goalc's nREPL/debug
ports up by 10*n (jak3 instance 2: gk 8134, nREPL 8201) and names the logs `jak3_i<n>.*.log` /
`compiler_i<n>.*.log`; `og_repl.py --instance n` talks to that goalc. `scripts/enhanced/multi_run.ps1
-Count 3 -Game jak3 -Start desert-start -Seconds 60` starts that many small windowed games, each with
its own config dir made from `local\testcfg`, and prints alive/crashed, fps and RAM for each.

Crashes: `scripts/enhanced/crash_collect.ps1 [-Hours 24] [-Out <dir>] [-Watch [-ProcessId <gk pid>]]`
(run through `[scriptblock]::Create`) lists gk crashes from the Application events 1000/1001 (faulting
module+offset; `unknown` = GOAL code, the offset is then the address), matches each to its
`log\jak3[_i<n>].*.log` by the process start time and to `%LOCALAPPDATA%\CrashDumps\gk.exe.<pid>.dmp`,
and prints time, instance, last level lines, `[enhanced]` lines, asserts and a 40-line log tail; `-Out`
also writes a markdown report and a zip (logs, dumps unless `-NoDumps`). `-Watch` waits for the next
crash. Read-only: it never starts or stops a game. gk keeps only ~10 logs per name, so collect soon.

## Gameplay (GOAL, live from the REPL)

| Change | Global | Default |
| --- | --- | --- |
| Jetboard top speed and acceleration everywhere | `*enhanced-board-speed*` | 1.35 |
| Guns fire faster | `*enhanced-gun-fire-rate*` | 1.5 |
| Ammo capacity | `*enhanced-ammo-mult*` | 2.0 |
| Desert vehicle driving modes | `(enhanced-drive-mode 'classic / 'sport / 'turbo)` | sport (1.35x torque) |
| Hellcat L2 ultra turbo | `*enhanced-hellcat-boost-max*` (`*enhanced-hellcat-boost-force*` 0..1 stands in for L2) | 1.0 (50 m/s up to 100 m/s) |

With `gk` running: `goalc --user-auto --game jak3`, then `(lt)`, `(mi)` (loads the project's types),
then e.g. `(set! *enhanced-board-speed* 1.6)`. `scripts/enhanced/og_repl.py "<form>"` sends forms to
the REPL's nREPL port (8181) from scripts; `scripts/enhanced/capture_window.ps1` screenshots the game
window. Useful forms: `(send-event (ppointer->process *time-of-day*) 'change 'hour 7)`,
`(start 'play (get-continue-by-name *game-info* "wascitya-top-of-stairs"))`.

City sounds: Haven's sound banks share six half-slots (`city-sound-expand-want-list`); the Krimson
Guard's and the Metal Heads' banks (`citykgf`, `citymhf`) take two each, the vehicles' (`citycarh`:
engines, ignition, thrust, crashes), the Freedom League's, the passers-by's and the district's one
each. With both factions out in the streets the vehicles' bank was the one left out, so stolen cars
and bikes were silent: `update-sound-info` (cty-borrow-manager.gc) now puts it first. Names the game
plays that no bank has (`guard-hit`, `damage-pops`...) are just leftovers, not missing sounds.
`JAK_ENHANCED_MENU=8:<vehicle type>` puts Jak in a new vehicle (0-2 bikes, needs ctycarb; 3-5 cars,
ctycara; 8 Hellcat, in the desert only) once its level is in, for testing.

Desert Hellcat: the Hellcat Jak flies in the War Factory's sky battle (task `factory-sky-battle`, type
`h-warf`, vehicle type 8, levels/factory/h-warf.gc and warf-projectile.gc, LFACTORY.DGO) is parked on the open sand by
the Spargus wall (2544.8, 222.4 m, nose toward the canyon, on the ground probed there); Jak gets in
and out with triangle. The menu's "Hellcat in the desert" (City section, Jak 3, saved as `desert_hellcat`,
`pc-enhanced-desert-hellcat?`) turns it off: no deshcat, none parked; one Jak is flying goes once he's out. It's the mission's, handling, guns, thrusters and
sounds: it takes off with the mission's start (a second at 50 m/s) and never stops, flying at 37.5 to
50 m/s (x throttle, square brake); left stick x turns it, banking hard; left stick y climbs (back) and dives
(forward); r1 fires `gun-warf-shot` from the nose, homing on what's ahead (four at once, then one a
second), l1 the `warf-projectile` missile and its blast (8, one back every 20 s); circle lands it: it stops and
comes down level (its own leveling torque in place of the mission's, which pitches it along its path) to rest
hovering on the ground with Jak in it, flying as the empty one meanwhile (none of the mission's thrust, which
never lets it go under 37.5 m/s); x or the stick back takes off again with the mission's start
(`[hellcat] landed by circle at <y> ground <g>` in the log). L2 is its ultra turbo, as the jetboard's (it had nothing on L2): the trigger as pressed (L2 held: full), eased in and out, pushes it from 50 m/s up to 100 m/s (`*enhanced-hellcat-boost-max*` 1.0, apply-gravity! in desert-hellcat.gc, its drag made up for; the vehicle camera then goes over to its string point, cam-states.gc, so it keeps up), with the board's stronger motion blur and wider view, and long purple-violet flames out of both thrusters as big as it's pressed (up to 8 m by 2.5 m: a 3D-sprite core, violet glows, glitter, a short glowing trail; parts 5470-5473, logic-target.gc). Its thruster flames are fac-part.gc's 2761/2762
and the missile's trail and muzzle flash warf-projectile.gc's, as GAME copies (parts 5450-5460, group 1690,
logic-target.gc), and drawn so they show: the game launches them as 2D sprites, and those drew nothing here
(day or night; 3D sprites and glows do), so the flame is a 3D sprite facing back along the exhaust
(`*particle-quat*`, birth-func-set-quat), the blue around it and a glow on the missile (the factory's unused
2909, 5461) use the glow flag, and a 3D streak (the gun's beam, 5462) follows the missile; its blast also sets
off the KG robots' explosion (group 219), the hemisplosion sphere's art not being drawn here. Its sounds, `hellcat-engine`,
`-boost`, `-bank`, `-fire`, `-firealt`, damage loops and explosion, all in `factory2` (the engine, boost and bank loops
lost their ids each time the ship went back to waiting, h-warf's vehicle-method-106, and stayed silent: parked first,
ours always did; they get new ones), which player-control
swaps in for `desert2` through the vehicle manager's `extra-bank` while Jak flies (dflut, firetorch,
cactus, waterfall sounds are out meanwhile). What the factory's arena had and the desert hasn't is changed in
deshcat's copy of it only (desert-hellcat.gc; LFACTORY.DGO loads its own): its altitudes are absolute (it
can't fly below 314 m, climbing fades out from 400 m, `ascention-atten!`, minalt and maxalt), here they're the
same band over the ground under it (floor 8 m up, ceiling ~120 m over that); its arena (290 m around the
factory, `*h-warf-center-of-level*`) is gone; Jak can get out (vehicle flag #x400 keeps him in, in the
mission), even in flight, and the empty Hellcat comes down to the ground and stays there (the mission's has no
gravity of its own at low speed and blows up when it stops against something); the missile's blast sphere
gets deshcat as its level (factoryb, in the factory). Its code and art are the `deshcat` level
(`dgos/deshcat.gd`: the hover-vehicle code as HGA.DGO carries it, warf-projectile.o, h-warf.o, the
Hellcat's art and the blast sphere's (`hemisplosion`, FACB's), `ctycarc`'s bsp, so `ctycarc.fr3` draws the
Hellcat; the sphere isn't in it, so only its particles show), loaded into wasall's borrow slot 0 (now 496 KB,
was 405) while no task wants that slot (`enhanced-hellcat-update`, logic-target.gc) and Spargus isn't coming in: once one
of its levels (waswide, wascitya, wascityb, wasleapr) is wanted or in, deshcat isn't asked for, and the
Hellcat goes first (`deshcat-release`: Jak out of it if he's flying, banks back, its shots gone), before
deshcat unloads (asking for it again at the gate, in the city's level swaps, crashed the game). `want-levels`
(load-state.gc) keeps deshcat wanted: the desert's streaming lists dropped it, and now and then the loader discarded
it before it was asked for again, the Hellcat gone from under Jak.
`JAK_ENHANCED_HELLCAT_TEST=1` (test boots): Jak walks up, gets in, climbs by the stick, turns, fires both
guns, lands with circle and takes off, dives down to the floor and gets out in flight by himself, with `[hellcat-test]` log lines for screenshots (the test stick is
`*enhanced-pad-leftx/lefty*`, drawable.gc; pads in other windows are ignored). `=2` and `=3`: into Spargus
from the desert in the Hellcat or on foot (the gate's level swap, then carried to wascitya-start), with
`[spargus-test]` lines.

Ambient sounds (`game/sound/common/enhanced_ambience.*`): ten loops in
`game/assets/enhanced/sounds` (light rain, heavy rain, dripping, night wind, storm wind, crickets,
birds, frogs, waves, a city's hum; 48 kHz stereo WAV) mixed on top of the game's sound in `Player::Tick` (989snd, all three games).
`EnhancedPost::update_scene` sets each one's level every frame: the rain from the weather's rain
and storm, the dripping once the rain stops while the puddles last, the storm wind from the
thunderstorm and the sandstorms, the zone's `"ambience"` in world.json (`crickets` and `wind_night`
at night, `birds` by day, `frogs` mostly at night and in the wet, `wind`, `waves` and `city`
always), a little lower in cutscenes. The audio thread fades them (2.5 s), follows
the game's sfx volume (group 0) and goes quiet while the sfx group is paused (the pause menu). Menu:
"Ambient sounds" (volume, 0 = off). The loops were made with ElevenLabs' sound effects and leveled
by `scripts/enhanced/ambient_sounds.py` (`--convert` redoes the leveling from the downloads; the
last half second of each is faded into its start, so the seam doesn't click).

3D audio and area reverb (`game/sound/common/enhanced_spatial.*`, 989snd): 989snd's pan table only
knows left and right, so a sound behind Jak sounded like one in front. Each sound effect's voice gets a
head shadow from its pan (0 ahead, 90 right, 180 behind): a one-pole low-pass (~2.5 kHz) blended into the
far ear and, for what's behind, into both (`Voice::Run`; music, group 1, untouched). The voices of
everything but the music also go to one stereo reverb (6 combs + 2 allpasses a side, a pre-delay and one
early echo), mixed in `Player::Tick`; its preset comes from the zone (world.json `"reverb"`: desert
`dry`, Haven `street` with a slap off the walls at 70 ms, `under`/`temple`/`metalhead`/`volcano` `cave`
with a 2.6 s tail; no key: dry outdoors, cave indoors; a roof over Jak outdoors: `room`), the presets
easing into each other over ~1.5 s. Menu (Sound and subtitles): "3D audio", "Area reverb";
`JAK_ENHANCED_AUDIO3D=0|1`, `JAK_ENHANCED_REVERB=0|1` win over it. Log: `[audio] reverb <preset> (on|off)
3d on|off sends <voices>` every 20 s and on each change (measured: desert `dry`, ctyport `street` with
7-9 voices sending).

Smooth animation (Jak 3, `process-request!` in joint.gc): the game's logic and skeletons already run
every rendered frame at any frame rate (OpenGOAL), and a fractional frame already blends two keys; what
stepped is the blend itself: straight lines from key to key, so a joint keeps one speed between keys and
changes it at once on each (Jak's idle hand: the same speed for 8 frames, then another; 16 at 120 fps).
Now Catmull-Rom over the key before and after the pair too (the two middle keys first, so the quaternion
flip test lines the outer two up with them); it still passes through every key, and costs nothing when
an animation sits on a whole frame. Measured on the same hand: speeds ramp (`... 4 4 3 2 1 0 1 0 2 ...`)
instead of plateaus with jumps (`6 6 6 7 7 2 2 2 ...`). Menu "Smooth animation" (City section),
`JAK_ENHANCED_SMOOTH_ANIM=0|1` (`pc-enhanced-smooth-anim?`).

Feet on slopes (Jak 3, `enhanced-foot-ik` in logic-target.gc): the game's own leg IK (`leg-ik`,
`target-update-ik`) probes the ground under each foot, puts the foot on it, tilts it to the ground's
normal and blends off when the foot is lifted, but it can only bend the leg: a foot over lower ground
(downhill, the step below) hung in the air. The drawn body (`cspace-offset`, which Ashelin's and Sig's
skins follow too) now drops to the lower foot's ground, at most 35 cm, eased at 1.5 m/s; full standing
and walking, gone by 7 m/s, and off wherever the game turns the leg IK off (air, ledges, vehicles, the
board). It is taken back before the collision step (`pre-collide-setup`, which eases `cspace-offset`)
and forgotten if a state set `cspace-offset` meanwhile, so it never builds up. Measured on Spargus'
stairs (`wascitya-top-of-stairs`, two steps down): lower foot 22.9 cm under Jak's ground point, body
dropped 22.9 cm. Menu "Feet on slopes", `JAK_ENHANCED_FOOT_IK=0|1` (`pc-enhanced-foot-ik?`).

Subtitles: smaller than the PS2's by default (bank scale 0.65 in Jak II and 3, 0.38 in Jak 1, in
`subtitle*-h.gc` / `pc/subtitle.gc`); the menu's "Subtitle size" (Small, Medium, Large = the PS2
size, Extra large) multiplies it (`pc-enhanced-subtitle-size`, percent), and the Jak II/3 subtitle
box grows with it.

Minimap (Jak II and 3): drawn at 4x (512 x 512, `ProgressRenderer::kMinimapScale`, mipmapped),
and the district maps (`map-...` in `...-minimap` pages, 4-bit) redrawn at 4x as they load
(`loader/EnhancedMapTextures.cpp`: each output pixel takes the color covering most of it, from a
blurred mask of each color, so the edges are smooth and the colors stay flat). The game still
addresses both in its own texels: `enhanced_texel_scale` gives the direct renderer the factor
(`tex_px_scale` in the direct shaders).
Smaller by default: the menu's "Minimap size %" (70, `pc-enhanced-minimap-size`) scales the map, its
icons, Jak's arrow and the ring together (`enhanced-minimap-scale` in `minimap.gc`, hud-map's draw
in `hud-classes.gc`), the bottom right corner kept in place.
HD art, loaded instead of the game's when present, a whole multiple of the texture's size:
`out/enhanced/hud/<game>/<tpage>/<name>.png` (made on the player's machine from the games' art, not
in git: the district maps, the HUD and menus 4x) or `game/assets/enhanced/hud/...` (new drawings, in
git: the Tripo icons).
`scripts/enhanced/minimap_icons.py` redraws the 47 icons of `mini-map-icons` with Tripo
(image to image, four sheets of 12 with a description of each; 8x atlas), and
`scripts/enhanced/minimap_maps.py` redraws every district map at 4x in a modern style (the same
shapes; calmer palette, raised blocks with a lit bevel and a shadow on the streets, outlines, deeper
water with a light rim; the painted maps of the desert enlarged with Real-ESRGAN).

Ashelin and Sig (Jak 3, played in Jak's place). Ashelin's pistol carries 200 rounds in all: a 20-round magazine,
reloaded (1.1 s) from the reserve; with both empty R1 only clicks. The HUD shows her total (`n/200`); ammo
pickups while she plays (yellow, red, blue) refill her reserve up to 200. Sig's Peacemaker (Jak's gun-dark-1) has
its own 100 shots: while he plays they sit in Jak's dark ammo slot (Jak's own dark ammo parked and given back
unchanged when he is Jak again; the dark max reads 100 then, so dark pickups refill him up to 100). Both pools
start full the first time the character is used and last for the session (not saved). Ashelin's snap kick
carries her half as far as Jak's punch (`*enhanced-ashelin-kick-travel*` 0.5, scaling the running attack's
align speed; the pistol whip keeps Jak's). Their attacks are their own moves (`enhanced-moves.gc`): Jak's target stays in his
punch and spin-kick states (physics, momentum, hit spheres, sounds), the character's bones are aimed along
a pose table instead of taking Jak's pose. Ashelin, square: a karate front snap kick; with her pistol out:
its grip brought down from over her head. Sig, square: a forward elbow strike
(`JAK_ENHANCED_SIG_BOXER=1`: a jab and a straight); with his Peacemaker out: its butt thrust forward;
circle: Jak's own spin kick, in Jak's pose (`JAK_ENHANCED_SIG_BACKFIST=1`: a spinning backfist). The tables (`enhanced-move-tables.gc`) are made by
`scripts/enhanced/char_moves.py` from generated motion clips (Higgsfield Kimodo, original motion, kept in
`local/higgsfield/motion`, not in git): key poses on a stylized timeline, as rig-independent directions.
Hit and dying, Ashelin plays her own clips (thrown back and kip-up, dying on the spot). In vehicles and
on ledges the characters' hands and feet are put where Jak's are (two-bone IK).
`scripts/enhanced/chars_review` measures their animations against Jak's in a running test game.

### Physical ragdolls (Jak 3, `engine/physics/enhanced-ragdoll.gc`)

Menu "Physical ragdolls" (on), `JAK_ENHANCED_RAGDOLL=0|1` wins over it. The game's ragdolls (`ragdoll.gc`: a chain
walked from the hips, no masses, limits as springs) are simulated by a position based solver instead, with the game's own
`ragdoll-setup`s; damage, hit points, states and missions are the game's. Off = the game's code, unchanged.

- Steps of at most 1/60 s; bones have masses, elbows and knees are hinges, the rest cones with a twist limit (from the
  joints' names). Every bone's sphere is swept through the background, then held off the plane it touched, with friction.
- Some types are drawn mirrored half the time (`coin-flip?`: guards, predators, city grunts, frogs...). The game's solver
  moves the mirror plane with the body, so a push off a wall becomes one through it; here the plane stays put while
  the body is simulated and the world's side (blow, gravity, collision, root) is reflected (`rd-flip-pos!`/`-dir!`).
- The blow lands on the bones near the hit point and turns the body about it. Inner damping grows once it lies down; at
  rest it sleeps. A living character starts to get up only after landing (the game's test could pass in mid air).
- Killed crimson guards, metal head predators and monster frogs only had a death animation: their setup is made from
  their skeleton (`rd-auto-*`); the gun stays in the hand. Never while alive (no animation to get up with).
- 12 bodies at once. More, and ragdolls hung on animated bones, use the game's solver (after a direct death their joints
  now start with the animation's speeds, the game's own only gave them to the first); guards, predators and monster
  frogs beyond 12 play their death animation. About 0.05 ms a body a frame.
- `*rd-force*` 0 menu, 1 on, 2 off, live from the REPL.

### Physical ragdolls (Jak II, `engine/physics/enhanced-ragdoll.gc`)

The same menu switch and variable. Jak II has no ragdolls of its own, so this is the solver alone, on a pool of bodies in
global memory (about 280 KB with the setups; nothing on the process heaps).

- Only for the killed: city and level guards, grunt, metalmonk, fodder, grenadier, hopper, amphibian, juicer (`rd-type?`). The rest, a
  13th body at once, an enemy not drawn, or the switch off: the game's own death, unchanged.
- The setup comes from the skeleton's bind pose and joint names, once per type. The speed is the game's own knock-back.
- Hooks in `enemy.gc` (`knocked`, `die`, `die-falling`: enter, code, post) and `crimson-guard-level.gc`. When the body lies
  still it fades with the game's death effect, which brings the drop, the count and the scripts ('death-start), then
  'death-end and `cleanup-for-death` as ever.
- The timeline runs in the post (`rd-timeline!`): a process keeps only 256 bytes of stack while suspended, so a `suspend`
  under one more function call from a state's `:code` overflows it on some enemies (metalmonk).

## Known issues

- Water and PBR (metal/glass) reflections and refraction: fewer artifacts than before, but still
  shimmer and smears where the screen-space rays leave the picture, and refraction at the shoreline.
- Extreme population in the war zone fills the navigation meshes: fewer characters appear than
  asked for at the busiest moments (it used to crash, see below).

Fixed: the Extreme population crash in Haven's war zone (`nav-mesh::new-nav-control: too many
users`). Every citizen, even the inactive ones waiting in the traffic pool, holds a user slot of the
static `*default-nav-mesh*` (128) from its init, and the raised population outgrew it: the next one
got no nav and crashed. `citizen-spawn` now stops while that mesh has fewer than 4 free slots
(`enhanced-nav-mesh-room?` in nav-mesh.gc), the traffic engine leaves 8 free on the street meshes, a
citizen refuses `traffic-activate` (from the missions and the war zone too) on a full mesh, and
nothing touches a missing nav after `go-inactive`.

Fixed: black flashes, the whole world black under the sky for one frame. Each time the auto quality
changed the render scale (levels 4 and 5, `FBO Setup` in the log: mostly in the first seconds after a
save is loaded, then now and then) the clouds, their rays and the half-size sun shadows made their
textures again while the composite's scene was bound on the active unit 0, and unbound it: that
frame's composite had no scene, only its own sky, glows and fog. `enh_post::KeepTexture2D` keeps the
unit's texture across such blocks (also the occlusion's and the indirect light's histories, which lost
their depth the same way, and the ocean's buffers), and the scene is bound again right before the
composite's draw. Found with the black-frame probe (`EnhancedFrameProbe`): tuning
`"debug": {"black_probe": 1}` logs `[enhanced] probe f=.. scene=.. post=.. final=.. window=..` rows
(mean brightness / share of black samples of the 3D scene, the post's result, the finished frame and
the window) around every frame that flashes dark (`DARK-FRAME`, `BLACK-FRAME`), every render target
change (`fbo-WxH`) and every frame the game sent late (`no-chain`); 2 also saves those windows as PNGs
in `JAK_ENHANCED_DUMP_DIR`. `"debug": {"auto_level": n}` holds the auto quality level (a test steps
the render scale with it), `"debug": {"drop_chain": n}` leaves every n-th frame undrawn.

Fixed: Spargus at dusk at 38-47 fps (2560x1600, RTX 5070 Laptop; Haven at night ~47). The composite
cost 17.5 ms there (30 ms at full rate). No single effect was to blame (zeroing them one at a time:
lamps 2.7 ms, rock detail 2.2, sun haze 2.0, sun shadows 1.8, water 1.1, the rest under 1): the
~700-line water-surface block, unused on most pixels, took registers from every pixel. The composite
is now two programs: `enh_composite_dry` (`ENH_NO_WATER`, the water block compiled out, discards the
water's pixels) draws everything else, then the full `enh_composite` draws only the water's pixels
(`cloud_pass` 2, discards the rest; skipped when `water_strength` is 0). The shore's wet band (the
ground just above the water: darker, glossy, the sea's foam line) is drawn on dry pixels, so it stays
in the dry program (`tune_water_dbg` 45 paints it magenta, green where water was found nearby but the
ground is higher; 33 turns it off). On the desert shore by Spargus (2600, 11, 50 m, 18h) the composite
is 12.4 ms in one program, 7.5 split with the band, 7.65 with the band off (its loop is within the
noise). Full rate 30 -> 15 ms; tuning
`"post": {"dry_composite": 0}` goes back to one program. VRS: last frame's edge/texture flags are
now taken from where the tile was last frame (its corners reprojected with the camera's move and their
depth, `"post": {"vrs_dilate": 2}`; 1 = the old 3x3 tiles around), and `post.vrs_tex` is 0.02 (was
0.01); from auto level 3 `auto.vrs` [edge, tex] raises both (0.15, 0.03). Spargus 18h: composite 17.5
-> 7 ms, post 21 -> 11, GPU 26 -> 16.5, 60 fps; Haven at night post 17.5 -> 13-14.5, desert 19 -> 10.
Same picture (within the frame-to-frame noise of the NPCs and torches). Also gone: ~5000 GL
"undefined behavior" warnings a minute (the SSAO's history units held the composite's compare-mode
shadow map; empty shadow samplers get 1x1 depth textures; `copy_uniforms_from` copies cube-array
samplers). Cost probe: tuning `"debug": {"composite_probe": 1}` (each new value restarts it, < 0 at
boot keeps it off) times the composite with each `JAK_ENHANCED_COMPOSITE_OFF` group zeroed in turn,
`JAK_ENHANCED_COMPOSITE_SLOT` seconds a slot (default 3).

The composite a third faster, the same picture (2026-12-24). NVIDIA's processors run several groups of 32
pixels at a time to fill the waits for the textures; two limits decide how many, and the composite was past
both. Registers: a pixel gets what the program's busiest line needs, used or not, and from 169 on two groups
run instead of three. `enh_composite_dry` and `enh_composite_wet` stood at 255 only for the debug views that
return halfway down `main()` and two maps no setting turns on. `Shader.cpp` now makes constants (0) in these
two of whatever only a test turns on, by its name (`tune_*_dbg`, `_debug`, `_view`, `_split`, `_ab`; and
`ao_debug`, `normal_debug`, `cloud_pass`, `shadow_mid_on`, `probe_grid`): both are at 168. While one of them
is on, the whole `enh_composite` draws the frame, as with `post.dry_composite` 0, and the log says which. A
new test switch with such a name is left out by itself. Memory: what finds no register goes to memory, and so
does any array read by a loop's index; past 1024 bytes a pixel fewer groups run, even at 168 registers. One
`ivec2[4]` in `ao_upsample` was enough: 11.0 -> 8.0 ms without it. Land and water together at 2560x1600, the
same captured frames, VRS on, RTX 5070 Laptop on mains: the Hip Hog's door at 22h 11.9 -> 8.1 ms, in a
thunderstorm 15.9 -> 10.8, Haven's port 12.2 -> 8.2. `scripts/enhanced/shader_regs.py` reads both numbers from
the driver's shader cache: worth a look after a change to `enh_composite.frag`, a program can cross either
limit by one variable.

And work that added nothing, taken out of every pixel, the picture still the same. One vehicle with its
headlights on had the whole screen walk up to 48 cells of air for the dust in its beams, and take 10 steps for
the beams: now only where the eye's ray passes inside the cone (`ray_in_beam`), and the light on the surfaces
only inside it. The dark nights' exposure (20 points of the frame, one value for all the pixels) is worked out
once, in the vertex shader, as the white balance. The Hip Hog's door at 22h with one vehicle near, on battery:
the land's program 13.7 -> 10.6 ms, as much as without the vehicle.

To set a changed composite against an older one in one run: `JAK_ENHANCED_COMPOSITE_REF=<a folder with that
release's enh_composite.frag and .vert>` builds its two programs too, just as the files are, and the tuning's
`"debug": {"composite_ref": n}` picks: 1 they draw the frame, 0 the current ones again (whole-frame timings,
old/new/old/new), 2 they draw every other frame (`cmp-new`, `cmp-ref` in the log's passes: the clocks of a
laptop drift, two runs don't compare), each new n from 10 both draw the same frame and the log says how many
pixels differ and by how much (`JAK_ENHANCED_DUMP_DIR` gets a picture of where).

Rain and wet metal, work done before knowing it showed (2026-12-24). A rain streak's walk crosses about 40
cells and read the gusts' noise in each before testing whether the eye's ray meets that cell's column: the
two cheap tests come first now, the noise only for the few streaks that are hit, the rain the same bit for
bit. The sun's shadow in the metals' and glossy things' highlight (28 reads) is taken only where the highlight
shows; the wet ground's ripples, splashes and roughness only within the distance they show at. Jak II at
2560x1600, VRS on, mains, frames of the two shaders in turn in one run: a storm at 22h 10.57 -> 10.15 ms, wet
ground at noon 8.99 -> 8.65, at night 10.41 -> 9.99. Of 4.1 million pixels 167 round to the next of the
screen's 255 steps. Tried without gain: the textures of a loop read all at once instead of one after the
other (within 1%), `#pragma optionNV(unroll none)` (5-14% slower).

Full-screen copies only where they serve (2026-12-24). At 2560x1600 a copy of the frame's depth takes
0.06-0.12 ms, and a frame makes several. The warp bucket's two (the picture and the depth before a swimmer's
ripples, to keep their mesh out of the water: `begin_warp`) were made whenever that bucket held anything and
thrown away when it wasn't ripples: Haven's Hip Hog has a shimmering thing in view every frame, 0.2 ms for
nothing. The bucket's vertices are known before it draws, so the copies are made then, and only for ripples
(`Generic2::is_flat`, `Warp::before_draws`). The near sea's depth, for the reflections, was drawn into the
frame's own buffer, copied out, and the frame's put back from a third copy: it is drawn straight into the
copy of the scene's depth now, two copies instead of three (0.1 ms of every frame: the sea's bucket draws at
the Hip Hog too, with not a pixel of it in view). Checked by drawing the sea both ways in one frame, in the
water of Jak 3's harbour with up to 3.9 million pixels of it: the same depth on every one, and the ripples as
they were. Not checked: the game's MSAA above 1, where the sea used to be tested against each sample.

The water's program on the water's pixels only (2026-12-24, `post.land_mark` 1). The composite's second
program (`enh_composite_wet`) ran on the whole screen and threw away what isn't water. The first one now marks
the pixels it draws in the frame's stencil, and the second runs on the others (`LandMark`). Its cost at
2560x1600, mains, on/off/on/off in one run: Haven's Hip Hog at 22h, no water in view, 0.24 -> 0.01 ms; the
harbour at 22h 1.06 -> 0.65; Jak 3's harbour at noon 1.24 -> 0.80; Sandover at noon 0.77 -> 0.27; the whole
post 0.3-0.8 ms less. The same picture, not a pixel apart in the three games, by day, by night, in the rain and
from the water. Any card can do it. Tried first: the tiles without water given the shading rate "no
invocations" (NVIDIA's cards only). Finding them takes two more depth reads a pixel, 0.13 ms, and a harbour's
tiles nearly all hold some water: nothing gained there.

Weather that no longer shows (2026-12-24). Rain, dust and snow lose the same share of what is left every
frame, so they never get to 0: for three and a half minutes after a shower its streaks, splashes and sparkles
(and the dust's march, the snowflakes) ran on with weights down to 1e-38. Under 1e-5, half a minute after the
rain, they are skipped (WEATHER_SEEN). The composite of captured frames at 2560x1600, VRS on, mains: Spargus
drying at noon 13.0 -> 11.2 ms, Haven's port drying at 22h 7.6 -> 6.5, the slums 7.7 -> 6.6. In eleven such
frames three pixels move, by at most 0.016 of one of the screen's 255 steps, in the running games none.

Left as they are after a shower, because they change the picture: `full_day` (no torch shadows in full
daylight) asks for a rain of exactly 0 too, so by day the torches' shadows stay for those three and a half
minutes and then go in one frame. And the wet ground's reflections, the largest part of a drying street (2.6
ms in Spargus at noon, 1.4 at the Hip Hog): a walk of 12 tiles where they are faint (under 2 %), as the damp
streets take, moved up to 30,000 pixels by more than a step.

VRS rebuilt by the TAA (2026-12-22, `post.vrs_recon` 1; the menu's VRS switch, saved as `vrs_taa`, is on by
default again). A coarse fragment used to shade the middle of its 2 or 4 pixels and give all of them that color:
2-pixel cells on flat fine ground (Haven's port paving, the Hip Hog's paving), which no rate mask removed
without losing the gain. Now it shades one of its pixels, another one each frame, and `enh_taa.frag` gives
the frame to that pixel only; the others keep their history (while the picture moves they take what lies
between the samples around). Luma steps inside the pixel pairs over those across them, 0.94 at full rate
in all these views: Haven port 22h at auto level 5 0.57 before, 0.94 now; Hip Hog 22h 0.56 -> 0.94; Jak 1's
start 0.73 -> 0.94. GPU at 2560x1600 (RTX 5070 Laptop), off -> on: Haven port 12h 22.1 -> 17.7 ms (45 ->
56 fps), 22h 23.3 -> 16.1 (43 -> 60, the cap), Hip Hog 12h 23.7 -> 16.6 (42 -> 60), 22h 27.5 -> 18.6
(36 -> 54). What is left: running, the coarse tiles are 1.5% softer by day and up to 7% at night. NVIDIA
only (`GL_NV_shading_rate_image`). Tuning: `post.vrs` 2 turns it on whatever the menu says,
`post.vrs_recon` 0 the old cells, `post.vrs_show` 2 / 3 full rate on the left half / every other block of
8x8 tiles, `post.vrs_keep` and `post.vrs_clip` the history's weight and clipping.

### The nap's animations

Jak lies down on his back, sleeps with a big cartoon breath, gets up and stretches: four Mixamo
clips (X Bot, FBX) retargeted onto Jak's skeleton by `scripts/enhanced/nap_anims.py` (Blender
headless; each Jak joint takes its Mixamo joint's rotation from the T-pose, worked out in glTF space
from the decompiler's `jakb-lod0.glb`). The glb holds only the skeleton (no `align`: build-actor
adds it), a one-triangle mesh and the animations; `(build-actor "jak-nap" :master-art-group
"jakb-ag")` makes `jak-nap-ag.go`, which goes in GAME.CGO after Jak's other sub-groups and fills free
slots of `jakb-ag` as it loads. `target-enhanced-nap` finds them by name (`jakb-nap-lie`, `-sleep`,
`-getup`, `-stretch`) and falls back on the trip and painful-land animations without them.
Jak 1 (`eichar-lod0.glb`, ripped with `"rip_levels": true`, `"dgo_names": ["CGO/GAME.CGO"]`; the
glb lands in `decompiler_out/jak1/levels/common` whatever the output folder) gets the same four as
`eichar-nap-...`; Jak 1 links only level art groups into Jak's, so `relocate` keeps `jak-nap` in
`*enhanced-nap-ag*` and target2.gc plays them from there. Its nap window is drawn with sprites and
the pause text (main.gc): the screen is 512 x 224 there, `middle` centers on x, there is no font
scale, and the large font has only capitals and the button pictures.
Jak II (`jakb-lod0.glb` from its GAME.CGO, master `jakb-ag`) links only art groups that start with
an animation, so it keeps `jak-nap` in `*enhanced-nap-ag*` the same way (joint.gc).
A GAME.CGO-only rip also rewrites `out/<game>/fr3/GAME.fr3` without the levels' animated textures
(Jak II then dies on "no texture named security-env-dest"): rip into a copy, or run the full
decompiler afterwards.
Every joint needs all three channels on every frame (build-actor fills missing ones with identity,
not the rest pose); the mesh needs indices, a material and u8 JOINTS_0 or build-actor crashes.

## Releases and updates

`scripts/enhanced/make_release.py` packs the files tracked by git, plus `HANDMADE`: the folders made by
hand with Tripo, out of git and copied from the disk (it stops if one is missing). What is computed from
the game's own files stays out: `texture_replacements`, `scenery/game_*`,
`texture_remade/level-default-pris` (`repaint_jak.py`). It warns about uncommitted changes (it copies the
working tree, not HEAD) and about programs older than their sources, and leaves out of `placed.json` the
objects whose model doesn't ship.

What the player can edit (`SHIPPED`: `placed.json`, `lights.json`, `grass_paint/`, the terrain's pictures)
isn't in its place in the trilogy's release but in `data/shipped`, so nothing that copies a release over a
folder can overwrite it, not even an older release's `update.ps1`. The launcher runs `apply_shipped.ps1`
once per version: a file equal to what was last put there (`shipped/applied.json`) or to any earlier version
(`manifest.json`, from git's history) is replaced, anything else is the player's and stays. In Enhanced
Light these files stay in their place: OpenGOAL's launcher deletes a mod's folder at each version.

An update only compiles the code, and replacement models are read when levels are extracted. So the
launcher runs `refresh_models.ps1` once per version: it compares `custom_assets/<game>/merc_replacements`
with `out/<game>/merc-stamp.json` and, for what changed, extracts again the levels whose list in
`goal_src/<game>/dgos/*.gd` names the model's art group, with the decompiler and a narrowed `inputs_file`
(as `hd_setup.py`, so `texture_replacements` stays baked in). GAME.fr3 is saved and put back, since a
partial extraction rewrites it without the other levels' animated textures; a model of GAME.CGO itself
makes it a whole extraction. No `iso_data`: from the disc image if there is one, else skipped until the
next start, with the old models in the meantime.

`update.ps1` closes what runs from the folder before copying (it asks first; the game's window is asked
to close, then it is forced), and writes `data/VERSION` last, so an update that stops halfway is offered
again. The installer does the same with `-CheckOnly` and `-CloseOnly`.

## Releasing

`scripts/enhanced/release.ps1` does a whole release, run from the tree to release (it never uses
`-ExecutionPolicy Bypass`):

```powershell
$rel = [scriptblock]::Create([IO.File]::ReadAllText("$PWD\scripts\enhanced\release.ps1"))
& $rel -Version v0.14.8                   # dry run: commands printed, safe checks only
& $rel -Version v0.14.8 -Publish          # the release
& $rel -Version v0.14.8 -Publish -Resume  # a stopped run goes on from the first step not done
```

The steps:

1. **clean**: `git status --porcelain` is empty (`make_release.py` copies the working tree, not HEAD), the
   tools are there (Python, gh, Inno Setup), and so are the `HANDMADE` folders.
2. **release**: no GitHub release with this tag yet. A draft left behind is resumed, never doubled; a published
   one stops it.
3. **gate**: `scripts/enhanced/release_gate.ps1`, if the tree has it, runs in its own PowerShell
   (`JAK_RELEASE_VERSION` set). A non-zero exit stops the release. `-SkipGate` skips it.
4. **build**: Release-static (`gk goalc extractor decompiler`, `-Jobs 12`). The first time it configures
   `out/build/Release-static` (Ninja, clang, `STATICALLY_LINK`), which is slow. It wants `BUILD EXIT 0` and
   the 4 programs no older than the last commit to their sources. `-SkipBuild` only checks them.
5. **notes**: `out/release/notes-<version>.md`, UTF-8. When it is missing, a draft is written: the head of the
   newest notes, the download table, empty New/Fixed sections and the commit subjects since the last
   published release, under a `<!-- DRAFT` marker. Rewrite it in plain player language and delete the
   markers. `-Publish` stops while a marker is there, or when the patches the table names aren't the
   ones being made.
6. **full / light**: `make_release.py --installer --patch-from <3 ZIPs>`, then `--light`, with `--out` set
   (the shader check always runs). It stops on a non-zero exit, on a `WARNING:` about uncommitted files
   or old programs (the `placed.json` one is only shown), and on sizes that make no sense. The patches
   come from the 3 newest full ZIPs before this version, by version number, found in the out folder and
   in the main tree's `out/release`, which is only read. `-PatchFrom v0.14.6,v0.14.0` chooses them instead.
7. **push**: `git push enhanced HEAD:main` (fast-forward only), after listing what goes out: it asks you
   to type the commit's first 7 characters, or takes `-ConfirmPush <sha>`. Other agents' WIP on main
   would go out too, so look at the list. The draft targets that exact commit.
8. **draft / upload / publish / light-upload**: a draft, then `metadata.json` and the patches, then Setup,
   then the ZIP. Each file gets up to 15 tries 30 s apart (`gh release upload --clobber`). A file is up
   when its asset is `uploaded` with the local size. Then `--draft=false --latest`, and Light last.
9. **verify**: published, every asset `uploaded` and as big as the local file.
10. **mods / mods-push**: once the Light asset answers 200, a new first entry in `mods.json`
    (`jak-enhanced-light`, json load/dump, the file's own format) and `lastUpdated`. That file is committed
    alone. It is pushed without asking only when it is the one commit going out.

State goes to `local/release/<version>/state.json`, with the commit the packages came from. `-Resume`
skips the steps done there and refuses a HEAD that isn't that commit (or that plus the mods.json commit).
The script stops by throwing, never `exit`, and ends with a summary of each step and failed check, and
`$LASTEXITCODE` 0 or 1. A release from a worktree needs the `HANDMADE` folders in it (they are out of git:
copy them, or make junctions to the main tree's) and `-OutDir` if the packages should go elsewhere.

## Not done (yet)

Next, the small ones first (the big ones below wait until these are done):

- Rain on roofs and metal when Jak is under cover (needs a "covered" test: the sky hidden above
  Jak).
- The big map of the pause menu (Jak 3: `bigmap.gc`, a scrolling image from `WOMAP.STR`
  uploaded 256 x 416 at a time) in the same style as the minimap's district maps; a modern frame for
  the minimap.
- A photo mode: the game held still, a free camera, filters, the HUD hidden.
- Weather by zone and by season: each zone gets its own set of possible weathers that it cycles
  through (the desert's sandstorms and clear nights, Haven's rain, the forest's fog...) instead of one
  pool for every open area; then seasons that shift those sets (wetter, colder, drier) over time.

New art made with Tripo (`scripts/enhanced/minimap_icons.py` is the model: references from the game
only as a guide, the result drawn new, so it goes in git; ask before spending credits):

- Icons: the pause map's icons (Jak 3 `bigmap`, Jak II `map`), Jak 1's HUD counters, Enhanced-menu
  icons (weather, time of day, presets), an app/installer icon (`SetupIconFile`, gk.exe resource).
- Images: the installer's wizard pictures (`WizardImageFile` 164x314, `WizardSmallImageFile`), launcher
  and game-picker covers, a README banner.
- Painted maps: the Jak 3 `WOMAP.STR` world map and Jak II's big map redrawn whole (served through
  `enhanced_hd_screen_texture` or a replacement of the 256x416 windows), the minimap frame/ring.
- Tileable PBR materials: Tripo makes the color image (seamless prompt, then a wrap-pad check), normal,
  height and roughness are derived locally (Sobel on a height from luminance + a roughness curve), into
  `game/assets/enhanced/materials/`: puddle and rain-ripple normals, wet asphalt, snow, sand ripples,
  mud for footprints and tire ruts, close-up detail maps for rock, grass and sand.
- Later, models (Tripo's text/image to 3D with PBR, under a face budget): grass clumps, flowers,
  bushes, city clutter for the vegetation and population, new passers-by. Needs a path for custom
  meshes in jak2/jak3 (custom actors from glb, as Jak 1's custom levels do).

The big ones (after the above):

- The bridge levels and the continuous trilogy (TRILOGIA.md, phase 4); one menu and save, Daxter and
  the trilogy's total time.
- Life in the Jak 2 plaza (below).
- Linux / Steam Deck releases.
- Hardware ray tracing (OpenGL has no access to it: Vulkan interop). The reflections are traced in
  software (above); ray-traced shadows and indirect light could use the same hierarchies.
- Life in the Jak 2 plaza (`piazza`): passers-by, traffic, guards and Metal Heads come from the
  traffic engine, which spawns them along the city nav graph's branches (`activate-one-citizen` /
  `activate-one-vehicle` in traffic-engine.gc, over the segments of its vis cells) and gives each the
  nav mesh of its node (`nav-mesh-id` -> `get-nav-mesh`); enemies need that mesh to walk at all. The
  plaza has neither: the jak3 level builder doesn't write `nav-meshes` (commented out in
  `goalc/build_level/jak3/LevelFile.cpp`). Needed, in order: (1) an `entity-nav-mesh` for the plaza,
  written by the builder (polys of up to 4 vertices, max 255, adjacency, a 2-bit next-hop route table,
  the `poly-hash` grid prebuilt) or built in GOAL at login like `init-from-entity` does; (2) plaza nodes
  and branches in the city's `nav-graph` (assigned to that mesh), linked to the nodes at the two
  passages; (3) the traffic engine's segments for them, so the spawner sees the plaza.
