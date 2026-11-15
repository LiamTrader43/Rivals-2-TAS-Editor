// Training mode's display options, in any local match (proxy.cpp). Applied
// on the game thread at the next frame.
#pragma once

namespace display
{

// Shows or hides hitboxes (training mode's "Show hitboxes").
void SetHitboxes(bool shown);

// 1 shown, 0 hidden, -1 unknown (no match yet).
int Hitboxes();

}  // namespace display
