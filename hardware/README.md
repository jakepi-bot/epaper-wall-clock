# Enclosure (v17)

3D-printable case for the 7.5" e-paper clock. Three parts, no screws or tools: the
bezel snaps onto the body, the battery door snaps into the back, and the driver board
and AtomS3 Lite drop into their pockets.

## Files

- `stl/clock_body_v17.stl` — back box: battery bay with screwless door opening, driver-board
  shelf and slides, vertical AtomS3 Lite slot, wire slot, single-nail keyhole hanger with
  a short sideways leveling travel.
- `stl/clock_bezel_v17.stl` — front frame and wrap-around skirt; the latch bead sits at the
  skirt mouth so the bezel slides on freely and clicks at full seat.
- `stl/clock_door_v17.stl` — tool-less battery door.
- `wall-clock-v17.3mf` — Bambu Studio / OrcaSlicer project with the complete print layout.
- `images/case-v17-preview.png` — assembly render.
- `images/wiring-map.png`, `images/wiring-list.png` — wiring diagrams (also linked from the main README).

## Print settings

Printed on a Bambu Lab A1 with PETG: 0.2 mm layers, 3 walls, 15% gyroid infill, no supports.
PLA also prints; PETG is the tested choice for the snap fits.

## Fitting notes

- Print and test-fit the bezel to the body before mounting anything. Print the body
  back-face-down and the bezel face-down.
- The panel is held between the bezel recess and foam tape on the body front rim; the
  driver board sits on the internal shelf, the Atom in the vertical slot with its antenna
  facing the back plate.
- The hanger is a keyhole slot for one nail. After hanging, slide the case sideways to
  level it as the battery weight changes.
- Panel flex ribbon routing is tight; check `images/case-v17-preview.png` for the pocket
  layout. Route the ribbon around the Atom, not over its antenna.
