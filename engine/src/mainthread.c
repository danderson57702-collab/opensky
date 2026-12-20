#include "mainthread.h"

#include <psp2/kernel/clib.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>

static SceUID main_tid = -1;
static SceUID go_sema = -1, wake_sema = -1, call_done_sema = -1;
static SceUID worker = -1;
static int parallel = 1;

static void (*volatile job_fn)(void *);
static void *volatile job_arg;
static volatile int job_running, job_finished;
static volatile float job_ms;

static void (*volatile call_fn)(void *);
static void *volatile call_arg;
static volatile int call_waiting;

int mainthread_is(void) {
	return main_tid < 0 || sceKernelGetThreadId() == main_tid;
}

static int world_thread(SceSize args, void *argp) {
	(void)args, (void)argp;
	for (;;) {
		if (sceKernelWaitSema(go_sema, 1, NULL) < 0)
			return 0;
		const SceUInt64 t0 = sceKernelGetProcessTimeWide();
		job_fn(job_arg);
		job_ms = (sceKernelGetProcessTimeWide() - t0) / 1000.0f;
		__sync_synchronize();
		job_finished = 1;
		sceKernelSignalSema(wake_sema, 1);
	}
}

void mainthread_init(void) {
	main_tid = sceKernelGetThreadId();
	go_sema = sceKernelCreateSema("world_go", 0, 0, 1, NULL);
	wake_sema = sceKernelCreateSema("world_wake", 0, 0, 8, NULL);
	call_done_sema = sceKernelCreateSema("world_call", 0, 0, 1, NULL);
	// Core 1 (the people's posing has it after the world's turn: never both at once); a priority under the main thread's
	// and the sound's, 512 KB of stack (a creature's path search, its senses)
	worker = sceKernelCreateThread("world", world_thread, 0x10000100 + 2, 512 * 1024, 0, SCE_KERNEL_CPU_MASK_USER_1, NULL);
	if (go_sema < 0 || wake_sema < 0 || call_done_sema < 0 || worker < 0 || sceKernelStartThread(worker, 0, NULL) < 0) {
		sceClibPrintf("world: no second-core thread (%x %x %x %x): the world runs on the main core\n", go_sema, wake_sema,
		              call_done_sema, worker);
		worker = -1;
	}
}

void mainthread_set_parallel(int on) {
	parallel = on;
}

void mainthread_call(void (*fn)(void *), void *arg) {
	if (mainthread_is() || !job_running) {
		fn(arg);
		return;
	}
	call_fn = fn, call_arg = arg;
	__sync_synchronize();
	call_waiting = 1;
	sceKernelSignalSema(wake_sema, 1);
	sceKernelWaitSema(call_done_sema, 1, NULL);
}

static void serve(void) {
	if (call_waiting) {
		__sync_synchronize();
		call_fn(call_arg);
		call_waiting = 0;
		__sync_synchronize();
		sceKernelSignalSema(call_done_sema, 1);
	}
}

void world_job_start(void (*fn)(void *), void *arg) {
	if (worker < 0 || !parallel) {
		const SceUInt64 t0 = sceKernelGetProcessTimeWide();
		fn(arg);
		job_ms = (sceKernelGetProcessTimeWide() - t0) / 1000.0f;
		return;
	}
	job_fn = fn, job_arg = arg, job_finished = 0, call_waiting = 0;
	__sync_synchronize();
	job_running = 1;
	sceKernelSignalSema(go_sema, 1);
}

int world_job_running(void) {
	return job_running;
}

void world_job_wait(void) {
	if (!job_running)
		return;
	for (;;) {
		serve();
		if (job_finished)
			break;
		sceKernelWaitSema(wake_sema, 1, NULL);
	}
	serve();
	__sync_synchronize();
	job_running = 0;
	// (wakes left over from calls served before their signal was taken: dropped)
	SceUInt timeout = 0;
	while (sceKernelWaitSema(wake_sema, 1, &timeout) >= 0)
		timeout = 0;
}

float world_job_last_ms(void) {
	return job_ms;
}
