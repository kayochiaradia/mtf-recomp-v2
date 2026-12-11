# Guest kernel

| File | Responsibility |
|---|---|
| `kernel.h` | Kernel services used by other runtime modules |
| `kern_int.h` | Private object, thread and wait-queue state |
| `svc.c` | Dispatch and argument handling for guest SVCs |
| `kern_object.c` | Object lifetimes, handles, events and shared memory |
| `kern_thread.c` | Guest thread scheduling, including virtual cores and blocking |
| `wait_stats.h` | Snapshot of completed waits, mutex transfers and kernel-lock contention |
| `kern_sync.c` | Wait queues for handles, guest mutexes, process-wide keys and addresses |
| `kern_ipc.c` | Named ports, sessions and synchronous service requests |
| `kern_time.c` | The guest system tick |
| `kern_transfer.c` | Transfer-memory objects |
| `kern_crash.c` | Guest crash reports |

The kernel mutex `G` guards every sleep count and duration, each waiter's mutex-grant timestamp, the hand-over
count, sum, both maxima and histogram, and the contended-acquisition count and time for `G` itself. Readers copy
the counters under `G` and release it before formatting or logging. The enable flag is atomic because a thread must
read it before acquiring `G`. The lock order is documented in `kern_int.h`.
