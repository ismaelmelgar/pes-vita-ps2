/* Select before starting the game/draw threads; changing aspect during a frame is unsupported. */
#pragma once
extern int aspect_wide;
extern float aspect_cull[2];
void aspect_set(int wide);
unsigned aspect_edge(unsigned edge);
