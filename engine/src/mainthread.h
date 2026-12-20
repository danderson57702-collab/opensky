#ifndef MAINTHREAD_H
#define MAINTHREAD_H

// The game's world (creatures, people, followers) is run on a second core while the first draws the frame. The GPU's
// library (vitaGL) is the first core's alone: what the world does that needs it - a creature's textures read in, a
// model's buffers given back - is handed to the first core and waited for (it does them as it waits for the world).

void mainthread_init(void);  // (at start, on the main thread)
int mainthread_is(void);     // whether this is the main thread
// fn(arg) on the main thread: now if this is it, else handed over and waited for
void mainthread_call(void (*fn)(void *), void *arg);

// The world's turn on the second core: started (fn(arg)), then waited for - the main thread doing what's handed to it
// meanwhile. Without the thread (or switched off: mainthread_set_parallel(0)) fn runs at once, on the main thread
void world_job_start(void (*fn)(void *), void *arg);
void world_job_wait(void);
int world_job_running(void);
void mainthread_set_parallel(int on);
float world_job_last_ms(void); // (how long the last one took on its core)

#endif
