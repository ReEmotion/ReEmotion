# Game pause and resume

`runtime::ExecutionControl` supplies one resumable, cooperative execution
control for a Runtime session. `SerialOptions::control` optionally borrows it;
keep it alive through task completion and synchronize external callers before
teardown. A control binds once. State queries do not grant permission to read
or mutate guest state on another thread.

```cpp
runtime::ExecutionControl control;
options.control = &control;
// Run the package on its execution owner.
control.set_paused(true);   // Cross-thread request; not acknowledgement.
if (control.paused()) {
    // The execution owners have acknowledged the freeze.
}
control.set_paused(false);
```

A single atomic word controls pause/run and retains the private acknowledgement
and one-session lifecycle bits. There is no public transition-state machine or
control mutex. `set_paused(true/false)` selects the desired mode;
`pause_requested()` reads that mode and `paused()` confirms that the owners have
actually parked. Repeated requests are idempotent and the newest request wins.
A request before guest entry is supported. Stop overrides pause and wakes normal
retained-frame cleanup; subsequent requests are ignored. An external SIF peer
cannot be frozen by this session, so that unsupported binding is rejected.
The owned IOP path is supported. Package rejection before an execution session
is admitted does not bind the control.

## Safe boundary and ownership

EE settles the current committed prefix at an existing clock checkpoint and
retains its call while yielding to Runtime. Both ordinary synchronization and
certified INTC/IPU observations visit the checkpoint. Funding waits and guest
idle handoffs also inspect the control. There are no new instruction-level
checks, signal preemption or AOT/package changes.

Once EE is parked, VIF1/VU1 pauses at its existing at-most 256-pair boundary,
without halting/resetting the microprogram, discarding queues or finishing an
infinite loop. Stop remains actionable while parked. An EE synchronous device
operation reaches its existing handoff before Runtime requests the worker
pause, avoiding a worker parked behind an EE request that still needs it.

Runtime drains only accepted GS Transport replies while SDL continues pumping
accepted commands. The dedicated drain capability compares actual submission
and acknowledgement sequences; unlike the idle proof, it does not require IRQ
levels to be clear. The temporary reply notification is unregistered with an
in-flight callback synchronization before its borrowed target is released.
Only after VU1 acknowledgement and this GS fence does Runtime acknowledge
`paused()`.
No new field, DMA, device event or guest interrupt is executed while confirmed
paused. Pending transport publications and IRQ levels are preserved for resume.
GPU work already submitted may finish normally; there is no global GPU idle.
Future debug readback must retain the existing renderer synchronization.

This is a cooperative pause, with latency determined by existing checkpoints
and finite device operations. A provider that never reaches such a boundary
cannot be forcibly paused. Pausing does not expose a cross-thread guest-memory
inspection or editing interface.

## Effective clock and wakeups

The raw `ClockSource` remains monotonic and unmodified. Runtime's
`ExecutionClock` projects effective host time as raw time minus accumulated
pause duration, holding that value constant during pause and acknowledgement.
EeClock uses this projection for both refill and pacing. Accepted guest cost,
future device deadlines, remaining execution credit and refill fractional
remainders are not reset. Resume cannot issue catch-up credit for the pause.
Time errors still terminate rather than replaying effects.

`support::coroutine::Notification` is a coalesced versioned wakeup with one
waiter, not a message queue. Read `sequence()` before testing the condition,
then `co_await wait(scheduler, observed)` or
`wait_for(scheduler, observed, duration)`. A signal before registration is
retained by its changed sequence. Timed waits return `WakeReason::notified`
or `timeout`; cancellation returns a Result error. A signal interrupts a timer
without pretending its deadline elapsed. Timeout checks still occur once per
round. Negative durations and overflowing deadlines fail explicitly.

Registration, wake checking and frame destruction remain owner-local. Only
notify/sequence are cross-thread. Producer notification and waiter detach are
synchronized so a late notifier cannot call a destroyed scheduler. The fixed
Scheduler wait table and existing monotonic cond supply idle sleeping; no
polling loop, extra queue or timer thread is introduced. Other Runtime tasks
and host timers continue during a game pause.

## Window, audio and input

Application exposes `execution_control()`, pause requests and state queries;
`bind_execution_control()` may select a borrowed control before `run()`.
The windowed package driver supplies the same control to Runtime. The Pause
key toggles it, ignores repeat keydown, and never enters the guest pad mapping.
Focus loss does not pause. The title shows `[Paused]` while pause is requested or acknowledged; it is a
UI indication, while `paused()` is the confirmation for subsequent debug tools. SDL and its GS coroutine remain active for accepted work and
future ImGui integration; ImGui itself is not implemented here.

SPU2 freezes with EE/IOP. AudioBuffer pause synchronizes any finite in-flight
consumer copy, then returns silence without consuming either queued blocks or
the current partial block. SDL pauses/unpauses its audio device on the main
owner. Resume preserves sample order. Samples already delivered to the host
sound server cannot be retracted, so an acoustically instantaneous boundary is
not claimed.

Input events continue to be processed, but requested or acknowledged pause does not accumulate
guest press edges. Pause transitions clear press counts and advance the existing
input-reset generation; resume publishes current physical state rather than
replaying paused menu actions. Single-step, debugger snapshots, save states,
automatic focus pause and ImGui are subsequent work.

## Validation

Existing coroutine/host, clock/Runtime, VIF1 and GS Transport targets cover
versioned wakeups before registration and around cond sleep, interruptible
expiration and cancellation, invalid deadlines, source projection, admission
and request coalescing, level-IRQ drain, frozen VU loops, partial audio blocks,
and native/interpreter pause/resume and stop cleanup. Fake host time advances
during pause to test absence of catch-up credit without a wall-latency gate.
The ordinary Debug runner, isolated TSAN and Cortex-A55 compilation are separate
evidence from visible Release/profiling-OFF retail tests. Cross-compilation is
not RK3566 board execution. This feature is not a performance optimization.

The selected Debug entry runs pass 242Runtime cases/177358 assertions and 188 host
cases/144868 assertions. Final owner/clock regression checks pass 4 cases/89 assertions;
that selection includes the later early-success backend validation test. The
final host fixture run passes 188 cases/144885 assertions. Final isolated TSAN
passes 188 host cases/144826 assertions and 3 compiler cases/65 assertions without a
race report. Nine changed source/test units compile for Cortex-A55.

Release/profiling-OFF runs the original retail O3 package using hardware RADV
pixel-interlock. In the selected 10s/599-frame movie recording,143 and 24 complete
images in two interior pause windows each have one unique hash;84 running and 66
resumed images have 65 and 56 unique hashes. A separate 600-frame title recording
also freezes in both windows and resumes animation. These are fixed-window X11
observations, not a general rendering or compatibility claim. Isolated Pulse
monitor audio is recorded, but its corked gaps are not a guest PCM clock or an
unchanged-trajectory audio golden. Literal queue/partial-block tests establish
sample preservation. Exact inputs, hashes, tool recipes and limits remain in
ignored `build/analysis/game-pause`. No whole-game performance claim is made.
