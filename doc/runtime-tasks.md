# Support coroutine scheduler

`reemotion::support::coroutine` supplies the independent `reemotion_coroutine`
library. Public headers live under `reemotion/support/coroutine/`: `task.hpp`,
`scheduler.hpp`, `channel.hpp` and `notification.hpp`; implementation lives in `src/support/coroutine`.
The existing required C++20 build supplies `<coroutine>`, with no separate
compiler flag, exceptions, RTTI, LLVM or external coroutine dependency.

Application now adopts one GS coroutine on the process main thread. SDL retains
its ordinary event loop, calling poll once per iteration and using its existing
bounded event wait and custom wake events. SDL itself is not a coroutine.
The existing EE worker also has its own Scheduler: it posts a Runtime startup
coroutine and calls `run_until_complete()`. EE/IOP/SIF, guest fibers and EeClock
retain their execution paths. The separate
[VIF1/VU1 worker](vu1-execution.md) uses a Transport loop and condition variable;
it does not adopt this scheduler. Future coroutine owners must specify device
messages, reset and virtual time rules before adoption.

For the proposed Runtime redesign, the agreed scope is host-side Runtime task
scheduling. The Runtime Scheduler manages the worker's host startup/tasks; the
AOT call chain retains its ordinary execution path. See the
[clock design agreement](ee-clock.md#agreed-runtime-coroutine-boundary).

## Public interface

```cpp
enum class PollState { ready, idle, stopped };

class Scheduler {
public:
    Scheduler();
    ~Scheduler();
    Scheduler(const Scheduler&) = delete;
    Scheduler& operator=(const Scheduler&) = delete;

    Result<void> post(Task&& task);
    Result<PollState> poll();
    Result<void> run();
    Result<void> run_until_complete();
    void stop() noexcept;
    bool stop_requested() const noexcept;
    YieldAwaiter yield() noexcept;
    SleepAwaiter sleep(std::chrono::nanoseconds duration);
};
```

Task bodies return with `co_return;`. Missing files and other business outcomes
belong to the coroutine method, optionally communicated through a Channel. They
are not stored or interpreted by Scheduler. Task IDs, joins, result collection,
individual cancellation and a public pump are not supplied. There are no old
interface/namespace aliases.

Tasks are lazy and move-only. Creation allocates the frame using nothrow
allocation; allocation failure remains distinguishable from an empty Task.
Destroying an unsubmitted Task releases its frame without executing its body.

`post` can run on any thread, before or during any driver. Success transfers
ownership and wakes the owner; failure leaves the input Task intact for retry or
disposal.
It reports empty Task, failed frame allocation, capacity exhaustion, stopped
admission or wait-backend initialization failure. It never waits for capacity or
for execution. Queue publication uses the existing MPSC ring; notification
bookkeeping can briefly acquire the cond mutex, so post is not claimed to have
strict lock-free/wait-free progress.

The total capacity is 64 tasks, including admitted publishers, queued frames and
all active/suspended owner records. Successful completion returns capacity
immediately after owner-side frame destruction. Arbitrary caller-held,
unsubmitted Tasks remain the caller's responsibility and are outside that limit.
A failed post never destroys the caller's frame. The same Task object must not
be concurrently modified by several callers.

## Owner loop and lifetime

Scheduler may be constructed on another thread. The first `poll()`, `run()` or
`run_until_complete()` binds ownership to its calling thread. Later drivers
must use that same thread; foreign, concurrent and recursive driving fail
without disturbing execution. Repeated `poll`/`run_until_complete` calls and then
one `run` are supported. `run` can only be called once; it stays alive when
empty, waiting for later posts until stop. The scheduler creates no host threads.

The owner drains MPSC submissions into fixed records and executes local
current-round and next-round FIFO queues, sharing the total 64-task bound. Each
resume runs until the next suspension or completion; it cannot be preempted.
Publication, readiness and resumption are separate: other threads
never resume a coroutine handle. Completed frames are destroyed on the owner
after resume returns, without user result collection. Only registered library
awaiters are supported; an unregistered foreign suspension is a contract error.

### One round with poll

`poll()` drives one round and returns without waiting on the cond or waiting for
an unpublished MPSC head. The round has these rules:

1. Promote the previous next-round queue, append the readable submission prefix,
   sample monotonic time and check waiting operations. Sleep expiry is checked
   exactly once here, before executing any task body.
2. Execute the current FIFO until empty. `co_await yield()` appends the task to
   this FIFO's tail, so it may resume again during this same call. There is no
   retry/resume limit; tasks must eventually complete or leave the round.
3. `co_await sleep(0ns)` defers to the next round. Submissions admitted during
   task execution and wait operations completed during the round also enter the
   next queue. End-of-round Channel readiness checks can commit messages, but
   do not check sleep expiry again. Cross-thread publication races may leave
   work for a later poll; another thread never resumes a task itself.

`PollState::ready` means the next queue contains work. `idle` means there is no
queued next-round work: there may still be sleeping/Channel waits, an unpublished
submission or a concurrent arrival. It does not mean completion, nor promise
that a timer has not become due during the round. `stopped` means stop was
requested and all accepted tasks and publishers have drained. A completed task
alone does not stop the scheduler. Once stopped, later polls return stopped.

For example, a device task can retry immediately with `yield()` while it expects
progress within this round, or defer with `sleep(0ns)` to return control to its
host loop. A task that yields forever prevents poll from returning. Host-driven
loops own their pacing; poll never sleeps on their behalf.

Both blocking drivers use these same rounds. They immediately start another
round for ready work, otherwise wait on the cond until a notification or the
nearest deadline. They do not maintain a separate execution order or per-resume
timeout scan.

### Run until all tasks complete

`run_until_complete()` returns naturally once there are no accepted tasks or
in-flight publishers. This includes current/next-round tasks, sleeping timers,
Channel waits and reserved but unpublished MPSC submissions. A merely empty
ready queue is insufficient: pending timers and Channel operations keep the
driver alive, using the same cond wait and wakeup handshake as `run()`.
An empty scheduler returns immediately. A Channel wait with no eventual message,
close or stop can keep the call waiting indefinitely.

Natural completion reclaims all accepted frames on the owner without requesting
stop, closing admission or consuming the one persistent `run()` call. The owner
may post another batch and call `run_until_complete()` again, mix it with `poll`,
or subsequently enter `run()`. An endpoint without a pending task is not work;
bound endpoints still require owner-side cleanup before scheduler destruction.

Completion observes the in-flight publisher count before the shared task-credit
count. An already admitted publisher must publish or roll back before completion;
an unpublished queue head is not exhaustion. Posts racing after the successful
completion observation remain accepted for a later driver call. Returning does
not prevent future posts or synchronize their callers: join external producers
before destruction. Use `run()` when an empty scheduler must continue serving
future arrivals.

```cpp
Scheduler scheduler;
// Post a finite group of lazy tasks, including tasks that sleep or use Channels.
if (auto posted = scheduler.post(make_task(scheduler)); !posted)
    return posted;
return scheduler.run_until_complete(); // no explicit stop needed
```

Explicit stop and infrastructure failures use the same cooperative cleanup as
the other drivers. Stop discards unstarted tasks and cancels waits of started
tasks; all accepted frames and publishers drain before returning. The retained
first infrastructure error is returned after cleanup, including on later calls.

Application deliberately uses poll instead of a blocking driver: each SDL loop
iteration drives one GS batch (up to 256 commands), then handles SDL events through the
existing `SDL_WaitEventTimeout(..., 16)` and bounded event drain. GS yields with
sleep(0ns). The ready state of that persistent task does not bypass SDL waiting
or imply real queued device work. Command publication, returned reply space,
stop and worker completion send custom SDL wake events; the timeout covers
filtered/missed hints. The SDL wait backend is unchanged; no timer/event worker
is added.

The private host `gs_task.hpp` lends the existing Core/Transport to this task;
errors are recorded in Application, which cancels execution and drains frames
before resource teardown. A full reply queue retains one completed reply and
returns; later visits publish it before consuming another command. This removes
the main-owner condition wait, not Vulkan fence waits inside backend calls.

MPSC messages contain internal frame handles. Ownership leaves the input Task
before publication, so an immediately running consumer cannot race a remaining
Task owner. Failed publication restores that ownership. The admission gate
combines stop state with an in-flight publisher count. A reserved unpublished
head cannot be skipped, and shutdown cannot return while a publication is still
outstanding. Every admitted publisher completes its nonthrowing publication or
rolls back its credit; completion always notifies, even if a later publisher has
already notified through the same queue.

`stop()` is cross-thread safe, permanent and idempotent. It closes admission and
wakes the owner. Accepted tasks whose bodies have not started are destroyed on
the owner without running them. Started tasks resume cooperatively: yield/sleep
return cancellation; uncommitted Channel waits return cancelled. Tasks must
clean up and return. A task that never suspends, or ignores cancellation, can
prevent shutdown; there is no timeout-based forced destruction.

`run()` returns after every accepted frame and in-flight submission is handled.
When using poll, continue driving after stop until stopped or a terminal
infrastructure error; cleanup may require several rounds, including idle rounds
while an admitted publisher is still completing.
Clock/backend failures close admission, retain the first infrastructure error,
cooperatively clear started frames and return that error only after draining.
While cleanup remains, poll still returns ready or idle; after draining it
returns the retained error, including on later polls. These are not business
error callbacks. Synchronization corruption, foreign-owner endpoint access and
invalid lifetime operations are contract violations rather than recoverable task results.

Before destruction, synchronize the run thread and all external post/stop/close
callers, and destroy every Channel endpoint. Scheduler destruction can occur on
another thread after this synchronization. Destroying a running Scheduler or one
with accepted frames, in-flight publishers or bound endpoints aborts. Merely
calling stop does not authorize destruction before driving has drained. A bound
idle scheduler with no accepted tasks, publishers or endpoints may be destroyed
without entering run.

## EE worker Runtime startup

For windowed execution, Application's existing `reemotion-ee` SDL thread
constructs its own Scheduler, posts a lazy startup Task, and calls
`run_until_complete()`. The startup body invokes the existing synchronous
`ExecutionTask::execute` callback. `ExecutionContext::scheduler` lends the same
owner scheduler to that callback and to additional Runtime tasks it posts.
Application remains responsible for driving it. The context, stop binding and
Scheduler stay alive until every accepted Runtime task has drained, including
tasks that outlive the initial callback. The product callback now posts
`execute_serial_package_task` to this Scheduler. Headless synchronous APIs drive
the same finite execution tasks on a local Scheduler.

The startup body installs the application-stop callback only after it begins,
so a window already closed before startup still allows the ordinary execution
callback to publish its cancelled result. Stop requests close scheduler
admission and cancel waiting Runtime tasks; the stop callback remains installed
through their cleanup. Its destructor synchronizes concurrent cancellation
before the worker-local Scheduler is destroyed.

Only after finite driving and local teardown does the worker publish completion
and wake SDL. Scheduler/post errors request application stop, cancel graphics
and are returned by Application after joining the worker. Execution/business
results retain their existing caller-owned storage. No extra worker, device
queue, guest-clock change or AOT ABI change is introduced.

The [independent time source and Runtime wait model](ee-clock.md#independent-clock-source-and-coroutine-waits)
uses this owner for EE funding and guest-idle waits. Positive funding durations
await sleep until the source deadline; no-ready-guest boundaries use sleep 0
before advancing device events. Parent execution tasks wait on two fixed
one-shot completion Channels, retaining resources until child frames have
returned even during cancellation. Unstarted child frames also publish
completion on destruction. Normal waiting does not poll those result slots.
Task frame allocation provides 64-byte alignment, tested across suspension.

## Monotonic sleep and cond wakeup

Linux uses `clock_gettime(CLOCK_MONOTONIC)` with checked 64-bit nanoseconds.
`pthread_condattr_setclock(CLOCK_MONOTONIC)` configures the thread cond to the
same absolute clock. Wall-clock adjustments do not alter deadlines. The source
must not move backwards; invalid/overflowing readings fail the scheduler.

`co_await scheduler.sleep(10ms)` computes its deadline at actual suspension, not
when constructing an awaiter. Positive sleeps suspend only the current coroutine.
The once-per-round bounded scan enqueues due timers by deadline, preserving
registration order for equal deadlines. Deadline expiry does not preempt another
coroutine. Sleep0 defers to the next round; yield retries in the current round. Negative duration
and unrepresentable deadlines return an explicit error. Yield and sleep return
`Result<void>` and report stopped waits
as operation cancelled. Nanosecond representation does not guarantee nanosecond
execution latency; OS scheduling and cooperative execution still apply.
Reading time when registering a positive sleep is required to start its deadline
at suspension; it does not perform another expiry scan during the round.

When run has no ready task, the owner waits on its cond until notification or the
nearest sleep deadline; with no deadline it waits indefinitely. Notifications
are retained in a generation protected by the same mutex. Sampling before
processing work and rechecking under that mutex covers notifications between
wait registration and sleeping. Spurious wakes recheck the predicate. No observed
generation may span a complete 64-bit counter rollover. There is no timer worker,
host busy loop or connection to guest virtual clocks.

## Channels

`SpscChannel<T, Capacity>` has one sender/receiver.
`MpscChannel<T, Capacity, Producers=8>` has a bounded number of senders and one
receiver. Capacity follows the existing rings: a power of two of at least 2,
with every slot usable. Messages are trivial values or handles with explicit
external ownership. Queued handles do not implicitly free represented resources.

Bind endpoints on the bound scheduler owner using `channel.sender(s)` and
`channel.receiver(s)`. Constructing the Scheduler or posting a lazy Task does not
bind an endpoint. Either driver establishes that ownership. Endpoint access,
movement and teardown remain owner-only, including between polls.
An endpoint may have one pending operation; it must outlive every borrowing wait.
Persistent endpoints may be released on that bound owner after run returns,
before another thread destroys the Scheduler.
A conflicting operation returns busy. Capacity/duplicate-binding errors are
explicit. Notification, registration and sleep use mutexes; Channels as a whole
are not claimed to be lock-free/wait-free.

`try_send(value)` and `try_receive(output)` return success, would_block, closed
or busy. Awaitable `send(value)` and `receive(output)` additionally return
cancelled. The send awaiter owns a copy; receive output must outlive the wait,
normally as a coroutine-local variable. Failed receives leave it unchanged.
Already committed operations retain their success when stop follows, including
receive output committed before resumption. Stop cannot retract accepted messages.

Cross-thread `close()` is idempotent, rejects later sends and wakes endpoints.
Receivers drain accepted messages before observing closed. In-flight publishing
is counted; an unpublished MPSC head is not end-of-stream. A final queue recheck
prevents losing publication between an earlier empty check and closed/zero
observation. A suspended full sender has no reservation and is rejected on close.
Close does not stop a Scheduler; stop does not automatically close a Channel.
Application protocols manage undelivered handles if they cancel a consumer.

## Validation and remaining work

The existing host application target tests lazy frames, auto reclamation,
failed-post ownership, total admission, owner binding, FIFO, concurrent posts,
run lifecycle and shutdown/publication races. Controlled private clocks cover
sleep registration time, deadline order, no early resume, zero/negative/overflow,
clock failures and backward time. Poll tests cover round FIFO, unlimited current
yield retries, next-round zero sleep and mid-round posts, owner binding,
poll-to-run handoff, one expiry scan, nonblocking publication holes, deferred
failure reporting and equivalent run/poll traces. Private wait access forces
post/stop into the registration-to-cond gap. Channel tests retain full SPSC/MPSC payload/order,
backpressure, duplicate waits, cancellation and close/drain/publication behavior.

Use the unique Debug `--jobs 8` runner and isolated `--tsan` route. Compile
scheduler and Channel/test instantiations with the RK3566 development sysroot
and Cortex-A55 target, labelling this as AArch64 compilation rather than board
execution. No measured scheduling-latency acceptance threshold is imposed.

The subsequent clock-source/idle integration passed the unique Debug Runtime
`--jobs 8` route (238 cases/177772 assertions) and full host execution with the
serial fixture (171 cases/143145 assertions). Isolated TSAN passed 171 host cases/
143116 assertions and three compiler cases/65 assertions without a reported
race, including synthetic retained-executor normal/stop transfers. Separate
tests prove funding wait interleaving after actual guest progress in auto and
interpreter, real timer-based guest-idle wakeup, zero blocking calls on a supplied
real-monotonic source, source cancel/monotonic validation and 64-byte frame storage.
Seven related translation units compiled for Cortex-A55; no board run or new
performance measurement. Evidence: ignored `build/analysis/clock-source-idle`.
The Release/profiling-OFF product rebuild and one automatic-engine serial
package smoke pass with the exact expected output; the cached SDL Hello
offscreen Vulkan regression also retains three complete images (1 case/13 assertions).

The preceding EE-startup integration passed the unique Debug runner
with `--jobs 8 --suite unit -k HostApplicationTests.test_window_lifecycle_and_input`:
169 host cases/143116 assertions, including four new startup cases and the
existing auto/interpreter serial-driver checks. Isolated `--tsan` passed 169 host
cases/143078 assertions and three compiler cases/65 assertions with no reported
race; assertion totals are route-specific, and TSAN omits fixture-driven guest
execution. Startup cases cover deferred tasks on the same execution owner,
context lifetime after the callback returns, application-stop cancellation,
pre-cancelled startup and scheduler failure returned after join. A separate
cached SDL Hello offscreen hardware-Vulkan regression passed one case/13
assertions, including three consecutive complete images. Application and both
changed test translation units compiled for Cortex-A55 with the RK3566 sysroot;
this is not board execution. Evidence: ignored `build/analysis/ee-runtime-startup`.
No new performance or visible Application-rendering measurement is claimed.

The `run_until_complete` increment passed the unique Debug runner
with `--jobs 8 --suite unit -k HostApplicationTests.test_window_lifecycle_and_input`:
165 host cases/143067 assertions. The isolated `--tsan` route passed 165 host
cases/143048 assertions and three compiler cases/65 assertions, with no reported
race; fixture-dependent guest checks account for the different assertion count.
The coroutine subset is 39 cases/1758 assertions, including nine new cases for
empty/reusable finite runs, current/next FIFO rounds, nested/concurrent posts,
timers, Channel completion, publication before task credit, MPSC holes,
owner/recursive/concurrent driving, stop and retained infrastructure errors.
Scheduler and the complete coroutine/Channel test translation unit compiled
for Cortex-A55 with the RK3566 sysroot, C++20, no exceptions and no RTTI. This
is compilation only, not board execution. Evidence is retained under ignored
`build/analysis/coroutine-completion`. No product integration or performance
measurement was performed in this increment.

The poll increment passed the unique Debug runner with `--jobs 8`
and `-k '*HostApplicationTests*'` (two runner checks;54 host cases, including 30
coroutine cases). The isolated `--tsan` route passed the same 54 host cases and
three compiler concurrency cases without a reported race. Scheduler and the
complete coroutine/Channel test translation unit compiled for AArch64 Cortex-A55
with the RK3566 development sysroot, C++20, no exceptions and no RTTI. This is
compile evidence only; no RK3566 board execution was performed.

The subsequent SDL-owner adoption passed the same Debug --jobs 8 runner's two
host checks (60 cases/39960 assertions). Both auto and interpreter executed the
real serial package through Application's existing EE worker with graphics
disabled. The isolated TSAN route passed 60 registered host cases/39950 assertions
and three compiler cases/65 assertions; its fixture-dependent serial-package
case returns before guest execution. Application, Transport and the GS task/test
instantiation also compiled for AArch64 Cortex-A55 with the RK3566 sysroot.
The existing SDL-native runner check passed SDK startup (two cases/28 assertions)
and the GS coroutine's offscreen hardware-Vulkan regression (one case/13
assertions, including three consecutive complete images against literal glyphs).
This does not establish visible swapchain/window rendering coverage.
These checks do not measure CPU utilization or establish RK3566 board execution.

Select, priorities, work stealing, device migration and guest causal ordering
remain later work. This foundation changes no guest ABI/container, EE fiber,
EeClock or GS guest ordering and performs no performance optimization. Host
adoption tests cover one GS batch per explicit poll, owner affinity, early
cancellation, backend failure and reply backpressure without effect replay.

## Versioned notification and game pause

`Notification` supports one owner-local waiter with cross-thread `notify()` and
`sequence()`. Its wait and timed wait share the fixed wait table; timers remain
checked once per round, while notification can interrupt a timed wait. Teardown
synchronizes the notifier and waiter binding. See [game pause](runtime-pausing.md)
for the predicate/sequence handshake, effective clock projection and lifecycle.
The Scheduler itself continues running during game pause.
