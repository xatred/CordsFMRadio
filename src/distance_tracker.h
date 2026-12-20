#pragma once

namespace cordsfm {

// Real 3D player-to-vehicle distance tracker powered by VISE SDK when loaded
// as a VISE plugin. Safely reports HasDistance() == false when loaded standalone
// in VODKA's mods/ folder without VISE.
namespace DistanceTracker {

bool HasDistance();
bool IsInVehicle();
float DistanceMeters();

} // namespace DistanceTracker

} // namespace cordsfm
