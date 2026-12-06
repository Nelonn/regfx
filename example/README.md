# SVG path viewer

Run `regfx_sdl3_example --svg tests/assets/Ghostscript_Tiger.svg` from the repository root (optionally add `--d3d12`). Drop another SVG into the window to replace the scene. Wheel zooms around the pointer; hold the middle mouse button to pan. Loading a new file resets the view and fits the scene to the window.

This viewer uses the benchmark SVG parser and renders through `Canvas::drawPath`. Supported: path/group geometry with M/L/H/V/C/S/Q/Z commands, solid fills/strokes, basic transforms and even-odd fills. This is not a complete SVG renderer: arcs, CSS, gradients, text, masks and group compositing are not supported. Unsupported content may be omitted. Use the bundled tiger and Paris fixtures for path renderer inspection.
