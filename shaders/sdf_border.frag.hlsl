// A fill and the border drawn over it inside the same outline, as one shape (PAPER.md, section
// 3.3): the fill where the border leaves it and the border over the fill on the band between
// the outer edge and the edge moved in by the width, both from one distance. Drawn as two
// shapes, each anti-aliased by its coverage, the outer edge would get a fringe of the fill.
// Only the fragment stage and the instance differ from sdf_color: the border colour comes
// with the instance (sdf_border.vert.hlsl), its width is the thickness.
#define SDF_BORDER 1
#include <sdf_color.frag.hlsl>
