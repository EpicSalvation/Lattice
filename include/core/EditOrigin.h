#pragma once

#include <cstdint>

/// Where an edit entering the edit pipeline came from.
///
/// WHY: authority policies receive only (player, position, voxel), but a game's rules
/// often need to treat the two differently — e.g. a "no building above the ceiling"
/// rule should reject a PLAYER placing a block there, but must not reject the engine's
/// own structural-collapse or fluid-flow plugins clearing/moving voxels. The pipeline
/// publishes the origin of the edit being evaluated through
/// PluginManager::currentEditOrigin() while policies and hooks run.
///
///  - Player:     an intentional edit by a player (Engine::applyEdit /
///                NetworkManager::applyEdit, replicated intents from clients).
///  - Simulation: an edit written by a plugin through ctx.apply_edit (structural
///                response, fluid realisation, falling debris, ...).
enum class EditOrigin : uint8_t { Player = 0, Simulation = 1 };
