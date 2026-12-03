# Fatal-signal diagnostics

Every successful `support::LoggerManager::create()` prepares
`logs/reemotion-<session>/<tool>.log` and a separate `crash.txt`. `--log-dir`
selects their parent directory. Crash reporting remains enabled with normal
logging set to `off`; normal completion leaves only the short preparation
preamble. Reports share existing session retention and permissions (0600).

`support::CrashDiagnostics` in `support/crash.hpp` is independently usable
without spdlog. One process owner installs handlers for SIGSEGV, SIGBUS, SIGILL,
SIGFPE, SIGABRT, SIGTRAP, SIGSYS, SIGQUIT, SIGXCPU and SIGXFSZ. Creation checks and opens a new regular file
before installing any handler; duplicate owners, existing files, symlinks and
initialization errors return `Result` errors. No core limit, dumpability,
`core_pattern`, guest ABI, AOT package or clock policy changes are made.

## Recorded state

The bounded, versioned text report contains:

- Original signal/siginfo, fault address where applicable, PID/TID and monotonic
  timestamp, plus the interrupted signal mask.
- x86_64 general registers and base floating-point/XMM state, or AArch64
  X0–X30, SP/PC/PSTATE/fault address and the signal-frame extension area.
- Interrupted PC/SP/FP, up to 64 frame-chain PCs,4 KiB of stack and 128 bytes
  starting at PC. Frame pointers, optimized tail calls and guest fibers can
  limit the chain; it is explicitly best effort, not a DWARF unwinder.
- Up to eight explicitly borrowed memory regions, each limited to 4 KiB. Runtime
  registers the EE Machine, COP0 and last-published EE context; dispatch updates
  the borrowed context address. Native register values may not yet have been
  spilled into that context. No extra guest execution checkpoint is inserted.
- Thread name/status, process status/limits, and up to 256 KiB of current mappings.
  The preamble records the executable path and startup kernel core pattern.

Records use hexadecimal values and raw bytes. Keep the matching unstripped host
executable, native package, logs and core for offline GDB/LLVM symbolization.
ASLR mappings and raw return PCs are retained; signal-time demangling, `dladdr`,
`backtrace` and external symbolizer execution are deliberately absent.

## Signal safety and ownership

The fatal path uses fixed automatic buffers, manual integer formatting,
compile-time lock-free atomics and Linux syscalls for I/O, safe memory copies,
time and signal re-delivery. Its only POSIX signal setup/termination helpers
are async-signal-safe `sigemptyset`, `sigaction` and `_exit`. It does not call
the allocator, spdlog/fmt, filesystem APIs, mutexes, condition variables or an
unwinder. `process_vm_readv` copies suspect memory through the kernel rather
than dereferencing it; short reads, EFAULT and sandbox denial produce an
unreadable marker. Output failures stop writes without attempting normal logs
or flushing their asynchronous queue. Reports are bounded below 512 KiB by the
fixed section limits, with capped interrupted-write retries.

The report descriptor is prepared with O_EXCL/O_NOFOLLOW/O_CLOEXEC and
O_NONBLOCK. Regular-file writes can still block in the kernel on a failed or
slow filesystem; this is best-effort crash evidence, not a guaranteed crash
watchdog or power-loss durability mechanism. Concurrent fatal signals do not
wait on a reporting lock: a second fatal signal takes the default termination
path and may truncate the first report.
On the fatal path, SIGXFSZ is ignored while reporting a different original
signal, so an exhausted output-file size limit does not replace that crash.

`initialize_crash_thread()` prepares a128KiB alternate signal stack with guard
pages, or borrows an existing enabled alternate stack. It is idempotent and
called during normal startup on the logger's creating thread and the known
EE/VU1 worker threads; the old multimedia comparison worker also registers.
Owned stacks are restored/unmapped at thread exit. Library callers creating
additional execution threads should call it before work. Third-party SDL,
audio, Vulkan and logger-internal threads still receive the process handler,
but are not claimed to have our alternate stack or full stack-overflow coverage.

Install before Runtime's EE code-page guard and destroy after devices, guards
and worker threads have drained. The code-page SIGSEGV handler uses SA_ONSTACK,
handles expected dirty-page writes with a direct mprotect syscall, and chains
unrelated faults to the crash reporter. Handler installation/restoration is
ordinary-thread work. `CrashMemory` uses eight fixed owner-local slots, so
coroutine tasks may finish in a different order from registration. Additional
regions beyond that bound are omitted. Borrowed storage must remain stable
until unregistration; construct/update/destroy on one owner without migration.
This is not a concurrent object registry or stop-the-world snapshot.

After reporting, restore SIG_DFL and queue the original signal/siginfo to the
same TID using `rt_tgsigqueueinfo`, with `tgkill` fallback. Delivery after
sigreturn retains the interrupted register context for the kernel's native
core action. A signal-delivery/setup failure uses `_exit` as the last resort.
The implementation does not consume a crash and continue execution. Native
core generation and completeness remain dependent on system/container policy
and available disk space. Debuggers and sanitizers may intercept signals first;
the report does not replace their diagnostics.

## Verification

The existing host test executable contains isolated child crashes covering all
ten signals, a real protected-memory fault, a worker fault and actual stack
exhaustion. Tests check the terminating signal, alternate-stack address,
registers, literal borrowed bytes, unreadable memory, removed regions and the
report terminator/size bound. Normal tests cover duplicate ownership, restoring
signal dispositions, non-LIFO region removal, file/symlink rejection,
logging-off integration, repeated
thread initialization and borrowing an existing stack. Existing Runtime tests
also prove an expected code-page fault returns normally while an unrelated
SIGSEGV chains to a complete report. Expected crash children disable native
core files to avoid accumulating large artifacts.
An exhausted file-size-limit test checks that report failure still terminates
with the original signal.

Use the existing Debug `--jobs 8` host/Runtime routes. AArch64 compilation is
separate from RK3566 board execution; x86_64 crash tests do not establish ARM
signal-frame or board runtime behavior. No performance optimization, retail
benchmark or multi-thread stack unwinding is part of this change.

The reference index
links Chromium and Linux's signal-safety/kernel-copy contracts. This is an
independent implementation, not a vendored Chromium unwinder.
