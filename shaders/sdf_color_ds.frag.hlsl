// Dual-source variant of sdf_color.frag.hlsl: a second fragment output lets the
// coverage-sensitive Porter-Duff modes be drawn in one pass (see dualSourceFactor in
// color.hlsl). Only the fragment stage differs; both variants share sdf_color.vert.hlsl.
#define SDF_DUAL_SOURCE 1
#include <sdf_color.frag.hlsl>
