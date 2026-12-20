#ifndef LOADSCREEN_H
#define LOADSCREEN_H

// Skyrim's loading screens (pack ui/loadscreens.txt, converter/loadscreens.py): a model and a line of lore,
// one picked at random as a place loads
void loadscreen_init(const char *pack_dir);
void loadscreen_pick(unsigned salt); // (a new one, as a load begins)
void loadscreen_end(void);           // (its model let go, the load done)
const char *loadscreen_text(void);   // its words; NULL: none
void loadscreen_draw(float t, float alpha); // its model, over the black (after the menus' layer)

#endif
