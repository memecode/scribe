# Multiple Instances of Scribe

In general there should be one long running Scribe process per install. New instances may be started by the OS to pass new arguments like new email etc. These new instances should pass their options to the running instance via IPC, and then exit. I think the existing system was trying to be backwards compatible with older versions. This is no longer a real issue and it will be assumed that all instances are "modern" versions of Scribe with the same IPC format/system.

However just to complicate things, it's possible to have 2 (or more) separate installs of Scribe on the same machine... running at the same time. For instance 2 separate folders, with a portable install of Scribe.

The existing IPC is overly complicated and probably doesn't work very well across different operating systems. This design doc is a way forward to a potentially simpler system.

## Previous Design

`ScribeWnd::LoadOptions` locates an options file, then calls `ScribeIpc::OnLoad`.
If no options file is available, the IPC check is skipped. Otherwise the new
instance either continues startup or forwards its arguments and exits.

On Windows, macOS and Linux, `ScribeIpc` uses a shared-memory table named
`Scribe`, with up to eight instance records. Each record contains a PID, options
path, argument buffer and flags. A new process searches for a live Scribe
instance with the same options path (compared case-insensitively); a legacy MUL
record changes this matching behavior. Arguments are written into the target
record. The running instance polls it approximately once per second, rebuilds
the command line, handles the request and shows its window. Arguments longer
than 255 bytes use a chunk-and-acknowledgment handshake in the same buffer.
Windows uses a named file mapping; Linux and macOS use System V shared memory.

On Haiku, Scribe instead uses a worker thread and a TCP socket on a fixed port.
It sends the PID and arguments to the listening instance and receives a
processed/ignored response. This implementation does not match instances by
options path.

The shared-memory implementation has a single argument slot per instance, no
queue or explicit locking for concurrent senders, and a long-message timeout
that can still be reported as a successful send. The socket implementation
acknowledges a request before the UI callback processes it. These mechanisms do
not reliably confirm that a request was actually handled.

## IPC options by platform

The table compares native facilities, not compatibility layers such as Cygwin
or WSL. "Native" does not mean identical APIs or identical behavior on all
platforms. Availability also depends on the minimum OS version and sandbox.

| Mechanism | Linux | Windows | macOS | Haiku | Notes for Scribe |
|---|---|---|---|---|---|
| Unix-domain stream sockets (`AF_UNIX`) | Native | Windows 10 1803+ via Winsock | Native | Native; test supported releases | Local, bidirectional connections; pathname cleanup and access control need care. Windows uses Winsock and only the common stream subset should be assumed. |
| POSIX named pipes (FIFOs) | Native | No native POSIX FIFO | Native | Verify `mkfifo` on supported releases | Byte stream, typically one-way; multiple writers and replies require extra design. A FIFO pathname can remain after a crash. |
| Windows named pipes | No | Native | No | No | Different API and semantics from POSIX FIFOs; bidirectional server/client IPC. Restrict remote clients and configure the pipe ACL. |
| Loopback TCP | Native | Native | Native | Native | One familiar protocol, but subject to firewall/security software and port lifecycle issues. |
| File mailbox | Native | Native | Native | Native | Portable building blocks, but needs polling or OS-specific notifications, permissions, cleanup and tested filesystem semantics. |
| Shared memory | POSIX and System V | File mappings | POSIX and System V | POSIX and native areas; verify versions | Efficient, but a queue, synchronization and crash recovery must be designed separately. Current Scribe already uses shared memory on three platforms. |
| POSIX message queues (`mq_*`) | Native | No native API | Not provided on macOS 14 | Verify | Kernel message queue, but not a common solution across these systems. |
| System V message queues | Native | No native API | Available | Verify | Different platform support and persistent-object cleanup; not a single portable API here. |
| Anonymous pipes / `socketpair` | Native | Anonymous pipes; not Winsock `socketpair` | Native | Verify specific API | Normally require inherited or transferred handles, so poor discovery for separately launched instances. |
| D-Bus | Common, external service | Port/dependency | Port/dependency | Port/dependency | Useful desktop bus, but not uniformly available or native across Scribe's targets. |
| OS application messaging | Desktop-specific | Window messages, COM | Apple events, XPC/Mach | BMessage/BMessenger, ports | Can work well locally, but requires distinct implementations and lifecycle/security handling. |
| File locks, mutexes and semaphores | Native | Native, different APIs | Native | Native, verify lock semantics | Synchronization/election, not a way to carry an argument list by themselves. |
| Signals / events | POSIX signals | Windows events, different API | POSIX signals | Signals and native primitives | Useful as wakeups, but not a complete request/reply transport. |

Other options include UDP, clipboard/drag-and-drop and higher-level RPC
frameworks such as gRPC. The latter still need an underlying transport and
dependency; these alternatives do not obviously improve this particular
single-instance handoff.

`AF_UNIX` is the proposed transport: it
does not use TCP ports or TCP `TIME_WAIT`, but it is still a socket and security
software or sandbox policy may affect it. A filesystem socket name may survive a
crash; a primary should only remove a stale name after winning the profile lock,
never based solely on a failed connection. Short socket-path limits, Windows
ACLs, and platform-specific socket errors need testing. Availability on Haiku
does not by itself establish the minimum release or all required semantics.

