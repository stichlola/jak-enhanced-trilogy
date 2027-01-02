#version 430 core
// (the land-only and water-only parts after the water test, as constants where a program draws only
// one kind of pixel: enh_composite_dry (ENH_NO_WATER) only dry ones, enh_composite_wet
// (ENH_WET_ONLY) only the water's; the compiler drops the other kind's code, and its registers.
// The water's pass with the land's code in it: 4.8 ms, without: 2.1 ms, Haven's harbour 22h at
// 2000x1250, 13% of the screen water)
#if defined(ENH_WET_ONLY)
#define WET_ONLY true
#define WS_DRY false
#define WS_WET true
#elif defined(ENH_NO_WATER)
#define WET_ONLY false
#define WS_DRY true
#define WS_WET false
#else
#define WET_ONLY false
#define WS_DRY (wsurf == 0.0)
#define WS_WET (wsurf > 0.0)
#endif

// Jak Enhanced Trilogy: composite of the 3D scene, drawn back over it before the HUD buckets.
// In order: heat haze, camera motion blur or FXAA, light depth of field, contrast-adaptive
// sharpen, ambient occlusion and sun shadows, distance/height fog, bloom and god rays, highlight
// roll-off, grading and vignette.
//
// Samplers: at most 32 a fragment shader on Mesa (AMD and Intel on Linux) and on most drivers, and
// this file must not lean on the compiler to drop the ones a variant doesn't use. NVIDIA links more
// without a word: scripts/enhanced/check_shaders.py counts them (CI), and it stops at 32. A new
// picture of a size and format already here goes in an array (tex_T5, tex_T16, tex_T23). Units
// free: 14, 17, 18, 19, 24.

uniform sampler2D tex_T0;  // scene
uniform sampler2D tex_T1;  // bloom
uniform sampler2D tex_T2;  // ambient occlusion and sun shadows
uniform sampler2D tex_T3;  // depth (black when no 3D scene this frame)
uniform sampler2D tex_T4;  // god rays
uniform sampler2D tex_T7;  // indirect light (SSGI)
uniform sampler2D tex_T8;  // volumetric mist, half resolution (rgb scattered, a transmittance)
uniform int volume;
uniform float volume_fade;  // (1; down to 0 as the auto quality sets it aside)
uniform float vol_lights_only;  // 1: the volume is only the lamps' light in the air (no mist)
uniform sampler2DShadow tex_T9;  // sun shadow map
uniform float shadow_strength;   // 0 = no shadow map this frame
uniform mat4 light_mvp;          // world (game units) -> shadow map
uniform sampler2DShadow tex_T22;  // the far sun shadow map (2 x 1.2 km: mountains, big rocks)
uniform mat4 light_mvp_far;
uniform float shadow_far_on;
uniform sampler2DShadow tex_T26;  // the middle sun shadow map (2 x 320 m, 2048: houses, rocks around)
uniform mat4 light_mvp_mid;
uniform float shadow_mid_on;
uniform float shadow_mid_span;
uniform mat3 view_to_world;
uniform int light_count;        // dynamic lights (the game's glows), view space: the main ones, first in
                                // the list (at most 64); the lights past them only by the tiles (tex_T28)
// the lights themselves (lights.max: up to 160) and the lit signs' quads, in a uniform block: as
// uniforms 32 lights held 64 of a program's 1024 constant registers, and from a texture a pixel's
// loops paid a fetch for every light of its tile (the composite 12.3 -> 13.2 ms at 2560x1600 with 21
// lights, Haven's slums at 22h)
layout(std140, binding = 3) uniform EnhLights {
  vec4 light_pos[160];    // xyz (view), radius (game units)
  vec4 light_color[160];  // rgb; a its kind: 0 a lamp, 0.25 a fire under a roof, 1 carried by Jak,
                          // 1.25 a glowing surface, 2 a flash
  vec4 light_share[160];  // x its share of the main lights' effects (the glow in the air, its image
                          // on the water), y of the halos: eased in and out as the lights' order changes
  vec4 sign_quad[96];     // the lit signs' quads, three a sign: its middle (view) and how much of the
                          // glow lights its picture keeps out; its two half sides, each over its length squared
  uvec4 light_fx_bits;    // of the first 64 lights, xy: those with a glow in the air (the main lamps: not the
                          // area lights past 20 m of radius, nor the glowing surfaces'), zw: those with a halo
};
uniform float light_shadow;     // how dark what blocks a dynamic light makes it (0 = no shadows)
uniform int wake_count;         // Jak's recent path: world xyz (game units), age (s)
uniform vec4 wake[32];          // (as many as kWake in EnhancedPostScene.cpp)
uniform float wake_strength;
uniform int print_count;        // footprints and ruts: world xyz (game units), heading (rad)
uniform vec4 prints[96];
uniform vec2 print_info[96];    // age (s), kind (0/1 left/right foot, 2 ruts)
uniform int splash_count;       // Jak's last steps and landings: world xyz (game units),
uniform vec4 splash[16];         // w: age (s) + 10 * strength (1 step, 2 landing)
uniform float prints_strength;
uniform int puff_count;         // dust behind a vehicle or the board, spray off the water:
uniform vec4 puff[32];          // world xyz (game units), age (s)
uniform vec4 puff_info[32];     // size (m), kind (0 dust, 1 spray, 2 snow, 3 smoke), seed, life (s)
uniform float relief;           // relief from the textures' shading under the sun (0 = off; 2 = left half)
uniform float materials;        // metal and glossy surfaces: reflections and highlights (0 = off,
                                // < 0: show them, metal red, glossy blue; 2: left half only)
// true PBR (EnhancedPbr.h, tfrag3.frag): constants, never uniforms here (the NVIDIA 1024 limit)
const float PBR_F0 = 0.04;           // dielectrics' reflectance head-on
const float PBR_SPEC = 1.4;          // the sun's GGX highlight on the plain classes
const float PBR_SUN_SHARE = 0.7;     // of the baked light, the sun's (the rest is the sky's)
const float PBR_DIFFUSE_LOSS = 1.0;  // the diffuse taken by the Fresnel (energy; 0: none)
const float PBR_RELIEF = 1.6;        // the normal maps' shade against the normal without them
const float PBR_RELIEF_DARK = 0.15;  // its dark side rolls off toward this (x PBR_RELIEF: at most ~24% darker)
const float PBR_FAR = 300.0;         // m: the highlight gone by here (from 60 %)
const float PBR_METAL_FADE = 80.0;   // m: metal and glass's reflections fade from here to twice it (was 60)
// rocky ground near and far alike (shaders.tune_ground_fine < 0: off, as before): its plates out to here (m, fade
// from, to), its grain's dark side times this, and past the near grade this share of its darkening
const vec2 GROUND_PLATES_FAR = vec2(60.0, 140.0);
const float GROUND_DARK_SOFT = 0.4;    // (the grain's and plates' dark side, near and far: x this)
const float GROUND_RELIEF_DARK = 0.7;  // (the sun's relief on it: its darkest, was 0.55)
const float GROUND_PEBBLE_NEAR = 0.4;  // (the pebbles at full size: this much of their old strength, all by a mip of 5)
const float GROUND_FAR_GRADE = 0.7;    // (the share of the near grade's darkening also kept on the far color)
const float GROUND_MOTTLE_FAR = 0.0;   // (the near mottling (2 m) kept on the far color: this share)
uniform int blast_count;       // explosions: view space + radius (game units), age (s)
uniform vec4 blast_pos[4];
// (x age (s), y seed, z the ground under it along up from the blast (<= 0; > 0: not known): one
// vec4 each, as three float[4] they took 12 of NVIDIA's 1024 constant registers ("C6020"))
uniform vec4 blast_info[4];
uniform float blast_strength;
uniform int fire_count;         // the nearest fires: view space, flame size (game units)
uniform vec4 fire_pos[4];
uniform vec4 fire_seed4;       // (one seed per fire: a vec4, 1 constant register, not 4)
uniform vec3 fire;              // hot air strength, embers strength, time (s)
uniform int mote_count;         // fireflies or seeds drifting around Jak: view space (game units),
uniform vec4 mote[24];          // w: seed (whole part) + fade (fraction)
uniform vec3 mote_style;        // kind (0 fireflies, 1 seeds and pollen), strength, time (s)
uniform vec2 vol_texel;
uniform float gi_strength;
uniform int ao_debug;
uniform sampler2D tex_T11;  // the level geometry's world normals (a = 0: none, use depth)

// ray-traced reflections: the loaded levels' bounding volume hierarchies (EnhancedRayTrace.h),
// world space in game units. Nodes: 2 vec4 (min, w: right child or first triangle; max, w: 0 or
// the leaf's triangle count). Triangles: 5 vec4 (v0, w: texture mean color; edge 1, w: time-of-day
// color; edge 2, w: texture layer or ~0; uv0, uv1; uv2). Palettes: 8 RGBA8 per time-of-day color.
layout(std430, binding = 0) readonly buffer RtNodes { vec4 rt_nodes[]; };
layout(std430, binding = 1) readonly buffer RtTris { vec4 rt_tris[]; };
layout(std430, binding = 2) readonly buffer RtPalettes { uint rt_pal[]; };
uniform int rt_mode;          // 0 off, 1 where the screen-space reflection misses, 2 traced only,
                              // 3 debug: the traced color alone on the water (magenta: missed)
uniform int rt_levels;
uniform ivec4 rt_base[16];    // per level: node, triangle, palette, texture layer base (-1: none)
uniform sampler2DArray tex_T12;  // the levels' textures, small
uniform vec4 rt_tod[8];       // the time-of-day palettes' weights (per channel)
uniform int normal_debug;
uniform vec4 proj;  // a, b, fx, fy (see enh_ssao.frag)
uniform vec2 texel;

uniform int fxaa;
uniform vec3 dof;  // start, end (game units), max radius (pixels)
uniform float sharpen;
uniform float bloom_strength;
uniform float shafts_strength;
uniform float saturation;
uniform float contrast;
uniform float warmth;
uniform float sun_haze;         // the area's warm haze lit by the sun over the distance (0..1)
uniform float golden;           // the late afternoon's amber look (0..1, the area's times the hour)
uniform float dusk;             // the sun going down by the clock (0..1: 16:30 to 18:30, out by 20:48)
uniform float enclosed;         // under a roof (world.json "enclosed", indoor zones): 1
uniform float noon;             // the hours around noon (0..1)
uniform float morning;          // the desert's morning (0..1): clear blue sky, peach toward the low sun
uniform float sky_morning;      // the area's morning sky (0..1): pink and peach toward the low sun
uniform float sky_day;          // the area's day sky (0..1, dawn to sunset): clear blue, its clouds lit to match
uniform float rock_sun;         // the sun's own direction lighting rock and cliffs (0..1, the area's)
uniform float wall_sun;         // and, milder, the walls and plain scenery (0..1, the area's)
uniform float day_look;         // the desert's day (0..1, morning to late afternoon): the morning's colors
uniform float haze_shadow;      // 1: the god rays texture's alpha has the haze's shadow
uniform float reflect_amount;   // how much metal and gloss reflect (times; world.json's tuning)
uniform float reflect_rough;    // and how rough they are (1 = as made below)
uniform float rock_detail;      // the area's rock picture over rock and cliffs (0 = off)
uniform float rock_detail_avg;  // that picture's average brightness
uniform sampler2D tex_T10;      // the rock picture (tiling, mipmapped)
uniform float ground_detail;    // 1: a picture of rocky ground (stone, gravel) for the rocky ground
uniform vec3 ground_detail_avg; // its average color
// that picture (layer 0) and the sand's: fine (1), coarse with gravel (2), a cracked crust (3); one
// array of tiling, mipmapped pictures instead of four samplers (see the samplers' limit at the top)
uniform sampler2DArray tex_T16;
uniform float sand;             // the area's olive and dull greens pushed toward golden sand (0..1)
uniform float sand_set;         // 1: the sand's pictures (fine rippled, coarse gravel, cracked crust)
uniform vec3 sand_set_avg[3];   // their average colors
uniform vec4 grass_ground;      // a dense grass field drawn: its middle x, z, radius (m), density
uniform float grass_water;      // and its water's height (m): no grass, no darkening, below
uniform sampler2D tex_T21;      // and how lush it is (g), lying at grass_field: corner x, z, side (m)
uniform vec3 grass_field;
uniform vec3 lawn_feet;         // or (no field drawn) the small plants' feet map there: corner x, z, side (m; 0 = none)
uniform float vignette;

uniform vec3 up_view;   // world up in view space
// Enhanced's fog (Jak 3; EnhancedPost::fog_now): the air's haze, its density at the camera (1/game
// unit), how fast it thins with height (1/game unit), its share of the picture at most (0: none);
// w: look bits
uniform vec4 fog;
// (fog.w, no new uniform: bit 1 the richer day sky (look.sky_extras), bit 2 explosions by day kept
// under the highlights (look.blast_day), bit 8 the steps after the fog work on the surface's share
// of the pixel only, surf_share (fog.surf_share: Jak II))
int look_bits() { return int(fog.w + 0.5); }
uniform vec3 fog_color;
uniform vec4 haze;      // strength (uv), start, end (game units), time (s)
uniform mat3 to_prev;   // view -> previous frame's view
uniform vec3 to_prev_offset;
uniform vec4 motion;    // previous fx, fy, strength (0 = off), max length (uv)
uniform vec2 motion_keep;  // sharp until, full blur from (game units)

uniform sampler2DArray tex_T5;  // depth right before the near ocean (0) and with its surface (1); black when none
uniform sampler2D tex_T6;  // depth right after the mid/far ocean (black when none)
uniform float water_strength;
uniform vec3 right_view;  // world axes in view space
uniform vec3 fwd_view;
uniform vec3 cam_pos;     // world
uniform vec4 sun_dir;     // toward the sun in view space, w: glint strength (0 = none)
uniform vec3 water_deep_color;
uniform vec3 water_shallow_color;
uniform float water_unify;
uniform float water_swell_strength;  // open-sea swell (0 = ripples only)
uniform float water_refraction;      // how far shallow water bends what's under it (uv per slope)
uniform float water_caustics;        // caustics on the shallow sea bed
uniform int pond;                    // the water here is a murky pond (Jak 3's desert oases)
uniform float relight;      // sun relight strength (0 = off)  // how much of our water color replaces the game's

uniform vec4 color_mult;
uniform vec4 color_add;
uniform vec3 grade_lift;        // the area's grade: added in the shadows
uniform vec3 grade_gain;        // and multiplying the highlights
uniform sampler2D tex_T13;      // the sun shadow map as plain depths (soft shadows' blocker search)
uniform vec4 shadow_params;     // depth span (m), map side (m), penumbra per meter, soft (1) or not
uniform vec4 sky_sun;           // toward the sun (or moon) in view space, day or night; w: its height
uniform vec4 clouds;            // amount (0 = off), sky cover, time (s), night (0..1)
uniform int cloud_pass;         // 1: this draw only marches the clouds, a pixel for every 2x2
uniform sampler2D tex_T15;      // the clouds at a quarter of the pixels (last frame's in the pass)
uniform vec4 cloud_info;        // the clouds texture is ready, history to blend in, how much of it to keep
uniform float tune_spill_sat = 0.45;  // the light spill's color at most this saturated (1: off)
uniform float tune_dust_chr = 0.7;    // less sandstorm dust on characters close by (1: none)
uniform float tune_spill_chr = 0.4;   // the light spill on characters (times; 1: as on the rest)
// (the shade's share on the water and on what it mirrors: the scene's open shade keeps 0.42 of the
// shadow's strength as sky fill, and loses a little more to the occlusion)
const float k_water_shade = 0.62;
// The water's look (constants: no new uniforms here). Every one goes back to the old look with
// tune_water_dbg 60 (all of them at once, live A/B), or one at a time with 61-68 (see there).
const float WATER_GRADE = 0.4;        // the area's color grade on the water: this share, the rest only its brightness (1: all, as before)
const float WATER_F0 = 0.04;          // the water's reflectance head-on (was 0.02)
const float WATER_SKY_MIN = 0.08;     // the reflection's least weight, also seen from above (was 0)
const float WATER_GAME_SKY = 0.25;    // where the game's own sea is the body (Jak 1): the sky's share of the mirror (1: in full)
const float WATER_DUSK_SKY = 0.7;     // ...and as the sun goes down
const float WATER_DUSK_HUE = 0.6;     // ...when this much of the game's hue gives way to the low sky's
const float WATER_FAR_CALM = 0.25;    // the mirror's share of the waves' tilt from 110 m on (1: all, restless)
const float WATER_GRAZE = 0.8;        // grazing, the reflection's strength setting gives way to a full mirror by this share (was 0)
const float WATER_SCATTER = 0.06;     // the sky's light scattered in the water's body (was 0)
const float WATER_LOW_SHADE = 0.5;    // in the low sun's shade (dusk, dawn) the water's body dimmer by this share, as the yard around it (was 0)
const float WATER_CLEAR_M = 0.9;      // the sea: the bed shows through this many meters (was 0.35)
const float WATER_CLEAR_K = 0.75;     // ...at most this clear (was 0.6)
const float WATER_NEAR_A = 14.0;      // m: the shallows' clearness fades from here (was 8; the near sea's cells end at 24 m)
const float WATER_NEAR_B = 23.0;      // ...to here (was 22)
const float WATER_MIRROR_A = 40.0;    // m: the far planar mirror takes over from here (was 25)
const float WATER_MIRROR_B = 140.0;   // ...to here (was 50)
const float WATER_WARP = 6.0;         // the ripples' small octaves shifted by a slow noise field, in noise cells (0: a 24.6 m repeat)
const float WATER_DETAIL = 1.0;       // two fine drifting ripple octaves (5.5 and 11 /m) over the others (0: none)
const float WATER_DETAIL_SPEED = 1.3; // their drift x
const float WATER_SPARKLE = 1.0;      // the sun's glitter sharper where the fine ripples are steep
const float WATER_SHORE_ANIM = 1.0;   // shore foam in bands running up the beach (0: still)
const float WATER_EDGE_FADE = 0.08;    // a reflection that leaves the picture: what the env sample reads this near the picture's sides (of its width) gives way to the world's tone at most this near, see water_side_fade (dbg 72: the picture's edge instead, 73: where)
const float WATER_CELL_EDGE_M = 4.0;  // m: the shallows fade to deep this far before the near sea's cells end (0: a hard line; dbg 69)
uniform float tune_water_hour = 1.0;  // the water's body dims and tints with a low sun (0: fixed)
uniform float tune_water_env_floor = 1.0;  // far sea under the horizon: the reflected ray's lift follows the calm mirror ray (0: a fixed 0.03, a flat band)
uniform float tune_water_env_lift = 1.0;  // a reflected ray that lands on the sea itself: lifted to the first sky over the sea's edge (0: the fog color)
uniform float tune_water_hiz_fallback = 1.0;  // where the Hi-Z trace misses, the old march tries (0: the miss keeps the sky sample: pale patches by a quay)
uniform float tune_water_foot = 1.0;  // the water's pixel footprint from a level surface at that distance (0: from the drawn surface's derivatives, which the game's near-ocean waves shrink: rougher, darker water past its edge)
uniform float tune_ground_fine = 1.8;  // the rocky ground's near grain (stone, gravel) strength (1: desert-start's slab a blurry plane)
uniform float tune_water_night_floor = 0.5;  // at night the water's body no darker than this share of the game's own water (0: off; a slum canal 22h was a black hole)
uniform float tune_water_moon = 1.0;  // the moon's glitter path on the water at night (0: off)
uniform float tune_water_glint_soft = 1.0;  // the sun's tight glint on water broken into glitter, rolled off (0: one solid spot)
uniform float tune_water_moon_soft = 1.0;  // the same for the moon's tight glint (0: one solid spot)
uniform float tune_water_lamp_map = 1.0;  // a lamp's column on the water only where its shadow map lets its light reach (0: off)
uniform float tune_water_oasis = 1.0; // desert oases at the sea's 9 m (k_oases) are ponds too (0: by height only, they took the sea's pale shallows)
const vec3 k_oases[1] = vec3[](vec3(620.0, 2520.0, 170.0));  // x, z, radius (m): desert-ashelin's oasis
uniform float tune_water_day = 2.25;  // the desert's water by day, after the grade: its brightness (gain on its luma, rolled off to 1; 1 or 0: off, as before)
uniform float tune_water_day_hue = 0.55;  // ...and how far toward turquoise near the shore / blue out at sea
uniform float tune_water_ssr_far = 300.0;  // the water's traced reflection out to here, m (80: the old, far shores unreflected; > 80 also the far planar mirror)
uniform float light_spill;      // at night the bright pixels light the surfaces near them
uniform float lens_flare;       // the sun in the lens (0 = off)
uniform float cloud_shadows;    // the clouds shade the ground (0 = off)
uniform vec2 night_dark;        // dark nights: how dark (0..1), the lights' gain
uniform vec4 player_view;       // Jak (view space, game units), w: valid
uniform int spot_count;         // vehicles' headlights: view space + strength, the way they point
uniform vec4 spot_pos[8];
uniform vec4 spot_dir[8];
uniform vec4 lantern;           // Jak's lantern in the desert at night: view space, strength
uniform vec4 town_glow;         // a town lighting the night sky over it: world x, z, strength; w: the
                                // streets damp at night without rain (the night's patches, a whole
                                // number, + how damp, under 1; 0: dry)
uniform int beacon_count;       // far glows drawn as points of light: view space + size
uniform vec4 beacon_pos[64];
uniform vec4 beacon_color[64];  // rgb, strength
uniform float city_glow;        // a lit city at night (0..1): its glow on the low sky and the haze
uniform float city_windows;     // Haven at night (0..1): its far walls take made-up lit windows
uniform float pale_ground;      // 1 in Haven's slums (pale flagstones): the night's pale-ground press
uniform vec4 weather;           // rain, dust (0..1), time (s), wet ground (0..1)
// (cost: rain, dust and snow die away for minutes, never quite to 0. Under this none of them shows,
// a hundredth of a step of the picture; their streaks, splashes and streamers ran on unseen)
const float WEATHER_SEEN = 1e-5;
uniform float lens_drops;       // raindrops on the lens in a downpour (0 = off)
uniform float chroma;           // colors split at the screen's edges: a hit, Dark Jak (0..1)
uniform float dawn_fog;         // the morning's low fog
uniform float cloud_rays;       // the low sun's rays through the gaps in the clouds
uniform vec4 jak_fx;            // Jak in view space; w: how wet he is (0..1)
uniform float eye_adapt;        // the eye's adaptation: the picture lifted in the dark, lowered in glare
uniform vec4 brightness;        // the player's: exposure - 1 (by the hour), shadow lift, night fill; w: the desert's midday (0..1, Jak 3: the key light held to the side at 48 degrees)
// the light effects (Jak 3: sprites, glows, generic shots, trails): the scene right before the
// sprite buckets (T23's layer 0) and right after them (layer 1). What they added is kept out of the day's grade
// (the desert's stop-down, the shoulders, the eye's adaptation squeezed it into the bright ground)
// and added back after it with a gain. fx_day: 0 at night (the night's own look, unchanged)
uniform sampler2DArray tex_T23;
uniform float fx_day;
uniform float tune_fx_gain = 2.2;    // the effects' light by day, over the scene graded without them
uniform float tune_fx_bright = 0.8;  // more over bright ground (by the scene's brightness under them)
uniform float tune_fx_sat = 1.0;  // their color (>1: more saturated)
uniform float tune_gold_fill = 0.75;  // late afternoon: sand/rock never under this share of the game's color (0: off)
uniform float tune_gold_shadow = 1.0; // ...but not inside a cast shadow on ground facing the sun (0: everywhere, old)
uniform float tune_fx_dark = 0.2;    // the gain's share over dark ground (1: as over lit ground)
uniform float tune_fx_dark0 = 0.04;  // the scene's luma under the effect: dark up to here...
uniform float tune_fx_dark1 = 0.22;  // ...lit from here
uniform float tune_fx_knee = 0.78;   // the shoulder their sum rolls off from, hue kept
uniform float tune_fx_min = 0.02;    // what counts as an effect: the faint changes are smoke, dither
uniform float tune_fx_area_frac = 6.0;  // the surroundings an effect must stand out from: 1/x screen
uniform float tune_fx_area0 = 0.3;  // the mean around / the pixel: up to here a compact effect,
uniform float tune_fx_area1 = 0.7;  // from here a wash of light (stays in the grade)
uniform float tune_fx_wash0 = 0.03;  // that mean itself (and over 2^x wider): from here on a wash too
uniform float tune_fx_wash1 = 0.08;
uniform float tune_fx_wash_lod = 1.5;
uniform float shadow_far_span = 6000.0;  // the far sun map's depth span (m)
uniform float tune_shadow_far_bias_m = 0.45;  // its depth bias (m along the light)
uniform float tune_night_horizon = 0.05;  // the night sky's glow along the horizon
uniform float tune_sky_keep = 1.0; // the game's lines drawn over its sky (windows) kept over ours
uniform float tune_sky_keep_lo = 0.05;  // by how much and how sharply the levels changed it: from here
uniform float tune_sky_keep_hi = 0.14;  // to here, all of the game's pixel
uniform float tune_sky_enclosed = 1.0;  // under a roof the sky through the windows is the game's (0: ours)
uniform float tune_adapt_hi = 1.0;  // the eye's adaptation lifting a dark room: not its bright parts (0: off)
uniform float tune_adapt_hi_lo = 0.5;  // from this brightness (max channel) to 0.9
uniform float tune_sky_enclosed_keep = 1.0;  // under a roof the windows' sky as the game drew it, at the end (0: off)
uniform float tune_sky_enclosed_gain = 1.1;
uniform float tune_smoke_floor = 1.0;  // under a roof: blended smoke's added light back, up to the game's colour (0: off)
uniform float tune_pane_keep = 1.0;  // under a roof the blended window panes (over-long normal) as the game drew them
uniform float tune_lawn = 1.0;             // lawns' macro variation and moss at their occluded feet (0 = off)
uniform float tune_lawn_var = 0.12;        // its light and dark
uniform float tune_lawn_ao = 1.2;          // the moss-dark dirt where the occlusion is
uniform float tune_lawn_under = 1.0;       // the ground under the dense lawns in the blades' shade (0: off)
uniform float tune_lawn_foot = 1.0;        // ...and at the plants' feet (grass tufts, tussocks), which the SSAO misses (0 = off; 10/11/14 debug views)
uniform float tune_lawn_foot_r = 1.0;      // ...reaching this many meters out from the plants' splatted feet
uniform float tune_lawn_foot_k = 0.6;      // ...this much at most
uniform float tune_lawn_foot_split = 0.0;  // (test: 1 = only on the right half of the screen)
uniform float tune_night_win = 0.0;       // lit window panes at night: their light (0 = off)
uniform float tune_night_win_share = 0.4;  // how many of the panes' cells are lit
uniform float tune_night_win_cell = 2.5;   // a lit cell's size, m (its height 1.25x)
uniform float tune_glow_self = 1.0;        // 1: a lit sign's picture keeps its own colors under the glow lights (0: lit by them)
uniform float tune_night_facade = 0.0;       // far buildings' low-res walls at night: lit windows' light (0 = off, >= 10 shows the tag)
uniform float tune_night_facade_share = 0.22; // how many of their windows are lit
uniform float tune_night_facade_floor = 3.5;  // a storey's height, m (a bay 0.85x as wide)
uniform float tune_night_facade_near = 70.0;  // in a lit city, plain and metal walls get them from here (to 1.5x), m
uniform float tune_night_lamp = 1.0;       // lamps and lit signs at night: their picture as light (0 = off, >= 10 shows the tags)
uniform float tune_night_lamp_gain = 1.6;  // how bright, over their texture's color
uniform float tune_sky_keep_night = 1.0;  // the same by night: lights drawn over the game's sky (beacons, beams; at dusk/dawn too); 0 off, 2 by night only, -1 per pixel (old: hard-edged searchlights)
uniform float tune_sky_night_lo = 0.01;   // by how much brighter than the sky: from here
uniform float tune_sky_night_hi = 0.2;    // to here, all of the game's pixel (0.04: the port's mist orb a lilac diamond, its halo cut)
uniform sampler2D tex_T25;  // the game's sky before the levels (capture_sky)
uniform float sky_copy;     // 0: none, 1: compare the scene with it, 2: the scene before the sprites
uniform float tune_sand_grain = 0.5;  // how much of its contrast the shaded sand keeps when it is lifted (0: flat, 1: not lifted)
uniform float tune_shadow_dbg = 0.0; // test: 1 no sun shadows, 2 shadow (r) sunlight (g) tag (b), 5 no middle map, -1 the shade without the sky's fill
uniform float tune_chr_shade = 0.85;  // characters in a shadow: how much of the sun they lose
uniform float tune_chr_gap_m = 1.6;   // ...from casters at least this far toward the sun (0: old 70 cm lookup)
uniform float tune_chr_tint = 1.0;    // their shade's tint: 1 neutral-cool, 0 the land's (desert lilac)
uniform float tune_chr_bounce = 0.5;  // shade taken off them under a high sun (light back from the ground)
uniform float tune_chr_dusk = 0.3;    // extra darkening in shade as the sun gets low (on tune_chr_dark)
uniform float tune_rock_sat = 0.42;   // desert rock by day: saturation cap (0: off)
// (M1, off: at 1.5x the templex hall's floor 10 m out moved 52.0 -> 52.4, inside the flicker; the
// fires' radius is a few meters, the pool needs ~3x, past the light tiles' 1.6x: grow them first)
uniform float tune_fire_floor = 3.0;       // a fire under a roof lights the floor this much further (x radius, <= 3; 1: off)
uniform float tune_fire_floor_gain = 0.3;  // ...and that floor pool this much stronger (on k, squared after)
uniform float tune_lamp_jak_m = 2.5;  // lamps' shadows let go within this far of Jak's feet (m; 0: off)
uniform float tune_chr_pool = 0.12;   // bloom luma beside a character from which, with a low sun, it keeps the game's light in shade (0: off)
uniform float tune_chr_dusk_desat = 0.2;  // and color taken off them then
uniform float tune_chr_dusk_warm = 1.0;    // that shade toward brown (0: cool grey-blue)
uniform float tune_shoulder_knee = 0.85;  // the whole picture's shoulder (>= 1: off, a hard clip)
uniform float tune_shoulder_white = 1.0;  // over 1 by this much: toward white (60%)
uniform float tune_chr_rim = 0.6;     // characters' moon/sky rim at night (0: off)
uniform float tune_shaft_keep = 1.0;  // the game's translucent light columns (arena shaft) kept as drawn (0: off)
uniform float tune_shaft_lo = 0.08;  // the columns kept from this luma of the game's picture on walls (floors: 0.3)
uniform float tune_shaft_n0 = 1.04;
uniform float tune_shaft_n1 = 1.3;
uniform float tune_shaft_spill = 0.8;  // the column's light on the wall beside it (0: off)
uniform float tune_shaft_spill_r = 3.0;
uniform float tune_spec_occ = 1.0;  // reflections taken away by the AO (specular occlusion; 0: off)
uniform float tune_ao_view = 0.0;   // test: 1 = the SSAO debug view (as JAK_ENHANCED_AO_DEBUG=1)
uniform float tune_chr_dark = 0.5;   // and how much darker they get after the grade, in full shade
uniform float fx_mark;  // 1: the alpha of tex_T23's layer 1 is 1 - the blended dust's coverage (capture_fx)
                        // 2: that layer alone, the picture before the warp bucket, no mips (begin_warp)
// (a thin puff's coverage is small: from 0.03 to 0.25 the soft edges and thin parts of Spargus' dust
// still counted as light, added back ungraded with the effects' gain: glowing yellow sheets on the
// shaded ground and a glow around the citizens at dusk)
uniform float tune_fx_dust0 = 0.005;  // that coverage from here...
uniform float tune_fx_dust1 = 0.06;   // ...to here: not a light effect (dust, smoke)
uniform float tune_beacon_soft = 1.0;   // far lamps' columns on water: hidden behind walls, rolled off (0: old)
uniform float tune_beacon_water = 0.25;  // and how bright they get at most
const float tune_beacon_ab = 0.0;     // (test: 1 = the far lamps' points off)
const float tune_beacon_core = 0.45;  // far lamp point: its core's size x the game's glow (1: a big soft yellow disc)
const float tune_beacon_halo = 0.5;   // its halo's reach x (5-11 px; 1 blurred the lamps)
const float tune_beacon_halo_gain = 0.12;  // (was 0.18)
const float tune_beacon_hot = 0.7;    // its middle toward white, a lamp's hot core (0: the glow's hue only)
uniform float tune_shadow_mid_bias_m = 0.35;  // the middle map's depth bias along the light, meters
uniform float tune_ao_multibounce = 1.0;  // the occlusion per channel by the surface's color (0: grey multiply)
uniform float tune_ao_mb_luma = 1.0;      // ...its color only, at the grey multiply's brightness (0: the fit's own, brighter)
uniform float tune_fx_sky_edge = 0.02;  // the sky glows' faintest light let go by a soft gate (no square at the quad's edge; < 0: old subtraction)
uniform float tune_fx_sky_core = 1.6;   // their clipped-white core: at least this bright over our sky (0: off)
uniform float tune_fx_sky = 1.0;  // 1: the sky's glows (sun, moon) kept out of the effects' gain
uniform float tune_spec_aa = 0.25;  // highlights widened by the normal's spread in the pixel (specular AA; 0: off)
uniform float tune_spec_aa_max = 0.18;  // at most this much roughness^2 added
uniform float tune_spec_clamp = 4.0;  // a lamp's highlight never past this many times the lit surface (0: off)
// (light tiles, lights.tiles: per 32x18 screen tile a mask of the lights that may reach it, in a small
// integer texture: as 144 uniform vectors they pushed the composite past NVIDIA's 1024 constant
// registers ("C6020"), and the earlier "0.00 ms gained" was read off the composite's own timer, which
// stops before its fragment work: the tail-span after it holds that)
// 32x39, RGBA32UI. Rows 0-17, a tile each: r the lights 0-31 that may reach the tile, a 32-63, g/b the
// beacons 0-31/32-63. Rows 18-35: rgb the lights 64-159, a the lit signs' quads that may show in the
// tile. Rows 36-37 the lights by depth, a slice of the view's depth a column: rgba the lights 0-127
// whose reach touches it, and r 128-159. Row 38 the damp streets' lamp streaks: the main lights 0-63
// whose streak may cross each of 64 columns of the screen, two a texel (r/g the even one's, b/a the
// odd one's)
uniform highp usampler2D tex_T28;
uniform float light_tiles_on;      // bits: 2 the beacons' masks are filled (beacons.tiles), 4 the depth slices are
                                   // (lights.zbins), 8 rows 18-35 hold something, 16 there are lights past 127
uniform float tune_flash = 2.5;  // explosions' and shots' flash light (light_color.a 2), past the lamps' ceiling (0: as a lamp)
uniform float tune_flash_night = 0.5;  // ...at night x this, gain and ceiling (a blast lit the dark ground near white: 1 as before)
uniform float tune_flash_day = 1.0;    // ...by day x this (desert noon: 1-3 changed the frame by <1%: not what holds the day flash back)
uniform float tune_flash_day_late = 0.7;  // ...by day this share again after the highlights' squeeze (sunlit sand had no room left: a noon blast lit nothing; 0: off)
uniform float tune_flash_dbg = 0.0;    // test: 1 = the flash's light alone (magenta), 2 = it added again at the very end
vec3 g_flash = vec3(0.0);  // the flash's light added in the lights' pass (for the day's late share)
float g_glow_keep = 1.0;  // how much of the glow lights this pixel takes (0 on a lit sign's own picture)
vec3 g_lamp_dbg = vec3(0.0);  // (test tune_lamp_map_dbg 3: the lamps' shadow terms, shown alone)
uniform float tune_dry_glints = 0.5;   // the lights' highlights on dry polished floors and metal (0: off)
uniform float tune_wet_glint = 2.0;     // the lights' highlights on wet ground at most 1/x bright (0: no ceiling, white flashes)
uniform float tune_glint_stone = 0.15;  // ...and how much plain stone gets of them
uniform float tune_low_sheen = 0.5;     // level stone's grazing sheen looking into a low sun (0: off)
uniform float tune_chr_contact = 0.55;   // Jak's contact shadow under his feet (0: off)
uniform sampler2D tex_T33;  // the rays through the clouds at the clouds' size (enh_cloud_rays, cloud_info.w 1)
uniform sampler2D tex_T31;  // the characters' lowest points around Jak, from below (do_chr_occlusion)
uniform mat4 chr_occ_mvp;   // world -> that map
uniform float chr_occ_on;   // its height span (m); 0: none this frame
uniform float tune_chr_occ = 0.7;     // characters' ground occlusion: darkening right under them (0: off)
uniform float tune_chr_occ_r = 0.45;   // ...its soft reach around their silhouette (m)
uniform float tune_chr_occ_h = 1.2;    // ...and the height gap over which it fades (m)
uniform float tune_water_dbg = 0.0;  // test: 1 no lamp columns, 2 no beacons, 3 no reflection, 4 water mask, 5 traced hits/distance/fresnel (r/g/b), 6 hits red / far-mirror share green, 7 depth sources (r far-sea copy = scene, g Hi-Z sea/sky, b near ocean in front), 8 height-8m/shade/slope, 9 deep/near_fade/fresnel, 10 env sample (r fog fallback, g ray ahead, b its screen y), 11 reflection only, 12 no fog fallback for env rays that land on the sea, 13 pond rule/height about 9 m/deep (r/g/b), 14 fresnel (grey), 15 slope (grey), 16 no sun shade on the water or its reflections, 17 the effects' day gain over water too, 18 the shade on the water / on the reflected scene (r/g), 30 no ground color on a creek's edge, 31 no fade at the very edge, 32 no shore foam, 33 no wet shore band, 34 nothing of the game's picture showing through, 35-39 splash sprites (see there), 40 shore foam in fixed white (unlit, as before), 71 lamp/headlight/beacon columns without the cost cull (every light on every pixel, as before), 72 a reflection out of the picture reads its edge's pixels (as before), 73 where the world's tone stands in (r) / the sky over the top row's sample (g) / traced hits (b), 74 no dimmer body in the low sun's shade, 76 the sun's shade on the water from four fixed taps (hard edge, as before), 77 the reflection's fallback as without the mipped picture (Jak 1, 2, the night), 75 that with the fog's color for what stands (as before), 79 the deep water's bank color from any ground near it, a wall's face too (test), 80 the other body (the game's own sea where ours is, ours where the game's is: Jak 1), 81 a sky pixel the game left black mirrors black (as before), 82 the sky's share of the mirror in full where the game's sea is the body, 83 the black plane past the edge of Jak 1's sea stays black (as before), 53 the puddles' dips take a character's feet for a curb (ground_hollow, as before), 54 one raised neighbor makes a gutter (ground_hollow, as before)
uniform float tune_raw_view = 0.0;  // test: 1 the game's own picture (vanilla's colors, effects included, no post), 2 on the right half
uniform float tune_night_keep_raw = 1.0;  // the night spares what's bright in the game's own picture (0: after AO/shadows)
uniform float tune_night_raw_lo = 0.6;    // ...from this luma of it (0.4: as the composite's own)
uniform float tune_night_pale = 0.0;       // (off: slums 22h 19% darker than main, nights must not get darker; 1 = Haven's slums only, pale_ground) night: pale up-facing ground pressed toward the walls (0: off, 2: right half)
uniform float tune_night_pale_knee = 0.09; // ...above this luma (of the final picture)
uniform float tune_night_pale_slope = 0.35; // ...what is left of the luma over the knee
uniform float tune_night_pale_cap = 0.45;   // ...never under this x its luma (-55% at most)
uniform float tune_night_pale_grain = 1.0;  // ...the game's own grain put back on top (planks' gaps; 0: off)
// the sky map (post.sky_map): per world cell the height of the topmost surface over it, traced
uniform sampler2D tex_T30;
uniform vec4 sky_map;       // corner x, z, cell size (game units), cells a side (0: none)
uniform float tune_sky_map_n = 0.6;     // looked up this far out along the normal (m: walls stay wet)
uniform float tune_sky_map_gap = 0.4;   // a surface this far over the point (m) starts to cover it...
uniform float tune_sky_map_soft = 1.2;  // ...all of it this much higher
uniform float tune_sky_map_dbg = 0.0;   // 1: the open sky shown (green open, red covered)
// the light probes (post.probes): a grid around the camera, 32 x 8 x 32 at 2 m (8 slices of 32 side
// by side in x); rgb the levels' light back to it from all around (one bounce), a its open sky
uniform sampler2D tex_T32;
uniform vec4 probe_grid;    // corner x, y, z, cell size (game units; 0: none)
uniform float tune_probe_dbg = 0.0;   // 1: the probes' open sky (grey), 2: their bounce light
uniform float tune_probe_rim = 1.0;   // the characters' night sky rim x the sky their probes see (0: off)
uniform float tune_probe_tint = 0.0;  // characters, by how much they're roofed: toward the bounce light's hue (0: off)
uniform float tune_probe_n = 0.5;     // looked up this far out along the normal (m)
uniform float tune_phys_sky = 1.0;   // the sun's color from the air it crosses (Rayleigh + the area's haze), not the hand ramp (0: off)
uniform float tune_phys_turb = 1.0;  // x the aerosols (the haze) in it
uniform float tune_phys_dome = 1.0;  // the sky dome's hue from the same air (single scattering), brightness kept (0: off; >= 10 shows the hue)
uniform float tune_phys_ozone = 1.0; // x the ozone (300 DU) in the sky dome's air
uniform float tune_phys_shade = 0.0; // the shade's tint from the sun's and the sky's colors by the same air, not the hand lilac (0: off)
uniform float tune_probe_shade = 0.0; // the level's shade under a roof: the bounce's hue, not the blue sky's (0: off; >= 10 shows it)
uniform sampler2D tex_T29;  // Hi-Z: the nearest view depth per tile, mipmapped (post.hiz; sky, sea: 1e30)
uniform int hiz_levels;     // its levels (0: none this frame, the water marches the depth as before)
uniform vec2 hiz_size;      // its level 0 (the depth copy's size)
uniform int tune_hiz_iters = 40;          // the water's Hi-Z reflection: tiles visited at most
uniform float tune_hiz_range_m = 400.0;   // ...on water up to this far (faded over its last quarter)
uniform float tune_hiz_len_m = 400.0;     // ...rays this long
uniform float tune_hiz_dbg = 0.0;         // (test: 1 the old march on the left half, 2 hits magenta,
                                          // 3 old metal/glass reflections, 4 their trust in grey,
                                          // 5 a hit at its tile's middle, as before)
uniform int hiz_surf;      // puddles, metal, glass: their reflection on Hi-Z too (post.hiz_surf)
uniform float tune_hiz_surf_len_m = 150.0;  // ...rays this long (the march: ~25 m)
uniform sampler2D tex_T27;  // the level's albedo (lights.albedo; a: baked light / 2, 0 = none)
uniform float albedo_on;
uniform float tune_albedo_dbg = 0.0;   // (test: 1 the albedo target, 2 its baked light, right half)
uniform float tune_albedo_gain = 0.5;  // the albedo as the lamps' surface color: times this
uniform float tune_albedo_mix = 1.0;   // ...instead of the lit color (0: the lit color, as before)
uniform float tune_far_dbg = 0.0;  // (debug: 1-5 skip one far haze/relight term)
uniform float tune_far_lift = 1.2;  // (not at golden hour: it took the glow off the far range) the desert haze lifts far ground at most this x its own luma (0: off)
uniform float tune_haze_layer = 1.0;  // the desert haze as layers over the ground (0 off, 2 right half only)
uniform float tune_dither = 1.0;      // dither the output (in 8-bit steps; 0: off)
uniform float tune_chr_floor = 0.5;   // characters at a low sun: never darker than this x the game's color (0: off)
uniform float tune_chr_floor_any = 0.5;  // that floor's weight with a high sun too (0: low sun only)
uniform float tune_shade_hue = 0.9;  // near sun shade on colored ground keeps its hue (0: the full tint)
uniform float tune_lantern_halo = 0.07;  // Jak's desert lantern: its wide glow (was 0.2)
uniform float tune_flame_wide = 1.0; // a reported fire's taller flames (the slums' sheets of fire, ~4 m) kept by their warm color
uniform float tune_fx_debug = 0.0;// 1: what the effects added (x4), 2: the effects' weight, 3/5/6: T24/T0/T23, 9: flame_keep/weight/fx_day
uniform float tune_fx_ab = 0.0;
uniform float tune_warm_shadow = 0.0;  // a warm grade's cool push in the shadows (1: the full split, dusk navy)
uniform float tune_dusk_shade = 1.0;  // the shade's blue tint let go as the sun nears the horizon (not the desert; 0: off)
uniform float tune_cloud_in_shade = 0.3;  // cloud shadows inside the sun's shadow (1: as on sunlit ground, old)
uniform float tune_dusk_floor = 0.7;  // the low sun's shade: never under this share of the game's color (0: off)
uniform float tune_dusk_floor_end = 1.0;  // that floor after the grade, in the game's hue (0: before the grade, old)
uniform float tune_dusk_floor_soft = 0.3;  // how far under the floor before the game's hue takes over fully
uniform float tune_fog_floor_m = 2.0;  // the low fog no denser than this far under the camera (0: off)
uniform float tune_fog_max = 1.0;  // and never more than this (1: no cap)
// Enhanced's fog (the haze of `fog`; the heavy one's low layer and lamps come by weather2.y)
uniform float tune_fog_night = 0.5;   // its color at night: this share of the game's fog color (the volume
                                      // pass' mist too: EnhancedPostLight.cpp reads the same key)
uniform float tune_fog_glow = 0.04;   // ...plus a lit city's warm glow in it (the same)
uniform float tune_fog_grey = 0.5;    // its color this much greyer than the game's fog color (a sky blue by day, a
                                      // deep blue at night: a blue wash over the harbour; the same key in the volume)
uniform float tune_fog_bloom = 2.0;   // the lights' glow spread in it: this much of the bloom, by the veil
uniform float tune_fog_sky_m = 2500.0;  // the haze over the sky: as if the sky were this far (m)
uniform float tune_fog_sun = 0.25;    // by day brighter looking toward the sun
uniform float tune_fog_sky_lit = 0.8; // over the sky never darker than this share of the sky behind it (a grey
                                      // of it: the game's dusky fog color lay on a bright dawn sky as smoke)
uniform float tune_fog_low = 0.0;     // the heavy fog's share of ground_fog's low layer (0: none. It lies
                                      // under the camera, not on the ground: over a harbour it closed into a slab)
uniform float tune_fog_keep = 1.0;    // the surfaces' relights let go where the fog hides them (0: off)
uniform float tune_fog_air = 0.5;     // the heavy fog's weight in the air the lamps glow in (1: four times a clear
                                      // night's halos, a wide glare over a lit quay; 0.5: two and a half)
uniform float tune_night_hue = 0.8;  // night: the dim land's hue toward the game's moonlit one (0: off)
uniform float tune_night_hue_lo = 0.3;
uniform float tune_night_hue_hi = 0.6;
uniform float tune_night_hue_chr = 0.5;  // the characters too, at this share (G3: Jak pink and pasted on the moonlit desert; 0: off)
uniform float tune_backlight = 1.0;      // backlit grass and leaves (shrubs, TIE trees) toward the sun: the light through them (0: off, >= 10 shows its weight)
uniform float tune_backlight_cos = 0.55; // from how close to the sun's direction (cosine)
uniform float tune_backlight_split = 0.0; // test: 1 = only on the right half of the screen (A/B in one frame)
uniform float tune_bolt_scene = 1.0;    // lightning lights the scene: a short cold light from the bolt's side of the sky (0: off)
uniform float tune_rain_chars = 1.0;    // characters wet in the rain: darker, a cold sheen on their edges (0: off)
uniform float tune_rain_chr_movie = 0.0; // the wet scenery's look (runs, glinting drops, puddles, splashes) on characters in cutscenes (0: none, 1: as in play)
uniform vec2 tune_rain_chr_near = vec2(1.5, 3.0); // and in play nearer than this (m): it fades out from the second to the first
uniform float tune_wet_leaf = 0.15;     // how much of the wet walls' darkening and sheen grass and leaves get
uniform float tune_sand_mirror = 0.0;   // how much of the puddles and the reflections wet sand gets (1: as the paving)
uniform float tune_wet_deep = 0.6;      // wet level ground deeper in color at the same luma (0: off)
uniform float tune_damp = 1.0;          // the streets damp at night without rain (Haven, town_glow.w): 0 off, 1 as the night has them
uniform float tune_damp_refl = 0.4;     // ...how much of the street's surroundings their sheen mirrors at grazing angles (ground soaked by rain: 0.2)
uniform float tune_damp_dbg = 0.0;      // test: 1 the damp patches blue, 2 red where their sheen is traced, 3 the streaks alone on black, 4 how many lamps a pixel's column of the screen takes (blue, 8 = full), 5 the sheen's trace as long as the rain's
uniform float tune_streak = 2.0;        // the lamps drawn out in long streaks on damp ground, toward the eye (0: off)
uniform vec2 tune_streak_w = vec2(0.22, 0.025);  // ...the streak's spread along the view and across it (the slopes of the film's fine ripples; C++ reads .y too, for the columns' lists)
uniform float tune_streak_rain = 0.0;   // ...and on ground soaked by rain, at night (0: none, as before)
uniform float tune_streak_bump = 0.25;  // ...how much of the paving's relief breaks them up (1: all of it, stray sparks and no streak)
uniform float tune_lamp_contact = 0.8;  // the characters' contact shadows at their feet, away from the lamps that cast shadows (0: off)
uniform float tune_chr_gold_rim = 0.7; // characters at golden hour: a rim of the low sun on their sun-side edges, backlit most (0: off)
uniform float tune_rock_dawn = 1.0;  // and in the morning's low sun (0: off)
uniform float tune_morning_sat_cap = 1.1;  // the morning: the land's saturation at most this times the game's (0: off)
uniform float tune_ground_cav = 1.0;   // the rocky ground's hollows darker and tops lighter by the sky's light, shade too (0: off)
uniform float tune_rock_night = 1.0;  // the rocky ground's warm weathering tint let go at night (0: off)
uniform float tune_night_lamp_cool = 1.0; // night: a lamp pool's faint part toward the moon's hue (0: off)
uniform float tune_night_lamp_lo = 0.15;
uniform float tune_night_lamp_hi = 0.9;
uniform float puddle_level;     // the puddles' water (0..1): outlasts the wet ground, shrinks to the dips
uniform vec4 weather2;          // thunderstorm, ground fog, the sun out after the rain, lightning flash
uniform vec4 dust_wind;         // the wind (world xz, unit), how far it carried the dust (m)
uniform float sheet;            // sheet lightning: the whole sky lit from inside the clouds (0..1)
uniform vec2 snow_heat;          // snowfall, hot air over lava (0..1)
uniform float snow_cover;        // snow lying on the ground (0..1)
uniform vec3 tune_snow_tint = vec3(0.94, 0.99, 1.08);  // (against the warm grade, which made it beige)
uniform float tune_snow_white = 2.5;  // and the lying snow past the grade (1: as graded)
uniform float tune_snow_gain = 1.7;  // the snow's own surface (EnhancedSnow): how much brighter than the game lit it
uniform vec4 strike;            // a bolt to the ground: its foot's elevation (sine), the cloud base's, its distance (game units), on
uniform vec4 sky_kind;          // the evening's sky: stars shown (0..1), the moon's lit part, red eclipse, red sunset now
uniform float sunny;            // a bright summer day (Jak 1's Sandover): deep blue sky, white clouds
uniform vec4 bolt;              // lightning bolt: azimuth (rad), seed, age (s), strength
uniform float close_up;          // cutscenes: nearer than this (game units) no sun shadow map (0 = off)
uniform float movie;             // a cutscene plays (0..1, eased)
uniform vec3 cine_dof;          // cutscenes: focus (view z, game units), aperture, max blur (px; 0 off)
uniform float blast_sparks;     // explosions' sparks and hot air
uniform float fx_detail;        // richer explosions, shots and marks (0 = off)
uniform int decal_count;        // lasting marks: world xyz, radius (game units)
uniform vec4 decal[28];
uniform vec2 decal_info[28];    // age (s), kind (0 an explosion's scorch, 1..4 a shot's hit: red, blue, yellow, dark)
uniform vec4 blast_dir[4];      // gun blasts: where it's fired (view space), w: kind (0 explosion,
                                // 1 red gun, 2 red gun charging: only sparks on the gun, 3 a
                                // charged shot: wide, red going fuchsia at its edges)

in vec2 tex_coord;
// Variable rate shading, rebuilt by the TAA (post.vrs_recon; EnhancedPostScene.cpp's vrs). A coarse
// fragment covers 2 or 4 pixels and its tex_coord and gl_FragCoord are their middle (a whole
// number along a coarse axis; a full-rate fragment's ends in .5). When rebuilt it shades one of
// those pixels instead, another one each frame, exactly as a full-rate fragment would: enh_taa.frag
// gives that pixel this frame and leaves the others their history, so a still picture is the
// full-rate one. vrs_at: where that pixel is from the middle, in pixels (x of a 2x2 fragment, y, x
// of one that is only two wide); all 0: the middle, for all of them, as before. (From the vertex
// shader's tune_vrs_px: this shader has no constant register left for one more uniform.)
flat in vec3 vrs_at;
// pixels from this fragment's middle to the pixel it shades (0 at full rate)
vec2 vrs_px_off() {
  vec2 coarse = step(fract(gl_FragCoord.xy), vec2(0.25));
  return vec2(coarse.y > 0.5 ? vrs_at.x : vrs_at.z, vrs_at.y) * coarse;
}
vec2 vrs_tc;             // the shaded pixel's tex_coord (main sets it first of all)
vec2 vrs_d = vec2(1.0);  // a pixel's share of the step to the next fragment: 0.5 along a coarse axis
void vrs_shade_px() {
  vrs_tc = tex_coord + vrs_px_off() * texel;
  vrs_d = 1.0 - 0.5 * step(fract(gl_FragCoord.xy), vec2(0.25));
}
#define tex_coord vrs_tc
// (a coarse fragment's neighbours are 2 pixels away: its derivatives are twice a pixel's, and what
// is made from them (the specular's width from the normal's change, the water's and the facades'
// footprints) came out wider in the coarse tiles than beside them. A pixel's again, rebuilt or not)
#define dFdx(v) (dFdx(v) * vrs_d.x)
#define dFdy(v) (dFdy(v) * vrs_d.y)
#define fwidth(v) (abs(dFdx(v)) + abs(dFdy(v)))
flat in float flare_vis;     // (enh_composite.vert: once a frame)
flat in vec3 white_balance;
flat in float night_exposure;
out vec4 color;
float pale_w = 0.0;  // the night's pale ground: how much it's pressed down at the end

// x squared (pow() of a negative base is undefined in GLSL: NaN on some drivers)
float sq(float x) {
  return x * x;
}

float luma(vec3 c) {
  return dot(c, vec3(0.2126, 0.7152, 0.0722));
}

// the pixel a per-pixel noise is keyed to. Under variable rate shading (post.vrs) a coarse
// fragment's gl_FragCoord is the centre of the 2 (or 4) pixels it shades, a whole number, and
// interleaved gradient noise read at every other pixel along x is a slow ramp (0.11 a step, not
// 0.55): the dither and every jittered tap turned into wavy bands on smooth dark surfaces. A coarse
// fragment takes its own cell of the coarse grid instead (full rate: gl_FragCoord as before).
// (rebuilt by the TAA, vrs_at: the pixel it shades, so its noise is the full-rate one)
vec2 noise_px() {
  vec2 fc = gl_FragCoord.xy;
  if (vrs_at.y != 0.0) {
    return fc + vrs_px_off();
  }
  return mix(fc, fc * 0.5, step(fract(fc), vec2(0.25)));
}

// the share of [x - w/2, x + w/2] that falls in [lo, hi) of each unit cell (a pulse train box-filtered
// over a pixel's footprint w: no sparkle where a cell is a pixel or less)
float pulse_cover(float x, float w, float lo, float hi) {
  w = max(w, 1e-4);
  float a = x - 0.5 * w;
  float b = x + 0.5 * w;
  float ia = floor(a) * (hi - lo) + clamp(fract(a) - lo, 0.0, hi - lo);
  float ib = floor(b) * (hi - lo) + clamp(fract(b) - lo, 0.0, hi - lo);
  return clamp((ib - ia) / w, 0.0, 1.0);
}

// gradient noise, for water that doesn't repeat
// (without sine: plain arithmetic, cheaper, and gnoise calls it four times; Dave Hoskins' hash)
vec2 hash2(vec2 q) {
  vec3 p3 = fract(q.xyx * vec3(0.1031, 0.1030, 0.0973));
  p3 += dot(p3, p3.yzx + 33.33);
  return -1.0 + 2.0 * fract((p3.xx + p3.yz) * p3.zy);
}

// (noise_lut 1: read from tex_T20, the same noise as a picture, EnhancedPostPasses: 64 cells a
// side, 16 texels each, repeating past them; a bilinear read instead of four hashes)
uniform float noise_lut;
uniform sampler2D tex_T20;
float gnoise(vec2 x) {
  if (noise_lut > 0.5) {
    return textureLod(tex_T20, x * (1.0 / 64.0) + 0.5 / 1024.0, 0.0).r;
  }
  vec2 i = floor(x);
  vec2 f = fract(x);
  vec2 u = f * f * (3.0 - 2.0 * f);
  return mix(mix(dot(hash2(i), f), dot(hash2(i + vec2(1, 0)), f - vec2(1, 0)), u.x),
             mix(dot(hash2(i + vec2(0, 1)), f - vec2(0, 1)), dot(hash2(i + vec2(1, 1)), f - vec2(1, 1)), u.x),
             u.y);
}

// water height (m) at a world point (m): four octaves moving in different directions, each
// faded out when its waves get smaller than a pixel (foot: meters per pixel) so nothing aliases
// (warp: a slow noise field (about -0.5..0.5, ~50 m across) that shifts the small octaves by a few
// of their own cells, so the noise table's 64-cell repeat (24.6 m at 2.6 /m) no longer lines up;
// 0 and the old turn (3-4-5, rational) give the old water)
float water_height(vec2 w, float t, float foot, vec2 warp, bool old) {
  float h = 0.0;
  // (0.61 rad: no rational angle, the octaves' lattices never fall back in line)
  mat2 turn = old ? mat2(0.8, -0.6, 0.6, 0.8) : mat2(0.8196, -0.5729, 0.5729, 0.8196);
  vec2 q = w;
  for (int i = 0; i < 4; i++) {
    float freq = i == 0 ? 0.12 : i == 1 ? 0.35 : i == 2 ? 0.95 : 2.6;
    float amp = i == 0 ? 0.045 : i == 1 ? 0.016 : i == 2 ? 0.0055 : 0.0018;
    vec2 drift = i == 0 ? vec2(0.35, 0.2) : i == 1 ? vec2(-0.25, 0.4) : i == 2 ? vec2(0.5, -0.3) : vec2(-0.6, -0.45);
    float fade = 1.0 - smoothstep(0.3, 1.1, foot * freq);
    vec2 sh = i < 2 ? vec2(0.0) : warp * (i == 2 ? 0.5 : 1.0);
    h += amp * fade * gnoise(q * freq + sh + drift * t * freq * 1.1 + float(i) * (old ? 17.3 : 17.618));
    q = turn * q;
  }
  return h;
}

// the fine ripples: two small octaves drifting against each other over the others (cat's paws),
// gone where they'd be under a pixel
float water_detail(vec2 w, float t, float foot, vec2 warp) {
  vec2 q1 = mat2(0.309, -0.951, 0.951, 0.309) * w;
  vec2 q2 = mat2(-0.719, -0.695, 0.695, -0.719) * w;
  float ts = t * WATER_DETAIL_SPEED;
  float h = 0.0009 * (1.0 - smoothstep(0.3, 1.1, foot * 5.5)) *
            gnoise(q1 * 5.5 + warp * 1.3 + vec2(0.55, 0.3) * ts * 5.5 + 3.71);
  h += 0.0004 * (1.0 - smoothstep(0.3, 1.1, foot * 11.0)) *
       gnoise(q2 * 11.0 + warp * 1.7 - vec2(0.4, -0.5) * ts * 11.0 + 41.3);
  return h;
}

// open-sea swell (m): long waves crossing at an angle, only in deep water (calm in the shallows)
float water_swell(vec2 w, float t) {
  return 0.22 * sin(dot(w, vec2(0.13, 0.07)) + t * 0.8) +
         0.12 * sin(dot(w, vec2(-0.09, 0.17)) + t * 1.1) +
         0.06 * sin(dot(w, vec2(0.27, -0.21)) + t * 1.7);
}

// a rough sea's wind waves (about -1..1): three short trains fanned around the wind, each in
// drifting patches (groups of waves), their crests bent by noise, so nothing lines up in stripes
float wind_sea(vec2 w, vec2 wd, float t) {
  vec2 side = vec2(-wd.y, wd.x);
  float h = 0.0;
  for (int i = 0; i < 3; i++) {
    float ang = i == 0 ? 0.0 : i == 1 ? 0.45 : -0.6;
    float k = i == 0 ? 1.9 : i == 1 ? 2.7 : 3.6;
    vec2 d = wd * cos(ang) + side * sin(ang);
    float group = smoothstep(-0.3, 0.6, gnoise(w * 0.07 + d * t * 0.05 + float(i) * 7.1));
    float bend = 2.0 * gnoise(w * 0.18 + float(i) * 3.3);
    h += group * sin(dot(w, d) * k - t * sqrt(9.8 * k) + bend) / (1.0 + float(i) * 0.6);
  }
  return h * 0.7;
}

// a storm's big waves (about -1..1, the crests sharp, the troughs broad): two long trains near
// the wind's direction, their crests bent and broken by noise
float storm_sea(vec2 w, vec2 wd, float t) {
  vec2 side = vec2(-wd.y, wd.x);
  float h = 0.0;
  for (int i = 0; i < 2; i++) {
    float ang = i == 0 ? 0.12 : -0.35;
    float k = i == 0 ? 0.32 : 0.5;  // 20 m and 12 m waves
    vec2 d = wd * cos(ang) + side * sin(ang);
    float ph = dot(w, d) * k - t * sqrt(9.8 * k) + 2.5 * gnoise(w * 0.025 + float(i) * 4.1);
    float s = 0.5 + 0.5 * sin(ph);
    h += (pow(s, 2.5) * 2.0 - 0.6) * (i == 0 ? 0.65 : 0.35) *
         (0.6 + 0.4 * gnoise(w * 0.03 + d * t * 0.04 + float(i) * 9.0));
  }
  return h;
}

// caustics: the bright net that waves focus on a shallow sea bed (0..1), two drifting layers
float caustics(vec2 w, float t) {
  float a = 1.0 - abs(gnoise(w * 1.3 + vec2(t * 0.30, t * 0.17)));
  float b = 1.0 - abs(gnoise(w * 1.7 * mat2(0.8, -0.6, 0.6, 0.8) - vec2(t * 0.21, -t * 0.26)));
  return pow(a, 6.0) * pow(b, 6.0) * 4.0 + pow(min(a, b), 10.0);
}

float view_z(float d) {
  return d > 1e-7 ? abs(proj.y / (d * 2.0 - 1.0 - proj.x)) : 0.0;
}

// screen-space shadow toward a dynamic light: a few steps through the depth buffer, up to 3 m
// (and short of the light itself, which often sits inside its lamp)
// (reach: how far toward the light the ray looks, game units; steps: how many samples)
float light_blocked_by(vec3 from, vec3 lp, float jitter, float reach, int steps) {
  vec3 dir = lp - from;
  float len = length(dir);
  vec3 stp = dir / len * (reach / float(steps));
  for (int s = 0; s < steps; s++) {
    vec3 q = from + stp * (float(s) + jitter);
    if (q.z < 0.3 * 4096.0) {
      break;
    }
    vec2 quv = vec2(q.x * proj.z / q.z, q.y * proj.w / q.z) * 0.5 + 0.5;
    if (quv.x < 0.0 || quv.y < 0.0 || quv.x > 1.0 || quv.y > 1.0) {
      break;
    }
    float sd = texture(tex_T3, quv).r;
    if (sd > 1e-7) {
      float sz = view_z(sd);
      // something in front of the ray (but not a whole building's depth: then it's beside it)
      float gap = q.z - sz;
      if (gap > 0.04 * 4096.0 + q.z * 0.004 && gap < 1.5 * 4096.0) {
        return 1.0;
      }
    }
  }
  return 0.0;
}

// the lights that may touch this pixel (light tiles, lights.tiles): each light's sphere grown to
// what any loop over the lights reaches (1.6 x its radius: the highlights on metal, the glow in the
// air along the ray; and its halo's angle), lowest index first, as five words of 32 lights
// (lights.tiles 0: every tile has every light); the sixth word the lit signs' quads
uint g_light_bits[6];
bool g_light_bits_read = false;
void light_tile_read() {
  if (g_light_bits_read) {
    return;
  }
  g_light_bits_read = true;
  ivec2 lt = clamp(ivec2(tex_coord * vec2(32.0, 18.0)), ivec2(0), ivec2(31, 17));
  uvec4 a = texelFetch(tex_T28, lt, 0);
  uvec4 b = uvec4(0u);
  if ((int(light_tiles_on + 0.5) & 8) != 0) {
    b = texelFetch(tex_T28, lt + ivec2(0, 18), 0);
  }
  g_light_bits = uint[6](a.r, a.a, b.r, b.g, b.b, b.a);
}
// the lights that may reach a surface at this depth (view z): the tile's that also touch its slice of
// the view's depth (4 slices an octave from 1 m: lights.zbins). A street's lamps stand in a row behind
// one another on the same tiles; for the loops at a surface (the glow in the air runs along the whole
// ray and takes the tile's)
uint g_light_near[5];
bool g_light_near_read = false;
void light_near_read(float view_z) {
  if (g_light_near_read) {
    return;
  }
  g_light_near_read = true;
  light_tile_read();
  g_light_near = uint[5](g_light_bits[0], g_light_bits[1], g_light_bits[2], g_light_bits[3], g_light_bits[4]);
  if ((int(light_tiles_on + 0.5) & 4) != 0) {
    int zb = clamp(int(floor(log2(max(view_z, 4096.0) / 4096.0) * 4.0)), 0, 31);
    uvec4 za = texelFetch(tex_T28, ivec2(zb, 36), 0);
    g_light_near[0] &= za.r;
    g_light_near[1] &= za.g;
    g_light_near[2] &= za.b;
    g_light_near[3] &= za.a;
    if ((int(light_tiles_on + 0.5) & 16) != 0) {
      g_light_near[4] &= texelFetch(tex_T28, ivec2(zb, 37), 0).r;
    }
  }
}

// the same, soft: the steps a little packed near the surface (t between u and u^2: a leg standing
// on the floor met more often), and each hit
// shading by how clearly the ray passes behind the thing (its depth gap over the threshold) and
// less the further along the ray it is (a wider penumbra). The binary march's coarse jittered steps
// broke Jak's shadow from the cars' headlights at his feet into dark dashes and blocks (Haven port,
// 22h, the brick and the plates by the curb). tune_lamp_map_soft 0: hard, the binary march
uniform float tune_lamp_map_soft = 1.5;  // penumbra: 4 taps this many texels around (0: one tap)
float light_blocked_soft(vec3 from, vec3 lp, float jitter, float reach, int steps) {
  if (tune_lamp_map_soft <= 0.0) {
    return light_blocked_by(from, lp, jitter, reach, steps);
  }
  vec3 dir = normalize(lp - from);
  float sh = 0.0;
  for (int s = 0; s < steps; s++) {
    float u = (float(s) + jitter) / float(steps);
    // (half way between even steps and u^2: u^2 alone left the far end's gaps 2x the even ones,
    // long shadows of legs and poles broke up past ~1.5 m)
    vec3 q = from + dir * (mix(u, u * u, 0.5) * reach);
    if (q.z < 0.3 * 4096.0) {
      break;
    }
    vec2 quv = vec2(q.x * proj.z / q.z, q.y * proj.w / q.z) * 0.5 + 0.5;
    if (quv.x < 0.0 || quv.y < 0.0 || quv.x > 1.0 || quv.y > 1.0) {
      break;
    }
    float sd = texture(tex_T3, quv).r;
    if (sd > 1e-7) {
      float gap = q.z - view_z(sd);
      float th = 0.04 * 4096.0 + q.z * 0.004;
      if (gap > th && gap < 1.5 * 4096.0) {
        sh = max(sh, smoothstep(th, 2.5 * th, gap) * (1.0 - 0.25 * u * u));
        if (sh > 0.98) {
          break;
        }
      }
    }
  }
  return sh;
}

float light_blocked(vec3 from, vec3 lp, float jitter) {
  return light_blocked_soft(from, lp, jitter, min(length(lp - from) * 0.85, 3.0 * 4096.0), 8);
}

// lamps' shadow maps (lights.shadow_maps): a cube map per slot, its faces as GL's cube maps want
// them, depth from a 90 degree perspective with the lamp's near and far planes
uniform samplerCubeArrayShadow tex_T35;
uniform vec4 lamp_shadow_pos[8];   // per light (the first 8): its map's place (world, game units), far plane
// the first 8 lights' shadows, one float each: 32 x its weight (0-15 for 0-1) + the slot of its map
// (the cube array's layer, 0-15; 16: none) + 0.9 x the map's share of the shadow (the rest the march)
uniform vec4 lamp_shadow_slot[2];
uniform vec2 lamp_shadow_params;  // near plane (game units), 2 / the faces' size
uniform float tune_lamp_map_bias = 1.5;  // pushed off the surface along its normal (texels there)
// (tune_lamp_map_soft: declared with the march above)
uniform float tune_lamp_map_dbg = 0.0;   // test: > 0 adds the map's shadow red, the march's green (times this)
uniform float tune_lamp_map_dbg_slot = -1.0;  // test: only this slot's (-1: all)
uniform float tune_lamp_map_flat = 1.0;  // the maps looked up from the flat surface (0: from the detail normal, as before)
// (x: the shadow's weight, y: the map's slot (16: none), z: the map's share)
vec3 lamp_shadow_of(int i) {
  if (i >= 8) {
    return vec3(0.0, 16.0, 0.0);
  }
  float v = lamp_shadow_slot[i >> 2][i & 3];
  float s = mod(floor(v), 32.0);
  return vec3(floor(v / 32.0) / 15.0, s, s < 16.0 ? clamp(fract(v) / 0.9, 0.0, 1.0) : 0.0);
}
int lamp_map_slot(int i) {
  vec3 sh = lamp_shadow_of(i);
  return sh.y < 16.0 && sh.z > 0.0 ? int(sh.y) : -1;
}
// (i: the light, its map's place and far plane; s: its map's layer)
float lamp_map_tap(int i, int s, vec3 d) {
  float zf = max(abs(d.x), max(abs(d.y), abs(d.z)));
  float n = lamp_shadow_params.x, f = lamp_shadow_pos[i].w;
  if (zf <= n || zf >= f) {
    return 1.0;
  }
  float ref = 0.5 * ((f + n) / (f - n) - 2.0 * f * n / ((f - n) * zf)) + 0.5;
  return texture(tex_T35, vec4(d, float(s)), ref);
}
// 1 lit, 0 in the lamp's shadow (wp, wn: the pixel's world place and normal)
float lamp_map_lit(int i, int s, vec3 wp, vec3 wn, float jitter) {
  vec3 d = wp - lamp_shadow_pos[i].xyz;
  float texel = max(abs(d.x), max(abs(d.y), abs(d.z))) * lamp_shadow_params.y;
  d += wn * texel * tune_lamp_map_bias;
  if (tune_lamp_map_soft <= 0.0) {
    return lamp_map_tap(i, s, d);
  }
  vec3 dn = normalize(d);
  vec3 t1 = normalize(cross(dn, abs(dn.y) < 0.9 ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0)));
  vec3 t2 = cross(dn, t1);
  float r = texel * tune_lamp_map_soft;
  float a = jitter * 6.2831853;
  float sum = 0.0;
  for (int k = 0; k < 4; k++) {
    float ang = a + float(k) * 1.5707963;
    float rk = (k == 0 || k == 2) ? r : 0.5 * r;
    sum += lamp_map_tap(i, s, d + (t1 * cos(ang) + t2 * sin(ang)) * rk);
  }
  return sum * 0.25;
}

// (one tap of it, hard: under the damp streets' lamp streaks, long soft shapes themselves; the four
// of lamp_map_lit for every lamp in a pixel's column were most of the streaks' cost)
float lamp_map_lit1(int i, int s, vec3 wp, vec3 wn) {
  vec3 d = wp - lamp_shadow_pos[i].xyz;
  float texel = max(abs(d.x), max(abs(d.y), abs(d.z))) * lamp_shadow_params.y;
  return lamp_map_tap(i, s, d + wn * texel * tune_lamp_map_bias);
}

// a contact shadow toward the light: only what's close in depth to the ray counts (a thin thing
// standing in front of it isn't its shadow), softer the farther along the ray it's met
float pixel_angle();

float contact_shadow(vec3 from, vec3 dir) {
  const int STEPS = 10;
  const float reach = 0.5 * 4096.0;
  // (steps offset per pixel and frame, as light_blocked's: fixed ones left 5 cm stair bands at the
  // feet that the TAA couldn't average away)
  float jit = fract(pixel_angle() * 0.1591549);
  for (int s = 0; s < STEPS; s++) {
    float t = (float(s) + jit) / float(STEPS);
    vec3 q = from + dir * reach * t;
    if (q.z < 0.3 * 4096.0) {
      break;
    }
    vec2 quv = vec2(q.x * proj.z / q.z, q.y * proj.w / q.z) * 0.5 + 0.5;
    if (quv.x < 0.0 || quv.y < 0.0 || quv.x > 1.0 || quv.y > 1.0) {
      break;
    }
    float sd = texture(tex_T3, quv).r;
    if (sd > 1e-7) {
      float gap = q.z - view_z(sd);
      if (gap > 0.02 * 4096.0 + q.z * 0.002 && gap < 0.25 * 4096.0) {
        return 1.0 - t * t;
      }
    }
  }
  return 0.0;
}

vec3 view_pos(vec2 uv, float d) {
  float z = proj.y / (d * 2.0 - 1.0 - proj.x);
  vec2 ndc = uv * 2.0 - 1.0;
  return vec3(ndc.x * z / proj.z, ndc.y * z / proj.w, z);
}

// the normal target, "none" where it holds no normal: a draw that blended into it (the arena's
// light shaft) left a vector longer than any material's tag (1.0): AO went black under it
vec4 gbuf(vec2 uv) {
  vec4 g = texture(tex_T11, uv);
  return dot(g.rgb * 2.0 - 1.0, g.rgb * 2.0 - 1.0) > 1.04 ? vec4(0.0) : g;
}

// how much of the sun the shadow map says is blocked at a world point (game units), 0..1

// the surface normal in view space, toward the camera: the level's own normal where it wrote one,
// else rebuilt from the depth buffer (the neighbor on each axis with the smaller depth jump)
// (the flat triangle's normal from the depth buffer alone, toward the camera: no detail normals)
vec3 depth_normal(vec2 uv, vec3 p) {
  vec3 pr = view_pos(uv + vec2(texel.x, 0), texture(tex_T3, uv + vec2(texel.x, 0)).r);
  vec3 pl = view_pos(uv - vec2(texel.x, 0), texture(tex_T3, uv - vec2(texel.x, 0)).r);
  vec3 pu = view_pos(uv + vec2(0, texel.y), texture(tex_T3, uv + vec2(0, texel.y)).r);
  vec3 pd = view_pos(uv - vec2(0, texel.y), texture(tex_T3, uv - vec2(0, texel.y)).r);
  vec3 dx = abs(pr.z - p.z) < abs(p.z - pl.z) ? pr - p : p - pl;
  vec3 dy = abs(pu.z - p.z) < abs(p.z - pd.z) ? pu - p : p - pd;
  vec3 nn = normalize(cross(dx, dy));
  return dot(nn, -p) < 0.0 ? -nn : nn;
}
vec3 surface_normal(vec2 uv, vec3 p) {
  vec4 g = gbuf(uv);
  if (g.a > 0.17) {
    vec3 nn = normalize((g.rgb * 2.0 - 1.0) * view_to_world);  // world -> view (transpose)
    return dot(nn, -p) < 0.0 ? -nn : nn;
  }
  return depth_normal(uv, p);
}

// the nearest level triangle along o + d * t (world, game units, d unit length), up to tmax:
// its color in the game's own baked light at this hour, and how far it is
bool rt_trace(vec3 o, vec3 d, float tmax, out vec3 color, out float dist) {
  vec3 dd = vec3(abs(d.x) < 1e-7 ? 1e-7 : d.x, abs(d.y) < 1e-7 ? 1e-7 : d.y,
                 abs(d.z) < 1e-7 ? 1e-7 : d.z);
  vec3 inv = 1.0 / dd;
  float best = tmax;
  int best_tri = -1;
  int best_level = 0;
  vec2 best_uv = vec2(0.0);
  int stack[32];
  for (int l = 0; l < rt_levels; l++) {
    int nb = rt_base[l].x;
    int tb = rt_base[l].y;
    int sp = 0;
    stack[sp++] = 0;
    int steps = 0;
    while (sp > 0 && steps < 400) {
      steps++;
      int ni = stack[--sp];
      vec4 a = rt_nodes[(nb + ni) * 2];
      vec4 b = rt_nodes[(nb + ni) * 2 + 1];
      vec3 t0 = (a.xyz - o) * inv;
      vec3 t1 = (b.xyz - o) * inv;
      vec3 tlo = min(t0, t1);
      vec3 thi = max(t0, t1);
      float tn = max(max(tlo.x, tlo.y), max(tlo.z, 0.0));
      float tf = min(min(thi.x, thi.y), min(thi.z, best));
      if (tn > tf) {
        continue;
      }
      int first = int(floatBitsToUint(a.w));
      int count = int(floatBitsToUint(b.w));
      if (count > 0) {
        for (int k = 0; k < count; k++) {
          int ti = (tb + first + k) * 5;
          vec3 v0 = rt_tris[ti].xyz;
          vec3 e1 = rt_tris[ti + 1].xyz;
          vec3 e2 = rt_tris[ti + 2].xyz;
          vec3 pv = cross(d, e2);
          float det = dot(e1, pv);
          if (abs(det) < 1e-4) {
            continue;
          }
          float id = 1.0 / det;
          vec3 tv = o - v0;
          float u = dot(tv, pv) * id;
          if (u < 0.0 || u > 1.0) {
            continue;
          }
          vec3 qv = cross(tv, e1);
          float v = dot(d, qv) * id;
          if (v < 0.0 || u + v > 1.0) {
            continue;
          }
          float t = dot(e2, qv) * id;
          if (t > 0.0 && t < best) {
            best = t;
            best_tri = ti;
            best_level = l;
            best_uv = vec2(u, v);
          }
        }
      } else if (sp < 31) {
        stack[sp++] = first;   // the right child (the farther one, usually: later)
        stack[sp++] = ni + 1;  // the left child, next
      }
    }
  }
  if (best_tri < 0) {
    return false;
  }
  vec3 tex = unpackUnorm4x8(floatBitsToUint(rt_tris[best_tri].w)).rgb;
  uint layer = floatBitsToUint(rt_tris[best_tri + 2].w);
  if (layer != 0xffffffffu && rt_base[best_level].w >= 0) {
    vec4 a = rt_tris[best_tri + 3];
    vec2 uv2 = rt_tris[best_tri + 4].xy;
    vec2 tuv = a.xy * (1.0 - best_uv.x - best_uv.y) + a.zw * best_uv.x + uv2 * best_uv.y;
    // coarser further away (the ray's footprint grows with the distance)
    float lod = clamp(log2(best / (6.0 * 4096.0)), 0.0, 6.0);
    tex = textureLod(tex_T12, vec3(tuv, float(rt_base[best_level].w + int(layer))), lod).rgb;
  }
  int pi = (rt_base[best_level].z + int(floatBitsToUint(rt_tris[best_tri + 1].w))) * 8;
  vec4 tod = vec4(0.0);
  for (int k = 0; k < 8; k++) {
    tod += unpackUnorm4x8(rt_pal[pi + k]) * rt_tod[k];
  }
  // as the game's background shader: (time-of-day color * 2) * texture
  color = min(tod.rgb, vec3(1.0)) * 2.0 * tex;
  // the distance haze the game would put on it
  color = mix(color, fog_color, smoothstep(40.0 * 4096.0, 450.0 * 4096.0, best) * 0.85);
  dist = best;
  return true;
}

// lava, by its color in the game's own picture: red, much less green, next to no blue. A full orange
// is only 0.3-0.4 in luma, so by brightness alone the night took it for scenery and nine tenths of its
// light off it: Jak 1's lava lakes went to a dull brown. Only where there is lava around (the hot
// air's amount, snow_heat.y): elsewhere a wall in warm lamplight has these colors too.
// (Jak 3's volcano, water_unify: only the lava's own hue, 1 - b/r 0.86-0.97. The rock around is painted
// in its light there, 0.61-0.84, and what of it was kept made bright patches on a black wall. Jak 1's
// lava is paler than that through its steam)
// (tune_water_dbg 85: off, test)
float red_hot(vec3 game) {
  float r = max(game.r, 1e-3);
  return abs(tune_water_dbg - 85.0) < 0.5 ? 0.0
      : snow_heat.y * smoothstep(0.32, 0.62, game.r) *
            smoothstep(mix(0.5, 0.82, water_unify), mix(0.8, 0.9, water_unify), 1.0 - game.b / r) *
            (1.0 - smoothstep(0.7, 0.9, game.g / r));
}

// dark nights on a color taken from the scene (reflections read it before the night darkens it):
// the same darkening, what shines by itself kept
vec3 night_dim(vec3 col) {
  if (night_dark.x <= 0.0) {
    return col;
  }
  float l = luma(col);
  vec3 moon = vec3(l) * mix(vec3(0.7, 0.82, 1.1), vec3(1.1, 0.55, 0.45), sky_kind.z);
  vec3 darkened = mix(col, moon, 0.45 * night_dark.x) * (1.0 - 0.9 * night_dark.x);
  return mix(darkened, col, max(smoothstep(0.4, 0.85, l), red_hot(col)));
}

// a reflection: the screen-space one where it found something (ssr_hit), else what the ray meets
// in the levels (rt_mode), else env (the screen where the ray vanishes, or the fog color)
vec3 reflection_with_rt(vec3 p, vec3 r, vec3 env, vec3 ssr, float ssr_hit, float tmax,
                        float amount) {
  if (rt_mode >= 2) {
    ssr_hit = 0.0;
  }
  if (rt_mode == 3) {
    env = vec3(1.0, 0.0, 1.0);
  }
  if (rt_mode > 0 && ssr_hit < 0.99) {
    vec3 o = view_to_world * p + cam_pos;
    vec3 d = normalize(view_to_world * r);
    vec3 rc;
    float rd;
    // start a little off the surface, so it doesn't find itself
    if (amount > 0.0 && rt_trace(o + d * (0.1 * 4096.0), d, tmax, rc, rd)) {
      env = mix(env, rc, amount);
    }
  }
  return night_dim(mix(env, ssr, ssr_hit));
}

float hiz_trace(vec3 p, vec3 r, float z0, float max_len, float jitter, out vec2 uv);

// (metal and glass: how far the reflection can be trusted, 0..1, set by trace_reflection: 1 where
// the ray met something on screen (or was traced), else how far off the screen's pixel lies where
// the ray vanishes; a near one (Jak, a wall in front, the camera's own side) isn't what the ray sees)
float refl_conf = 1.0;
// (the damp streets' lamp streaks: with g_refl_len_want, how far along the ray trace_reflection's
// screen hit lies (game units; 1e30: none). g_refl_rt 0: none of the levels' traced fallback)
bool g_refl_len_want = false;
float g_refl_len = 1e30;
float g_refl_rt = 1.0;
// (the damp streets' sheen is traced short: trace_reflection visits at most this many of the Hi-Z
// walk's tiles, or takes this many of the march's steps: what stands near the pixel on screen,
// the rest is the screen where the ray vanishes, as on any miss. The whole walk, 40 tiles, took
// 0.9-1.3 ms at 2560x1600 over a damp plaza, 12 nothing that can be measured)
int g_refl_steps = 1000;
// tune_hiz_dbg 3: the old reflections (no back-face reject, trusted fallback), 4: refl_conf as grey
const float REFL_ENV_NEAR = 40.0;   // m: a fallback pixel this near is not trusted at all...
const float REFL_ENV_FAR = 150.0;   // ...from this far fully (the sky always)
const float REFL_BACKFACE = 0.15;   // a hit whose normal points along the ray by more is its back
const float REFL_MISS_KEEP = 0.3;   // how much of an untrusted reflection metal and glass keep

// (a screen hit at uv seen from behind along r: the ray would meet the surface's back side, whose
// front the screen shows; the level's own normals only, the rebuilt ones are too noisy at edges)
bool refl_backface(vec2 uv, vec3 r) {
  vec4 g = gbuf(uv);
  if (g.a <= 0.17 || abs(tune_hiz_dbg - 3.0) < 0.5) {
    return false;
  }
  vec3 hn = normalize((g.rgb * 2.0 - 1.0) * view_to_world);
  return dot(hn, r) > REFL_BACKFACE;
}

// what a surface reflects along r (view space): the scene where the ray meets the depth buffer
// (a short march), else the screen where the ray vanishes (the sky, far hills); hit: how sure
vec3 trace_reflection(vec3 p, vec3 r, float z, out float hit) {
  hit = 0.0;
  g_refl_len = 1e30;
  vec3 env = fog_color;
  float env_ok = 0.0;
  if (r.z > 1e-3) {
    vec2 env_uv = clamp(0.5 * vec2(proj.z * r.x, proj.w * r.y) / r.z + 0.5, vec2(0.002), vec2(0.998));
    env = texture(tex_T0, env_uv).rgb;
    float ed = texture(tex_T3, env_uv).r;
    env_ok = ed <= 1e-7 ? 1.0 : smoothstep(REFL_ENV_NEAR * 4096.0, REFL_ENV_FAR * 4096.0, view_z(ed));
  }
  vec3 ssr = env;
  float step_len = 0.15 * 4096.0 + z * 0.01;
  float jit = fract(52.9829189 * fract(dot(noise_px(), vec2(0.06711056, 0.00583715))) +
                    haze.w * 7.13);
  vec3 q = p + r * (0.05 * 4096.0 + z * 0.002 + step_len * jit);
  // (post.hiz + tune_hiz_surf: rays going away walk the depth pyramid, out to tune_hiz_surf_len_m
  // instead of the march's ~25 m; toward the camera the march, which also finds what stands nearer)
  bool hiz = hiz_levels > 0 && hiz_surf > 0 && r.z > 0.0 &&
             !(abs(tune_hiz_dbg - 1.0) < 0.5 && tex_coord.x < 0.5);
  if (hiz) {
    vec2 huv;
    if (hiz_trace(p + r * (0.05 * 4096.0 + z * 0.002), r, z, tune_hiz_surf_len_m * 4096.0,
                  jit, huv) > 0.5 && !refl_backface(huv, r)) {
      vec2 edge = min(huv, 1.0 - huv);
      hit = smoothstep(0.0, 0.06, min(edge.x, edge.y));
      ssr = abs(tune_hiz_dbg - 2.0) < 0.5 ? vec3(1.0, 0.0, 1.0) : texture(tex_T0, huv).rgb;
      if (g_refl_len_want) {
        float hd = texture(tex_T3, huv).r;
        g_refl_len = hd > 1e-7 ? max(view_z(hd) - p.z, 0.0) / max(r.z, 1e-3) : 1e30;
      }
    }
  }
  for (int i = 0; i < (hiz ? 0 : min(20, g_refl_steps)); i++) {
    float used = step_len;
    q += r * step_len;
    step_len *= 1.15;
    if (q.z <= 0.0) {
      break;
    }
    vec2 quv = 0.5 * vec2(proj.z * q.x, proj.w * q.y) / q.z + 0.5;
    if (quv.x < 0.0 || quv.y < 0.0 || quv.x > 1.0 || quv.y > 1.0) {
      break;
    }
    float sd = texture(tex_T3, quv).r;
    if (sd <= 1e-7) {
      continue;
    }
    float scene_z = view_z(sd);
    if (q.z > scene_z && q.z - scene_z < step_len + 2048.0) {
      // halve back and forth between the last step in front of the scene and this one
      vec3 lo = q - r * used;
      vec3 hi = q;
      for (int k = 0; k < 5; k++) {
        vec3 mid = 0.5 * (lo + hi);
        vec2 muv = 0.5 * vec2(proj.z * mid.x, proj.w * mid.y) / max(mid.z, 1.0) + 0.5;
        float md = texture(tex_T3, muv).r;
        if (md > 1e-7 && mid.z > view_z(md)) {
          hi = mid;
        } else {
          lo = mid;
        }
      }
      if (hi.z > 0.0) {
        quv = 0.5 * vec2(proj.z * hi.x, proj.w * hi.y) / hi.z + 0.5;
      }
      // (it only passed behind an edge, the depth jumps there: the pixel isn't what it reflects,
      // it would smear a streak over the surface. The ray goes on)
      float hd = texture(tex_T3, quv).r;
      if (hd <= 1e-7 || abs(hi.z - view_z(hd)) > used * 0.25 + 0.1 * 4096.0) {
        continue;
      }
      // (its back: what the screen shows there faces away from the ray. The ray goes on)
      if (refl_backface(quv, r)) {
        continue;
      }
      vec2 edge = min(quv, 1.0 - quv);
      hit = smoothstep(0.0, 0.06, min(edge.x, edge.y));
      ssr = texture(tex_T0, quv).rgb;
      g_refl_len = length(hi - p);
      break;
    }
  }
  vec3 refl = reflection_with_rt(p, r, env, ssr, hit, 60.0 * 4096.0, g_refl_rt);
  refl_conf = abs(tune_hiz_dbg - 3.0) < 0.5 ? 1.0 : hit + (1.0 - hit) * env_ok;
  if (rt_mode > 0) {
    hit = 1.0;  // traced or not, it's the best there is
    refl_conf = 1.0;
  }
  return refl;
}

// a per-pixel angle that changes every frame (interleaved gradient noise; the TAA averages it)
float pixel_angle() {
  return 6.2832 * fract(52.9829189 * fract(dot(noise_px(), vec2(0.06711056, 0.00583715))) +
                        haze.w * 7.13);
}

// a surface's reflection direction, not a perfect mirror's: a still fine grain in the surface, and
// each ray spread a little differently every frame (the TAA averages it to a soft, slightly matte
// look). rough: the spread's size (radians, about)
// specular AA (Kaplanyan 2016, Tokuyoshi): a Blinn-Phong exponent widened by the normal's variance
// across the pixel, so a lobe narrower than that spread can't light single pixels the TAA rejects
float aa_exp(float e, float var) {
  float a2 = 2.0 / (e + 2.0);
  a2 = min(a2 + min(var, tune_spec_aa_max), 1.0);
  return max(2.0 / a2 - 2.0, 1.0);
}

vec3 rough_reflection(vec3 p, vec3 v, vec3 n, float z, float rough) {
  vec3 a = abs(n.x) < 0.7 ? vec3(1.0, 0.0, 0.0) : vec3(0.0, 1.0, 0.0);
  vec3 t = normalize(cross(n, a));
  vec3 b = cross(n, t);
  // the grain sits on the surface (world space; from the plane it faces), fading out with distance
  // before it would shimmer
  vec3 w = (view_to_world * p + cam_pos) / 4096.0;
  vec3 wn = abs(view_to_world * n);
  vec2 g = wn.y > wn.x && wn.y > wn.z ? w.xz : (wn.x > wn.z ? w.yz : w.xy);
  float near = 1.0 - smoothstep(6.0 * 4096.0, 20.0 * 4096.0, z);
  vec2 grain = vec2(gnoise(g * 45.0), gnoise(g * 45.0 + 11.7)) * near * 1.6;
  float ang = pixel_angle();
  float rad = sqrt(fract(ang * 1.618));
  vec2 spread = vec2(cos(ang), sin(ang)) * rad;
  vec3 m = normalize(n + (t * (grain.x + spread.x) + b * (grain.y + spread.y)) * rough * 0.5);
  vec3 r = reflect(v, m);
  // (a tilted micro-surface must not reflect into the surface itself)
  float below = dot(r, n);
  return below < 0.02 ? normalize(r + n * (0.02 - below)) : r;
}

// the i-th of n points spread evenly over the unit disk (Vogel), turned by rot
vec2 vogel(int i, int n, float rot) {
  float r = sqrt((float(i) + 0.5) / float(n));
  float a = float(i) * 2.39996 + rot;
  return r * vec2(cos(a), sin(a));
}

// the characters' contact shadow toward a lamp, by the map of their lowest points (tex_T31, the
// ground occlusion's: the characters alone, the same from every camera): a short ray from the
// surface toward the lamp through the map; where it passes over a character's underside, that
// character stands in the light's way. s0: the surface in the map (uv, height), ds: the ray there,
// rr: 3 cm in the map. Soft: the nearer the blocker the darker, each step blurred a little wider
// than the last and turned differently every pixel and frame (the TAA averages it). No depth
// buffer in it: no dark box from Jak's body, no dashes along the bricks, nothing from the paving
float chr_lamp_contact(vec3 s0, vec3 ds, float rr, float rot) {
  const int STEPS = 8;
  float jit = fract(rot * 0.1591549);
  float sh = 0.0;
  for (int k = 0; k < STEPS; k++) {
    // (the steps closer together at the feet: 5 cm there, 15 at the ray's end)
    float u = (float(k) + jit) / float(STEPS);
    float t = u * (0.4 + 0.6 * u);
    vec3 q = s0 + ds * t;
    q.xy += vogel(k, STEPS, rot) * rr * (0.4 + 1.6 * t);
    float d = texture(tex_T31, q.xy).r;
    // (its lowest point under the ray here, and not far below the surface itself: one standing on
    // a floor below this one isn't in the lamp's way)
    if (d < 0.9999 && (s0.z - d) * chr_occ_on < 0.25) {
      sh = max(sh, smoothstep(-0.01, 0.04, (q.z - d) * chr_occ_on) * (1.0 - t * t));
    }
  }
  return sh;
}

// the normal averaged over about a meter around this pixel (only what lies at about the same depth,
// and not past 40 m, where a meter is a few pixels), so a light's edge doesn't draw the triangles
vec3 soft_normal(vec2 uv, vec3 n, float z) {
  if (z > 40.0 * 4096.0) {
    return n;
  }
  vec2 r = vec2(proj.z, proj.w) * 0.5 * 4096.0 / z;
  float rot = pixel_angle();
  vec3 sum = n;
  for (int i = 0; i < 6; i++) {
    vec2 q = uv + vogel(i, 6, rot) * r;
    vec4 g = gbuf(q);
    if (g.a > 0.17 && abs(view_z(texture(tex_T3, q).r) - z) < 1.5 * 4096.0) {
      vec3 m = normalize((g.rgb * 2.0 - 1.0) * view_to_world);
      sum += dot(m, n) < -0.2 ? -m : m;
    }
  }
  return normalize(sum);
}

// a level pixel's normal without its texture's bumps: the average over the 30 cm around it (4 pixels,
// where that's more) that lie on its own flat face (its plane's normal, by the depth). For the true
// PBR terms: the vertices along a slab's rim lean out over the edge with the faces around the corner,
// so whole faces of it are lit up to 20 degrees off their own plane, and soft_normal's meter reaches
// over to the others
vec3 own_normal(vec3 p, vec3 n, vec3 face) {
  float r = max(0.3 * 4096.0, 8.0 * texel.y / abs(proj.w) * p.z);
  vec3 t = normalize(cross(face, abs(face.x) < 0.7 ? vec3(1.0, 0.0, 0.0) : vec3(0.0, 1.0, 0.0)));
  vec3 b = cross(face, t);
  float rot = pixel_angle();
  vec3 sum = n * 0.4;  // (as much relief on a flat face as against soft_normal)
  for (int i = 0; i < 4; i++) {
    vec2 o = vogel(i, 4, rot) * r;
    vec3 s = p + t * o.x + b * o.y;
    vec2 q = s.xy * proj.zw / max(s.z, 1.0) * 0.5 + 0.5;
    q = (floor(q / texel) + 0.5) * texel;
    vec4 g = gbuf(q);
    vec3 d = view_pos(q, texture(tex_T3, q).r) - p;
    if (g.a > 0.17) {
      vec3 m = normalize((g.rgb * 2.0 - 1.0) * view_to_world);
      sum += (dot(m, n) < 0.0 ? -m : m) * (1.0 - smoothstep(0.04, 0.1, abs(dot(d, face)) / max(length(d), 1.0)));
    }
  }
  return normalize(sum);
}

// the far map: past the near one, the long shadows of the mountains, big rocks and trees (0.6 m
// texels: a 3x3 filter, no penumbra search)
// the near map's depth bias: 7 cm along the light, whatever its span (shadow.near_depth_m)
#define NEAR_BIAS (0.072 / shadow_params.x)

float sun_shadow_far(vec3 w) {
  if (shadow_far_on <= 0.0 || abs(tune_shadow_dbg - 3.0) < 0.5) {
    return 0.0;
  }
  vec3 s = (light_mvp_far * vec4(w, 1.0)).xyz * 0.5 + 0.5;
  if (any(lessThan(s, vec3(0.0))) || any(greaterThan(s, vec3(1.0)))) {
    return 0.0;
  }
  vec2 e = abs(s.xy * 2.0 - 1.0);
  float fade = 1.0 - smoothstep(0.85, 1.0, max(e.x, e.y));
  vec2 t = vec2(1.0 / 4096.0);
  float lit = 0.0;
  // (the bias in meters along the light, about one far texel: the constant it was came to 1.5 m
  // and pulled the rocks' shadows meters off their feet in the low sun)
  float bias = tune_shadow_far_bias_m / max(shadow_far_span, 1.0);
  for (int y = -1; y <= 1; y++) {
    for (int x = -1; x <= 1; x++) {
      lit += texture(tex_T22, vec3(s.xy + vec2(x, y) * t, s.z - bias));
    }
  }
  return (1.0 - lit / 9.0) * fade;
}

// the middle map: from the near one's edge out to ~320 m (31 cm texels: houses, palms and rocks
// keep their shapes there, the far map's 59 cm blurred them to blobs); 16 taps over ~1.5 texels,
// fading into the far map toward its edge
float sun_shadow_mid(vec3 w) {
  if (shadow_mid_on <= 0.0 || abs(tune_shadow_dbg - 5.0) < 0.5) {
    return sun_shadow_far(w);
  }
  vec3 s = (light_mvp_mid * vec4(w, 1.0)).xyz * 0.5 + 0.5;
  if (any(lessThan(s, vec3(0.0))) || any(greaterThan(s, vec3(1.0)))) {
    return sun_shadow_far(w);
  }
  vec2 e = abs(s.xy * 2.0 - 1.0);
  float fade = 1.0 - smoothstep(0.8, 1.0, max(e.x, e.y));
  float far = fade < 1.0 ? sun_shadow_far(w) : 0.0;
  float bias = tune_shadow_mid_bias_m / max(shadow_mid_span, 1.0);
  float rot = pixel_angle();
  float r = 1.5 / 2048.0;
  float lit = 0.0;
  for (int i = 0; i < 16; i++) {
    lit += texture(tex_T26, vec3(s.xy + vogel(i, 16, rot) * r, s.z - bias));
  }
  return mix(far, 1.0 - lit / 16.0, fade);
}

// a cheap look: whether this point stands in the shadow of something (four taps, no penumbra)
float sun_shadow_rough(vec3 w) {
  vec3 s = (light_mvp * vec4(w, 1.0)).xyz * 0.5 + 0.5;
  if (any(lessThan(s, vec3(0.0))) || any(greaterThan(s, vec3(1.0)))) {
    return sun_shadow_mid(w);
  }
  float r = 0.5 / shadow_params.y;
  float lit = texture(tex_T9, vec3(s.xy + vec2(r, r), s.z - NEAR_BIAS)) +
              texture(tex_T9, vec3(s.xy + vec2(-r, r), s.z - NEAR_BIAS)) +
              texture(tex_T9, vec3(s.xy + vec2(r, -r), s.z - NEAR_BIAS)) +
              texture(tex_T9, vec3(s.xy + vec2(-r, -r), s.z - NEAR_BIAS));
  return 1.0 - lit * 0.25;
}

// the same look for the water's body: the light scatters in it, and a wall's shade lies on it with
// an edge meters wide. Four taps on a disc that wide, turned per pixel and frame (the TAA makes
// the ramp). The four fixed taps above drew a canal wall's shadow as a big dark shape with a hard,
// two-step edge across the water (Haven's ctygenb canal at noon, seen from above)
const float k_water_shade_soft_m = 2.5;
const float k_water_bank_m = 1.5;  // deep water takes a low bank's color this near it (m), see there
float sun_shadow_water(vec3 w) {
  float a = pixel_angle();
  vec3 s = (light_mvp * vec4(w, 1.0)).xyz * 0.5 + 0.5;
  if (any(lessThan(s, vec3(0.0))) || any(greaterThan(s, vec3(1.0)))) {
    // (past the near map: the mid map's look from a point on that disc)
    return sun_shadow_mid(w + vec3(cos(a), 0.0, sin(a)) *
                              (k_water_shade_soft_m * 4096.0 * sqrt(fract(a * 3.7))));
  }
  vec2 d = vec2(cos(a), sin(a)) * (k_water_shade_soft_m / shadow_params.y);
  vec2 e = vec2(-d.y, d.x);
  float zr = s.z - NEAR_BIAS;
  return 1.0 - 0.25 * (texture(tex_T9, vec3(s.xy + d, zr)) + texture(tex_T9, vec3(s.xy - d * 0.75, zr)) +
                       texture(tex_T9, vec3(s.xy + e * 0.5, zr)) + texture(tex_T9, vec3(s.xy - e * 0.25, zr)));
}

// the same look for the faces turned from the sun: only the shade of something wide counts. Four
// taps on a ring of k_wide_shade_m around the point, turned per pixel and frame (the TAA makes the
// edge a soft ramp), and all four must be blocked: a character's or a pole's shadow is narrower
// than the ring and drops out. The four fixed taps above drew Jak's shadow as a hard-edged strip
// tens of meters down a slope the low sun doesn't reach at all (tune_shadow_dbg 8: as before)
const float k_wide_shade_m = 0.9;
// the low sun's shade floor: the shade stays at least this share darker than the same ground in the sun
const float k_dusk_floor_depth = 0.3;
float sun_shadow_wide(vec3 w) {
  if (abs(tune_shadow_dbg - 8.0) < 0.5) {
    return sun_shadow_rough(w);
  }
  vec3 s = (light_mvp * vec4(w, 1.0)).xyz * 0.5 + 0.5;
  if (any(lessThan(s, vec3(0.0))) || any(greaterThan(s, vec3(1.0)))) {
    return sun_shadow_mid(w);
  }
  float a = pixel_angle();
  vec2 d = vec2(cos(a), sin(a)) * (k_wide_shade_m / shadow_params.y);
  vec2 e = vec2(-d.y, d.x);
  float zr = s.z - NEAR_BIAS;
  return (1.0 - texture(tex_T9, vec3(s.xy + d, zr))) * (1.0 - texture(tex_T9, vec3(s.xy - d, zr))) *
         (1.0 - texture(tex_T9, vec3(s.xy + e, zr))) * (1.0 - texture(tex_T9, vec3(s.xy - e, zr)));
}

// Water: how the composite will show the scene read at suv, against the game's picture the water's
// reflection samples (tex_T0): in the sun's shade and its corners' occlusion it comes out darker,
// and the mirror image of a shaded wall stood on the water brighter than the wall itself (Haven's
// slums pool 18h: a pale band along the far edge, 1.7x the wall strip it mirrors). The shade as the
// scene's faces turned from the sun take it (the rough look, from a meter toward the sun), by the
// open shade's share; the occlusion from the half-size pass. 1: sky, or no shadow map.
float water_scene_shade(vec2 suv) {
  float sd = textureLod(tex_T3, suv, 0.0).r;
  if (sd <= 1e-7) {
    return 1.0;
  }
  float k = mix(1.0, textureLod(tex_T2, suv, 0.0).r, 0.8);
  if (shadow_strength > 0.0 && sun_dir.w > 0.0) {
    vec3 sp = view_pos(suv, sd);
    vec3 w = view_to_world * (sp + sun_dir.xyz * (4096.0 + sp.z * 0.01)) + cam_pos;
    k *= 1.0 - shadow_strength * k_water_shade * sun_shadow_rough(w);
  }
  return k;
}

float sun_shadow(vec3 w) {
  vec4 l = light_mvp * vec4(w, 1.0);
  vec3 s = l.xyz * 0.5 + 0.5;
  if (any(lessThan(s, vec3(0.0))) || any(greaterThan(s, vec3(1.0))) || abs(tune_shadow_dbg - 4.0) < 0.5) {
    return sun_shadow_mid(w);
  }
  // fade out toward the edge of the map, into the far one
  vec2 e = abs(s.xy * 2.0 - 1.0);
  float fade = 1.0 - smoothstep(0.8, 1.0, max(e.x, e.y));
  float far = fade < 1.0 ? sun_shadow_mid(w) : 0.0;
  if (shadow_params.w > 0.0) {
    // soft shadows (PCSS): how far above this point the things in the way are (the blockers'
    // average depth, 12 taps over 1.5 m) sets how wide the penumbra is: sharp where a wall meets
    // the ground, soft under a high roof
    float rot = pixel_angle();
    float search = 1.5 / shadow_params.y;
    float blockers = 0.0;
    float found = 0.0;
    for (int i = 0; i < 12; i++) {
      float bd = texture(tex_T13, s.xy + vogel(i, 12, rot) * search).r;
      if (bd < s.z - NEAR_BIAS) {
        blockers += bd;
        found += 1.0;
      }
    }
    if (found == 0.0) {
      return far * (1.0 - fade);
    }
    float gap_m = (s.z - blockers / found) * shadow_params.x;
    float penumbra_m = clamp(gap_m * shadow_params.z, 0.05, 1.2);
    float r = penumbra_m / shadow_params.y;
    // a wider filter reaches further over sloped ground: more bias with it
    float bias = NEAR_BIAS + penumbra_m / shadow_params.x * 0.6;
    float lit = 0.0;
    for (int i = 0; i < 16; i++) {
      lit += texture(tex_T9, vec3(s.xy + vogel(i, 16, rot + 1.3) * r, s.z - bias));
    }
    return mix(far, 1.0 - lit / 16.0, fade);
  }
  vec2 t = vec2(1.0 / 4096.0);
  float lit = 0.0;
  for (int y = -1; y <= 2; y++) {
    for (int x = -1; x <= 2; x++) {
      lit += texture(tex_T9, vec3(s.xy + (vec2(x, y) - 0.5) * t, s.z - NEAR_BIAS));
    }
  }
  return mix(far, 1.0 - lit / 16.0, fade);
}

// a character's sun shadow: only casters at least gap_m toward the sun (not its own body); 8 taps
// over 25 cm, a soft edge as it walks into a wall's shade
float chr_sun_shadow(vec3 w, float gap_m) {
  vec3 s = (light_mvp * vec4(w, 1.0)).xyz * 0.5 + 0.5;
  if (any(lessThan(s, vec3(0.0))) || any(greaterThan(s, vec3(1.0)))) {
    return sun_shadow_mid(w);
  }
  float r = 0.25 / shadow_params.y;
  float bias = gap_m / shadow_params.x;
  float rot = pixel_angle();
  float lit = 0.0;
  for (int i = 0; i < 8; i++) {
    lit += texture(tex_T9, vec3(s.xy + vogel(i, 8, rot) * r, s.z - bias));
  }
  return 1.0 - lit / 8.0;
}

// a view direction (view space) in world axes (y up)
vec3 world_dir(vec3 dv) {
  return vec3(dot(right_view, dv), dot(up_view, dv), dot(fwd_view, dv));
}

// how open to the sky straight above world point w (game units) is, n its world normal: 1 open
// (or off the map), 0 under a roof. The four cells around it compared each, then blended (PCF)
uniform float tune_sky_map_slant = 0.35;  // the rain's slant: a cover H over a point shelters it
                                          // only reaching this x H past it every way (0: straight down)
// open (1) or covered (0) at world xz, height y (game units); in low_out the lowest surface over
// it in the four cells around (the ceiling right above, not the roof on top: -1e30 none)
float sky_open_at(vec2 xz, float y, out float low_out) {
  vec2 f = clamp((xz - sky_map.xy) / sky_map.z - 0.5, vec2(0.0), vec2(sky_map.w - 2.0));
  ivec2 i = ivec2(floor(f));
  vec2 fr = f - vec2(i);
  float gap = tune_sky_map_gap * 4096.0, soft = max(tune_sky_map_soft, 0.01) * 4096.0;
  float over = y + gap;
  vec4 c0 = texelFetch(tex_T30, i, 0), c1 = texelFetch(tex_T30, i + ivec2(1, 0), 0);
  vec4 c2 = texelFetch(tex_T30, i + ivec2(0, 1), 0), c3 = texelFetch(tex_T30, i + ivec2(1, 1), 0);
  vec4 top = vec4(c0.x, c1.x, c2.x, c3.x);  // (the first surface from the top: the highest)
  vec4 open = 1.0 - smoothstep(vec4(over), vec4(over + soft), top);
  vec4 big = vec4(1e30);
  vec4 lo = min(min(mix(big, c0, greaterThan(c0, vec4(over))), mix(big, c1, greaterThan(c1, vec4(over)))),
                min(mix(big, c2, greaterThan(c2, vec4(over))), mix(big, c3, greaterThan(c3, vec4(over)))));
  float low = min(min(lo.x, lo.y), min(lo.z, lo.w));
  low_out = low > 1e29 ? -1e30 : low;
  return mix(mix(open.x, open.y, fr.x), mix(open.z, open.w, fr.x), fr.y);
}

float sky_open(vec3 w, vec3 n) {
  if (sky_map.w < 1.0) {
    return 1.0;
  }
  vec3 q = w + n * (tune_sky_map_n * 4096.0);
  vec2 f = (q.xz - sky_map.xy) / sky_map.z - 0.5;
  if (any(lessThan(f, vec2(0.0))) || any(greaterThan(f, vec2(sky_map.w - 2.0)))) {
    return 1.0;
  }
  float low;
  float o = sky_open_at(q.xz, q.y, low);
  // (rain falls slanted: under a high cover the drops still reach a point near its edge. Four taps
  // around it, as far out as the lowest cover over it is high x the slant: open if any sees the sky)
  if (o < 0.99 && tune_sky_map_slant > 0.0) {
    float r = clamp((low - q.y) * tune_sky_map_slant, 0.0, 12.0 * 4096.0);
    float t2;
    o = max(o, sky_open_at(q.xz + vec2(r, 0.0), q.y, t2));
    o = max(o, sky_open_at(q.xz - vec2(r, 0.0), q.y, t2));
    o = max(o, sky_open_at(q.xz + vec2(0.0, r), q.y, t2));
    o = max(o, sky_open_at(q.xz - vec2(0.0, r), q.y, t2));
  }
  // (fades back to open toward the map's edge)
  vec2 e = abs(f / (sky_map.w - 1.0) * 2.0 - 1.0);
  return mix(o, 1.0, smoothstep(0.85, 1.0, max(e.x, e.y)));
}

// how much of the sky's light reaches world point w in the shade (n its world normal), 0..1: the
// sky map straight above it and in two rings around (2.5 and 6 m, one cell each): 1 in a street's
// or a courtyard's shade, falling off toward a wall and under a roof's edge, 0 deep under cover.
// 0.6 with no map or off it
const float sky_fill_none = 0.6;
float sky_fill_at(vec3 w, vec3 n) {
  if (sky_map.w < 1.0) {
    return sky_fill_none;
  }
  vec3 q = w + n * (tune_sky_map_n * 4096.0);
  vec2 f = (q.xz - sky_map.xy) / sky_map.z - 0.5;
  vec2 e = abs(f / (sky_map.w - 1.0) * 2.0 - 1.0);
  float edge = max(e.x, e.y);
  if (edge >= 1.0) {
    return sky_fill_none;
  }
  float low;
  float o = sky_open_at(q.xz, q.y, low);
  float over = q.y + tune_sky_map_gap * 4096.0, soft = max(tune_sky_map_soft, 0.01) * 4096.0;
  ivec2 hi = ivec2(sky_map.w - 1.0);
  float r1 = 0.0, r2 = 0.0;
  for (int i = 0; i < 4; i++) {
    vec2 d = vec2(i < 2 ? 1.0 : 0.0, i < 2 ? 0.0 : 1.0) * ((i & 1) == 0 ? 1.0 : -1.0);
    vec2 dd = vec2(d.x - d.y, d.x + d.y) * 0.7071;  // (the outer ring's taps between the inner's)
    r1 += 1.0 - smoothstep(over, over + soft, texelFetch(tex_T30, clamp(ivec2(floor(f + d * 5.0 + 0.5)), ivec2(0), hi), 0).x);
    r2 += 1.0 - smoothstep(over, over + soft, texelFetch(tex_T30, clamp(ivec2(floor(f + dd * 12.0 + 0.5)), ivec2(0), hi), 0).x);
  }
  float vis = 0.4 * o + 0.0875 * r1 + 0.0625 * r2;
  return mix(vis, sky_fill_none, smoothstep(0.85, 1.0, edge));
}

// Water: how much of what stands at the picture's top row a ray that points above it still
// meets (tr, te: the tangents of the ray's and of the row's elevation): all of it up to 40
// degrees over the row, none from 70, the sky from there. The old sample cut it where the ray
// pointed behind the camera: a hard line across the water seen from above
float water_top_reach(float tr, float te) {
  float c = 1.0 + tr * te;
  return c > 1e-3 ? 1.0 - smoothstep(0.84, 2.75, (tr - te) / c) : 0.0;
}

// Water: how much a reflection that reads the picture at x keeps by the picture's sides, where the
// world's tone takes over. Level water mirrors what stands on its own column of the screen, only a
// little further out the more the camera looks down: where that point is about as near the side as
// the pixel itself, the picture holds it up to the very edge. 8% of the width there, whatever the
// view, was a haze at both sides that ate the mirrored walls as the camera turned. The more the
// reflection ends inside the picture, the wider the fade: no cut to be seen there.
// tune_water_dbg 84: 8% everywhere, as before
float water_side_fade(float x) {
  float e = min(x, 1.0 - x);
  float own = x < 0.5 ? tex_coord.x : 1.0 - tex_coord.x;
  float w = abs(tune_water_dbg - 84.0) < 0.5 ? WATER_EDGE_FADE
                                             : clamp(0.012 + 0.7 * (own - e), 0.012, WATER_EDGE_FADE);
  return smoothstep(0.0, w, e);
}

// Water: our sky's share of what a reflection reads at a sky pixel of the game's picture: as much
// of it as the sky itself shows there (none under a roof, none at night), for the game's own sky has
// other colors: Sandover's bay lay lavender under our orange evening. In Jak II and 3 (water_unify 1)
// a pixel without depth may be a dark backdrop or a void, and is mirrored as it is, but for Jak 3's
// evening: its own sky is dark long before ours, and off Spargus at 19h a near-black sea lay under an
// orange sky. There ours by the hour (dusk), where the game's picture is its sky with nothing over it
// (at: the pixel read; told by the copy of the sky, which only Jak 3 has).
// tune_water_dbg 81: off, 88: Jak 3's evening off, tests
vec3 sky_over(vec2 q);
float water_own_sky(vec2 at) {
  if (clouds.x <= 0.0 || abs(tune_water_dbg - 81.0) < 0.5) {
    return 0.0;
  }
  float own = clamp(clouds.x * (1.0 - clouds.w * (1.0 - sky_day)), 0.0, 1.0) *
              (1.0 - enclosed * tune_sky_enclosed);
  if (water_unify > 0.5) {
    if (dusk <= 0.0 || sky_copy < 0.5 || abs(tune_water_dbg - 88.0) < 0.5) {
      return 0.0;
    }
    vec3 over = abs(sky_over(at));
    own *= dusk * (1.0 - smoothstep(0.02, 0.08, max(over.r, max(over.g, over.b))));
  }
  return own;
}

// the probes at world point w (game units), n its world normal: the 8 around it, trilinear, each
// weighed by being on the surface's side (a probe under the floor or behind the wall sees none of
// the sky and would leak its dark through). Off the grid across: open sky, no bounce
vec4 probe_at(vec3 w, vec3 n) {
  if (probe_grid.w <= 0.0) {
    return vec4(0.0, 0.0, 0.0, 1.0);
  }
  vec3 q = w + n * (tune_probe_n * 4096.0);
  vec3 f = (q - probe_grid.xyz) / probe_grid.w - 0.5;
  const ivec3 dims = ivec3(32, 8, 32);
  // (over or under the grid: its top or bottom layer, not the open sky: the grid is only 16 m
  // high, and a hall's upper walls read as open)
  f.y = clamp(f.y, 0.0, float(dims.y) - 1.0);
  if (any(lessThan(f, vec3(0.0))) || any(greaterThan(f, vec3(dims) - 1.0))) {
    return vec4(0.0, 0.0, 0.0, 1.0);
  }
  ivec3 i0 = min(ivec3(floor(f)), dims - 2);
  vec3 fr = f - vec3(i0);
  vec4 sum = vec4(0.0);
  float wsum = 0.0;
  for (int k = 0; k < 8; k++) {
    ivec3 o = ivec3(k & 1, (k >> 1) & 1, k >> 2);
    ivec3 ci = i0 + o;
    vec3 tw = mix(1.0 - fr, fr, vec3(o));
    vec3 pp = probe_grid.xyz + (vec3(ci) + 0.5) * probe_grid.w;
    float side = smoothstep(-0.1, 0.3, dot(normalize(pp - w), n));
    float wk = tw.x * tw.y * tw.z * (side + 1e-3);
    sum += texelFetch(tex_T32, ivec2(ci.x + ci.y * dims.x, ci.z), 0) * wk;
    wsum += wk;
  }
  vec4 r = sum / max(wsum, 1e-6);
  // (fades back to open toward the grid's edge)
  vec3 e = abs(f / (vec3(dims) - 1.0) * 2.0 - 1.0);
  return mix(r, vec4(0.0, 0.0, 0.0, 1.0), smoothstep(0.8, 1.0, max(e.x, e.z)));
}

// Jak 1's sea at its edge, m: enh_shallows' sea_level, the same numbers (and its noise)
float shore_hash(vec2 p) {
  vec3 q = fract(vec3(p.xyx) * 0.1031);
  q += dot(q, q.yzx + 33.33);
  return fract((q.x + q.y) * q.z);
}

float shore_noise(vec2 p) {
  vec2 i = floor(p), f = fract(p);
  f = f * f * (3.0 - 2.0 * f);
  return mix(mix(shore_hash(i), shore_hash(i + vec2(1, 0)), f.x),
             mix(shore_hash(i + vec2(0, 1)), shore_hash(i + vec2(1, 1)), f.x), f.y);
}

float shore_level(vec2 at, float t) {
  float wave = shore_noise(at * 0.28 + t * 0.05) * 0.55 + shore_noise(at * 0.8 - t * 0.09) * 0.3 +
               shore_noise(at * 2.1 + t * 0.12) * 0.15;
  return 0.13 * ((wave - 0.5) * 2.2 + 0.4 * sin(t * 0.7 + shore_noise(at * 0.12) * 9.0));
}

float hash1(vec2 q) {
  return fract(sin(dot(q, vec2(127.1, 311.7))) * 43758.5453);
}

// a reflected ray through the Hi-Z pyramid (tex_T29, post.hiz): view space p along r, at most
// max_len; it walks the screen a tile at a time, a level up while nothing in the tile reaches it,
// a level down where something might, and stops on a pixel whose surface it passes just behind.
// Surfaces nearer than the water (z0) are what stands before it, never reflected. 1: hit at uv.
float hiz_trace(vec3 p, vec3 r, float z0, float max_len, float jitter, out vec2 uv) {
  uv = vec2(0.0);
  float len = max_len;
  if (r.z < 0.0) {
    len = min(len, (p.z - 0.5 * 4096.0) / -r.z);  // toward the camera: up to half a meter off it
  }
  if (len <= 0.0) {
    return 0.0;
  }
  vec3 e = p + r * len;
  float k0 = 1.0 / p.z, k1 = 1.0 / e.z;  // 1/z goes linearly along the screen
  vec2 s0 = (0.5 * vec2(proj.z * p.x, proj.w * p.y) * k0 + 0.5) * hiz_size;
  vec2 s1 = (0.5 * vec2(proj.z * e.x, proj.w * e.y) * k1 + 0.5) * hiz_size;
  vec2 d = s1 - s0;
  float dl = length(d);
  if (dl < 1.0) {
    return 0.0;
  }
  vec2 inv = 1.0 / vec2(abs(d.x) < 1e-5 ? 1e-5 : d.x, abs(d.y) < 1e-5 ? 1e-5 : d.y);
  vec2 te = (vec2(d.x > 0.0 ? hiz_size.x : 0.0, d.y > 0.0 ? hiz_size.y : 0.0) - s0) * inv;
  float tmax = min(1.0, min(te.x, te.y));  // where it leaves the screen
  ivec2 size0 = ivec2(hiz_size);
  int top = hiz_levels - 1;
  int lvl = min(2, top);
  float t = (1.0 + jitter) / dl;  // (from 1-2 pixels off, a different start each frame: the TAA
                                  // averages the pixel steps away)
  float eps = 0.01 / dl;
  for (int i = 0; i < min(tune_hiz_iters, g_refl_steps); i++) {
    if (t >= tmax) {
      break;
    }
    vec2 s = s0 + d * t;
    int cs = 1 << lvl;
    ivec2 lsize = max(size0 >> lvl, ivec2(1));
    ivec2 c = clamp(ivec2(s) >> lvl, ivec2(0), lsize - 1);
    vec2 lo = vec2(c * cs);
    vec2 hi = vec2((c + 1) * cs);
    if (c.x == lsize.x - 1) {
      hi.x = hiz_size.x;  // (the last tile of a level also holds the odd leftover pixels)
    }
    if (c.y == lsize.y - 1) {
      hi.y = hiz_size.y;
    }
    vec2 tc = (vec2(d.x > 0.0 ? hi.x : lo.x, d.y > 0.0 ? hi.y : lo.y) - s0) * inv;
    float t_exit = min(min(tc.x, tc.y), tmax);
    float zc = texelFetch(tex_T29, c, lvl).r;
    float k_in = mix(k0, k1, t), k_out = mix(k0, k1, t_exit);
    if (1.0 / min(k_in, k_out) < zc) {
      t = t_exit + eps;  // the whole tile lies behind the ray: the next one, bigger
      lvl = min(lvl + 1, top);
      continue;
    }
    if (lvl > 0) {
      if (k_out < k_in && abs(k1 - k0) > 1e-20) {
        // going away: on to where the ray gets as deep as the tile's nearest surface
        t = clamp((1.0 / zc - k0) / (k1 - k0), t, t_exit);
      }
      lvl--;
      continue;
    }
    // a pixel the ray reaches: a hit when it's just behind its surface (not what stands before the
    // water, not a wall far in front of the ray)
    float z_front = 1.0 / max(k_in, k_out);
    if (zc > z0 * 0.97 && z_front - zc < 4096.0 + 0.05 * zc) {
      // (where along the ray it gets as deep as that surface, not the tile's middle: a tile is
      // two pixels of the picture or more, and a mirrored edge came out in hard steps of that size,
      // a pool's far wall in the water. tune_hiz_dbg 5: the middle, as before)
      float t_hit = abs(k1 - k0) > 1e-20 ? clamp((1.0 / zc - k0) / (k1 - k0), t, t_exit) : t;
      uv = abs(tune_hiz_dbg - 5.0) < 0.5 ? (vec2(c) + 0.5) / hiz_size
                                           : clamp(s0 + d * t_hit, lo + 0.02, hi - 0.02) / hiz_size;
      return 1.0;
    }
    t = t_exit + eps;
  }
  return 0.0;
}

float fbm(vec2 q) {
  float sum = 0.0, amp = 0.5;
  mat2 turn = mat2(0.8, -0.6, 0.6, 0.8);
  for (int i = 0; i < 5; i++) {
    sum += amp * gnoise(q);
    q = turn * q * 2.03 + 3.7;
    amp *= 0.5;
  }
  return sum;
}

// 3D value noise on an integer hash (no sin: stays clean kilometers from the origin)
float ihash3(vec3 c) {
  uvec3 v = uvec3(ivec3(c) + ivec3(1 << 20));
  v = v * 1664525u + 1013904223u;
  v.x += v.y * v.z;
  v.y += v.z * v.x;
  v.z += v.x * v.y;
  v ^= v >> 16u;
  v.x += v.y * v.z;
  return float(v.x & 0xffffffu) / 16777215.0;
}

float vnoise3(vec3 x) {
  vec3 i = floor(x);
  vec3 f = fract(x);
  f = f * f * (3.0 - 2.0 * f);
  return mix(mix(mix(ihash3(i), ihash3(i + vec3(1, 0, 0)), f.x),
                 mix(ihash3(i + vec3(0, 1, 0)), ihash3(i + vec3(1, 1, 0)), f.x), f.y),
             mix(mix(ihash3(i + vec3(0, 0, 1)), ihash3(i + vec3(1, 0, 1)), f.x),
                 mix(ihash3(i + vec3(0, 1, 1)), ihash3(i + vec3(1, 1, 1)), f.x), f.y),
             f.z);
}

// the dust and spray puffs along the view ray, up to the scene (m): soft balls that grow, rise (the
// spray falls back) and fade, broken up by noise; dust drifts with the wind. Premultiplied color,
// coverage.
vec4 ride_puffs(vec3 ray_view, float scene_dist, vec3 sand, vec3 spray, vec3 sun_w) {
  vec3 o = cam_pos / 4096.0;
  vec3 d = view_to_world * ray_view;
  vec3 col = vec3(0.0);
  float trans = 1.0;
  for (int i = 0; i < puff_count; i++) {
    float age = puff[i].w;
    float u = age / puff_info[i].w;
    if (u >= 1.0) {
      continue;
    }
    int kind = int(puff_info[i].y + 0.5);
    bool dust = kind != 1;
    float seed = puff_info[i].z;
    vec3 c = puff[i].xyz / 4096.0;
    float r;
    if (kind == 3) {
      // smoke: a column that swells as it climbs and leans with the wind
      r = puff_info[i].x * (0.5 + 1.8 * sqrt(u));
      c.y += r * 0.3 + 1.4 * age;
      c.xz += dust_wind.xy * age * 2.5;
    } else if (kind == 2) {
      // snow kicked up: a quick white burst that settles back down
      r = puff_info[i].x * (0.5 + 1.2 * sqrt(u));
      c.y += r * 0.25 + 0.6 * age - 0.5 * age * age;
      c.xz += dust_wind.xy * age;
    } else if (dust) {
      r = puff_info[i].x * (0.45 + 1.6 * sqrt(u));
      // kicked up off the ground: low at first, its lower half in the sand, rising slowly
      c.y += r * 0.2 + 0.3 * age;
      c.xz += dust_wind.xy * age * 1.5;
    } else {
      r = puff_info[i].x * (0.5 + 1.1 * sqrt(u));
      c.y += r * 0.3 + 3.0 * age - 4.0 * age * age;
    }
    vec3 oc = c - o;
    float tc = dot(oc, d);
    float d2 = dot(oc, oc) - tc * tc;
    if (d2 >= r * r || tc + r < 0.0) {
      continue;
    }
    float half_chord = sqrt(r * r - d2);
    float t0 = max(tc - half_chord, 0.0);
    float t1 = min(tc + half_chord, scene_dist);
    if (t1 <= t0) {
      continue;
    }
    // four samples through it: billows of 3D noise, thinning toward the edge
    float dens = 0.0;
    vec3 lit_dir = vec3(0.0);
    float dt = (t1 - t0) / 4.0;
    for (int k = 0; k < 4; k++) {
      vec3 q = (o + d * (t0 + dt * (float(k) + 0.5)) - c) / r;
      float fall = max(1.0 - dot(q, q), 0.0);
      vec3 nq = q * 1.9 + vec3(seed * 17.0, -age * 0.9, seed * 5.0);
      float n = vnoise3(nq) * 0.6 + vnoise3(nq * 2.3 + 4.0) * 0.4;
      float sd = fall * smoothstep(0.42, 0.72, n + fall * 0.2);
      if (!dust) {
        // drops: a fine grain on top of the mist
        sd = sd * 0.6 + fall * smoothstep(0.6, 0.8, vnoise3(q * 9.0 + vec3(seed * 9.0, age * 6.0, 0.0))) * 0.8;
      }
      dens += sd * dt / r;
      lit_dir += q * sd;
    }
    float lit = 0.75 + 0.25 * dot(normalize(lit_dir + vec3(0.0, 1e-3, 0.0)), sun_w);
    float a;
    vec3 pc;
    if (kind == 3) {
      // (thin and grey: a wisp, not a ball; steamier in the rain)
      a = min(dens * (1.0 - smoothstep(0.15, 1.0, u)) * smoothstep(0.0, 0.15, age) * 0.75, 0.5);
      pc = vec3(luma(sand)) * mix(0.7, 0.95, weather.x) * lit;
      // lit from below by the fires near it (orange, strongest in the column's lower part) and by
      // the game's glows (lamps, eco) around it
      vec3 glow = vec3(0.0);
      for (int k = 0; k < fire_count; k++) {
        vec3 fw = o + view_to_world * (fire_pos[k].xyz / 4096.0);
        float fr = 2.5 + 3.0 * fire_pos[k].w / 4096.0;
        vec3 fd = c - fw;
        glow += vec3(1.0, 0.42, 0.12) * exp(-dot(fd, fd) / (fr * fr)) * (1.2 - 0.6 * u);
      }
      for (int k = 0; k < light_count; k++) {
        vec3 lw = o + view_to_world * (light_pos[k].xyz / 4096.0);
        float lr = max(light_pos[k].w / 4096.0, 0.5);
        vec3 ld = c - lw;
        glow += light_color[k].rgb * light_share[k].x * max(1.0 - dot(ld, ld) / (lr * lr), 0.0) * 0.5;
      }
      pc += vec3(luma(sand)) * glow;
    } else if (kind == 2) {
      a = dens * (1.0 - smoothstep(0.2, 1.0, u)) * smoothstep(0.0, 0.04, age) * 1.4;
      pc = vec3(luma(spray)) * vec3(1.05, 1.1, 1.18) * lit;
    } else if (dust) {
      a = dens * (1.0 - smoothstep(0.3, 1.0, u)) * smoothstep(0.0, 0.06, age) * 1.3;
      pc = sand * lit;
    } else {
      a = dens * (1.0 - smoothstep(0.2, 1.0, u)) * 1.2;
      pc = spray * lit;
    }
    a = clamp(a, 0.0, 0.8);
    col += trans * a * pc;
    trans *= 1.0 - a;
  }
  return vec4(col, 1.0 - trans);
}

// a piece thrown by an explosion, age seconds later: gravity, a little drag, and one bounce on the
// ground (g: its height from the start along up, > 0: none), then it lies there (rest). Analytic, and
// only pieces under the ground look for when they hit it: the sparks' loop runs per pixel
vec3 blast_arc(vec3 bp, vec3 dir, float speed, float age, float g, out vec3 vel, out bool rest) {
  const float fall = 0.5 * 9.8 * 4096.0 * 0.7;
  rest = false;
  vec3 sp = bp + dir * speed * (1.0 - exp(-age * 2.0)) * 0.5 - up_view * (fall * age * age);
  vel = dir * speed * exp(-age * 2.0) - up_view * (2.0 * fall * age);
  if (g > 0.0 || dot(sp - bp, up_view) >= g) {
    return sp;
  }
  float vy = dot(dir, up_view) * speed;
  float t0 = 0.0, t1 = age;
  for (int k = 0; k < 5; k++) {
    float t = 0.5 * (t0 + t1);
    if (vy * (1.0 - exp(-t * 2.0)) * 0.5 - fall * t * t > g) {
      t0 = t;
    } else {
      t1 = t;
    }
  }
  float drag = exp(-t1 * 2.0);
  vec3 hit = bp + dir * speed * (1.0 - drag) * 0.5 - up_view * (fall * t1 * t1);
  vec3 v = dir * speed * drag - up_view * (2.0 * fall * t1);
  float vn = dot(v, up_view);
  // (loses most of its fall and some of its way along the ground)
  vec3 vb = (v - up_view * vn) * 0.6 - up_view * (vn * 0.45);
  float tau = age - t1;
  float second = -vn * 0.45 / fall;  // when it comes down again
  if (tau >= second) {
    rest = true;
    vel = vec3(0.0);
    return hit + (vb - up_view * dot(vb, up_view)) * second;
  }
  vel = vb - up_view * (2.0 * fall * tau);
  return hit + vb * tau - up_view * (fall * tau * tau);
}

// the dark chunks an explosion throws: small tumbling bits of rock and metal, hot at first, hidden
// behind the scene, that bounce once and lie on the ground until the blast's end
void blast_chunks(int i, float z, inout vec3 c) {
  float age = blast_info[i].x;
  vec3 bp = blast_pos[i].xyz;
  if (age > 2.4 || bp.z < 1.0 * 4096.0) {
    return;
  }
  float sc = clamp(blast_pos[i].w / (4.0 * 4096.0), 0.6, 2.5);
  // (far from the pixel on screen: they fly up to ~15 m)
  vec2 cuv = vec2(bp.x * proj.z / bp.z, bp.y * proj.w / bp.z) * 0.5 + 0.5;
  vec2 reach = abs(vec2(proj.z, proj.w)) * 0.5 * (16.0 * sc * 4096.0) / max(bp.z - 15.0 * sc * 4096.0, 2.0 * 4096.0);
  vec2 off = abs(tex_coord - cuv);
  if (off.x > reach.x || off.y > reach.y) {
    return;
  }
  for (int j = 0; j < 12; j++) {
    float s = blast_info[i].y * 9.1 + float(j) * 5.3;
    float h1 = fract(sin(s * 12.9898) * 43758.5453);
    float h2 = fract(sin(s * 78.233) * 43758.5453);
    float h3 = fract(sin(s * 37.719) * 43758.5453);
    float h4 = fract(sin(s * 93.989) * 43758.5453);
    vec3 dw = normalize(vec3(h1 - 0.5, 0.35 + h2 * 0.65, h3 - 0.5));
    vec3 dir = right_view * dw.x + up_view * dw.y + fwd_view * dw.z;
    vec3 vel;
    bool rest;
    vec3 sp = blast_arc(bp, dir, (5.0 + 11.0 * h4) * sc * 4096.0, age, blast_info[i].z, vel, rest);
    if (sp.z < 0.5 * 4096.0 || (z > 0.0 && sp.z > z + 0.1 * 4096.0)) {
      continue;
    }
    vec2 a = vec2(sp.x * proj.z / sp.z, sp.y * proj.w / sp.z) * 0.5 + 0.5;
    vec2 pa = (tex_coord - a) / texel;
    float px = max((0.05 + 0.13 * h1) * sc * 4096.0 * abs(proj.z) * 0.5 / (sp.z * texel.x), 0.8);
    if (dot(pa, pa) > px * px * 4.0) {
      continue;
    }
    // (tumbling until it has settled, about a second in)
    float ang = (h2 - 0.5) * 22.0 * min(age, 1.0) + h3 * 6.283;
    vec2 q = abs(mat2(cos(ang), -sin(ang), sin(ang), cos(ang)) * pa);
    float shape = max(q.x, q.y * (1.4 + h3));
    float cov = (1.0 - smoothstep(px * 0.7, px, shape)) * (1.0 - smoothstep(1.8, 2.4, age)) * blast_sparks;
    vec3 col = vec3(0.05, 0.045, 0.04) + vec3(1.0, 0.3, 0.05) * 1.4 * exp(-age * 3.5);
    c = mix(c, col, clamp(cov, 0.0, 1.0) * min(fx_detail * 2.0, 1.0));
  }
}

// an explosion's layers over the scene along the ray (the flash and the sparks are drawn apart, the
// smoke is puffs): the ring of dust it blows out along the ground, and the fireball, boiling from
// white to orange to soot. Everything scales with the blast's radius. Premultiplied color, coverage.
// part: 0 both, 1 the ring alone, 2 the fireball alone (look.blast_punch draws it past the grade)
vec4 blast_layers(int i, vec3 ray, float scene_dist, vec3 dust, int part) {
  vec3 bp = blast_pos[i].xyz;
  float age = blast_info[i].x;
  float rad = clamp(blast_pos[i].w, 1.5 * 4096.0, 12.0 * 4096.0);
  float seed = blast_info[i].y;
  vec3 col = vec3(0.0);
  float trans = 1.0;
  float upd = dot(ray, up_view);
  // (look.blast_punch: the dust ring, pale sand-lit by day, read as a white haze around a blast; the
  // fireball's core went to white, its soot a big grey veil. Now a darker, thinner, shorter ring, a
  // saturated orange-yellow fireball, thinner soot that clears sooner)
  bool punch = (look_bits() & 4) != 0;
  float ring_end = punch ? 1.4 : 2.3;
  if (punch) {
    dust *= vec3(0.55, 0.5, 0.45);
  }
  if (part != 2 && blast_info[i].z <= 0.0 && age < ring_end && abs(upd) > 0.01) {
    // three sheets one over the other: low and wide, higher and behind it
    float grow = 1.0 - exp(-age * 3.0);
    float ring = rad * (0.35 + 1.9 * grow);
    float fade = smoothstep(0.0, 0.08, age) * (1.0 - smoothstep(punch ? 0.4 : 0.9, ring_end, age)) *
                 (punch ? 0.6 : 1.0);
    for (int k = 0; k < 3; k++) {
      float t = (dot(bp, up_view) + blast_info[i].z + float(k) * 0.14 * rad + 0.1 * 4096.0) / upd;
      if (t <= 0.0 || t > scene_dist) {
        continue;
      }
      vec3 hp = ray * t - bp;
      float rr = length(hp - up_view * dot(hp, up_view));
      float band = (rr - ring * (1.0 - 0.13 * float(k))) / (rad * (0.28 + 0.35 * grow) * (1.0 - 0.2 * float(k)));
      if (abs(band) > 1.6) {
        continue;
      }
      float b = exp(-band * band * 2.5);
      vec3 nq = (view_to_world * hp) / (0.33 * rad) + vec3(seed * 7.0, float(k) * 5.0 - age * 0.6, seed);
      b *= smoothstep(0.25, 0.7, vnoise3(nq) + b * 0.15);
      float a = b * fade * clamp((scene_dist - t) / (0.5 * 4096.0), 0.0, 1.0) * (0.55 - 0.12 * float(k));
      col += trans * a * dust;
      trans *= 1.0 - a;
    }
  }
  if (part != 1 && age < 0.75) {
    float u = age / 0.75;
    float r = rad * (0.25 + 0.75 * (1.0 - exp(-age * 9.0))) * (punch ? 0.8 : 1.0);
    // (punch: the ball stands on the ground, not half in it, and is as thick as the ball itself, not
    // as the piece of the ray over the ground: seen from above its middle was a thin slice, a hollow
    // ring with the sand showing through. It fades where it meets the ground instead)
    vec3 fb = punch ? bp + up_view * (0.4 * r) : bp;
    float tc = dot(fb, ray);
    float h2 = dot(fb, fb) - tc * tc;
    if (h2 < r * r && tc + r > 0.0) {
      float half_chord = sqrt(r * r - h2);
      float t0 = max(tc - half_chord, 0.0);
      float t1 = min(tc + half_chord, scene_dist);
      if (t1 > t0) {
        vec3 q = view_to_world * (ray * (punch ? tc : 0.5 * (t0 + t1)) - fb) / r;
        if (punch) {
          // (a vehicle's 10 m ball had a grenade's few folds, blown up: finer ones as it grows)
          q *= clamp(rad / (4.0 * 4096.0), 1.0, 2.5);
        }
        float n = vnoise3(q * 2.6 + vec3(seed * 3.0, -age * 3.0, seed)) * 0.6 +
                  vnoise3(q * 6.0 + vec3(-seed, -age * 5.0, seed * 2.0)) * 0.4;
        float thick = punch ? half_chord / r : (t1 - t0) / (2.0 * r);
        float body = smoothstep(0.35, 0.75, n + thick * 0.75 - u * 0.35) * (1.0 - smoothstep(0.6, 1.0, u));
        if (punch) {
          // (its rim by the boil, lumps in and out of the ball's outline: not a clean disc)
          body = smoothstep(0.45, 0.8, n * 0.9 + thick * 0.9 - u * 0.35) * (1.0 - smoothstep(0.6, 1.0, u)) *
                 clamp((scene_dist - t0) / (0.25 * r), 0.0, 1.0);
        }
        float temp = thick * 0.8 + n * 0.6 - u * 1.25;
        // (look.blast_day: by day the fireball over noon sand was half see-through and 2.2x bright: the
        // sand under it plus its light clipped to one white blot, no fire in it. By day it hides more of
        // what's behind, its core stays orange-yellow and its light within the highlights' room, the soot
        // darker: it reads by color and by its dark smoke, not by brightness)
        float bday = (look_bits() & 2) != 0 ? clamp(sky_sun.w * 2.5, 0.0, 1.0) * (1.0 - clouds.w) : 0.0;
        vec3 fire_c = mix(vec3(0.6, 0.08, 0.01), vec3(1.0, 0.45, 0.08), smoothstep(0.0, 0.4, temp));
        // (punch: at 1.6x the shoulder took a 0.72 green core to lemon yellow by night; orange holds)
        vec3 core = punch ? vec3(1.0, 0.6, 0.18) : vec3(1.0, 0.9, 0.55);
        fire_c = mix(fire_c, mix(core, vec3(1.0, 0.7, 0.3), bday), smoothstep(0.45, 0.85, temp));
        float soot = body * (1.0 - smoothstep(-0.1, 0.25, temp)) *
                     (punch ? mix(0.15, 0.55, smoothstep(0.1, 0.7, u)) * (1.0 - smoothstep(0.7, 1.0, u))
                            : mix(0.2, 0.85, smoothstep(0.1, 0.8, u)));
        soot = min(soot * (1.0 + 0.4 * bday), 1.0);
        float glow = punch ? mix(1.6 - 1.1 * u, 1.15 - 0.6 * u, bday) : mix(2.2 - 1.6 * u, 1.15 - 0.6 * u, bday);
        vec3 soot_c = punch ? vec3(0.02, 0.017, 0.015) : vec3(0.035, 0.03, 0.028);
        float cover = body * mix(punch ? 0.75 : 0.5, 0.85, bday);
        if (punch) {
          // (an orange core at the sunlit sand's own level was the sand's color: the ball read as a
          // hollow red ring, see-through. A solid ball: yellow-hot at first, then a deep orange with
          // darker red folds, brighter than the sand around it at first and more saturated after, its
          // rim red, never white)
          float fold = smoothstep(0.2, 0.8, vnoise3(q * 3.1 + vec3(seed * 5.0, -age * 3.0, -seed)) * 0.65 +
                                            vnoise3(q * 7.0 + vec3(seed, -age * 5.0, seed * 3.0)) * 0.35);
          vec3 hot = mix(vec3(1.0, 0.78, 0.3), vec3(1.0, 0.5, 0.1), smoothstep(0.1, 0.55, u));
          fire_c = mix(vec3(0.5, 0.05, 0.01), vec3(1.0, 0.33, 0.04), smoothstep(-0.1, 0.35, temp));
          fire_c = mix(fire_c, hot, smoothstep(0.4, 0.85, temp));
          fire_c *= mix(0.6, 1.0, max(fold, smoothstep(0.7, 1.1, temp))) * (0.88 + 0.22 * clamp(q.y, -1.0, 1.0));
          glow = mix(1.6 - 1.1 * u, 1.9 - 1.2 * u, bday);
          cover = body * mix(0.9, 0.97, bday);
        }
        col = col * (1.0 - soot) + soot_c * soot + fire_c * body * glow;
        trans *= 1.0 - max(soot, cover);
      }
    }
  }
  float k = fx_detail * blast_strength;
  return vec4(col * k, 1.0 - mix(1.0, trans, min(k, 1.0)));
}

// the sandstorm's air at a world point (m): rolling clouds of sand stretched along the wind and
// carried by it (the game storm's own wind), thicker near the ground, with fine streamers blowing
// low over it close by. Roughly 1 on average.
float dust_density(vec3 w, float near, float ground) {
  vec2 dir = dust_wind.xy;
  vec2 q = w.xz - dust_wind.zw;
  // along the wind, up, across it; the clouds boil slowly as they go
  vec3 s = vec3(dot(q, dir), w.y + clouds.z * 0.35, dot(q, vec2(-dir.y, dir.x)));
  float big = vnoise3(s * vec3(1.0 / 26.0, 1.0 / 9.0, 1.0 / 11.0));
  float mid = vnoise3(s * vec3(1.0 / 8.0, 1.0 / 3.5, 1.0 / 3.5) + vec3(17.0, 3.0, 5.0));
  float n = big * 0.65 + mid * 0.35;
  float dens = 0.2 + 1.6 * smoothstep(0.32, 0.8, n);
  // low streamers: the sand that skims the ground, fast, near the camera only
  if (near > 0.0) {
    vec3 sf = vec3(dot(q, dir) * 2.0, w.y, dot(q, vec2(-dir.y, dir.x)));
    float fine = vnoise3(sf * vec3(1.0 / 3.0, 1.0 / 0.5, 1.0 / 0.4) + vec3(3.0, 0.0, 9.0));
    dens += near * 0.9 * smoothstep(0.55, 0.9, fine);
  }
  // thicker toward the ground (taken as a little under the camera, or the ray's end when lower:
  // flying over the desert the ground is far under the camera), thin high up
  float h = w.y - ground;
  return dens * mix(1.0, 0.35, smoothstep(0.0, 40.0, h)) * mix(1.0, 0.12, smoothstep(40.0, 160.0, h));
}

// how much of the dust hides the scene along a view ray (view space, unit) up to dist (m), marched
// through the volume close up (where its shapes show) and in one step past that
float dust_cover(vec3 ray_view, float dist, float amount, float jitter, bool surface) {
  vec3 wd = world_dir(ray_view);
  vec3 o = cam_pos / 4096.0;
  float k = 0.006 * amount + 0.03 * amount * amount * amount;  // extinction per meter
  float march = min(dist, 160.0);
  // (the ground: a little under the camera, or where the ray ends when that is lower. In the Hellcat
  // 100+ m up, "3 m under the camera" filled the whole way down with the storm's thickest air and
  // the desert went one beige veil, the rocks chalk white; tune_haze_layer 0: as before)
  float ground = cam_pos.y / 4096.0 - 3.0;
  float end_h = 0.0;
  if (tune_haze_layer > 0.5 && (tune_haze_layer < 1.5 || gl_FragCoord.x > 0.5 / texel.x)) {
    ground = surface ? min(ground, o.y + wd.y * dist) : ground;
    end_h = surface ? max(o.y - ground, 0.0) : 0.0;
  }
  float tau = 0.0;
  float prev = 0.0;
  const int N = 12;
  for (int i = 0; i < N; i++) {
    // more steps near the camera
    float u = (float(i) + jitter) / float(N);
    float t = march * u * u;
    float near = 1.0 - smoothstep(4.0, 14.0, t);
    tau += dust_density(o + wd * t, near, ground) * (t - prev) * k;
    prev = t;
  }
  tau += dust_density(o + wd * march, 0.0, ground) * (march - prev) * k;
  // the rest of the way, at the average (of the part of it inside the thick low layer)
  tau += max(dist - march, 0.0) * k * 0.8 * 60.0 / max(end_h, 60.0);
  return 1.0 - exp(-tau);
}

// low fog lying on the ground (thickest a couple of meters under the camera, thinning upward):
// the height fog integral along the ray to dist (m)
float ground_fog(vec3 ray_view, float dist, float amount) {
  vec3 wd = world_dir(ray_view);
  const float H = 7.0;
  float base = exp(-2.0 / H);  // the density at the camera, which is ~2 m over the ground
  float dy = wd.y;
  float path = abs(dy) < 1e-3 ? dist : H / dy * (1.0 - exp(-dy * dist / H));
  // (never denser than at the ground, tune_fog_floor_m under the camera: looking down from a dock
  // ~15 m over the sea the density grew exp(15/7) ~ 8x and 300 m of harbour went one opaque milky
  // slab, hard-edged at the far wall that rises out of it)
  if (tune_fog_floor_m > 0.0 && dy < -1e-3) {
    float tc = tune_fog_floor_m / -dy;
    if (dist > tc) {
      path = H / dy * (1.0 - exp(-dy * tc / H)) + (dist - tc) * exp(tune_fog_floor_m / H);
    }
  }
  return min(1.0 - exp(-0.035 * amount * base * max(path, 0.0)), tune_fog_max);
}

// lightning, far out in the sky: a jagged channel from the clouds down to the horizon at the
// bolt's azimuth. The leader steps down from the top in under a tenth of a second (its tip
// brightest), then the return stroke lights the whole channel and its branches, it strikes again
// twice and fades. Returns the light (unitless, ~1 at the core).
float bolt_jag(float u, float seed) {
  // the channel's sideways offset (rad) at u (0 at the clouds, 1 at the horizon)
  return (gnoise(vec2(u * 5.0, seed)) * 0.07 + gnoise(vec2(u * 22.0, seed + 5.0)) * 0.022 +
          gnoise(vec2(u * 70.0, seed + 11.0)) * 0.006) * (0.4 + u);
}

// (az: its azimuth, seed: its shape, a: its age, s)
float lightning_bolt(vec3 ray_view, float px, float az, float seed, float a) {
  // the cloud base where it comes out (sine of the elevation): lower for a farther bolt
  // (a strike: from the cloud base above it down to its foot on the ground; the nearer, the bigger
  // it all is on screen: s scales the channel's sideways angles)
  bool ground = strike.w > 0.0;
  float top = ground ? strike.y : 0.14 + 0.16 * fract(seed * 0.37);
  float bottom = ground ? strike.x : 0.0;
  float s = ground ? clamp(200.0 * 4096.0 / strike.z, 0.5, 10.0) : 1.0;
  if (bolt.w <= 0.0 || a < 0.0 || a > 0.42) {
    return 0.0;
  }
  vec3 wd = world_dir(ray_view);
  float el = wd.y;
  if (el < bottom - 0.01 || el > top) {
    return 0.0;
  }
  float da = (mod(atan(wd.x, wd.z) - az + 3.14159, 6.28318) - 3.14159) / s;
  if (abs(da) > 0.5) {
    return 0.0;
  }
  float u = (top - el) / max(top - bottom, 1e-4);
  // the leader's tip
  float lead = clamp(a / 0.09, 0.0, 1.0);
  if (u > lead) {
    return 0.0;
  }
  float w = max(px * 1.3 / s, 0.0012);
  float x = da - bolt_jag(u, seed);
  float core = exp(-x * x / (w * w));
  float glow = exp(-x * x / 0.0012) * 0.3 + exp(-x * x / 0.015) * 0.08;
  // branches off the channel, reaching sideways and down
  for (int k = 0; k < 3; k++) {
    float b0 = 0.18 + 0.22 * float(k) + 0.08 * fract(seed * (1.3 + float(k)));
    float len = 0.2 + 0.1 * fract(seed * 3.7 + float(k));
    float bu = (u - b0) / len;
    if (bu > 0.0 && bu < 1.0) {
      float side = fract(seed * 7.1 + float(k) * 0.37) > 0.5 ? 1.0 : -1.0;
      float bx = da - bolt_jag(b0, seed) - side * bu * len * 0.45 -
                 gnoise(vec2(u * 40.0, seed + 20.0 + float(k))) * 0.012;
      float fade = 1.0 - bu;
      core += exp(-bx * bx / (w * w * 0.6)) * 0.6 * fade;
      glow += exp(-bx * bx / 0.0006) * 0.12 * fade;
    }
  }
  // over time: the dim leader with a bright tip, the return stroke, two restrikes, fading
  float bright;
  if (a < 0.09) {
    bright = 0.3 + 2.0 * exp(-sq((u - lead) / 0.03));
  } else {
    float t = a - 0.09;
    bright = 1.6 * exp(-t * 25.0) + 1.1 * exp(-sq((t - 0.08) * 60.0)) +
             0.7 * exp(-sq((t - 0.18) * 60.0));
    bright *= 1.0 - smoothstep(0.25, 0.33, t);
  }
  // out of the clouds at the top
  float in_cloud = smoothstep(0.0, 0.06, u);
  return (core + glow) * bright * in_cloud * bolt.w;
}

// the sky's lightning: often one bolt, sometimes two or three close together in the same flash,
// each a little after the last (a strike to the ground: just its own)
float sky_lightning(vec3 ray_view, float px) {
  float l = lightning_bolt(ray_view, px, bolt.x, bolt.y, bolt.z);
  if (strike.w > 0.0) {
    return l;
  }
  int extra = (fract(bolt.y * 5.3) > 0.5 ? 1 : 0) + (fract(bolt.y * 9.1) > 0.75 ? 1 : 0);
  for (int i = 1; i <= extra; i++) {
    float fi = float(i);
    float off = (0.12 + 0.35 * fract(bolt.y * (2.3 + fi))) * (fract(bolt.y * 4.7 * fi) > 0.5 ? 1.0 : -1.0);
    float delay = 0.04 + 0.1 * fract(bolt.y * (6.1 + fi));
    l += 0.8 * lightning_bolt(ray_view, px, bolt.x + off, bolt.y + 13.7 * fi, bolt.z - delay);
  }
  return l;
}

// the rainbow opposite the sun after the rain: the primary bow at 42 degrees, red outside, and a
// faint secondary one at 51 with its colors the other way round
vec3 rainbow(vec3 ray_view) {
  float a = acos(clamp(dot(ray_view, -sky_sun.xyz), -1.0, 1.0)) * 57.2958;
  vec3 col = vec3(0.0);
  for (int i = 0; i < 2; i++) {
    float center = i == 0 ? 41.5 : 51.0;
    float width = i == 0 ? 3.2 : 5.0;
    float t = (a - center) / width + 0.5;  // 0 violet .. 1 red (the other way for the secondary)
    if (t > 0.0 && t < 1.0) {
      float tt = i == 0 ? t : 1.0 - t;
      float hue = (1.0 - tt) * 0.78;
      vec3 rgb = clamp(abs(fract(hue + vec3(0.0, 2.0 / 3.0, 1.0 / 3.0)) * 6.0 - 3.0) - 1.0, 0.0, 1.0);
      col += rgb * smoothstep(0.0, 0.25, t) * smoothstep(1.0, 0.75, t) * (i == 0 ? 1.0 : 0.35);
    }
  }
  return col;
}

// the night sky over the game's: stars in two layers (cells on a cube of directions; twinkling,
// bluish to warm), a faint milky way, the moon's disk and halo; hidden where the game's sky is
// bright (its clouds), by the weather and by a city's glow
vec3 night_sky(vec3 dv, vec3 base, float px) {
  vec3 wd = world_dir(dv);
  float up = wd.y;
  vec3 add = vec3(0.0);
  float clear = (1.0 - smoothstep(0.1, 0.28, luma(base))) *
                (1.0 - clamp((clouds.y - 0.45) * 1.8, 0.0, 1.0)) * (1.0 - min(weather.x, 1.0)) *
                (1.0 - min(weather.y * 1.5, 1.0)) * (1.0 - min(weather2.y, 1.0)) * smoothstep(0.0, 0.15, up);
  if (clear > 0.0) {
    vec3 a = abs(wd);
    vec2 f;
    float face;
    if (a.x > a.y && a.x > a.z) {
      f = wd.yz / a.x;
      face = wd.x > 0.0 ? 0.0 : 1.0;
    } else if (a.y > a.z) {
      f = wd.xz / a.y;
      face = wd.y > 0.0 ? 2.0 : 3.0;
    } else {
      f = wd.xy / a.z;
      face = wd.z > 0.0 ? 4.0 : 5.0;
    }
    // the milky way: a band across the sky, mottled
    vec3 band_n = normalize(vec3(0.35, 0.45, 0.82));
    float bd = dot(wd, band_n);
    float band = exp(-bd * bd / 0.035) * (0.4 + 0.9 * vnoise3(wd * 7.0) * vnoise3(wd * 19.0 + 3.0));
    float city_dim = 1.0 - 0.75 * city_glow;
    add += vec3(0.55, 0.6, 0.78) * band * 0.045 * city_dim * sky_kind.x * sky_kind.x;
    for (int layer = 0; layer < 2; layer++) {
      float cells = layer == 0 ? 70.0 : 220.0;
      vec2 g = (f * 0.5 + 0.5) * cells;
      vec2 cid = floor(g);
      vec3 key = vec3(cid, face + 7.0 * float(layer));
      float h = ihash3(key);
      // (more of the faint ones along the milky way)
      float thr = layer == 0 ? 0.9 : 0.78 - 0.25 * band;
      // (a hazy or moonlit night shows only some of them: the brightest stay)
      if (h > thr && h > mix(1.0, thr, sky_kind.x)) {
        vec2 sp = vec2(ihash3(key + 11.0), ihash3(key + 23.0)) * 0.7 + 0.15;
        float ang = length(g - cid - sp) / cells * 1.5708;
        float size = px * (layer == 0 ? 1.1 : 0.75);
        float shape = exp(-ang * ang / (size * size));
        float b = (h - thr) / (1.0 - thr);
        b = layer == 0 ? 0.25 + 2.2 * b * b * b : 0.15 + 0.5 * b;
        float tw = 0.7 + 0.3 * sin(clouds.z * (2.0 + 5.0 * ihash3(key + 5.0)) + h * 60.0);
        vec3 tint = mix(vec3(0.72, 0.82, 1.0), vec3(1.0, 0.86, 0.66), ihash3(key + 31.0));
        add += tint * shape * b * tw * (layer == 0 ? 1.0 : city_dim);
      }
    }
    // a shooting star now and then (about one every 15 s, two in three slots empty): a thin streak
    // that crosses a bit of the sky in half a second, brightest at its head
    float slot = floor(clouds.z / 6.0);
    float since = clouds.z - slot * 6.0 - 6.0 * ihash3(vec3(slot, 3.0, 9.0)) * 0.8;
    if (ihash3(vec3(slot, 1.0, 5.0)) > 0.62 && since > 0.0 && since < 0.55) {
      float az = 6.2832 * ihash3(vec3(slot, 2.0, 7.0));
      float el = 0.45 + 0.6 * ihash3(vec3(slot, 4.0, 1.0));
      vec3 from = vec3(cos(az) * cos(el), sin(el), sin(az) * cos(el));
      vec3 across = normalize(cross(from, vec3(0.0, 1.0, 0.0)) + vec3(0.0, -0.35, 0.0));
      float prog = since / 0.55;
      vec3 head = normalize(from + across * 0.3 * prog);
      vec3 tail = normalize(from + across * 0.3 * max(prog - 0.35, 0.0));
      vec3 seg = head - tail;
      float k = clamp(dot(wd - tail, seg) / max(dot(seg, seg), 1e-6), 0.0, 1.0);
      float d = length(wd - (tail + seg * k));
      float w = px * 0.9;
      add += vec3(0.85, 0.9, 1.0) * exp(-d * d / (w * w)) * k * k * 1.6 * sin(3.1416 * prog) * city_dim;
    }
    add *= clear;
  }
  // the moon (the night's light comes from it): a pale disk, darker seas, a soft halo
  float md = dot(dv, sky_sun.xyz);
  // (the halo over all of the sky it reaches, fading out by itself: it was cut at md 0.9, where it
  // still had 0.28 of its wide part, a huge hard-edged disc across the sky)
  if (md > 0.0 && sky_sun.w > 0.0) {
    float mclear = (1.0 - clamp((clouds.y - 0.6) * 2.0, 0.0, 1.0)) * (1.0 - min(weather.x + weather.y, 1.0));
    float full = step(0.99, sky_kind.y) * (1.0 - sky_kind.z);
    float halo = (pow(md, 60.0) * 0.25 + pow(md, 12.0) * 0.06) * (1.0 + 0.8 * full) * (1.0 - 0.6 * sky_kind.z);
    if (md > 0.99) {
      float rr = 0.054;  // (4x the real moon: a big storybook moon)
      float off = sqrt(max(2.0 * (1.0 - md), 0.0));
      float disk = 1.0 - smoothstep(rr - px, rr + px, off);
      vec3 side = normalize(cross(sky_sun.xyz, vec3(0.0, 1.0, 0.0)) + 1e-4);
      vec3 upv = cross(side, sky_sun.xyz);
      vec2 mq = vec2(dot(dv, side), dot(dv, upv)) / rr;
      float seas = smoothstep(0.45, 0.7, vnoise3(vec3(mq * 2.2, 1.7)) * 0.7 + vnoise3(vec3(mq * 5.0, 4.1)) * 0.3);
      float limb = sqrt(max(1.0 - dot(mq, mq), 0.0));
      vec3 moon = vec3(0.98, 0.96, 0.88) * (1.0 - 0.3 * seas) * (0.75 + 0.25 * limb) * 1.25;
      // its phase: lit right of the terminator (an ellipse across the disk), the rest by earthshine
      float term = (1.0 - 2.0 * sky_kind.y) * sqrt(max(1.0 - mq.y * mq.y, 0.0));
      moon *= mix(0.04, 1.0, smoothstep(term - 0.08, term + 0.08, -mq.x));
      // a full moon: brighter and a wider halo; the eclipse: Earth's shadow, a dim copper red
      moon *= 1.0 + 0.25 * full;
      vec3 blood = vec3(0.62, 0.17, 0.07) * (0.55 + 0.45 * limb) * (1.0 - 0.35 * seas) *
                   (0.7 + 0.3 * smoothstep(-1.0, 1.0, mq.x + mq.y));
      moon = mix(moon, blood, sky_kind.z);
      add = mix(add, moon, disk * mclear * smoothstep(0.0, 0.05, up));
    }
    add += mix(vec3(0.6, 0.68, 0.85), vec3(0.7, 0.25, 0.15), sky_kind.z) * halo * (0.4 + 0.6 * mclear);
  }
  // a city's lights on the low sky
  add += vec3(1.0, 0.55, 0.25) * city_glow * 0.06 * (1.0 - smoothstep(-0.05, 0.4, up));
  return add * clouds.w;
}

// (tune_phys_sky: the sun's color from the air its light crosses, not a hand-picked ramp per area)
// what reaches the ground of the sun's light at height h (sine), relative to the sun overhead (so
// noon is white: the eye adapts): Rayleigh (lambda^-4) plus aerosols (Angstrom, lambda^-1.3) at
// 680/550/440 nm, over the air mass (Kasten-Young). The aerosols are the area's own haze (the
// desert's dust: sun_haze) and the red sunset's thick sky (sky_kind.w)
float air_mass(float h) {
  float e = clamp(h, -0.02, 1.0);
  float deg = degrees(asin(e));
  return min(1.0 / (max(e, 0.0) + 0.50572 * pow(max(deg + 6.07995, 0.5), -1.6364)), 38.0);
}
// the zenith optical depths at 680/550/440 nm: Rayleigh, and the aerosols (Angstrom lambda^-1.3)
float phys_beta() {
  // (the desert's full haze as 0.12: at 0.26 the 18h sun went blood red, the golden look gone)
  return (0.04 + 0.08 * sun_haze + 0.25 * sky_kind.w) * tune_phys_turb;
}
const vec3 kTauRay = vec3(0.042, 0.100, 0.249);
const vec3 kTauAer = vec3(1.65, 2.18, 2.91);
vec3 sun_transmit(float h) {
  vec3 tau = kTauRay + phys_beta() * kTauAer;
  return exp(-tau * (air_mass(h) - 1.0));
}

// (tune_phys_dome: the sky's own color by the same air) single scattering over a flat layer of air
// (Rayleigh and aerosols sharing one height): at optical depth t the sun's light has crossed t m_s of
// it, the scattered part another (tau - t) m_v to the eye, so per channel
//   L = sum(tau_i P_i) / tau * m_v (e^(-tau m_s) - e^(-tau m_v)) / (m_v - m_s)
// with Rayleigh's phase (1 + cos^2) and the aerosols' forward lobe (Henyey-Greenstein, g 0.7), white
// balanced on the sun overhead like sun_transmit. Only its hue is used: the brightness stays ours
vec3 phys_sky_hue(float up, float cs) {
  float b = phys_beta();
  vec3 tr = kTauRay, ta = b * kTauAer, tau = tr + ta;
  // (the view's air mass capped at 10: the flat layer's 38 at the horizon, without the many
  // scatterings that whiten it, made the whole low sky deep red at sunset, even away from the sun)
  float mv = min(air_mass(max(up, 0.0)), 10.0);
  float ms = air_mass(sky_sun.w);
  float pr = 0.75 * (1.0 + cs * cs);
  float g = 0.7;
  float pa = (1.0 - g * g) / pow(max(1.0 + g * g - 2.0 * g * cs, 1e-4), 1.5) * 0.25;
  vec3 dm = vec3(mv - ms);
  vec3 ex = abs(mv - ms) < 1e-3 ? tau * exp(-tau * mv)
                                 : (exp(-tau * ms) - exp(-tau * mv)) / dm;
  // (ozone, Chappuis band, 300 DU: absorbs the green along both paths. Without it the morning's low sky
  // went olive-green; with it the twilight's pink and violet overhead and opposite the sun)
  vec3 oz = vec3(0.004, 0.027, 0.001) * tune_phys_ozone;
  vec3 l = (tr * pr + ta * pa) / tau * mv * max(ex, 0.0) * exp(tau - oz * (ms + mv - 1.0));
  return min(l / max(luma(l), 1e-6), vec3(2.5));
}

// the sun's color by its height, the moon's at night
vec3 sun_color() {
  vec3 col = mix(vec3(1.0, 0.5, 0.28), vec3(1.0, 0.96, 0.9), smoothstep(0.05, 0.35, sky_sun.w));
  // the red sunset: the low sun through a thick sky, deep orange-red and strong
  col = mix(col, vec3(1.25, 0.36, 0.1), sky_kind.w * (1.0 - smoothstep(0.1, 0.45, sky_sun.w)));
  if (tune_phys_sky > 0.0) {
    // (only its hue: as bright as the ramp's, the picture's light stays where it was)
    vec3 t = sun_transmit(sky_sun.w);
    vec3 ph = min(t / max(luma(t), 1e-5), vec3(2.2)) * luma(col);
    col = mix(col, ph, min(tune_phys_sky, 1.0));
  }
  return mix(col, vec3(0.13, 0.15, 0.22), clouds.w);
}

// the desert's bright hours (0..1): noon in a hazy area, none of the late afternoon's amber
float desert_noon() {
  return clamp(noon * (1.0 - golden * 2.0), 0.0, 1.0) * min(sun_haze * 1.25, 1.0) * (1.0 - day_look);
}

// our sky by day: the horizon in the fog's color (so the distance melts into it), deepening to blue
// overhead, a glow and a disk for the sun; greyer the more overcast. Sunny: a deep summer blue.
vec3 sky_color(vec3 dv) {
  vec3 wd = world_dir(dv);
  float up = max(wd.y, 0.0);
  vec3 zen = mix(vec3(0.2, 0.4, 0.78), vec3(0.08, 0.32, 0.9), sunny);
  vec3 hor = mix(fog_color * 1.05, vec3(0.6, 0.8, 0.97), sunny * 0.8);
  {
    float nd = desert_noon();
    zen = mix(zen, vec3(0.13, 0.36, 0.82), nd * 0.6);
    hor = mix(hor, vec3(0.8, 0.85, 0.9), nd * 0.75);
  }
  vec3 col = mix(hor, zen, pow(smoothstep(0.0, 0.75, up), 0.7));
  // overcast: one grey
  float over = clamp((clouds.y - 0.5) * 2.0, 0.0, 1.0);
  col = mix(col, vec3(luma(hor)) * vec3(0.9, 0.94, 1.0) * (1.0 - 0.35 * weather2.x), over);
  float sd = max(dot(dv, sky_sun.xyz), 0.0);
  vec3 sc = sun_color();
  // sunsets: a warm band along the horizon, wider and brighter toward the sun; the red one burns
  // orange-red low down under a mauve sky (the sun's half of the sky the most)
  {
    float low = 1.0 - smoothstep(0.1, 0.45, sky_sun.w);
    float toward = 0.5 + 0.5 * dot(normalize(vec2(wd.x, wd.z) + 1e-4),
                                   normalize(world_dir(sky_sun.xyz).xz + 1e-4));
    float band = exp(-up * (6.0 - 3.0 * toward)) * (0.35 + 0.65 * toward * toward);
    vec3 warm = mix(vec3(1.0, 0.62, 0.32), vec3(1.0, 0.3, 0.1), sky_kind.w);
    vec3 above = mix(col, vec3(0.42, 0.24, 0.36), 0.75 * sky_kind.w * (1.0 - band));
    col = mix(col, above, low);
    col = mix(col, warm * (0.8 + 0.5 * sky_kind.w), band * low * (0.35 + 0.55 * sky_kind.w) * (1.0 - over * 0.6));
  }
  // the desert's late afternoon: a pale lilac sky over a dusky amber horizon, and a strong glow
  // low under the sun (full from half the area's golden look: a softer ground keeps the sky)
  if (golden > 0.0) {
    float gs = min(golden * 2.0, 1.0);
    vec3 lilac = mix(vec3(0.76, 0.5, 0.3), vec3(0.6, 0.58, 0.74), smoothstep(0.02, 0.28, up));
    col = mix(col, lilac, gs * 0.8 * (1.0 - over));
    col *= 1.0 - 0.25 * gs * (1.0 - over);
    // (the glow low on the horizon under the sun, wherever it stands: the light across the valley)
    vec2 sh = normalize(world_dir(sky_sun.xyz).xz + 1e-4);
    float az = max(dot(normalize(wd.xz + 1e-4), sh), 0.0);
    float glow = 0.9 * pow(az, 6.0) * exp(-up * 6.0) + 0.6 * pow(az, 24.0) * exp(-up * 2.5);
    // (away from the sun the low sky dusky: dust and far cloud banks along the horizon)
    col *= 1.0 - 0.22 * gs * (1.0 - smoothstep(0.02, 0.22, up)) * (1.0 - pow(az, 4.0)) * (1.0 - over);
    col += vec3(1.0, 0.6, 0.3) * glow * gs * 0.2 * (1.0 - over * 0.7);
    col += sc * pow(sd, 16.0) * 0.3 * gs * (1.0 - over * 0.7);
  }
  // the desert's morning: a clear blue overhead, the low sky pink-peach toward the sun and a pale
  // lilac away from it, a warm yellow-white glow around the sun
  // (the same blue all day, deeper overhead as the sun climbs; the pink and peach the morning's)
  if (sky_day > 0.0) {
    float pink = clamp(sky_morning / max(sky_day, 1e-4), 0.0, 1.0);  // (0/0 outside day_sky zones and at night)
    vec2 sh = normalize(world_dir(sky_sun.xyz).xz + 1e-4);
    float az = 0.5 + 0.5 * dot(normalize(wd.xz + 1e-4), sh);
    vec3 zen_m = mix(vec3(0.42, 0.65, 0.98), vec3(0.6, 0.8, 1.0), pink);
    vec3 hor_m = mix(vec3(0.68, 0.82, 0.98), vec3(1.0, 0.76, 0.66), pow(az, 2.5) * pink);
    vec3 mcol = mix(hor_m, zen_m, pow(smoothstep(0.0, 0.55, up), 0.75));
    // (a pink band above the horizon toward the sun)
    mcol = mix(mcol, vec3(1.0, 0.7, 0.72), exp(-up * 7.0) * pow(az, 3.0) * 0.45 * pink);
    float glow = pow(max(sd, 0.0), 8.0) * 0.6 + pow(max(sd, 0.0), 64.0) * 0.8;
    mcol += vec3(1.0, 0.86, 0.6) * glow * pink;
    // (and wide and low on the sun's side: the yellow-peach glow along the horizon)
    mcol = mix(mcol, vec3(1.0, 0.82, 0.55), clamp(pow(az, 6.0) * exp(-up * 3.5) * 0.85 * pink, 0.0, 1.0));
    col = mix(col, mcol, sky_day * (1.0 - over));
  }
  if (tune_phys_dome > 0.0) {
    // (by day, clear: the hand hues per area and hour (lilac, pink, the sunset's band) give way to the
    // air's; overcast and night keep theirs. >= 10: the model's hue at full brightness)
    float pw = (1.0 - over) * (1.0 - clouds.w) * smoothstep(-0.04, 0.03, sky_sun.w);
    vec3 ph = phys_sky_hue(up, dot(dv, sky_sun.xyz));
    if (tune_phys_dome >= 10.0) {
      return ph * 0.5;
    }
    col = mix(col, ph * luma(col), min(tune_phys_dome, 1.0) * pw);
  }
  // (look.sky_extras) the clear day sky richer: deeper overhead, a pale haze band hugging the
  // horizon (warmer on the sun's side, thicker in a hazy area), and the sun's aureole, the bright
  // forward-scattered ring just around its disk
  if ((look_bits() & 1) != 0) {
    float dayk = smoothstep(-0.02, 0.1, sky_sun.w) * (1.0 - over) * (1.0 - clouds.w);
    float hz_k = min(sun_haze * 1.25, 1.0);
    col = mix(col, col * vec3(0.84, 0.92, 1.05), smoothstep(0.3, 1.0, up) * 0.5 * dayk);
    float az = 0.5 + 0.5 * dot(normalize(wd.xz + 1e-4), normalize(world_dir(sky_sun.xyz).xz + 1e-4));
    float lc = luma(col);
    vec3 hz = mix(vec3(lc) * vec3(1.03, 1.0, 0.96), sc * lc, az * az * 0.45) * 1.15;
    col = mix(col, hz, exp(-up * 20.0) * (0.3 + 0.2 * hz_k) * dayk);
    col += sc * (pow(sd, 900.0) * 0.5 + pow(sd, 160.0) * 0.1) * dayk * (0.75 + 0.5 * hz_k);
  }
  col += sc * (pow(sd, 6.0) * 0.18 + pow(sd, 60.0) * 0.35) * (1.0 - over * 0.7) * (1.0 - 0.6 * sky_day);
  col += sc * smoothstep(0.99955, 0.9998, sd) * 3.0 * (1.0 - over);
  return col;
}

// the cloud volume: a slab 1100-2000 m up, marched along the view ray (view space, unit). Rounded
// heaps of 3D noise (the sky cover sets how much of it is cloud), drifting with the wind; each step
// lit by the sun through the cloud above it toward the sun (two samples), forward scattering bright
// around the sun, the shaded undersides in the sky's own color, and lit from inside by lightning.
// Returns the light it adds (rgb) and what still shows through (a).
float cloud_density(vec3 p, float lo, int octaves) {
  float h = (p.y - 1100.0) / 900.0;
  if (h <= 0.0 || h >= 1.0) {
    return 0.0;
  }
  vec3 q = p / 1300.0 + vec3(clouds.z * 0.0045, 0.0, clouds.z * 0.002);
  float n = vnoise3(q) * 0.6 + vnoise3(q * 2.6 + 7.0) * 0.27;
  if (octaves > 2) {
    n += vnoise3(q * 7.3 + 3.0) * 0.13;
  } else {
    n += 0.065;
  }
  // flat bottoms, heaped tops
  float shape = smoothstep(0.0, 0.12, h) * (1.0 - smoothstep(0.35, 1.0, h));
  // (the late afternoon's heaps with crisper edges: cumulus, clear sky between)
  float gsd = min(golden * 2.0, 1.0);
  n += (vnoise3(q * 4.1 + 11.0) - 0.5) * 0.14 * gsd;
  return clamp((n * shape - lo) * (4.0 + 6.0 * gsd), 0.0, 1.0);
}

const float CLOUD_PLANET = 160000.0;  // m
vec4 cloud_volume(vec3 dv, float jitter, vec3 sky) {
  vec3 wd = world_dir(dv);
  if (wd.y < -0.02) {
    return vec4(0.0, 0.0, 0.0, 1.0);
  }
  float cam_y = cam_pos.y / 4096.0;
  // (the slab bends down with the ground, as over a small planet: it meets the horizon ~18 km off.
  // Flat, it never did: the march stopped at 30 km, 2 degrees up, and the clouds ended there in a
  // straight line over a flat band of bare sky, Haven seen from Jak II's mountain at 19h)
  float bend = (1.0 - wd.y * wd.y) / (2.0 * CLOUD_PLANET);
  float dh0 = max(1100.0 - cam_y, 0.0), dh1 = max(2000.0 - cam_y, 1.0);
  float t0 = dh0 > 0.0 ? 2.0 * dh0 / (wd.y + sqrt(wd.y * wd.y + 4.0 * bend * dh0)) : 0.0;
  float t1 = min(2.0 * dh1 / (wd.y + sqrt(wd.y * wd.y + 4.0 * bend * dh1)), t0 + 7000.0);
  // (the late afternoon's heaps fewer over the desert: apart, with clear sky between)
  float lo = 0.6 - clouds.y * 0.42 + 0.03 * min(golden * 2.0, 1.0) * sun_haze + 0.13 * sky_day;
  vec3 sw = world_dir(sky_sun.xyz);
  vec3 sc = sun_color() * (1.0 - 0.6 * weather2.x);
  float cosang = dot(wd, sw);
  // two-lobe phase: a bright rim around the sun, some back scattering
  float phase = 0.6 + 1.6 * pow(max(cosang, 0.0), 6.0) + 0.25 * pow(max(-cosang, 0.0), 2.0);
  vec3 under = mix(sky * 0.55, vec3(luma(sky)) * 0.5, 0.3) * (1.0 - 0.45 * weather.x - 0.3 * weather2.x);
  vec3 top = sky * 0.9 + 0.08;
  // a warm hazy area (the desert): sunset clouds, gold where the sun lights them, dusty mauve
  // undersides and peach tops
  if (sun_haze > 0.0) {
    // (at noon white heaps with soft grey-blue undersides: the tints are the low sun's)
    float warm_k = sun_haze * (1.0 - 0.85 * desert_noon());
    sc *= mix(vec3(1.0), vec3(1.2, 0.86, 0.52), warm_k * 0.75);
    under = mix(under, vec3(0.5, 0.36, 0.38) * max(luma(under) * 2.2, 0.25 * (1.0 - clouds.w)), warm_k * 0.55);
    top = mix(top, vec3(0.95, 0.72, 0.55), warm_k * 0.35);
    // (and late in the day their shaded undersides a deep warm brown, the sun's gold on the rims)
    // (full from half the area's golden look, as the sky)
    float gs = min(golden * 2.0, 1.0);
    under = mix(under, vec3(0.3, 0.2, 0.15), gs * 0.9);
    top = mix(top, vec3(0.56, 0.46, 0.44), gs * 0.6);
    // (the sunlit sides a soft gold, not lit up: the bodies stay grey-brown against the sky)
    sc *= mix(vec3(1.0), vec3(1.4, 0.92, 0.58) * 0.85, gs);
  }
  // the day sky's (any outdoor area): small pink heaps in the morning, lilac-grey bellies, lit
  // soft peach; pink toward the sun, white-lilac away from it; by day the same heaps white
  if (sky_day > 0.0) {
    float tw = smoothstep(-0.3, 0.9, cosang) * clamp(sky_morning / max(sky_day, 1e-4), 0.0, 1.0);  // (0/0 outside day_sky zones and at night)
    under = mix(under, mix(vec3(0.74, 0.74, 0.84), vec3(0.8, 0.62, 0.7), tw), sky_day * 0.85);
    top = mix(top, mix(vec3(0.95, 0.94, 0.98), vec3(1.0, 0.8, 0.82), tw), sky_day * 0.8);
    sc = mix(sc, vec3(1.15, 0.85, 0.75), sky_morning * 0.7);
  }
  // (squared by hand: pow() of a negative base is undefined in GLSL and gave NaN on some drivers)
  float bolt_da = mod(atan(wd.x, wd.z) - bolt.x + 3.14159, 6.28318) - 3.14159;
  float near_bolt = exp(-bolt_da * bolt_da / 0.2);
  vec3 flash = vec3(0.8, 0.85, 1.0) * (weather2.w * (0.12 + 1.1 * near_bolt) + sheet * 0.9);
  // more steps toward the horizon, where the ray crosses kilometers of slab: long steps there
  // left a per-pixel grain (the jitter) the TAA couldn't smooth, drawn as fine diagonal hatching
  // (the sun shows, out of rain: the clouds thin out just round it, a soft gap, the disc mostly
  // clear; a heap may still drift across it)
  float sun_gap = smoothstep(0.975, 0.997, cosang) * (1.0 - weather.x) * (1.0 - weather2.x) * 0.85;
  int N = int(mix(34.0, 16.0, clamp(wd.y * 2.5, 0.0, 1.0)));
  float dt = (t1 - t0) / float(N);
  vec3 sum = vec3(0.0);
  float trans = 1.0;
  for (int i = 0; i < N; i++) {
    float ct = t0 + (float(i) + jitter) * dt;
    vec3 p = cam_pos / 4096.0 + wd * ct;
    p.y += bend * ct * ct;
    float d = cloud_density(p, lo, 3) * (1.0 - sun_gap);
    if (d > 0.002) {
      float dl = cloud_density(p + sw * 90.0, lo, 2) * 90.0 + cloud_density(p + sw * 300.0, lo, 2) * 210.0;
      // (the late afternoon's heaps dense: dark cores under the low sun, bright thin rims)
      float lit = exp(-dl * 0.012 * (1.0 + 3.5 * min(golden * 2.0, 1.0) * sun_haze));
      float powder = 1.0 - exp(-d * 4.0);
      float h = (p.y - 1100.0) / 900.0;
      vec3 light = sc * lit * phase * (0.5 + 0.5 * powder) * 1.15 + mix(under, top, h) + flash * (1.0 - h * 0.5);
      // (the late afternoon's heaps darker than the sky behind them, as the low sun leaves them)
      light *= 1.0 - 0.3 * min(golden * 2.0, 1.0) * sun_haze;
      // (thinner by night: under the moon they read as dark cut-out slabs over the dim sky)
      // (the late afternoon's heaps solid: dark bellies, not veils)
      float a = 1.0 - exp(-d * 0.022 * (1.0 + 1.2 * min(golden * 2.0, 1.0)) * dt * (1.0 - 0.45 * max(clouds.w, 1.0 - smoothstep(0.08, 0.3, luma(sky)))));
      sum += trans * a * light;
      trans *= 1.0 - a;
      if (trans < 0.02) {
        break;
      }
    }
  }
  // far clouds melt into the haze at the horizon
  float haze = 1.0 - exp(-t0 / 14000.0);
  sum = mix(sum, (1.0 - trans) * sky, haze);
  // by night they keep close to the sky's color, a little lighter (moonlit), never blacker than it
  // (the dawn's and dusk's dim skies too: the game doesn't call those night)
  float dim = max(clouds.w, 1.0 - smoothstep(0.08, 0.3, luma(sky)));
  sum = mix(sum, (1.0 - trans) * sky * 1.15, 0.7 * dim);
  return vec4(sum, trans);
}

// the clouds at a quarter of the pixels (cloud_pass): a = -1 where no sky shows. Read back
// bilinearly from only the texels that hold clouds (they stop at the scene's edges)
vec4 cloud_fetch(vec2 uv) {
  vec2 size = vec2(textureSize(tex_T15, 0));
  vec2 g = uv * size - 0.5;
  ivec2 i0 = ivec2(floor(g));
  vec2 f = g - vec2(i0);
  vec4 sum = vec4(0.0);
  float wsum = 0.0;
  for (int k = 0; k < 4; k++) {
    ivec2 o = ivec2(k & 1, k >> 1);
    vec4 s = texelFetch(tex_T15, clamp(i0 + o, ivec2(0), ivec2(size) - 1), 0);
    float w = (o.x == 1 ? f.x : 1.0 - f.x) * (o.y == 1 ? f.y : 1.0 - f.y);
    if (s.a >= 0.0 && w > 0.0 && !any(isnan(s)) && !any(isinf(s))) {
      sum += s * w;
      wsum += w;
    }
  }
  return wsum > 1e-4 ? sum / wsum : vec4(0.0, 0.0, 0.0, -1.0);
}

// the game's own sky around a point, broadly: its average over a wide ring of sky pixels (its
// painted cloud cards drift through it: read pixel by pixel they printed their cut-out shapes into
// our clouds' color); our sky where none of the ring is sky
vec3 game_sky_around(vec2 uv, vec3 fallback, vec2 radius) {
  vec3 sum = vec3(0.0);
  float n = 0.0;
  for (int k = 0; k < 12; k++) {
    float a = float(k) * 2.39996;
    float r = k < 6 ? 0.45 : 1.0;
    vec2 q = clamp(uv + r * radius * vec2(cos(a), sin(a) * (texel.x / texel.y)), vec2(0.002), vec2(0.998));
    float zz = view_z(texture(tex_T3, q).r);
    if (zz == 0.0 || zz > 2800.0 * 4096.0) {
      sum += texture(tex_T0, q).rgb;
      n += 1.0;
    }
  }
  return n > 0.0 ? sum / n : fallback;
}

// the cloud pass: one pixel here covers 2x2 of the screen. Marched only where the sky shows in
// one of them, then blended into last frame's clouds, found where this direction was then (the
// clouds are far enough to ignore the camera's move): the march's noise averages out over frames.
vec4 cloud_march() {
  vec2 uv = tex_coord;
  vec3 ray = normalize(vec3((uv.x * 2.0 - 1.0) / proj.z, (uv.y * 2.0 - 1.0) / proj.w, 1.0));
  ivec2 base = ivec2(gl_FragCoord.xy) * 2;
  ivec2 top = textureSize(tex_T3, 0) - 1;
  bool sky = false;
  for (int k = 0; k < 4; k++) {
    float zz = view_z(texelFetch(tex_T3, min(base + ivec2(k & 1, k >> 1), top), 0).r);
    sky = sky || zz == 0.0 || zz > 2800.0 * 4096.0;
  }
  if (!sky || world_dir(ray).y < -0.02) {
    return vec4(0.0, 0.0, 0.0, -1.0);
  }
  // the sky behind them as the composite makes it (by night the game's own, read from the scene)
  vec3 s = sky_color(ray);
  // (at dawn and dusk too: the game's dim sky, not ours, or the clouds come out darker than it)
  float dim = max(clouds.w, 1.0 - smoothstep(0.08, 0.3, luma(s)));
  vec3 gs = dim > 0.0 ? game_sky_around(uv, s, vec2(0.22)) : s;
  vec4 cl = cloud_volume(ray, pixel_angle() / 6.2832, mix(s, mix(gs, s, 0.25), dim));
  if (cloud_info.y > 0.0) {
    vec3 pp = to_prev * ray;
    vec2 prev_uv = 0.5 * motion.xy * pp.xy / pp.z + 0.5;
    if (pp.z > 0.0 && all(greaterThan(prev_uv, vec2(0.0))) && all(lessThan(prev_uv, vec2(1.0)))) {
      vec4 h = cloud_fetch(prev_uv);
      // (lightning changes them at once)
      float keep = cloud_info.z * (1.0 - 0.8 * clamp((weather2.w + sheet) * 4.0, 0.0, 1.0));
      if (h.a >= 0.0) {
        cl = mix(cl, h, keep);
      }
    }
  }
  // (a NaN marched once, looking straight at the sun, stayed in the history and spread a black
  // block over the sky as the camera turned: never keep one)
  if (any(isnan(cl)) || any(isinf(cl))) {
    cl = vec4(0.0, 0.0, 0.0, -1.0);
  }
  return cl;
}

// whether the open sky is over world point xz, y (m): the sky map's topmost surface there (1 off the
// map). For what falls: a drop or a flake under a roof isn't drawn, seen from inside or outside
float drop_open(vec2 xz, float y) {
  if (sky_map.w < 1.0) {
    return 1.0;
  }
  vec2 f = (xz * 4096.0 - sky_map.xy) / sky_map.z;
  if (any(lessThan(f, vec2(0.0))) || any(greaterThanEqual(f, vec2(sky_map.w)))) {
    return 1.0;
  }
  return texelFetch(tex_T30, ivec2(f), 0).x > y * 4096.0 ? 0.0 : 1.0;
}

// rain: real drops in the world. Each cell of a horizontal grid holds a column where drops fall
// (one every few meters, each a short streak, as a camera sees it); the view ray walks the cells
// it crosses (2D DDA) and meets each column where it passes closest. So the drops stay put in the
// world as the camera moves, the near ones pass by bigger, and the scene hides the ones behind it.
// o: the camera (m), d: the ray (world, unit), far: where the scene is along it (m), px: the angle
// of a pixel (radians). Returns how much rain covers the pixel.
float rain_grid(vec3 o, vec3 d, float near, float far, float cell, float px, float seed) {
  // the wind slants the rain: shear space so the drops' paths stand vertical in it
  vec2 slant = dust_wind.xy * (0.06 + 0.12 * weather2.x);
  o.xz -= slant * o.y;
  d.xz -= slant * d.y;
  vec2 dh = d.xz;
  float hl = length(dh);
  if (hl < 1e-4) {
    return 0.0;
  }
  vec2 start = o.xz + dh * near;
  vec2 c = floor(start / cell);
  vec2 stp = sign(dh);
  vec2 inv = 1.0 / max(abs(dh), vec2(1e-5));
  vec2 next = ((c + max(stp, 0.0)) * cell - o.xz) * stp * inv;  // ray t of the next cell edges
  float sum = 0.0;
  float t = near;
  float t_rain = weather.z;
  for (int i = 0; i < 28; i++) {
    if (t > far) {
      break;
    }
    float h = hash1(c + seed);
    if (h < 0.92) {
      // the column, somewhere in the cell
      vec2 col = (c + 0.15 + 0.7 * vec2(fract(h * 13.7), fract(h * 71.3))) * cell;
      float tc = dot(col - o.xz, dh) / (hl * hl);  // closest along the ray
      if (tc > near && tc < far) {
        float miss = length(o.xz + dh * tc - col);
        float foot = tc * px;           // a pixel's size there (m)
        float width = max(0.002, foot * 0.7);
        float line = 1.0 - smoothstep(0.0, width, miss);
        // gusts: denser and sparser sheets of rain drifting with the wind (their noise read last: a
        // ray crosses some 40 cells and meets the column of one or two)
        if (line > 0.0 && h < 0.92 * (0.55 + 0.45 * smoothstep(-0.3, 0.4, gnoise(c * cell * 0.06 -
                                                                 dust_wind.xy * t_rain * 0.25)))) {
          // drops every 1.5 m down the column, falling 9 m/s, each 0.4 m long (motion blur)
          float y = o.y + d.y * tc;
          float v = fract((y + t_rain * 9.0) / 1.5 + fract(h * 37.1));
          float len = 0.35 / 1.5;
          float streak = smoothstep(0.0, len * 0.3, v) * (1.0 - smoothstep(len * 0.6, len, v));
          // thin far drops are faint, not thick
          // (not right at the lens: a drop there would cross the whole screen)
          if (streak > 0.0) {
            sum += line * streak * min(1.0, 0.005 / width) * 3.0 * smoothstep(2.0, 3.5, tc) *
                   drop_open(o.xz + dh * tc + slant * y, y);
          }
        }
      }
    }
    // the next cell
    if (next.x < next.y) {
      t = next.x;
      next.x += cell * inv.x;
      c.x += stp.x;
    } else {
      t = next.y;
      next.y += cell * inv.y;
      c.y += stp.y;
    }
  }
  return sum;
}

float rain_drops(vec3 ray_view, float scene_z, float px) {
  vec3 d = world_dir(ray_view);
  vec3 o = cam_pos / 4096.0;
  // along the ray to the scene (m); the sky is far
  float far = scene_z > 0.0 ? scene_z / 4096.0 / max(ray_view.z, 1e-3) : 1e4;
  // near drops on a fine grid, farther ones on a coarser one
  // (a loop, its count not a constant: three calls were three copies of the grid in the program,
  // which has to stay under NVIDIA's 65536 instructions)
  float sum = 0.0;
  int grids = weather.x > 0.0 ? 3 : 0;
  for (int i = 0; i < grids; i++) {
    vec4 g = i == 0 ? vec4(2.0, 4.0, 0.25, 1.0) : i == 1 ? vec4(4.0, 12.0, 0.7, 0.9) : vec4(12.0, 30.0, 1.6, 0.7);
    sum += rain_grid(o, d, g.x, min(far, g.y), g.z, px, i == 0 ? 0.0 : i == 1 ? 17.0 : 41.0) * g.w;
  }
  return sum;
}

// snowflakes: like the rain (columns in world cells, walked along the view ray), but round flakes
// drifting down at about a meter a second, swaying, carried by the wind
float snow_grid(vec3 o, vec3 d, float near, float far, float cell, float px, float seed) {
  float t_snow = weather.z;
  vec2 slant = dust_wind.xy * 0.35;
  o.xz -= slant * o.y;
  d.xz -= slant * d.y;
  vec2 dh = d.xz;
  float hl = length(dh);
  if (hl < 1e-4) {
    return 0.0;
  }
  vec2 start = o.xz + dh * near;
  vec2 c = floor(start / cell);
  vec2 stp = sign(dh);
  vec2 inv = 1.0 / max(abs(dh), vec2(1e-5));
  vec2 next = ((c + max(stp, 0.0)) * cell - o.xz) * stp * inv;
  float sum = 0.0;
  float t = near;
  for (int i = 0; i < 24; i++) {
    if (t > far) {
      break;
    }
    float h = hash1(c + seed);
    if (h < 0.85) {
      // the column sways as a whole (its flakes are far apart)
      vec2 sway = 0.18 * cell * vec2(sin(t_snow * 0.9 + h * 40.0), cos(t_snow * 0.7 + h * 23.0));
      vec2 col = (c + 0.2 + 0.6 * vec2(fract(h * 13.7), fract(h * 71.3))) * cell + sway;
      float tc = dot(col - o.xz, dh) / (hl * hl);
      if (tc > near && tc < far) {
        float miss = length(o.xz + dh * tc - col);
        float foot = tc * px;
        float r = max(0.012, foot * 0.9);
        if (miss < r) {
          // a flake every 0.9 m down the column, falling 1.1 m/s
          float y = o.y + d.y * tc;
          float dy = (fract((y + t_snow * 1.1) / 0.9 + fract(h * 37.1)) - 0.5) * 0.9;
          float dist = length(vec2(miss, dy));
          float flake = 1.0 - smoothstep(r * 0.4, r, dist);
          // far flakes smaller than a pixel are faint; none right at the lens
          if (flake > 0.0) {
            sum += flake * min(1.0, (0.012 / r) * (0.012 / r) * 4.0) * smoothstep(1.0, 2.0, tc) *
                   drop_open(o.xz + dh * tc + slant * y, y);
          }
        }
      }
    }
    if (next.x < next.y) {
      t = next.x;
      next.x += cell * inv.x;
      c.x += stp.x;
    } else {
      t = next.y;
      next.y += cell * inv.y;
      c.y += stp.y;
    }
  }
  return sum;
}

// dust motes in the headlights' beams: specks hanging in the air in columns (as the snowflakes),
// drifting slowly, each lit only while it's inside the cone of the nearest vehicle's lamps,
// glinting as it tumbles. Returns how much lit mote covers the pixel
float mote_grid(vec3 o, vec3 d, float near, float far, float cell, float px, float seed) {
  float t_m = weather.z;
  vec2 dh = d.xz;
  float hl = length(dh);
  if (hl < 1e-4) {
    return 0.0;
  }
  mat3 to_view = transpose(view_to_world);
  vec2 start = o.xz + dh * near;
  vec2 c = floor(start / cell);
  vec2 stp = sign(dh);
  vec2 inv = 1.0 / max(abs(dh), vec2(1e-5));
  vec2 next = ((c + max(stp, 0.0)) * cell - o.xz) * stp * inv;
  float sum = 0.0;
  float t = near;
  for (int i = 0; i < 24; i++) {
    if (t > far) {
      break;
    }
    float h = hash1(c + seed);
    if (h < 0.7) {
      vec2 drift = 0.3 * cell * vec2(sin(t_m * 0.21 + h * 40.0), cos(t_m * 0.17 + h * 23.0)) +
                   dust_wind.xy * 0.15 * cell * sin(t_m * 0.3 + h * 9.0);
      vec2 col = (c + 0.2 + 0.6 * vec2(fract(h * 13.7), fract(h * 71.3))) * cell + drift;
      float tc = dot(col - o.xz, dh) / (hl * hl);
      if (tc > near && tc < far) {
        float miss = length(o.xz + dh * tc - col);
        float r = max(0.01, tc * px * 1.2);
        if (miss < r) {
          // a mote every 0.3 m up the column, bobbing a few centimeters
          float y = o.y + d.y * tc;
          float ph = (y + 0.05 * sin(t_m * 0.8 + h * 31.0)) / 0.3 + fract(h * 37.1);
          float dy = (fract(ph) - 0.5) * 0.3;
          float dist = length(vec2(miss, dy));
          float mote = 1.0 - smoothstep(r * 0.4, r, dist);
          // (only some places up the column hold a mote: no lines of them)
          if (hash1(c * 1.37 + vec2(floor(ph), seed)) > 0.45) {
            mote = 0.0;
          }
          if (mote > 0.0) {
            vec3 wp = vec3(col.x, y - dy, col.y);
            vec3 vp = to_view * (wp * 4096.0 - cam_pos);
            float lit = 0.0;
            for (int s = 0; s < min(spot_count, 2); s++) {
              vec3 q = vp - spot_pos[s].xyz;
              float dq = length(q);
              float dm = dq / 4096.0;
              lit = max(lit, smoothstep(0.88, 0.97, dot(q / max(dq, 1.0), spot_dir[s].xyz)) * spot_pos[s].w /
                                 (1.0 + dm * dm / 40.0) * smoothstep(0.4, 1.5, dm));
            }
            float glint = 0.55 + 0.45 * sin(t_m * (2.0 + 3.0 * fract(h * 5.3)) + floor(ph) * 7.1 + h * 50.0);
            // specks smaller than a pixel are faint
            sum += mote * lit * glint * min(1.0, (0.01 / r) * (0.01 / r) * 4.0);
          }
        }
      }
    }
    if (next.x < next.y) {
      t = next.x;
      next.x += cell * inv.x;
      c.x += stp.x;
    } else {
      t = next.y;
      next.y += cell * inv.y;
      c.y += stp.y;
    }
  }
  return sum;
}

// whether the eye's ray passes inside headlight i's cone (its cosine) before `far`: where it doesn't,
// the beam's steps and the dust's walk through the air all add nothing
bool ray_in_beam(vec3 dir, float far, int i, float cosine) {
  vec3 s = spot_pos[i].xyz;
  float a = dot(dir, spot_dir[i].xyz), b = -dot(s, spot_dir[i].xyz);
  float m = dot(dir, s), s2 = dot(s, s), k2 = cosine * cosine;
  // (the point at t: a t + b along the beam, sqrt(t t - 2 t m + s2) from the lamp. Deepest in the
  // cone at the ends or at the parabola's top between them)
  float A = a * a - k2;
  float top = A < 0.0 ? clamp(-(a * b + k2 * m) / A, 0.0, far) : 0.0;
  vec3 t = vec3(0.0, top, far);
  return any(greaterThan(a * t + b, cosine * sqrt(max(t * t - 2.0 * t * m + s2, 0.0))));
}

float beam_motes(vec3 ray_view, float scene_z, float px) {
  // (a mote shows inside the first two lamps' cones alone, 0.4 m and more from them, a few cm off the ray)
  float reach = 23.0 * 4096.0;
  if (!ray_in_beam(ray_view, reach, 0, 0.8) && !(spot_count > 1 && ray_in_beam(ray_view, reach, 1, 0.8))) {
    return 0.0;
  }
  vec3 d = world_dir(ray_view);
  vec3 o = cam_pos / 4096.0;
  float far = scene_z > 0.0 ? scene_z / 4096.0 / max(ray_view.z, 1e-3) : 1e4;
  // (one copy of the grid in the program: rain_drops)
  float sum = 0.0;
  int grids = weather.z >= 0.0 ? 2 : 0;
  for (int i = 0; i < grids; i++) {
    vec4 g = i == 0 ? vec4(0.8, 8.0, 0.35, 11.0) : vec4(8.0, 22.0, 0.8, 37.0);
    sum += mote_grid(o, d, g.x, min(far, g.y), g.z, px, g.w);
  }
  return sum;
}

float snow_flakes(vec3 ray_view, float scene_z, float px) {
  vec3 d = world_dir(ray_view);
  vec3 o = cam_pos / 4096.0;
  float far = scene_z > 0.0 ? scene_z / 4096.0 / max(ray_view.z, 1e-3) : 1e4;
  // (one copy of the grid in the program: rain_drops)
  float sum = 0.0;
  int grids = snow_heat.x > 0.0 ? 3 : 0;
  for (int i = 0; i < grids; i++) {
    vec4 g = i == 0 ? vec4(1.0, 6.0, 0.45, 1.0) : i == 1 ? vec4(6.0, 18.0, 1.1, 0.8) : vec4(18.0, 45.0, 2.4, 0.6);
    sum += snow_grid(o, d, g.x, min(far, g.y), g.z, px, i == 0 ? 5.0 : i == 1 ? 29.0 : 53.0) * g.w;
  }
  return sum;
}

// how much lower a ground point is than the ground around it (m, > 0 in a dip): the depth buffer
// read on two rings (0.6 and 1.4 m) around it, each neighbor's height compared with this one's.
// Water gathers there: in a hollow, along a curb, in a gutter, in a rut. A neighbor hidden behind
// something nearer (its hit lands far from where it was asked) or a wall (more than 25 cm up)
// counts as level. (pv: view space, game units; on_sand: the pixel is the desert's sand or rock,
// by the length its material wrote the normal at)
float ground_hollow(vec3 pv, float on_sand_px) {
  float sum = 0.0;
  float n = 0.0;
  // (the depth is read texel by texel (GL_NEAREST): each point is rebuilt at the texel's center,
  // not where it was asked. Rebuilt off-center, a point took a neighboring row's depth, a few mm
  // too high or low on level ground seen from low, and as the samples' offsets in their texels
  // drifted from row to row the error made stripes: every one a row of puddles, dark lines across
  // the desert at fixed distances from the camera, in rain and for minutes after. tune_water_dbg 46:
  // as before)
  bool snap = abs(tune_water_dbg - 46.0) > 0.5;
  // (a basin, not a line: the neighbors' average called any straight valley a dip, a fold between
  // two flat triangles as much as the foot of a mesh lying over another, so every such edge was a
  // straight line of puddle: in the desert a lattice of dark lines over the open sand, in rain and
  // after. Each opposite pair of neighbors gives the bend along its direction (a slope cancels out);
  // water pools where the ground bends up every way, so the smallest bend counts: a fold is level
  // along itself. The foot of a step or curb (5 cm or more up on one side, level on the other)
  // still gathers its gutter, outside the desert (below). tune_water_dbg 48: the average, as before)
  // (49: its measure painted as 47 does; 51: its puddles in blue, as 43)
  bool basin = abs(tune_water_dbg - 48.0) > 0.5 && abs(tune_water_dbg - 49.0) > 0.5 &&
               abs(tune_water_dbg - 51.0) > 0.5;
  float dk[12];
  vec2 dsz = vec2(textureSize(tex_T3, 0));
  vec3 pc = pv;
  if (snap) {
    vec2 cuv = (floor((vec2(pv.x * proj.z, pv.y * proj.w) / pv.z * 0.5 + 0.5) * dsz) + 0.5) / dsz;
    float cd = texture(tex_T3, cuv).r;
    pc = cd > 1e-7 ? view_pos(cuv, cd) : pv;
  }
  for (int k = 0; k < 12; k++) {
    dk[k] = -1.0;  // (no sample)
    float r = (k < 6 ? 0.6 : 1.4) * 4096.0;
    float a = float(k) * 1.0471976 + (k < 6 ? 0.0 : 0.5235988);
    vec3 want_w = vec3(cos(a) * r, 0.0, sin(a) * r);
    vec3 q = pv + want_w * view_to_world;  // world -> view (transpose)
    if (q.z < 0.3 * 4096.0) {
      continue;
    }
    vec2 quv = vec2(q.x * proj.z / q.z, q.y * proj.w / q.z) * 0.5 + 0.5;
    if (snap) {
      quv = (floor(quv * dsz) + 0.5) / dsz;
    }
    if (quv.x < 0.0 || quv.y < 0.0 || quv.x > 1.0 || quv.y > 1.0) {
      continue;
    }
    float sd = texture(tex_T3, quv).r;
    if (sd <= 1e-7) {
      continue;
    }
    vec3 s = view_to_world * (view_pos(quv, sd) - pc);
    // (where the ray met the surface, against where it was asked: off by more than half the ring's
    // radius sideways, it hit something else)
    if (length(s.xz - want_w.xz) > r * 0.5) {
      continue;
    }
    float dh = s.y / 4096.0;
    // (a character is no curb: his boots, 5-25 cm up, gathered a gutter at both rings' distance
    // around them, a dozen shifted copies of their outline as hard-edged puddles: the dark shards
    // around Jak's feet on wet paving, in rain and for minutes after (the "broken shadow"). Such a
    // neighbor gives nothing; by the normal target's tag (merc2.frag), read only for a neighbor
    // that stands up. tune_water_dbg 53: as before)
    if (dh > 0.03 && dh <= 0.25 && abs(tune_water_dbg - 53.0) > 0.5) {
      vec4 ng = gbuf(quv);
      float ntag = length(ng.rgb * 2.0 - 1.0);
      if (ntag > 0.3 && ntag < 0.55) {
        continue;
      }
    }
    dk[k] = dh > 0.25 ? 0.0 : clamp(dh, -0.12, 0.12);
    sum += dk[k];
    n += 1.0;
  }
  if (!basin) {
    return n > 3.0 ? sum / n : 0.0;
  }
  // (the six directions: pairs k, k+3 on each ring, the outer ring turned 30 degrees)
  float bend_min = 1.0;
  float foot = 0.0;
  float foot_n = 0.0;
  float pairs = 0.0;
  float bn_min = 1e3, bn_max = -1e3;
  for (int p = 0; p < 6; p++) {
    int a = p < 3 ? p : p + 3;
    float da = dk[a], db = dk[a + 3];
    if (da < -0.5 || db < -0.5) {
      continue;
    }
    float bend = 0.5 * (da + db);
    bend_min = min(bend_min, bend);
    // (the bend per square meter: a round basin gives the same on both rings)
    float bn = bend / (p < 3 ? 0.36 : 1.96);
    bn_min = min(bn_min, bn);
    bn_max = max(bn_max, bn);
    if (max(da, db) > 0.05 && min(da, db) > -0.02) {
      foot = max(foot, bend);
    }
    foot_n += smoothstep(0.03, 0.07, max(da, db)) * smoothstep(-0.03, -0.01, min(da, db));
    pairs += 1.0;
  }
  // (not on the desert's sand (the area's sand grade, and the pixel marked sand or rock): its ground
  // is layers of meshes, flat rock plates and sand-painted sheets lying 12-25 cm over the dunes, and
  // their edges are steps nobody sees. At their feet the gutter rule drew the lattice of straight
  // puddle lines across the open sand. Spargus' paving (same area) keeps its gutters)
  float desert = smoothstep(0.05, 0.2, sand) * on_sand_px;
  // (a fold the six directions miss by up to 15 degrees still bends up a little along every one of
  // them, most on the inner ring: the dashed lines of puddle left along the desert's diamond lattice
  // of triangle folds (2-3 m cells) under the Hellcat's camera. A basin bends up alike every way
  // (per square meter), a fold mostly across: a fold scores at most 0.17 of its steepest bend, a
  // round dip 1, one twice as long as wide 0.5. tune_water_dbg 50: without this test)
  if (bend_min > 0.0 && abs(tune_water_dbg - 50.0) > 0.5) {
    bend_min *= smoothstep(0.25, 0.45, bn_min / max(bn_max, 1e-6));
    // (nor, there, where two of those edges cross: a fold meeting a sheet's edge rose 3-5 cm within
    // 0.6 m every way and held a hard-edged block of puddle on the open sand. A hollow in sand that
    // holds 1 cm of water rises about 0.4 cm over 0.6 m, never 2)
    bend_min *= 1.0 - desert * smoothstep(0.012, 0.024, bn_max * 0.36);
  }
  // (a gutter runs along its curb: most of the six pairs cross it. One pair was enough, and every
  // slab's rim, stone or root 5 cm high on level paving came back once per neighbor, a set of
  // shifted hard-edged copies: the dark shards on Spargus' slabs for minutes after the rain.
  // tune_water_dbg 54: one pair is enough, as before)
  if (abs(tune_water_dbg - 54.0) > 0.5) {
    foot *= smoothstep(0.35, 0.75, foot_n / max(pairs, 1.0));
  }
  foot *= 1.0 - desert;
  return pairs > 2.5 ? max(bend_min, foot) : 0.0;
}

// raindrops in the puddles: each 0.5 m cell gets a ring now and then, spreading and fading
// (returns the slope it gives the water, xz)
// how much of a puddle is at a world point (m), as the wet ground draws them (flat ground)
float puddle_at(vec2 xz) {
  float pd = gnoise(xz * 0.22) + 0.45 * gnoise(xz * 0.7 + 7.1) + 0.12 * gnoise(xz * 3.1 + 2.3);
  float spread = 0.22 * weather2.x - 0.3 * (1.0 - puddle_level);
  return smoothstep(-0.12 - spread, 0.02 - spread, pd) * max(weather.w, puddle_level);
}

// rings on the puddles where Jak stepped: spreading 0.8 m/s for a second (slope, xz)
vec2 step_ripples(vec2 xz) {
  vec2 slope = vec2(0.0);
  for (int i = 0; i < splash_count; i++) {
    float strength = floor(splash[i].w / 10.0);
    float age = splash[i].w - 10.0 * strength;
    vec2 rel = xz - splash[i].xz / 4096.0;
    float d = length(rel);
    for (int k = 0; k < 4; k++) {
      float a = age - float(k) * 0.12;
      if (a <= 0.0) {
        continue;
      }
      float ring = d - a * (0.8 + 0.3 * strength);
      float band = exp(-ring * ring / 0.0012) * (1.0 - smoothstep(0.3, 1.1, a));
      slope += rel / max(d, 1e-3) * band * sin(ring * 90.0) * 0.38 * strength;
    }
  }
  return slope;
}

// the drops a step throws up from a puddle: ten (twenty landing) small drops on short arcs,
// hidden behind the scene. Returns how much drop covers the pixel
float step_drops(vec2 uv, float scene_z) {
  float sum = 0.0;
  mat3 to_view = transpose(view_to_world);
  for (int i = 0; i < splash_count; i++) {
    float strength = floor(splash[i].w / 10.0);
    float age = splash[i].w - 10.0 * strength;
    if (age > 0.55) {
      continue;
    }
    vec3 foot = splash[i].xyz / 4096.0;  // m
    // (a raindrop's bounce, strength 0: anywhere in the rain)
    bool rain_drop = strength < 0.5;
    float wet_here = rain_drop ? 1.0 : puddle_at(foot.xz);
    if (wet_here < 0.2) {
      continue;
    }
    // skip what's far from this pixel on screen
    vec3 cv = to_view * (splash[i].xyz - cam_pos);
    if (cv.z < 0.5 * 4096.0) {
      continue;
    }
    vec2 cuv = 0.5 + 0.5 * vec2(cv.x * proj.z, cv.y * proj.w) / cv.z;
    float reach = 1.2 * 4096.0 * abs(proj.w) / cv.z;  // ~1.2 m in uv (height)
    if (abs(uv.y - cuv.y) > reach || abs(uv.x - cuv.x) > reach * abs(proj.z / proj.w)) {
      continue;
    }
    int n = rain_drop ? 3 : (strength > 1.5 ? 20 : 10);
    for (int j = 0; j < n; j++) {
      float h1 = hash1(vec2(float(j), splash[i].x + 0.37));
      float h2 = hash1(vec2(splash[i].z, float(j) * 1.7));
      float h3 = hash1(vec2(float(j) * 3.1, splash[i].y));
      float ang = (float(j) + h1) * 6.2832 / float(n);
      float speed = rain_drop ? 0.15 + 0.3 * h2 : (0.5 + 0.9 * h2) * (0.7 + 0.3 * strength);
      float up = rain_drop ? 0.6 + 0.7 * h3 : (1.4 + 1.2 * h3) * (0.8 + 0.2 * strength);
      float t = age;
      vec3 wp = foot + vec3(cos(ang) * speed * t, up * t - 4.9 * t * t, sin(ang) * speed * t);
      if (wp.y < foot.y - 0.02) {
        continue;  // back in the water
      }
      vec3 v = to_view * (wp * 4096.0 - cam_pos);
      if (v.z < 0.3 * 4096.0 || (scene_z > 0.0 && v.z > scene_z + 0.05 * 4096.0)) {
        continue;
      }
      vec2 duv = 0.5 + 0.5 * vec2(v.x * proj.z, v.y * proj.w) / v.z;
      vec2 dd = (uv - duv) / texel;
      // a drop of ~2 cm, at least a pixel and a bit, a little stretched along its fall
      float rad = max(rain_drop ? 1.0 : 1.3,
                      (rain_drop ? 0.01 : 0.018) * 4096.0 * abs(proj.w) * 0.5 / v.z / texel.y);
      float k = 1.0 - smoothstep(rad * 0.5, rad, length(vec2(dd.x, dd.y * 0.6)));
      sum += k * (1.0 - smoothstep(0.3, 0.55, age)) * min(1.0, wet_here * 2.0);
    }
  }
  return min(sum, 1.0);
}

vec2 rain_ripples(vec2 xz, float t) {
  vec2 slope = vec2(0.0);
  vec2 cell = floor(xz / 0.5);
  for (int j = -1; j <= 1; j++) {
    for (int i = -1; i <= 1; i++) {
      vec2 cc = cell + vec2(i, j);
      float h = hash1(cc);
      vec2 center = (cc + 0.2 + 0.6 * vec2(h, fract(h * 23.1))) * 0.5;
      float cycle = t * 1.3 + h * 7.0;
      float phase = fract(cycle);
      // not every cell every time
      if (hash1(cc + floor(cycle) * 1.37) > 0.45) {
        continue;
      }
      vec2 rel = xz - center;
      float d = length(rel);
      float ring = d - phase * 0.3;
      float band = exp(-ring * ring / 0.0005) * (1.0 - phase) * (1.0 - phase);
      slope += rel / max(d, 1e-3) * band * sin(ring * 140.0) * 0.5;
    }
  }
  return slope;
}

// the little crowns the drops of rain_ripples throw up as they land, at the start of each ring
// (same cells and timing): how much splash is at a point. radius in m (bigger far away, so it
// still covers a pixel)
float rain_splashes(vec2 xz, float t, float radius) {
  float sum = 0.0;
  vec2 cell = floor(xz / 0.5);
  for (int j = -1; j <= 1; j++) {
    for (int i = -1; i <= 1; i++) {
      vec2 cc = cell + vec2(i, j);
      float h = hash1(cc);
      vec2 center = (cc + 0.2 + 0.6 * vec2(h, fract(h * 23.1))) * 0.5;
      float cycle = t * 1.3 + h * 7.0;
      float phase = fract(cycle);
      if (phase > 0.14 || hash1(cc + floor(cycle) * 1.37) > 0.45) {
        continue;
      }
      vec2 rel = xz - center;
      sum += exp(-dot(rel, rel) / (radius * radius)) * (1.0 - phase / 0.14);
    }
  }
  return sum;
}

// distant rain hitting a surface: one short sparkle per cell for each drop, the cells growing
// with distance (powers of two, blended) so the drops stay about a pixel big and as many on screen
float rain_spark_level(vec2 xz, float t, float cs, float r) {
  float sum = 0.0;
  vec2 cell = floor(xz / cs);
  for (int j = -1; j <= 1; j++) {
    for (int i = -1; i <= 1; i++) {
      vec2 cc = cell + vec2(i, j);
      float h = hash1(cc + cs * 17.0);
      vec2 center = (cc + 0.2 + 0.6 * vec2(h, fract(h * 23.1))) * cs;
      float cycle = t * 1.6 + h * 7.0;
      float phase = fract(cycle);
      if (phase > 0.12 || hash1(cc + floor(cycle) * 1.37 + cs) > 0.55) {
        continue;
      }
      vec2 rel = xz - center;
      sum += exp(-dot(rel, rel) / (r * r)) * (1.0 - phase / 0.12);
    }
  }
  return sum;
}

// across: the pixel's width there (m)
float rain_sparkles(vec2 xz, float t, float across) {
  float r = max(across, 0.02);
  float lvl = max(log2(r * 4.5 / 0.25), 0.0);
  float l0 = floor(lvl);
  float cs = 0.25 * exp2(l0);
  return mix(rain_spark_level(xz, t, cs, r), rain_spark_level(xz, t, cs * 2.0, r), lvl - l0);
}

// FXAA (Lottes' compact version): blend along the edge direction where the luma jumps
vec3 fxaa_at(vec2 uv) {
  vec3 m = texture(tex_T0, uv).rgb;
  vec3 nw = texture(tex_T0, uv + vec2(-1.0, -1.0) * texel).rgb;
  vec3 ne = texture(tex_T0, uv + vec2(1.0, -1.0) * texel).rgb;
  vec3 sw = texture(tex_T0, uv + vec2(-1.0, 1.0) * texel).rgb;
  vec3 se = texture(tex_T0, uv + vec2(1.0, 1.0) * texel).rgb;
  float lm = luma(m), lnw = luma(nw), lne = luma(ne), lsw = luma(sw), lse = luma(se);
  float lmin = min(lm, min(min(lnw, lne), min(lsw, lse)));
  float lmax = max(lm, max(max(lnw, lne), max(lsw, lse)));
  if (lmax - lmin < max(0.04, lmax * 0.12)) {
    return m;  // no edge
  }
  vec2 dir = vec2(-((lnw + lne) - (lsw + lse)), (lnw + lsw) - (lne + lse));
  float reduce = max((lnw + lne + lsw + lse) * 0.03125, 1.0 / 128.0);
  float rcp_min = 1.0 / (min(abs(dir.x), abs(dir.y)) + reduce);
  dir = clamp(dir * rcp_min, vec2(-8.0), vec2(8.0)) * texel;
  vec3 a = 0.5 * (texture(tex_T0, uv + dir * (1.0 / 3.0 - 0.5)).rgb +
                  texture(tex_T0, uv + dir * (2.0 / 3.0 - 0.5)).rgb);
  vec3 b = a * 0.5 + 0.25 * (texture(tex_T0, uv - dir * 0.5).rgb + texture(tex_T0, uv + dir * 0.5).rgb);
  float lb = luma(b);
  return (lb < lmin || lb > lmax) ? a : b;
}

// the occlusion and the characters' sun shadows, made at half the resolution a side: of the four
// texels around, those at this pixel's depth (plain bilinear blurred them across the edges of
// grass blades and pebbles, and the TAA's jitter moved those edges each frame: they flickered)
// (the first texel and the weights, kept for sun_half_upsample: its picture has the same size. Not
// the four of them: an array read by a loop's index goes to memory, and past 1024 bytes of it a
// pixel NVIDIA runs fewer pixels at once: the land's program 11.0 -> 8.0 ms at 2560x1600 without it)
ivec2 up_i0;
vec4 up_w = vec4(0.25);
float ao_upsample(vec2 uv, float zc) {
  vec2 size = vec2(textureSize(tex_T2, 0));
  vec2 g = uv * size - 0.5;
  ivec2 i0 = ivec2(floor(g));
  vec2 f = g - vec2(i0);
  up_i0 = i0;
  if (zc <= 0.0) {
    return texture(tex_T2, uv).r;
  }
  float sum = 0.0;
  float wsum = 0.0;
  for (int k = 0; k < 4; k++) {
    ivec2 o = ivec2(k & 1, k >> 1);
    ivec2 ic = clamp(i0 + o, ivec2(0), ivec2(size) - 1);
    vec2 tuv = (vec2(ic) + 0.5) / size;
    float zs = view_z(texture(tex_T3, tuv).r);
    float bw = (o.x == 1 ? f.x : 1.0 - f.x) * (o.y == 1 ? f.y : 1.0 - f.y);
    float dz = abs(zs - zc) / (zc * 0.02 + 0.05 * 4096.0);
    float w = (bw + 1e-3) / (1.0 + dz * dz * 16.0);
    sum += texelFetch(tex_T2, ic, 0).r * w;
    wsum += w;
    up_w[k] = w;
  }
  up_w /= wsum;
  return sum / wsum;
}

// the world's sun shadow looks made at half the resolution a side (enh_sun_half, unit 34), upsampled
// as the occlusion is: with the four texels and depth weights ao_upsample found for this pixel (both
// pictures (w + 1) / 2 by (h + 1) / 2; it ran first, on every pixel the sun shadows shade)
uniform float sun_half_on;
uniform sampler2D tex_T34;
vec3 sun_half_upsample() {
  ivec2 top = textureSize(tex_T34, 0) - 1;
  ivec2 a = clamp(up_i0, ivec2(0), top), b = clamp(up_i0 + 1, ivec2(0), top);
  return texelFetch(tex_T34, a, 0).rgb * up_w.x + texelFetch(tex_T34, ivec2(b.x, a.y), 0).rgb * up_w.y +
         texelFetch(tex_T34, ivec2(a.x, b.y), 0).rgb * up_w.z + texelFetch(tex_T34, b, 0).rgb * up_w.w;
}

// the terrain's pictures without their repeats showing (Inigo Quilez's "texture repetition" 3): a
// slow noise over the picture picks one of 8 offsets of it, two neighbouring ones blended across
// the change, where they differ least. anti_tile 0..1 (the editor's terrain window)
uniform float anti_tile;
float notile_noise(vec2 p) {
  vec2 i = floor(p), f = fract(p);
  f = f * f * (3.0 - 2.0 * f);
  float a = fract(sin(dot(i, vec2(127.1, 311.7))) * 43758.5453);
  float b = fract(sin(dot(i + vec2(1.0, 0.0), vec2(127.1, 311.7))) * 43758.5453);
  float c = fract(sin(dot(i + vec2(0.0, 1.0), vec2(127.1, 311.7))) * 43758.5453);
  float d = fract(sin(dot(i + vec2(1.0, 1.0), vec2(127.1, 311.7))) * 43758.5453);
  return mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
}
vec4 notile(sampler2D s, vec2 uv, float lod) {
  if (anti_tile <= 0.0) {
    return textureLod(s, uv, lod);
  }
  float l = notile_noise(uv * 0.37) * 8.0;
  float ia = floor(l), f = fract(l);
  vec2 offa = sin(vec2(3.0, 7.0) * ia), offb = sin(vec2(3.0, 7.0) * (ia + 1.0));
  vec4 a = textureLod(s, uv + offa, lod), b = textureLod(s, uv + offb, lod);
  vec4 c = mix(a, b, smoothstep(0.2, 0.8, f - 0.1 * dot(a.rgb - b.rgb, vec3(1.0))));
  return anti_tile >= 0.999 ? c : mix(textureLod(s, uv, lod), c, anti_tile);
}
// (the same for one of tex_T16's pictures)
vec4 notile_l(float layer, vec2 uv, float lod) {
  if (anti_tile <= 0.0) {
    return textureLod(tex_T16, vec3(uv, layer), lod);
  }
  float l = notile_noise(uv * 0.37) * 8.0;
  float ia = floor(l), f = fract(l);
  vec2 offa = sin(vec2(3.0, 7.0) * ia), offb = sin(vec2(3.0, 7.0) * (ia + 1.0));
  vec4 a = textureLod(tex_T16, vec3(uv + offa, layer), lod), b = textureLod(tex_T16, vec3(uv + offb, layer), lod);
  vec4 c = mix(a, b, smoothstep(0.2, 0.8, f - 0.1 * dot(a.rgb - b.rgb, vec3(1.0))));
  return anti_tile >= 0.999 ? c : mix(textureLod(tex_T16, vec3(uv, layer), lod), c, anti_tile);
}

// the rocky ground's made-up relief (m): rounded lumps of stone (smooth noise, a half meter and
// more); the rock picture's brightness a faint crust on them (as the main height its cracks
// crossed into a hatching)
// (with the ground picture: its stones and pebbles, lighter on top, the relief)
float ground_height(vec2 xz, float glod, float plod) {
  if (ground_detail > 0.0) {
    vec2 gq = mat2(0.87, 0.5, -0.5, 0.87) * xz / 2.2;
    vec2 pq = mat2(0.6, -0.8, 0.8, 0.6) * xz / 8.5 + 0.29;
    return luma(notile_l(0.0, gq, glod).rgb) * 0.035 + luma(notile_l(0.0, pq, plod).rgb) * 0.04 +
           gnoise(xz / 1.4 + 3.3) * 0.1;
  }
  vec2 gq = mat2(0.87, 0.5, -0.5, 0.87) * xz / 0.7;
  vec2 pq = mat2(0.6, -0.8, 0.8, 0.6) * xz / 3.1 + 0.29;
  return luma(notile(tex_T10, gq, glod).rgb) * 0.008 + luma(notile(tex_T10, pq, plod).rgb) * 0.015 +
         smoothstep(-0.2, 0.4, gnoise(xz / 0.45 + 1.9)) * 0.05 + gnoise(xz / 1.4 + 3.3) * 0.12;
}

// (no const arrays in this shader: one of them, indexed in a loop, slows the whole shader on
// NVIDIA's driver, even when that code doesn't run)
// a fire's place on screen, in uv, and the flame's up there, one flame size long
vec2 fire_uv(int i) {
  vec3 fp = fire_pos[i].xyz;
  return vec2(fp.x * proj.z / fp.z, fp.y * proj.w / fp.z) * 0.5 + 0.5;
}

vec2 fire_axis(int i) {
  vec3 top = fire_pos[i].xyz + up_view * fire_pos[i].w;
  return vec2(top.x * proj.z / top.z, top.y * proj.w / top.z) * 0.5 + 0.5 - fire_uv(i);
}

float flare_ghost(vec2 at, float aspect, float rad) {
  float d = length((tex_coord - at) * vec2(aspect, 1.0));
  return (1.0 - smoothstep(rad * 0.5, rad, d)) * 0.07;
}

// snow in the sun, by the game's own picture: a near white with no warmth. Jak 1's snow lost its look
// by day to three rules made for other things: the flames', the lawns', the highlights' roll-off
// (Jak 1 only: the other games have no snow of their own, and pale walls in the sun are as white.
// tune_water_dbg 86: off, test)
float snow_white(vec3 game) {
  return water_unify > 0.5 || abs(tune_water_dbg - 86.0) < 0.5 ? 0.0
      : smoothstep(0.58, 0.74, min(game.r, min(game.g, game.b))) *
            smoothstep(0.86, 0.94, game.b / max(game.r, 1e-3));
}
// ...and as white as a flame's core, where what glows around it (the bloom) isn't warm
float snow_glare(vec3 game) {
  float white = min(game.r, min(game.g, game.b));
  if (water_unify > 0.5 || white < 0.86 || abs(tune_water_dbg - 86.0) < 0.5) {
    return 0.0;
  }
  vec3 glow = textureLod(tex_T1, tex_coord, 0.0).rgb;
  return smoothstep(0.86, 0.93, white) * smoothstep(0.88, 0.95, glow.b / max(glow.r, 1e-3));
}
// how much of the sun the shadow map blocks here (the rock's light below asks)
float rock_sh = 0.0;
float snow_noise(vec2 x) {  // gnoise's table (about -0.5..0.5)
  return textureLod(tex_T20, x * (1.0 / 64.0) + 0.5 / 1024.0, 0.0).r;
}
float snow_lie = 0.0;  // how much snow lies on this pixel (whitened again past the grade)
float chr_bounce = 0.0;  // (a character's shade lit back by the ground: the sun's height, 0..1)
// what the levels drew over the game's sky here (tex_T25: the sky as the sky bucket drew it; the
// scene compared before the sprites when that copy is there)
vec3 sky_over(vec2 q) {
  vec3 g = sky_copy > 1.5 ? textureLod(tex_T23, vec3(q, 0.0), 0.0).rgb : textureLod(tex_T0, q, 0.0).rgb;
  return g - textureLod(tex_T25, q, 0.0).rgb;
}
// the rays through the gaps in the clouds: how much open sky (sky pixels with little cloud) lies
// along the line from here back to the low sun, 0..1
float cloud_rays_lit(vec2 at) {
  vec2 suv = vec2(sky_sun.x * proj.z, sky_sun.y * proj.w) / sky_sun.z * 0.5 + 0.5;
  vec2 to_sun = suv - at;
  ivec2 csize = textureSize(tex_T15, 0);
  float jit = fract(52.9829189 * fract(dot(noise_px(), vec2(0.06711056, 0.00583715))));
  float lit = 0.0;
  for (int i = 0; i < 10; i++) {
    vec2 q = at + to_sun * (float(i) + jit) / 10.0;
    if (q.x < 0.0 || q.y < 0.0 || q.x > 1.0 || q.y > 1.0 || textureLod(tex_T3, q, 0.0).r > 1e-7) {
      continue;
    }
    vec4 cl = texelFetch(tex_T15, ivec2(q * vec2(csize)), 0);
    if (cl.a >= 0.0 && !isnan(cl.a)) {
      lit += cl.a * cl.a;
    }
  }
  return lit / 10.0;
}

// how much the shaded sand is lifted toward a floor, by its own light alone. Up to the floor itself
// (k 0) it was a flat sheet with no grain; by the light of the sand around (v0.23.1) Jak and every
// stone had a pale rim, and every step of the ground's light an embossed line as wide as the lookup
float sand_lift(float l, float to, float most) {
  return clamp(pow(to / max(l, 0.02), 1.0 - tune_sand_grain), 1.0, most);
}

void main() {
  vrs_shade_px();
#ifdef ENH_CLOUD_ONLY
  // (the slim cloud program, enh_clouds: everything below is compiled out, so the march gets the
  // registers it needs, not the whole composite's)
  color = cloud_march();
}
void composite_unused() {
#endif
#ifdef ENH_RAYS_ONLY
  // (the rays alone, enh_cloud_rays: one pixel per 2x2 into a small target the composite reads
  // back; in the composite their 20 reads a pixel cost 1.4 ms at 2560x1600, desert 16h)
  // (only where the composite asks: the same tests)
  vec3 rray = normalize(vec3((tex_coord.x * 2.0 - 1.0) / proj.z, (tex_coord.y * 2.0 - 1.0) / proj.w, 1.0));
  float rcover = smoothstep(0.1, 0.35, clouds.y) * (1.0 - smoothstep(0.75, 1.0, clouds.y));
  bool want = cloud_rays > 0.0 && clouds.x > 0.0 && sky_sun.w > 0.0 && sky_sun.w < 0.45 && sky_sun.z > 0.1 &&
              weather.x < 0.5 && pow(max(dot(rray, sky_sun.xyz), 0.0), 3.0) * rcover > 0.005;
  color = vec4(want ? cloud_rays_lit(tex_coord) : 0.0, 0.0, 0.0, 1.0);
}
void composite_unused() {
#endif
#ifdef ENH_SUN_HALF_ONLY
  // (the sun shadow map's two looks for the world's pixels, enh_sun_half: one pixel per 2x2, read
  // back by the composite with depth weights (sun_half_on 1); characters keep theirs at full size.
  // r: the map at the point pushed off along its normal; g: the rough look from 2 m toward the sun.
  // Each wider than the composite's own tests (its soft normal is a full-size pixel's))
  {
    float hd = texture(tex_T3, tex_coord).r;
    vec2 hres = vec2(0.0);
    float hcs = 0.0;
    if (hd > 1e-7 && shadow_strength > 0.0 && sun_dir.w > 0.0) {
      float hz = view_z(hd);
      vec3 hp = view_pos(tex_coord, hd);
      vec3 hn = surface_normal(tex_coord, hp);
      float hndl = dot(soft_normal(tex_coord, hn, hz), sun_dir.xyz);
      if (hndl > -0.15) {
        hres.x = sun_shadow(view_to_world * (hp + hn * (0.08 * 4096.0 + hz * 0.002)) + cam_pos);
      }
      if (hndl < 0.45) {
        hres.y = sun_shadow_wide(view_to_world * (hp + sun_dir.xyz * (2.0 * 4096.0 + hz * 0.01)) + cam_pos);
      }
      if (hndl > -0.15 && hz < 30.0 * 4096.0) {
        hcs = contact_shadow(hp + hn * (0.03 * 4096.0 + hz * 0.001), sun_dir.xyz);
      }
    }
    color = vec4(hres, hcs, 1.0);
  }
}
void composite_unused() {
#endif
  if (cloud_pass == 1) {
    color = cloud_march();
    return;
  }
  vec2 uv = tex_coord;
  float d = texture(tex_T3, uv).r;
  float z = view_z(d);
  vec3 p = d > 1e-7 ? view_pos(uv, d) : vec3(0.0);
  // the view ray, and the angle a pixel spans
  vec3 ray = normalize(vec3((tex_coord.x * 2.0 - 1.0) / proj.z, (tex_coord.y * 2.0 - 1.0) / proj.w, 1.0));
  float pixel_rad = 2.0 * texel.y / abs(proj.w);
  float height = dot(up_view, p);  // above (+) or below (-) the camera
  // is the scene level here (a floor, a decal lying on the water)? (uniform control flow)
  vec3 scene_dp = view_pos(uv, max(d, 1e-6));
  bool scene_level = abs(dot(normalize(cross(dFdx(scene_dp), dFdy(scene_dp))), up_view)) > 0.9;

  // water: the near sea's surface in front of the scene, or the far sea still showing. From here
  // on the surface is this pixel's depth (fog, blur, ...); seabed_d keeps what's under it.
  float wsurf = 0.0;
  float seabed_d = d;
  bool water_deep = true;
  bool water_decal = false;  // something flat lying on the water (splash and ripple discs)
  bool warp_undo = false;    // a splash's ripple mesh over something else: shown without it
  float water_tq = 0.0;      // the water's turquoise share (near the shore), for its day look after the grade
  float water_fres = 0.0;    // ...and its fresnel (the sky it mirrors keeps its own color)
  if (water_strength > 0.0) {
    float wd = texture(tex_T5, vec3(uv, 1.0)).r;
    float fd = texture(tex_T6, uv).r;
    // (kilometers out, level with the eye and a hair over it too: the far sea's last rows, left out of
    // the water, were a dark line along the whole horizon. tune_water_dbg 88: as before)
    vec3 fp = view_pos(uv, fd);
    float sea_top = fp.z > 1000.0 * 4096.0 && abs(tune_water_dbg - 88.0) > 0.5 ? 0.004 * fp.z : -4096.0;
    bool under_is_sea = fd > 1e-7 && abs(fd - d) < 1e-7 && dot(up_view, fp) < sea_top;
    // (where the scene's depth changed after the sea was drawn, something drawn later covers it,
    // as the game shows it: Spargus palace's floor, under the sea's level)
    float pre_d = texture(tex_T5, vec3(uv, 0.0)).r;
    bool covered = abs(pre_d - d) > 1e-7;
    // (a splash's or a swimmer's ripple mesh is drawn after the sprites' copy, in the warp bucket: the
    // picture there bent, a flat disc in front of what it bends. EnhancedPost::end_warp takes its
    // depth away again, so it isn't ground or foam to anything here; where the picture changed since
    // that copy it is the mesh's, and the one before it is shown. tune_water_dbg 35: the mesh's picture
    // kept; tuning "fx": {"off": 1}: its depth too, the hard-edged disc as it was)
    bool warped = false;
    if (fx_mark > 0.5 && abs(tune_water_dbg - 35.0) > 0.5) {
      vec3 dw = abs(textureLod(tex_T0, uv, 0.0).rgb - textureLod(tex_T23, vec3(uv, 1.0), 0.0).rgb);
      warped = max(dw.r, max(dw.g, dw.b)) > 0.004;
    }
    if (wd > d + 1e-7 && !covered) {
      wsurf = wd;
      water_deep = under_is_sea || d <= 1e-7;
    } else if (under_is_sea) {
      wsurf = fd;
    } else {
      // a flat effect a few cm over the water (splashes draw see-through discs that write depth):
      // still water, with the game's color only where it's brighter (the foam)
      // (the near sea only: the far one is a plane under the whole level, docks included)
      float ws = wd;
      // (level and up to 40 cm over it, or anything within 12 cm: the discs' edges; the sea must
      // be drawn behind it: where something solid hid the sea, its depth is the scene's own)
      // (drawn there at all: with no sea in that pixel its depth is the ground's, and whatever stands
      // on the beach passed for foam up to 40 cm high, a pale band round every rock's foot)
      if (ws > pre_d + 1e-7 && d > ws + 1e-7) {
        float above = dot(up_view, p - view_pos(uv, ws));
        float lim = scene_level ? 0.4 : 0.12;
        if (above > 0.0 && above < lim * 4096.0) {
          wsurf = ws;
          water_decal = true;
        } else if (warped && abs(above) < 3.0 * 4096.0) {
          // (the disc in front of something standing out of the water, Jak himself: it bent his
          // picture into a flat tan slab. The picture before it, there)
          warp_undo = true;
        }
      }
    }
    if (wsurf > 0.0) {
      warp_undo = warped;
      d = wsurf;
      z = view_z(d);
      p = view_pos(uv, d);
      height = dot(up_view, p);
    }
  }
  // (the composite in two programs where the water shows: enh_composite_dry, the same without the
  // water's surface (its ~700 lines set every pixel's registers: the composite cost twice as much
  // where no water is in view, 30 -> 15 ms at 2560x1600, Spargus 18h), draws the rest; then this
  // program with cloud_pass 2 only the water's pixels. Both decide from the same wsurf above)
#ifdef ENH_NO_WATER
  if (wsurf > 0.0) {
    discard;
  }
#else
  if ((cloud_pass == 2 || WET_ONLY) && wsurf == 0.0) {
    discard;
  }
#endif
  // explosions: a shockwave ring racing out from each one bends the picture for half a second
  for (int i = 0; i < blast_count; i++) {
    vec3 bp = blast_pos[i].xyz;
    float age = blast_info[i].x;
    float ring = blast_pos[i].w * (1.0 + 14.0 * age);  // game units
    vec2 cuv = vec2(bp.x * proj.z / bp.z, bp.y * proj.w / bp.z) * 0.5 + 0.5;
    vec2 size = abs(vec2(proj.z, proj.w)) * 0.5 * ring / bp.z;  // the ring's radii in uv
    vec2 rel = tex_coord - cuv;
    float r = length(rel / size);
    float band = exp(-sq((r - 1.0) / 0.12)) * (1.0 - smoothstep(0.1, 0.5, age));
    // a gun's blast: only the arc in front of the muzzle (as seen on screen; all round when it's
    // fired toward or away from the camera)
    if (blast_dir[i].w > 0.5) {
      vec3 ahead = bp + blast_dir[i].xyz * 4096.0;
      vec2 auv = vec2(ahead.x * proj.z / ahead.z, ahead.y * proj.w / ahead.z) * 0.5 + 0.5;
      vec2 sd = (auv - cuv) / size;
      float slen = length(sd);
      float front = dot(normalize(rel / size + 1e-6), sd / max(slen, 1e-6));
      // (a charged shot: a much wider arc)
      float arc = blast_dir[i].w > 2.5 ? -0.5 : 0.2;
      band *= mix(1.0, smoothstep(arc, arc + 0.5, front), clamp(slen * 3.0, 0.0, 1.0));
    }
    if (abs(blast_dir[i].w - 2.0) < 0.5) {
      continue;  // charging: no wave, no hot air
    }
    if (band > 0.001) {
      uv += normalize(rel + 1e-6) * band * 0.012 * blast_strength;
    }
    // then the hot air over the blast wobbles for a second
    if (blast_sparks > 0.0 && age < 1.3) {
      vec2 hsize = abs(vec2(proj.z, proj.w)) * 0.5 * blast_pos[i].w * 2.5 / bp.z;
      vec2 hr = rel / hsize;
      float heat = exp(-dot(hr, hr) * 1.5) * (1.0 - age / 1.3) * smoothstep(0.0, 0.15, age);
      if (heat > 0.001) {
        float ht = haze.w;
        uv += vec2(sin(hr.y * 14.0 - ht * 11.0), cos(hr.x * 12.0 - ht * 9.0)) * heat * 0.004 *
              blast_sparks;
      }
    }
  }

  // fires: the hot air over each flame bends what's seen through it
  for (int i = 0; i < fire_count; i++) {
    vec3 fp = fire_pos[i].xyz;
    float fs = fire_pos[i].w;
    vec3 top = fp + up_view * fs;
    if (fp.z < 0.5 * 4096.0 || top.z < 0.5 * 4096.0 || fire.x <= 0.0) {
      continue;
    }
    vec2 a = fire_axis(i);
    float aa = max(dot(a, a), 1e-10);
    vec2 rel = tex_coord - fire_uv(i);
    float along = dot(rel, a) / aa;                      // flame sizes up
    float across = (rel.x * a.y - rel.y * a.x) / aa;     // and sideways
    // (from the flame's top up: over the flame itself it bent the flame away, see-through and
    // tinted by what's behind it)
    float column = exp(-across * across * 1.2) * smoothstep(1.0, 1.8, along) *
                   (1.0 - smoothstep(1.5, 4.5, along));
    // only what's behind the fire
    if (column > 0.0 && (z == 0.0 || z > fp.z - fs)) {
      float t = fire.z;
      vec2 wob = vec2(sin(along * 9.0 - t * 9.0 + across * 3.0) + 0.5 * sin(along * 21.0 - t * 14.0),
                      cos(along * 7.0 - t * 8.0 + across * 5.0));
      uv += wob * length(a) * fire.x * column;
    }
  }

  // drops on the lens in a downpour: beads land now and then, slide down a little and dry; each
  // bends what's behind it like a small lens, upside down (two sizes, cells across the screen)
  if (lens_drops > 0.0 && weather.x > 0.25) {
    float amt = lens_drops * smoothstep(0.25, 0.7, weather.x);
    float aspect = texel.y / texel.x;
    for (int layer = 0; layer < 2; layer++) {
      float cell = layer == 0 ? 0.12 : 0.07;
      vec2 s = vec2(tex_coord.x * aspect, tex_coord.y) / cell + float(layer) * 7.3;
      vec2 id = floor(s);
      vec2 f = fract(s);
      vec2 h = hash2(id + 17.0 * float(layer)) * 0.5 + 0.5;
      float age = fract(weather.z / (3.0 + 3.0 * h.y) + h.x);
      if (fract(h.x * 13.7 + floor(weather.z / (3.0 + 3.0 * h.y) + h.x) * 0.618) > 0.45 * amt) {
        continue;
      }
      vec2 ctr = vec2(0.3 + 0.4 * h.y, 0.75 - 0.5 * age * age * age);
      float r = (0.1 + 0.12 * h.x) * (1.0 - age * age * age * age);
      vec2 d = (f - ctr) * vec2(1.0, 1.25);  // (a little taller than wide, as it slides)
      float dl = length(d);
      if (dl < r) {
        float k = 1.0 - dl / r;
        uv -= d / vec2(aspect, 1.0) * cell * (1.6 + 1.2 * k) * smoothstep(0.0, 0.25, k);
      }
    }
  }

  // the light effects (tex_T23): what the sprite buckets added here, by day
  vec3 fx_d = vec3(0.0);
  float fx_w = 0.0;
  float fx_under = 0.0;  // the scene's brightness under them
  vec3 fx_all = vec3(0.0);  // all the sprites did here (fx_rest below)
  if (fx_day > 0.0) {
    vec3 f0 = textureLod(tex_T23, vec3(uv, 0.0), 0.0).rgb;
    vec3 f1 = textureLod(tex_T23, vec3(uv, 1.0), 0.0).rgb;
    fx_all = f1 - f0;
    fx_d = max(f1 - f0, 0.0);
    float fm = max(fx_d.r, max(fx_d.g, fx_d.b));
    // (the surroundings looked up only where there is an effect: most of the screen has none, and
    // the four wide reads cost ~0.3 ms there for nothing)
    if (fm > tune_fx_min) {
    // (a channel the sum clipped at 1 lost part of the effect's light: an orange flame over the
    // sand kept less red than green and turned green-yellow. Such a channel had at least as much as
    // the strongest one that wasn't clipped: hot cores go pale, as they do at night)
    vec3 clip = smoothstep(vec3(0.94), vec3(0.99), f1);
    fx_d = mix(fx_d, max(fx_d, vec3(fm)), clip);
    // (only what stands out from its surroundings: a shot, a thruster, a flame, sparks. A wash of
    // light over a whole room (the arena's sun pool) has about as much all around, and stays in
    // the scene's grade as before. The mean around this pixel, over a sixth of the screen's height)
    float lod = log2(max(1.0, 1.0 / (texel.y * tune_fx_area_frac)));
    float wide = max(luma(max(textureLod(tex_T23, vec3(uv, 1.0), lod).rgb - textureLod(tex_T23, vec3(uv, 0.0), lod).rgb, 0.0)), 0.0);
    // (by the ratio, and by the amount itself: the edges of a wash stand out from its middle)
    float wider = max(luma(textureLod(tex_T23, vec3(uv, 1.0), lod + tune_fx_wash_lod).rgb -
                           textureLod(tex_T23, vec3(uv, 0.0), lod + tune_fx_wash_lod).rgb), 0.0);
    float compact = (1.0 - smoothstep(tune_fx_area0, tune_fx_area1, wide / max(luma(fx_d), 0.02))) *
                    (1.0 - smoothstep(tune_fx_wash0, tune_fx_wash1, max(wide, wider)));
    // (blended dust and smoke are no light: a tan puff over darker ground made a warm difference, and
    // with the gain and the evening's grade it glowed as an orange orb. The sprite renderer takes
    // their coverage out of the copy's alpha (EnhancedSpriteFx::mark_blended): they stay in the scene)
    float dust = fx_mark > 0.5 ? smoothstep(tune_fx_dust0, tune_fx_dust1, 1.0 - textureLod(tex_T23, vec3(uv, 1.0), 0.0).a) : 0.0;
    fx_w = fx_day * smoothstep(tune_fx_min, tune_fx_min * 4.0, fm) * compact * (1.0 - dust);
    fx_under = luma(f0);
    }
  }
  // (test: tune_fx_ab = s, off and on in turn every that many seconds, a corner mark tells which)
  bool fx_ab_off = tune_fx_ab > 0.0 && mod(floor(haze.w / tune_fx_ab), 2.0) < 0.5;
  if (fx_ab_off) {
    fx_w = 0.0;
  }
  // (not on the sky: the sun's and moon's glows go back over our sky as the game drew them. With the
  // gain the sun was a saturated purple diamond, its quad's edge where the weight cut in)
  // (only without the mark in the copy's alpha: with it the sky's glows zero that alpha themselves
  // (GlowRenderer) and count as "dust" above, so a shot, a missile or a laser against the sky or the
  // far hills keeps its weight. Dropping every sky pixel left them as the game's clipped sum over
  // its own bright sky, graded with our sky: gone by day)
  if (tune_fx_sky > 0.5 && fx_mark < 0.5 && (z == 0.0 || z > 2800.0 * 4096.0)) {
    fx_w = 0.0;
  }
  // (what the sprites did that stays in the scene: smoke darkening the sky, washes of light. Our
  // sky replaces the game's by day and took them away with it: put back over ours)
  vec3 fx_rest = fx_all - fx_w * fx_d;

  // (the flames' place on screen: kept out of the daylight's corrections and the highlights'
  // bleaching further down, which took their orange to a pale yellow, green and blue by day)
  float flame_keep = 0.0;
  float flame_tall = 0.0;
  for (int i = 0; i < fire_count; i++) {
    float aa = dot(fire_axis(i), fire_axis(i));
    if (fire_pos[i].z < 1.0 * 4096.0 || aa <= 1e-10) {
      continue;
    }
    vec2 rel = tex_coord - fire_uv(i);
    float along = dot(rel, fire_axis(i)) / aa;
    float across = (rel.x * fire_axis(i).y - rel.y * fire_axis(i).x) / aa;
    flame_keep = max(flame_keep, (1.0 - smoothstep(0.7, 1.3, abs(across))) *
                                     smoothstep(-1.4, -0.8, along) * (1.0 - smoothstep(1.6, 2.4, along)));
    // (a barrel's flame is ~1 m, but the slums' rubble burns in sheets 3-4 m tall and as wide: only
    // their foot was kept, the rest went through the night's grade and bleached to a pale yellow
    // with orange blotches. Up to ~9 flame sizes, by color below)
    flame_tall = max(flame_tall, (1.0 - smoothstep(3.0, 5.0, abs(across))) *
                                     smoothstep(-1.4, -0.8, along) * (1.0 - smoothstep(7.0, 10.0, along)));
  }  // (the flame's own pixels only, by the game's colors: a sprite with no depth of its own, it was
  // shaded as the trunk or the wall behind it, in its shadow: green-blue and dim)
  vec3 flame_raw = texture(tex_T0, tex_coord).rgb;
  flame_keep *= smoothstep(0.3, 0.5, luma(flame_raw));
  // (the tall part: warm and bright in the game's own colors, orange to yellow (red over green over
  // blue, clearly warm). A wall the game lit orange beside it is dimmer and left alone. Kept raw it
  // went paler still (the game's sum of sprites is a pale cream there): these get their orange
  // back below instead, past the grade)
  float flame_warm = tune_flame_wide * flame_tall * (1.0 - flame_keep) * smoothstep(0.38, 0.55, luma(flame_raw)) *
                     step(flame_raw.g, flame_raw.r + 0.02) * step(flame_raw.b, flame_raw.g + 0.02) *
                     smoothstep(0.12, 0.25, flame_raw.r - flame_raw.b);
  // (and the fires the game doesn't report (the desert's torches aren't particle spawners): by
  // their color, yellow to white hot and brighter than anything sunlit (red at its full: the
  // brightest grass in the noon sun stops short of it). Not over the land: the sand's sunlit patches are as pale; in front of a trunk
  // or a wall the flame took its depth, its shadow and its occlusion)
  // (this pixel's normal and the length its material wrote it at, for everything below: read once)
  vec4 pix_normal = gbuf(tex_coord);
  float pix_tag = length(pix_normal.rgb * 2.0 - 1.0);
  // rock lying on the dunes (tfrag3.frag's enh_on_sand: the rock's 0.75 lengthened up to 0.82 where
  // it lies on the sand, the desert mounds' flat skirts): how much of the sand's light it takes
  // instead of the rock's (the rock's tests read 0.7-0.85, then fade by this)
  float rock_tag = step(0.7, pix_tag) * step(pix_tag, 0.85);
  float on_sand = rock_tag * clamp((pix_tag - 0.756) / 0.06, 0.0, 1.0);
  // true PBR (tfrag3.frag, EnhancedPbr.h): the level's roughness, 6 bits in the albedo's low bits,
  // there where its alpha is 1 (-1: none: no map, PBR off, characters, water, effects). Its normal
  // map is in the normal target already. No uniforms here (constants only: the NVIDIA limit)
  float pbr_rough = -1.0;
  vec3 pbr_albedo = vec3(0.0);
  // (albedo_on 0.25: the target is there for this only, the lamps don't use it)
  if (albedo_on > 0.1) {
    vec4 ab = texelFetch(tex_T27, ivec2(tex_coord * vec2(textureSize(tex_T27, 0))), 0);
    if (ab.a > 0.9) {
      ivec3 q = ivec3(ab.rgb * 1023.0 + 0.5);
      ivec3 lo = q & 3;
      int code = lo.r * 16 + lo.g * 4 + lo.b;
      if (code > 0) {
        pbr_rough = float(code - 1) / 62.0;
        pbr_albedo = vec3(q >> 2) / 255.0;
      }
    }
  }
  // (far buildings' low-res walls, EnhancedMaterials.h's kFacade: plain, 0.1 long. To everything
  // else plain scenery, as before the tag; their wall's plane in world metres (along it, up) and
  // its footprint here, in uniform control flow, for the night's windows)
  bool facade = pix_tag > 0.05 && pix_tag < 0.12 && pix_normal.a > 0.83;
  vec2 facade_uv = vec2(0.0);
  vec2 facade_fw = vec2(1e3);
  if (tune_night_facade > 0.0) {
    vec3 fn = pix_normal.rgb * 2.0 - 1.0;
    vec2 nh = fn.xz / max(length(fn.xz), 1e-4);
    vec3 fwp = (view_to_world * p + cam_pos) / 4096.0;
    facade_uv = vec2(dot(fwp.xz, vec2(-nh.y, nh.x)), fwp.y);
    facade_fw = fwidth(facade_uv);
  }
  if (facade) {
    pix_tag = 1.0;
  }
  // (a TIE tree's leaves, tfrag3.frag: plain, 0.675 long; to everything but the backlight plain scenery)
  bool tie_leaf = pix_tag > 0.665 && pix_tag < 0.69 && pix_normal.a > 0.83;
  if (tie_leaf) {
    pix_tag = 1.0;
  }
  // Jak 1's and II's lawns (EnhancedPost::update_feet_map), by height as the blades have their own tag:
  // on one (the blades too), and its floor only
  float on_lawn = 0.0, under_lawn = 0.0;
  if (tune_lawn_under > 0.0 && lawn_feet.z > 0.0 && z > 0.0) {
    vec3 gw = world_dir(p) / 4096.0 + cam_pos / 4096.0;
    vec2 fuv = (gw.xz - lawn_feet.xy) / lawn_feet.z;
    vec2 lw = texture(tex_T21, fuv).ba;
    vec2 fe = abs(fuv - 0.5);
    float lush = smoothstep(0.02, 0.3, lw.x) * (1.0 - smoothstep(0.45, 0.5, max(fe.x, fe.y)));
    float up = abs(gw.y - lw.y);
    on_lawn = lush * (1.0 - smoothstep(1.0, 1.5, up));
    under_lawn = lush * (1.0 - smoothstep(0.03, 0.2, up));
  }
  {
    float ft = pix_tag;
    // (nor over grass and bushes, shrub.frag's 0.97: noon burns the grass's pale tips as white)
    float over_land = ((ft > 0.4 && ft < 0.95) || (ft > 0.955 && ft < 0.983)) ? 1.0 : 0.0;
    flame_keep = max(flame_keep, smoothstep(0.85, 0.92, luma(flame_raw)) * smoothstep(0.94, 0.985, flame_raw.r) * (1.0 - over_land) *
                                     step(flame_raw.b, flame_raw.g + 0.02) * step(flame_raw.g, flame_raw.r + 0.02) *
                                     step(0.9 * flame_raw.r, flame_raw.g) *
                                     // (nor over snow: at noon it is as white as a flame's core, and stood in the
                                     // graded snow as hard-edged white blots. A flame's surroundings glow warm (the
                                     // bloom), the snow's are white)
                                     (1.0 - snow_glare(flame_raw)) *
                                     // (nor on the lawns, whose floor is plain scenery: its palest grains stood as
                                     // near white specks between the blades)
                                     (1.0 - on_lawn) *
                                     // (by day not the game's own sun, which has these colors: its glow on the sky, and on what
                                     // stands toward it, kept its raw yellow as a hard-edged patch)
                                     (1.0 - max(z == 0.0 ? 1.0 : 0.0, smoothstep(0.3, 0.6, dot(ray, sky_sun.xyz))) * (1.0 - clouds.w)));
  }
  // (what flame_keep puts back: without the effects' light, added after the grade like the rest)
  vec3 flame_base = max(flame_raw - fx_w * fx_d, 0.0);

  // the water's world position and pixel footprint, here in uniform control flow (derivatives)
  vec2 water_world = vec2(dot(right_view, p) + cam_pos.x, dot(fwd_view, p) + cam_pos.z) / 4096.0;
  float water_foot = clamp(length(fwidth(water_world)), 0.0005, 50.0);
  // (on the water: as if it were level. The game's near ocean is a wavy mesh; a wave turned toward
  // the eye shrank the footprint up to 5x at a grazing view, so the ripples there came back at full
  // strength: past that mesh's edge (Spargus sea, 18h) the sea went rougher, its fresnel 0.74 -> 0.5,
  // a dark line where the 2x2 derivatives straddled the edge, then a darker sea)
  if (WS_WET && tune_water_foot > 0.5) {
    float wgraze = max(abs(dot(normalize(p), up_view)), 1e-3);
    water_foot = clamp(length(p) / 4096.0 * pixel_rad * sqrt(1.0 + 1.0 / (wgraze * wgraze)), 0.0005, 50.0);
  }

  // the surface under the water: is it level (a beach) or upright (a leg, a wall)?
  vec3 seabed_p = view_pos(uv, max(seabed_d, 1e-6));
  vec3 seabed_n = normalize(cross(dFdx(seabed_p), dFdy(seabed_p)));
  bool seabed_level = abs(dot(seabed_n, up_view)) > 0.75;

  // heat haze: far ground below the camera wobbles a little
  if (haze.x > 0.0 && z > 0.0) {
    float amount = smoothstep(haze.y, haze.z, z) * clamp(-height / (z * 0.05 + 1.0), 0.0, 1.0);
    if (amount > 0.0) {
      float t = haze.w;
      vec2 wob = vec2(sin(uv.y * 180.0 + t * 3.1) + 0.5 * sin(uv.y * 410.0 - t * 4.3),
                      cos(uv.x * 140.0 + t * 2.3));
      uv += wob * haze.x * amount;
    }
  }

  // hot air over lava: the picture ripples, rising, stronger above the glow of the lava (the pixels
  // a little below this one)
  if (snow_heat.y > 0.0 && z > 0.0) {
    vec3 below = texture(tex_T0, uv - vec2(0.0, 0.035)).rgb;
    float lava = smoothstep(0.12, 0.35, below.r - below.b) * smoothstep(0.45, 0.85, below.r);
    float amount = snow_heat.y * smoothstep(2.0 * 4096.0, 15.0 * 4096.0, z) * (0.3 + 0.7 * lava);
    if (amount > 0.0) {
      float t = haze.w;
      vec2 wob = vec2(sin(uv.y * 230.0 - t * 6.0 + 2.0 * sin(uv.x * 70.0)),
                      sin(uv.x * 160.0 + uv.y * 90.0 - t * 5.0));
      uv += wob * 0.0018 * amount;
    }
  }

  // camera motion blur: where this pixel was last frame, if the world held still
  float blur = 0.0;
  vec3 c = vec3(0.0);
  if (motion.z > 0.0 && z > motion_keep.x && WS_DRY) {
    vec3 pp = to_prev * p + to_prev_offset;
    vec2 prev_uv = 0.5 * vec2(motion.x * pp.x, motion.y * pp.y) / pp.z + 0.5;
    vec2 vel = (uv - prev_uv) * motion.z * smoothstep(motion_keep.x, motion_keep.y, z);
    float len = length(vel);
    if (len > motion.w) {
      vel *= motion.w / len;
      len = motion.w;
    }
    blur = clamp(len / (texel.x * 3.0), 0.0, 1.0);
    if (blur > 0.0) {
      vec3 sum = vec3(0.0);
      for (int i = 0; i < 8; i++) {
        sum += texture(tex_T0, uv + vel * (float(i) / 7.0 - 0.5)).rgb;
      }
      c = sum / 8.0;
    }
  }
  if (blur == 0.0) {
    c = fxaa != 0 ? fxaa_at(uv) : texture(tex_T0, uv).rgb;
  }
  if (warp_undo) {
    c = textureLod(tex_T23, vec3(uv, 1.0), 0.0).rgb;
  }
  // a hit (and, faintly, Dark Jak): the colors part toward the screen's edges
  if (chroma > 0.002 && WS_DRY) {
    vec2 from_mid = uv - 0.5;
    vec2 off = from_mid * dot(from_mid, from_mid) * 4.0 * chroma * 0.012;
    c.r = texture(tex_T0, uv + off).r;
    c.b = texture(tex_T0, uv - off).b;
  }

  // water: our own shading over the game's, the same for the near and far sea (drawn by two
  // renderers with different colors), with reflections, sun glints, clearer shallows and foam
#ifndef ENH_NO_WATER
  if (WS_WET) {
    // ripples: the slope of a non-repeating noise height field (finite differences)
    vec2 world = water_world;
    float t = haze.w;
    float far = 1.0 / (1.0 + z / (140.0 * 4096.0));
    float e = 0.08;
    // (tune_water_dbg 60: the old look, every WATER_* term off; 61 the old colors only (C++), 62 the
    // grade, 63 fresnel/sky, 64 clearness and near fade, 65 the mirror's reach, 66 warp, 67 detail and
    // sparkle, 68 the shore's animation)
    bool w_old = abs(tune_water_dbg - 60.0) < 0.5;
    bool w_old_sky = w_old || abs(tune_water_dbg - 63.0) < 0.5;
    bool w_old_clear = w_old || abs(tune_water_dbg - 64.0) < 0.5;
    bool w_old_mirror = w_old || abs(tune_water_dbg - 65.0) < 0.5;
    bool w_old_warp = w_old || abs(tune_water_dbg - 66.0) < 0.5;
    bool w_old_detail = w_old || abs(tune_water_dbg - 67.0) < 0.5;
    bool w_old_shore = w_old || abs(tune_water_dbg - 68.0) < 0.5;
    // (the lamp, headlight and far-glow columns: lights whose lobe can't reach this pixel (nh under
    // 0.9) skipped before the pows and map taps. tune_water_dbg 71: every light on every pixel, as before)
    float lamp_cull = abs(tune_water_dbg - 71.0) < 0.5 ? 0.0 : 0.9;
    vec2 wwarp = w_old_warp ? vec2(0.0)
                            : WATER_WARP * vec2(gnoise(world * 0.021), gnoise(world * 0.021 + 9.1));
    float h0 = water_height(world, t, water_foot, wwarp, w_old_warp);
    vec2 slope = vec2(water_height(world + vec2(e, 0.0), t, water_foot, wwarp, w_old_warp) - h0,
                      water_height(world + vec2(0.0, e), t, water_foot, wwarp, w_old_warp) - h0) / e;
    // (the fine ripples, their slope over 2 cm: 8 cm is a whole cell of the finest)
    vec2 dslope = vec2(0.0);
    if (!w_old_detail && WATER_DETAIL > 0.0 && water_foot < 0.2) {  // (the fade below ends at 0.2: a lower cut drew a ring)
      const float de = 0.02;
      float d0 = water_detail(world, t, water_foot, wwarp);
      dslope = WATER_DETAIL * vec2(water_detail(world + vec2(de, 0.0), t, water_foot, wwarp) - d0,
                                   water_detail(world + vec2(0.0, de), t, water_foot, wwarp) - d0) / de;
      slope += dslope;
    }
    // (the far planar mirror's share, here so the ripples can calm with it: a long blend, no ring)
    float mirror_k = w_old_mirror ? smoothstep(25.0 * 4096.0, 50.0 * 4096.0, z)
                                  : smoothstep(WATER_MIRROR_A * 4096.0, WATER_MIRROR_B * 4096.0, z);
    mirror_k *= step(80.5, tune_water_ssr_far);
    if (!w_old_mirror) {
      slope *= 1.0 - 0.35 * mirror_k;
    }

    // how deep the water is here (meters), from the sea bed seen through it (near sea only)
    float depth_m = 40.0;
    float depth_real = 40.0;  // (not faded out: the caustics and clearness fade by near_fade instead)
    float near_fade = 1.0;
    if (!water_deep && seabed_d > 1e-7) {
      depth_m = max(dot(up_view, p - seabed_p), 0.0) / 4096.0;
      depth_real = depth_m;
      // (going out toward where the far sea takes over, as deep as it: no seam between the two. The
      // game draws the near sea only on the 24 m cells around the camera's own, and none from high
      // up: by the horizontal distance and the height over it, gone before its edge, or the clear
      // shallows and their caustics popped in and out over the beaches and creeks)
      float wdist = length(vec2(dot(right_view, p), dot(fwd_view, p))) / 4096.0;
      float whigh = max(-height, 0.0) / 4096.0;
      // (the clearness itself fades, evenly: fading the depth instead, exp() made it all happen in a
      // few meters, a visible arc around the camera)
      // (wider and softer than it was (8-22 m, smoothstep): its inner edge drew a lighter disc around
      // the camera; smootherstep has no visible start or end)
      if (w_old_clear) {
        near_fade = max(smoothstep(8.0, 22.0, wdist), smoothstep(6.0, 14.0, whigh));
      } else {
        float nf = clamp((wdist - WATER_NEAR_A) / (WATER_NEAR_B - WATER_NEAR_A), 0.0, 1.0);
        float nh = clamp((whigh - 6.0) / 8.0, 0.0, 1.0);
        nf = max(nf, nh);
        near_fade = nf * nf * nf * (nf * (nf * 6.0 - 15.0) + 10.0);
      }
      // (the game draws the near sea's 24 m cells with the far sea's plane a few meters under them,
      // and the cells around them with that plane at the surface, over the bed: where a cell ends
      // across the shallows, a straight hard line ran along them, light against deep, starkest at
      // sunset. Taps around the pixel that land on that plane at the surface fade the shallows into
      // the deep look over the last meters before it (the land and the deep water inside the cells
      // don't count). tune_water_dbg 69: off)
      if (!w_old_clear && WATER_CELL_EDGE_M > 0.0 && near_fade < 0.999 && abs(tune_water_dbg - 69.0) > 0.5) {
        float r_cell = clamp(WATER_CELL_EDGE_M * 4096.0 * abs(proj.w) * 0.5 / max(z, 1.0), 2.0 * texel.y, 0.15);
        float out_n = 0.0;
        for (int i = 0; i < 8; i++) {
          float a = float(i) * 0.7854 + 0.3;
          vec2 tuv = uv + vec2(cos(a) * texel.x / texel.y, sin(a)) * r_cell * (i % 2 == 0 ? 1.0 : 0.5);
          float tfd = textureLod(tex_T6, tuv, 0.0).r;
          if (tfd > 1e-7 && abs(tfd - textureLod(tex_T3, tuv, 0.0).r) < 1e-7) {
            out_n += 1.0;
          }
        }
        // (half the taps out: at the edge itself, all deep)
        float ce = clamp(out_n / 4.0, 0.0, 1.0);
        near_fade = max(near_fade, ce * ce * (3.0 - 2.0 * ce));
      }
      depth_m = mix(depth_m, 40.0, near_fade);
    }
    // a pond: murky, the bed gone a few cm down, no swell or caustics (in the desert: the oases'
    // water, not the sea around it, which lies at 9 m)
    // (an oasis that lies at the sea's own 9 m, desert-ashelin's, is the game's sea plane showing
    // through a hollow: by height it took the sea's look, a pale shallows line along its shore.
    // Within a disc around it, a pond too; no sea comes within kilometers)
    bool oasis_here = false;
    for (int k = 0; k < 1 && tune_water_oasis > 0.5; k++) {
      oasis_here = oasis_here || distance(water_world, k_oases[k].xy) < k_oases[k].z;
    }
    bool pond_here = pond != 0 &&
                     (abs((dot(up_view, p) + cam_pos.y) / 4096.0 - 9.0) > 0.4 || oasis_here);
    // (the sea's shallows only half clear: fully clear, they stood out bright and pale against the
    // deeper water around them)
    // (the sea: the bed shows only along the very edge, the last half meter. The game draws the near
    // sea, the only one the bed is seen through, on some cells around the camera and not on others:
    // any wider clearness showed those cells, square patches moving with the camera)
    float clear_water = pond_here ? exp(-depth_real / 0.25) * (1.0 - near_fade)
                      : w_old_clear ? exp(-depth_real / 0.35) * 0.6 * (1.0 - near_fade)
                                    : exp(-depth_real / WATER_CLEAR_M) * WATER_CLEAR_K * (1.0 - near_fade);

    // how rough the sea is: some chop always, rising and falling over minutes, more with rain and
    // a sandstorm (ponds stay still). In a thunderstorm the water looks as in clear weather: no
    // storm waves, no rain on it (the user's choice)
    float storm_off = 1.0 - clamp(weather2.x * 4.0, 0.0, 1.0);
    float sea_state = pond_here ? 0.0
        : clamp(0.35 + 0.2 * sin(t * 0.011) * sin(t * 0.0047 + 1.7) + 0.45 * weather.x * storm_off +
                0.35 * weather.y, 0.0, 2.0);
    slope *= 1.0 + 0.5 * sea_state;

    // the swell: long waves in open water, faded out with distance (they'd shimmer) and depth;
    // higher and quicker the rougher the sea, a short wind sea over it when it's rough
    float swell_amt = (pond_here ? 0.0 : water_swell_strength * (0.6 + 1.4 * sea_state)) *
                      smoothstep(1.0, 6.0, depth_m) * (1.0 - smoothstep(1.5, 7.0, water_foot));
    float crest = 0.0;
    float wave_hi = 0.0;  // how high on a storm wave (-1..1, 0 calm): crests lighter, troughs darker
    if (swell_amt > 0.0) {
      // (slow: the long swell's crests crawl, they raced across at 5-6 m/s)
      float ts = t * 0.4;
      float s0 = water_swell(world, ts);
      slope += swell_amt * vec2(water_swell(world + vec2(0.5, 0.0), ts) - s0,
                                water_swell(world + vec2(0.0, 0.5), ts) - s0) / 0.5;
      vec2 wd = length(dust_wind.xy) > 0.1 ? normalize(dust_wind.xy) : vec2(0.8, 0.6);
      // a storm's big waves: long, steep, sharp-crested, marching with the wind, seen far out
      float storm_k = smoothstep(0.7, 1.6, sea_state) * smoothstep(1.0, 6.0, depth_m) *
                      (1.0 - smoothstep(1.0, 4.5, water_foot));
      float big = 0.0;
      if (storm_k > 0.0) {
        const float be = 0.4;
        float tw = t * 0.3;  // (the waves slowed down: at full speed they raced by)
        big = storm_sea(world, wd, tw);
        slope += storm_k * 0.9 * vec2(storm_sea(world + vec2(be, 0.0), wd, tw) - big,
                                       storm_sea(world + vec2(0.0, be), wd, tw) - big) / be;
      }
      // the wind sea: shorter waves running with the wind (gone where they'd be under a pixel)
      float rough = smoothstep(0.5, 1.2, sea_state) * swell_amt * (1.0 - smoothstep(0.1, 0.5, water_foot));
      if (rough > 0.0) {
        const float we = 0.15;
        float w0 = wind_sea(world, wd, t * 0.35);
        float w1 = wind_sea(world + vec2(we, 0.0), wd, t * 0.35);
        float w2 = wind_sea(world + vec2(0.0, we), wd, t * 0.35);
        slope += rough * 0.12 * vec2(w1 - w0, w2 - w0) / we;
        // (a breaking crest: the very top of a wind wave, riding high on the swell, here and
        // there along it)
        float top = smoothstep(0.55, 0.85, w0) * smoothstep(-0.1, 0.25, s0);
        float breaking = smoothstep(0.2, 0.6, gnoise(world * 0.09 + wd * t * 0.15));
        crest = rough * top * breaking;
      }
      // (a storm wave's crest breaks along its length, in torn stretches)
      if (storm_k > 0.0) {
        crest = max(crest, storm_k * smoothstep(0.62, 0.9, big) *
                               smoothstep(0.0, 0.5, gnoise(world * 0.05 + wd * t * 0.1) + 0.2));
      }
      wave_hi = storm_k * big;
    }
    // wakes: rings spreading from where Jak touched the water lately (each point of his path near
    // this water's height)
    float water_y = dot(up_view, p) + cam_pos.y;
    float wake_foam = 0.0;
    for (int i = 0; i < wake_count; i++) {
      // (Jak's root is his feet: up to 2.5 m under the surface swimming, over it riding; a
      // vehicle's seat higher)
      bool big = wake[i].w >= 20.0;  // (where he jumped in)
      bool ride = !big && wake[i].w >= 10.0;
      float above = wake[i].y - water_y;
      if (above < -2.5 * 4096.0 || above > (ride ? 3.0 : 1.0) * 4096.0) {
        continue;
      }
      vec2 rel = world - wake[i].xz / 4096.0;  // meters
      float dist = length(rel);
      if (dist > 12.0) {
        continue;  // (cost: past its widest ring (5.3 m) and foam (3.3 m) every term is < 1e-6)
      }
      float age = wake[i].w - (big ? 20.0 : ride ? 10.0 : 0.0);
      if (big) {
        // a jump into the water: a wide ring racing out (the game's ripple disc bent the picture
        // there) with a thinner one behind it, and a broken line of foam riding the first
        float fade = 1.0 - age / 2.0;
        float x1 = dist - (0.5 + 2.4 * age);
        float x2 = dist - (0.2 + 1.5 * age);
        vec2 dir = rel / max(dist, 0.05);
        slope += dir * (exp(-x1 * x1 / 0.25) * fade * 1.1 * sin(x1 * 8.0) +
                        exp(-x2 * x2 / 0.12) * fade * 0.6 * sin(x2 * 11.0)) * wake_strength;
        wake_foam += exp(-x1 * x1 / 0.05) * fade * fade * 0.6 * smoothstep(0.05, 0.25, age);
        continue;
      }
      if (ride) {
        // churned water behind it: foam spreading and thinning out
        float fr = 0.9 + 1.2 * age;
        wake_foam += exp(-dist * dist / (fr * fr)) * (1.0 - age / 2.0) * 0.7;
      }
      float x = dist - (0.3 + 1.4 * age);
      float band = exp(-x * x / 0.15) * (1.0 - age / 2.0);
      if (band > 0.001) {
        slope += rel / max(dist, 0.05) * (band * 0.45 * wake_strength * sin(x * 10.0));
      }
    }
    // rain on the water: rings where the drops land (two staggered layers) and their small
    // splashes up close; further out, where the rings would shimmer, the surface just roughened
    float rain_hits = 0.0;
    if (weather.x * storm_off > 0.01) {
      float rain_amt = min(weather.x * storm_off, 1.5);
      float rings = 1.0 - smoothstep(0.03, 0.08, water_foot);
      vec2 w2 = world * 1.6 + vec2(3.7, 1.3);
      if (rings > 0.0) {
        slope += (rain_ripples(world, t) + rain_ripples(w2, t + 0.37)) * rain_amt * rings;
      }
      // the drops' splashes: crowns up close, sparkles further out (sized by the pixel's width, not
      // its length along the view, which grows at grazing angles), out to the horizon
      float across = z / 4096.0 * pixel_rad;
      float close = 1.0 - smoothstep(0.012, 0.03, across);
      if (close > 0.0) {
        rain_hits = (rain_splashes(world, t, 0.018) + rain_splashes(w2, t + 0.37, 0.03)) * close;
      }
      if (close < 1.0) {
        rain_hits += rain_sparkles(world, t, across) * 1.6 * (1.0 - close) *
                     (1.0 - smoothstep(350.0 * 4096.0, 600.0 * 4096.0, z));
      }
      rain_hits *= rain_amt;
      // (the rain's chop drifts slowly in the world: drifting in screen terms it raced across the
      // far water, its pattern there meters wide)
      vec2 rw = (world + vec2(t * 0.3, -t * 0.25)) / clamp(water_foot * 4.0, 0.08, 2.0);
      slope += vec2(gnoise(rw), gnoise(rw + 5.3)) * 0.08 * rain_amt * (1.0 - rings) * far;
    }
    vec3 n = normalize(up_view + slope.x * right_view + slope.y * fwd_view);

    // the water in the sun's shade (a pool between houses, a canal under its walls, a dock's
    // shadow on the harbour): its body dimmer, no sun glints or caustics there. Without it the
    // water kept its sunlit color inside a courtyard the shadow map had darkened all around
    // (tune_water_dbg 16: off, test)
    bool water_shaded = abs(tune_water_dbg - 16.0) > 0.5;
    float wsh = 0.0;
    if (water_shaded && shadow_strength > 0.0 && sun_dir.w > 0.0) {
      vec3 wsp = view_to_world * (p + sun_dir.xyz * (0.5 * 4096.0 + z * 0.005)) + cam_pos;
      // (soft: the light scatters in the water, see sun_shadow_water. tune_water_dbg 76: the hard look)
      wsh = abs(tune_water_dbg - 76.0) < 0.5 ? sun_shadow_rough(wsp) : sun_shadow_water(wsp);
    }
    // what's under shallow water, bent by the waves (refraction), where the bent ray still lands
    // under water (not on something above the surface); lit by caustics where the sun gets in
    if (!water_deep && clear_water > 0.02) {
      vec2 ruv = uv + slope * water_refraction * min(depth_m, 2.0) * far;
      float rwd = texture(tex_T5, vec3(ruv, 1.0)).r;
      if (rwd > texture(tex_T3, ruv).r + 1e-7) {
        // (under a splash's ripple mesh: the picture before it, not its bent copy)
        c = warp_undo ? textureLod(tex_T23, vec3(ruv, 1.0), 0.0).rgb : texture(tex_T0, ruv).rgb;
      }
      if (sun_dir.w > 0.0 && seabed_level && water_caustics > 0.0 && !pond_here) {
        vec2 bed = vec2(dot(right_view, seabed_p) + cam_pos.x, dot(fwd_view, seabed_p) + cam_pos.z) / 4096.0;
        float k = caustics(bed, t) * water_caustics * sun_dir.w * smoothstep(0.05, 0.4, depth_real) *
                  exp(-depth_real / 3.0) * (1.0 - smoothstep(0.3, 1.0, water_foot)) * (1.0 - near_fade) *
                  0.35 * clear_water * (1.0 - wsh);  // (faint, and only where the bed shows: the edge)
        c += c * k * vec3(0.9, 1.0, 0.95);
      }
    }
    vec3 vdir = normalize(p);
    // (far off the view grazes the water and a pixel covers whole waves: the ripples' full tilt threw
    // the mirrored rocks and sky tens of pixels up and down, a restless picture. The mirror calms with
    // the distance; the body, the glints and the foam keep the waves. tune_water_dbg 91: as before)
    float calm = abs(tune_water_dbg - 91.0) < 0.5 || abs(tune_water_dbg - 93.0) < 0.5
        ? 1.0 : mix(1.0, WATER_FAR_CALM, smoothstep(15.0 * 4096.0, 110.0 * 4096.0, z));
    vec3 r = reflect(vdir, normalize(mix(up_view, n, calm)));
    float facing = clamp(dot(-vdir, n), 0.0, 1.0);
    float wf0 = w_old_sky ? 0.02 : WATER_F0;
    float fresnel = wf0 + (1.0 - wf0) * pow(1.0 - facing, 5.0);

    // the water's body: one color for the near and far sea (the game draws them differently),
    // shaded a little by the ripples so it keeps some texture; clearer where it's shallow, where
    // what's under it (and the game's own water) shows through
    float shade = 1.0 + 0.3 * far * dot(n - up_view, normalize(fwd_view + right_view * 0.3));
    vec3 body_col = mix(water_deep_color, water_shallow_color, clear_water);
    // (turquoise toward the shore, blue out at sea, for the day look after the grade: by the depth
    // where the bed is seen, else by the distance over a long, smooth fall (from high up the game
    // draws no near sea: nothing else tells the shore). A pond (an oasis) turquoise all over)
    {
      float wdh = length(p - up_view * dot(up_view, p)) / 4096.0;
      float tq = exp(-wdh / 380.0);
      tq = max(tq, exp(-depth_real / 3.0) * (1.0 - near_fade));
      water_tq = pond_here ? 0.85 : tq;
      water_fres = fresnel;
    }
    // (the body follows the hour: full at noon, dimmer and tinted by the low sky as the sun goes
    // down; the night's darkening is night_dim's, so the factor goes back to 1 into the night)
    if (tune_water_hour > 0.0) {
      float wday = smoothstep(0.02, 0.5, sky_sun.w);
      float wk = mix(mix(1.0 - 0.45 * tune_water_hour, 1.0, wday), 1.0, night_dark.x);
      // (and under a grey sky or rain, as the city around it dims)
      float wover = clamp((clouds.y - 0.5) * 2.0, 0.0, 1.0);
      wk *= 1.0 - tune_water_hour * (0.3 * wover + 0.15 * min(weather.x, 1.0));
      vec3 wsk = sky_color(normalize(fwd_view + up_view * 0.2));
      vec3 wtint = clamp(wsk / max(luma(wsk), 1e-3), vec3(0.6), vec3(1.5));
      body_col *= wk * mix(vec3(1.0), wtint, 0.4 * tune_water_hour * (1.0 - wday));
    }
    // (the sky's light scattered back out of the water: by day, out of the sun's shade)
    if (!w_old_sky) {
      body_col += sky_color(up_view) * (WATER_SCATTER * (1.0 - wsh) * (1.0 - clouds.w));
    }
    vec3 body = night_dim(body_col * shade) * (1.0 - shadow_strength * k_water_shade * wsh);
    // (in the low sun's shade as dim as the yard around it: there the scene goes down to 0.7x the
    // game's color, the body kept its noon strength and a courtyard pool stood out light blue, 1.8x
    // the wall it mirrors (Haven's slums 18h; vanilla 0.84x). By the sun's height and by the clock,
    // as the scene's own dusk shade; the open sea, out of the shade, keeps its look)
    // (a constant and a test switch, tune_water_dbg 74: off; no uniform, the merged composite is at
    // NVIDIA's 1024 constant registers)
    if (abs(tune_water_dbg - 74.0) > 0.5) {
      body *= 1.0 - WATER_LOW_SHADE * wsh *
                        max(1.0 - smoothstep(0.08, 0.35, world_dir(sun_dir.xyz).y), dusk);
    }
    // (at night no darker than a share of the game's own water there: a canal between walls in
    // Haven's slums 22h was night-dimmed to black, its walls reflected dark too, a black hole beside
    // the lit pavement, ~0.26x vanilla's luma where the open harbour keeps 0.77x)
    // (clouds.w, the night: night_dark is only the dark-nights option's share, ~0 in Haven)
    float wnight = clouds.w;
    if (tune_water_night_floor > 0.0 && wnight > 0.0) {
      vec3 game_w = texture(tex_T0, uv).rgb;
      body = max(body, game_w * (tune_water_night_floor * wnight));
    }
    // (a pond's edge: its sandy bed seen through a few cm of murky water, not the sea's light
    // turquoise: that drew a pale line along the shore, there only once the near water is drawn)
    if (pond_here) {
      body = mix(night_dim(water_deep_color * shade), c * vec3(0.7, 0.76, 0.78), clear_water);
    }
    // (only a little of the game's own water texture shows: it's a small repeating tile)
    // (the shallows: the bed seen through the water, tinted by it (the shallow color's hue as its
    // transmittance), turquoise over sand)
    // (water_unify 0, Jak 1: the game's own sea is the body, as the game drew it, untinted: its
    // sea is a bright turquoise, twice our body's brightness, and the rule at the end of this block
    // ("the game's picture shows where it's brighter than our water") let it through all over the
    // sea, with our dark body left in the darkest bands of its texture as smudges that crawled
    // with it, and of the reflections only the parts brighter than the game's sea, as loose bars.
    // tune_water_dbg 80: the other body, test)
    float w_unify = abs(tune_water_dbg - 80.0) < 0.5 ? 1.0 - step(0.5, water_unify) : water_unify;
    // (but not where the game's picture is black there: from high up, past the edge of its sea's
    // tiles, it draws a black plane with a depth far behind (the lake inland of Sandover, a piece of
    // the horizon at Rock Village), which became a near-black shape with a hard edge. The far sea's
    // tone there: our body in the fog, about the share of it the game's own far sea takes. Pure black
    // only: the game's sea stays above it, its darkest bands at midnight too. tune_water_dbg 83: off)
    if (water_unify < 0.5 && abs(tune_water_dbg - 83.0) > 0.5) {
      float w_black = 1.0 - smoothstep(0.004, 0.02, max(c.r, max(c.g, c.b)));
      c = mix(c, mix(body, fog_color, 0.85 * smoothstep(60.0 * 4096.0, 450.0 * 4096.0, z)), w_black);
    }
    // (and as the sun goes down the game's sea, already its night's royal blue at 19h, lay to a hard
    // line under our sunset: it takes the low sky's hue there, and mirrors more of it (rsky below).
    // tune_water_dbg 89: as before)
    float w_dusk = water_unify < 0.5 && abs(tune_water_dbg - 89.0) > 0.5 ? dusk * (1.0 - clouds.w) : 0.0;
    if (w_dusk > 0.0) {
      vec3 low = sky_color(normalize(fwd_view + up_view * 0.2));
      c = mix(c, luma(c) * min(low / max(luma(low), 1e-3), vec3(2.0)), WATER_DUSK_HUE * w_dusk);
    }
    vec3 wc = mix(body, c, clear_water * 0.3 * w_unify + (1.0 - w_unify));
    if (!w_old_clear && !pond_here) {
      vec3 trans = water_shallow_color / max(max(water_shallow_color.g, water_shallow_color.b), 1e-3);
      wc = mix(c, mix(body, c * mix(vec3(1.0), trans, 0.7), clear_water * 0.5), w_unify);
    }

    // reflection. Far away: the screen where the reflected ray vanishes (sky, distant hills).
    // Near: trace the ray through the depth buffer (which has no water) to catch nearby things.
    // (a wave tilted toward the eye reflects a ray going down: it'd see the sea itself or the
    // rock, dark blots on the water. Kept just over the horizon, it sees the sky low down)
    // (near the horizon the calm mirror ray itself rises less than that: every ray of the last few
    // rows under the horizon was lifted to the same height, one sky pixel, a flat band without
    // ripples along the far sea. There the floor is half the calm ray's rise)
    vec3 re = r;
    float re_up = dot(re, up_view);
    float re_floor = tune_water_env_floor > 0.5 ? min(0.03, 0.5 * max(-dot(vdir, up_view), 0.0) + 0.002) : 0.03;
    if (re_up < re_floor) {
      re = normalize(re + up_view * (re_floor - re_up));
    }
    vec3 refl = w_old_sky ? fog_color : mix(fog_color, sky_color(re), 1.0 - clouds.w);
    vec2 refl_uv = vec2(-1.0);  // where on screen the env sample was read (x < 0: not the scene)
    vec2 ssr_uv = vec2(-1.0);   // ...and the traced one
    vec3 env_dbg = vec3(0.0);
    vec3 env_sky = refl;
    // (the picture's share in the env sample read below: the rest is the world's own tone, see there)
    // (tune_water_dbg 77, 75: as without the copy before the sprites, Jak 1 and 2 and the night)
    float fx_mip = abs(tune_water_dbg - 77.0) < 0.5 || abs(tune_water_dbg - 75.0) < 0.5 ? 0.0 : fx_day;
    float env_keep = 1.0;
    float env_up = 1.0;  // (...and of that, what the top row's sample holds against the sky above it)
    bool env_old = w_old_sky || abs(tune_water_dbg - 72.0) < 0.5;  // (test: the picture's edge stretched, as before)
    // the ray's vanishing point: in the picture it is read there, as before. Past the picture's
    // sides, above its top or behind the camera there is nothing to read
    vec2 raw_uv = re.z > 1e-3 ? 0.5 * vec2(proj.z * re.x, proj.w * re.y) / re.z + 0.5 : vec2(-1.0);
    float env_top = proj.w * up_view.y > 0.0 ? 1.0 : -1.0;  // (which way the picture's y runs: +1 up)
    // (its bearing, level and of unit length, and its rise over it: the tangent of its elevation)
    vec3 env_h = re - up_view * dot(re, up_view);
    float env_hl = max(length(env_h), 1e-4);
    env_h /= env_hl;
    float env_tr = dot(re, up_view) / env_hl;
    float env_ey = 0.99 * env_top;  // (the picture's top row, in clip space)
    float env_den = proj.w * up_view.y - env_ey * up_view.z;
    if (re.z > 1e-3 && (env_old || (raw_uv.x > 0.0 && raw_uv.x < 1.0 &&
                                    (raw_uv.y - 0.5) * env_top < 0.5))) {
      env_dbg.g = 1.0;
      vec2 env_uv = clamp(raw_uv, vec2(0.002), vec2(0.998));
      refl = texture(tex_T0, env_uv).rgb;
      refl_uv = env_uv;
      // (where that lands on the water, the sky's color there instead)
      float ed = texture(tex_T3, env_uv).r;
      float efd = texture(tex_T6, env_uv).r;
      if (ed <= 1e-7) {
        refl = mix(refl, env_sky, water_own_sky(env_uv));  // (where the sky shown is ours: ours)
      } else if (abs(tune_water_dbg - 92.0) > 0.5 && abs(tune_water_dbg - 93.0) > 0.5) {
        // (what stands far nearer the camera than the water, a palm's leaf over Jak, isn't what the
        // water there mirrors: its shape lay out at sea and went along with the camera.
        // tune_water_dbg 92: as before, 93: this and the calm mirror both)
        float solid = smoothstep(0.3, 0.55, view_z(ed) / z);
        refl = mix(env_sky, refl, solid);
        if (solid < 0.5) {
          refl_uv = vec2(-1.0);  // (the sky's: not in that leaf's shade)
        }
      }
      bool env_near = texture(tex_T5, vec3(env_uv, 1.0)).r > ed + 1e-7;
      if ((env_near || (efd > 1e-7 && abs(efd - ed) < 1e-7)) && abs(tune_water_dbg - 12.0) > 0.5) {
        // (landed on the game's far ocean only, and no sky over it below: its own fogged picture
        // stays, close to the haze around it. The flat fog color there drew light/olive blocks the
        // shape of the far tiles that rise over the horizon, desert coast by day. The fog color is
        // still the fallback over the near ocean. tune_water_dbg 52: fog color everywhere, as before)
        // (the sky's own color there by day, not the fog's: the desert's dusty fog, Haven's grey, drew
        // a dull band where the reflected ray meets the sea)
        if (env_near || abs(tune_water_dbg - 52.0) < 0.5) {
          refl = w_old_sky ? fog_color : mix(fog_color, sky_color(re), 1.0 - clouds.w);
        }
        refl_uv = vec2(-1.0);
        env_dbg.r = 1.0;
        // (the game's far ocean rises a little toward the horizon, so a ray just over level still
        // lands on the sea: lift it, a step at a time, to the first sky over the sea's edge. The fog
        // color there drew a flat band ~10 rows tall where the near ocean starts, Spargus 18h)
        for (int k = 1; k <= 6 && tune_water_env_lift > 0.5; k++) {
          vec3 rk = normalize(re + up_view * (0.004 * float(k)));
          if (rk.z <= 1e-3) {
            break;
          }
          vec2 kuv = clamp(0.5 * vec2(proj.z * rk.x, proj.w * rk.y) / rk.z + 0.5, vec2(0.002), vec2(0.998));
          float kd = textureLod(tex_T3, kuv, 0.0).r;
          float kfd = textureLod(tex_T6, kuv, 0.0).r;
          if (!(textureLod(tex_T5, vec3(kuv, 1.0), 0.0).r > kd + 1e-7 || (kfd > 1e-7 && abs(kfd - kd) < 1e-7))) {
            refl = textureLod(tex_T0, kuv, 0.0).rgb;
            if (kd <= 1e-7) {
              refl = mix(refl, env_sky, water_own_sky(kuv));
            }
            refl_uv = kuv;
            env_dbg.r = 0.5;
            break;
          }
        }
        // (Jak 1 as the sun goes down: that far ocean is fogged in the game's pink, a flat band of it
        // along the horizon under our orange sky)
        refl = mix(refl, env_sky, w_dusk);
      }
      env_dbg.b = env_uv.y;
      // (toward the picture's sides the sample gives way to the world's tone: at the edge it
      // would cut off, and what stood in for it before, the edge's pixels stretched, slid over
      // the water with every turn of the camera)
      // (not the sky's own color that stands in where the ray lands on the near sea: that is
      // the world's already)
      if (!env_old && (refl_uv.x >= 0.0 || !env_near)) {
        env_keep = water_side_fade(raw_uv.x);
      }
    } else if (!env_old) {
      // Out of the picture. The old sample clamped the vanishing point to the picture's edge, x and
      // y apart: over the near water (its rays point 30-50 degrees up, far above the top edge) it
      // read the top row at a wrong bearing, and toward the corners one pixel for a whole side of
      // the water: streaks and patches that slid sideways as the camera turned, most at the left
      // and right. Now along the ray's own bearing (its meridian in the world, the same whichever
      // way the camera faces), lowered to the picture's top row: what stands there is taken to go
      // on upwards, as before, up to 40-70 degrees over the row. Blurred along the row by how
      // far above it the ray points, and given up toward the picture's sides. The rest: the
      // world's tone below.
      env_keep = 0.0;
      float te = abs(env_den) > 1e-4 ? (env_ey * env_h.z - proj.w * env_h.y) / env_den : 1e9;  // the top row's rise there
      vec3 de = env_h + up_view * te;
      if (de.z > 1e-3 && te < env_tr) {
        vec2 euv = vec2(0.5 * proj.z * de.x / de.z + 0.5, 0.5 * env_ey + 0.5);
        env_keep = water_side_fade(euv.x);
        float up_k = water_top_reach(env_tr, te);
        float ed = textureLod(tex_T3, euv, 0.0).r;
        float efd = textureLod(tex_T6, euv, 0.0).r;
        bool e_far = efd > 1e-7 && abs(efd - ed) < 1e-7;
        // (the sea there, under the horizon: over it the sky, whose color refl holds already.
        // The far sea's fogged picture, read there before, drew the water seen from above dark
        // in its upper half, to a line. Where the far sea rises over the horizon: its picture)
        bool e_sea = textureLod(tex_T5, vec3(euv, 1.0), 0.0).r > ed + 1e-7 || (e_far && te < 0.01);
        if (env_keep > 0.0 && up_k > 0.0 && !e_sea) {
          float sp = min(0.25 * (env_tr - te), 0.12);
          vec2 suv = vec2(clamp(euv.x, 0.5 * sp, 1.0 - 0.5 * sp), euv.y);
          vec3 pic = vec3(0.0);
          if (fx_mip > 0.0) {
            // (the copy before the sprites has mips: one read as wide as it takes, no noise. Twice
            // the sample's own width: the wider, the less it changes as the camera turns)
            pic = textureLod(tex_T23, vec3(suv, 0.0), log2(max(2.0 * sp / texel.x, 1.0))).rgb;
          } else {
            float bj = hash1(noise_px() + fract(haze.w * 7.0) * 61.0 + 3.0);
            for (int k = 0; k < 4; k++) {
              vec2 bo = vec2((float(k) + bj) * 0.5 - 1.0, -0.5 * env_top * fract(float(k) * 0.618 + bj));
              pic += textureLod(tex_T0, clamp(suv + bo * sp, vec2(0.002), vec2(0.998)), 0.0).rgb * 0.25;
            }
          }
          // (the sky too: a far backdrop, Haven's great walls, is drawn as sky, without depth)
          if (ed <= 1e-7) {
            pic = mix(pic, env_sky, water_own_sky(suv));  // (where the sky shown is ours: ours)
          } else if (abs(tune_water_dbg - 92.0) > 0.5 && abs(tune_water_dbg - 93.0) > 0.5) {
            pic = mix(env_sky, pic, smoothstep(0.3, 0.55, view_z(ed) / z));  // (what hangs before the camera, as above)
          }
          refl = pic;
          env_up = up_k;
          // (the far sea's fogged picture: not shaded, as in the picture; nor what hangs before the camera)
          refl_uv = e_far || (ed > 1e-7 && view_z(ed) < 0.42 * z) ? vec2(-1.0) : suv;
        }
      }
    }
    // (and those last rows' ray lands on the game's own horizon, a dark pixel: the sky's color, as much
    // as the sky shown is ours. Not a test of clouds.x in the if: it cost the water's program registers)
    if (water_unify > 0.5 && abs(tune_water_dbg - 88.0) > 0.5) {
      refl = mix(refl, env_sky, (1.0 - smoothstep(0.002, 0.005, -dot(vdir, up_view))) * min(clouds.x, 1.0) * (1.0 - clouds.w));
      // (Jak II as the sun goes down: no copy of the game's sky to tell it by (water_own_sky), so the
      // far sea mirrored the game's own, already blue, a saturated strip under our dusk sky. Far off
      // only: nearer the picture may be Haven's walls. tune_water_dbg 88: as before)
      refl = mix(refl, env_sky, smoothstep(500.0 * 4096.0, 1500.0 * 4096.0, z) * dusk * step(sky_copy, 0.5) *
                                    min(clouds.x, 1.0) * (1.0 - clouds.w));
    }
    vec3 ssr = refl;
    float ssr_hit = 0.0;
    // (out to tune_water_ssr_far: a harbour's far shore, 60-150 m off, mirrored in the flat water at
    // dusk and night; the march's steps grow with the distance, 32 of them still reach ~500 m)
    float ssr_far = max(tune_water_ssr_far, 80.0) * 4096.0;
    // far off the view grazes the water: a ripple tilted a degree toward the eye sent the ray down
    // into the sea and nothing was found. There the march follows the calm surface's mirror ray
    // (a planar mirror) and the ripples bend the picture it finds instead
    vec3 rs = normalize(mix(r, reflect(vdir, up_view), mirror_k));
    bool hiz = hiz_levels > 0 && !(abs(tune_hiz_dbg - 1.0) < 0.5 && tex_coord.x < 0.5);
    bool hiz_ran = hiz && z < tune_hiz_range_m * 4096.0;
    if (hiz_ran) {
      // (post.hiz: a tile at a time through the depth pyramid, 5x the old march's reach)
      vec2 huv;
      if (hiz_trace(p, r, z, tune_hiz_len_m * 4096.0,
                    hash1(noise_px() + fract(haze.w * 7.0) * 61.0), huv) > 0.5 &&
          !refl_backface(huv, r)) {
        // (a hit on a surface's back, a dock's or a crate's top seen from below, mirrored the top
        // the screen shows there: rejected as for metal and glass, the march below looks on)
        vec2 edge = min(huv, 1.0 - huv);
        ssr_hit = water_side_fade(huv.x) * smoothstep(0.0, 0.15, edge.y) *
                  (1.0 - smoothstep(0.75 * tune_hiz_range_m * 4096.0, tune_hiz_range_m * 4096.0, z));
        ssr = abs(tune_hiz_dbg - 2.0) < 0.5 ? vec3(1.0, 0.0, 1.0) : texture(tex_T0, huv).rgb;
        ssr_uv = huv;
      }
    }
    // (where the Hi-Z trace found nothing, the old march still looks: Haven port 18h, the near water
    // behind the dock reflected ragged pale patches of sky where the quay's houses stand; the march
    // (the calm mirror ray, further out) finds them)
    if (z < ssr_far && (!hiz_ran || (ssr_hit == 0.0 && tune_water_hiz_fallback > 0.5))) {
      float step_len = 0.25 * 4096.0 + z * 0.01;
      // start each pixel's march a little further along (the TAA averages the steps away: no
      // staircase where the reflection meets what it reflects)
      vec3 q = p + rs * step_len * hash1(noise_px() + fract(haze.w * 7.0) * 61.0);
      for (int i = 0; i < 32; i++) {
        q += rs * step_len;
        step_len *= 1.12;
        if (q.z <= 0.0) {
          break;  // came back toward the camera
        }
        vec2 quv = 0.5 * vec2(proj.z * q.x, proj.w * q.y) / q.z + 0.5;
        if (quv.x < 0.0 || quv.y < 0.0 || quv.x > 1.0 || quv.y > 1.0) {
          break;
        }
        float sd = texture(tex_T3, quv).r;
        float sfd = texture(tex_T6, quv).r;
        if (sd <= 1e-7 || (sfd > 1e-7 && abs(sfd - sd) < 1e-7)) {
          continue;  // sky, clouds or the sea itself: not a reflector
        }
        float scene_z = view_z(sd);
        // (not what stands between the camera and the water, the rock Jak's on: a wave tilted
        // toward the eye sent the ray back into it, dark blots on the sea)
        // (the mirror's: only a little nearer, a far quay rises 2-5 m behind the water's edge)
        if (scene_z < mix(z * 0.97, z - 0.5 * 4096.0, mirror_k)) {
          continue;
        }
        if (q.z > scene_z && q.z - scene_z < step_len + 4096.0) {
          // home in on where the ray meets the surface (halving the last step)
          vec3 lo = q - rs * step_len / 1.12;
          vec3 hi = q;
          for (int k = 0; k < 5; k++) {
            vec3 mid = (lo + hi) * 0.5;
            vec2 muv = 0.5 * vec2(proj.z * mid.x, proj.w * mid.y) / mid.z + 0.5;
            if (mid.z > view_z(texture(tex_T3, muv).r)) {
              hi = mid;
            } else {
              lo = mid;
            }
          }
          quv = 0.5 * vec2(proj.z * hi.x, proj.w * hi.y) / hi.z + 0.5;
          if (refl_backface(quv, rs)) {
            continue;  // (its back, as in the Hi-Z trace above: the ray goes on)
          }
          // fade toward the screen's edges, wider at the top (where the reflected ray leaves the
          // picture it ends in a hard line otherwise)
          vec2 edge = min(quv, 1.0 - quv);
          ssr_hit = water_side_fade(quv.x) * smoothstep(0.0, 0.15, edge.y) *
                    (1.0 - smoothstep(ssr_far * mix(0.625, 0.8, mirror_k), ssr_far, z));
          // (the mirror's picture wobbled by the ripples, mostly sideways)
          quv = clamp(quv + clamp(slope * vec2(0.15, 0.06), -0.015, 0.015) * mirror_k * calm, 0.001, 0.999);
          ssr = texture(tex_T0, quv).rgb;
          ssr_uv = quv;
          break;
        }
      }
    }
    // (the reflected scene as the composite shows it there: in the sun's shade, occluded)
    if (water_shaded) {
      if (ssr_hit < 0.99 && refl_uv.x >= 0.0) {
        refl *= water_scene_shade(refl_uv);
      }
      if (ssr_hit > 0.01 && ssr_uv.x >= 0.0) {
        ssr *= water_scene_shade(ssr_uv);
      }
    }
    // (the sky over what the top row's sample holds, see there)
    refl = mix(env_sky, refl, env_up);
    // And where the picture has nothing to say on the ray's own bearing, the world's tone: the
    // scene at the ray's height on four bearings across the picture and at its nearest side
    // (above the picture: its top row there, as above). Read wide, 7% of the picture a tap, from
    // the Hi-Z's tiles and the mips of the copy before the sprites, in the water's own shade.
    // A whole row's average hardly changes as the camera turns, and it is what the picture's own
    // samples come to at its sides: nothing slides
    // (Without that copy, Jak 1 and 2 and the night: the picture itself at one point of each
    // tap's width, another every frame, which the TAA averages to the same blur. The fog's color
    // stood for what stands there: by day a pale blue patch at both sides of Haven's port in
    // Jak 2, beside the dark houses the water mirrors. tune_water_dbg 77: this where the copy is,
    // 75: and with the fog's color, tests)
    if (!env_old && env_keep < 0.99 && ssr_hit < 0.99) {
      vec4 acc = vec4(env_sky, 1.0) * 0.03;
      if (hiz_levels > 0) {
        int lv = min(5, hiz_levels - 1);
        ivec2 ls = max(ivec2(hiz_size) >> lv, ivec2(1));
        vec3 fh = normalize(vec3(0.0, 0.0, 1.0) - up_view * up_view.z);
        vec3 fr = cross(up_view, fh);
        float pic_k = smoothstep(0.0, 0.08, fx_mip);
        float shade_k = 1.0 - shadow_strength * k_water_shade * wsh;
        // (the bearings next to the ray's own count more: past the picture's right side mostly its
        // right; in half widths of the picture)
        float ar = clamp(dot(env_h, fr) / max(dot(env_h, fh), 0.05) * abs(proj.z), -1.5, 1.5);
        float mipw = log2(max(0.07 / texel.x, 1.0));
        bool pic_pt = pic_k < 1.0 && abs(tune_water_dbg - 75.0) > 0.5;
        float pic_j = pic_pt ? pixel_angle() * 0.15915 : 0.0;
        for (int i = 0; i < 5; i++) {
          // (four across the picture, and the picture's nearest to the ray's own bearing: its side,
          // for a ray that left past it, so that what fades at the side fades into its like)
          float ai = i < 4 ? (float(i) - 1.5) * 0.425 : clamp(ar, -1.0, 1.0);
          vec3 h = normalize(fh + fr * (ai / abs(proj.z)));
          float tu = min(env_tr, abs(env_den) > 1e-4 ? (env_ey * h.z - proj.w * h.y) / env_den : 1e9);
          vec3 de = h + up_view * tu;
          if (de.z <= 1e-3) {
            continue;
          }
          vec2 tuv = 0.5 * vec2(proj.z * de.x, proj.w * de.y) / de.z + 0.5;
          float tw = step(-0.5, (tuv.y - 0.5) * env_top) / (1.0 + 2.25 * (ai - ar) * (ai - ar));
          if (i < 4) {
            tw *= smoothstep(0.0, 0.1, min(tuv.x, 1.0 - tuv.x));
          } else {
            tw *= 1.5;
            tuv.x = clamp(tuv.x, 0.06, 0.94);
          }
          if (tw <= 0.0) {
            continue;
          }
          // (the sky, or under the horizon the sea: over that the sky's own color, as on the
          // ray's own bearing)
          float tile_z = texelFetch(tex_T29, clamp(ivec2(tuv * hiz_size) >> lv, ivec2(0), ls - 1), lv).r;
          bool open = tile_z > 1e29;
          vec3 pic = open ? env_sky : fog_color;
          if (pic_pt && !(open && tu < 0.01)) {
            vec2 jt = vec2(fract(pic_j + 0.618 * float(i)), fract(pic_j * 7.0 + 0.382 * float(i))) - 0.5;
            pic = textureLod(tex_T0, clamp(tuv + jt * 0.07 * vec2(1.0, texel.y / texel.x), 0.0, 1.0), 0.0).rgb;
          }
          if (pic_k > 0.0 && !(open && tu < 0.01)) {
            pic = mix(pic, textureLod(tex_T23, vec3(tuv, 0.0), mipw).rgb, pic_k);
          }
          if (open) {
            pic = mix(pic, env_sky, water_own_sky(tuv));  // (where the sky shown is ours: ours)
          } else if (abs(tune_water_dbg - 92.0) > 0.5 && abs(tune_water_dbg - 93.0) > 0.5) {
            pic = mix(env_sky, pic, smoothstep(0.3, 0.55, tile_z / z));  // (what hangs before the camera)
          }
          acc += vec4(mix(env_sky, pic * (open ? 1.0 : shade_k), water_top_reach(env_tr, tu)), 1.0) * tw;
        }
      }
      refl = mix(acc.rgb / acc.a, refl, env_keep);
    }
    if (abs(tune_water_dbg - 73.0) < 0.5) {
      env_dbg = vec3(1.0 - env_keep, 1.0 - env_up, ssr_hit);
    }
    // what the screen doesn't have: traced through the levels (near water only, it's costly)
    // (faded out from 150 to 200 m, no seam)
    refl = reflection_with_rt(p, r, refl, ssr, ssr_hit, 400.0 * 4096.0,
                              1.0 - smoothstep(150.0 * 4096.0, 200.0 * 4096.0, z));
    float rw = clamp(fresnel * 1.2 + (w_old_sky ? 0.0 : WATER_SKY_MIN), 0.0, 1.0);
    // (grazing, the water mirrors nearly all of the sky: the reflection's strength setting gives
    // way there, so the far sea takes the low sky's color at sunset, not the body's dark teal)
    float rws = w_old_sky ? water_strength
                          : mix(water_strength, max(water_strength, 1.0), WATER_GRAZE * pow(1.0 - facing, 3.0));
    // (where the game's own sea is the body, Jak 1: the sky's share of the mirror kept low. Its
    // turquoise is the look there, and a sea that mirrors the pale low sky in full goes milky a
    // few meters out. What the traced ray finds, rocks, the shore, an island, mirrors in full.
    // tune_water_dbg 82: the sky in full too, test)
    // (w_dusk worked out again: a value kept from up there to here takes a register from every pixel of
    // the water's program, and on NVIDIA one too many costs it a third of its speed)
    float rsky = abs(tune_water_dbg - 82.0) < 0.5 ? 1.0
        : mix(mix(WATER_GAME_SKY, WATER_DUSK_SKY, abs(tune_water_dbg - 89.0) < 0.5 ? 0.0 : dusk * (1.0 - clouds.w)), 1.0, w_unify);
    wc = rt_mode == 3 ? refl : mix(wc, refl, rw * rws * mix(rsky, 1.0, ssr_hit));
    if (abs(tune_water_dbg - 3.0) < 0.5) {
      wc = body;  // (test: no reflection)
    }
    if (abs(tune_water_dbg - 5.0) < 0.5) {
      wc = vec3(ssr_hit, z / ssr_far, fresnel);  // (test: the traced reflection's hits, distance, fresnel)
    }
    if (abs(tune_water_dbg - 6.0) < 0.5) {
      wc = vec3(ssr_hit * 4.0, mirror_k * 4.0, 0.0);  // (test: hits red, the far mirror's share green)
    }
    if (abs(tune_water_dbg - 8.0) < 0.5) {
      wc = vec3(clamp(water_y / 4096.0 - 8.0, 0.0, 1.0), shade * 0.5, clamp(length(slope) * 0.5, 0.0, 1.0));
    }
    if (abs(tune_water_dbg - 9.0) < 0.5) {
      wc = vec3(water_deep ? 1.0 : 0.0, near_fade, clamp(fresnel, 0.0, 1.0));
    }
    if (abs(tune_water_dbg - 10.0) < 0.5 || abs(tune_water_dbg - 73.0) < 0.5) {
      wc = env_dbg;
    }
    if (abs(tune_water_dbg - 11.0) < 0.5) {
      wc = refl;
    }
    if (abs(tune_water_dbg - 13.0) < 0.5) {
      // (test: red the pond rule, green the surface's height about 9 m (0.5 at 9 m, +-1 m), blue deep)
      wc = vec3(pond_here ? 1.0 : 0.0, clamp(0.5 + (water_y / 4096.0 - 9.0) * 0.5, 0.0, 1.0),
                water_deep ? 1.0 : 0.0);
    }
    if (abs(tune_water_dbg - 14.0) < 0.5) {
      wc = vec3(clamp(fresnel, 0.0, 1.0));  // (test: the fresnel alone, grey: a colored view's grade bends one channel)
    }
    if (abs(tune_water_dbg - 15.0) < 0.5) {
      wc = vec3(clamp(length(slope) * 0.5, 0.0, 1.0));  // (test: the ripples' slope, grey)
    }
    if (abs(tune_water_dbg - 18.0) < 0.5) {
      // (test: the sun's shade on the water red, on the reflected scene green)
      wc = vec3(wsh, 1.0 - water_scene_shade(ssr_hit > 0.5 ? ssr_uv : refl_uv), 0.0);
    }

    // the lamps on the water at night: each one's image drawn out by the waves into a shimmering
    // column toward the eye (a harbor at night); it reaches much further than the lamp's light
    float lamp_night = max(night_dark.x, clouds.w);
    if ((light_count > 0 || spot_count > 0) && lamp_night > 0.0 && abs(tune_water_dbg - 1.0) > 0.5) {
      vec3 lsum = vec3(0.0);
      for (int i = 0; i < light_count; i++) {
        vec3 tl = light_pos[i].xyz - p;
        float d = length(tl);
        vec3 h = normalize(tl / max(d, 1.0) - vdir);
        float nh = max(dot(n, h), 0.0);
        // (cost: the column's lobes are tight, under nh 0.9 both terms are < 2e-4 of the lamp's
        // color: no pows, no shadow-map taps there. On the hover bike in Haven's harbor at 22h the
        // lamps, headlights and far glows took 1.8 of the composite's 6.3 ms at 960x540)
        if (nh < lamp_cull) {
          continue;
        }
        float sp = pow(nh, 500.0) * 5.0 + pow(nh, 70.0) * 0.2;
        float rr = d / max(light_pos[i].w, 4096.0);
        // (not a lamp behind the canal's wall: its light never reaches this water, so it has no
        // image on it. The SSR test below misses it when the reflected ray climbs the wall off the
        // top of the screen: a soft white blob on dark canal water at 22h, none in vanilla)
        // (its weight and the map's share as on land: eased in and out, never on or off at once)
        int ls = tune_water_lamp_map > 0.0 && light_shadow > 0.0 ? lamp_map_slot(i) : -1;
        if (ls >= 0 && sp > 0.001) {
          vec3 wsh = lamp_shadow_of(i);
          sp *= 1.0 - tune_water_lamp_map * wsh.x * wsh.z *
                          (1.0 - lamp_map_lit(i, ls, view_to_world * p + cam_pos, view_to_world * up_view, 0.5));
        }
        lsum += light_color[i].rgb * light_share[i].x * sp / (1.0 + 0.04 * rr * rr);
      }
      for (int i = 0; i < spot_count; i++) {
        vec3 tl = spot_pos[i].xyz - p;
        float d = length(tl);
        vec3 l = tl / max(d, 1.0);
        vec3 h = normalize(l - vdir);
        float nh = max(dot(n, h), 0.0);
        // only toward where the headlight points (seen from the front it's blinding, from behind dark)
        float facing_us = smoothstep(0.3, 0.8, dot(-l, spot_dir[i].xyz));
        if (nh < lamp_cull || facing_us <= 0.0) {
          continue;  // (cost, as the lamps' above)
        }
        lsum += vec3(1.0, 0.93, 0.8) * (pow(nh, 500.0) * 6.0 + pow(nh, 70.0) * 0.25) * facing_us *
                spot_pos[i].w / (1.0 + d * d / (60.0 * 60.0 * 4096.0 * 4096.0));
      }
      // (not where the reflected ray meets a wall first: a lamp behind it can't be seen in the water;
      // and a soft ceiling, or a few close lamps burn a white hole in calm water)
      lsum *= 1.0 - 0.9 * ssr_hit;
      lsum /= 1.0 + max(lsum.r, max(lsum.g, lsum.b));
      wc += lsum * lamp_night * (0.4 + 0.6 * water_strength);
    }
    // the far lights too (across a harbor, the desert's fires by an oasis): thin columns of light
    // broken up by the waves
    // (summed, then hidden where the reflected ray meets a wall first and rolled off like the lamps'
    // columns: in the harbor at night the near ones added up to flat white blocks and wide red and
    // pink bands with hard sides, where vanilla's water is plain dark blue)
    vec3 bsum = vec3(0.0);
    float bwide = mix(90.0, 220.0, tune_beacon_soft);
    // (cost: where the wide lobe nh^bwide * 0.08 is under 1e-4, 0.97 at bwide 220: no pows there)
    float bcull = lamp_cull > 0.0 ? exp(-6.68 / bwide) : 0.0;
    for (int i = 0; i < (abs(tune_water_dbg - 2.0) < 0.5 ? 0 : beacon_count); i++) {
      vec3 l = normalize(beacon_pos[i].xyz - p);
      float nh = max(dot(n, normalize(l - vdir)), 0.0);
      if (nh < bcull) {
        continue;  // (cost, as the lamps' columns)
      }
      float fade = exp(-length(beacon_pos[i].xyz) / (1800.0 * 4096.0));
      bsum += beacon_color[i].rgb * beacon_color[i].w * fade * (pow(nh, 700.0) * 3.0 + pow(nh, bwide) * 0.08);
    }
    if (tune_beacon_soft > 0.0) {
      vec3 soft = bsum * (1.0 - 0.9 * ssr_hit);
      soft = soft / (1.0 + max(soft.r, max(soft.g, soft.b))) * tune_beacon_water;
      bsum = mix(bsum, soft, tune_beacon_soft);
    }
    wc += bsum * (0.4 + 0.6 * water_strength);

    // sun glints: a tight highlight plus a broad sheen toward the sun
    if (sun_dir.w > 0.0) {
      float sr = max(dot(r, sun_dir.xyz), 0.0);
      float glint = pow(sr, 900.0) * 7.0 + pow(sr, 80.0) * 0.25;
      // (the tight highlight broken into glitter and rolled off: looking down at the sea at noon
      // (Jak swimming off Spargus, the camera overhead) the smooth swell made it one solid white
      // oval a sixth of the screen wide, with a dark ring around it; vanilla has none)
      if (tune_water_glint_soft > 0.0) {
        float tight = pow(sr, 900.0) * 7.0;
        // (the glitter's noise turned and warped as the ripples: straight, it repeated every 25.6 m)
        vec2 gw = w_old_warp ? world : mat2(0.8196, -0.5729, 0.5729, 0.8196) * world + wwarp * 0.4;
        float glit = 1.6 * smoothstep(0.1, 0.45, gnoise(gw * 2.5 + vec2(t * 0.8, -t * 0.6))) *
                     smoothstep(-0.2, 0.3, gnoise(gw * 6.0 - vec2(t * 1.1, t * 0.7)));
        // (sharper sparkles where the fine ripples are steep)
        if (!w_old_detail) {
          tight *= 1.0 + 2.0 * WATER_SPARKLE * clamp(length(dslope) * 80.0, 0.0, 1.0);
        }
        float soft = tight * glit / (1.0 + tight * glit);
        glint = mix(tight, soft, tune_water_glint_soft) + pow(sr, 80.0) * 0.25;
      }
      wc += vec3(1.0, 0.93, 0.78) * glint * sun_dir.w * (1.0 - wsh);
    }

    // the moon on the water at night: a path of glitter under it, broken up by the waves (as bright
    // as the moon's lit part and the clear sky allow; copper in an eclipse; not where a wall hides it)
    if (tune_water_moon > 0.0 && clouds.w > 0.01 && sky_sun.w > 0.0) {
      float mr = max(dot(r, sky_sun.xyz), 0.0);
      float mclear = (1.0 - clamp((clouds.y - 0.6) * 2.0, 0.0, 1.0)) * (1.0 - min(weather.x + weather.y, 1.0));
      float mt = pow(mr, 700.0) * 2.0;
      // (broken into glitter and rolled off like the sun's: overhead off Spargus at 22h the moon's
      // tight lobe was one solid white oval an eighth of the screen wide; vanilla has none)
      if (tune_water_moon_soft > 0.0) {
        float mglit = 1.6 * smoothstep(0.1, 0.45, gnoise(world * 2.5 + vec2(t * 0.8, -t * 0.6))) *
                      smoothstep(-0.2, 0.3, gnoise(world * 6.0 - vec2(t * 1.1, t * 0.7)));
        mt = mix(mt, mt * mglit / (1.0 + mt * mglit), tune_water_moon_soft);
      }
      float mg = mt + pow(mr, 90.0) * 0.12 + pow(mr, 24.0) * 0.015;
      vec3 mcol = mix(vec3(0.72, 0.8, 1.0), vec3(0.8, 0.3, 0.16), sky_kind.z);
      wc += mcol * mg * mclear * mix(0.25, 1.0, sky_kind.y) * clouds.w * smoothstep(0.0, 0.08, sky_sun.w) *
            (1.0 - 0.9 * ssr_hit) * tune_water_moon;
    }
    // the drops' splashes, lit like the rain
    if (rain_hits > 0.0) {
      wc = mix(wc, wc * 1.3 + vec3(0.16, 0.17, 0.19) + fog_color * 0.4, min(rain_hits, 1.0) * 0.8);
    }

    // foam where the sea meets the shore, moving with the waves (a still pond has none)
    if (!water_deep && seabed_level && depth_m < 0.8 && !pond_here && abs(tune_water_dbg - 32.0) > 0.5) {
      float wave = 0.5 + 0.7 * gnoise(world * 1.4 + vec2(t * 0.35, -t * 0.2)) +
                   0.35 * gnoise(world * 3.7 - vec2(t * 0.5, t * 0.3));
      float foam = smoothstep(0.8, 0.05, depth_m) * smoothstep(0.25, 0.75, wave + 0.6 - depth_m);
      // (alive: soft bands of foam running up the beach, their fronts bent by noise, a slow surge
      // that grows and thins them)
      if (!w_old_shore && WATER_SHORE_ANIM > 0.0) {
        float run = depth_m * 18.0 + t * 1.6 + gnoise(world * 0.3) * 3.0;
        float band = smoothstep(0.15, 0.85, 0.5 + 0.5 * sin(run));
        float surge = 0.75 + 0.25 * sin(t * 0.45 + gnoise(world * 0.08) * 4.0);
        foam *= mix(1.0, (0.35 + 0.9 * band) * surge, WATER_SHORE_ANIM);
      }
      // (lit as the wake's foam and the runup line on the sand: dimmer at dusk, night-dimmed, shaded
      // by the sun's shadow; the fixed white glowed along every beach after sunset. Never darker than
      // the water it lies on: at sunset the sea mirrors a bright sky, and dim foam drew dark streaks.
      // tune_water_dbg 40: the fixed white, as before)
      vec3 foam_col = vec3(0.92, 0.94, 0.9);
      if (abs(tune_water_dbg - 40.0) > 0.5) {
        foam_col = night_dim(foam_col * (0.35 + 0.65 * clamp(sky_sun.w * 2.5, 0.0, 1.0))) *
                   (1.0 - shadow_strength * k_water_shade * wsh);
        foam_col = max(foam_col, wc * 1.08);
      }
      // (Jak 1: enh_shallows draws the edge's foam; this one lay white over the whole shallows)
      wc = mix(wc, foam_col, foam * (water_unify < 0.5 ? 0.12 : 0.55));
    }
    // a rough sea: greyer under the storm, whitecaps breaking on the crests
    if (sea_state > 0.5) {
      wc = mix(wc, vec3(luma(wc)) * vec3(0.9, 0.97, 1.0), 0.35 * weather2.x * storm_off);
      // (the light through a storm wave's thin crest, the shadowed trough before it)
      wc *= 1.0 + 0.18 * clamp(wave_hi, -1.0, 1.0);
      // (torn foam: fine streaks, not a flat patch)
      float tear = smoothstep(0.1, 0.5, gnoise(world * vec2(3.0, 5.0) + vec2(t * 0.3, 0.0)) * 0.5 +
                                         gnoise(world * 9.0) * 0.25 + 0.25);
      float caps = crest * tear;
      wc = mix(wc, vec3(0.86, 0.9, 0.9) * (0.25 + 0.75 * clamp(sky_sun.w * 2.5, 0.0, 1.0)),
               caps * 0.45 * (1.0 - smoothstep(0.3, 1.2, water_foot)));
    }
    if (wake_foam > 0.0) {
      float lace = smoothstep(0.35, 0.75, gnoise(world * 2.2 + vec2(t * 0.3, 0.0)) * 0.5 + 0.5 +
                              (min(wake_foam, 1.0) - 0.5) * 0.8);
      wc = mix(wc, vec3(0.9, 0.93, 0.92) * (0.35 + 0.65 * clamp(sky_sun.w * 2.5, 0.0, 1.0)),
               lace * min(wake_foam, 1.0) * 0.8);
    }
    // the very edge: the last few cm of water fade into the wet ground beside them (the color of
    // the dry ground nearby, darkened as the shore band below darkens it), no hard line where the
    // sand dips under the water
    float edge_w = w_old_shore ? 0.0 : 0.15;  // (a wider, softer wet edge)
    // (Jak 1: the picture there is the sand itself, wet, enh_shallows: the water's reflection and
    // foam fade into that. The ground's color guessed from taps ended in a grey band with hard sides)
    if (!water_deep && seabed_d > 1e-7 && water_unify < 0.5) {
      wc = mix(texture(tex_T0, uv).rgb, wc,
               smoothstep(0.0, 0.4, depth_real + 0.04 * sin(t * 1.1 + gnoise(world * 0.25) * 6.0)));
    } else if (!water_deep && seabed_d > 1e-7 && depth_m < 0.35 + edge_w && abs(tune_water_dbg - 31.0) > 0.5) {
      float r_uv = clamp(0.8 * 4096.0 * abs(proj.w) * 0.5 / max(z, 1.0), 2.0 * texel.y, 0.06);
      vec3 shore_sum = vec3(0.0);
      float shore_n = 0.0;
      for (int i = 0; i < 8; i++) {
        float a = float(i) * 0.7854 + 0.3;
        vec2 tuv = uv + vec2(cos(a) * texel.x / texel.y, sin(a)) * r_uv * (i % 2 == 0 ? 1.0 : 0.55);
        if (textureLod(tex_T5, vec3(tuv, 1.0), 0.0).r <= textureLod(tex_T3, tuv, 0.0).r + 1e-7) {
          shore_sum += textureLod(tex_T0, tuv, 0.0).rgb;
          shore_n += 1.0;
        }
      }
      if (shore_n > 0.0) {
        // (the waterline breathing a little with the waves)
        float lap_e = w_old_shore || pond_here ? 0.0
            : 0.04 * sin(t * 1.1 + gnoise(world * 0.25) * 6.0);
        float edge = smoothstep(0.0, pond_here ? 0.14 : 0.3 + edge_w, depth_m + lap_e);
        wc = mix(shore_sum / shore_n * vec3(0.6, 0.6, 0.62), wc, edge);
      }
    }
    // a puddle or a creek's edge where the game draws only the far sea (no near sea there, so no
    // bed seen through it): close by, ringed by ground, it takes that ground's color, darkened,
    // instead of the open sea's deep blue
    // (The ground within 1.5 m on the water's own plane, on a ring of taps turned by the pixel and
    // the frame, and only ground that lies about level and low over the water: a bank. Eight
    // fixed taps on a circle of the screen, counted one by one, drew pale bands in steps with
    // hard edges along every wall the deep water meets, Haven's canals, each the wall's outline
    // moved over, and many meters wide seen at a low angle. The four far taps first, the four
    // near ones only where one of those met something or left the picture: a bank within half
    // the ring is in a far tap's way too, and open water costs half. tune_water_dbg 79: any
    // ground counts, a wall's face too, test)
    if (water_deep && !pond_here && z < 30.0 * 4096.0 && abs(tune_water_dbg - 30.0) > 0.5) {
      bool ring_any = abs(tune_water_dbg - 79.0) < 0.5;
      float ring_a = pixel_angle();
      bool ring_near = false;
      vec3 land_sum = vec3(0.0);
      float land_n = 0.0;
      for (int i = 0; i < 8; i++) {
        if (i == 4 && !ring_near) {
          break;
        }
        float a = float(i) * 1.5708 + ring_a + (i < 4 ? 0.0 : 0.7854);
        vec3 q = p + (right_view * cos(a) + fwd_view * sin(a)) *
                         (k_water_bank_m * 4096.0 * (i < 4 ? 1.0 : 0.5));
        vec2 tuv = q.z > 1e-3 ? 0.5 * vec2(proj.z * q.x, proj.w * q.y) / q.z + 0.5 : vec2(-1.0);
        if (min(tuv.x, tuv.y) < 0.0 || max(tuv.x, tuv.y) > 1.0) {
          ring_near = true;
          continue;
        }
        float td = textureLod(tex_T3, tuv, 0.0).r;
        if (td > 1e-7 && abs(textureLod(tex_T6, tuv, 0.0).r - td) > 1e-7 &&
            textureLod(tex_T5, vec3(tuv, 1.0), 0.0).r <= td + 1e-7) {
          ring_near = true;
          float lw = 1.0;
          if (!ring_any) {
            // (the level's own normal: a wall's face, and a character, which has none, don't count)
            vec4 g = gbuf(tuv);
            float lup = g.a > 0.17 ? dot(normalize((g.rgb * 2.0 - 1.0) * view_to_world), up_view) : 0.0;
            float lh = dot(up_view, view_pos(tuv, td) - p) / 4096.0;
            lw = smoothstep(0.45, 0.8, lup) * (1.0 - smoothstep(0.3, 0.8, lh));
          }
          land_sum += textureLod(tex_T0, tuv, 0.0).rgb * lw;
          land_n += lw;
        }
      }
      if (land_n > 1e-3) {
        float k = smoothstep(0.0, 4.0, land_n) * (1.0 - smoothstep(18.0, 30.0, z / 4096.0)) * 0.7;
        wc = mix(wc, land_sum / land_n * vec3(0.5, 0.56, 0.58), k);
      }
    }
    // the game's effects drawn over the water (foam, splashes, wakes) show through where they're
    // clearly brighter than our water; on a disc lying on the water, anything brighter does
    const vec3 luma = vec3(0.299, 0.587, 0.114);
    // Splashes: the disc a splash "lies" on the water is the game's ripple mesh (skel-generic-ripples,
    // the warp bucket): it redraws the game's own picture there, bent, and writes depth, so with
    // "anything brighter shows" it came out as a flat pale-blue hexagon of the game's water. With the
    // copies around the sprite buckets (T23 before, T24 after, its alpha 1 - the blended sprites'
    // coverage) the sprites are put back over our water as they were drawn over the game's: texture,
    // alpha falloff, foam, drops; the ripple mesh and the game's water under it drop out (our water
    // bends with the rings instead). Lit as the wake's foam: dimmer at dusk. (tune_water_dbg 35: as
    // before; 36: the sprites alone; 38: every sprite dimmed, the first version; 39: foam weight)
    // (not where the game's own water is the body: it is in our water already, its effects with
    // it, and a reflection darker than it is no effect of the game's showing through)
    float over = dot(c, luma) - dot(wc, luma);
    vec3 c_old = mix(wc, water_decal ? max(wc, c) : mix(wc, c, smoothstep(0.06, 0.2, over)), w_unify);
    if (fx_mark > 0.5 && fx_mark < 1.5 && abs(tune_water_dbg - 35.0) > 0.5) {
      // (towards full night the copies stop (EnhancedPost::capture_fx at night 0.999): the old rule
      // takes over by then, no jump mid-splash. Then, and in Jak 2, only the picture before the
      // ripple mesh is there (fx_mark 2): the old rule on it, the mesh still dropped)
      float nb = smoothstep(0.0, 0.08, fx_day);
      vec4 sf1 = textureLod(tex_T23, vec3(uv, 1.0), 0.0);
      vec3 sf0 = textureLod(tex_T23, vec3(uv, 0.0), 0.0).rgb;
      // (not more coverage than the color change allows: some sprites write an alpha that isn't
      // their coverage, and a quad that barely changed the picture let the game's pale water
      // through as a hard-edged rectangle)
      vec3 sdif = abs(sf1.rgb - sf0);
      float keep = max(clamp(sf1.a, 0.0, 1.0), 1.0 - clamp(max(sdif.r, max(sdif.g, sdif.b)) * 4.0, 0.0, 1.0));
      vec3 spr = max(sf1.rgb - sf0 * keep, 0.0);
      float over0 = dot(sf0, luma) - dot(wc, luma);
      vec3 under = mix(wc, sf0, smoothstep(0.06, 0.2, over0));
      // (only the foam is lit by the scene: what the blended sprites covered, and the pale (white, grey)
      // sprites: a splash's spray is additive and reaches past its disc. Coloured light added over the
      // water (a shot, its flash, eco, a lamp's glow, the canal's light beams) keeps the game's strength:
      // dimmed with the foam at dusk it could lose two thirds. Measured: a Peacemaker shot over the port
      // and the Spargus shallows, 12-20.4h, glow within frame noise of "every sprite dimmed" and not below
      // the old rule; tune_water_dbg 38 = every sprite dimmed, 39 = this foam weight)
      float smx = max(spr.r, max(spr.g, spr.b));
      float sat = (smx - min(spr.r, min(spr.g, spr.b))) / max(smx, 1e-3);
      float foam = smoothstep(0.02, 0.15, 1.0 - clamp(sf1.a, 0.0, 1.0));
      foam = max(foam, 1.0 - smoothstep(0.25, 0.55, sat));
      if (abs(tune_water_dbg - 38.0) < 0.5) { foam = 1.0; }
      float lit = mix(1.0, 0.35 + 0.65 * clamp(sky_sun.w * 2.5, 0.0, 1.0), foam);
      vec3 c_new = under * keep + spr * lit;
      // (and kept out of the grade, put back after it at gain 1 as the other effects over water: in
      // the grade the dark canal's lift took the foam's streaks to one solid pink-white blob)
      vec3 e_new = spr * lit;
      float w_new = smoothstep(0.004, 0.03, max(e_new.r, max(e_new.g, e_new.b)));
      vec3 e = mix(fx_w * fx_d, w_new * e_new, nb);
      fx_w = mix(fx_w, w_new, nb);
      fx_d = fx_w > 0.0 ? e / fx_w : vec3(0.0);
      c = mix(c_old, c_new, nb);
      if (abs(tune_water_dbg - 36.0) < 0.5) { c = spr * 4.0; }
      if (abs(tune_water_dbg - 39.0) < 0.5) { c = vec3(foam, clamp(smx * 4.0, 0.0, 1.0), nb); }
    } else {
      c = c_old;
    }
    if (abs(tune_water_dbg - 34.0) < 0.5) { c = wc; }
  } else
#endif
  // (the shore is on dry pixels: it stays in enh_composite_dry, the wet pass discards them)
  if (water_strength > 0.0 && z > 0.0 && z < 90.0 * 4096.0 && abs(tune_water_dbg - 33.0) > 0.5) {
    // the shore: the ground just above the water is wet, darker and a little glossy, its line
    // ragged and breathing with the water (the sea's runs up and down with the waves and leaves
    // a thin line of foam). The water's height: from any water seen within a meter or two.
    // (Jak 1: its sea lies at height 0 everywhere, so by the height alone, and the sand wet less high
    // up. On its flat beaches the band still had color where the search ended, and each tap met the
    // wavy near ocean at another height: hard edges in steps along the shore. tune_water_dbg 90: as
    // before)
    bool wide_shore = water_unify < 0.5 && abs(tune_water_dbg - 90.0) > 0.5;
    float r_uv = clamp(1.8 * 4096.0 * abs(proj.w) * 0.5 / z, 3.0 * texel.y, 0.1);
    float above_water = wide_shore ? (dot(up_view, p) + cam_pos.y) / 4096.0 : 1e9;
    for (int i = 0; i < 12 && !wide_shore; i++) {
      float a = float(i) * 1.0472 + (i >= 6 ? 0.5236 : 0.0);
      vec2 tuv = uv + vec2(cos(a) * texel.x / texel.y, sin(a)) * r_uv * (i >= 6 ? 1.0 : 0.45);
      float twd = textureLod(tex_T5, vec3(tuv, 1.0), 0.0).r;
      if (twd > textureLod(tex_T3, tuv, 0.0).r + 1e-7) {
        above_water = dot(up_view, p - view_pos(tuv, twd)) / 4096.0;
        break;
      }
    }
    if (abs(tune_water_dbg - 45.0) < 0.5 && above_water < 1e8) { c = vec3(0.0, 0.5, 0.0); }
    if (above_water > (wide_shore ? -0.3 : -0.05) && above_water < 1.0) {
      float t = haze.w;
      vec2 wxz = water_world;
      bool still = pond != 0 && abs((dot(up_view, p) + cam_pos.y) / 4096.0 - above_water - 9.0) > 0.4;
      // where the water reaches now (a pond: barely moves; the sea: runs up with the waves)
      float lap = still ? 0.01 + 0.01 * sin(t * 0.7 + gnoise(wxz * 0.5) * 5.0)
                        : 0.05 + 0.07 * (0.5 + 0.5 * sin(t * 1.1 + gnoise(wxz * 0.25) * 6.0));
      if (wide_shore) {
        lap = shore_level(wxz, t);  // (where enh_shallows ends the water)
      }
      float hw = max(above_water - lap, 0.0);
      // how high the sand stays wet (the sea's higher, where the waves have been), ragged
      float reach = (still ? 0.22 : wide_shore ? 0.3 : 0.55) * (0.65 + 0.7 * (gnoise(wxz * 1.6) * 0.5 + 0.5));
      float wet = 1.0 - smoothstep(0.0, reach, hw);
      if (wide_shore) {
        // (as dark at the edge as the sand under the water, drying out softly, no band of its own)
        c *= mix(vec3(1.0), vec3(0.76, 0.75, 0.76), wet);
      } else {
        wet *= wet;
        c = mix(c, c * vec3(0.6, 0.6, 0.62), wet * 0.9);
      }
      // just where the water drew back: a glossy film with the sky in it
      float film = 1.0 - smoothstep(0.0, still ? 0.03 : 0.06, hw);
      c += night_dim(fog_color) * film * 0.07;
      // the sea's runup leaves a thin, broken line of foam
      // (Jak 1: enh_shallows' foam ends there already; this one lay a second white line on the sand)
      if (!still && !wide_shore) {
        float lace = smoothstep(0.1, 0.6, gnoise(wxz * 3.1 + vec2(t * 0.2, 0.0)) * 0.5 + 0.5);
        float line = exp(-sq((above_water - lap) / 0.02)) * lace;
        c = mix(c, vec3(0.9, 0.92, 0.9) * (0.35 + 0.65 * clamp(sky_sun.w * 2.5, 0.0, 1.0)), line * 0.5);
      }
      // (tune_water_dbg 45 paints the shore band magenta, brighter where wetter)
      if (abs(tune_water_dbg - 45.0) < 0.5) { c = vec3(1.0, 0.0, 1.0) * (0.25 + 0.75 * wet); }
    }
  }

  // cutscenes: a real depth of field around what the camera looks at (autofocus on the middle of
  // the screen): each sample counts if its own blur reaches this pixel, and something behind only
  // as far as this pixel's blur, so a sharp face doesn't smear over the blurred background
  if (cine_dof.z > 0.0 && WS_DRY) {
    float fz = cine_dof.x;
    float maxr = cine_dof.z;
    float zc = z > 0.0 ? z : 1e9;
    float coc_c = clamp(abs(1.0 - fz / zc) * 1.2 * cine_dof.y, 0.0, 1.0) * maxr;
    vec3 sum = c;
    float wsum = 1.0;
    float rot = pixel_angle();
    for (int i = 0; i < 24; i++) {
      vec2 o = vogel(i, 24, rot) * maxr;
      float rr = length(o);
      vec2 suv = uv + o * texel;
      float sd = texture(tex_T3, suv).r;
      float sz = sd > 1e-7 ? view_z(sd) : 1e9;
      float coc_s = clamp(abs(1.0 - fz / sz) * 1.2 * cine_dof.y, 0.0, 1.0) * maxr;
      float reach = sz < zc ? coc_s : min(coc_s, coc_c);
      float wgt = clamp(reach - rr + 1.0, 0.0, 1.0);
      sum += texture(tex_T0, suv).rgb * wgt;
      wsum += wgt;
    }
    c = sum / wsum;
    blur = max(blur, coc_c / maxr);
  }

  // light depth of field on the far distance (samples nearer than the pixel are skipped)
  // (not on water: its pixels would blur back in the game's own, two-colored water)
  if (dof.z > 0.0 && cine_dof.z == 0.0 && z > 0.0 && WS_DRY) {
    float coc = smoothstep(dof.x, dof.y, z) * dof.z;
    if (coc > 0.25) {
      vec3 sum = c;
      float wsum = 1.0;
      for (int i = 0; i < 12; i++) {
        vec2 suv = uv + vogel(i, 12, 0.0) * coc * texel;
        float sd = texture(tex_T3, suv).r;
        float sz = sd > 1e-7 ? view_z(sd) : 1e12;
        float w = sz > z * 0.85 ? 1.0 : 0.0;
        sum += texture(tex_T0, suv).rgb * w;
        wsum += w;
      }
      c = sum / wsum;
      blur = max(blur, coc / dof.z);
    }
  }

  // contrast-adaptive sharpen (AMD CAS, simplified), not where we just blurred
  float sharp = WS_WET ? 0.0 : sharpen * (1.0 - blur);  // not on water (raw neighbors)
  if (sharp > 0.0) {
    vec3 n = texture(tex_T0, uv + vec2(0, -texel.y)).rgb;
    vec3 s = texture(tex_T0, uv + vec2(0, texel.y)).rgb;
    vec3 w = texture(tex_T0, uv + vec2(-texel.x, 0)).rgb;
    vec3 e = texture(tex_T0, uv + vec2(texel.x, 0)).rgb;
    vec3 mn = min(c, min(min(n, s), min(w, e)));
    vec3 mx = max(c, max(max(n, s), max(w, e)));
    vec3 amp = sqrt(clamp(min(mn, 1.0 - mx) / max(mx, 1e-4), 0.0, 1.0));
    vec3 wgt = -amp * mix(0.125, 0.2, sharp) * sharp;
    c = clamp((c + (n + s + w + e) * wgt) / (1.0 + 4.0 * wgt), 0.0, 1.0);
  }
  // (the light effects out of the scene: from here on the grade shades what's behind them)
  c = max(c - fx_w * fx_d, 0.0);

  // ambient occlusion and sun shadows
  float ao = WS_WET ? 1.0 : ao_upsample(tex_coord, z);
  // (not on the flames: sprites with no depth of their own, they took the occlusion of the trunk or
  // wall behind them, its dark cool tint, and burned green-blue and dim)
  ao = mix(ao, 1.0, flame_keep);
  // (not on the characters: their see-through cloth (Jak's tunic, scarf) has no depth of its own, it took
  // the occlusion of the legs and arm behind it and looked transparent)
  {
    float ctag = pix_tag;
    ao = mix(ao, 1.0, (ctag > 0.4 && ctag < 0.535) ? 1.0 : 0.0);  // (and their cloth, the 0.52 tag)
  }
  if (ao_debug != 0 || tune_ao_view > 0.5) {
    // (tune_ao_view: the same view from the tuning file, in a running game)
    // right half: distance (grey: log10 of meters / 4, so 1 km = 0.75), sky in blue
    float lm = z > 0.0 ? log(z / 4096.0) / log(10.0) / 4.0 : -1.0;
    color = tex_coord.x > 0.5 ? (z > 0.0 ? vec4(vec3(lm), 1.0) : vec4(0.0, 0.0, 1.0, 1.0)) : vec4(vec3(ao), 1.0);
    return;
  }
  // the surface normal, once: the shadows, the wet ground, the prints, the lights and the
  // reflections all use it
  vec3 surf_n = z > 0.0 ? surface_normal(tex_coord, p) : vec3(0.0, 0.0, -1.0);
  // the same across a meter, for how the sun and the lamps fall on it: the terrain is flat triangles
  vec3 soft_n = z > 0.0 ? soft_normal(tex_coord, surf_n, z) : surf_n;
  // (how much the normal turns inside this pixel: the highlights' specular AA. Out here, where
  // every pixel runs, so the derivatives are defined)
  vec3 n_dx = dFdx(surf_n), n_dy = dFdy(surf_n);
  float n_var = tune_spec_aa * (dot(n_dx, n_dx) + dot(n_dy, n_dy));
  // how much of the sun reaches it (the shadow map's, below): the sand's glints and sheen need it
  float sun_lit = 1.0;
  // (how much of the low sun's sky fill the ground takes, set by the shadow map's test below)
  float gold_w = 1.0;
  // (how much of the sky's light the shade takes back, 0..~0.4, set with the shadow below)
  float shade_fill = 0.0;
  // (how much the low sun's shade below may take at most: never under tune_dusk_floor of the game's color)
  float dusk_floor_w = 0.0;
  // (what the sun's shade left of this ground's light, against the same ground in the sun (1: none):
  // the low sun's floors below never lift the shade past that ground itself)
  float shade_ratio = 1.0;
  if (normal_debug != 0 && z > 0.0) {
    // the level's own normals in color, the depth-rebuilt ones in grey
    // left half: the normals used (level's own in color, depth-rebuilt in grey); right half: the
    // depth-rebuilt ones in color, to compare
    vec3 nn = surf_n;
    bool own = pix_normal.a > 0.17;
    if (tex_coord.x > 0.5) {
      vec3 pr = view_pos(tex_coord + vec2(texel.x, 0), texture(tex_T3, tex_coord + vec2(texel.x, 0)).r);
      vec3 pu = view_pos(tex_coord + vec2(0, texel.y), texture(tex_T3, tex_coord + vec2(0, texel.y)).r);
      nn = normalize(cross(pr - p, pu - p));
      nn = dot(nn, -p) < 0.0 ? -nn : nn;
      own = true;
    }
    vec3 shown = nn * 0.5 + 0.5;
    color = vec4(own ? shown : vec3(dot(shown, vec3(0.33))), 1.0);
    return;
  }
  // (per channel, by the surface's own color (Jimenez's GTAO multi-bounce fit): light bounced
  // between bright walls of a crevice keeps it their color, a deeper sand or sandstone; a grey
  // multiply took them to a muddy grey-brown. Dark surfaces stay as dark)
  if (tune_ao_multibounce > 0.0 && ao < 1.0) {
    vec3 alb = clamp(c, 0.0, 1.0);
    vec3 ka = 2.0404 * alb - 0.3324;
    vec3 kb = -4.7951 * alb + 0.6417;
    vec3 kc = 2.7552 * alb + 0.6903;
    vec3 ao_mb = max(vec3(ao), ((ao * ka + kb) * ao + kc) * ao);
    // (its color only: the fit also gives back light, which lifted the arena at 20h by ~5%: the
    // dark look is deliberate. Brought back to the grey occlusion's brightness)
    ao_mb *= mix(1.0, ao / max(luma(ao_mb), 1e-3), tune_ao_mb_luma);
    c *= mix(vec3(ao), ao_mb, tune_ao_multibounce);
  } else {
    c *= ao;
  }
  // bounced light: where the surroundings hide the sky (the occluded corners, crevices, the foot of
  // a wall) the light comes from them instead, tinted by their color (an orange canyon's shadows go
  // warm, a lawn's corners green). Six taps about a meter around, on the scene as drawn
  if (z > 0.0 && WS_DRY && ao < 0.98) {
    float rad = clamp(0.9 * 4096.0 * proj.z / z * 0.5, 4.0 * texel.x, 0.08);
    vec3 nb = vec3(0.0);
    for (int i = 0; i < 6; i++) {
      float a = float(i) * 1.0472 + 0.4;
      nb += texture(tex_T0, uv + vec2(cos(a), sin(a) * texel.y / texel.x) * rad).rgb;
    }
    nb /= 6.0;
    float nl = dot(nb, vec3(0.3, 0.59, 0.11));
    vec3 tint = clamp(nb / max(nl, 1e-3), 0.0, 2.0);
    float occ = (1.0 - ao) * smoothstep(1200.0 * 4096.0, 200.0 * 4096.0, z);
    c = c * mix(vec3(1.0), tint, 0.45 * occ) + nb * 0.1 * occ;
  }

  // rain: everything darkens a little as it soaks, level ground more (it gets the puddles and
  // reflections further down)
  float wet = 0.0;
  float wet_flat = 0.0;  // level ground, where puddles stay after the rest has dried
  float wet_gloss = 1.0;  // how much of a sheen the rain gives it (wood and walls drink it, tfrag3.frag)
  vec3 wet_n = vec3(0.0);
  // (the streets damp at night without rain, Haven on some nights: town_glow.w holds the
  // night's patches, a whole number, plus how damp, under 1; 0 on a dry night. damp_px: this pixel's)
  float damp_lv = tune_damp > 0.0 ? fract(town_glow.w) * min(tune_damp, 1.0) : 0.0;
  float damp_px = 0.0;
  // (the sky map, post.sky_map: none of the rain under roofs and awnings)
  float rain_open = 1.0;
  if (sky_map.w > 0.0 && z > 0.0 && WS_DRY &&
      (max(weather.w, puddle_level) > 0.0 || tune_sky_map_dbg > 0.5)) {
    rain_open = sky_open(view_to_world * p + cam_pos, view_to_world * surf_n);
  }
  if (tune_sky_map_dbg > 0.5 && z > 0.0) {
    c = mix(c, vec3(1.0 - rain_open, rain_open, 0.0) * max(luma(c), 0.08) * 2.0, 0.7);
  }
  if (tune_probe_dbg > 0.5 && z > 0.0) {
    vec4 pr = probe_at(view_to_world * p + cam_pos, view_to_world * surf_n);
    c = tune_probe_dbg < 1.5 ? vec3(pr.a) * 0.6 : pr.rgb;
  }
  // characters: the wet scenery's look (darker and deeper, the runs, drops glinting 3 cm apart, puddles
  // and splashes on what faces up) is made for rocks and walls seen from a few meters. On a face that
  // fills the screen the drops are blobs: none of it in cutscenes, nor in play with the camera right
  // at them (their own wet look stays: merc2.frag's enh_wet, rain_chars below)
  float rain_wet = rain_open;
  // (tag 0.36, merc2.frag: a hover vehicle, or Jak on one: no rain at all, water.hover_dry)
  bool chr_dry = pix_tag > 0.3 && pix_tag < 0.405;
  if (chr_dry) {
    rain_wet = 0.0;
  }
  if (pix_tag > 0.3 && pix_tag < 0.55) {
    rain_wet *= mix(1.0, tune_rain_chr_movie, movie) *
                smoothstep(tune_rain_chr_near.x * 4096.0, tune_rain_chr_near.y * 4096.0, z);
  }
  if (max(max(weather.w, puddle_level), damp_lv) > 0.0 && z > 0.0 && WS_DRY) {
    wet_n = surf_n;
    {
      vec4 wg = pix_normal;
      float wl = length(wg.rgb * 2.0 - 1.0);
      if (wg.a > 0.83 && wl > 0.985 && wl <= 0.9975) {
        wet_gloss = wl > 0.9925 ? 0.35 : 0.6;
      }
    }
    // (out to the horizon: far away the ground still reads soaked, only the puddles' detail goes)
    wet_flat = smoothstep(0.5, 0.85, dot(wet_n, up_view));
    wet = weather.w * wet_flat * rain_wet;
    // the damp streets: level ground open to the sky, in patches 20-40 m across with ragged edges,
    // which grow with the night's dampness until they join; wet ground as the rain's from here on
    // (darker, deeper, the lamps' highlights), at the patch's own level. Not the characters
    if (damp_lv > 0.0 && wet_flat > 0.0 && !(pix_tag > 0.3 && pix_tag < 0.55) && z < 160.0 * 4096.0) {
      vec3 dw = view_to_world * p + cam_pos;
      // (under a roof it stays dry, as in the rain; the rain's own lookup when it has one)
      float open = sky_map.w <= 0.0 || max(weather.w, puddle_level) > 0.0
                       ? rain_open : sky_open(dw, view_to_world * surf_n);
      vec2 dq = dw.xz / 4096.0 + floor(town_glow.w) * vec2(37.3, 61.7);
      float dn = gnoise(dq * 0.035) + 0.5 * gnoise(dq * 0.11 + 3.7) + 0.2 * gnoise(dq * 0.45 + 9.1);
      float cover = smoothstep(0.0, 0.2, dn - mix(0.25, -0.6, damp_lv));
      damp_px = damp_lv * cover * wet_flat * open * (1.0 - smoothstep(110.0 * 4096.0, 160.0 * 4096.0, z));
      wet = max(wet, damp_px);
      if (abs(tune_damp_dbg - 1.0) < 0.5) {
        c = mix(c, vec3(0.0, 0.3, 1.0), damp_px);
      }
    }
    c *= 1.0 - 0.1 * weather.x - 0.38 * wet;
    // (and deeper in color, as soaked sand and stone are: water in the pores scatters less white.
    // Same luma, only the hue richer: the desert's ground in rain went dark and grey, flat)
    if (tune_wet_deep > 0.0 && wet > 0.0) {
      vec3 dc = c * c;
      dc *= luma(c) / max(luma(dc), 1e-4);
      c = mix(c, dc, min(tune_wet_deep * wet, 1.0));
    }
    // what isn't level ground (grass, bushes, rocks, walls): soaked too, darker and deeper in color,
    // with a wet sheen at grazing angles and drops glinting on it up close
    float wet_side = weather.w * (1.0 - wet_flat) * rain_wet;
    if (wet_side > 0.01) {
      vec3 wq = (view_to_world * p + cam_pos) / 4096.0;
      // (streaks: noise stretched down the slope, where the rain runs off)
      float runs = smoothstep(0.45, 0.75, vnoise3(wq * vec3(1.6, 0.12, 1.6)));
      // (grass and leaves: soaked in shrub.frag already. Twice, and with a wall's sheen on every
      // blade seen from its side, a tuft was a black bush with white edges)
      bool blades = (pix_tag > 0.955 && pix_tag < 0.983) || tie_leaf;
      float side = blades ? tune_wet_leaf : 1.0;
      c = mix(c, c * c * 1.7, 0.5 * wet_side * side);
      c *= 1.0 - (0.22 + 0.18 * runs) * wet_side * side;
      vec3 vd = normalize(p);
      float graze = pow(1.0 - clamp(abs(dot(-vd, wet_n)), 0.0, 1.0), 4.0);
      c += (fog_color * 0.35 + 0.04) * graze * wet_side * wet_gloss * side;
      if (z < 25.0 * 4096.0) {
        vec3 wp = (view_to_world * p + cam_pos) / 4096.0;
        float drop = smoothstep(0.86, 0.97, vnoise3(wp * 38.0)) *
                     (0.5 + 0.5 * sin(weather.z * 3.0 + dot(wp, vec3(17.0, 11.0, 23.0))));
        c += vec3(0.85, 0.9, 1.0) * drop * wet_side * 0.35 *
             (1.0 - smoothstep(10.0 * 4096.0, 25.0 * 4096.0, z));
      }
    }
  }

  // snow lying on the ground: first in patches on level ground, then over everything that faces
  // up as it builds; lit by the light that reached the ground there, bluish in the shade. Not on Jak
  // himself (the prints below are pressed into it)
  if (snow_cover > 0.0 && z > 0.0 && WS_DRY) {
    bool on_jak = player_view.w > 0.0 && length(p - player_view.xyz) < 1.5 * 4096.0 &&
                  dot(p - player_view.xyz, up_view) > 0.25 * 4096.0;
    vec3 sw = (view_to_world * p + cam_pos) / 4096.0;
    float upn = dot(surf_n, up_view);
    // (from the noise's texture: computed, these alone took 600 of the 65,536 instructions NVIDIA
    // links, and with them the whole program didn't fit)
    float n = clamp(0.5 + snow_noise(sw.xz * 0.35) * 0.6 + snow_noise(sw.xz * 1.7 + 3.0) * 0.3 +
                    snow_noise(sw.xz * 7.0 + 9.0) * 0.1, 0.0, 1.0);
    float slope = smoothstep(mix(0.95, tie_leaf ? 0.1 : 0.35, min(snow_cover * 1.5, 1.0)), mix(1.0, 0.6, min(snow_cover * 1.5, 1.0)), upn);
    float th = 1.0 - min(snow_cover * 1.5, 1.2);
    float lie = on_jak ? 0.0 : slope * smoothstep(th, th + 0.2, n);
    // (plants: snow sits on them in clumps, the leaves showing between. One thin veil over all of them
    // turned the tufts, the flowers and the big leaves grey)
    float clump = 1.0;
    if (tie_leaf || (pix_tag > 0.955 && pix_tag < 0.983)) {
      vec2 q = sw.xz + sw.y * vec2(0.45, 0.6);
      clump = 0.5 + snow_noise(q * 7.0) * 0.6 + snow_noise(q.yx * 19.0 + 5.0) * 0.4;
      clump = smoothstep(0.46, 0.6, clump + 0.12 * upn);
    }
    if (tie_leaf) {
      lie *= mix(0.12, 1.0, clump);
    }
    if (pix_tag > 0.955 && pix_tag < 0.983) {
      lie = max(lie * clump, mix(0.15, 0.95, clump) * smoothstep(0.2, 0.65, snow_cover));
      // (the blades' own snow, from the tips down: shrub_grass.vert painted it, the only colorless part)
      lie = max(lie, smoothstep(0.66, 0.86, min(c.r, min(c.g, c.b)) / max(max(c.r, max(c.g, c.b)), 0.02)));
    }
    // (EnhancedSnow's surface is all snow, however little lies yet: with the thin coat's share it came up
    // through the grass as a dark grey slab)
    bool sheet = pix_tag > 0.9495 && pix_tag < 0.9555 && pix_normal.a > 0.83;
    if (sheet) {
      lie = 1.0;
    }
    snow_lie = lie;
    if (lie > 0.0) {
      // (only as bright as the ground's own light allows, a bit over it: snow is whiter than sand,
      // not a lamp. Capped below white so it keeps its shading, grain from the patch noise)
      // (most of it from the daylight alone, so it stays white on dark wood and stone too)
      // (by night the moon is what sky_sun gives: a fifth of it)
      float day = (0.3 + 0.7 * clamp(sky_sun.w * 2.5, 0.0, 1.0)) * (1.0 - 0.8 * night_dark.x);
      // (EnhancedSnow's surface is white already: it keeps its own relief)
      float lc = luma(c);
      float own = sheet ? 1.0 : smoothstep(0.6, 0.78, min(c.r, min(c.g, c.b)) / max(max(c.r, max(c.g, c.b)), 0.02));
      float light = mix(mix(lc * 2.0, 1.05 * day, 0.8) * (0.9 + 0.12 * n), lc * tune_snow_gain * (1.0 - 0.6 * night_dark.x), own);
      // (rolled off toward white, not cut: the full sun left no relief on it)
      light = light > 0.68 ? 0.68 + 0.3 * (1.0 - exp((0.68 - light) / 0.3)) : light;
      light = clamp(light, 0.03, mix(0.92, 0.98, own) * (1.0 - 0.4 * night_dark.x));
      // (blue in the shade, white in the light)
      c = mix(c, mix(vec3(0.80, 0.90, 1.06), vec3(0.98, 0.99, 1.0), smoothstep(0.15, 0.6, light)) * light *
                 mix(vec3(1.0), tune_snow_tint, own), lie * 0.9);
    }
    // the bare ground between the patches is damp from melt: darker, less saturated
    float damp = on_jak ? 0.0 : snow_cover * slope * (1.0 - lie);
    c = mix(c, vec3(luma(c)), 0.35 * damp) * (1.0 - 0.25 * damp);
  }

  // footprints and ruts (left where the game said the ground is soft): pressed into the flat ground
  // around them, not into grass, darker inside with a lighter rim of pushed-up sand, fading over
  // a minute and a half
  if (print_count > 0 && z > 0.0 && z < 60.0 * 4096.0 && WS_DRY) {
    float sandy = (1.0 - smoothstep(1.05, 1.2, c.g / max(c.r, 0.01))) *
                  smoothstep(0.08, 0.2, dot(c, vec3(0.333)));
    vec3 nn = surf_n;
    float level_ground = smoothstep(0.75, 0.9, dot(nn, up_view));
    if (sandy * level_ground > 0.0) {
      vec3 w = view_to_world * p + cam_pos;
      float dent = 0.0, rim = 0.0;
      for (int i = 0; i < print_count; i++) {
        vec3 d = (w - prints[i].xyz) / 4096.0;  // meters
        float kind = print_info[i].y;
        // feet: the ground is at the print; wheels: under the seat
        if (d.y > 0.4 || d.y < (kind > 1.5 ? -2.5 : -0.4) || dot(d.xz, d.xz) > (kind > 1.5 ? 25.0 : 9.0)) {
          continue;
        }
        vec2 f = vec2(sin(prints[i].w), cos(prints[i].w));
        float along = dot(d.xz, f);
        float side = dot(d.xz, vec2(f.y, -f.x));
        float fade = 1.0 - smoothstep(40.0, 90.0, print_info[i].x);
        if (kind > 1.5) {
          // two tracks 1.7 m apart, each piece reaching back to the one before (2 + its length):
          // one solid track, no dashes (a little overlap at both ends hides the joins)
          float seg = max(kind - 2.0, 0.3);
          float t = abs(abs(side) - 0.85);
          float len = smoothstep(-seg - 0.15, -seg + 0.05, along) * (1.0 - smoothstep(0.0, 0.15, along));
          dent = max(dent, (1.0 - smoothstep(0.07, 0.17, t)) * len * fade * 0.8);
          rim = max(rim, smoothstep(0.12, 0.18, t) * (1.0 - smoothstep(0.18, 0.28, t)) * len * fade * 0.5);
        } else {
          // a sole: heel behind, wider toes in front
          float width = mix(0.06, 0.085, smoothstep(-0.1, 0.1, along));
          float e = (along / 0.16) * (along / 0.16) + (side / width) * (side / width);
          dent = max(dent, (1.0 - smoothstep(0.55, 1.0, e)) * fade);
          rim = max(rim, smoothstep(0.9, 1.15, e) * (1.0 - smoothstep(1.15, 1.7, e)) * fade);
        }
      }
      float k = sandy * level_ground * prints_strength;
      // bright sand is over 1 here: brought down to 1 inside the print first, or darkening it
      // still leaves it white
      c = mix(c, min(c, vec3(1.0)), clamp(dent + rim, 0.0, 1.0) * k);
      c *= 1.0 - k * (0.35 * dent - 0.06 * rim * (1.0 - dent));
    }
  }

  // lasting marks: a scorch where an explosion hit flat ground, a small burn where a shot hit
  // anything; black with a broken edge, glowing for a moment, fading away
  if (decal_count > 0 && z > 0.0 && z < 110.0 * 4096.0 && WS_DRY) {
    vec3 w = view_to_world * p + cam_pos;
    float level = smoothstep(0.6, 0.85, dot(surf_n, up_view));
    float soot = 0.0;
    vec3 hot = vec3(0.0);
    for (int i = 0; i < decal_count; i++) {
      vec3 d = (w - decal[i].xyz) / 4096.0;  // meters
      float r = decal[i].w / 4096.0;
      float age = decal_info[i].x;
      int kind = int(decal_info[i].y + 0.5);
      float rr;
      if (kind == 0) {
        if (level <= 0.0 || abs(d.y) > 0.6 + r * 0.12) {
          continue;
        }
        rr = length(d.xz) / r;
      } else {
        rr = length(d) / r;
      }
      if (rr >= 1.3) {
        continue;
      }
      float n = vnoise3(d * (kind == 0 ? 1.4 : 6.0) + float(i) * 1.7);
      float edge = rr + (n - 0.5) * 0.5;
      float fade = kind == 0 ? 1.0 - smoothstep(20.0, 60.0, age) : 1.0 - smoothstep(10.0, 25.0, age);
      soot = max(soot, (1.0 - smoothstep(0.45, 1.0, edge)) * fade * (kind == 0 ? level : 1.0));
      vec3 tint = kind == 2 ? vec3(0.3, 0.6, 1.0) : kind == 3 ? vec3(1.0, 0.7, 0.2) :
                  kind == 4 ? vec3(0.7, 0.2, 1.0) : vec3(1.0, 0.3, 0.05);
      hot += tint * (1.0 - smoothstep(0.2, 0.8, edge)) * exp(-age * (kind == 0 ? 0.9 : 3.0));
    }
    float k = min(fx_detail * 2.0, 1.0);
    c = mix(c, vec3(luma(c)), soot * 0.5 * k) * (1.0 - soot * 0.78 * k) + hot * k;
  }

  // sun shadow map: surfaces facing the sun but blocked from it lose some light (the game's light is
  // baked per vertex and knows nothing of what stands between them and the sun)
  if (shadow_strength > 0.0 && sun_dir.w > 0.0 && z > 0.0 && WS_DRY) {
    vec3 nn = surf_n;
    // (a character: its own normal, not the one averaged over a meter, which gave the whole 50 cm
    // body one terminator; and no rough look 2 m toward the sun, which took a wall's shadow onto it)
    bool chr = pix_tag > 0.3 && pix_tag < 0.55;
    float ndl = dot(chr ? surf_n : soft_n, sun_dir.xyz);
    sun_lit = smoothstep(0.0, 0.15, ndl);
    float facing = smoothstep(0.0, 0.3, ndl);
    float sh = 0.0;
    // (a character with tune_chr_gap_m > 0: only casters at least that far toward the sun count, so
    // its own head, arms and Daxter don't shade it: at noon the map put Jak in his own shadow and the
    // shade's tint turned his hair green; walls and roofs further off still do)
    bool chr_gap = chr && tune_chr_gap_m > 0.0;
    // (the world's pixels: both looks below made at half size by enh_sun_half, sun_half_on 1)
    bool sh_half = sun_half_on > 0.5 && !chr;
    vec3 sh_hv = sh_half ? sun_half_upsample() : vec3(0.0);
    if (ndl > 0.0 && !chr_gap && sh_half) {
      sh = sh_hv.x * facing;
    } else if (ndl > 0.0 && !chr_gap) {
      // pushed off the surface along its normal (more far away, where a texel is bigger)
      vec3 w = view_to_world * (p + nn * (0.08 * 4096.0 + z * 0.002)) + cam_pos;
      sh = sun_shadow(w) * facing;
    }
    if (chr_gap) {
      vec3 w = view_to_world * (p + nn * (0.05 * 4096.0)) + cam_pos;
      sh = chr_sun_shadow(w, tune_chr_gap_m) * tune_chr_shade;
    }
    // turned away from the sun the map can't tell a shadow from the surface itself: looked at from
    // 2 m toward the sun, past the small shapes. Without it, inside a mountain's shadow the edges
    // of the rocks kept their full light
    if (facing < 1.0 && !chr && sh_half) {
      sh = max(sh, sh_hv.y * (1.0 - facing));
    } else if (facing < 1.0 && !chr) {
      vec3 w2 = view_to_world * (p + sun_dir.xyz * (2.0 * 4096.0 + z * 0.01)) + cam_pos;
      sh = max(sh, sun_shadow_wide(w2) * (1.0 - facing));
    }
    // a character standing in a wall's shadow: the game lights it in full anyway (its own lights
    // know no shadows), and the faces turned from the sun skipped the map above, so Jak glowed
    // sunlit inside the shade. Looked up 70 cm toward the sun, past the body's own thickness
    if (chr && !chr_gap) {
      vec3 w3 = view_to_world * (p + sun_dir.xyz * (0.7 * 4096.0 + z * 0.002)) + cam_pos;
      sh = max(sh, sun_shadow(w3) * tune_chr_shade);
    }
    if (close_up > 0.0) {
      sh *= smoothstep(0.5 * close_up, close_up, z);
    }
    // contact shadows: the shadow map is too coarse for a foot on the ground, a hand on a hip, a
    // crate's edge; a short march toward the sun through the depth buffer finds them (50 cm)
    if (ndl > 0.0 && z < 30.0 * 4096.0 && !chr_gap) {
      vec3 from = p + nn * (0.03 * 4096.0 + z * 0.001);
      float cs = sh_half ? sh_hv.z : contact_shadow(from, sun_dir.xyz);
      sh = max(sh, cs * 0.7 * smoothstep(30.0 * 4096.0, 15.0 * 4096.0, z) * facing);
    }
    if (tune_shadow_dbg > 0.5 && tune_shadow_dbg < 1.5) {
      sh = 0.0;  // (test: no sun shadows)
    }
    // (a character in shade under a high sun: lit back by the bright ground around it, so less deep;
    // dark yellow hair and a dark orange Daxter read olive green at noon)
    if (chr) {
      chr_bounce = smoothstep(0.35, 0.85, world_dir(sun_dir.xyz).y);
      sh *= 1.0 - tune_chr_bounce * chr_bounce;
      // (a character inside a pool of the game's own light, the arena's shaft at dusk: the map knows
      // only the sun, the game lights the body in full, and the shade made Jak a dark silhouette on
      // the bright floor. The bloom on the floor beside and below him says how strong that light is;
      // his own pixel's bloom stays low, he is the dark thing in it. The wide glow only, tex_T1's
      // alpha: the color is sharp, and drew every bright thing near a character, a beard, a shirt,
      // three more times over the shade)
      if (tune_chr_pool > 0.0) {
        float bl = max(max(texture(tex_T1, tex_coord + vec2(0.07, -0.05)).a,
                           texture(tex_T1, tex_coord + vec2(-0.07, -0.05)).a),
                       texture(tex_T1, tex_coord + vec2(0.0, -0.1)).a);
        // (only where that far to the side is past a body, 25-45 cm: in a close-up it is still on him)
        bl *= smoothstep(0.25, 0.45, 0.14 * z / (abs(proj.z) * 4096.0));
        sh *= 1.0 - smoothstep(tune_chr_pool, tune_chr_pool * 2.5, bl) * (1.0 - chr_bounce);
      }
    }
    rock_sh = sh;
    // (the low sun's sky fill below: only where the ground is turned from the sun, not in what a
    // wall or a rock casts on ground that faces it: Spargus' streets at 18h went 2x brighter)
    gold_w = 1.0 - sh * smoothstep(0.0, 0.1, ndl) * tune_gold_shadow;
    sun_lit *= 1.0 - sh;
    // the shade is lit by the blue sky only: cooler as well as darker; the sunlit side warmer
    // and fuller (light and shadow apart)
    // (in the desert's day the shade takes the open sky's blue: lilac-grey, not brown)
    // (the desert's deep lilac; elsewhere only a little cooler: on Sandover's beach that blue
    // turned the shaded sand navy)
    float lilac = sky_day * min(sun_haze * 1.25, 1.0);
    vec3 tint = mix(mix(vec3(1.05, 0.97, 0.8), vec3(1.05, 0.95, 0.72), sky_day), vec3(1.15, 0.85, 0.3), lilac);
    // (tune_phys_shade: what the shade loses is the sun's share of each channel, sun / (sun + sky),
    // with the sun's and the open sky's colors from the air model (phys_sky_hue over the dome:
    // zenith twice, low toward and away from the sun) and their ratio from how dark the shade is.
    // The darkening's amount stays the hand tint's)
    if (tune_phys_shade > 0.0 && sky_sun.w > 0.0 && clouds.w < 1.0) {
      vec3 scol = sun_color();
      vec3 s_h = scol / max(luma(scol), 1e-4);
      float ca = sqrt(max(1.0 - sky_sun.w * sky_sun.w, 0.0));
      float lo_s = 0.25 * sky_sun.w, lo_c = 0.968 * ca;
      vec3 k_h = 0.25 * (2.0 * phys_sky_hue(1.0, sky_sun.w) + phys_sky_hue(0.25, lo_s + lo_c) +
                         phys_sky_hue(0.25, lo_s - lo_c));
      float tm = dot(tint, vec3(1.0 / 3.0));
      float d = clamp(shadow_strength * tm, 0.2, 0.9);
      vec3 pt = s_h / (s_h + (1.0 - d) / d * k_h);
      // (as dark as the hand tint by luma: by the plain mean the desert's noon shade came out 3.5% lighter)
      pt *= luma(tint) / max(luma(pt), 1e-4);
      float over_s = clamp((clouds.y - 0.5) * 2.0, 0.0, 1.0);
      tint = mix(tint, pt, min(tune_phys_shade, 1.0) * (1.0 - clouds.w) * (1.0 - over_s));
    }
    // (the sun near the horizon outside the desert: the whole street is in shade, the tint became
    // the frame's color and Haven's slums went deep navy at 18-19h, red near 0: as neutral as the
    // game's own dusk light there: the shade keeps its hue)
    // (by the clock too: the areas' sun is still 20 deg up at 19h, the game's light already dusk)
    float low_sun = max(1.0 - smoothstep(0.08, 0.35, world_dir(sun_dir.xyz).y), dusk);
    tint = mix(tint, vec3(1.0), low_sun * (1.0 - lilac) * tune_dusk_shade);
    dusk_floor_w = chr ? 0.0 : low_sun * smoothstep(0.0, 0.5, sh);
    // (characters: the shade only a little cooler, never the desert's lilac: taking much more red
    // than green off yellow hair and an orange Daxter turned them olive green)
    if (chr) {
      tint = mix(tint, vec3(1.0, 0.98, 0.9), tune_chr_tint);
    }
    // (near shade on a strongly colored ground keeps that ground's hue: the lilac took 4x more red
    // than blue off the sand and the Hellcat's noon shadow was a flat blue-grey patch. Far off the
    // lilac stays, the dunes' shade across the valley)
    if (tune_shade_hue > 0.0) {
      float mx = max(c.r, max(c.g, c.b));
      float sat = mx > 1e-4 ? (mx - min(c.r, min(c.g, c.b))) / mx : 0.0;
      float hw = tune_shade_hue * smoothstep(0.1, 0.45, sat) *
                 (1.0 - smoothstep(30.0 * 4096.0, 80.0 * 4096.0, z));
      tint = mix(tint, vec3(dot(tint, vec3(1.0 / 3.0))), hw);
    }
    // (post.probes: under a roof the shade is not lit by the blue sky but by the light coming back
    // off the walls and floor around it: the probes' bounce hue, by how much of the sky they miss.
    // Only the hue: the darkening stays as strong)
    if (tune_probe_shade > 0.0 && probe_grid.w > 0.0 && !chr && sh > 0.0) {
      vec4 pr = probe_at(view_to_world * p + cam_pos, view_to_world * surf_n);
      float bl = luma(pr.rgb);
      if (bl > 0.004) {
        vec3 hue = clamp(pr.rgb / bl, vec3(0.6), vec3(1.5));
        // (less darkening on the bounce's strong channels)
        vec3 bt = clamp(2.0 - hue, vec3(0.4), vec3(1.4));
        bt *= dot(tint, vec3(1.0 / 3.0)) / max(dot(bt, vec3(1.0 / 3.0)), 1e-3);
        tint = mix(tint, bt, tune_probe_shade * (1.0 - pr.a));
      }
      if (tune_probe_shade > 9.5) {
        // (>= 10: shows where it acts, red by its weight)
        c = mix(c, vec3(1.0, 0.0, 0.0), (1.0 - pr.a) * sh);
      }
    }
    // (the shade by how much of the sky it sees: under a roof, an arch or an overhang it was one
    // flat tone from the edge to the back, and as blue as a street's. The sky's light wraps in: the
    // open shade lighter, a gradient under the cover's edge and toward the walls, deeper at the back;
    // faces turned up or out take more of it than ceilings. Under cover the tint goes neutral, the
    // light there comes back off the ground and the walls, not from the blue sky. And where the
    // occlusion has already darkened a corner the shadow takes less: the two stacked went black)
    const float shade_fill_open = 0.42;   // of the shadow's strength given back in the open shade
    const float shade_fill_cover = 0.14;  // ...and deep under cover
    const float shade_ao_keep = 0.6;      // the shadow's share left where the occlusion is full
    if (sh > 0.02 && !chr && night_dark.x < 1.0 && tune_shadow_dbg > -0.5) {
      vec3 wn = view_to_world * surf_n;
      float vis = sky_fill_at(view_to_world * p + cam_pos, wn);
      float fill = mix(shade_fill_cover, shade_fill_open, vis) * mix(0.55, 1.0, wn.y * 0.5 + 0.5);
      float day = 1.0 - night_dark.x;
      tint = mix(tint, vec3(dot(tint, vec3(1.0 / 3.0))) * vec3(0.97, 1.0, 1.04), (1.0 - vis) * (1.0 - lilac) * day);
      shade_fill = fill * day * sh;
      sh *= 1.0 - (fill + (1.0 - shade_ao_keep) * (1.0 - fill) * (1.0 - ao)) * day;
    }
    float lit_l = luma(c) * (1.0 + smoothstep(0.0, 0.6, ndl) * sun_dir.w * (1.0 - night_dark.x) * 0.07);
    c *= vec3(1.0) - shadow_strength * sh * tint;
    c *= vec3(1.0) + (1.0 - sh) * smoothstep(0.0, 0.6, ndl) * sun_dir.w * (1.0 - night_dark.x) *
                     vec3(0.08, 0.07, 0.05);
    shade_ratio = clamp(luma(c) / max(lit_l, 1e-4), 0.05, 1.0);
  }

  // cloud shadows: each point looks up toward the sun through the same cloud field the sky draws;
  // where a cloud is in the way it's in shade. The patches drift with the clouds over the ground
  // (fainter when the sky is all cloud: then it's all shade, and the game's light is already dull)
  if (cloud_shadows > 0.0 && clouds.x > 0.0 && clouds.w < 0.6 && sky_sun.w > 0.0 && z > 0.0 &&
      WS_DRY) {
    vec3 sw = world_dir(sky_sun.xyz);
    if (sw.y > 0.06) {
      vec3 wp = (view_to_world * p + cam_pos) / 4096.0;
      // (the late afternoon's heaps fewer over the desert: apart, with clear sky between)
  float lo = 0.6 - clouds.y * 0.42 + 0.03 * min(golden * 2.0, 1.0) * sun_haze;
      // (one look through the middle of the layer, counted for three: the patches are big and soft,
      // three looks cost a millisecond)
      // (through a fixed slant, not along the sun: with the layer so high the sun's own move sent the
      // patches racing over the ground as the hours passed, the whole view dark within seconds)
      float d = 3.0 * cloud_density(wp + vec3(0.3, 1.0, 0.2) * (1450.0 - wp.y), lo, 2);
      float cs = (1.0 - exp(-d * 2.5)) * min(clouds.x, 1.0) * (1.0 - clouds.w) *
                 smoothstep(0.06, 0.2, sw.y) * (1.0 - smoothstep(0.75, 0.97, clouds.y));
      // (faint in the late afternoon: the low sun's light across the valley stays whole)
      // (and neutral with the sun near the horizon outside the desert: over a whole dusk street the
      // cool tint added up with the shade's and the grade's into navy)
      float cs_low = max(1.0 - smoothstep(0.1, 0.35, sw.y), dusk) * (1.0 - sky_day * min(sun_haze * 1.25, 1.0)) * tune_dusk_shade;
      // (a cloud only takes the sun away: where the sun's shadow already has it, little is left to
      // take. Both together crushed the arena's walls at dusk to black, x0.65 then x0.69)
      cs *= mix(tune_cloud_in_shade, 1.0, sun_lit);
      c *= vec3(1.0) - 0.5 * (1.0 - 0.75 * golden) * cs * mix(vec3(1.03, 0.97, 0.86), vec3(0.97), cs_low);
    }
  }

  // the low sun's shade never under a share of the game's own color: the game lights a dusk wall
  // warm and dim, and the occlusion, the sun's and the clouds' shade stacked to x0.4 of it, the
  // arena's walls beside the lit column black (vanilla 73,53,30)
  // (here only with tune_dusk_floor_end 0: the golden and warm grade after it took its blue, see the end)
  if (tune_dusk_floor > 0.0 && dusk_floor_w > 0.0 && tune_dusk_floor_end <= 0.0) {
    vec3 game_c = max(texture(tex_T0, tex_coord).rgb - fx_w * fx_d, 0.0);
    c = mix(c, max(c, game_c * tune_dusk_floor), dusk_floor_w);
  }
  // dark nights: where no light reaches the world goes dark (the moon's blue left in it); what
  // shines by itself (windows, fires, lamps: the brightest pixels) stays. The lights below then
  // light the surfaces in their own colors.
  // Around Jak a little is spared (he stays readable, as if the eyes were on him), and the eyes
  // adapt: a dark view is brought up some (from a few points of the scene), a view with lights in
  // it isn't, so they keep their contrast.
  vec3 albedo = c;
  // (lights.albedo, M1: the surface's own color, the texture before the game's baked light, where
  // the level wrote it. The lamps and fires light that, not the color the night already darkened:
  // their pools read on pale stone and dock wood. a = 0: none (characters, water, effects))
  if (albedo_on > 0.5 && z > 0.0 && tune_albedo_mix > 0.0) {
    vec4 alb = texture(tex_T27, tex_coord);
    if (alb.a > 0.0) {
      albedo = mix(albedo, alb.rgb * tune_albedo_gain, tune_albedo_mix);
    }
  }
  float exposure = 1.0;
  float hot = snow_heat.y > 0.0 ? red_hot(texture(tex_T0, tex_coord).rgb) : 0.0;  // (lava)
  // (of the models only what merc2.frag tags as lava, 0.48 long: Daxter's fur, the tips of Jak's hair
  // and the orbs have its colors too, and shone beside a dark Jak)
  if (pix_tag > 0.3 && pix_tag < 0.55 && abs(pix_tag - 0.48) > 0.015) {
    hot = 0.0;
  }
  if (night_dark.x > 0.0) {
    float dk = night_dark.x;
    if (player_view.w > 0.0 && z > 0.0) {
      float pd = length(p - player_view.xyz) / 4096.0;
      dk *= 1.0 - 0.25 * (1.0 - smoothstep(0.5, 8.0, pd));
    }
    float l = luma(c);
    // (what shines by itself, by the game's own picture: the occlusion and shadows above took the
    // arena's light shaft under the threshold, and the night then turned it into a black column)
    // (the game's own picture only from a higher threshold: from 0.4 it also spared the arena's
    // lamp-lit floors, +7% over the old night; the shaft is far brighter)
    float raw_l = luma(texture(tex_T0, tex_coord).rgb);
    float keep = max(smoothstep(0.4, 0.85, l),
                     tune_night_keep_raw * smoothstep(tune_night_raw_lo, max(tune_night_raw_lo + 0.1, 0.85), raw_l));
    keep = max(keep, hot);
    vec3 moon = vec3(l) * mix(vec3(0.7, 0.82, 1.1), vec3(1.1, 0.55, 0.45), sky_kind.z);
    vec3 darkened = mix(c, moon, 0.45 * dk) * (1.0 - 0.9 * dk);
    c = mix(darkened, c, keep);
    // pale ground under the moon (the slums' flagstones at 21h): the brightest thing in the frame,
    // lilac-white like snow over near-black walls, and the lamps' pools barely read on it. Up-facing
    // ground away from the lamps (their bloom) is pressed toward the walls' level above a knee, by
    // 40% at most: only darker, the lamps and windows then stand out
    if (tune_night_pale > 0.0 && z > 0.0 && WS_DRY && (tune_night_pale < 1.5 || tex_coord.x > 0.5)) {
      float upf = smoothstep(0.55, 0.8, abs(world_dir(surf_n).y));
      float pool = smoothstep(0.03, 0.15, luma(texture(tex_T1, tex_coord).rgb));
      float w = upf * (1.0 - pool) * smoothstep(0.1, 0.45, dk) * min(tune_night_pale, 1.0) * pale_ground;
      pale_w = w;
    }
    exposure = night_exposure;  // (the same for every pixel: worked out once, in the vertex shader)
  }

  // (the eyes adapt to the dark, not to the lights below: on those they burned the ground white)
  c *= mix(exposure, 1.0, hot);

  // light spill: at night what shines by itself (windows, signs, fires, the lamps' bulbs) lights
  // the surfaces near it on screen, in their own color: the bloom (the bright pixels spread wide)
  // taken as the light falling there. Not on what shines itself.
  if (light_spill > 0.0 && night_dark.x > 0.0 && z > 0.0 && WS_DRY) {
    vec3 spill = texture(tex_T1, tex_coord).rgb;
    float self_lit = max(smoothstep(0.4, 0.85, luma(albedo)), hot);
    // (an effect's colored cloud in the bloom, a fight's violet smoke around Jak, lit the whole
    // character in its hue: magenta Jak in the slums at 21h. The spill's own color held to a pale
    // tint (violet to magenta only: the windows' and fires' warm spill stays), and on characters (in front of the cloud, not lit by it) a part of it)
    float sp_top = max(spill.r, max(spill.g, spill.b));
    float sp_chroma = sp_top > 1e-4 ? (sp_top - min(spill.r, min(spill.g, spill.b))) / sp_top : 0.0;
    // (only a violet spill is cut on characters: a fire's or a window's warm side stays on them)
    float sp_violet = spill.g < min(spill.r, spill.b) ? smoothstep(0.1, 0.35, sp_chroma) : 0.0;
    if (tune_spill_sat < 1.0 && sp_chroma > tune_spill_sat && spill.g < min(spill.r, spill.b)) {
      spill = mix(vec3(luma(spill)), spill, tune_spill_sat / sp_chroma);
    }
    if (pix_tag > 0.3 && pix_tag < 0.55) {
      spill *= mix(1.0, tune_spill_chr, sp_violet);
    }
    c += albedo * min(spill, vec3(0.5)) * 1.3 * light_spill * night_dark.x * (1.0 - self_lit);
  }

  // dynamic lights: each glow lights the surfaces around it that face it, tinted by the surface's
  // own color (the scene's color stands in for its albedo), with a smooth falloff to its radius
  if ((light_count > 0 || spot_count > 0) && z > 0.0 && WS_DRY) {
    vec3 nn = surf_n;
    vec3 added = vec3(0.0);
    // per-pixel jitter of the shadow steps (the TAA averages it)
    float jitter = fract(52.9829189 * fract(dot(noise_px(), vec2(0.06711056, 0.00583715))) +
                         haze.w * 7.13);
    vec3 from = p + nn * (0.05 * 4096.0 + z * 0.003);
    // headlights: a cone of warm white down the road out to 100 m, and a dim spill around it
    for (int i = 0; i < spot_count; i++) {
      vec3 tl = spot_pos[i].xyz - p;
      float d = length(tl);
      vec3 l = tl / max(d, 1.0);
      float facing = dot(-l, spot_dir[i].xyz);
      float dm = d / 4096.0;
      if (facing <= 0.4 || dm >= 100.0) {
        continue;  // (outside its cone, past its reach: nothing to add)
      }
      float ndl = clamp(dot(nn, l) * 0.85 + 0.15, 0.0, 1.0);
      float cone = smoothstep(0.74, 0.95, facing) + 0.12 * smoothstep(0.4, 0.8, facing);
      // gentler in the first meters (the ground under the lamps would burn white)
      float fall = 1.0 / (1.0 + dm * dm / 700.0) * (1.0 - smoothstep(65.0, 100.0, dm)) *
                   (0.4 + 0.6 * smoothstep(2.0, 12.0, dm));
      float lit = cone * fall * ndl * spot_pos[i].w;
      // shadows: rocks, walls and people block the beam (looking up to 12 m back toward the lamp,
      // stopping 3 m short of it: the vehicle itself is in the depth buffer too)
      if (light_shadow > 0.0 && lit > 0.01 && dm > 4.0) {
        float reach = min(d - 3.0 * 4096.0, 12.0 * 4096.0);
        float sb = light_blocked_soft(from, spot_pos[i].xyz, jitter, reach, 10);
        if (tune_lamp_map_dbg > 1.5) {
          g_lamp_dbg.b = max(g_lamp_dbg.b, sb * min(cone, 1.0));  // (test 2: the headlights' march, blue)
        }
        lit *= 1.0 - light_shadow * sb;
      }
      added += vec3(1.0, 0.9, 0.72) * lit * 4.0;
    }
    vec3 glints = vec3(0.0);  // the lights' highlights on wet ground
    bool full_day = night_dark.x <= 0.0 && sky_sun.w > 0.05 && clouds.w < 0.3 && weather.x <= 0.0;
    vec3 vdir = normalize(-p);
    // and on dry ground: polished stone, tiles and metal catch a torch too (by the material class in
    // the normals' alpha: metal, glossy, else a little for plain stone; never the characters)
    vec3 dry = vec3(0.0);
    float gma = pix_normal.a;
    int gmat = gma > 0.83 ? 0 : (gma > 0.5 ? 1 : (gma > 0.17 ? 2 : 0));
    float gloss = tune_dry_glints <= 0.0 || (pix_tag > 0.3 && pix_tag < 0.55) ? 0.0
                : (gmat == 1 ? 1.0 : (gmat == 2 ? 0.6 : tune_glint_stone));
    float gexp = aa_exp(mix(24.0, 60.0, gloss), n_var);
    // (true PBR: plain stone's lamp highlights from its own roughness, the GGX lobe's Blinn-Phong
    // equivalent 2/a^2 - 2, and as strong as a smooth one is)
    if (pbr_rough >= 0.0 && gmat == 0 && gloss > 0.0) {
      float pa = max(pbr_rough * pbr_rough, 0.01);
      gexp = aa_exp(clamp(2.0 / (pa * pa) - 2.0, 4.0, 400.0), n_var);
      gloss = max(gloss, 0.6 * (1.0 - pbr_rough));
    }
    float wexp = aa_exp(70.0, n_var);
    // (Jak's own shadow from a lamp on the floor right around him: the depth march blurs his body into
    // a dark box twice his width under his feet at night (the port's pier); his contact shadow is there
    // for that, as vanilla's blob)
    float lamp_jak_keep = 1.0;
    // (the characters' contact shadows toward the lamps, tune_lamp_contact: the sun has its own
    // (contact_shadow); a lamp's map starts a few cm off the feet and its march is dropped around
    // Jak, so by lamplight the feet met the ground with no shadow of their own, only the round
    // darkening under them. This surface in the map of the characters' lowest points, 1 cm off it)
    vec3 lc_s = vec3(0.0);
    float lc_rr = 0.0, lc_rot = 0.0;
    bool lc_on = tune_lamp_contact > 0.0 && chr_occ_on > 0.0 && light_shadow > 0.0 &&
                 !(pix_tag > 0.3 && pix_tag < 0.55) && z < 30.0 * 4096.0;
    if (lc_on) {
      lc_s = (chr_occ_mvp * vec4(view_to_world * (p + nn * (0.01 * 4096.0)) + cam_pos, 1.0)).xyz * 0.5 + 0.5;
      lc_on = all(greaterThan(lc_s, vec3(0.0))) && all(lessThan(lc_s, vec3(1.0)));
      lc_rr = 0.03 * 4096.0 * chr_occ_mvp[0][0] * 0.5;
      lc_rot = pixel_angle();
    }
    vec3 map_n = vec3(0.0, 0.0, 2.0);  // the flat normal for the lamps' maps (z 2: not read yet)
    vec3 flash_add = vec3(0.0);  // the explosions' and shots' flash, apart from the lamps
    float glass = 0.0;     // ...and how much this is a lantern's own lit glass
    float warm_add = 0.0;  // the share of a village's lanterns and hearths (alpha 0.1)
    if (tune_lamp_jak_m > 0.0 && dot(jak_fx.xyz, jak_fx.xyz) > 4096.0 * 4096.0) {
      vec3 jd = (p - jak_fx.xyz) / 4096.0;
      float jup = dot(jd, up_view);
      float jr = length(jd - up_view * jup);
      lamp_jak_keep = smoothstep(0.5 * tune_lamp_jak_m, tune_lamp_jak_m, jr) + smoothstep(0.4, 1.0, abs(jup));
      lamp_jak_keep = min(lamp_jak_keep, 1.0);
    }
    // (light tiles: only the lights whose reach may touch this pixel's 32x18 screen tile and its
    // slice of the view's depth, lowest index first as before, so the strongest still cast the shadows)
    light_near_read(p.z);
    // (a lit sign's own picture isn't lit by the glow lights, its own among them: its light, one hue,
    // laid over its picture turned a blue poster yellow. The sign is a sprite, drawn over the wall
    // with no normal or depth of its own to tell it by: its quad comes with the tiles, and this pixel
    // shows it where the eye's ray crosses the quad at this surface or in front of it. Jak standing
    // before the sign is past it on the ray, and lit)
    // (nor lava: its own lights, over it, burned it to a pale cream along the shore)
    float glow_keep = 1.0 - hot;
    for (uint sbits = g_light_bits[5]; sbits != 0u && tune_glow_self > 0.0; sbits &= sbits - 1u) {
      int si = findLSB(sbits) * 3;
      vec4 sq = sign_quad[si];
      vec3 sx = sign_quad[si + 1].xyz;
      vec3 sy = sign_quad[si + 2].xyz;
      vec3 sn = cross(sx, sy);
      float den = dot(p, sn);
      if (den == 0.0) {
        continue;  // (seen edge on)
      }
      float at = dot(sq.xyz, sn) / den;  // (the crossing: 1 at this surface, less in front of it)
      vec3 sp = p * at - sq.xyz;
      float edge = max(abs(dot(sp, sx)), abs(dot(sp, sy)));  // (1 at the quad's edge)
      if (at > 0.0 && at < 1.005 + 820.0 / max(length(p), 1.0)) {
        glow_keep *= 1.0 - min(tune_glow_self, 1.0) * sq.w * (1.0 - smoothstep(0.98, 1.02, edge));
      }
    }
    g_glow_keep = glow_keep;
    int lw = 0;
    uint lbits = g_light_near[0];
    while (true) {
      if (lbits == 0u) {
        if (++lw > 4) {
          break;
        }
        lbits = g_light_near[lw];
        continue;
      }
      int i = findLSB(lbits) + 32 * lw;
      lbits &= lbits - 1u;
      vec3 to_light = light_pos[i].xyz - p;
      float d = length(to_light);
      float r = light_pos[i].w;
      // a fire under a roof (alpha 0.25): the floor in front of it lit further out, a warm pool
      // across the room, not only the wall behind it (templex braziers at noon). The tiles keep
      // 1.6x the radius, these fires' grown with tune_fire_floor in C++, so up to 3x here
      float fire_floor = 0.0;
      if (tune_fire_floor > 1.0 && abs(light_color[i].a - 0.25) < 0.1) {
        fire_floor = smoothstep(0.6, 0.9, dot(nn, up_view));
        r *= mix(1.0, min(tune_fire_floor, 3.0), fire_floor);
      }
      if (d < r) {
        float k = 1.0 - (d * d) / (r * r);
        // (and its warm bounce: the pool a little stronger, under the wall's own level)
        k *= 1.0 + tune_fire_floor_gain * fire_floor;
        float ndl = dot(soft_n, to_light / max(d, 1.0));
        // (a light Jak carries stands low over the ground: mostly wrapped around the shapes, or it
        // draws every triangle of the terrain and leaves the steps black)
        bool flash = light_color[i].a > 1.5 && tune_flash > 0.0;
        bool lamp = light_color[i].a < 0.5 || light_color[i].a > 1.5;  // (2: a flash, lit as a lamp)
        // (1.25: a glowing surface's light (lava, eco, crystals, neon): an area more than a point,
        // half wrapped, no shadow)
        bool glowl = abs(light_color[i].a - 1.25) < 0.1;
        float lit = lamp ? clamp(ndl * 0.85 + 0.15, 0.0, 1.0)
                         : (glowl ? clamp(ndl * 0.6 + 0.4, 0.0, 1.0) * glow_keep : clamp(ndl * 0.3 + 0.7, 0.0, 1.0));
        // the strongest lights (sorted first) cast shadows where they still matter
        // (not a light Jak carries: alpha 1, his own shadow from it is a blur across the screen)
        // (not in full daylight: a torch's shadow doesn't show under the sun)
        // (its weight eased in and out as it joins and leaves the casters, its map's share eased in
        // as the map gets ready: no shadow switching on or off in one frame)
        vec3 lsh = lamp_shadow_of(i);
        if (light_shadow > 0.0 && lsh.x > 0.0 && k * k * lit > 0.02 && lamp && !full_day) {
          // (its shadow map when it has one: the real shapes, Jak's own too)
          int ls = lsh.y < 16.0 ? int(lsh.y) : -1;
          float mapw = ls >= 0 ? lsh.z : 0.0;
          float msh = 0.0, march = 0.0;
          if (mapw > 0.0) {
            // (from the flat surface, not the detail normal: pushed along the bricks' bumpy normals
            // the lookups wandered a few cm per brick and Jak's shadow at his feet broke into dark
            // dashes along the brick rows, Haven 22h with PBR normals)
            if (map_n.z > 1.5) {
              map_n = tune_lamp_map_flat > 0.5 ? depth_normal(tex_coord, p) : nn;
            }
            vec3 mfrom = p + map_n * (0.05 * 4096.0 + z * 0.003);
            msh = 1.0 - lamp_map_lit(i, ls, view_to_world * mfrom + cam_pos, view_to_world * map_n, jitter);
            if (tune_lamp_map_dbg > 0.0 && (tune_lamp_map_dbg_slot < 0.0 || float(ls) == tune_lamp_map_dbg_slot)) {
              // (test: red the map's shadow, green the screen-space march's, yellow both)
              added += vec3(msh, light_blocked(from, light_pos[i].xyz, jitter), 0.0) * k * k * tune_lamp_map_dbg;
            }
          }
          if (mapw < 0.999) {
            march = light_blocked(from, light_pos[i].xyz, jitter) * lamp_jak_keep;
          }
          if (tune_lamp_map_dbg > 1.5) {
            // (test 2: what each term really darkens, every caster: red the map's, green the march's)
            g_lamp_dbg = max(g_lamp_dbg, vec3(msh * mapw, march * (1.0 - mapw), 0.0) * lsh.x);
          }
          // (the characters' contact shadow from this lamp: a ray of at most 80 cm along the floor
          // and 1 m up toward it; it takes this lamp's light alone, and where the map or the march
          // already shade, nothing more)
          float contact = 0.0;
          if (lc_on) {
            vec3 lw = view_to_world * (to_light / max(d, 1.0));
            if (lw.y > 0.05) {
              float len = min(1.0 / lw.y, 0.8 / sqrt(max(1.0 - lw.y * lw.y, 0.04))) * 4096.0;
              contact = chr_lamp_contact(lc_s, (chr_occ_mvp * vec4(lw * len, 0.0)).xyz * 0.5, lc_rr, lc_rot);
              if (tune_lamp_map_dbg > 1.5) {
                g_lamp_dbg.b = max(g_lamp_dbg.b, contact * lsh.x);  // (test 2: the contact shadows, blue)
              }
            }
          }
          lit *= 1.0 - light_shadow * lsh.x * max(mix(march, msh, mapw), min(tune_lamp_contact * contact, 1.0));
        }
        added += light_color[i].rgb * (k * k) * lit * 1.35;
        if (abs(light_color[i].a - 0.1) < 0.04 || abs(light_color[i].a - 1.3) < 0.02) {  // (1.3: a neon)
          warm_add += luma(light_color[i].rgb) * (k * k) * lit * 1.35;
          glass = max(glass, 1.0 - smoothstep(0.9 * 4096.0, 1.4 * 4096.0, d));
        }
        if (flash) {
          flash_add += light_color[i].rgb * (k * k) * lit * 1.35;
        }
        if (wet > 0.0) {
          vec3 hv = normalize(to_light / max(d, 1.0) + vdir);
          glints += light_color[i].rgb * k * pow(max(dot(nn, hv), 0.0), wexp) * lit;
        }
        if (gloss > 0.0) {
          vec3 hv = normalize(to_light / max(d, 1.0) + vdir);
          dry += light_color[i].rgb * (k * k) * lit * pow(max(dot(nn, hv), 0.0), gexp) * (gexp + 8.0) / 32.0;
        }
      }
    }
    if (gloss > 0.0) {
      // (metal tinted by its own color; rolled off, a few torches don't burn a white hole)
      dry *= gloss * (gmat == 1 ? mix(vec3(1.0), albedo * 2.0, 0.6) : vec3(1.0));
      dry /= 1.0 + max(dry.r, max(dry.g, dry.b));
      // (never far past the surface as lit: grain times a glint lit one pixel of dark stone white)
      if (tune_spec_clamp > 0.0) {
        dry = min(dry, vec3(tune_spec_clamp * (luma(c) + luma(added) * (luma(c) + 0.12)) + 0.01));
      }
      c += dry * ao * tune_dry_glints * (1.0 - min(wet, 1.0));
    }
    warm_add = clamp(warm_add / max(luma(added), 1e-4), 0.0, 1.0);
    // many lamps together (a factory's red floods) saturate softly instead of adding up without end
    added /= 1.0 + mix(0.35, 0.8, night_dark.x) * max(added.r, max(added.g, added.b));
    if (night_dark.x > 0.0) {
      // at night the light shows the surface's own color, brighter
      // (the game tints the night blue: the surface's own color, warmer, under a lamp)
      // (only near the flame: the faint outer part of a lamp's pool loses its hue toward the moon's,
      // as dim light does to the eye. Jak's lantern and Spargus' torches laid salmon over all the
      // moonlit ground in front of the camera, where the game has blue; tune_night_lamp_cool 0: off)
      float lamp_warm = mix(1.0, smoothstep(tune_night_lamp_lo, tune_night_lamp_hi, luma(added)),
                            tune_night_lamp_cool * night_dark.x);
      // (not Jak 1's lanterns: their pools are faint all over, so the whole of them went to that
      // grey-blue, and with the flat 0.12 below the walls and the grass around bleached instead of
      // being lit)
      lamp_warm = mix(lamp_warm, 1.0, warm_add);
      added = mix(vec3(luma(added)) * vec3(0.86, 0.96, 1.12), added, lamp_warm);
      vec3 own = albedo * mix(vec3(1.0), vec3(1.3, 1.05, 0.72), night_dark.x * lamp_warm);
      c += (own + mix(0.12, 0.03, warm_add)) * added * ao;
      // (the lanterns' panes are plain white in the game: a flame's yellow, as the light they give)
      c *= mix(vec3(1.0), vec3(1.0, 0.76, 0.42), glass * smoothstep(0.3, 0.6, luma(albedo)));
    } else {
      c += (c + 0.12) * added * ao;
    }
    // (a soft ceiling, as the lamps' columns on the water and their streaks on damp streets have:
    // without one a lamp behind the camera burned a white spot metres wide on the wet paving, and it
    // flashed on and off as the view turned)
    glints *= wet * 1.6 * (1.0 + night_dark.x) * wet_gloss;
    c += glints / (1.0 + tune_wet_glint * max(glints.r, max(glints.g, glints.b)));
    // (an explosion's flash: the lamps' soft ceiling above kept it to a torch's light, and in a
    // torch-lit room at night a blast lit nothing. On top of that, its own much higher roll-off:
    // the room flashes)
    float fm = max(flash_add.r, max(flash_add.g, flash_add.b));
    if (fm > 0.0) {
      // (its gain and its ceiling, 4 x the light, by day and by night: the ceiling is what a big blast
      // reaches, so the night's switch scales both)
      float fg = mix(tune_flash_day, tune_flash_night, night_dark.x);
      float fk = tune_flash * fg;
      flash_add *= fk / (1.0 + 0.25 * fm * fk / max(fg, 0.01));
      vec3 fl_add = (night_dark.x > 0.0 ? albedo * mix(1.0, 1.6, night_dark.x) : c) * flash_add * ao +
           0.12 * flash_add * ao;
      g_flash = fl_add;
      c += fl_add;
    }
  }

  // lightning lights the scene: a short cold light from the bolt's side of the sky (high, as the
  // flash comes from the clouds over it) and a little from the whole sky, on what is open to the sky
  // (sky map) and by the surface's own color, so a night street flashes white-blue for an instant
  // (it was only a faint lift after the grade). Sheet lightning: the sky's share only
  if (tune_bolt_scene > 0.0 && z > 0.0 && WS_DRY && (weather2.w > 0.0 || sheet > 0.0)) {
    vec3 wn = view_to_world * surf_n;
    vec3 bdir = normalize(vec3(sin(bolt.x), 0.9, cos(bolt.x)));
    float sky_up = 0.5 + 0.5 * wn.y;
    float facing = max(dot(wn, bdir), 0.0);
    // (with shadows: the bolt's share stops where the depth buffer has something between this
    // point and the bolt's side of the sky, 6 m along the ray, so Jak, posts and walls throw a hard
    // shadow for the flash's instant. Only while a bolt flashes, weather2.w; tune_water_dbg 41:
    // no shadows, as before)
    if (weather2.w > 0.04 && facing > 0.0 && abs(tune_water_dbg - 41.0) > 0.5 && z < 120.0 * 4096.0) {
      vec3 bdir_v = bdir * view_to_world;  // world -> view (transpose)
      float jit = fract(pixel_angle() * 0.1591549);
      vec3 from = p + surf_n * (0.03 * 4096.0 + z * 0.002);
      float bs = light_blocked_by(from, from + bdir_v * (200.0 * 4096.0), jit, 6.0 * 4096.0, 12);
      bs *= 1.0 - smoothstep(60.0 * 4096.0, 120.0 * 4096.0, z);
      facing *= 1.0 - bs;
      if (abs(tune_water_dbg - 44.0) < 0.5) {  // (test: the flash's shadows, red)
        c = mix(c, vec3(1.0, 0.0, 0.0), bs * 0.7);
      }
    }
    float lit = weather2.w * (0.25 * sky_up + 0.75 * facing) + sheet * 0.35 * sky_up;
    lit *= rain_open * tune_bolt_scene;
    c += (albedo * mix(1.0, 1.5, night_dark.x) + 0.02) * vec3(0.75, 0.82, 1.0) * lit * ao * 0.9;
  }

  // indirect light: what the surroundings send, tinted by this surface's own color
  if (gi_strength > 0.0 && WS_DRY) {
    vec3 gi = texture(tex_T7, tex_coord).rgb;
    c += gi * gi_strength * (0.35 + c) * ao * (1.0 - 0.8 * night_dark.x);
  }

  // Jak's contact shadow: the ground right under his feet darker (indoors, by torchlight and at
  // night nothing else shades it: no sun shadow, the point lights' march is short and the traced
  // AO knows only the level, so he floated). Soft, about his footprint; less where the sun's map
  // already draws his shadow
  if (tune_chr_contact > 0.0 && z > 0.0 && WS_DRY && !(pix_tag > 0.3 && pix_tag < 0.55) &&
      dot(jak_fx.xyz, jak_fx.xyz) > 4096.0 * 4096.0 && z < 40.0 * 4096.0) {
    vec3 dv = (p - jak_fx.xyz) / 4096.0;  // meters
    float up_m = dot(dv, up_view);
    float r_m = length(dv - up_view * up_m);
    float blob = (1.0 - smoothstep(0.2, 0.75, r_m)) * (1.0 - smoothstep(0.15, 0.5, abs(up_m)));
    float in_sun = sun_dir.w > 0.0 ? sun_lit * clamp(sun_dir.w * 4.0, 0.0, 1.0) : 0.0;
    c *= 1.0 - tune_chr_contact * blob * (1.0 - 0.6 * in_sun) * (chr_occ_on > 0.0 && tune_chr_occ > 0.0 ? 0.4 : 1.0);
  }

  // low-sun-sheen: looking toward a low sun, level stone and flagstones catch a broad grazing sheen
  // and a rough highlight (the sand has its own, below). Only in the sun, only with it low; held
  // under the surface's own brightness so the dark look stays (tune_low_sheen 0: off)
  if (tune_low_sheen > 0.0 && sun_dir.w > 0.0 && sun_lit > 0.0 && z > 0.0 && WS_DRY &&
      z < 150.0 * 4096.0 && pix_tag > 0.96 && night_dark.x < 1.0) {
    vec3 lw = normalize(world_dir(sun_dir.xyz));
    vec3 wn = normalize(world_dir(surf_n));
    float lowk = (1.0 - smoothstep(0.1, 0.45, lw.y)) * smoothstep(0.0, 0.03, lw.y) * smoothstep(0.55, 0.85, wn.y);
    if (lowk > 0.0) {
      float ga = pix_normal.a;
      int smat = ga > 0.83 ? 0 : (ga > 0.5 ? 1 : (ga > 0.17 ? 2 : 0));
      vec3 vw = -normalize(world_dir(p));  // toward the eye
      float fres = pow(1.0 - clamp(dot(vw, wn), 0.0, 1.0), 5.0);
      float toward = pow(max(dot(normalize(-vw.xz + 1e-4), normalize(lw.xz + 1e-4)), 0.0), 3.0);
      float sr = max(dot(reflect(-vw, wn), lw), 0.0);
      float lobe = pow(sr, aa_exp(18.0, n_var)) * (0.05 + 0.6 * fres);
      float k = (fres * toward * 0.7 + lobe) * (smat == 2 ? 1.6 : (smat == 1 ? 0.6 : 1.0));
      vec3 sheen = sun_color() * k * lowk * sun_lit * sun_dir.w * ao * (1.0 - night_dark.x) *
                   (1.0 - min(wet, 1.0)) * tune_low_sheen;
      c += min(sheen, vec3(luma(c) * 0.5 + 0.01));
    }
  }

  // char-ground-occlusion: every character around Jak darkens what lies just below it (in the temple
  // at noon and in the slums at night they stood on the flagstones pasted on). Their lowest point per
  // column, seen from below: 8 taps over a soft reach, each by the gap down to this surface; less
  // where the sun map already draws their shadow
  if (tune_chr_occ > 0.0 && chr_occ_on > 0.0 && z > 0.0 && WS_DRY &&
      !(pix_tag > 0.3 && pix_tag < 0.55) && z < 30.0 * 4096.0) {
    vec3 s = (chr_occ_mvp * vec4(view_to_world * p + cam_pos, 1.0)).xyz * 0.5 + 0.5;
    if (all(greaterThan(s, vec3(0.0))) && all(lessThan(s, vec3(1.0)))) {
      // (the map's half side in m: the mvp's x scale is 1 / half in game units)
      float half_m = 1.0 / (chr_occ_mvp[0][0] * 4096.0);
      float rr = tune_chr_occ_r / (2.0 * half_m);
      float rot = pixel_angle();
      float occ = 0.0;
      for (int i = 0; i < 8; i++) {
        float d = texture(tex_T31, s.xy + vogel(i, 8, rot) * rr).r;
        float gap = (d - s.z) * chr_occ_on;  // m: their lowest point over this surface
        occ += d < 0.9999 ? step(-0.12, gap) * (1.0 - smoothstep(0.0, tune_chr_occ_h, gap)) : 0.0;
      }
      occ /= 8.0;
      float in_sun = sun_dir.w > 0.0 ? sun_lit * clamp(sun_dir.w * 4.0, 0.0, 1.0) : 0.0;
      c *= 1.0 - tune_chr_occ * occ * (1.0 - 0.7 * in_sun);
    }
  }

  // materials (from the texture names, in the normals' alpha): metal reflects its surroundings
  // tinted by its own color with a broad highlight; glass, marble and tiles reflect them untinted
  // at grazing angles with a tight highlight
  if (materials < 0.0 && z > 0.0) {
    float ga = pix_normal.a;
    int mat = ga > 0.83 ? 0 : (ga > 0.5 ? 1 : (ga > 0.17 ? 2 : 0));
    // (and the finer classes: rusty orange, painted pink, tile cyan, wood brown, walls green)
    float ml = pix_tag;
    int mf = ml > 0.9975 || ml <= 0.985 ? 0 : (ml > 0.9925 ? 1 : 2);
    c = mat == 1 ? (mf == 1 ? vec3(1.0, 0.5, 0.05) : (mf == 2 ? vec3(1.0, 0.3, 0.8) : vec3(1.0, 0.1, 0.1)))
                 : (mat == 2 ? (mf == 1 ? vec3(0.1, 0.9, 0.9) : vec3(0.1, 0.3, 1.0))
                             : (mf == 1 ? vec3(0.45, 0.25, 0.1) : (mf == 2 ? vec3(0.2, 0.7, 0.2) : c * 0.4)));
  }
  float mk = materials > 1.5 ? (tex_coord.x < 0.5 ? 1.0 : 0.0) : materials;
  if (mk > 0.0 && z > 0.0 && z < 2.0 * PBR_METAL_FADE * 4096.0 && WS_DRY) {
    float ga = pix_normal.a;
    int mat = ga > 0.83 ? 0 : (ga > 0.5 ? 1 : (ga > 0.17 ? 2 : 0));
    if (mat != 0) {
      // the finer class (tfrag3.frag), the normal's length a step under 1.0: metal 1 rusty, 2
      // painted; glossy 1 tile
      float mlen = pix_tag;
      int mfine = mlen > 0.9975 || mlen <= 0.985 ? 0 : (mlen > 0.9925 ? 1 : 2);
      vec3 nn = surf_n;
      vec3 vdir = normalize(p);
      // how rough each is: bare metal the most, then tile and paint; glass stays the clearest
      float rough = (mat == 1 ? (mfine == 2 ? 0.07 : 0.13) : (mfine == 1 ? 0.08 : 0.035)) * reflect_rough;
      // (true PBR: the map's roughness against its class's own (tfrag3.frag's PBR_R: metal 0.35,
      // painted 0.4, glossy 0.12, tile 0.25): worn patches duller, polished ones sharper)
      if (pbr_rough >= 0.0) {
        float base = mat == 1 ? (mfine == 2 ? 0.4 : 0.35) : (mfine == 1 ? 0.25 : 0.12);
        rough *= clamp(pbr_rough / base, 0.5, 2.0);
      }
      vec3 r = rough_reflection(p, vdir, nn, z, sqrt(rough * rough + min(n_var, tune_spec_aa_max)));
      float facing = clamp(dot(-vdir, nn), 0.0, 1.0);
      float hit;
      // (rust reflects nothing: no trace)
      vec3 refl = mat == 1 && mfine == 1 ? c : trace_reflection(p, r, z, hit);
      float mfade = pbr_rough >= 0.0 ? PBR_METAL_FADE : 60.0;
      float fade = (1.0 - smoothstep(mfade * 4096.0, 2.0 * mfade * 4096.0, z)) * reflect_amount;
      // specular occlusion (Lagarde): crevices and undersides kept a sky-bright reflection, plastic in
      // the shaded corners; the AO takes it away, more where the gloss is rough
      fade *= mix(1.0, clamp(pow(facing + ao, exp2(-16.0 * rough - 1.0)) - 1.0 + ao, 0.0, 1.0), tune_spec_occ);
      // (a reflection that found nothing it can trust: less of it, the surface's own color shows;
      // was a smeared copy of whatever stood in front, or the flat fog color on walls facing us)
      fade *= mix(REFL_MISS_KEEP, 1.0, refl_conf);
      // the sun's highlight, where the sun reaches (its shadow, 28 reads, only where one shows:
      // elsewhere it is under a fifth of a step of the screen's 255)
      float sr = max(dot(r, sun_dir.xyz), 0.0);
      float glint = mat == 1 ? (mfine == 1 ? pow(sr, 6.0) * 0.25
                                           : (mfine == 2 ? pow(sr, 120.0) * 0.7 + pow(sr, 20.0) * 0.06
                                                         : pow(sr, 64.0) * 2.0 + pow(sr, 12.0) * 0.45))
                             : (mfine == 1 ? pow(sr, 150.0) : pow(sr, 300.0) * 2.0);
      float sunlit = 0.0;
      if (glint > 0.0002 && sun_dir.w > 0.0 && dot(nn, sun_dir.xyz) > 0.0) {
        sunlit = 1.0;
        if (shadow_strength > 0.0) {
          sunlit -= sun_shadow(view_to_world * (p + nn * (0.08 * 4096.0 + z * 0.002)) + cam_pos);
        }
        sunlit *= ao;
      }
      float lum = max(dot(c, vec3(0.3, 0.59, 0.11)), 0.02);
      if (mat == 1 && mfine == 1) {
        // rust: only a dull, wide sheen in its own color
        c += c * (clamp(c / lum, 0.0, 2.0) * 0.5 + 0.5) * glint * sunlit * mk;
      } else if (mat == 1 && mfine == 2) {
        // paint: a coat over the color: the surroundings only at grazing angles, untinted
        float f = 0.04 + 0.96 * pow(1.0 - facing, 5.0);
        c = mix(c, refl, clamp(f * 0.5 + 0.05, 0.0, 1.0) * mk * fade);
        c += vec3(1.0, 0.97, 0.92) * glint * sunlit * mk;
      } else if (mat == 1) {
        vec3 tint = clamp(c / lum, 0.0, 2.0) * 0.5 + 0.5;
        float f = 0.5 + 0.5 * pow(1.0 - facing, 5.0);
        c = mix(c, refl * tint * (0.5 + lum), f * 0.55 * mk * fade);
        c += c * tint * glint * sunlit * mk;
      } else if (mfine == 1) {
        // tile: glazed, softer than glass
        float f = 0.04 + 0.96 * pow(1.0 - facing, 5.0);
        c = mix(c, refl, clamp(f * 0.35 + 0.03, 0.0, 1.0) * mk * fade);
        c += vec3(1.0, 0.95, 0.85) * glint * sunlit * mk;
      } else {
        float f = 0.04 + 0.96 * pow(1.0 - facing, 5.0);
        c = mix(c, refl, clamp(f * 0.45 + 0.06, 0.0, 1.0) * mk * fade);
        c += vec3(1.0, 0.95, 0.85) * glint * sunlit * mk;
      }
      if (abs(tune_hiz_dbg - 4.0) < 0.5) {
        c = vec3(refl_conf);  // (test: how far the reflection is trusted, black = not at all)
      }
      // the lamps' highlights on it (a factory's pipes, a car's paint at night): metal's broad and
      // tinted by the metal, gloss tight and in the lamp's own color
      light_near_read(p.z);
      int mw = 0;
      uint mb = g_light_near[0];
      while (true) {
        if (mb == 0u) {
          if (++mw > 4) {
            break;
          }
          mb = g_light_near[mw];
          continue;
        }
        int i = findLSB(mb) + 32 * mw;
        mb &= mb - 1u;
        vec3 tl = light_pos[i].xyz - p;
        float d = length(tl);
        float rr = d / max(light_pos[i].w, 1.0);
        // (out to 1.6 radii for a main light, 1 for the others, by its eased share: the tiles hold a
        // light that far and no further)
        float hreach = 1.0 + 0.6 * light_share[i].x;
        if (rr < hreach) {
          float lr = max(dot(r, tl / max(d, 1.0)), 0.0);
          float near = 1.0 - smoothstep(0.5, hreach, rr);
          vec3 tint = mat == 1 && mfine != 2 ? clamp(c / lum, 0.0, 2.0) * 0.5 + 0.5 : vec3(1.0);
          float sp = mat == 1 ? (mfine == 1 ? pow(lr, 8.0) * 0.25 : (mfine == 2 ? pow(lr, 80.0) * 0.8 : pow(lr, 40.0) * 0.9))
                              : (mfine == 1 ? pow(lr, 120.0) : pow(lr, 150.0) * 1.6);
          // (not a sign's own light on its own picture: the board behind it is metal, and the light
          // stands right in front of it, so its highlight lay over the whole poster in the poster's hue)
          c += light_color[i].rgb * tint * sp * near * mk * fade * (1.0 + night_dark.x) *
               (abs(light_color[i].a - 1.25) < 0.1 ? g_glow_keep : 1.0);
        }
      }
    }
  }

  // wet ground: puddles in the dips of a world-space noise, raindrop rings in them, and the
  // surroundings reflected (strongest in the puddles and at grazing angles: the neon on a wet street)
  if (wet > 0.01 || wet_flat * puddle_level * rain_wet > 0.01) {
    vec3 ww = (view_to_world * p + cam_pos) / 4096.0;
    // wide puddles: low-frequency dips with a ragged rim. A thunderstorm floods them wider; as they
    // dry they draw back into the deepest dips, still water while the street around has dried
    // (no puddles without their water: the damp streets, a shower's first frame. None of the
    // noise's taps then, nor the dips' twelve)
    bool pools = puddle_level > 0.0;
    float pd = pools ? gnoise(ww.xz * 0.22) + 0.45 * gnoise(ww.xz * 0.7 + 7.1) + 0.12 * gnoise(ww.xz * 3.1 + 2.3) : 0.0;
    // (in the ground's real dips, as the depth buffer shows them: ground_hollow. The noise only
    // rags their rims and, in a downpour, floods the level ground. Past 50-70 m, where the dips get
    // too few pixels, the ground counts as level, the same rule without them: the bare noise there
    // made half the far ground puddles against a few near, a ring around the camera at 50-70 m that
    // from a low camera lay across the desert as a dark band of reflected sky, in rain and for
    // minutes after. tune_water_dbg 42: the noise everywhere; 43: the puddles, blue; 46: the bare
    // noise past 70 m, as before)
    // (the desert's sand and the rock lying on it, by their normals' length: tfrag3.frag, hfrag.frag)
    float sand_px = max(max(step(0.85, pix_tag) * step(pix_tag, 0.95), on_sand), rock_tag);
    if (pools && abs(tune_water_dbg - 42.0) > 0.5 && dot(wet_n, up_view) > 0.85) {
      float far_k = smoothstep(50.0 * 4096.0, 70.0 * 4096.0, z);
      float hol = z < 70.0 * 4096.0 ? ground_hollow(p, sand_px) * (1.0 - far_k) : 0.0;
      // (a dip of 1 cm is a full puddle; level ground only in the noise's highest spots)
      float pd_h = (hol - 0.004) * 40.0 + 0.25 * pd - 0.05;
      pd = abs(tune_water_dbg - 46.0) < 0.5 ? mix(pd_h, pd, far_k) : pd_h;
    }
    float spread = 0.22 * weather2.x - 0.3 * (1.0 - puddle_level);
    float puddle = smoothstep(-0.12 - spread, 0.02 - spread, pd) * smoothstep(0.85, 0.95, dot(wet_n, up_view)) *
                   (1.0 - smoothstep(350.0 * 4096.0, 700.0 * 4096.0, z)) * step(0.001, puddle_level) *
                   rain_wet;
    // (sand drinks the rain: it darkens, with no puddles on it and no mirror. The rocks' reflections
    // lay on the beach as dark shards with hard edges)
    float drinks = step(0.85, pix_tag) * step(pix_tag, 0.95) * (1.0 - tune_sand_mirror);
    puddle *= 1.0 - drinks;
    float soaked = wet;
    float water = min(puddle_level * 3.0, 1.0);
    if (abs(tune_water_dbg - 43.0) < 0.5 || abs(tune_water_dbg - 51.0) < 0.5) {
      c = mix(c, vec3(0.0, 0.3, 1.0), puddle * 0.8);
    }
    // (test: the dips red, the bumps green: 1 cm full; 49: as the old average measured them)
    if (abs(tune_water_dbg - 47.0) < 0.5 || abs(tune_water_dbg - 49.0) < 0.5) {
      float hh = ground_hollow(p, sand_px) * 100.0;
      c = vec3(clamp(hh, 0.0, 1.0), clamp(-hh, 0.0, 1.0), 0.0);
    }
    wet = max(wet, puddle * wet_flat * water);
    // (a damp dark rim around a drying puddle)
    float rim = smoothstep(-0.2 - spread, -0.12 - spread, pd) * wet_flat * water * (1.0 - puddle) * rain_wet * (1.0 - drinks);
    c *= 1.0 - 0.25 * puddle * wet - 0.3 * max(wet - soaked, 0.0) - 0.15 * max(rim - soaked, 0.0);
    vec2 rip = weather.x > WEATHER_SEEN && z < 20.0 * 4096.0 ? rain_ripples(ww.xz, weather.z) * weather.x * rain_wet *
                                     (1.0 - smoothstep(8.0 * 4096.0, 20.0 * 4096.0, z))
                               : vec2(0.0);
    // outside the puddles the wet ground is rough: a fine noise breaks its reflection up
    vec2 rough = z < 30.0 * 4096.0 ? vec2(gnoise(ww.xz * 9.0), gnoise(ww.xz * 9.0 + 5.3)) * (1.0 - puddle) *
                                         (1.0 - smoothstep(10.0 * 4096.0, 30.0 * 4096.0, z))
                                   : vec2(0.0);
    float tw = weather.z;
    vec2 wave = puddle > 0.0 ? vec2(gnoise(ww.xz * 2.2 + vec2(tw * 0.35, tw * 0.2)),
                                    gnoise(ww.xz * 2.2 + vec2(5.0 - tw * 0.25, tw * 0.3))) * 0.07 +
                               vec2(gnoise(ww.xz * 7.0 + tw * 0.6), gnoise(ww.xz * 7.0 + 3.3 - tw * 0.5)) * 0.025
                             : vec2(0.0);
    vec2 bend = rip * (0.15 + 0.6 * puddle) + rough * 0.35 + wave * puddle;
    if (splash_count > 0 && z < 25.0 * 4096.0) {
      bend += step_ripples(ww.xz) * puddle;
    }
    vec3 n2 = normalize(wet_n + right_view * bend.x + fwd_view * bend.y);
    vec3 vdir = normalize(p);
    vec3 r = reflect(vdir, n2);
    float facing = clamp(dot(-vdir, n2), 0.0, 1.0);
    float f = 0.02 + 0.98 * pow(1.0 - facing, 5.0);
    float amount = wet * (0.2 + 0.4 * puddle) * clamp(f * 1.3 + 0.12 * puddle + 0.03, 0.0, 1.0) *
                   mix(wet_gloss, 1.0, puddle);
    // (the damp streets: a thin film on smooth paving, a clearer mirror at grazing angles than
    // rough soaked ground, tune_damp_refl)
    amount = max(amount, damp_px * tune_damp_refl * clamp(f * 1.3 + 0.03, 0.0, 1.0) * wet_gloss);
    // (specular occlusion, as on the glossy materials: no sky in a wet crevice)
    float spec_occ = mix(1.0, clamp(pow(facing + ao, exp2(-16.0 * 0.1 - 1.0)) - 1.0 + ao, 0.0, 1.0), tune_spec_occ);
    amount *= spec_occ * (1.0 - drinks);
    // (damp alone, no rain's wet and no puddles: the reflection is traced only where the sheen
    // shows, seen from low over the street (it fades in from 3 to 6 %), a short way (g_refl_steps)
    // and never with the levels' traced fallback)
    bool damp_only = !pools && weather.w <= 0.0;
    if (damp_only) {
      amount *= smoothstep(0.03, 0.06, amount);
    }
    float streak_k = tune_streak * max(damp_px, tune_streak_rain * soaked * clouds.w) *
                     (1.0 - smoothstep(90.0 * 4096.0, 130.0 * 4096.0, z));
    float hit = 0.0;
    g_refl_len = 1e30;
    if ((!damp_only && drinks < 1.0) || amount > 0.0) {
      g_refl_len_want = streak_k > 0.004;
      g_refl_rt = damp_only ? 0.0 : 1.0;
      g_refl_steps = damp_only && abs(tune_damp_dbg - 5.0) > 0.5 ? 12 : 1000;
      vec3 refl = trace_reflection(p, r, z, hit);
      g_refl_len_want = false;
      g_refl_rt = 1.0;
      g_refl_steps = 1000;
      // a sheen, not a mirror: the ground's own color stays, dimmer reflections outside the puddles
      refl = mix(refl, c, 0.25 * (1.0 - puddle));
      c = mix(c, refl, amount);
      if (abs(tune_damp_dbg - 2.0) < 0.5 && damp_only) {
        c = mix(c, vec3(1.0, 0.0, 0.0), 0.5);
      }
    }
    // the lamps on the damp street: the film's fine ripples draw each one's image out into a long
    // streak toward the eye, reaching far past the lamp's own pool (a street after rain at night).
    // The lobe of a surface whose slopes spread tune_streak_w.x along the view and .y across it,
    // around the mirrored lamp: at a low angle that is a line many times longer than wide. The
    // main lights only (the lamps and the glowing surfaces, a sign's as wide as its light), by
    // their eased share; not a lamp behind a wall
    if (streak_k > 0.004 && light_count > 0) {
      vec3 ve = -vdir;
      // (the street's own plane, with a quarter of the paving's relief: by each brick's own tilt
      // the thin lobe fell apart into stray sparks, no streak left)
      vec3 sn = normalize(mix(up_view, wet_n, tune_streak_bump));
      float vn = dot(ve, sn);
      vec3 st = ve - sn * vn;  // (the view along the ground)
      float stl = length(st);
      st = stl > 1e-3 ? st / stl : fwd_view;
      vec3 sb = cross(sn, st);
      vec3 r0 = reflect(vdir, sn);
      float kt = 1.0 / sq(max(tune_streak_w.x, 0.02));
      float wa = clamp(tune_streak_w.y, 0.005, 0.3);
      float wb = wa * wa;
      float cull_b = 6.9 * sq(1.0 + vn);
      float rh2 = max(1.0 - sq(dot(vdir, up_view)), 1e-4);
      vec3 wpos = vec3(0.0), wnrm = vec3(0.0);
      vec3 ssum = vec3(0.0);
      // (cost: only the lamps whose streak may cross this pixel's column of the screen, the tiles'
      // last row: the two or three ahead of it. Every main light at every damp pixel took 1.3 ms
      // at 2560x1600. Which they are, and their kind, C++ has seen to)
      int scol = clamp(int(tex_coord.x * 64.0), 0, 63);
      uvec4 scw = texelFetch(tex_T28, ivec2(scol >> 1, 38), 0);
      uint sbits[2] = uint[2]((scol & 1) == 0 ? scw.r : scw.b, (scol & 1) == 0 ? scw.g : scw.a);
      for (int sw = 0; sw < 2; sw++)
      for (uint sbit = sbits[sw]; sbit != 0u; sbit &= sbit - 1u) {
        int i = findLSB(sbit) + 32 * sw;
        vec3 tl = light_pos[i].xyz - p;
        float d2 = dot(tl, tl);
        float dr = dot(tl, r0);
        float db = dot(tl, sb);
        bool glow = abs(light_color[i].a - 1.25) < 0.1;
        // (its light's own size seen from here widens the streak: a lamp 25 cm, a glowing surface 1.2 m)
        float src = glow ? 1.2 * 2048.0 : 0.25 * 2048.0;
        // (only the lamps within 60 degrees of the mirrored view and near its plane get further:
        // past that the lobe is under a thousandth)
        if (dr <= 0.0 || dr * dr < 0.25 * d2 || db * db > cull_b * (wb * d2 + src * src)) {
          continue;
        }
        float share = light_share[i].x;
        float d = sqrt(d2);
        vec3 h = tl / d + ve;  // (the half vector, not unit: only its direction counts)
        float hn = dot(h, sn);
        if (hn < 0.05) {
          continue;
        }
        vec3 hp = h - sn * hn;
        float ht = dot(hp, st);
        float hb2 = max(dot(hp, hp) - ht * ht, 0.0);
        float sp = exp(-(ht * ht * kt + hb2 / (wb + sq(src / d))) / (hn * hn));
        // (the window: the streak ends, softly, at the width its column's list was made with (C++,
        // the tiles' row 38): its bearing from the eye off the lamp's. Wider for a lamp close by)
        vec3 lv = light_pos[i].xyz;
        float lx2 = max(dot(lv, lv) - sq(dot(lv, up_view)), 4096.0 * 4096.0);
        float lx = sqrt(lx2);
        float sw2 = sq(2.2 * (wa * (1.0 + 4.0 * 4096.0 / lx) + src / lx));
        sp *= 1.0 - smoothstep(0.45 * sw2, sw2, sq(dot(cross(up_view, lv), vdir)) / (lx2 * rh2));
        if (sp < 0.004) {
          continue;
        }
        // (a lamp with a shadow map: by the map, where the streak is more than a trace; the others
        // where the mirrored ray met the scene well before the lamp)
        int ls = light_shadow > 0.0 && sp > 0.02 ? lamp_map_slot(i) : -1;
        if (ls >= 0) {
          if (wpos.x == 0.0) {
            wpos = view_to_world * (p + wet_n * (0.05 * 4096.0 + z * 0.003)) + cam_pos;
            wnrm = view_to_world * wet_n;
          }
          vec3 wsh = lamp_shadow_of(i);
          sp *= 1.0 - wsh.x * wsh.z * (1.0 - lamp_map_lit1(i, ls, wpos, wnrm));
        }
        sp *= 1.0 - 0.9 * hit * (1.0 - smoothstep(0.6 * d, 0.9 * d, g_refl_len));
        // (fading slowly with the distance: a lamp's image in a film at a low angle keeps its
        // brightness far past its pool, what its light loses by the distance the angle gives back)
        float rr = d / max(light_pos[i].w, 4096.0);
        ssum += light_color[i].rgb * (share * sp / (1.0 + 0.008 * rr * rr));
      }
      // (a soft ceiling: a few close lamps don't burn a white hole; brighter from low, as a film
      // of water mirrors; the grain of the paving in it up close)
      ssum /= 1.0 + max(ssum.r, max(ssum.g, ssum.b));
      vec3 streak = ssum * streak_k * (0.12 + 0.88 * pow(1.0 - clamp(vn, 0.0, 1.0), 3.0)) *
                    (1.0 + 0.8 * rough.x) * wet_gloss * mix(1.0, spec_occ, 0.5) * (1.0 + night_dark.x);
      c = abs(tune_damp_dbg - 3.0) < 0.5 ? streak : c + streak;
      if (abs(tune_damp_dbg - 4.0) < 0.5) {
        c = vec3(0.0, 0.0, float(bitCount(sbits[0]) + bitCount(sbits[1])) * 0.125);
      }
    }
    // splashes: drops hitting the ground, each a bright crown spreading for a tenth of a second
    if (weather.x * rain_wet > WEATHER_SEEN && z < 15.0 * 4096.0) {
      float spl = 0.0;
      for (int k = 0; k < 4; k++) {
        float cs = k == 0 ? 0.3 : 0.45;
        vec2 cell = floor(ww.xz / cs + float(k) * 0.5);
        float h = hash1(cell + float(k) * 13.0);
        float cyc = weather.z * (2.2 + h) + h * 9.0;
        float ph = fract(cyc);
        if (hash1(cell + floor(cyc) * 1.91) < 0.5) {
          vec2 ctr = (cell + 0.2 + 0.6 * vec2(fract(h * 7.3), fract(h * 31.7)) - float(k) * 0.5) * cs;
          float dd = length(ww.xz - ctr);
          float rad = 0.015 + ph * 0.07;
          float life = 1.0 - smoothstep(0.0, 0.12, ph * 0.45);
          spl += exp(-sq((dd - rad) / 0.01)) * life + exp(-dd * dd / 0.0002) * life * 0.6;
        }
      }
      float fade = 1.0 - smoothstep(6.0 * 4096.0, 15.0 * 4096.0, z);
      c += (fog_color * 0.5 + 0.22) * spl * fade * weather.x * rain_wet * 0.55;
    }
    // further out: the drops as sparkles about a pixel big, on what faces up, out to 350 m
    if (weather.x * rain_wet > WEATHER_SEEN && z > 6.0 * 4096.0 && z < 350.0 * 4096.0 && dot(wet_n, up_view) > 0.7) {
      float spk = rain_sparkles(ww.xz, weather.z, z / 4096.0 * pixel_rad);
      float fade = smoothstep(6.0 * 4096.0, 15.0 * 4096.0, z) *
                   (1.0 - smoothstep(220.0 * 4096.0, 350.0 * 4096.0, z)) *
                   smoothstep(0.7, 0.9, dot(wet_n, up_view));
      c += (fog_color * 0.5 + 0.22) * min(spk, 1.0) * fade * weather.x * rain_wet * 0.6;
    }
  }

  // relief: the texture's light and dark read as small bumps (bright = raised), lit by the sun:
  // the normal tilts along the brightness slope on the surface; near only, not across edges
  float rk = relief > 1.5 ? (tex_coord.x < 0.5 ? 1.0 : 0.0) : relief;
  // (true PBR: the normal here without the map's bumps, and how much more edge-on it is seen than the
  // flat face it lies on. Past the relief's 40 m only where the Fresnel below would take more for it.
  // Nothing to do without the level's normals: the Performance preset)
  vec3 own_n = surf_n;
  float lean = 0.0;
  if (pbr_rough >= 0.0 && pix_normal.a > 0.17 && sun_dir.w > 0.0 && z > 0.0 &&
      z < PBR_FAR * 4096.0 && WS_DRY) {
    vec3 v = normalize(-p), face = depth_normal(tex_coord, p);
    face = dot(face, v) > 0.0 ? face : surf_n;  // (also a NaN's way out: sky on both sides of it)
    if (z < 40.0 * 4096.0 || dot(surf_n, v) < min(dot(face, v), 0.5)) {
      own_n = own_normal(p, surf_n, face);
      lean = max(dot(face - own_n, v), 0.0);
    }
  }
  // (the texture's own normal map is in surf_n already: the shade of its bumps against that normal,
  // stronger in the sun, kept a little in the shade, out to 40 m)
  if (pbr_rough >= 0.0 && rk > 0.0 && sun_dir.w > 0.0 && z > 0.0 && WS_DRY) {
    float fade = 1.0 - smoothstep(30.0 * 4096.0, 40.0 * 4096.0, z);
    float shade = dot(surf_n - own_n, sun_dir.xyz);
    // (the dark side rolled off: clamped at -0.5 a pit turned from a low sun went to a fifth of its light,
    // a black speckle close up that the same ground's mips never show farther on; with
    // shaders.tune_ground_fine < 0 as before)
    if (tune_ground_fine >= 0.0 && shade < 0.0) {
      shade = -PBR_RELIEF_DARK * (1.0 - exp(shade / PBR_RELIEF_DARK));
    }
    c *= 1.0 + clamp(shade, -0.5, 0.5) * PBR_RELIEF * rk * fade * ao * mix(0.35, 1.0, sun_lit);
    rk = 0.0;
  }
  if (rk > 0.0 && sun_dir.w > 0.0 && z > 0.0 && z < 30.0 * 4096.0 && WS_DRY) {
    vec2 tx = vec2(texel.x, 0.0), ty = vec2(0.0, texel.y);
    float dr = texture(tex_T3, tex_coord + tx).r, dl = texture(tex_T3, tex_coord - tx).r;
    float du = texture(tex_T3, tex_coord + ty).r, dd = texture(tex_T3, tex_coord - ty).r;
    vec3 pr = view_pos(tex_coord + tx, dr), pl = view_pos(tex_coord - tx, dl);
    vec3 pu = view_pos(tex_coord + ty, du), pd = view_pos(tex_coord - ty, dd);
    float span = 0.004 * z + 0.05 * 4096.0;
    if (abs(pr.z - pl.z) < span && abs(pu.z - pd.z) < span) {
      vec3 nn = surf_n;
      float gx = luma(texture(tex_T0, tex_coord + tx).rgb) - luma(texture(tex_T0, tex_coord - tx).rgb);
      float gy = luma(texture(tex_T0, tex_coord + ty).rgb) - luma(texture(tex_T0, tex_coord - ty).rgb);
      vec3 t = normalize(pr - pl), b = normalize(pu - pd);
      // slope per pixel, a little more where the surface is seen at an angle (its texels stretch)
      vec3 nb = normalize(nn - (t * gx + b * gy) * 1.6);
      float fade = 1.0 - smoothstep(12.0 * 4096.0, 30.0 * 4096.0, z);
      float shade = dot(nb, sun_dir.xyz) - dot(nn, sun_dir.xyz);
      c *= 1.0 + clamp(shade, -0.5, 0.5) * 0.75 * rk * fade * ao;
    }
  }

  // sun relight: the game's light is baked per vertex; shade each pixel a little more by how it
  // faces the sun, with normals rebuilt from the depth buffer (the levels have none)
  if (relight > 0.0 && sun_dir.w > 0.0 && z > 0.0 && WS_DRY) {
    vec3 nn = surf_n;
    float ndl = dot(nn, sun_dir.xyz);
    // (characters, merc2.frag's 0.45-long normals: the game shades their dark side already)
    float ctag = pix_tag;
    if (ctag > 0.3 && ctag < 0.55) {
      ndl = max(ndl, -0.1);
    }
    float k = relight * (1.0 - smoothstep(150.0 * 4096.0, 300.0 * 4096.0, z));
    c *= 1.0 + k * clamp(ndl, -0.6, 1.0) * 0.35;
  }

  // true PBR: the sun's highlight, GGX (Trowbridge-Reitz) with Smith's visibility and Schlick's
  // Fresnel, on the plain classes the level coded a roughness for (stone, sand, rock, walls, wood;
  // metal and glass keep their own below, their roughness from the map). The game's light is baked:
  // the sun's strength here is read back from the picture (lit color over the texture's own), the
  // diffuse loses what the Fresnel reflects (energy conserving), and it all goes where the sun
  // reaches (shadow map, AO). Constants only (no uniforms: enh_composite.frag's limit)
  if (pbr_rough >= 0.0 && pix_normal.a > 0.83 && sun_dir.w > 0.0 && z > 0.0 && WS_DRY &&
      z < PBR_FAR * 4096.0) {
    vec3 n = surf_n;
    vec3 v = normalize(-p);
    vec3 l = sun_dir.xyz;
    float ndl = dot(n, l);
    // (lean: the rim normals above were seen edge-on, the Fresnel took half the light of whole faces of
    // the slabs, black up to their edges)
    float ndv = clamp(dot(n, v) + lean, 1e-3, 1.0);
    // (specular AA: the normal's spread in the pixel widens the lobe)
    float a = max(pbr_rough * pbr_rough, 0.002);
    a = sqrt(a * a + min(n_var, tune_spec_aa_max));
    // energy: what the surface reflects at this angle (roughness-aware Schlick) isn't diffuse
    float fv = pow(1.0 - ndv, 5.0);
    float f_view = PBR_F0 + (max(1.0 - pbr_rough, PBR_F0) - PBR_F0) * fv;
    float fade = 1.0 - smoothstep(PBR_FAR * 0.6 * 4096.0, PBR_FAR * 4096.0, z);
    c *= 1.0 - f_view * PBR_DIFFUSE_LOSS * fade;
    if (ndl > 0.0 && sun_lit > 0.0) {
      vec3 h = normalize(l + v);
      float ndh = max(dot(n, h), 0.0);
      float a2 = a * a;
      float dd = ndh * ndh * (a2 - 1.0) + 1.0;
      float D = a2 / (3.14159 * dd * dd);
      // (Smith-GGX height-correlated, approximated: Karis' Schlick-GGX)
      float kk = a * 0.5;
      float vis = 0.25 / ((ndl * (1.0 - kk) + kk) * (ndv * (1.0 - kk) + kk));
      float F = PBR_F0 + (1.0 - PBR_F0) * pow(1.0 - max(dot(v, h), 0.0), 5.0);
      // the sun's light on it: the baked picture over the texture's own color (pi: Lambert's)
      float e = clamp(luma(c) / max(luma(pbr_albedo), 0.08), 0.2, 2.5) * 3.14159 * PBR_SUN_SHARE;
      float spec = D * vis * F * ndl * e * sun_lit * ao * fade;
      vec3 sc = sun_color() * spec * PBR_SPEC;
      // (rolled off: a near-mirror grain under the noon sun doesn't burn white)
      c += sc / (1.0 + max(sc.r, max(sc.g, sc.b)) * 0.5);
    }
  }

  // the sky: ours by day over the game's (its painted clouds go), the game's at night; the lightning
  // bolt behind the clouds; the cloud volume over both; greyer under rain
  // (the game's painted cloud cards kilometers out above the horizon count as sky: ours replaces
  // them by day, by night they're smoothed into the game's sky)
  float bolt_light = 0.0;
  float sky_kept = 0.0;  // the game's lights over its night sky, kept as drawn
  float sky_cl_trans = 1.0;  // how much of our sky shows through the cloud volume (the sun's disk below)
  vec3 sky_light = vec3(0.0);
  float sky_k = z == 0.0 ? 1.0
                         : smoothstep(2800.0 * 4096.0, 4000.0 * 4096.0, z) *
                               smoothstep(0.04, 0.09, world_dir(ray).y) * step(0.0, clouds.x - 0.001);
  // (under a roof the game's own sky through the windows: ours, pale and bright at noon, filled the
  // palace's honeycomb panes between their lines, a white pane where vanilla shows the clouds)
  sky_k *= 1.0 - enclosed * tune_sky_enclosed;
  if (sky_k > 0.0 && WS_DRY) {
    vec3 c0 = c;
    if (clouds.x > 0.0) {
      vec3 sky = sky_color(ray);
      // (the desert's morning: ours, not the game's brown dawn sky)
      float game_w = clouds.w * (1.0 - sky_day);
      c = mix(c, sky, clouds.x * (1.0 - game_w));
      // the game's own sky by night, dawn and dusk: its painted cloud cards (far geometry, here as
      // sky at any hour) smoothed away: sharp dark cut-outs drifting across it; its colors and its
      // gradient kept, ours are the clouds
      if (game_w > 0.0) {
        c = mix(c, game_sky_around(uv, c, vec2(0.3, 0.035)), clouds.x * game_w);
      }
      vec4 cl = cloud_info.x > 0.0 ? cloud_fetch(uv) : vec4(0.0, 0.0, 0.0, -1.0);
      if (cl.a < 0.0) {
        cl = cloud_volume(ray, pixel_angle() / 6.2832, mix(sky, c, game_w));
      }
      c = mix(c, c * cl.a + cl.rgb, clouds.x);
      sky_cl_trans = mix(1.0, clamp(cl.a, 0.0, 1.0), clouds.x);
      // (the sprites in front of it: the chimneys' smoke, glows)
      // (the sun's and moon's glows among them: their faint outskirts stopped at the quad's edge, a
      // square over our sky, so the faintest light is let go; and their core, clipped white in the
      // game's picture, had nothing left to add over a sky as bright: a hollow lilac ring. Where the
      // sprites clipped the game's sky to white it stays white)
      // (let go by a soft gate, not by taking the edge's level off all of it: that thinned every
      // halo by as much, their middle too; tune_fx_sky_edge < 0: that old subtraction)
      vec3 fr_pos = max(fx_rest, 0.0);
      float fx_edge = abs(tune_fx_sky_edge);
      vec3 fr = fx_rest - fr_pos +
                (tune_fx_sky_edge < 0.0
                     ? max(fr_pos - fx_edge, 0.0) * (1.0 + fx_edge * 4.0)
                     : fr_pos * smoothstep(vec3(0.5 * fx_edge), vec3(1.5 * fx_edge + 1e-6), fr_pos));
      c = max(c + fr * clouds.x * (1.0 - game_w), 0.0);
      if (fx_day > 0.0 && z == 0.0 && tune_fx_sky_core > 0.0) {
        vec3 f1s = textureLod(tex_T23, vec3(uv, 1.0), 0.0).rgb;
        float core = smoothstep(0.93, 0.99, min(f1s.r, min(f1s.g, f1s.b))) * smoothstep(0.01, 0.04, luma(fx_all));
        c = max(c, vec3(tune_fx_sky_core * core * clouds.x * (1.0 - game_w)));
      }
      // (and what the game drew over its sky without depth: the palace's honeycomb windows, glass
      // and grates, went with the sky, blown to a white pane. Their lines put back over ours: where
      // the levels changed the game's sky (sky_over), and sharply, against what they did 3 px
      // around. Not by the picture's own contrast: that also took every sky pixel at a mountain's
      // edge (grey halos) and the game's painted cloud wisps. A soft cloud card the level draws
      // changes the sky evenly; a mountain's pixels around don't count)
      float day_keep = 0.0;  // (how much of the game's pixel that put back: the dusk beams below skip it)
      // (the sun low: the searchlights' light, see below; tune_sky_keep_night 2: by night only)
      float dusk_l = tune_sky_keep_night > 0.0 && tune_sky_keep_night < 1.5 ? min(1.0, dusk * 3.0) : 0.0;
      if (z == 0.0 && tune_sky_keep > 0.0 && sky_copy > 0.0) {
        vec3 dc = sky_over(uv);
        float sharp = 0.0;
        for (int i = 0; i < 4; i++) {
          vec2 q = uv + vec2(i == 0 ? 3.0 : i == 1 ? -3.0 : 0.0, i == 2 ? 3.0 : i == 3 ? -3.0 : 0.0) * texel;
          if (textureLod(tex_T3, q, 0.0).r > 1e-7) {
            continue;
          }
          sharp = max(sharp, length(sky_over(q) - dc));
        }
        float keep = smoothstep(tune_sky_keep_lo, tune_sky_keep_hi, min(length(dc), sharp)) *
                     clouds.x * (1.0 - game_w) * tune_sky_keep;
        // (not light drawn over the game's sky while the sun is low: the searchlights' streaks at
        // dawn came back as the game's pixel, dark hatched slabs over our pale morning sky (the
        // game's sky still night-dark there). Added as light below instead)
        keep *= 1.0 - dusk_l * smoothstep(0.0, 0.02, min(dc.r, min(dc.g, dc.b)));
        c = mix(c, c0, keep);
        day_keep = keep;
      }
      // (by night the same for the game's own sky: smoothing its cloud cards away took the lights
      // drawn over it too (Haven's tower beacon, its searchlights, the tower's lamps). Kept where
      // something brighter than the sky was drawn over it, sprites included (the game's whole
      // picture), added back over the night sky below (light: replacing the pixel drew a dark box
      // around the beacon's glow). The cards are darker cut-outs, and a sharpness test lost the
      // beacon's even core: a hollow ring)
      // (Weighed by the brightest such light around, not by the pixel's own: per pixel, the
      // searchlights' soft edges and their long fading tips were squared away (dc * w(dc)), the
      // beams flat hard-edged slabs cut off midway. Next to a bright core the faint light is kept
      // as drawn; faint light alone (the game's rain streaks, card seams) is still let go. "Around"
      // is a share of the screen's height (two rings, 1.2% and 3.5%): a fixed 10 px was a few
      // percent of a close beam, 100+ px wide at 2560x1600, and drew a box at the reach's edge)
      // (And over the game's far cloud cards too, not only where its sky shows: the beams were cut
      // clean where they crossed a card (smoothed away with it), slabs floating mid-air with hard
      // ends at the cards' edges. A card is darker than the sky copy, so what is brighter than the
      // sky there is light drawn over it)
      // (tune_sky_keep_night < 0: per pixel and only over the open sky, as before)
      // (And at dusk and dawn: the searchlights are on from 19:00 to 7:00, but this ran only in the
      // game's share of the sky (game_w, 0 at 19:00, full at 21:00), so the beams faded in over two
      // hours, gone at first over our dusk sky (its sharpness test above loses a soft beam). Over our
      // sky's share too while the sun is low, as the game drew them; the sprites there are already
      // put back with the effects (fx_rest above), so only what the sprites did not draw.
      // tune_sky_keep_night 2: by night only, as before)
      float dusk_w = clouds.x * (1.0 - game_w) * dusk_l * (1.0 - day_keep);
      if ((z == 0.0 || tune_sky_keep_night > 0.0) && tune_sky_keep_night != 0.0 && sky_copy > 0.0 &&
          (game_w > 0.0 || dusk_w > 0.0)) {
        vec3 g0 = textureLod(tex_T0, uv, 0.0).rgb;
        vec3 s0 = textureLod(tex_T25, uv, 0.0).rgb;
        vec2 hgt = vec2(texel.x / texel.y, 1.0);  // uv per screen height
        if (tune_sky_keep_night > 0.0 && luma(s0 - g0) > 0.02) {
          // (a light of the game's sky the level covered (its moon behind a cloud card): a beam
          // crossing it lost its light there, a dark disc in the beam. Against the sky around it)
          for (int i = 0; i < 4; i++) {
            vec2 q = uv + vec2(i == 0 ? 1.0 : i == 1 ? -1.0 : 0.0, i == 2 ? 1.0 : i == 3 ? -1.0 : 0.0) *
                              0.039 * hgt;
            s0 = min(s0, textureLod(tex_T25, q, 0.0).rgb);
          }
        }
        vec3 dc = max(g0 - s0, 0.0);
        float d0 = max(dc.r, max(dc.g, dc.b));
        float dm = d0;
        if (tune_sky_keep_night > 0.0 && d0 > 0.004) {
          const float kSkyKeepNear = 0.012;  // the rings, as a share of the screen's height
          const float kSkyKeepFar = 0.035;
          for (int i = 0; i < 16; i++) {
            float a = float(i) * 0.7854 + (i < 8 ? 0.0 : 0.3927);
            vec2 q = uv + vec2(cos(a), sin(a)) * (i < 8 ? kSkyKeepNear : kSkyKeepFar) * hgt;
            float zq = view_z(textureLod(tex_T3, q, 0.0).r);
            if (zq != 0.0 && zq < 2800.0 * 4096.0) {
              continue;  // (not over the sky or a far card there: a lit wall isn't a light)
            }
            vec3 dq = max(textureLod(tex_T0, q, 0.0).rgb - textureLod(tex_T25, q, 0.0).rgb, 0.0);
            dm = max(dm, max(dq.r, max(dq.g, dq.b)) * (i < 8 ? 1.0 : 0.7));
          }
        }
        float keep_s = smoothstep(tune_sky_night_lo, tune_sky_night_hi, dm);
        float keep_w = keep_s * clouds.x * game_w * min(abs(tune_sky_keep_night), 1.0);
        // (the stars dimmed behind the light itself, not over the whole reach: a dark band)
        sky_kept = tune_sky_keep_night > 0.0 ? keep_w * smoothstep(tune_sky_night_lo, tune_sky_night_hi, d0)
                                             : keep_w;
        // (a far card only partly counted as sky keeps the rest of the game's pixel already)
        sky_light = (dc * keep_w + max(dc - max(fx_all, 0.0), 0.0) * keep_s * dusk_w) * sky_k;
      }
      if (bolt.w > 0.0 && strike.w == 0.0) {
        bolt_light = d <= 1e-7 ? sky_lightning(ray, pixel_rad) : 0.0;
      }
    }
    c = mix(c, vec3(luma(c)) * 0.8 * vec3(0.82, 0.94, 1.15), weather.x * 0.3);
    c = mix(c0, c, sky_k);
    bolt_light *= sky_k;
    if (sky_k > 0.5) {
      z = 0.0;  // the weather below treats it as sky
    }
  }
  // a bolt striking the ground: over the sky and whatever is behind it
  if (strike.w > 0.0 && bolt.w > 0.0 && WS_DRY && (z == 0.0 || z > strike.z * 0.97)) {
    bolt_light = max(bolt_light, sky_lightning(ray, pixel_rad));
  }
  // the night sky: stars, the moon, a city's glow (over the game's sky)
  // (z is 0 everywhere when no depth was copied this frame, tex_T3 the 1x1 black texture: the
  // occlusion off, as in the Performance preset. The stars lay over the whole city)
  if (clouds.w > 0.01 && z == 0.0 && textureSize(tex_T3, 0).x > 1 && WS_DRY) {
    vec3 base = c;
    c *= 1.0 - 0.75 * night_dark.x;
    c += night_sky(ray, base, pixel_rad);
    // (a faint glow along the horizon, as a night sky has: the mountains' and the dunes'
    // silhouettes stand out against it instead of going black on black)
    float up_n = world_dir(ray).y;
    c += tune_night_horizon * vec3(0.55, 0.7, 1.0) * night_dark.x *
         smoothstep(-0.02, 0.03, up_n) * (1.0 - smoothstep(0.03, 0.3, up_n));
    c *= 1.0 - 0.5 * sky_kept;  // (the stars behind a beam dimmed)
  }
  c += sky_light;
  // the rainbow, where the sky shows past the rain (or far behind)
  if (weather2.z > 0.0 && sky_sun.w > 0.03 && WS_DRY && (z == 0.0 || z > 150.0 * 4096.0)) {
    float up = world_dir(ray).y;
    c += rainbow(ray) * weather2.z * 0.13 * smoothstep(-0.02, 0.06, up) *
         clamp(1.0 - sky_sun.w * 1.6, 0.0, 1.0) * (1.0 - clouds.w);
  }

  // Enhanced's fog (Jak 3): the air's haze along the view. As thick as at the camera along the
  // ground and under it (never denser below: a view down from a height stays as clear as a level
  // one), thinning by e every 1 / fog.y above it. Over the sky too, as if it were tune_fog_sky_m
  // away: a far roof and the sky behind it fade alike. At most fog.z of the picture: the light fog
  // a fifth of the far distance, the heavy one most of it. At night its color goes dark with the
  // scene (it was the day's: a pale veil over the dark streets), warmed a little by a city's lights
  float fog_veil = 0.0;
  float surf_share = 1.0;  // (bit 8: how much of the pixel's light is the surface's, not the air's before it)
  float surf_luma = luma(c);
  if (fog.z > 0.0) {
    float fdist = z > 0.0 ? length(p) : tune_fog_sky_m * 4096.0;
    float fk = dot(up_view, ray) * fdist * fog.y;
    float ftau = fdist * fog.x * (fk > 1e-3 ? (1.0 - exp(-fk)) / fk : 1.0);
    fog_veil = (1.0 - exp(-ftau)) * fog.z;
    // (the game's fog color is the clear sky's: greyer, and under a covered sky or as the heavy
    // fog, a cloud itself, nearly all grey. A sky-blue fog under grey clouds read as paint)
    vec3 fc = mix(fog_color, vec3(luma(fog_color)) * vec3(0.95, 0.99, 1.04),
                  max(max(0.55 * min(weather.x, 1.0), tune_fog_grey),
                      0.9 * max(smoothstep(0.35, 0.85, clouds.y), min(weather2.y, 1.0))));
    // (dimmed from the late dusk on only: at dawn and dusk the game's fog color is dark already)
    fc *= mix(1.0, tune_fog_night, smoothstep(0.5, 1.0, clouds.w)) * (1.0 - 0.85 * night_dark.x);
    fc += vec3(1.0, 0.55, 0.25) * city_glow * tune_fog_glow;
    if (z <= 0.0) {
      fc = max(fc, vec3(luma(c)) * vec3(0.95, 0.99, 1.04) * tune_fog_sky_lit);
    }
    fc *= 1.0 + tune_fog_sun * pow(max(dot(ray, sky_sun.xyz), 0.0), 6.0) * clamp(sky_sun.w * 2.5, 0.0, 1.0) *
                    (1.0 - clouds.w);
    // (fog glows around the lights in it: the bloom, the bright parts' wide blur, taken into the
    // veil. A dark veil alone only dimmed a lit street at night; the dark between the lights stays)
    fc += texture(tex_T1, tex_coord).rgb * tune_fog_bloom;
    c = mix(c, fc, fog_veil);
    surf_luma *= 1.0 - fog_veil;
  }
  // the desert's air: a warm haze lit by the sun, thicker with distance, glowing toward the sun;
  // over the low sky too (the horizon goes golden), not up high
  if (sun_haze > 0.0 && WS_DRY) {
    vec3 c_pre_haze = c;
    float dist = z > 0.0 ? length(p) / 4096.0 : 5000.0;
    float up = max(world_dir(ray).y, 0.0);
    float daylight = clamp(sky_sun.w * 4.0, 0.0, 1.0) * (1.0 - clouds.w * (1.0 - day_look)) * (1.0 - weather.x);
    float toward = max(dot(ray, sky_sun.xyz), 0.0);
    // the mountains' shadows in the haze (the god rays pass, alpha), stronger toward the sun
    float lit = 1.0;
    if (haze_shadow > 0.0) {
      // (smoothed over a few of its texels: the march's noise)
      vec2 st = 2.0 / vec2(textureSize(tex_T4, 0));
      float a = texture(tex_T4, uv).a * 0.2 +
                (texture(tex_T4, uv + vec2(st.x, st.y)).a + texture(tex_T4, uv + vec2(-st.x, st.y)).a +
                 texture(tex_T4, uv + vec2(st.x, -st.y)).a + texture(tex_T4, uv + vec2(-st.x, -st.y)).a) * 0.2;
      lit = 1.0 - (1.0 - a) * (0.55 + 0.45 * toward);
    }
    vec3 hc = mix(fog_color, sun_color() * vec3(1.0, 0.76, 0.48), 0.85);
    // (at noon a pale glare, the heat's white haze, not the evening's gold)
    // (a little of it: more washed the noon's colors out, the mountains to a pale beige)
    hc = mix(hc, vec3(0.9, 0.88, 0.83) * max(luma(hc) * 1.25, 0.55), desert_noon() * 0.5);
    // (the morning's air: warm toward the sun, a pale blue-white away from it; not the game's pink dawn fog)
    {
      vec2 shm = normalize(world_dir(sky_sun.xyz).xz + 1e-4);
      float azm = 0.5 + 0.5 * dot(normalize(world_dir(ray).xz + 1e-4), shm);
      hc = mix(hc, mix(vec3(0.76, 0.85, 0.96), vec3(1.0, 0.84, 0.64), azm * azm * clamp(morning / max(day_look, 1e-3), 0.0, 1.0)), day_look);
    }
    hc *= (0.9 + (0.5 * toward * toward + 0.6 * pow(toward, 12.0)) * lit) * mix(0.62, 1.0, lit);
    // and dust hanging low over the sand far off: the feet of the mountains and the far dunes
    // fade into it, their tops stand out (height over the camera's, m)
    float rel = z > 0.0 ? world_dir(p).y / 4096.0 : 0.0;
    // (the haze and the dust are layers over the ground: seen from high above (the Hellcat, a cliff)
    // a ray crosses only their thickness, not its whole length. Without this, in flight every term
    // took the whole way down as far air and the desert went one pale beige, the rocks chalk white)
    float drop = tune_haze_layer > 0.5 && (tune_haze_layer < 1.5 || tex_coord.x > 0.5) ? max(-rel, 0.0) : 0.0;
    float amount = (1.0 - exp(-dist * 250.0 / max(drop, 250.0) / 1600.0)) * exp(-up * (z > 0.0 ? 3.0 : 3.5));
    // (the morning's sky clear: half the haze over it)
    c = mix(c, hc, clamp(amount * sun_haze * daylight * 0.75 * (z > 0.0 ? 1.0 : 1.0 - 0.5 * day_look), 0.0, 1.0) * (tune_far_dbg == 4.0 ? 0.0 : 1.0));
    // the late afternoon: the air toward the sun's side of the horizon glows, the far mountains and
    // dunes there melt into a bright gold (by the sun's bearing, not its height: it can stand high)
    if (golden > 0.0 && tune_far_dbg != 1.0) {
      vec2 sh = normalize(world_dir(sky_sun.xyz).xz + 1e-4);
      float az = max(dot(normalize(world_dir(ray).xz + 1e-4), sh), 0.0);
      // (low down: the mountains' feet sink into it, their peaks stand out)
      float hrel = z > 0.0 ? world_dir(p).y / 4096.0 : 0.0;
      float g = pow(az, 3.0) * (1.0 - exp(-dist / 900.0)) * exp(-up * 6.0) * exp(-max(hrel, 0.0) / 90.0) *
                golden * daylight;
      c = mix(c, vec3(1.0, 0.86, 0.6), clamp(g * 0.45, 0.0, 1.0));
    }
    // (the dust in a pale sand color: in the haze's own, under an afternoon sun, it laid a band of
    // bright orange over the middle distance)
    float low = (1.0 - exp(-dist * 25.0 / max(drop, 25.0) / 450.0)) * exp(-max(rel + 5.0, 0.0) / 18.0) * 0.6;
    vec3 dc = mix(vec3(luma(hc)) * vec3(1.06, 0.98, 0.86), hc, 0.3);
    c = mix(c, dc, clamp(low * sun_haze * daylight * 0.75 * (1.0 - 0.3 * desert_noon()), 0.0, 1.0) * (tune_far_dbg == 2.0 ? 0.0 : 1.0));
    // a light sand haze far off, always in the air: the far dunes and mountains' feet sink into a
    // pale sand color, the sun shining through it (bright toward it, the mountains' shadows in it);
    // at night only a faint grey-blue, the lamps glowing in it (the halos below)
    {
      float far_k = 1.0 - exp(-max(dist - 60.0, 0.0) * 80.0 / max(drop, 80.0) / 700.0);
      float sand_low = exp(-max(rel + 8.0, 0.0) / 140.0) * (z > 0.0 ? 1.0 : exp(-up * 9.0));
      vec3 sand_c = vec3(0.9, 0.76, 0.56);
      vec3 sun_lit = sun_color() * (0.7 + 0.5 * toward * toward + 0.8 * pow(toward, 10.0)) * mix(0.6, 1.0, lit);
      vec3 sc = sand_c * mix(vec3(0.05, 0.06, 0.08), sun_lit, daylight);
      c = mix(c, sc, clamp(far_k * sand_low * 0.38 * sun_haze, 0.0, 1.0) * (tune_far_dbg == 3.0 ? 0.0 : 1.0));
    }
    // (the four layers stacked on far ground: at 18h from the ground the far range and the horizon
    // band went a flat bright beige, +65% over vanilla where the near sand is +30%. Their lift over
    // what the ground was held to tune_far_lift x, the haze's hue kept: the range keeps its relief)
    if (z > 0.0 && tune_far_lift > 0.0) {
      float lpre = max(luma(c_pre_haze), 0.02);
      float lift = luma(c) / lpre;
      float cap = tune_far_lift + 0.5 * (1.0 - smoothstep(0.02, 0.12, lpre));  // (black rock: more)
      // (not at golden hour: there the glow on the far range is the look, the reference picture's;
      // by golden's onset, not its value: the desert's is 0.5 at 18h)
      c *= mix(1.0, cap / max(lift, cap), daylight * (1.0 - smoothstep(0.0, 0.2, golden)));
    }
  }
  // rain mist: the distance goes grey
  if (weather.x > 0.0 && z > 0.0) {
    vec3 grey = vec3(luma(fog_color)) * vec3(0.82, 0.94, 1.15);  // the fog's brightness, cold, not its tint
    grey *= 1.0 - 0.85 * night_dark.x;
    c = mix(c, grey, (1.0 - exp(-z / 4096.0 * (0.007 + 0.006 * weather2.x))) * (0.22 + 0.12 * weather2.x) * weather.x);
  }
  // rays through the gaps in the clouds, when the sun is low: looking back along the line to it,
  // how much open sky lies between here and it (sky pixels with little cloud)
  if (cloud_rays > 0.0 && clouds.x > 0.0 && cloud_info.x > 0.0 && sky_sun.w > 0.0 && sky_sun.w < 0.45 &&
      sky_sun.z > 0.1 && WS_DRY && weather.x < 0.5) {
    float toward = pow(max(dot(ray, sky_sun.xyz), 0.0), 3.0);
    float cover = smoothstep(0.1, 0.35, clouds.y) * (1.0 - smoothstep(0.75, 1.0, clouds.y));
    if (toward * cover > 0.01) {
      // (cloud_info.w 1: marched at the clouds' size by enh_cloud_rays, read back here)
      float lit = cloud_info.w > 0.5 ? textureLod(tex_T33, tex_coord, 0.0).r : cloud_rays_lit(tex_coord);
      c += sun_color() * smoothstep(0.15, 0.9, lit) * toward * cover * cloud_rays * 0.45 *
           (1.0 - smoothstep(0.25, 0.45, sky_sun.w));
    }
  }
  // low fog on the ground: mornings, and steam off the wet ground when the sun comes back out
  // (the heavy fog, weather2.y, takes none of it by default, tune_fog_low: the haze above and the
  // volume pass' mist are the fog)
  float low_fog = weather2.y * tune_fog_low + 0.1 * weather2.z * (1.0 - clouds.w) + 0.12 * dawn_fog * (1.0 - clouds.w);
  if (low_fog > 0.0) {
    float dist = z > 0.0 ? length(p) / 4096.0 : 2500.0;
    float daylight = clamp(sky_sun.w * 2.5, 0.0, 1.0) * (1.0 - clouds.w);
    vec3 fc = mix(fog_color, vec3(luma(fog_color)), 0.3) * 0.85 + vec3(0.06, 0.07, 0.08);
    // brighter looking toward the sun
    fc += vec3(1.0, 0.9, 0.75) * pow(max(dot(ray, sky_sun.xyz), 0.0), 6.0) * 0.35 * daylight;
    // (the heavy fog's share goes dark at night as the haze does; the steam and the morning's fog
    // are the day's, as they were)
    fc *= mix(1.0, mix(1.0, tune_fog_night, smoothstep(0.5, 1.0, clouds.w)), weather2.y * tune_fog_low / low_fog);
    c = mix(c, fc * (1.0 - 0.85 * night_dark.x), ground_fog(ray, dist, low_fog) * 0.9);
  }
  // dust: the game's sandstorm (its intensity and its wind), as a volume in the world: rolling
  // clouds of sand carried by the wind, streamers low over the ground close by; lit by the sun,
  // brighter looking toward it
  // (how much of the pixel the sandstorm's dust hides: the material relights below are the surface's,
  // not the dust's; on the veil they made the storm's rocks chalk white)
  float dust_veil = 0.0;
  if (weather.y > WEATHER_SEEN) {
    float dust = weather.y;
    float daylight = clamp(sky_sun.w * 2.5, 0.0, 1.0) * (1.0 - clouds.w) + 0.15;
    vec3 sand = mix(vec3(0.8, 0.63, 0.42) * (0.3 + 0.8 * daylight), fog_color, 0.25);
    sand *= 1.0 + pow(max(dot(ray, sky_sun.xyz), 0.0), 4.0) * 0.6 * daylight;
    float dist = z > 0.0 ? length(p) / 4096.0 : 3000.0;
    float cover = dust_cover(ray, dist, dust, pixel_angle() / 6.2832, z > 0.0);
    // (on a character close by the near streamers' sand over his darker colors read as the dunes
    // showing through him: Jak at 10 m at desert-start 18h washed out; tune_dust_chr 0: as before)
    if (pix_tag > 0.3 && pix_tag < 0.55) {
      cover *= 1.0 - tune_dust_chr * (1.0 - smoothstep(20.0, 60.0, dist));
    }
    c = mix(c, sand * (1.0 - 0.8 * night_dark.x), cover * 0.94 * (tune_far_dbg == 6.0 ? 0.0 : 1.0));
    dust_veil = tune_haze_layer > 0.5 ? cover * 0.94 : 0.0;
  }
  if (puff_count > 0) {
    float daylight = clamp(sky_sun.w * 2.5, 0.0, 1.0) * (1.0 - clouds.w) + 0.12;
    vec3 sand = mix(vec3(0.66, 0.54, 0.4) * (0.2 + 0.65 * daylight), fog_color * 0.9, 0.3);
    vec3 spray = mix(vec3(0.82, 0.87, 0.9) * (0.2 + 0.75 * daylight), fog_color, 0.15);
    float toward = pow(max(dot(ray, sky_sun.xyz), 0.0), 4.0) * 0.35 * daylight;
    float dist = z > 0.0 ? length(p) / 4096.0 : 1e5;
    vec4 rp = ride_puffs(ray, dist, sand * (1.0 + toward), spray * (1.0 + toward),
                         view_to_world * sky_sun.xyz);
    c = c * (1.0 - rp.a) + rp.rgb;
  }

  // volumetric mist: the half-resolution march, upsampled with weights from the depth so the mist
  // behind Jak doesn't bleed over him
  if (volume != 0) {
    vec2 base = (floor(tex_coord / vol_texel - 0.5) + 0.5) * vol_texel;
    vec2 f = (tex_coord - base) / vol_texel;
    vec4 sum = vec4(0.0);
    float wsum = 0.0;
    for (int j = 0; j < 2; j++) {
      for (int i = 0; i < 2; i++) {
        vec2 tuv = base + vec2(i, j) * vol_texel;
        float tz = view_z(max(texture(tex_T3, tuv).r, texture(tex_T5, vec3(tuv, 1.0)).r));  // near sea too
        float bw = (i == 0 ? 1.0 - f.x : f.x) * (j == 0 ? 1.0 - f.y : f.y);
        float dz = (z > 0.0 && tz > 0.0) ? abs(tz - z) / max(z, 1.0) : (z == tz ? 0.0 : 1.0);
        float w = bw * exp(-dz * 20.0) + 1e-4;
        sum += texture(tex_T8, tuv) * w;
        wsum += w;
      }
    }
    vec4 v = sum / wsum;
    // under rain the mist is grey, whatever the area's fog tint
    v.rgb = mix(v.rgb, vec3(luma(v.rgb)) * vec3(0.82, 0.94, 1.15), weather.x * 0.6);
    c = c * mix(1.0, v.a, volume_fade) +
        v.rgb * volume_fade * mix(1.0 - 0.85 * night_dark.x, 1.0, vol_lights_only);
    surf_luma *= mix(1.0, v.a, volume_fade);
  }
  if ((look_bits() & 8) != 0) {
    surf_share = mix(1.0, clamp(surf_luma / max(luma(c), 1e-3), 0.0, 1.0), clamp(fog.z * 5.0, 0.0, 1.0));
  }

  // fireflies (a green-gold glow that swells and dies every few seconds) or seeds and pollen (pale
  // specks catching the light), hidden behind the scene
  for (int i = 0; i < mote_count; i++) {
    vec3 mp = mote[i].xyz;
    if (mote_style.y <= 0.0 || (z > 0.0 && mp.z > z)) {
      continue;
    }
    vec2 muv = vec2(mp.x * proj.z / mp.z, mp.y * proj.w / mp.z) * 0.5 + 0.5;
    vec2 dpx = (tex_coord - muv) / texel;
    float d2 = dot(dpx, dpx);
    if (d2 > 3600.0) {
      continue;
    }
    // w: the seed (whole part, 0..999) and how faded in it is (fraction: born, dying, far from Jak)
    float seed = floor(mote[i].w) * 0.1;
    float fade = fract(mote[i].w);
    float zm = mp.z / 4096.0;
    fade *= smoothstep(0.4, 1.5, zm) * (1.0 - smoothstep(16.0, 26.0, zm));
    if (mote_style.x < 0.5) {
      // (fireflies stay out there: they fade before they come near the camera)
      fade *= smoothstep(4.0, 9.0, zm);
    }
    if (mote_style.x < 0.5) {
      // each its own slow pulse: a swell (~0.4 s) and a glowing fade (~1.5 s) every 3-7 s, some
      // with a weaker second flash; between them a faint ember
      float period = 3.0 + 4.0 * fract(seed * 0.618);
      float t = fract(mote_style.z / period + fract(seed * 0.37)) * period;
      float flash = smoothstep(0.0, 0.4, t) * exp(-2.0 * max(t - 0.4, 0.0));
      float t2 = t - 0.9;
      flash += step(0.6, fract(seed * 0.29)) * 0.55 * smoothstep(0.0, 0.3, t2) *
               exp(-2.6 * max(t2 - 0.3, 0.0));
      float on_k = (0.03 + flash) * fade * mote_style.y;
      // a tiny hot core, a faint small halo and a hint of bloom (sizes in meters, on screen)
      float m2px = 4096.0 * abs(proj.z) * 0.5 / (mp.z * texel.x);
      float rc = clamp(0.006 * m2px, 0.5, 1.2);
      float rh = clamp(0.025 * m2px, 1.2, 3.0);
      float rb = clamp(0.08 * m2px, 3.0, 7.0);
      if (d2 > rb * rb * 9.0) {
        continue;
      }
      vec3 glow = vec3(1.0, 0.97, 0.78) * 1.6 * exp(-d2 / (rc * rc)) +
                  vec3(0.92, 0.95, 0.42) * 0.22 * exp(-d2 / (rh * rh)) +
                  vec3(0.8, 0.88, 0.3) * 0.03 * exp(-d2 / (rb * rb));
      c += glow * on_k;
    } else {
      float radius = clamp(0.02 * 4096.0 * abs(proj.z) * 0.5 / (mp.z * texel.x), 0.9, 2.2);
      float glow = exp(-dot(dpx, dpx) / (radius * radius));
      // (they twinkle as they turn in the light)
      float tw = 0.6 + 0.4 * sin(mote_style.z * (2.0 + fract(seed) * 3.0) + seed);
      vec3 lit = vec3(1.0, 0.96, 0.86) * (0.35 + 0.9 * clamp(sky_sun.w * 2.5, 0.0, 1.0));
      c = mix(c, lit, clamp(glow * tw * mote_style.y * fade * 1.1, 0.0, 1.0));
    }
  }

  // embers rising from the fires: small sparks drifting up and fading, hidden behind the scene
  for (int i = 0; i < fire_count; i++) {
    vec3 fp = fire_pos[i].xyz;
    float fs = fire_pos[i].w;
    if (fp.z < 1.0 * 4096.0 || fire.y <= 0.0) {
      continue;
    }
    // skip fires far from this pixel on screen (embers rise up to ~5 flame sizes)
    vec2 rel = tex_coord - fire_uv(i);
    if (dot(rel, rel) > dot(fire_axis(i), fire_axis(i)) * 36.0) {
      continue;
    }
    for (int j = 0; j < 24; j++) {
      float s = fire_seed4[i] * 17.0 + float(j) * 7.31;
      float h1 = fract(sin(s * 12.9898) * 43758.5453);
      float h2 = fract(sin(s * 78.233) * 43758.5453);
      float h3 = fract(sin(s * 37.719) * 43758.5453);
      float h4 = fract(sin(s * 93.989) * 43758.5453);
      // the last six: the pops, a spark the wood spits out fast now and then
      bool pop = j >= 18;
      float life = pop ? 0.5 + h1 * 0.4 : 1.4 + h1 * 1.6;  // seconds
      float phase = fract(fire.z / life + h2);
      // a new ember each cycle starts somewhere else in the flame
      float cycle = floor(fire.z / life + h2);
      float k1 = fract(sin((s + cycle) * 41.17) * 43758.5453) - 0.5;
      float k2 = fract(sin((s + cycle) * 19.31) * 43758.5453) - 0.5;
      // (a pop only some cycles, flying out sideways too and slowing as it climbs)
      if (pop && fract(sin((s + cycle) * 7.77) * 43758.5453) > 0.35) {
        continue;
      }
      float rise = pop ? (1.0 - (1.0 - phase) * (1.0 - phase)) * fs * (4.0 + 3.0 * h3)
                       : phase * fs * (2.0 + 3.0 * h3);
      float sway = sin(fire.z * (1.5 + h4 * 2.0) + h1 * 6.283) * fs * 0.3 * phase;
      float out_k = pop ? 1.0 + 3.0 * phase : 1.0;
      vec3 ep = fp + up_view * (rise + fs * 0.2) + right_view * (k1 * fs * 0.9 * out_k + sway) +
                fwd_view * (k2 * fs * 0.9 * out_k);
      if (ep.z < 0.3 * 4096.0 || (z > 0.0 && ep.z > z)) {
        continue;
      }
      vec2 euv = vec2(ep.x * proj.z / ep.z, ep.y * proj.w / ep.z) * 0.5 + 0.5;
      vec2 dpx = (tex_coord - euv) / texel;
      float radius = clamp(0.07 * 4096.0 * abs(proj.z) * 0.5 / (ep.z * texel.x), 1.0, 3.5);
      float glow = exp(-dot(dpx, dpx) / (radius * radius));
      if (glow < 0.01) {
        continue;
      }
      float fade = (1.0 - phase) * smoothstep(0.0, 0.08, phase);
      float flick = 0.75 + 0.25 * sin(fire.z * (20.0 + h3 * 15.0) + h4 * 50.0);
      vec3 hot = mix(vec3(1.0, 0.32, 0.04), vec3(1.0, 0.7, 0.25), h4);
      if (pop) {
        hot = mix(vec3(1.0, 0.85, 0.5), hot, phase);  // white-hot as it leaves the flame
      }
      c += hot * (glow * fade * flick * fire.y * (pop ? 3.2 : 2.4));
    }
  }

  // an explosion's dust ring and fireball
  if (fx_detail > 0.0 && blast_count > 0) {
    float daylight = clamp(sky_sun.w * 2.5, 0.0, 1.0) * (1.0 - clouds.w) + 0.12;
    vec3 dust = mix(vec3(0.62, 0.52, 0.4) * (0.25 + 0.65 * daylight), fog_color * 0.9, 0.25);
    float scene_dist = z > 0.0 ? length(p) : 1e12;
    for (int i = 0; i < blast_count; i++) {
      if (blast_dir[i].w < 0.5) {
        vec4 l = blast_layers(i, ray, scene_dist, dust, (look_bits() & 4) != 0 ? 1 : 0);
        c = c * (1.0 - l.a) + l.rgb;
        if (blast_sparks > 0.0) {
          blast_chunks(i, z, c);
        }
      }
    }
  }

  // sparks thrown by the explosions: each flies out on its own arc (gravity, a little drag), a
  // short streak along its motion, white-hot to orange as it cools, hidden behind the scene
  for (int i = 0; i < blast_count; i++) {
    float age = blast_info[i].x;
    if (blast_sparks <= 0.0 || age > 1.5) {
      continue;
    }
    vec3 bp = blast_pos[i].xyz;
    if (bp.z < 1.0 * 4096.0) {
      continue;
    }
    // skip blasts far from this pixel on screen (sparks fly up to ~20 m)
    vec2 cuv = vec2(bp.x * proj.z / bp.z, bp.y * proj.w / bp.z) * 0.5 + 0.5;
    vec2 reach = abs(vec2(proj.z, proj.w)) * 0.5 * (22.0 * 4096.0) / max(bp.z - 20.0 * 4096.0, 2.0 * 4096.0);
    vec2 off = abs(tex_coord - cuv);
    if (off.x > reach.x || off.y > reach.y) {
      continue;
    }
    bool gun = blast_dir[i].w > 0.5;
    bool charging = abs(blast_dir[i].w - 2.0) < 0.5;
    bool charged = blast_dir[i].w > 2.5;
    for (int j = 0; j < (charging ? 10 : 40); j++) {
      float s = blast_info[i].y * 13.7 + float(j) * 3.17;
      float h1 = fract(sin(s * 12.9898) * 43758.5453);
      float h2 = fract(sin(s * 78.233) * 43758.5453);
      float h3 = fract(sin(s * 37.719) * 43758.5453);
      float h4 = fract(sin(s * 93.989) * 43758.5453);
      float life = 0.5 + h4 * 0.9;
      // a gun's blast: the first ones crackle around the muzzle (slow, short), the rest fly
      // forward in a wide fan
      bool crackle = gun && j < 14;
      if (gun) {
        life = crackle ? 0.12 + h4 * 0.25 : 0.25 + h4 * 0.4;
      }
      if (charging) {
        life = 0.06 + h4 * 0.14;
      }
      if (age > life) {
        continue;
      }
      // out and mostly up, in world axes
      vec3 dw = normalize(vec3(h1 - 0.5, 0.25 + h2 * 0.75, h3 - 0.5));
      vec3 dir = right_view * dw.x + up_view * dw.y + fwd_view * dw.z;
      float speed = (7.0 + 13.0 * fract(h1 * 7.3)) * 4096.0;
      if (charging) {
        // all round the gun, short and quick (the radius grows with the charge)
        dir = normalize(vec3(h1 - 0.5, h2 - 0.5, h3 - 0.5) + 1e-4);
        speed = (2.0 + 5.0 * h3) * blast_pos[i].w;
      } else if (crackle) {
        dir = normalize(vec3(h1 - 0.5, h2 - 0.4, h3 - 0.5) + blast_dir[i].xyz * 0.6);
        speed = (2.0 + 4.0 * h3) * 4096.0;
      } else if (gun) {
        vec3 side = normalize(cross(blast_dir[i].xyz, up_view) + 1e-6);
        dir = normalize(blast_dir[i].xyz + side * (h1 - 0.5) * (charged ? 4.5 : 1.8) +
                        up_view * (h2 - 0.3) * 0.5);
        speed = (14.0 + 18.0 * h3) * 4096.0;
      }
      float drag = (1.0 - exp(-age * 2.0)) / 2.0;  // distance flown with drag, per unit speed
      vec3 sp = bp + dir * speed * drag - up_view * (0.5 * 9.8 * 4096.0 * age * age * 0.7);
      vec3 vel = dir * speed * exp(-age * 2.0) - up_view * (9.8 * 4096.0 * age * 0.7);
      // (an explosion's bounce off the ground, gone at the second landing)
      if (!gun && fx_detail > 0.0 && blast_info[i].z <= 0.0) {
        bool rest;
        sp = blast_arc(bp, dir, speed, age, blast_info[i].z, vel, rest);
        if (rest) {
          continue;
        }
      }
      vec3 tail = sp - vel * 0.03;
      if (sp.z < 0.5 * 4096.0 || tail.z < 0.5 * 4096.0 || (z > 0.0 && sp.z > z)) {
        continue;
      }
      vec2 a = vec2(sp.x * proj.z / sp.z, sp.y * proj.w / sp.z) * 0.5 + 0.5;
      vec2 b = vec2(tail.x * proj.z / tail.z, tail.y * proj.w / tail.z) * 0.5 + 0.5;
      vec2 pa = (tex_coord - a) / texel, ba = (b - a) / texel;
      float hseg = clamp(dot(pa, ba) / max(dot(ba, ba), 1e-4), 0.0, 1.0);
      vec2 dd = pa - ba * hseg;
      float w = clamp(0.04 * 4096.0 * abs(proj.z) * 0.5 / (sp.z * texel.x), 0.7, 2.5);
      float glow = exp(-dot(dd, dd) / (w * w)) * (1.0 - hseg * 0.6);
      if (glow < 0.01) {
        continue;
      }
      float cool = age / life;
      vec3 hot = gun ? mix(vec3(1.0, 0.85, 0.55), vec3(1.0, 0.18, 0.04), cool)
                     : mix(vec3(1.0, 0.92, 0.65), vec3(1.0, 0.35, 0.05), cool);
      if (charged && !crackle) {
        // red in the middle of the spread, fuchsia toward its edges
        hot = mix(hot, mix(vec3(1.0, 0.5, 0.85), vec3(1.0, 0.1, 0.6), cool), smoothstep(0.1, 0.45, abs(h1 - 0.5)));
      }
      c += hot * glow * (1.0 - cool) * 2.2 * blast_sparks;
    }
  }

  // headlight beams in the air: a few steps along the view through their cones
  if (spot_count > 0) {
    float air_b = weather.x * 0.8 + weather2.y * tune_fog_air + weather.y * 0.6 + weather2.x * 0.3 + clouds.w * 0.3 +
                  0.35 * night_dark.x;
    float tmax = min(z > 0.0 ? length(p) : 1e9, 70.0 * 4096.0);
    float beam = 0.0;
    float jit = fract(52.9829189 * fract(dot(noise_px(), vec2(0.06711056, 0.00583715))));
    for (int i = 0; i < spot_count; i++) {
      if (!ray_in_beam(ray, tmax, i, 0.855)) {
        continue;
      }
      for (int k = 0; k < 10; k++) {
        float t = tmax * (float(k) + jit) / 10.0;
        vec3 q = ray * t - spot_pos[i].xyz;
        float dq = length(q);
        float cone = smoothstep(0.86, 0.97, dot(q / max(dq, 1.0), spot_dir[i].xyz));
        float dm = dq / 4096.0;
        beam += cone * spot_pos[i].w / (1.0 + dm * dm / 80.0) * (1.0 - smoothstep(35.0, 70.0, dm)) *
                smoothstep(2.0, 12.0, dm) * tmax / 10.0 / 4096.0;
      }
    }
    // (faint near the lamp: the beam shows down the road, not as a ball of light on the car)
    c += vec3(1.0, 0.9, 0.75) * beam * min(air_b, 1.2) * 0.012;
    // dust hanging in the beams: always a little, a lot in the desert's dust, some in the rain
    if (spot_pos[0].w > 0.0) {
      float motes = beam_motes(ray, z, pixel_rad);
      c += vec3(1.0, 0.93, 0.8) * min(motes, 1.5) * (0.5 + 2.0 * weather.y + 0.1 * weather.x) * 2.6 *
           min(spot_pos[0].w, 1.0);
    }
  }

  // halos: in rain, fog or dust the air around each light glows (scattering), less where the
  // light is behind something
  // (at night the air always holds some haze: the lamps glow in it, and light the air along the
  // view between them and the scene)
  // (and the desert's sand haze: a torch or a town's lamps glow in it)
  // (rain 0.5, was 0.8: with the grey sky's share on top the halos of Haven's lamps and the
  // vehicles' lights in the rain grew into big glaring balls; the user found them too strong)
  float air = weather.x * 0.35 + weather2.y * tune_fog_air + weather.y * 0.5 + weather2.x * 0.3 + clouds.w * 0.35 +
              sun_haze * 0.45;
  if (air > 0.02 && light_count > 0) {
    vec3 halo = vec3(0.0);
    vec3 shine = vec3(0.0);
    float scene_dist = z > 0.0 ? length(p) : 1e12;
    // (the main lamps only, among the first 64 lights, each by its eased share: every small lamp's
    // glow in the air added up to a haze over the dark street. Which they are comes as a mask)
    light_tile_read();
    const uint air_bits[2] = uint[2](g_light_bits[0] & light_fx_bits.x, g_light_bits[1] & light_fx_bits.y);
    for (int aw = 0; aw < 2; aw++)
    for (uint ab = air_bits[aw]; ab != 0u; ab &= ab - 1u) {
      int i = findLSB(ab) + 32 * aw;
      // the light scattered toward the camera along the ray up to the scene: the integral of
      // 1 / (h^2 + (t - tc)^2), h the light's distance off the ray
      vec3 lp = light_pos[i].xyz;
      float lr = light_pos[i].w;
      float tc = dot(lp, ray);
      float h = sqrt(max(dot(lp, lp) - tc * tc, 1.0));
      // (lamps, not the big area lights: those would fill the whole view; nor a glowing surface's
      // light, alpha 1.25: no bulb in the air above the lava. Both left out of the mask)
      // (out to 1.5 radii off the ray for a full main light, less by its share: within the tiles' reach)
      float areach = lr * (1.0 + 0.5 * light_share[i].x);
      if (h > areach) {
        continue;
      }
      float t1 = min(scene_dist, tc + lr * 3.0);
      float t0 = 0.0;
      if (t1 <= t0) {
        continue;
      }
      float hs = max(h, lr * 0.08);
      // (capped: a bright light passing right by the ray, a dark eco blast in the rain, would
      // otherwise flood the view in its color)
      float inte = min((atan((t1 - tc) / hs) - atan((t0 - tc) / hs)) * lr / hs, 6.0);
      // (not the lights by the camera: a vehicle's own engines and lamps fogged the whole view in
      // front of it, and their flicker, the engines' glows changing size every frame, flashed it)
      shine += light_color[i].rgb * light_share[i].x * inte * (1.0 - smoothstep(lr * 0.5, areach, h)) *
               smoothstep(10.0 * 4096.0, 25.0 * 4096.0, length(lp));
    }
    shine *= min(air, 1.0) * 0.008 * (1.0 - 0.6 * clamp(weather.x, 0.0, 1.0));
    // all of them together at most a soft glow (scaled down, its hue kept)
    float shine_max = max(shine.r, max(shine.g, shine.b));
    c += shine * min(1.0, 0.15 / max(shine_max, 1e-4));
    // (the main lamps' best, each by its own share of the halos: they were the first 16 of the list,
    // and one changing places in it had its halo switched on or off)
    const uint halo_bits[2] = uint[2](g_light_bits[0] & light_fx_bits.z, g_light_bits[1] & light_fx_bits.w);
    for (int hw = 0; hw < 2; hw++)
    for (uint hb = halo_bits[hw]; hb != 0u; hb &= hb - 1u) {
      int i = findLSB(hb) + 32 * hw;
      vec3 lp = light_pos[i].xyz;
      float ld = length(lp);
      if (lp.z <= 0.0 || ld < 1.0) {
        continue;
      }
      float cosang = dot(ray, lp / ld);
      float spread = clamp(light_pos[i].w * 0.4 / ld, 0.01, 0.1);
      // (not the lights right by the camera: their glow would fill the screen)
      float g = exp(-(1.0 - cosang) / (spread * spread * 0.5)) *
                smoothstep(4.0 * 4096.0, 10.0 * 4096.0, ld);
      if (g < 0.003) {
        continue;
      }
      // dimmer where the scene is in front of the light, fading in over its radius (no hard edge)
      float hidden = mix(0.05, 1.0, smoothstep(ld - light_pos[i].w * 1.5, ld, scene_dist));
      halo += light_color[i].rgb * light_share[i].y * g * hidden;
    }
    c += halo * min(air, 1.5) * 0.25 * (0.25 + 0.75 * clouds.w) * (1.0 - 0.75 * clamp(weather.x, 0.0, 1.0));
  }

  // the drops Jak's steps throw up from the puddles, lit like the rain
  if (splash_count > 0) {
    float drops = step_drops(tex_coord, z);
    if (drops > 0.0) {
      vec3 glow = texture(tex_T1, tex_coord).rgb;
      vec3 lit = c * 1.15 + vec3(0.08, 0.09, 0.1) + mix(fog_color, vec3(luma(fog_color)), 0.5) * 0.25 +
                 glow * 1.2;
      c = mix(c, lit, drops * 0.45);
    }
  }

  // rain streaks in front of everything, lit by the sky and by the lights around (the bloom)
  if (weather.x > WEATHER_SEEN) {
    float streaks = rain_drops(ray, z, pixel_rad) * (1.0 + 0.9 * weather2.x);
    if (streaks > 0.0) {
      vec3 glow = texture(tex_T1, tex_coord).rgb;
      vec3 lit = c * 1.25 + vec3(0.07, 0.08, 0.1) + mix(fog_color, vec3(luma(fog_color)), 0.5) * 0.25 +
                 glow * 1.6;
      float show = 1.0 - 0.65 * smoothstep(0.45, 0.9, luma(c));
      c = mix(c, lit, clamp(streaks * 0.32 * weather.x * show, 0.0, 0.45));
    }
  }

  // snowflakes in front of everything, white, a little dimmer in dim light
  if (snow_heat.x > WEATHER_SEEN) {
    float flakes = snow_flakes(ray, z, pixel_rad);
    if (flakes > 0.0) {
      vec3 white = vec3(0.92, 0.95, 1.0) * (0.55 + 0.45 * smoothstep(0.05, 0.5, luma(fog_color))) +
                   texture(tex_T1, tex_coord).rgb;
      c = mix(c, white, clamp(flakes * snow_heat.x, 0.0, 0.9));
    }
  }

  // bloom and god rays
  c += texture(tex_T1, tex_coord).rgb * bloom_strength;
  // (god rays a quarter softer than the setting reads: they washed the low sun's side out)
  // (softened over a few of its own texels: it is drawn small and shimmered when stretched)
  {
    vec2 st = 1.5 / vec2(textureSize(tex_T4, 0));
    vec3 shafts = texture(tex_T4, tex_coord).rgb * 0.4 +
                  (texture(tex_T4, tex_coord + vec2(st.x, st.y)).rgb +
                   texture(tex_T4, tex_coord + vec2(-st.x, st.y)).rgb +
                   texture(tex_T4, tex_coord + vec2(st.x, -st.y)).rgb +
                   texture(tex_T4, tex_coord + vec2(-st.x, -st.y)).rgb) * 0.15;
    c += shafts * shafts_strength * 0.75;
  }

  // a town's glow over the horizon at night: warm, low, spread over the town's width, on the sky
  // and the far haze
  if (town_glow.z > 0.0) {
    vec3 wd = normalize(view_to_world * ray);
    vec2 to = town_glow.xy - cam_pos.xz;
    float dist = length(to);
    vec2 hd = normalize(wd.xz + vec2(1e-5));
    float ang = acos(clamp(dot(hd, to / dist), -1.0, 1.0));
    // the town's half width seen from here, at least a few degrees
    float half_w = max(atan(300.0 * 4096.0 / dist), 0.06);
    float across = exp(-pow(ang / (half_w * 1.6), 2.0));
    float elev = wd.y;
    float above = exp(-max(elev + 0.01, 0.0) / 0.16) * smoothstep(-0.06, 0.0, elev);
    float far_w = d <= 1e-7 ? 1.0 : smoothstep(400.0 * 4096.0, 1500.0 * 4096.0, z) * 0.6;
    c += vec3(1.0, 0.55, 0.25) * 0.5 * across * above * far_w * town_glow.z;
  }

  // far lights at night: each far glow a point of light with a soft halo that keeps a few pixels
  // however far it is (the game's own glow shrinks to nothing), hidden behind what's in front
  float aspect_px = texel.y / texel.x;
  float night_air = weather.x * 0.8 + weather2.y * tune_fog_air + weather.y * 0.5 + weather2.x * 0.3 + sun_haze * 0.4;
  // (beacon tiles, beacons.tiles: only the beacons whose 40 px square touches this pixel's tile)
  uvec2 bbits = uvec2(beacon_count >= 32 ? 0xffffffffu : (1u << uint(max(beacon_count, 0))) - 1u,
                      beacon_count >= 64 ? 0xffffffffu
                                         : (beacon_count > 32 ? (1u << uint(beacon_count - 32)) - 1u : 0u));
  if ((int(light_tiles_on + 0.5) & 2) != 0) {
    ivec2 bt = clamp(ivec2(tex_coord * vec2(32.0, 18.0)), ivec2(0), ivec2(31, 17));
    bbits &= texelFetch(tex_T28, bt, 0).gb;
  }
  for (int bw = 0; bw < 2; bw++)
  for (uint bb = bw == 0 ? bbits.x : bbits.y; bb != 0u; bb &= bb - 1u) {
    int i = findLSB(bb) + 32 * bw;
    vec3 bp = beacon_pos[i].xyz;
    vec2 buv = 0.5 * vec2(proj.z * bp.x, proj.w * bp.y) / bp.z + 0.5;
    vec2 dpx = (tex_coord - buv) / texel.y;
    dpx.x *= aspect_px;
    float r2 = dot(dpx, dpx);
    if (r2 < 40.0 * 40.0 && all(greaterThan(buv, vec2(0.0))) && all(lessThan(buv, vec2(1.0)))) {
      float bd = texture(tex_T3, buv).r;
      float front = bd <= 1e-7 ? 1e12 : view_z(bd);
      if (front > bp.z * 0.97 - 2.0 * 4096.0) {
        float dist_m = length(bp) / 4096.0;
        // the glow's own size on screen, at least a couple of pixels
        float core_px = max(1.6, beacon_pos[i].w * 0.35 * tune_beacon_core * abs(proj.w) * 0.5 / bp.z / texel.y);
        float core = exp(-r2 / (core_px * core_px));
        float halo = exp(-sqrt(r2) / ((5.0 + 6.0 * min(night_air, 1.0)) * tune_beacon_halo)) * tune_beacon_halo_gain;
        float fade = exp(-dist_m / 1800.0);
        vec3 bcol = mix(beacon_color[i].rgb, vec3(1.0), tune_beacon_hot * core * core);
        c += (bcol * core * 1.4 + beacon_color[i].rgb * halo) * beacon_color[i].w * fade *
             (tune_beacon_ab > 0.5 ? 0.0 : 1.0);
      }
    }
  }
  // Jak's lantern bulb: a warm point hovering by him in a thin metal rim, its glow in the night air
  // around it (the air glows even where something hides the bulb)
  if (lantern.w > 0.0 && lantern.z > 0.5 * 4096.0) {
    vec3 lp = lantern.xyz;
    vec2 luv = 0.5 * vec2(proj.z * lp.x, proj.w * lp.y) / lp.z + 0.5;
    vec2 dpx = (tex_coord - luv) / texel.y;
    dpx.x *= aspect_px;
    float r = length(dpx);
    float core_px = max(2.0, 0.08 * 4096.0 * abs(proj.w) * 0.5 / lp.z / texel.y);
    float ld = texture(tex_T3, clamp(luv, vec2(0.0), vec2(1.0))).r;
    float vis = (ld <= 1e-7 || view_z(ld) > lp.z - 0.3 * 4096.0) ? 1.0 : 0.0;
    float bulb = exp(-r * r / (core_px * core_px)) * 2.2 * vis;
    // its casing: a thin dark band with a bright edge where the bulb's light catches the metal
    float band = exp(-sq((r - core_px * 1.7) / (core_px * 0.35))) * vis;
    float edge = exp(-sq((r - core_px * 2.05) / (core_px * 0.18))) * vis *
                 (0.6 + 0.4 * dpx.y / max(r, 1e-3));
    // (the wide part held low: at 0.2 it and the bloom on top made a big orange orb beside Jak, a
    // stranger to the dark desert night, G3)
    float halo = exp(-r / (core_px * 4.0)) * 0.5 + exp(-r / (core_px * 16.0)) * tune_lantern_halo;
    c *= 1.0 - 0.55 * band * lantern.w;
    // white-yellow in its heart, the glow deep orange
    c += (vec3(1.0, 0.82, 0.5) * bulb + vec3(1.0, 0.7, 0.4) * edge * 0.5 +
          vec3(1.0, 0.5, 0.18) * halo * (0.4 + 0.6 * vis)) * lantern.w;
  }

  // the headlamps themselves seen from in front: a blinding point and a short streak
  for (int i = 0; i < spot_count; i++) {
    vec3 sp = spot_pos[i].xyz;
    if (sp.z > 1.0 * 4096.0) {
      float into = dot(normalize(-sp), spot_dir[i].xyz);
      float glare = smoothstep(0.55, 0.95, into) * spot_pos[i].w;
      if (glare > 0.0) {
        vec2 suv = 0.5 * vec2(proj.z * sp.x, proj.w * sp.y) / sp.z + 0.5;
        vec2 dpx = (tex_coord - suv) / texel.y;
        dpx.x *= aspect_px;
        float bd = texture(tex_T3, suv).r;
        float front = bd <= 1e-7 ? 1e12 : view_z(bd);
        if (front > sp.z * 0.95 - 1.0 * 4096.0) {
          float r = length(dpx);
          float core_px = max(2.0, 0.12 * 4096.0 * abs(proj.w) * 0.5 / sp.z / texel.y);
          float g = exp(-r * r / (core_px * core_px)) * 1.2 + exp(-r / 10.0) * 0.15 +
                    exp(-abs(dpx.y) * 0.8) * exp(-abs(dpx.x) / 60.0) * 0.12;
          c += vec3(1.0, 0.94, 0.82) * g * glare;
        }
      }
    }
  }

  // lens flare: looking toward the sun, the lens's glass throws ghosts of it along the line through
  // the middle of the picture, a faint halo ring and a short streak. Only as much as the sun itself
  // shows (the sky around its disk, not hidden behind a wall or the clouds).
  if (flare_vis > 0.0) {
    vec2 suv = 0.5 * vec2(proj.z * sky_sun.x, proj.w * sky_sun.y) / sky_sun.z + 0.5;
    {
      float vis = flare_vis;
      {
        float aspect = texel.y / texel.x;
        vec2 axis = vec2(0.5) - suv;
        vec3 fl = vec3(0.0);
        // ghosts: discs of a few sizes and tints, some behind the middle, one past it
        fl += flare_ghost(suv + axis * 0.45, aspect, 0.025) * vec3(1.0, 0.75, 0.4);
        fl += flare_ghost(suv + axis * 0.8, aspect, 0.05) * vec3(0.4, 0.8, 0.6);
        fl += flare_ghost(suv + axis * 1.25, aspect, 0.018) * vec3(0.9, 0.5, 0.9);
        fl += flare_ghost(suv + axis * 1.55, aspect, 0.08) * vec3(0.35, 0.5, 1.0);
        fl += flare_ghost(suv + axis * 2.1, aspect, 0.035) * vec3(1.0, 0.85, 0.5);
        // the halo ring around the middle of the picture, toward the sun
        vec2 dv = (tex_coord - vec2(0.5)) * vec2(aspect, 1.0);
        float ring = exp(-sq((length(dv) - 0.42) / 0.025)) *
                     max(dot(normalize(dv + 1e-5), normalize(-axis * vec2(aspect, 1.0) + 1e-5)), 0.0);
        fl += vec3(0.9, 0.75, 1.0) * ring * 0.025;
        // a short horizontal streak through the sun
        vec2 ds = (tex_coord - suv) * vec2(aspect, 1.0);
        fl += vec3(1.0, 0.9, 0.75) * exp(-abs(ds.y) * 400.0) * exp(-abs(ds.x) * 6.0) * 0.18;
        c += fl * vis * lens_flare * clamp(sky_sun.w * 4.0, 0.0, 1.0) * (1.0 - clouds.w * 2.0) * (1.0 - 0.7 * weather.x);
      }
    }
  }

  // the sky comes here well past 1, and the roll-off below flattens every channel past 0.85 to one
  // pale grey: brought under it as a whole first, half its color kept, so its gradients and the
  // sun's soft glow survive
  {
    float sky_part = z == 0.0 ? 1.0 : smoothstep(2800.0 * 4096.0, 4000.0 * 4096.0, z);
    // (only with the scene's depth: without it, the Performance preset, every pixel read as sky, and the
    // whole picture lost half its color by day, with the sun's disk in the middle of it)
    if (sky_part > 0.0 && WS_DRY && textureSize(tex_T3, 0).x > 1) {
      vec3 under = c * min(1.0, 0.9 / max(max(c.r, max(c.g, c.b)), 1e-3));
      under = mix(under, vec3(luma(under)) * vec3(1.0, 0.99, 0.97), 0.5);
      // (look.sky_extras: brought under 0.9 like the rest, the sun's disk kept only its orange hue at
      // the sky's peak, so it read as a dark disk on the paler sky at 16h. Its disk and aureole
      // stay the brightest of the sky: toward a warm white, as far as the clouds let them through)
      if ((look_bits() & 1) != 0) {
        float sd = max(dot(ray, sky_sun.xyz), 0.0);
        float clear = sky_cl_trans * (1.0 - clamp((clouds.y - 0.5) * 2.0, 0.0, 1.0)) * (1.0 - clouds.w) *
                      smoothstep(-0.02, 0.06, sky_sun.w);
        float hot = max(smoothstep(0.99955, 0.9998, sd),
                        pow(sd, 900.0) * 0.4 + pow(sd, 160.0) * 0.1) * clear;
        under = mix(under, vec3(1.0, 0.97, 0.9), min(hot, 1.0));
      }
      c = mix(c, under, sky_part);
    }
  }
  vec3 snow_c = c;
  // highlights roll off instead of clipping (bloom can push past 1): first the brightness, from
  // 0.7 up (the hue kept: sunlit sand and walls keep their color instead of burning to yellow and
  // white), then each channel
  {
    // a strongly colored light past full (a red lamp on a wall) bleaches toward white as film and
    // eyes see it, instead of flattening into one pure, detail-less color
    float mx = max(c.r, max(c.g, c.b));
    c = mix(c, vec3(mx), clamp((mx - 1.0) * 0.35, 0.0, 0.45) * (1.0 - flame_keep));
    float hl = luma(c);
    if (hl > 0.7 && flame_keep < 0.99) {
      float over = hl - 0.7;
      c *= (0.7 + over / (1.0 + over * 2.2)) / hl;
    }
  }
  c = c / (1.0 + max(c - 0.85, 0.0) * 1.2);
  // (snow in the sun: all three of its channels are past 0.85, where the line above is flat, so its
  // drifts and its faint pink and blue went to one grey sheet. There one curve that never goes flat)
  float snow = WS_DRY && z > 0.0 ? snow_white(flame_raw) * (1.0 - flame_keep) : 0.0;
  c = mix(c, snow_c * 1.45 / (1.0 + 0.75 * snow_c), snow);
  // by day, a white balance: the scene's average color (a few points of it) brought part of the
  // way to grey, so a strong cast (the desert's yellow afternoons) doesn't tint everything
  if (clouds.w < 0.99) {
    c *= mix(vec3(1.0), white_balance, 0.35 * (1.0 - clouds.w));
  }

  vec3 pre_ground = c;
  // lawns (plain level ground, facing up, green in the game's colors: the forest's floor): one flat
  // evenly lit carpet. A slow light and dark and an olive to deep-green drift over tens of meters,
  // and moss-dark dirt where the occlusion is (the feet of rocks, trunks and grass tufts)
  // (test: tune_lawn >= 10 shows the lawn's weight)
  // (the forest's floor reads in the rock band, 0.75: kept to green pixels, mossy rock gets it too)
  if (tune_lawn > 0.0 && z > 0.0 && WS_DRY && pix_normal.a > 0.83 &&
      (pix_tag > 0.955 || (pix_tag > 0.7 && pix_tag < 0.8)) && dot(surf_n, up_view) > 0.7) {
    vec3 raw = texture(tex_T0, tex_coord).rgb;
    // (by the green over the red: at dusk the game's own light turns the forest's lawn teal)
    float green = smoothstep(0.015, 0.05, raw.g - raw.r) * (1.0 - smoothstep(0.04, 0.12, raw.b - raw.g)) * min(tune_lawn, 1.0);
    // (snow under a blue sky has a little more green than red too: the lawn's drift made it beige, with
    // moss in its hollows. No lawn is this pale. tune_water_dbg 86: as before)
    green *= abs(tune_water_dbg - 86.0) < 0.5 ? 1.0 : 1.0 - smoothstep(0.4, 0.6, min(raw.r, raw.b));
    if (green > 0.0) {
      vec3 wp = cam_pos / 4096.0 + world_dir(p) / 4096.0;  // m
      float v = gnoise(wp.xz / 23.0 + 4.7) * 0.65 + gnoise(wp.xz / 7.0 + 1.9) * 0.35;
      float h = gnoise(wp.xz / 41.0 + 9.3);
      vec3 tint = mix(vec3(0.92, 1.0, 1.06), vec3(1.1, 1.02, 0.82), smoothstep(-0.5, 0.5, h));
      vec3 lc = c * (1.0 + tune_lawn_var * v) * tint;
      lc = mix(lc, lc * vec3(0.72, 0.66, 0.5), clamp((1.0 - ao) * tune_lawn_ao, 0.0, 0.6));
      // the grass tufts' feet: the SSAO misses them, their blades stand up to a meter in front of
      // the ground they hide. Where the plants stand is known (EnhancedVegetation's feet, splatted
      // from above round the camera into lawn_feet's map: r shade, g shade x floor height): the
      // ground near a plant's foot, at its floor's height (not its blades), takes the moss-dark
      // shade (test: tune_lawn_foot >= 10 shows it)
      if (tune_lawn_foot > 0.0 && lawn_feet.z > 0.0 && (pix_tag < 0.955 || pix_tag > 0.983) &&
          (tune_lawn_foot_split == 0.0 || tex_coord.x > 0.5)) {
        vec2 fuv = (wp.xz - lawn_feet.xy) / lawn_feet.z;
        vec2 fm = texture(tex_T21, fuv).rg;
        // (and a ring of 6 taps tune_lawn_foot_r out, at 60%: a tussock's blades lean out past its
        // splatted foot, the shade reaches out from under them)
        float fr = fm.r;
        for (int i = 0; i < 6; i++) {
          float a = float(i) * 1.0472 + 0.5;
          vec2 t = texture(tex_T21, fuv + vec2(cos(a), sin(a)) * (tune_lawn_foot_r / lawn_feet.z)).rg;
          if (t.r * 0.6 > fr) {
            fr = t.r * 0.6;
            fm = vec2(t.r, t.g);
          }
        }
        float fy = fm.g / max(fm.r, 1e-4);
        vec2 fe = abs(fuv - 0.5);
        float foot = fr * (1.0 - smoothstep(0.4, 0.5, max(fe.x, fe.y))) *
                     (1.0 - smoothstep(0.3, 0.7, wp.y - fy)) * (1.0 - smoothstep(1.5, 2.5, fy - wp.y));
        if (tune_lawn_foot > 9.0) {
          c = tune_lawn_foot > 10.5 ? vec3(fr, 0.0, clamp((fy - wp.y) * 0.25, 0.0, 1.0)) : vec3(foot);
          green = 1.0;
          lc = c;
        } else {
          lc = mix(lc, lc * vec3(0.62, 0.58, 0.44), foot * tune_lawn_foot_k * min(tune_lawn_foot, 1.5));
        }
      }
      c = tune_lawn > 9.0 ? vec3(green * 0.1) : mix(c, lc, green);
    }
  }
  if (tune_lawn_foot > 13.5 && z > 0.0 && lawn_feet.z > 0.0) {  // (test: tune_lawn_foot 14 paints the feet map over everything)
    vec3 w2 = view_to_world * p / 4096.0 + cam_pos / 4096.0;
    vec2 m2 = texture(tex_T21, (w2.xz - lawn_feet.xy) / lawn_feet.z).rg;
    c = mix(c, vec3(0.0, 0.3, 1.0), m2.r * 0.7);
  }

  // rock and cliffs (normals written 0.75 long: tfrag3.frag): the game's textures are a blur up
  // close and stretched over whole mountains, so a tiling rock picture (rock_detail.png) is laid
  // over them in the world from three sides (triplanar), three sizes, its brightness only (the
  // game's colors kept). Each read at the mip level of the pixel's size (no derivatives in here):
  // too small for the pixels, a size averages out by itself
  if (rock_detail > 0.0 && z > 0.0) {
    float nl = pix_tag;
    if (nl > 0.55 && nl < 0.85) {
      vec3 c_rock_in = c;  // (rock on the dunes: none of the picture, as the sand around: on_sand)
      vec3 wp = cam_pos / 4096.0 + world_dir(p) / 4096.0;  // m
      vec3 wn = world_dir(surf_n);
      // (sharp: the view from above, its strata lines, stays off steep faces, where they ran down
      // the rock)
      // (a plane that barely shows isn't read at all: most pixels need only one of the three)
      vec3 tw = pow(abs(wn), vec3(8.0));
      tw = max(tw / (tw.x + tw.y + tw.z) - 0.03, vec3(0.0));
      tw /= tw.x + tw.y + tw.z;
      float foot = length(p) / 4096.0 * pixel_rad / max(abs(dot(ray, surf_n)), 0.1);  // m per pixel
      float d = 0.0;
      float dist = length(p) / 4096.0;  // m
      // (as big games do it: the picture is close-up detail, each size only within its own reach
      // (the small one near, the big one out to ~150 m); farther the rock keeps only a soft, broad
      // light and dark (macro variation), so big faces far away don't show a repeated pattern that
      // fights their own texture)
      // (and in the late afternoon a third, mountain-sized: the low sun rakes the far faces, their
      // cracks and blocks show out to the mountains)
      // (the picture: cracked blocky rock; its blocks shift a little from place to place, and it
      // comes and goes: strong in some places, fainter in others)
      float wander = gnoise(wp.xz / 9.0 + vec2(0.0, wp.y / 25.0) + 1.3) * 0.8;
      float bands = 0.5 + 0.5 * smoothstep(-0.35, 0.35, gnoise(vec2(wp.x + wp.z, wp.y) / 30.0 + 5.3));
      for (int k = 0; k < 3; k++) {
        vec4 size_k = k == 0 ? vec4(1.6, 0.5, 15.0, 45.0) : k == 1 ? vec4(7.0, 0.85, 60.0, 160.0) : vec4(60.0, 0.8, 900.0, 1600.0);  // (tile m, strength, fade from, to)
        float lod = max(log2(foot * 1024.0 / size_k.x), 0.0);
        float near = 1.0 - smoothstep(size_k.z, size_k.w, dist);
        if (k == 2) {
          near *= golden * smoothstep(60.0, 160.0, dist);
        }
        if (lod > 9.0 || near <= 0.0) {
          continue;  // (one texel over the pixel, or past its reach: nothing to add)
        }
        vec3 q = wp / size_k.x + float(k) * 0.37;
        vec3 qs = q + vec3(wander, 0.0, wander) / size_k.x;
        float t = 0.0;
        if (tw.x > 0.0) {
          t += luma(notile(tex_T10, qs.zy, lod).rgb) * tw.x;
        }
        if (tw.y > 0.0) {
          t += luma(notile(tex_T10, q.xz, lod).rgb) * tw.y;
        }
        if (tw.z > 0.0) {
          t += luma(notile(tex_T10, qs.xy, lod).rgb) * tw.z;
        }
        d += size_k.y * near * (t - rock_detail_avg);
      }
      // (the broad variation: a few tens of meters, gentle, it fades in as the detail fades out)
      float macro = gnoise(vec2(wp.x + wp.y * 0.6, wp.z - wp.y * 0.4) / 45.0 + 2.1) * 0.6 +
                    gnoise(vec2(wp.x - wp.y * 0.5, wp.z + wp.y * 0.7) / 13.0 + 7.4) * 0.4;
      d += macro * 0.12 * (0.4 + 0.6 * smoothstep(30.0, 150.0, dist));
      c *= max(1.0 + rock_detail * 1.6 * d * bands, 0.3);
      // (the rocky ground (normals 0.6 long): the game paints it as pale as the sand around)
      // (and its grain stronger: gravel, mottled light and dark, warm)
      if (nl < 0.65) {
        vec3 c_far = c;
        // (not the blocky picture: over the flat ground its cracks tile into a grid; weathered stone
        // and gravel instead, soft mottling at a few sizes, the finest only near)
        float m = gnoise(wp.xz / 0.9 + 3.1) * 0.35 + gnoise(wp.xz / 3.0 + 8.2) * 0.4 +
                  gnoise(wp.xz / 11.0 + 1.7) * 0.25;
        float close = 1.0 - smoothstep(8.0, 35.0, dist);
        // (the grit: the rock picture small and turned, so its blocks don't line up into a grid)
        vec2 gq = mat2(0.87, 0.5, -0.5, 0.87) * wp.xz / 0.7;
        float glod = max(log2(foot * 512.0 / 0.7), 0.0);
        float grit = glod < 8.0 ? (luma(notile(tex_T10, gq, glod).rgb) - rock_detail_avg) : 0.0;
        // (and crusted plates a few meters across: the same picture bigger, turned the other way)
        vec2 pq = mat2(0.6, -0.8, 0.8, 0.6) * wp.xz / 3.1 + 0.29;
        float plod = max(log2(foot * 512.0 / 3.1), 0.0);
        float plates = plod < 8.0 ? (luma(notile(tex_T10, pq, plod).rgb) - rock_detail_avg) : 0.0;
        // (its dark crack lines kept faint, its light crust strong; and lumps, light and dark)
        grit = grit > 0.0 ? grit * 1.4 : grit * 0.6;
        plates = plates > 0.0 ? plates * 1.0 : plates * 0.4;
        float lumps = smoothstep(-0.15, 0.3, gnoise(wp.xz / 0.45 + 1.9)) - 0.5;
        float fine = (gnoise(wp.xz / 0.22 + 5.5) * 0.6 + grit + plates + lumps * 0.55) * close;
        // (with the ground picture (ground_detail.png: stone, gravel, pebbles) that instead: two sizes,
        // turned against each other, and its colors too, the grey-blue pebbles among the brown)
        vec3 gtint = vec3(1.0);
        float far_plates = 0.0;  // (the plates past the near grade, on the game's own color: c_far)
        if (ground_detail > 0.0) {
          close = 1.0 - smoothstep(15.0, 50.0, dist);
          gq = mat2(0.87, 0.5, -0.5, 0.87) * wp.xz / 2.2;
          glod = max(log2(foot * 2048.0 / 2.2), 0.0);
          pq = mat2(0.6, -0.8, 0.8, 0.6) * wp.xz / 8.5 + 0.29;
          plod = max(log2(foot * 2048.0 / 8.5), 0.0);
          float ga = luma(ground_detail_avg);
          vec3 gc = notile_l(0.0, gq, glod).rgb;
          vec3 pc = notile_l(0.0, pq, plod).rgb;
          float gn = 1.0 - smoothstep(6.0, 9.0, glod);
          if (tune_ground_fine >= 0.0) {
            // (near and far the same ground: the plates (8.5 m) reach out to GROUND_PLATES_FAR, only
            // the pebbles go with the pixel's size and the near fade; and the grain's dark side softer,
            // close up its pits read as dark speckles the farther ground never had. tune_ground_fine < 0:
            // as before, at its size)
            float far_k = 1.0 - smoothstep(GROUND_PLATES_FAR.x, GROUND_PLATES_FAR.y, dist);
            float pl = (luma(pc) - ga) * 1.2 * far_k;
            // (the pebbles by the pixel's size: softer at full size, out to ~60 m as their mip blurs them)
            float peb = 2.2 * mix(GROUND_PEBBLE_NEAR, 1.0, smoothstep(1.0, 5.0, glod)) * gn * (1.0 - smoothstep(40.0, 80.0, dist));
            fine = (luma(gc) - ga) * peb + pl + lumps * 0.2 * close;
            fine = fine < 0.0 ? fine * GROUND_DARK_SOFT : fine;
            far_plates = pl < 0.0 ? pl * GROUND_DARK_SOFT : pl;
          } else {
            fine = ((luma(gc) - ga) * 2.2 * gn + (luma(pc) - ga) * 1.2 + lumps * 0.2) * close;
          }
          vec3 chroma = mix(pc / max(luma(pc), 0.02), gc / max(luma(gc), 0.02), gn) / (ground_detail_avg / ga);
          gtint = mix(vec3(1.0), clamp(chroma, vec3(0.6), vec3(1.5)), 0.8 * close);
        }
        c /= max(1.0 + rock_detail * 1.6 * d * bands, 0.3);
        fine *= abs(tune_ground_fine);
        // (in the late afternoon's low light much darker than the sand; by day nearer its paleness)
        float low_light = min(golden * 2.0, 1.0);
        c *= mix(0.78, 0.5, low_light) * max(1.0 + rock_detail * (2.0 * m + mix(1.1, 2.2, noon) * fine), 0.25);
        // (past the near grade (30-60 m, below) the game's own color, with the plates and a share of the
        // grade's darkening: the same ground near and far, not dark and grainy close, pale and flat away)
        if (tune_ground_fine >= 0.0) {
          c_far *= mix(1.0, mix(0.78, 0.5, low_light), GROUND_FAR_GRADE) *
                   max(1.0 + rock_detail * (2.0 * m * GROUND_MOTTLE_FAR +
                                            mix(1.1, 2.2, noon) * far_plates * abs(tune_ground_fine)), 0.25);
        }
        // (weathered: grey-brown in the low light, the sky's blue in its shade; by day the warm stone the
        // sand's made of)
        // (not by night: the moon's blue ground went grey-mauve, red +29 over vanilla at 22h)
        c = mix(vec3(luma(c)), c, mix(0.92, 0.9, low_light)) *
            mix(mix(vec3(1.12, 1.0, 0.86), vec3(1.12, 1.0, 0.88), low_light), vec3(1.0),
                max(clouds.w * tune_rock_night, max(morning, sky_morning) * tune_rock_dawn));
        c *= gtint;
        // (lit by the sun: the relief's slope against the light, near only)
        if (close > 0.0 && plod < 6.0) {
          // (the slope over at least two pixels' width: over 6 cm, close up each pebble's texels shaded as
          // dark pits, a speckle the same ground a few meters on no longer had; tune_ground_fine < 0: as before)
          float e = tune_ground_fine >= 0.0 ? max(0.06, foot * 2.0) : 0.06;
          float h0 = ground_height(wp.xz, glod, plod);
          vec2 grad = vec2(ground_height(wp.xz + vec2(e, 0.0), glod, plod) - h0,
                           ground_height(wp.xz + vec2(0.0, e), glod, plod) - h0) / e;
          vec3 bn = normalize(wn - vec3(grad.x, 0.0, grad.y) * 1.0);
          vec3 ws = normalize(world_dir(sun_dir.xyz));
          float base = max(dot(wn, ws), 0.05);
          float relief = clamp(max(dot(bn, ws), 0.0) / base, tune_ground_fine >= 0.0 ? GROUND_RELIEF_DARK : 0.55, 1.6);
          float rk = close * 0.7 * clamp(base * 4.0, 0.0, 1.0);
          // (the sunlit sides warm, the turned-away ones cooler: the sky lights them)
          vec3 tint = relief > 1.0 ? mix(vec3(1.0), vec3(1.1, 0.98, 0.84), min(relief - 1.0, 1.0))
                                   : mix(vec3(1.0), vec3(0.92, 0.96, 1.08), min(1.0 - relief, 1.0) * 2.0);
          c *= mix(vec3(1.0), relief * tint, rk);
          // (and the sky's light: the hollows between the stones darker, the tops lighter, in the
          // shade too, where the sun's relief is gone and the slab went flat)
          if (tune_ground_cav > 0.0) {
            const float ce = 0.3;
            float hn = (ground_height(wp.xz + vec2(ce, 0.0), glod, plod) + ground_height(wp.xz - vec2(ce, 0.0), glod, plod) +
                        ground_height(wp.xz + vec2(0.0, ce), glod, plod) + ground_height(wp.xz - vec2(0.0, ce), glod, plod)) * 0.25;
            float cav = clamp((h0 - hn) * 9.0, -0.3, 0.3);
            c *= 1.0 + cav * close * tune_ground_cav * mix(1.0, 0.4, sun_lit * clamp(base * 4.0, 0.0, 1.0));
          }
        }
        // (and sand blown over it in drifts: lighter, yellower patches with soft edges)
        float drift = smoothstep(0.05, 0.4, gnoise(wp.xz / 4.5 + 6.6) + 0.35 * gnoise(wp.xz / 1.3 + 2.2));
        c = mix(c, c * mix(vec3(1.55, 1.38, 1.12), vec3(1.32, 1.24, 1.12), noon), drift * 0.6 * rock_detail * 2.0);
        // (farther, the game's own: its rocky patches out in the sand blend into it at their edges,
        // darkened they showed as hard-edged slabs)
        // (and where the game blends its rocky ground into the sand, the tag is blended too: there
        // only partly)
        c = mix(c, c_far, max(smoothstep(30.0, 60.0, dist), smoothstep(0.605, 0.645, nl)));
      }
      c = mix(c, c_rock_in, on_sand);
    }
  }

  // the desert's sand: the game paints it olive, and lit at dusk it goes green. Its yellow-greens
  // (and the dull dark greens of its pebbles) turned toward warm gold; the sky and the strong
  // greens of plants kept
  // (the sand ripples' meters across the crests per pixel, from the screen's derivatives, out
  // here where every pixel runs: the crests run nearly toward the camera, and along them the
  // ground isn't squeezed by the grazing view, so a wave stays sharp much farther than the
  // pixel's worst-case size says)
  const vec2 rip_across = vec2(0.82, 0.57);  // the crests run across the wind
  float rip_m = fwidth(dot((cam_pos.xz + world_dir(p).xz) / 4096.0, rip_across));
  if (sand > 0.0 && z > 0.0) {
    // (the land only, by the normals' tag lengths: sand, rocky ground, rock. The palms' leaves,
    // the bushes and the torches' flames are dull greens and pale yellows too: they went beige)
    float land_tag = pix_tag;
    float land = (land_tag > 0.55 && land_tag < 0.65) || (land_tag > 0.7 && land_tag < 0.85) ||
                 (land_tag > 0.85 && land_tag < 0.95) ? 1.0 - flame_keep : 0.0;
    float mx = max(c.r, max(c.g, c.b)), mn = min(c.r, min(c.g, c.b));
    float ch = mx - mn;
    if (ch > 1e-4) {
      // hue (0..1), as hsv
      float hue = mx == c.r ? mod((c.g - c.b) / ch, 6.0) : mx == c.g ? (c.b - c.r) / ch + 2.0 : (c.r - c.g) / ch + 4.0;
      hue /= 6.0;
      float sat = ch / mx;
      // olive and yellow-green fully; the dull greens of the pebbles less (strong greens stay)
      float w = smoothstep(0.07, 0.12, hue) * (1.0 - smoothstep(0.24, 0.30, hue));
      w = max(w, smoothstep(0.2, 0.26, hue) * (1.0 - smoothstep(0.42, 0.5, hue)) * (1.0 - smoothstep(0.35, 0.6, sat)) * 0.8);
      w *= smoothstep(0.03, 0.12, sat) * sand * land;
      if (w > 0.0) {
        // (a pale, dusty beige: less saturated than the game's olive (no lighter: noon burned out); never
        // past a sand's saturation: the yellower patches went bright orange, in blotches and bands)
        // (in the late afternoon: amber, and as rich as the low sun makes it)
        float h2 = mix(hue, mix(0.095, 0.075, golden), w);
        float s2 = mix(sat, mix(min(sat, 0.3), clamp(sat * 1.25, 0.4, 0.5), golden), w);
        vec3 k = clamp(abs(mod(h2 * 6.0 + vec3(0.0, 4.0, 2.0), 6.0) - 3.0) - 1.0, 0.0, 1.0);
        c = mx * mix(vec3(1.0), k, s2);
      }
      // and its pale slopes: the game lights some near white, a little blue (any hue, barely any
      // color, bright): to a sand beige, a touch darker
      float wp = (1.0 - smoothstep(0.08, 0.2, sat)) * smoothstep(0.45, 0.7, mx) * sand * land * (1.0 - w);
      if (wp > 0.0) {
        vec3 beige = clamp(abs(mod(0.095 * 6.0 + vec3(0.0, 4.0, 2.0), 6.0) - 3.0) - 1.0, 0.0, 1.0);
        c = mix(c, mx * 0.92 * mix(vec3(1.0), beige, 0.27), wp);
      }
    }
    // on the sand (its normals written 0.9 long: tfrag3.frag, hfrag.frag): the wind's ripples,
    // made up in the world (the game's sand is a blur up close), shaded by the sun across them.
    // By the mark only, not the color: the warm haze turns the far sand orange
    float nl = pix_tag;
    float dune = max(step(0.85, nl) * step(nl, 0.95), on_sand) * (1.0 - flame_keep);
    float level = dot(surf_n, up_view);
    float foot = length(p) / 4096.0 * pixel_rad / max(abs(dot(ray, up_view)), 0.05);  // m per pixel
    float rip = dune * smoothstep(0.4, 0.75, level);
    if (rip > 0.0) {
      vec2 xz = cam_pos.xz / 4096.0 + world_dir(p).xz / 4096.0;
      vec2 across = rip_across;
      vec2 sun_xz = world_dir(sky_sun.xyz).xz;
      float facing = dot(across, sun_xz) / max(length(sun_xz), 1e-3);
      // in patches: sharp in some places, smoothed out in others
      float patches = 0.35 + 0.65 * smoothstep(-0.25, 0.35, gnoise(xz * 0.11 + 3.7));
      // the dune's sides: the one the wind climbs is combed into ripples, the sheltered one past the
      // crest (the wind blows along +across) is smoothed by the sand falling over it
      vec3 wn = world_dir(surf_n);
      float lee = smoothstep(0.03, 0.2, dot(wn.xz, across));
      float windward = smoothstep(0.03, 0.2, -dot(wn.xz, across));
      patches *= mix(1.0, 0.3, lee) * mix(1.0, 1.25, windward);
      // the sand's own grain, near: three pictures, by place. Coarse gravelly sand on the steeper
      // parts and in patches (the sand thinner there over the stones), a crust in flat hollows of
      // its own, fine rippled sand the rest. Only their detail: the game's colors stay
      float sclose = 1.0 - smoothstep(25.0, 70.0, length(p) / 4096.0);
      float w_coarse = 0.0, w_crust = 0.0;
      if (sand_set > 0.0 && sclose > 0.0) {
        float n1 = gnoise(xz / 23.0 + 4.2) * 0.7 + gnoise(xz / 7.0 + 1.1) * 0.3;
        float n2 = gnoise(xz / 31.0 + 9.3) * 0.7 + gnoise(xz / 9.0 + 5.5) * 0.3;
        w_coarse = clamp(smoothstep(0.12, 0.3, 1.0 - level) * 0.8 + smoothstep(0.15, 0.45, n1), 0.0, 1.0);
        w_crust = smoothstep(0.2, 0.45, n2) * (1.0 - w_coarse) * smoothstep(0.88, 0.96, level);
        float w_fine = max(1.0 - w_coarse - w_crust, 0.0);
        // (each at two sizes turned against each other for the fine, so no repeat shows; mip levels
        // from the pixel's footprint: 2048 texels a tile)
        vec2 q1 = xz / 3.0, q2 = mat2(0.8, -0.6, 0.6, 0.8) * xz / 1.1 + 0.37;
        vec3 fine_c = notile_l(1.0, q1, max(log2(foot * 2048.0 / 3.0), 0.0)).rgb * 0.6 +
                      notile_l(1.0, q2, max(log2(foot * 2048.0 / 1.1), 0.0)).rgb * 0.4;
        vec3 coarse_c = notile_l(2.0, mat2(0.6, 0.8, -0.8, 0.6) * xz / 2.0, max(log2(foot * 2048.0 / 2.0), 0.0)).rgb;
        vec3 crust_c = notile_l(3.0, xz / 6.0 + 0.61, max(log2(foot * 2048.0 / 6.0), 0.0)).rgb;
        vec3 ratio = w_fine * fine_c / max(sand_set_avg[0], vec3(0.02)) +
                     w_coarse * coarse_c / max(sand_set_avg[1], vec3(0.02)) +
                     w_crust * crust_c / max(sand_set_avg[2], vec3(0.02));
        c *= mix(vec3(1.0), clamp(ratio, vec3(0.45), vec3(1.6)), sclose * rip * 0.85);
        // (the ripples belong to the loose fine sand: little of them over gravel and crust)
        patches *= 1.0 - (0.6 * w_coarse + 0.8 * w_crust) * sclose;
      }
      // the light's height and its run across the crests: low, each crest shades the trough behind it
      vec3 lw = normalize(world_dir(sun_dir.xyz));
      float l_run = dot(across, lw.xz);
      float l_tan = lw.y / max(abs(l_run), 1e-3);  // the light's rise per meter across the crests
      float self_sh = 0.0;
      // the same ripples at four sizes, each a copy of the smallest scaled up (its wiggles too),
      // each kept while a wave spans 2+ pixels, and their weights renormalized: where the small
      // ones fade the bigger take over at the same strength, so far off looks like up close
      // (the waves' spacing on screen stays about the same, as perspective shrinks them)
      float shade = 0.0, wsum = 0.0;
      for (int k = 0; k < 4; k++) {
        float wl = k == 0 ? 0.24 : k == 1 ? 0.9 : k == 2 ? 3.4 : 12.0;  // wavelength, m
        // (while a wave spans ~2 pixels across the crests; the depth's edges give a huge
        // derivative: there the pixel's own size)
        float m = rip_m < foot * 3.0 ? rip_m : foot;
        float vis = 1.0 - smoothstep(wl / 3.2, wl / 1.25, m);
        if (vis > 0.0) {
          float sc = 0.24 / wl;
          vec2 o = vec2(5.1, 3.3) * float(k);
          // wiggles, and a slow bend of many waves over tens of meters: the wind's direction drifts,
          // the crests turn with it (a rotation would slip by the distance from the world's origin)
          float wk = gnoise(xz * 0.35 * sc + o) * 2.2 + gnoise(xz * 1.3 * sc + o.yx) * 0.6 +
                     gnoise(xz * 0.03 * sc + o * 0.3) * 9.0;
          float phase = dot(xz, across) * 6.2832 / wl + wk * 6.2832;
          float sp = sin(phase), cp = cos(phase);
          float sp2 = 2.0 * sp * cp, cp2 = 1.0 - 2.0 * sp * sp;  // (of the double angle)
          float crest = sp + 0.35 * sp2;
          float slope = cp + 0.7 * cp2;
          // crests broken off here and there (noise long along them, short across): ends and gaps
          // instead of endless parallel lines
          vec2 cr = vec2(dot(xz, vec2(-across.y, across.x)) / (wl * 7.0), dot(xz, across) / (wl * 1.8));
          float whole = 0.25 + 0.75 * smoothstep(-0.3, 0.3, gnoise(cr + o * 1.7));
          // (the smallest fully up close, the next ones mixed under it a little)
          float wgt = vis * (k == 0 ? 1.0 : 0.6);
          shade += wgt * whole * (0.08 * slope * facing + 0.025 * crest);
          // (relief: marched toward the light over one wave, the crests about a fifteenth of their
          // spacing high; where one rises over the line to the sun this spot is in its shadow.
          // The wiggles change slowly over a wave: the phase alone)
          if (lw.y > 0.0 && l_tan < 1.2) {
            const float amp = 0.065;  // of the wavelength
            float h0 = crest;
            float dir = l_run > 0.0 ? 1.0 : -1.0;
            float occ = 0.0;
            // (each step turns the sine and cosine on by a sixth of a wave, and those of the double
            // angle by a third: no trigonometry in the loop. No table of those numbers either: const
            // arrays indexed in a loop cost NVIDIA's compiled shader 6 ms here)
            vec2 r1 = vec2(sp, cp), r2 = vec2(sp2, cp2);
            const vec2 turn1 = vec2(0.5, 0.8660), turn2 = vec2(-0.5, 0.8660);
            for (int s = 1; s <= 6; s++) {
              float dp = float(s) * 1.0472;  // a sixth of a wave
              r1 = vec2(r1.x * turn1.x + dir * r1.y * turn1.y, r1.y * turn1.x - dir * r1.x * turn1.y);
              r2 = vec2(r2.x * turn2.x + dir * r2.y * turn2.y, r2.y * turn2.x - dir * r2.x * turn2.y);
              float hs = r1.x + 0.35 * r2.x;
              // (heights in wavelengths: crest * amp; the line climbs l_tan per wavelength travelled)
              float over = (hs - h0) * amp - l_tan * dp / 6.2832;
              occ = max(occ, smoothstep(0.0, 0.02, over));
            }
            self_sh += wgt * whole * occ;
          }
          wsum += wgt;
        }
      }
      shade *= 2.6 * min(wsum / 0.35, 1.0) / max(wsum, 1e-3);  // (the biggest fades out alone)
      // (the crests' own shadows: only where the sun reaches at all, deepest with it low; bluish,
      // the sky lights them)
      self_sh *= min(wsum / 0.35, 1.0) / max(wsum, 1e-3) * sun_lit * sun_dir.w *
                 (1.0 - smoothstep(0.35, 0.9, lw.y));
      shade -= 0.28 * self_sh;
      // crests across the view (stripes along the horizon) read far too strong in the distance:
      // fainter there, the ones running toward the camera kept
      vec2 look = normalize(world_dir(p).xz + 1e-4);
      float side = abs(dot(look, across));
      float rdist = length(p) / 4096.0;
      shade *= 1.0 - 0.7 * side * side * smoothstep(40.0, 200.0, rdist);
      // and all of them softer far off: the big waves there drew thick dark lines over the dunes
      shade *= 1.0 - 0.65 * smoothstep(50.0, 220.0, rdist);
      float fine = 1.0 - smoothstep(0.006, 0.015, foot);
      float grain = fine > 0.0 ? gnoise(xz * 23.0) * 0.6 + gnoise(xz * 61.0) * 0.4 : 0.0;  // (near only)
      c *= 1.0 + rip * (patches * shade + 0.07 * grain * fine);
      // (and swaths tens of meters across, paler or deeper: wind-sorted sand, not one even tone)
      float swath = gnoise(xz / 38.0 + 1.3) * 0.6 + gnoise(xz / 11.0 + 4.1) * 0.4;
      c *= 1.0 + rip * swath * vec3(0.12, 0.15, 0.2);
      // the sand's light: brighter with the sun at your back (the grains hide their own shadows:
      // the opposition surge), a sheen looking into the low sun at a grazing angle
      vec3 vw = -normalize(world_dir(p));  // toward the eye
      float lit = sun_lit * sun_dir.w * (1.0 - night_dark.x);
      float back = pow(max(dot(vw, lw), 0.0), 8.0);
      float graze = pow(1.0 - max(dot(vw, wn), 0.0), 4.0) * pow(max(dot(-vw.xz, lw.xz), 0.0), 2.0);
      c *= 1.0 + rip * lit * (0.18 * back + 0.22 * graze * (1.0 - 0.5 * lw.y));
      // and glints: here and there a grain (quartz, mica) turned just so mirrors the sun. Each cell
      // of the ground holds one, at a spot of its own and with a tilt of its own; it flashes when
      // its tilt halves the angle between the sun and the eye (they twinkle as the camera moves).
      // Cells never smaller than a couple of pixels; gone where those grow past a few cm
      float cell = max(0.012, foot * 2.5);
      float gv = 1.0 - smoothstep(0.02, 0.05, cell);
      if (gv > 0.0 && lit > 0.0) {
        vec2 gq = xz / cell;
        vec2 gi = floor(gq);
        // (an integer hash: the cells' numbers run to hundreds of thousands)
        vec2 r1 = vec2(ihash3(vec3(gi, 1.0)), ihash3(vec3(gi, 2.0)));
        vec2 r2 = vec2(ihash3(vec3(gi, 3.0)), ihash3(vec3(gi, 4.0)));
        float spot = 1.0 - smoothstep(0.08, 0.3, length(fract(gq) - (0.2 + 0.6 * r1)));
        vec3 gn = normalize(wn + vec3(r2.x * 2.0 - 1.0, 0.0, r2.y * 2.0 - 1.0) * 0.55);
        float mirror = smoothstep(0.985, 0.997, dot(gn, normalize(lw + vw)));
        float glint = spot * mirror * step(0.55, r1.y + r2.x * 0.3) * gv;
        c += rip * glint * lit * vec3(1.6, 1.45, 1.2) * (0.6 + 0.6 * golden);
      }
      // sand on the move even without a storm: thin veils of it skimming the ground downwind, in
      // gusts that come and go, more on the side the wind climbs (near only; the storm has its own)
      float wt = weather.z;
      vec2 perp = vec2(-across.y, across.x);
      float rnear = 1.0 - smoothstep(18.0, 45.0, rdist);
      if (rnear > 0.0 && weather.y < 0.5) {
        float gusts = smoothstep(0.0, 0.45, gnoise(vec2(dot(xz, across) / 30.0 - wt * 0.12, dot(xz, perp) / 22.0)));
        vec2 sq = vec2(dot(xz, across) - wt * 3.5, dot(xz, perp));
        float streak = smoothstep(0.15, 0.55, gnoise(sq * vec2(0.45, 3.2) + 7.0)) *
                       (0.5 + 0.5 * smoothstep(0.0, 0.5, gnoise(sq * vec2(1.6, 9.0) + 2.0)));
        float veil = streak * gusts * rnear * mix(0.6, 1.0, windward) * (1.0 - lee * 0.6) * (1.0 - 2.0 * weather.y);
        float dl = clamp(sky_sun.w * 2.5, 0.0, 1.0);
        c = mix(c, c * vec3(1.18, 1.12, 1.02) + vec3(0.025, 0.02, 0.012) * dl, rip * veil * 0.5);
      }
      // a mirage over the far sand under a high sun: the hot air bends the light, the ground near the
      // horizon shows the sky (and the far hills) upside down below it, in shimmering pools
      float mir = rip * noon * sun_haze * max(1.0 - golden * 2.0, 0.0) * (1.0 - weather.x) * (1.0 - clouds.w) *
                  smoothstep(180.0, 450.0, rdist) * (1.0 - smoothstep(0.0, 0.06, -dot(ray, up_view)));
      if (mir > 0.0) {
        // the horizon's height on screen here, and this pixel mirrored over it
        vec3 hv = ray - up_view * dot(ray, up_view);
        float hy = (hv.y / max(hv.z, 1e-3) * proj.w + 1.0) * 0.5;
        vec2 muv = vec2(tex_coord.x, 2.0 * hy - tex_coord.y);
        muv.x += sin(muv.y * 300.0 + wt * 7.0) * 0.0015;
        vec3 above = texture(tex_T0, clamp(muv, vec2(0.0), vec2(1.0))).rgb;
        float pools = smoothstep(-0.1, 0.35, gnoise(vec2(xz.x / 60.0 + wt * 0.05, xz.y / 25.0)));
        c = mix(c, above * 0.95, clamp(mir * pools, 0.0, 1.0) * 0.55);
      }
    }
  }

  // the ground under Jak 1's and II's lawns: a little in the blades' shade
  if (WS_DRY) {
    c *= 1.0 - 0.35 * under_lawn * (1.0 - snow_lie) * tune_lawn_under;
  }
  // the ground under a dense grass field (EnhancedGrass): dark, earthy and greenish, the gaps between
  // the blades showing the grass's own shade instead of bright sand; fading out over the field's
  // ragged edge (as shrub_grass.vert thins it)
  if (grass_ground.w > 0.0 && z > 0.0) {
    float gtag = pix_tag;
    if ((gtag > 0.85 && gtag < 0.95) || (gtag > 0.55 && gtag < 0.65)) {
      vec3 gw = view_to_world * p / 4096.0 + cam_pos / 4096.0;
      // (the unit has the lawns' feet map when no listed field is drawn: then no field)
      float lush = (lawn_feet.z > 0.0 ? 0.0 : texture(tex_T21, (gw.xz - grass_field.xy) / grass_field.z).g) - gnoise(gw.xz / 9.0) * 0.15;
      float under = smoothstep(0.08, 0.45, lush) * grass_ground.w *
                    smoothstep(grass_water + 0.05, grass_water + 0.3, gw.y);
      vec3 soil = luma(c) * vec3(0.62, 0.7, 0.34) * 0.75;
      c = mix(c, soil, under * 0.8);
    }
  }
  // (surf_share: the lawns' and the rock's patches tinted the fog before far roofs and hills ochre and blue)
  c = mix(pre_ground, c, surf_share);

  // grading: the area's tint (shadows lifted toward one color, highlights toward another), then
  // saturation, gentle S-curve, warm highlights / cool shadows
  // rain: colder, the colors kept (a touch richer, like the wet slums at night)
  c *= mix(vec3(1.0), vec3(0.9, 0.98, 1.1), weather.x);
  c = max(mix(vec3(luma(c)), c, 1.0 + 0.1 * weather.x), 0.0);
  // the desert under a high sun: the game lights its ground near white, the eye stops down (the
  // ground only: the sky keeps its own)
  if (sun_haze > 0.0 && z > 0.0 && WS_DRY) {
    // (the desert's midday too (brightness.w): its day is the morning's look, never "noon",
    // so its sand sat on the shoulder below all day: one pale tone, the ripples and pits squeezed out)
    const float midday_stop = 0.5;
    float high = sun_haze * max(noon, midday_stop * day_look * brightness.w) * (1.0 - clouds.w);
    // (by brightness: the near-white sand fully, the dark rocks little; stopped down alike they went black.
    // Not in the late afternoon's low light: there the shade stays deep)
    c *= 1.0 - high * mix(mix(0.04, 0.3, smoothstep(0.3, 0.8, luma(c))), 0.49, min(golden * 2.0, 1.0));
    // (and the color the glare washed out of it back: sand, not chalk)
    c = max(mix(vec3(luma(c)), c, 1.0 + 0.35 * high), 0.0);
  }
  // the late afternoon: amber and deep, the lit parts richer, the shade darker
  if (golden > 0.0 && z > 0.0) {
    float lg = luma(c);
    float tag = pix_tag;
    // (the characters (merc2.frag: 0.45 long) keep their colors: the deepening is the land's)
    float gk = golden * (tag > 0.3 && tag < 0.55 ? 0.25 : 1.0);
    c = max(mix(vec3(lg), c, 1.0 - 0.15 * gk), 0.0);
    // (the sand stopped down; the mountains lifted, the low sun lights them face on. By the
    // normals' tag lengths, tfrag3.frag / hfrag.frag)
    float rock_expo = mix(1.0, 1.12, smoothstep(15.0, 60.0, length(p) / 4096.0));
    // (rock lying on the dunes stopped down as the sand: on_sand)
    float expo = tag > 0.85 && tag < 0.95 ? 0.82 : rock_tag > 0.0 ? mix(rock_expo, 0.82, on_sand) : 1.0;
    vec3 c_rock_in = c;
    // (the grey rock slabs in the sand: warm sandstone in this light, not ash)
    if (rock_tag > 0.0) {
      float mxr = max(c.r, max(c.g, c.b));
      float satr = (mxr - min(c.r, min(c.g, c.b))) / max(mxr, 1e-3);
      float grey = (1.0 - smoothstep(0.3, 0.6, satr)) * (1.0 - smoothstep(40.0, 120.0, length(p) / 4096.0));
      // (and lit: the game bakes them near black; the low sun catches their tops)
      float lift = mix(1.55, 1.2, smoothstep(20.0, 80.0, length(p) / 4096.0));
      c = mix(c, min(lg * lift, 0.5) * vec3(1.32, 0.95, 0.62), golden * grey * 0.85);
      c = mix(c, c_rock_in, on_sand);
    }
    c *= mix(vec3(1.0), vec3(1.05, 0.99, 0.92) * expo, golden);
    c *= 1.0 - 0.22 * gk;  // (and all of it stopped down a little: low light, deeper)
    // (the far mountains: their sunlit faces orange, the ones turned away in a deep, cooler shade)
    if (rock_tag > 0.0) {
      c_rock_in = c;
      float far = smoothstep(100.0, 300.0, length(p) / 4096.0);
      // (by the low sun where its glow is: the faces toward it lit, the ones toward us backlit)
      vec2 brg = normalize(world_dir(sun_dir.xyz).xz + 1e-4);
      float lit = smoothstep(-0.05, 0.35, dot(world_dir(surf_n), vec3(brg.x * 0.95, 0.3, brg.y * 0.95)));
      vec3 lg3 = vec3(luma(c));
      vec3 sunny = max(mix(lg3, c, 1.35), 0.0) * vec3(1.1, 0.95, 0.78);
      vec3 shade = c * vec3(0.66, 0.6, 0.6);
      c = mix(c, mix(shade, sunny, lit), golden * far * (tune_far_dbg == 5.0 ? 0.0 : 1.0));
      // (the rocks near: the faces the low sun reaches catch it, the rest in a cool shade)
      float lit_near = smoothstep(-0.1, 0.55, dot(world_dir(surf_n), normalize(world_dir(sun_dir.xyz) + vec3(0.0, 1e-4, 0.0))));
      c *= mix(vec3(1.0), mix(vec3(0.6, 0.62, 0.72), vec3(1.5, 1.28, 1.0), lit_near), golden * (1.0 - far));
      // (and, looking toward the sun, the warm haze between: backlit mountains glow amber)
      vec2 shz = normalize(world_dir(sky_sun.xyz).xz + 1e-4);
      float toward = max(dot(normalize(world_dir(ray).xz + 1e-4), shz), 0.0);
      c += vec3(0.24, 0.12, 0.035) * pow(toward, 5.0) * golden * far;
      c = mix(c, c_rock_in, on_sand);
    }
    c *= 1.0 - 0.4 * gk * (1.0 - smoothstep(0.2, 0.55, lg));

  }
  // by day the same on rock: the game bakes the mountains evenly dark, so the sun's own direction
  // lights them, the faces turned away in a cooler shade (fading out as the late afternoon's takes
  // over)
  // dust and grime gathered at the foot of the walls: a wall's lowest meter a little darker where it
  // stands on a floor (found a few steps below on screen: the first point lower down that faces up)
  if (z > 0.0 && WS_DRY && abs(world_dir(surf_n).y) < 0.35 && length(p) < 60.0 * 4096.0 &&
      pix_tag > 0.985) {
    float h = 1e9;
    for (int k = 1; k <= 4; k++) {
      vec2 uq = tex_coord - vec2(0.0, texel.y * float(k * k) * 5.0);
      float dq = texture(tex_T3, uq).r;
      vec4 gq = gbuf(uq);
      if (dq > 1e-7 && gq.a > 0.17 && (gq.rgb * 2.0 - 1.0).y > 0.7) {
        vec3 dw = view_to_world * (view_pos(uq, dq) - p) / 4096.0;
        if (dw.y < 0.0 && length(dw.xz) < 1.5) {
          h = min(h, -dw.y);
        }
      }
    }
    c *= 1.0 - 0.2 * (1.0 - smoothstep(0.05, 1.1, h)) * (1.0 - smoothstep(30.0, 60.0, length(p) / 4096.0));
  }
  // Jak out of the water: dark and shining for some seconds, as he dries (the pixels around him,
  // characters' tag)
  // (and every character out in the rain, as soaked as the ground: weather.w, under the open sky;
  // the sheen in the sky's own color so a night stays dark, and the lightning glints on them)
  float rain_chars = tune_rain_chars * weather.w * rain_open * (chr_dry ? 0.0 : 1.0);
  if ((jak_fx.w > 0.0 || rain_chars > 0.0) && z > 0.0 && WS_DRY) {
    float ctag = pix_tag;
    float jd = length(p - jak_fx.xyz) / 4096.0;
    if (ctag > 0.4 && ctag < 0.56) {
      float wetk = jak_fx.w * (1.0 - smoothstep(1.8, 2.5, jd));
      vec3 vd = normalize(p);
      float glint = pow(max(dot(reflect(vd, surf_n), sun_dir.xyz), 0.0), 30.0) * sun_dir.w * (1.0 - clouds.w);
      float sheen = pow(1.0 - clamp(dot(surf_n, -vd), 0.0, 1.0), 4.0);
      c *= 1.0 - 0.18 * wetk;
      c += wetk * (sun_color() * glint * 0.6 + vec3(0.6, 0.7, 0.8) * sheen * 0.12);
      if (rain_chars > 0.0) {
        float rk = min(rain_chars, 1.0) * (1.0 - wetk);
        vec3 wn = view_to_world * surf_n;
        float bglint = pow(max(dot(view_to_world * reflect(vd, surf_n), normalize(vec3(sin(bolt.x), 0.9, cos(bolt.x)))), 0.0), 12.0);
        c = mix(c, c * c * 1.6, 0.35 * rk);
        c *= 1.0 - 0.14 * rk;
        c += rk * ((fog_color * 0.3 + 0.015) * sheen * (0.4 + 0.6 * max(wn.y, 0.0)) +
                   vec3(0.75, 0.82, 1.0) * bglint * weather2.w * tune_bolt_scene * 0.5);
      }
    }
  }
  // characters lit from behind by the sun: a thin bright rim along their outline, so they stand out
  // from the scenery (by day, outdoors: the areas with a day sky)
  if (z > 0.0 && sky_day > 0.0 && WS_DRY) {
    float ctag = pix_tag;
    if (ctag > 0.4 && ctag < 0.56) {
      float daylight = clamp(sky_sun.w * 4.0, 0.0, 1.0) * (1.0 - clouds.w) * (1.0 - weather.x);
      vec3 vd = normalize(-p);
      float edge = pow(1.0 - clamp(dot(surf_n, vd), 0.0, 1.0), 3.0);
      float behind = smoothstep(-0.1, 0.6, dot(normalize(p), sun_dir.xyz));
      float side = clamp(dot(surf_n, sun_dir.xyz) + 0.5, 0.0, 1.0);
      c += vec3(1.0, 0.86, 0.66) * edge * behind * side * daylight * sky_day * 0.35 *
           (1.0 - smoothstep(15.0, 40.0, length(p) / 4096.0));
    }
    // leaves against the sun: thin, the light shines through them, a luminous yellow-green (or
    // gold for autumn leaves) instead of a dark cut-out (foliage: green or orange-dominant plain
    // scenery, looking toward the sun)
    if (ctag > 0.95) {
      float daylight = clamp(sky_sun.w * 4.0, 0.0, 1.0) * (1.0 - clouds.w) * (1.0 - weather.x);
      float toward = smoothstep(0.3, 0.95, dot(normalize(p), sun_dir.xyz));
      float leafy = smoothstep(0.03, 0.12, c.g - c.b) * smoothstep(0.0, 0.08, max(c.g, c.r) - c.b - 0.02);
      float k = toward * leafy * daylight * sky_day * (1.0 - smoothstep(60.0, 200.0, length(p) / 4096.0));
      c += c * vec3(0.9, 1.0, 0.45) * k * 0.6;
    }
  }
  // the far air takes the sky's color: warm toward the sun, cool and bluer away from it, so the
  // distance reads deeper (by day; the desert has its own haze)
  if (z > 0.0 && sky_day > 0.0 && sun_haze == 0.0) {
    float daylight = clamp(sky_sun.w * 4.0, 0.0, 1.0) * (1.0 - weather.x);
    float far_k = smoothstep(120.0, 1200.0, length(p) / 4096.0) * daylight * sky_day;
    float toward = dot(normalize(p), sky_sun.xyz) * 0.5 + 0.5;
    vec3 air = mix(vec3(0.9, 0.97, 1.08), vec3(1.08, 1.0, 0.88), smoothstep(0.35, 0.95, toward));
    c = mix(c, c * air, far_k * 0.6);
  }
  vec3 pre_relight = c;
  if (z > 0.0 && golden < 0.5 && (sun_haze > 0.0 || rock_sun > 0.0 || wall_sun > 0.0)) {
    float tag = pix_tag;
    if (rock_tag > 0.0 && rock_sun > 0.0) {
      // (the morning isn't dawn here: the sun is up and lights the rock)
      float daylight = clamp(sky_sun.w * 4.0, 0.0, 1.0) * (1.0 - clouds.w * (1.0 - sky_day)) * (1.0 - weather.x);
      float rndl = dot(world_dir(surf_n), normalize(world_dir(sun_dir.xyz) + vec3(0.0, 1e-4, 0.0)));
      // (the low morning sun grazes most of a peak: the light wraps further round, only the faces
      // turned right away in shade)
      float lit = smoothstep(mix(-0.05, -0.4, sky_day), mix(0.45, 0.3, sky_day), rndl);
      // (under the desert's high sun most of a cliff stands nearly edge on to it: there the narrow step
      // above turned the mesh's few normals into black and white patches)
      float high_sun = noon * min(sun_haze * 1.25, 1.0);
      lit = mix(lit, smoothstep(-0.6, 0.9, rndl), high_sun);
      float far = smoothstep(30.0, 150.0, length(p) / 4096.0);
      // (in the morning the faces away from the low sun deep and lilac-brown, the lit ones warm)
      vec3 shade_k = mix(vec3(0.8, 0.83, 0.92), vec3(0.6, 0.54, 0.64), sky_day);
      // (in the desert under the high sun gentler, both ways: the faces burned orange or went near black, their
      // texture lost)
      shade_k = mix(shade_k, vec3(0.95, 0.96, 1.0), noon * min(sun_haze * 1.25, 1.0));
      // (at the desert's midday: the bright sand all around lights the faces
      // turned from the sun, they went near black beside it)
      shade_k = mix(shade_k, vec3(0.76, 0.7, 0.74), brightness.w * min(sun_haze * 1.25, 1.0) * sky_day);
      vec3 lit_k = mix(vec3(1.5, 1.38, 1.2), vec3(1.85, 1.45, 1.05), sky_day);
      lit_k = mix(lit_k, vec3(1.2, 1.14, 1.06), noon * min(sun_haze * 1.25, 1.0));
      vec3 rock_k = mix(shade_k, lit_k, lit);
      // (and what the shadow map has in shade isn't told apart by its faces: one even light from the
      // sky, the texture and the game's own shading kept)
      rock_k = mix(rock_k, mix(vec3(1.6, 1.42, 1.2), rock_k, 1.0 - rock_sh), high_sun);
      vec3 relit = c * rock_k;
      // (at noon the sandstone's faces in the sun brighter and warmer: it read grey-brown)
      relit = mix(relit, max(mix(vec3(luma(relit)), relit, 1.3), 0.0) * mix(vec3(0.95), vec3(1.2, 1.08, 0.92), lit),
                  desert_noon());
      c = mix(c, relit, daylight * (1.0 - golden * 2.0) * mix(mix(0.55, 0.9, far), 1.0, sky_day) * rock_sun *
                            (1.0 - on_sand));
    }
    if (tag > 0.985 && WS_DRY && sun_haze > 0.0) {
      // (under the desert's high sun the walls' pale plaster: the patches of sun near white, the rest
      // dark, the shape of the shadow map's edge all over them. Closer together)
      c *= mix(vec3(1.0), mix(vec3(0.72, 0.71, 0.72), vec3(1.6, 1.48, 1.3), rock_sh), noon * min(sun_haze * 1.25, 1.0) * clamp(sky_sun.w * 4.0, 0.0, 1.0) * (1.0 - weather.x));
    }
    // the city's walls the same, milder: the game lights a street's both sides alike, so the faces
    // toward the sun a little brighter and warmer, the others a little cooler (not the characters,
    // the shrubs or the sky: plain scenery only)
    if (tag > 0.985 && wall_sun > 0.0 && WS_DRY) {
      float daylight = clamp(sky_sun.w * 4.0, 0.0, 1.0) * (1.0 - clouds.w * (1.0 - sky_day)) * (1.0 - weather.x);
      float wndl = dot(world_dir(surf_n), normalize(world_dir(sun_dir.xyz) + vec3(0.0, 1e-4, 0.0)));
      float lit = smoothstep(-0.15, 0.4, wndl);
      vec3 relit = c * mix(vec3(0.88, 0.9, 0.96), vec3(1.22, 1.15, 1.04), lit);
      // (not far off, where the haze takes over, nor on the ground, which the shadows already shape)
      float wall = 1.0 - smoothstep(0.6, 0.9, abs(world_dir(surf_n).y));
      float near_k = 1.0 - smoothstep(150.0, 500.0, length(p) / 4096.0);
      c = mix(c, relit, daylight * (1.0 - golden * 2.0) * wall * near_k * wall_sun);
    }
    // (and the sand and the rocky ground: the game lights them a greyish white, stopped down above
    // they went a dull grey. Warm golden sand instead, its brightness kept, the sun's side and
    // the shade further apart; less far off, where the haze takes over)
    const vec3 noon_sand = vec3(1.13, 1.0, 0.8);  // its color over its brightness: pale warm cream
    const float noon_mix = 0.3;
    const float noon_sunlit = 1.15;
    const float sand_shade_fill = 0.7;  // of the shade's sky fill, toward the sunlit sand's lift
    const vec3 midday_sand = vec3(1.2, 0.99, 0.66);  // the same at midday: golden tan
    const float midday_sand_mix = 0.15;
    if (((tag > 0.85 && tag < 0.95) || (tag > 0.55 && tag < 0.65)) && sun_haze > 0.0) {
      float daylight = clamp(sky_sun.w * 4.0, 0.0, 1.0) * (1.0 - weather.x);
      float k = daylight * (1.0 - golden * 2.0) * sun_haze *
                (1.0 - 0.6 * smoothstep(80.0, 400.0, length(p) / 4096.0));
      // (the game's baked shadows: the light of one hour in its vertex colors, hard triangles on
      // the sand that never move. Where the shadow map has the sun, dark ground is brought up
      // toward the sunlit sand's brightness, its texture kept)
      {
        const float noon_sand_luma = 0.62;
        float lb = luma(c);
        float under = smoothstep(0.88, 0.55, lb / noon_sand_luma);
        float gain = clamp(noon_sand_luma * 0.95 / max(lb, 0.02), 1.0, 1.9);
        // (and in the open shade by a part of the sky's fill: beside the sand brought up, a
        // courtyard's shade was near black)
        c *= mix(1.0, gain, under * max(sun_lit, shade_fill * sand_shade_fill) * k);
      }
      // (the middle of the day (brightness.w; the light at 48 degrees there, 18 before and after): the
      // sand read flat and washed out, a pale salmon from end to end: a golden tan instead)
      float midday = brightness.w * k;
      vec3 warm = luma(c) * (tag > 0.85 ? noon_sand : noon_sand * vec3(1.02, 0.97, 0.9));
      c = mix(c, warm, k * noon_mix);
      c = mix(c, luma(c) * midday_sand, midday * midday_sand_mix * (tag > 0.85 ? 1.0 : 0.5));
      // (the shade under a high sun: lit by the blue sky and the bright sand around, cooler and not
      // as deep)
      c *= mix(vec3(1.0), mix(vec3(0.8, 0.84, 0.95), vec3(noon_sunlit), max(sun_lit, shade_fill * sand_shade_fill)), k);
    }
  }
  // (nor the fog's: a relit rock far in the heavy fog stood out pale through it)
  c = mix(c, pre_relight, max(dust_veil, fog_veil * tune_fog_keep));
  // the desert at noon: the game's dusty fog and the area's warm grade made everything sepia; the
  // light's white back (the sky's blue kept), a touch brighter
  if (z > 0.0 && WS_DRY) {
    float nd = desert_noon() * (1.0 - weather.x);
    // (and the noon's colors as deep as the game's: the glare and the haze above paled them)
    c *= mix(vec3(1.0), vec3(1.03, 1.02, 1.03), nd);
    c = max(mix(vec3(luma(c)), c, 1.0 + 0.18 * nd), 0.0);
  }
  {
    vec3 graded = c * grade_gain + grade_lift * (1.0 - clamp(c, 0.0, 1.0));
    // (the water takes the grade's brightness but only part of its tint: the desert's warm gain
    // turned the teal sea olive-black. tune_water_dbg 60/62: the full grade, as before)
    if (WS_WET && abs(tune_water_dbg - 60.0) > 0.5 && abs(tune_water_dbg - 62.0) > 0.5) {
      const vec3 lw = vec3(0.299, 0.587, 0.114);
      vec3 gray = c * dot(grade_gain, lw) + vec3(dot(grade_lift, lw)) * (1.0 - clamp(c, 0.0, 1.0));
      // (by the water's share: fully on at any water, its soft edge pixels drew a line)
      graded = mix(graded, mix(gray, graded, WATER_GRADE), clamp(wsurf, 0.0, 1.0));
    }
    c = graded;
  }
  float l = luma(c);
  c = max(mix(vec3(l), c, saturation * (1.0 + 0.12 * weather2.z)), 0.0);
  // (on 0..1, what's over it kept: past 1 the curve falls back to 0, the flames' bright red cores
  // went green and blue)
  vec3 cc = clamp(c, 0.0, 1.0);
  vec3 curve = cc * cc * (3.0 - 2.0 * cc) + (c - cc);
  c = mix(c, curve, contrast * (1.0 - 0.6 * noon * day_look));
  // (less in the brightest parts: they'd go yellow)
  // (a warm grade (dusk) only a little cooler in the shadows: at 18-19h the whole of a dark street
  // is shadow, and the full split pushed Haven's slums deep navy, red near 0)
  float wl = l - 0.35;
  wl *= (wl < 0.0 && warmth > 0.0) ? tune_warm_shadow : 1.0;
  c += warmth * vec3(1.0, 0.25, -0.75) * wl * (1.0 - 0.6 * smoothstep(0.55, 0.9, l));

  // the desert's water by day: the noon exposure, the grade and its contrast took a light teal body to
  // a dark one (Spargus sea 12h from 110 m up: luma 0.16, 0.06/0.19/0.20). Its luma lifted, rolled
  // off toward 1 (glints keep their white), never under 0.06; its hue steered turquoise near the
  // shore and a deeper blue out at sea, less where it mirrors the sky (a low sun's warm sky stays).
  // Not by night (the night factor) nor in a sandstorm's or a cloud's grey. (tune_water_day 1: off)
  if (WS_WET && tune_water_day > 1.0 && sun_haze > 0.0 && abs(tune_water_dbg - 60.0) > 0.5) {
    float wday = smoothstep(0.02, 0.45, sky_sun.w) * (1.0 - clouds.w) * min(sun_haze * 1.25, 1.0) *
                 (1.0 - 0.6 * clamp(weather.x, 0.0, 1.0)) * clamp(wsurf, 0.0, 1.0);
    float g = 1.0 + (tune_water_day - 1.0) * wday;
    float l0 = max(luma(c), 0.0);
    float l1 = max(l0 * g / (1.0 + l0 * (g - 1.0)), 0.06 * wday);
    vec3 lifted = c * (l1 / max(l0, 1e-4));
    // (luma-1 hues: turquoise 0.25/0.62/0.58, deep blue 0.10/0.36/0.60)
    vec3 hue = mix(vec3(0.32, 1.17, 1.94), vec3(0.50, 1.23, 1.15), water_tq) * l1;
    float hk = tune_water_day_hue * wday * smoothstep(0.15, 0.5, sky_sun.w) *
               (1.0 - 0.75 * smoothstep(0.1, 0.6, water_fres));
    // (what was near black has no hue of its own to keep)
    hk = max(hk, wday * (1.0 - smoothstep(0.02, 0.08, l0)));
    // (the bright parts, glints and foam, keep theirs)
    hk *= 1.0 - smoothstep(0.55, 0.85, l1);
    c = mix(lifted, hue, clamp(hk, 0.0, 1.0));
  }

  // the desert under a high sun: the game's ground comes in near white (bluish on the slopes), the
  // grade above whiter still: its highlights rolled off softly (a film shoulder) and warmed back
  // to sand, instead of paper
  if (sun_haze > 0.0 && z > 0.0 && WS_DRY) {
    float ls = luma(c);
    // (only the near whites: one squeezing everything over the mid tones flattened the sand,
    // its ripples and soft shading gone; the exposure above brings it down instead)
    if (ls > 0.7) {
      float to = 0.7 + (ls - 0.7) * 0.6 / (1.0 + (ls - 0.7) * 2.0);
      vec3 tone = c * (to / ls);
      tone = max(mix(vec3(to), tone, 1.35), 0.0);  // (some of the saturation back)
      float k = smoothstep(0.75, 0.95, ls);        // (the whiter, the more toward sand)
      tone = mix(tone, to * vec3(1.2, 0.98, 0.7), 0.7 * k);
      c = mix(c, tone, min(sun_haze * 1.25, 1.0) * (1.0 - flame_keep));
    }
  }

  // (the flames as the game drew them: a sprite with no depth of its own, everything above shaded
  // it as what's behind it, the palm's trunk in its shadow: dim, green-blue)
  // the desert's morning on the ground: warm peach-orange sand and rock (the game's grade leaves
  // them a pale yellow-beige), the far rock richer (the haze greyed it to mauve)
  if (day_look > 0.0 && z > 0.0 && WS_DRY) {
    float mtag = pix_tag;
    float ground = (mtag > 0.3 && mtag < 0.55) ? 0.25 : 1.0;  // (characters a little)
    float far_m = smoothstep(80.0, 400.0, length(p) / 4096.0);
    vec3 g = c * mix(vec3(1.02, 0.91, 0.89), vec3(1.05, 0.9, 0.78), far_m);
    g = mix(vec3(luma(g)), g, 1.04 + 0.15 * far_m);
    g *= mix(1.0, 1.08, far_m);
    // (what the day's light burns near white, the grass's pale tips at noon above all, back to
    // straw: a little darker and warm, not paper)
    // (the sand never darker than a dusky lilac-grey, lit by the open sky: the shade, and the whole
    // plain at the sunset (the game's own light there near black))
    if (mtag > 0.85 && mtag < 0.95) {
      vec3 lifted = g * sand_lift(luma(g), 0.2, 2.0) * vec3(0.97, 0.97, 1.05);
      g = mix(g, lifted, 1.0 - far_m);
    }
    float hl = smoothstep(0.72, 0.95, luma(g));
    g = mix(g, luma(g) * vec3(1.08, 0.96, 0.66) * 0.93, hl * 0.75);
    c = mix(c, g, day_look * ground);
    // (under the high sun not as rich as the low sun makes it)
    c = max(mix(vec3(luma(c)), c, 1.0 - 0.2 * noon * day_look * ground), 0.0);
  }
  // the desert's rock by day never past a sandstone's saturation: the relight's warmth, the grade's
  // and the morning look's stacked up and the far mountains went the most saturated orange in the
  // frame (the low sun keeps its own, richer)
  if (sun_haze > 0.0 && z > 0.0 && WS_DRY && tune_rock_sat > 0.0 && rock_tag > 0.0) {
    float mxr = max(c.r, max(c.g, c.b));
    float satr = (mxr - min(c.r, min(c.g, c.b))) / max(mxr, 1e-3);
    if (satr > tune_rock_sat) {
      float k = mix(1.0, tune_rock_sat / satr, (1.0 - min(golden * 2.0, 1.0)) * (1.0 - flame_keep) * (1.0 - on_sand));
      c = max(mix(vec3(luma(c)), c, k), 0.0);
    }
  }
  // sand outside the desert (Sandover's beach): in the shade never darker than the open sky
  // lights it, a soft grey-blue (the game's own morning light there near black)
  if (sky_day > 0.0 && sun_haze == 0.0 && z > 0.0 && WS_DRY) {
    float stag = pix_tag;
    if (stag > 0.85 && stag < 0.95) {
      vec3 lifted = c * sand_lift(luma(c), 0.6, 2.4) * vec3(1.06, 0.99, 0.92);
      c = mix(c, lifted, sky_day * (1.0 - smoothstep(80.0, 400.0, length(p) / 4096.0)));
    }
  }
  c = mix(c, flame_base, flame_keep);
  // (a tall flame's body: its orange back where the sum of sprites went cream, the white-hot spots kept)
  if (flame_warm > 0.0) {
    float fl = luma(c);
    vec3 orange = vec3(1.0, 0.62, 0.24) * fl / luma(vec3(1.0, 0.62, 0.24));
    vec3 sat = mix(vec3(fl), c, 1.35);
    vec3 warm = max(mix(sat, orange, 0.35 * (1.0 - smoothstep(0.88, 0.99, fl))), 0.0);
    warm *= fl / max(luma(warm), 1e-3);  // (no brighter: only the hue)
    c = mix(c, warm, flame_warm);
  }
  // see-through cloth (Jak's tunic and scarf: the 0.52 tag) as the game draws it: the post's light
  // and shade made it look transparent
  {
    float cl = pix_tag;
    // (surf_share: a car in a wall's shade stood black in the pale fog over the harbour)
    c = mix(c, max(texture(tex_T0, tex_coord).rgb - fx_w * fx_d, 0.0), (cl > 0.505 && cl < 0.535) ? surf_share : 0.0);
    // characters in a shadow, once more after the grade: the grade spares them the land's evening
    // deepening and the cloth above is the game's own color, so in a wall's shade Jak's hair and
    // Daxter stayed sunlit over near-black ground. Darker and a little cooler, like the sky-lit ground
    if (cl > 0.3 && cl < 0.55 && rock_sh > 0.0) {
      // (the lower the sun, the deeper and duller the shade: at dusk the hair and Daxter stayed
      // bright and saturated over near-black ground)
      float dusk = 1.0 - chr_bounce;
      float dk = min(tune_chr_dark + tune_chr_dusk * dusk, 0.9);
      c = mix(c, mix(vec3(luma(c)), c, 1.0 - tune_chr_dusk_desat * dusk), rock_sh * surf_share);
      // (toward brown, not grey-blue: dark yellow hair taking the cool tint read olive green)
      vec3 shade_tint = mix(vec3(0.92, 0.96, 1.04), vec3(1.0, 0.93, 0.86), tune_chr_dusk_warm * mix(0.5, 1.0, dusk));
      c *= mix(vec3(1.0), shade_tint * (1.0 - dk), rock_sh * surf_share);
    }
    // (and at a low sun never darker than this share of the game's own color, in its hue: in a
    // Spargus street at 18h the shade, the grade and the darkening above crushed Jak near black,
    // face and clothes murky, where the game has him readable. Not by night: the night keeps its own)
    if (tune_chr_floor > 0.0 && cl > 0.3 && cl < 0.55 && z > 0.0) {
      vec3 fl = max(texture(tex_T0, tex_coord).rgb - fx_w * fx_d, 0.0) * tune_chr_floor;
      float lf = luma(fl);
      float lc = luma(c);
      // (and at any sun height at half weight: under a roof with the sun high, the Metal Head tower,
      // the shade path left Jak a near-black silhouette in some frames)
      float w = max(1.0 - chr_bounce, tune_chr_floor_any) * (1.0 - night_dark.x) * surf_share;
      if (lf > 1e-3 && lc < lf) {
        c = mix(c, fl, w * smoothstep(0.0, 0.3, (lf - lc) / lf));
      }
    }
  }

  // characters at night: a faint rim of the moon's and sky's light along their edges, so Jak and
  // Daxter read against the dark dock (the scene stays as dark; only the silhouette's last pixels)
  // (post.probes: their probes' open sky, none under a roof)
  vec4 chr_probe = vec4(0.0, 0.0, 0.0, 1.0);
  if (probe_grid.w > 0.0 && pix_tag > 0.3 && pix_tag < 0.55 && z > 0.0) {
    chr_probe = probe_at(view_to_world * p + cam_pos, view_to_world * surf_n);
  }
  if (tune_chr_rim > 0.0 && night_dark.x > 0.0 && pix_tag > 0.3 && pix_tag < 0.55 && z > 0.0) {
    float ndv = clamp(dot(surf_n, normalize(-p)), 0.0, 1.0);
    float rim = pow(1.0 - ndv, 3.0) * night_dark.x * ao * (1.0 - 0.6 * rock_sh) *
                mix(1.0, smoothstep(0.1, 0.7, chr_probe.a), tune_probe_rim);
    c += vec3(0.42, 0.52, 0.78) * rim * tune_chr_rim * (0.35 + luma(c));
  }
  // characters under a roof: the hue of the light coming back from the walls and floor around
  // them (their probes' bounce), the brightness kept
  if (tune_probe_tint > 0.0 && probe_grid.w > 0.0 && pix_tag > 0.3 && pix_tag < 0.55 && z > 0.0) {
    float bl = luma(chr_probe.rgb);
    if (bl > 0.01) {
      vec3 hue = clamp(chr_probe.rgb / bl, vec3(0.6), vec3(1.5));
      vec3 tinted = c * hue;
      tinted *= luma(c) / max(luma(tinted), 1e-4);
      c = mix(c, tinted, tune_probe_tint * (1.0 - chr_probe.a));
    }
  }

  // characters at golden hour: the low sun catches their edges on its side, most when it is behind
  // them (Jak flat and dark against the warm ground at Spargus 18h). Not in the shadow map's shade
  if (tune_chr_gold_rim > 0.0 && golden > 0.0 && sky_sun.w > 0.0 && pix_tag > 0.3 && pix_tag < 0.55 && z > 0.0) {
    vec3 v = normalize(-p);
    float ndv = clamp(dot(surf_n, v), 0.0, 1.0);
    float side = clamp(dot(surf_n, sky_sun.xyz), 0.0, 1.0);
    float back = smoothstep(-0.4, 0.6, dot(-v, sky_sun.xyz));
    float rim = pow(1.0 - ndv, 3.0) * (0.3 + 0.7 * side) * back * golden * sun_lit * (1.0 - 0.6 * rock_sh);
    c += sun_color() * rim * tune_chr_gold_rim * (0.3 + luma(c));
  }
  // backlit grass and leaves (shrub.frag's foliage, 0.97 long): looking toward the sun, its light
  // through the blades, in their own color deepened (light through a leaf comes out greener) and
  // warmed by the sun; the faces turned from the sun take most. Not in the sun's shade, not under
  // an overcast sky, not at night. (Not: Spargus' palm fronds, which carry no flutter flag (weight
  // view at 7h: neither lit nor held back); characters' skin, which has no tag of its own apart from
  // the clothes and fur: the golden rim above is their backlight)
  if (tune_backlight > 0.0 && sky_sun.w > 0.0 && z > 0.0 && ((pix_tag > 0.955 && pix_tag < 0.983) || tie_leaf) &&
      (tune_backlight_split < 0.5 || tex_coord.x > 0.5)) {
    float toward = smoothstep(tune_backlight_cos, 1.0, dot(normalize(p), sky_sun.xyz));
    float thru = 1.0 - 0.6 * clamp(dot(surf_n, sky_sun.xyz), 0.0, 1.0);
    float over_b = clamp((clouds.y - 0.5) * 2.0, 0.0, 1.0);
    float k = toward * thru * (1.0 - over_b) * (1.0 - clouds.w) * smoothstep(0.0, 0.08, sky_sun.w);
    // (not sun_lit: that is N.L, 0 on the faces turned away, the very ones lit through. The shadow
    // map 0.6 m toward the sun instead, past the blades themselves: a tree's or a cliff's shade stops it)
    if (k > 0.0 && shadow_strength > 0.0 && sun_dir.w > 0.0) {
      vec3 bw = view_to_world * (p + sun_dir.xyz * (0.6 * 4096.0 + z * 0.002)) + cam_pos;
      k *= 1.0 - sun_shadow(bw);
    }
    if (tune_backlight > 9.0) {
      // (test: its weight in magenta; toward the sun but held back (shade, cloud) in cyan)
      c = k > 0.0 ? vec3(k, 0.0, k) : vec3(0.0, toward, toward) * 0.5;
    } else if (k > 0.0) {
      vec3 g = max(texture(tex_T0, tex_coord).rgb - fx_w * fx_d, 0.0);
      vec3 leaf = g * g / max(max(g.r, max(g.g, g.b)), 0.02);  // (its hue, deeper)
      c += leaf * sun_color() * k * tune_backlight * surf_share;
    }
  }
  // the low sun's sky fill: the ground turned from it is still lit by the whole bright sky and the
  // sunlit dunes around. The rocky ground's low-light darkening (x0.5), the relight, the golden
  // stop-down and the deepening of dark parts stacked up to x0.4 of the game's color, and a near
  // slope went black-brown with a hard edge: 0.35 of the flat sand, where the game has it 1.15.
  // Never darker than this share of the game's own color (sand, rocky ground, rock), warm
  if (tune_gold_fill > 0.0 && golden > 0.0 && z > 0.0 && pix_tag > 0.55 && pix_tag < 0.95) {
    vec3 fill = texture(tex_T0, tex_coord).rgb * vec3(1.0, 0.9, 0.8) * tune_gold_fill;
    // (the same ground in the sun takes the fill too, in full: where both end on it the shade has
    // nothing left under it, and the floor at the end leaves it alone)
    float lit_l = luma(c) / shade_ratio;
    c = mix(c, max(c, fill), golden * gold_w);
    shade_ratio = clamp(luma(c) / max(mix(lit_l, max(lit_l, luma(fill)), golden), 1e-4), 0.05, 1.0);
  }
  // the whole picture leveled a little: the strongest colors pulled back (the pale ones stay as they
  // are) and the near whites rolled off (above the sand, whose grain they flattened), so that nothing burns (not the flames, the game's own)
  {
    float top = max(c.r, max(c.g, c.b));
    float chroma = top > 0.001 ? (top - min(c.r, min(c.g, c.b))) / top : 0.0;
    vec3 level = mix(vec3(luma(c)), c, 1.0 - 0.2 * smoothstep(0.3, 0.85, chroma));
    float over = max(top - 0.82, 0.0);
    level = max(level, 0.0) * (0.82 + over / (1.0 + over / 0.25)) / max(top, 0.82);
    c = mix(c, level, 0.5 * (1.0 - flame_keep));
  }
  // lightning, after the grade (white, whatever the area's tint): the flash lights the sky cold
  // for an instant (the ground below only faintly: it's far off in the clouds), and the bolt over
  // the sky
  if (weather2.w > 0.0 || bolt_light > 0.0 || sheet > 0.0) {
    vec3 cold = vec3(0.85, 0.9, 1.0);
    c += cold * weather2.w * (z == 0.0 ? 0.06 + c * 0.6 : 0.005 + c * 0.08);
    // sheet lightning: the whole sky glows from inside the clouds
    c += cold * sheet * (z == 0.0 ? 0.26 + c * 0.5 : 0.006 + c * 0.07);
    c += cold * bolt_light * 2.2;
  }

  // (the eye's lift of a dark room spares its bright parts: the palace's honeycomb windows at noon,
  // over the sky, went from the game's 74,54,44 to clipped white panes)
  c *= eye_adapt > 1.0 ? mix(eye_adapt, 1.0, tune_adapt_hi * smoothstep(tune_adapt_hi_lo, 0.9, max(c.r, max(c.g, c.b))))
                       : eye_adapt;
  // the player's brightness (menu "Brightness"): neutral (all 0) skips it, the picture as before.
  // Exposure by the hour (milder on what is already bright: the sky and lamps don't clip), then a
  // toe that raises the darks and keeps black black, by night with a faint cool fill
  if (brightness.xyz != vec3(0.0)) {
    float bm = max(c.r, max(c.g, c.b));
    float bg = 1.0 + brightness.x;
    c *= bg > 1.0 ? mix(bg, 1.0 + (bg - 1.0) * 0.35, smoothstep(0.5, 1.0, bm)) : bg;
    float bd = 0.09 / (dot(c, vec3(0.299, 0.587, 0.114)) + 0.09);
    bd *= bd;
    c *= 1.0 + (brightness.y * 1.6 + brightness.z * 1.4) * bd;
    c += brightness.z * vec3(0.55, 0.7, 1.0) * 0.018 * bd;
  }

  // the game's translucent light columns (the arena's shaft down the wall): their blended draw left
  // the normal target longer than any tag; the shade, occlusion and dusk grade below then took the
  // wall behind for the surface and the column vanished (vanilla draws it). Never darker than the
  // game's own picture there (its effects taken out: they come back below)
  float shaft_m = 0.0;
  // (not on water: Jak 1's sea around the near ocean's cells is a translucent draw too. Taken for such
  // a column, the game's own sea came back over ours there, a pale band with straight sides across
  // the bay that wiped the reflections. tune_water_dbg 94: as before)
  if (tune_shaft_keep > 0.0 && z > 0.0 && (WS_DRY || abs(tune_water_dbg - 94.0) < 0.5)) {
    vec3 gn = texture(tex_T11, tex_coord).rgb * 2.0 - 1.0;
    vec3 raw_scene = max(texture(tex_T0, tex_coord).rgb - fx_w * fx_d, 0.0);
    // (only where the game's picture is bright: a decal strip blended over a floor marks it too. On
    // walls from a lower luma: the column's dim translucent outer third was crushed to black beside its
    // restored core, a hard vertical edge; floors keep the high gate)
    float shaft_lo = mix(tune_shaft_lo, 0.3, smoothstep(0.6, 0.85, abs(dot(surf_n, up_view))));
    shaft_m = smoothstep(tune_shaft_n0, tune_shaft_n1, dot(gn, gn)) *
              smoothstep(shaft_lo, shaft_lo + 0.2, luma(raw_scene)) * tune_shaft_keep;
    c = mix(c, max(c, raw_scene), shaft_m);
    // the column's light on the wall right beside it: within ~4% of the screen of a bright column
    // pixel, never darker than the game's picture times a falloff (the shaded wall cut off at the
    // column's side, 33 -> 140 luma in one step at dusk where vanilla goes 99 -> 138)
    if (tune_shaft_spill > 0.0 && shaft_m < 0.99) {
      // (a spiral of 8 taps turned per pixel and frame, the TAA averages it: a smooth falloff)
      float near_m = 0.0;
      float sj = fract(52.9829189 * fract(dot(noise_px(), vec2(0.06711056, 0.00583715))) + haze.w * 7.13);
      for (int k = 0; k < 8; k++) {
        float f = (float(k) + sj) / 8.0;
        float a = float(k) * 2.39996 + sj * 6.2832;
        float r = 0.045 * f * tune_shaft_spill_r;
        vec2 tuv = tex_coord + vec2(cos(a) * r * texel.x / texel.y, sin(a) * r);
        vec3 tn = texture(tex_T11, tuv).rgb * 2.0 - 1.0;
        float tm = smoothstep(tune_shaft_n0, tune_shaft_n1, dot(tn, tn));
        if (tm > 0.0) {
          tm *= smoothstep(0.3, 0.5, luma(texture(tex_T0, tuv).rgb));
          near_m = max(near_m, tm * (1.0 - f));
        }
      }
      c = mix(c, max(c, raw_scene * tune_shaft_spill), near_m * (1.0 - shaft_m));
    }
  }

  // the low sun's shade floor, last: never under tune_dusk_floor of the game's own color, and in the
  // game's hue. Before the golden and warm grade it came back saturated orange, the blue near 0
  // (arena wall beside the column at 19h 40,22,8, vanilla 73,53,31): a luma floor whose color is
  // the game's, taken over the more the post went under it
  if (tune_dusk_floor_end > 0.0 && tune_dusk_floor > 0.0 && dusk_floor_w > 0.0) {
    vec3 game_c = max(texture(tex_T0, tex_coord).rgb - fx_w * fx_d, 0.0);
    vec3 fl = game_c * tune_dusk_floor;
    float lf0 = luma(fl);
    float lf = lf0;
    float lc = luma(c);
    // (and never past the same ground in the sun less the shade's least depth: where the post has
    // the lit ground under the game's own color (the late dusk going dark, the golden hour's
    // slopes at their fill) the floor made the shade the lighter of the two, in the game's hue: a
    // flat lavender strip from Jak's feet down a dusk slope, big rocks' shade pale patches on dark
    // ground. tune_shadow_dbg 8: as before)
    if (abs(tune_shadow_dbg - 8.0) > 0.5) {
      lf = min(lf, max(lc, lc / shade_ratio * (1.0 - k_dusk_floor_depth * rock_sh)));
    }
    float dd = clamp((lf - lc) / max(lf, 1e-3), 0.0, 1.0);
    c = mix(c, fl * (max(lc, lf) / max(lf0, 1e-4)), dusk_floor_w * surf_share * smoothstep(0.0, tune_dusk_floor_soft, dd));
  }

  // the morning's low sun: the land never much more saturated than the game draws it. The area's
  // grade, the contrast curve (it takes the small channels: blue) and the morning's peach look
  // stacked: Spargus' rock slabs at 7h went lime-orange (147,107,51 vs vanilla 125,101,60, peaks
  // 228,173,93) and the sand orange-red
  const float midday_sat_room = 0.5;
  const float midday_sand_contrast = 0.8;
  const float midday_sand_mid = 0.6;  // the sunlit sand's brightness, where that contrast turns
  if (tune_morning_sat_cap > 0.0 && z > 0.0 && !(pix_tag > 0.3 && pix_tag < 0.55)) {
    float mw = max(morning, sky_morning) * (1.0 - flame_keep);
    if (mw > 0.0) {
      vec3 game_c = max(texture(tex_T0, tex_coord).rgb - fx_w * fx_d, 0.0);
      float gt = max(game_c.r, max(game_c.g, game_c.b));
      float sg = gt > 0.02 ? (gt - min(game_c.r, min(game_c.g, game_c.b))) / gt : 0.0;
      float ct = max(c.r, max(c.g, c.b));
      float sc = ct > 0.02 ? (ct - min(c.r, min(c.g, c.b))) / ct : 0.0;
      // (the desert's midday: richer there, a golden tan; held to the game's
      // pale sand the plain read washed out)
      float mid_cap = 1.0 + midday_sat_room * brightness.w * min(sun_haze * 1.25, 1.0);
      float cap = max(sg * tune_morning_sat_cap * mid_cap, 0.15);
      if (sc > cap) {
        c = mix(c, max(mix(vec3(luma(c)), c, cap / sc), 0.0), mw);
      }
    }
  }
  // the desert's midday ground, last (the picture's own brightness: before the grade and the
  // shoulder the sand sits elsewhere): its light and dark further apart around the sunlit sand's
  // brightness, so the ripples, the pits, the stones' feet and the cast shadows show. The plain
  // was one even tone from end to end
  if (sun_haze > 0.0 && day_look > 0.0 && z > 0.0 && WS_DRY &&
      ((pix_tag > 0.85 && pix_tag < 0.95) || (pix_tag > 0.55 && pix_tag < 0.65))) {
    float mid = brightness.w * min(sun_haze * 1.25, 1.0) * day_look *
                (1.0 - min(golden * 2.0, 1.0)) * (1.0 - weather.x) * (1.0 - flame_keep);
    c *= pow(clamp(luma(c) / midday_sand_mid, 0.3, 1.12), midday_sand_contrast * mid);
  }
  // night: the dim land in the moon's hue, the game's. Jak's lantern pool (warm, x1.3 by the eye's
  // adaptation) and the shade steps before the night darkening left the moonlit desert grey-lilac
  // (22h box 72,69,93, vanilla 51,69,90; lantern off 50,46,61: mauve). The hue only, the
  // brightness kept; the bright core of a lamp's pool and the flames keep theirs
  float night_hue_k = (pix_tag > 0.3 && pix_tag < 0.55) ? tune_night_hue_chr : 1.0;
  if (tune_night_hue > 0.0 && clouds.w > 0.0 && z > 0.0 && night_hue_k > 0.0) {
    vec3 game_c = max(texture(tex_T0, tex_coord).rgb - fx_w * fx_d, 0.0);
    float lg = luma(game_c);
    if (lg > 0.01) {
      float lc = luma(c);
      vec3 gh = game_c * (lc / lg);
      float w = tune_night_hue * night_hue_k * clouds.w * (1.0 - smoothstep(tune_night_hue_lo, tune_night_hue_hi, lc)) * (1.0 - flame_keep);
      // (surf_share: a lamp's glow in the fog took the hue of the dark wall behind it, red and blue patches)
      c = mix(c, max(gh, 0.0), w * surf_share);
    }
  }
  // (test: tune_night_win >= 10 shows the glossy pixels magenta, the window panes cyan)
  if (tune_night_win > 9.0 && z > 0.0 && pix_normal.a > 0.17 && pix_normal.a < 0.5) {
    c = pix_tag > 0.985 && pix_tag < 0.9925 ? vec3(0.0, 1.0, 1.0) : vec3(1.0, 0.0, 1.0);
  }
  // at night some of the window panes are lit from inside (EnhancedMaterials.h's kWindow: glossy,
  // 0.99 long): a warm light, one in tune_night_win_share of the world's cells (a pane's room), each
  // its own strength; above the bloom's knee so the far city gets points of light, and the water's
  // reflections take them. The dark around them stays as dark
  if (tune_night_win > 0.0 && clouds.w > 0.0 && z > 0.0 && pix_normal.a > 0.17 && pix_normal.a < 0.5 &&
      pix_tag > 0.985 && pix_tag < 0.9925) {
    vec3 wp = (view_to_world * p + cam_pos) / 4096.0;
    vec3 cell = floor(wp / vec3(tune_night_win_cell, tune_night_win_cell * 1.25, tune_night_win_cell));
    float h1 = fract(sin(dot(cell, vec3(127.1, 311.7, 74.7))) * 43758.5453);
    float h2 = fract(sin(dot(cell, vec3(269.5, 183.3, 246.1))) * 43758.5453);
    float lit = step(h1, tune_night_win_share) * smoothstep(0.3, 0.8, clouds.w);
    if (lit > 0.0) {
      // (warm to pale, by the room; the pane's own picture kept as a little shading over it)
      vec3 wc = mix(vec3(1.0, 0.62, 0.3), vec3(1.0, 0.85, 0.6), h2) * mix(0.6, 1.0, fract(h2 * 7.3));
      float pic = luma(texture(tex_T0, tex_coord).rgb);
      wc *= tune_night_win * (0.75 + 0.5 * smoothstep(0.0, 0.3, pic));
      c = mix(c, max(c, wc), lit);
    }
  }
  // lamps and lit signs (EnhancedMaterials.h's kLamp: plain, 0.2 long): at night the game's palette
  // darkens them with the walls, the far city went a flat silhouette. Their own picture (the albedo,
  // before the baked light) as light, its bright parts only (the fitting's dark frame stays dark),
  // so the city across the harbour gets points of light and the water's reflections take them
  if (tune_night_lamp > 9.0 && z > 0.0 && pix_tag > 0.12 && pix_tag < 0.28 && pix_normal.a > 0.83) {
    c = vec3(1.0, 1.0, 0.0);  // (test: the lamps' tag, yellow)
  }
  if (tune_night_lamp > 0.0 && clouds.w > 0.0 && z > 0.0 && pix_tag > 0.12 && pix_tag < 0.28 &&
      pix_normal.a > 0.83) {
    vec3 alb = texture(tex_T27, tex_coord).rgb;
    // (props (merc) write no albedo: the game's own color, lifted toward the picture's)
    if (max(alb.r, max(alb.g, alb.b)) < 0.004) {
      vec3 gc = texture(tex_T0, tex_coord).rgb;
      alb = gc * min(0.6 / max(max(gc.r, max(gc.g, gc.b)), 0.02), 4.0);
    }
    float la = max(alb.r, max(alb.g, alb.b));
    vec3 lc = alb * tune_night_lamp_gain * smoothstep(0.15, 0.5, la) * min(tune_night_lamp, 1.0);
    c = mix(c, max(c, min(lc, vec3(1.0))), smoothstep(0.3, 0.8, clouds.w));
  }
  // far buildings' low-res walls (EnhancedMaterials.h's kFacade): their windows are a few painted
  // texels, and the city across the harbour went a flat dark silhouette at night. A grid of windows
  // on the wall's plane (storeys tune_night_facade_floor m), one in tune_night_facade_share of them
  // lit warm, each room its own strength, above the bloom's knee so they read as points of light and
  // the water's reflections take them; box-filtered over the pixel (where a window is under a pixel,
  // its share of it). Up-facing roofs and the dark between them stay as they were
  // (and in Haven any plain or metal wall past tune_night_facade_near: the
  // far quay across Haven's harbour is the port's own metal walls, near ones keep their texture)
  float facade_k = facade ? 1.0 : 0.0;
  if (!facade && city_windows > 0.0 && pix_tag > 0.985 && pix_normal.a > 0.5) {
    facade_k = smoothstep(tune_night_facade_near, tune_night_facade_near * 1.5, length(p) / 4096.0);
  }
  if (tune_night_facade > 9.0 && z > 0.0 && facade_k > 0.0) {
    c = facade ? vec3(1.0, 0.5, 0.0) : vec3(0.3, 1.0, 0.0) * facade_k;  // (test: the tag orange, the far walls green)
  }
  if (tune_night_facade > 0.0 && tune_night_facade < 9.0 && clouds.w > 0.0 && z > 0.0 && facade_k > 0.0) {
    vec3 fn = normalize(pix_normal.rgb * 2.0 - 1.0);
    float side = 1.0 - smoothstep(0.35, 0.6, abs(fn.y));
    vec2 sp = vec2(0.85, 1.0) * tune_night_facade_floor;
    vec2 cu = facade_uv / sp;
    vec2 fw = min(facade_fw / sp, vec2(8.0));
    float cover = pulse_cover(cu.x, fw.x, 0.22, 0.78) * pulse_cover(cu.y, fw.y, 0.3, 0.78);
    if (side > 0.0 && cover > 0.0) {
      // (the room: its cell, and the wall it's on (the plane's offset), so neighbouring walls differ)
      vec2 nh = fn.xz / max(length(fn.xz), 1e-4);
      vec3 wp = (view_to_world * p + cam_pos) / 4096.0;
      vec3 cell = vec3(floor(cu), floor(dot(wp.xz, nh) * 0.5));
      float h1 = fract(sin(dot(cell, vec3(127.1, 311.7, 74.7))) * 43758.5453);
      float h2 = fract(sin(dot(cell, vec3(269.5, 183.3, 246.1))) * 43758.5453);
      // (a footprint over half a cell or more: the rooms' mean instead of one room's)
      float far = smoothstep(0.35, 0.9, max(fw.x, fw.y));
      float lit = mix(step(h1, tune_night_facade_share) * mix(0.55, 1.0, fract(h2 * 7.3)),
                      tune_night_facade_share * 0.78, far);
      vec3 wc = mix(vec3(1.0, 0.62, 0.3), vec3(1.0, 0.85, 0.6), mix(h2, 0.5, far)) * tune_night_facade;
      c = mix(c, max(c, wc), lit * cover * side * facade_k * smoothstep(0.3, 0.8, clouds.w));
    }
  }
  // under a roof the sky through the windows as the game drew it, and what it drew over it with no
  // depth (the palace's honeycomb lattice): the bloom of the bright panes on themselves (+40%), the
  // eye's lift of the dark room (+20%) and the grade made them flat white panes at noon (box 142,104,79,
  // vanilla 74,54,44), the lattice gone
  // (the palace's panes are mostly not the sky but a blended pane with the sky painted on, ~25 m
  // away: its draw left the normal target longer than any tag. Shaded, relit and bloomed as a wall
  // they went cream with drifting blotches at 18h, the lattice lost: those too as the game drew them.
  // tune_pane_keep 0: as before)
  float pane_m = 0.0;
  if (tune_pane_keep > 0.0 && enclosed > 0.0 && z > 0.0) {
    vec3 gn = texture(tex_T11, tex_coord).rgb * 2.0 - 1.0;
    pane_m = smoothstep(tune_shaft_n0, tune_shaft_n1, dot(gn, gn)) * tune_pane_keep;
  }
  if (tune_sky_enclosed_keep > 0.0 && enclosed > 0.0 && (d <= 1e-7 || pane_m > 0.0)) {
    vec3 game_c = max(texture(tex_T0, tex_coord).rgb - fx_w * fx_d, 0.0);
    c = mix(c, game_c * tune_sky_enclosed_gain,
            enclosed * tune_sky_enclosed_keep * (d <= 1e-7 ? 1.0 : pane_m));
  }

  // (indoor smoke and dust the game blended over the floor (the palace hall's grey wisps) stay in the
  // scene and were relit and graded as floor: their light went with the floor's (grey-wisp share
  // 0.14% of the lower half vs vanilla 0.21%). What they added, back, never past the game's colour)
  if (tune_smoke_floor > 0.0 && enclosed > 0.0 && z > 0.0) {
    vec3 sm = max(fx_rest, 0.0) * (1.0 - fx_w);
    if (max(sm.r, max(sm.g, sm.b)) > 0.004) {
      vec3 game_c = max(texture(tex_T0, tex_coord).rgb - fx_w * fx_d, 0.0);
      c = mix(c, max(c, min(game_c, c + sm * tune_smoke_floor)), enclosed);
    }
  }

  // the light effects back, over the graded scene (not stopped down with the bright ground, not
  // adapted to the glare): a gain by day, more over bright ground, their color back, and the sum
  // rolled off at the top with its hue kept
  if (fx_w > 0.0) {
    // (over dark ground (a shaded alley at dawn) an effect never vanished: the full gain there grew
    // an enemy's small purple shot into a saturated magenta blob with bloom, 9 -> ~300 px)
    float g_dark = mix(tune_fx_dark, 1.0, smoothstep(tune_fx_dark0, tune_fx_dark1, fx_under));
    float g = 1.0 + (tune_fx_gain - 1.0) * g_dark * (1.0 + tune_fx_bright * smoothstep(0.25, 0.75, fx_under)) * fx_day;
    // (over water as the game drew them, no gain: a vent's steam, an added grey puff, stood out from
    // the game's dark water, counted as a light and burned yellow-white along a pool's edge at dusk
    // (Haven's slums 18h); and our water is not stopped down with the bright ground the gain makes up for)
    // (tune_water_dbg 17: off, test)
    if (WS_WET && abs(tune_water_dbg - 17.0) > 0.5) {
      g = 1.0;
    }
    vec3 fa = fx_d * g;
    fa = max(mix(vec3(luma(fa)), fa, mix(1.0, tune_fx_sat, fx_day)), 0.0);
    // (over bright ground the sum has nowhere to go: sunlit sand at 0.7 plus a red shot is a pale
    // pink at 1.0. There the effect also covers part of what is behind it, by its own strength: its
    // color shows against the ground instead of only lifting it. Not over dark ground, not at night)
    const float k_fx_cover = 0.6;
    float fa_m = max(fa.r, max(fa.g, fa.b));
    float cover = k_fx_cover * fx_day * fx_w * smoothstep(0.06, 0.6, fa_m) * smoothstep(0.3, 0.7, luma(c));
    vec3 t = c * (1.0 - cover) + fa * fx_w;
    float m = max(t.r, max(t.g, t.b));
    float k = tune_fx_knee;
    if (m > k) {
      float s = k + (1.0 - k) * (1.0 - exp(-(m - k) / max(1.0 - k, 1e-3)));
      t = mix(t, t * (s / m), fx_w);
    }
    c = t;
  }
  if (tune_fx_debug > 0.5) {
    c = tune_fx_debug < 1.5 ? fx_d * 4.0 : tune_fx_debug < 2.5 ? vec3(fx_w) :
        tune_fx_debug < 3.5 ? texture(tex_T23, vec3(uv, 1.0)).rgb : tune_fx_debug < 4.5 ? vec3(fx_day, 0.5, 0.0) :
        tune_fx_debug < 5.5 ? texture(tex_T0, tex_coord).rgb : tune_fx_debug < 6.5 ? texture(tex_T23, vec3(uv, 0.0)).rgb :
        tune_fx_debug > 8.5 ? vec3(flame_keep, fx_w, max(fx_day, flame_warm)) :
        tune_fx_debug > 7.5 ? vec3(shaft_m, fx_w, 0.0) :
        vec3(z / (40.0 * 4096.0), (pix_tag - 0.9) * 5.0, pix_normal.a);
  }
  if (abs(tune_water_dbg - 4.0) < 0.5) {
    c = vec3(wsurf, fx_w, 0.0);  // (test: the water's mask, the effects' weight)
  }
  if (abs(tune_water_dbg - 37.0) < 0.5) {
    // (test: r what was drawn after the sprites' copy (the warp bucket), g water, b a disc lying on
    // it (water_decal), half: the picture before the warp where it isn't water)
    vec3 dw = abs(texture(tex_T0, tex_coord).rgb - texture(tex_T23, vec3(tex_coord, 1.0)).rgb);
    c = vec3(clamp(max(dw.r, max(dw.g, dw.b)) * 8.0, 0.0, 1.0), WS_WET ? 0.6 : 0.0,
             water_decal ? 1.0 : warp_undo ? 0.5 : 0.0);
  }
  if (tune_raw_view > 0.0 && (tune_raw_view < 1.5 || tex_coord.x > 0.5)) {
    c = texture(tex_T0, tex_coord).rgb;  // (test: the game's own picture, for an A/B with vanilla in one run)
  }
  if (abs(tune_water_dbg - 7.0) < 0.5) {
    // (test: red where the far-sea depth copy equals the scene (the reflection march skips those as
    // sea), green the Hi-Z's sea/sky (1e30), blue the near ocean's surface in front of the scene)
    float d3 = texture(tex_T3, tex_coord).r, d6 = texture(tex_T6, tex_coord).r;
    c = vec3(d6 > 1e-7 && abs(d6 - d3) < 1e-7 ? 1.0 : 0.0,
             texelFetch(tex_T29, ivec2(tex_coord * hiz_size), 0).r > 1e29 ? 1.0 : 0.0,
             texture(tex_T5, vec3(tex_coord, 1.0)).r > d3 + 1e-7 ? 1.0 : 0.0);
  }
  // (test 9 / 10: the world normal, this pixel's / the meter-wide one the sun's light uses)
  if (abs(tune_shadow_dbg - 9.0) < 0.5 || abs(tune_shadow_dbg - 10.0) < 0.5) {
    c = world_dir(tune_shadow_dbg < 9.5 ? surf_n : soft_n) * 0.5 + 0.5;
  }
  // (test tune_lamp_map_dbg 2: the strongest shadow each term casts here, over the grey scene:
  // red the lamps' maps, green their march, blue the headlights' march)
  if (tune_lamp_map_dbg > 1.5) {
    c = mix(vec3(luma(c)) * 0.5, vec3(1.0, 1.0, 1.0) * g_lamp_dbg, step(0.02, dot(g_lamp_dbg, vec3(1.0))));
  }
  // (8 is no view: the low sun's shade on faces turned from it as it was, see sun_shadow_wide)
  if (tune_shadow_dbg > 1.5 && tune_shadow_dbg < 7.5) {
    c = vec3(rock_sh, sun_lit, pix_tag);  // (test: the shadow, the sun's light, the material tag)
    if (tune_shadow_dbg > 4.5 && z > 0.0) {
      // (test: how far above this point the near map's caster is: red 0-2 m, green 2-20 m, blue 20-200 m)
      vec3 sw = (light_mvp * vec4(view_to_world * p + cam_pos, 1.0)).xyz * 0.5 + 0.5;
      float gap = (sw.z - texture(tex_T13, sw.xy).r) * shadow_params.x;
      c = vec3(gap / 2.0, gap / 20.0, gap / 200.0);
    }
  }
  if (tune_fx_ab > 0.0 && tex_coord.x > 1.0 - 8.0 * texel.x && tex_coord.y < 8.0 * texel.y) {
    c = fx_ab_off ? vec3(0.0) : vec3(1.0);
  }

  // the night's pale ground (marked in the night block), pressed down here, on the final values: in
  // the night block even -90% came back as -5% (the eyes' adaptation and the lights after it)
  if (pale_w > 0.0) {
    float lc = luma(c);
    float knee = tune_night_pale_knee;
    float target = lc > knee ? knee + (lc - knee) * tune_night_pale_slope : lc;
    c *= mix(1.0, max(target / max(lc, 1e-4), tune_night_pale_cap), pale_w);
    // (the press flattens what it presses: the port's boards at 20h one even lilac sheet with no
    // plank lines. The game picture's own grain (each pixel against its neighbours 2 px away) put back
    // on top, so the gaps and the grain read again)
    if (tune_night_pale_grain > 0.0) {
      vec2 o = 2.0 * texel;
      float m = 0.25 * (luma(texture(tex_T0, tex_coord + vec2(o.x, 0.0)).rgb) +
                        luma(texture(tex_T0, tex_coord - vec2(o.x, 0.0)).rgb) +
                        luma(texture(tex_T0, tex_coord + vec2(0.0, o.y)).rgb) +
                        luma(texture(tex_T0, tex_coord - vec2(0.0, o.y)).rgb));
      float gr = clamp(luma(texture(tex_T0, tex_coord).rgb) / max(m, 1e-3), 0.6, 1.4);
      c *= mix(1.0, gr, tune_night_pale_grain * pale_w);
    }
  }

  // an explosion's flash by day, again here: the highlights' squeeze (luma past 0.7, then past 0.85)
  // and the grade left the noon sand nowhere to go, the blast's light pool was +3 of 255 on the frame.
  // Added here it reads as a warm pool for its half second; the shoulder below keeps its hue
  if (tune_flash_day_late > 0.0 && night_dark.x < 1.0) {
    vec3 fl = g_flash * tune_flash_day_late * (1.0 - night_dark.x);
    if ((look_bits() & 2) != 0) {
      // (look.blast_day: over noon sand this pushed the pool past 1, the shoulder took it to white. Its
      // light only up to the room the pixel has left (0.95), what's left over as the fire's hue)
      float fm = max(fl.r, max(fl.g, fl.b));
      float m0 = max(c.r, max(c.g, c.b));
      float fit = min(fm, max(0.95 - m0, 0.0));
      c += fl * (fit / max(fm, 1e-4));
      float m1 = max(c.r, max(c.g, c.b));
      c = mix(c, vec3(1.0, 0.62, 0.3) * m1, clamp((fm - fit) * 0.9, 0.0, 0.5));
    } else {
      c += fl;
    }
  }
  // a kept flame's hue, again here: put back as the game drew it before the night's grade, a torch's
  // flame still came out a pale cream with lavender tips at night and under a roof (the lamps' glow
  // in the air, the eye's adaptation and the lights after it lay over it): the game's own orange and
  // yellow at the brightness the picture has there now, never less saturated than the game's
  if (flame_keep > 0.0) {
    float fl0 = luma(flame_base);
    float fl1 = luma(c);
    if (fl0 > 0.05) {
      vec3 fh = flame_base * (max(fl1, fl0) / fl0);
      float s0 = 1.0 - min(flame_base.r, min(flame_base.g, flame_base.b)) / max(max(flame_base.r, max(flame_base.g, flame_base.b)), 1e-3);
      float s1 = 1.0 - min(c.r, min(c.g, c.b)) / max(max(c.r, max(c.g, c.b)), 1e-3);
      c = mix(c, fh, flame_keep * smoothstep(0.0, 0.15, s0 - s1));
    }
  }
  // an explosion's fireball, here (look.blast_punch): drawn with the dust ring before the grade it
  // went through the day's stop-down, the highlights' squeeze and the desert's grade as if it were
  // lit sand, and came out the sand's own color with the game's sprites over it: a see-through ring.
  // Past the grade it keeps its own colors, yellow-hot to orange to red and soot, by day and by
  // night; its brightest channel held at 1 (hue kept: no cream core from the shoulder below)
  if (fx_detail > 0.0 && blast_count > 0 && (look_bits() & 4) != 0) {
    float ball_dist = z > 0.0 ? length(p) : 1e12;
    for (int i = 0; i < blast_count; i++) {
      if (blast_dir[i].w < 0.5 && blast_info[i].x < 0.75) {
        vec4 l = blast_layers(i, ray, ball_dist, vec3(0.0), 2);
        l.rgb /= max(max(l.r, max(l.g, l.b)), 1.0);
        c = c * (1.0 - l.a) + l.rgb;
      }
    }
  }
  // snow lying around, past the grade: the overcast day and the highlights' squeeze above hold every
  // pixel to ~0.63, and there snow is grey. A curve that lifts it and never goes flat, so its shade
  // and its tracks stay; less by night, and into the haze far off
  if (snow_lie > 0.0) {
    float l = luma(c);
    float g = mix(tune_snow_white, 1.25, night_dark.x);
    g = mix(g, 1.0, smoothstep(120.0 * 4096.0, 500.0 * 4096.0, z) * 0.6);
    float k = g / (1.0 + (g - 1.0) * min(l, 1.0));
    c = mix(c, mix(c, vec3(l) * vec3(0.975, 1.0, 1.03), 0.85) * k, snow_lie);
  }
  // a shoulder for every pixel: relit lamps, light spill, shafts, bloom and GI added up past 1 and
  // the clamp below cut them to a flat white-yellow with the hue gone. The brightest channel rolls
  // off from the knee (hue kept, below it nothing changes), and what was far past 1 goes toward
  // white, as a hot core does (tune_shoulder_knee >= 1: off)
  if (tune_shoulder_knee < 1.0) {
    float m = max(c.r, max(c.g, c.b));
    float k = tune_shoulder_knee;
    if (m > k) {
      float s = k + (1.0 - k) * (1.0 - exp(-(m - k) / (1.0 - k)));
      vec3 t = c * (s / m);
      c = mix(t, vec3(s), smoothstep(1.0, 1.0 + tune_shoulder_white, m) * 0.6);
    }
  }

  // vignette
  vec2 v = tex_coord - 0.5;
  c *= 1.0 - vignette * smoothstep(0.25, 0.85, dot(v, v) * 2.2);
  // (a NaN or infinity from any term above clamps to a lone white or black pixel, and the TAA keeps
  // it: the game's own color there instead)
  if (any(isnan(c)) || any(isinf(c))) {
    c = texture(tex_T0, tex_coord).rgb;
  }

  // (test: lights.albedo's target: 1 its color, 2 the baked light (a), the right half only)
  if (tune_albedo_dbg > 0.5 && tex_coord.x > 0.5) {
    vec4 ad = texture(tex_T27, tex_coord);
    c = tune_albedo_dbg < 1.5 ? ad.rgb : vec3(ad.a);
  }
  if (tune_flash_dbg > 0.5) {
    c = tune_flash_dbg < 1.5 ? vec3(luma(g_flash), 0.0, luma(g_flash)) + c * 0.3 : c + g_flash;
  }
  color = vec4(clamp(c, 0.0, 1.0) * color_mult.rgb * color_mult.a, 1.0) + color_add;
  // dither to the 8-bit target: a triangular +-1 step of interleaved gradient noise, turned every
  // frame (the TAA then averages it into finer steps): no bands in the sky and the dark shade
  if (tune_dither > 0.0) {
    vec2 fp = noise_px() + 5.588238 * mod(floor(haze.w * 60.0), 64.0);
    float n1 = fract(52.9829189 * fract(dot(fp, vec2(0.06711056, 0.00583715))));
    float n2 = fract(52.9829189 * fract(dot(fp + vec2(47.0, 17.0), vec2(0.06711056, 0.00583715))));
    color.rgb += (n1 + n2 - 1.0) * tune_dither / 255.0;
  }
}
