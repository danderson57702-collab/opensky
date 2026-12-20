#ifndef GRASS_H
#define GRASS_H

// Skyrim's grass about you (converter/extract_grass.py): the cells around read in and merged on the stream thread's
// finish, drawn out to the reach the detail setting gives (0: none)
void grass_init(const char *pack_dir);
void grass_set_reach(float m);
void grass_set_density(int half); // (Graphics' Grass: Half - every other clump; cells built again)
void grass_update(float x, float z, int outdoors);
void grass_draw(float cam_x, float cam_z);

#endif
