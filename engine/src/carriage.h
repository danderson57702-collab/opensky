#ifndef CARRIAGE_H
#define CARRIAGE_H

// The carriage drivers (carriage.c): a ride to a hold's capital for the carriage price
int carriage_is_driver(int actor);
int carriage_topics(int actor, const char **opts, int max); // (the cities offered as choices; 0 for anyone else)
void carriage_say(int actor, int k);                        // (chosen: paid, the ride waiting - carriage_take_travel)
int carriage_take_travel(void);                             // (a map marker to travel to, once; -1 none)

#endif