Relevant references: [Linux unix(7)](https://man7.org/linux/man-pages/man7/unix.7.html),
[Microsoft AF_UNIX](https://devblogs.microsoft.com/commandline/af_unix-comes-to-windows/),
[Haiku beta6 release notes](https://www.haiku-os.org/get-haiku/r1beta6/release-notes/),
[Haiku ports](https://api.haiku.nz/kits/kernel/ports.html), and
[Gnulib `mq_open` portability](https://www.gnu.org/software/gnulib/manual/html_node/mq_005fopen.html).

## New Design

### Overview

Use the same protocol and startup sequence on all four platforms: a
per-options-file lock elects the primary process, and a Unix-domain stream
socket delivers requests to it. This requires no TCP port. Platform adapters
must handle native socket APIs, filesystem locking, path resolution and access
control. This replaces both the shared-memory instance table and the Haiku
fixed-port listener; it does not retain the legacy MUL protocol.

This section describes the target design, not a completed migration. Linux,
macOS and Haiku select the Unix-domain transport; only Linux has been built and
exercised so far. Windows still uses the shared-memory transport. First-run
and recovery races, network filesystem lock behavior, migration, and portable
profiles under group-writable directories still need further work and testing.
The current POSIX lock safety checks reject group-writable ancestor directories.

The options file identifies an installation, not the executable path: two
executables using the same options file share an instance; different options
files have independent instances.

### Identity and election

1. Resolve the intended options file before opening mail stores or starting
   normal application services. Discovery should be read-only: the current
   backup recovery and migration steps can write files and must happen only
   after election. For a first run, choose the install mode and intended options
   path before election, even if the file does not exist yet.
2. Resolve the absolute, canonical parent directory and filename using native
   filesystem rules. Resolve symlinks and platform aliases without blindly
   lowercasing paths on case-sensitive filesystems. Use a stable pathname, not
   the options file's inode: saving options may replace the file. Fail visibly
   if the identity cannot be resolved rather than guessing. Hard links to the
   same options file are not supported as equivalent identities.
3. Use a stable sidecar lock file beside the resolved options file. Acquire an
   exclusive, non-blocking OS lock and keep its handle open for the entire
   primary lifetime. Use a Windows file lock and an appropriate advisory file
   lock on Linux, macOS and Haiku; verify the latter's semantics on Haiku.
   Never remove or replace the lock file: doing so could create two separately
   locked files. An inaccessible or unsupported lock is an error, not permission
   to start a second primary.
4. The lock winner is the primary. While holding the lock, it securely removes
   any stale socket pathname, binds and listens. It starts accepting requests
   before loading the UI and queues them until startup is ready. The initial
   launch's own arguments are processed once at startup.
5. A lock loser connects and waits for an acknowledgment. It retries briefly if
   the winner is still starting, and may attempt election again before sending
   a request, but only if it can acquire the lock. A failed connection alone is
   never authority to remove the socket or start a second primary.

The lock is authoritative; a socket pathname left after a crash is not. Leave
the stable lock file in place permanently. The lock requires a writable options
directory and filesystem locking semantics that work between competing
processes. Unsupported shared or network filesystems must fail explicitly, not
silently permit multiple writers. Socket paths have short platform-dependent
limits; use a securely created short runtime directory and a collision-resistant
profile identifier rather than assuming the options path fits. The POSIX
prototype names the socket using the stable lock file's device and file ID;
the profile identity itself remains the canonical options pathname. The lock
file must not be deleted or replaced.

### Requests and responses

Each request has a protocol version, the original working directory and an
array of length-prefixed UTF-8 argument
strings, excluding the executable name. Preserve each argument exactly,
including empty strings, spaces, quotes, Unicode and long values; do not
reconstruct and reparse a shell command line. The working directory lets the
primary resolve relative paths as the sender would. An empty array means activate
the existing window. The trial codec limits each complete frame to 1 MiB and
1,024 arguments, and rejects embedded NULs and an empty working directory.

Each sender uses its own connection. The primary validates the version and
lengths, then enqueues the request for the UI thread. It acknowledges only
after accepting the request into its queue. Success means *accepted*, not that
a compose window opened or mail was sent. Rejections include an explicit reason.
Bound message size, pending requests and wait times, handle partial socket I/O,
and report connection or validation failures.

Once a request has been sent, a timeout or disconnect before a response has an
unknown outcome: the primary may already have accepted it.
Report this ambiguity; do not automatically resend or launch another primary.
A primary crash after acknowledgment can also lose a queued request. Durable or
exactly-once delivery is outside this design.

### Access and integration

Protect the socket's runtime directory with owner-only permissions on POSIX
and an appropriate user ACL on Windows; fail if the required protection cannot
be established. Secure creation must not follow attacker-controlled links. This
is not a security boundary against other processes running as the same user. A
second OS user without access to the sidecars must receive an explicit error
rather than open the same profile concurrently.

Dispatch queued requests on the UI thread after startup, without permanently
replacing global application arguments or repeating startup-only actions. Stop
accepting requests before releasing the lock on shutdown.

### Verification

Test simultaneous starts for one options file, separate portable installs,
first run and startup-time requests. Exercise empty arguments, quoting,
Unicode, relative paths and long messages, plus multiple concurrent senders.
Test a primary crash, stale socket, startup timeout, malformed requests,
permission failures, full queue and lost acknowledgments. Run these tests on
Windows, macOS, Linux and Haiku, including each platform's lock, socket cleanup
and access-control behavior.