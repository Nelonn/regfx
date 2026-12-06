// Dual-source variant of path.frag.hlsl: a second fragment output lets the coverage-sensitive
// Porter-Duff modes be drawn in one pass (see dualSourceFactor in color.hlsl). Only the
// fragment stage differs; both variants share path.vert.hlsl.
#define PATH_DUAL_SOURCE 1
#include <path.frag.hlsl>
