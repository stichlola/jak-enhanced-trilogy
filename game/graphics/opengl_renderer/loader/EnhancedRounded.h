#pragma once

#include <string>

#include "common/custom_data/Tfrag3Data.h"

/*!
 * Jak Enhanced: the game's low-poly pieces (palms, posts, barrels, ropes) drawn round. When a level
 * loads, the triangles of the pieces listed in custom_assets/<game>/rounded.json are split into
 * n x n smaller ones, laid on a curved patch through the game's own vertices (cubic triangles: "PN
 * triangles", with the hard edges kept). The piece keeps its place, its textures, its baked light, its
 * sway in the wind and its reflections; its shadows follow, and its size and outline corners don't
 * move. The collision stays the game's. Only names are listed: no model ships.
 *
 * rounded.json: {"protos": {"<TIE or shrub proto>": [angle, n]},
 *                "wind": {"<texture of the game's wind ties>": [angle, n]},
 *                "tfrag": {"<tfrag texture>": [angle, n]},
 *                "leaves": {"<TIE leaf cards' texture>": "<model in scenery/>"}}
 * angle: edges sharper than this many degrees stay edges (they still bend along their length);
 * n: how many pieces each side is split into.
 *
 * leaves: the game's flat leaf cards drawn as modeled leaves, bent over each card (a model of ours, laid
 * flat: x across -1..1, y off the blade, z along from its stem 0..1; each mesh in the glb a variant).
 *
 * JAK_ENHANCED_ROUNDED=0 turns it off (read when a level loads).
 * After enhanced_tie_wind_weights (the sway is interpolated), before the scenery and the ray tracing.
 */
void enhanced_round_level(tfrag3::Level& level, const std::string& name);

// is this TIE or shrub proto drawn with a model of ours (rounded.json's "models")?
bool enhanced_piece_modeled(std::string proto);
