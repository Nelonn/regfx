// The vertex stage of sdf_border.frag.hlsl: sdf_color.vert.hlsl with the border colour as one
// more instance attribute, after the others (sdf_border::Instance in src/shaders.hpp).
#define SDF_BORDER 1
#include <sdf_color.vert.hlsl>
