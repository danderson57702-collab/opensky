"""Work shared between processes: independent files are made by a pool; every
result that has an order is put together in that order, so the output is the same as one at a time."""
import multiprocessing
import os

WORKERS = int(os.environ.get("OPENSKY_WORKERS") or max(1, min(8, (os.cpu_count() or 2) - 2)))
_pool, _waiting = None, []


def pool():
    global _pool
    if _pool is None:
        _pool = multiprocessing.get_context("spawn").Pool(WORKERS)
    return _pool


def submit(fn, *args, done=None):
    """Runs fn(*args) in the pool; done(result) is called here, by drain. An error is raised by drain."""
    _waiting.append((pool().apply_async(fn, args), done))


def drain():
    """Waits for everything submitted."""
    global _waiting
    waiting, _waiting = _waiting, []
    for result, done in waiting:
        value = result.get()
        if done:
            done(value)


def ordered(fn, tasks):
    """fn's results for the tasks, in their order."""
    return pool().imap(fn, tasks, chunksize=1)


def reset():
    """Everything waited for, and the pool's processes (and what they keep in memory) let go."""
    global _pool
    drain()
    if _pool is not None:
        _pool.close()
        _pool.join()
        _pool = None
