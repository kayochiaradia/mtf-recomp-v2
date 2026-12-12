# Guest kernel

| File | Responsibility |
|---|---|
| `kernel.h` | Kernel services used by other runtime modules |
| `kern_int.h` | Private object, thread and wait-queue state |
| `svc.c` | Dispatch and argument handling for guest SVCs |
| `kern_object.c` | Object lifetimes, handles (`kern_handle_pair`: two handles under one lock), events and shared memory |
| `kern_thread.c` | Guest thread scheduling, including virtual cores and blocking |
| `wait_stats.h` | Snapshot of completed sleeps, mutex transfers, spin outcomes and kernel-lock contention |
| `kern_sync.c` | Wait queues for handles, guest mutexes, process-wide keys and addresses |
| `kern_ipc.c` | Named ports, sessions and synchronous service requests |
| `kern_time.c` | The guest system tick |
| `kern_transfer.c` | Transfer-memory objects |
| `kern_crash.c` | Guest crash reports |

## Lock order

The kernel mutex `G` guards every sleep count and duration, each waiter's mutex-grant timestamp, the hand-over
count, sum, both maxima and histogram, and the contended-acquisition count and time for `G` itself. Readers copy
the counters under `G` and release it before formatting or logging. The enable flag is atomic because a thread must
read it before acquiring `G`. The lock order is documented in `kern_int.h`.

A mutex waiter joins the arbitration queue and returns its virtual core under `G`. An eligible host thread then
polls only its own atomic flags with `G` released. The running thread holds a reference to itself. All reads of the
owner and queue stay under `G`. An owner leaving its core, or a transfer to a different owner, can clear the waiter's
polling hint. The hint only shortens the spin.

The waker removes the winner, stores the result, release-stores `woken` and always signals the waiter's condition
variable under `G`. An acquire poll can observe that publication. Whatever ended the poll, the waiter reacquires
`G` and checks `woken` again. An earlier grant is visible there. For a later grant, the condition wait atomically
releases `G` and starts waiting before the waker can signal. Spurious signals (including core grants on the same
condition variable) retest the predicate. Spin counters join the other counters under `G` on return to a core.
