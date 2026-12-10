#pragma once

#include "viewer_scene.hpp"

#include <string>

namespace pollux {

Texture565 make_procedural_texture(const std::string& id, const std::string& kind, int size = 32);
bool load_texture_file(const std::string& id, const std::string& filepath, Texture565& out_tex, std::string& out_error,
                       bool grayscale = false);

void generate_procedural_bitmask(const std::string& kind, int& out_w, int& out_h, std::vector<uint8_t>& out_planes);

bool load_viewer_scene_yaml(const std::string& path, ViewerScene& out_scene, std::string& out_error);
ViewerScene make_demo_bonsai_scene();
void build_scene_view_table(ViewerScene& sc,
                            float pitch_min, float pitch_max, int pitch_cells,
                            float yaw_min, float yaw_max, int yaw_cells);

} // namespace pollux
