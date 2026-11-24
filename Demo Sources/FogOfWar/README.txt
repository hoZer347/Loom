FogOfWar
========

A Loom project showing fog of war. Press Play.

    Scenes/Main.loomscene     a patrolled hillside under a camera, with props on it
    Scripts/Terrain.hpp       builds the rolling ground the fog covers
    Scripts/Patrol.hpp        walks the scout round a loop on the ground
    Scripts/Shape.hpp         draws a cube or sphere and stands it on the ground
    Assets/Lit.shader         the shader they draw with

The Terrain GameObject holds a FogOfWarHost, which covers the ground and the
props under it with fog. Black is ground nothing has seen, dimmed is ground
the scout or the outpost has seen and left, and clear is ground in range of one
now. The host lists the teams: Player and Ally reveal, Neutral and Enemy do not.

Each unit carries a FogOfWarAgent naming its team and its range. The blue scout
walks a loop, and the blue outpost stays put. The green ally reveals around
itself. The yellow neutral and the red raider are hidden, with what is under
them, until a revealing agent comes within range, and hide again once it goes.

Select the Terrain and change Resolution, Edge or Explored Opacity, or press
Rebuild to start over. Pick a unit's team from the list in its inspector.
