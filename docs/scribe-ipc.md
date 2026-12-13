# Single Instance and IPC

One long-running Scribe process per install (per options file). A new instance
hands its arguments to the running instance via IPC and exits. Separate
installs are independent profiles. All instances are modern and speak this one
format; nothing legacy is retained (shared-memory table, MUL records, the
long-argument handshake, `ScribeIpcArgs`, the fixed-port listener).

## Identity

The options file path is the profile identity, not the inode (saving options
replaces the file). Resolve symlinks and platform aliases with native rules and
do not lowercase on case-sensitive filesystems. Resolve the path read-only
before election; nothing writes files until the primary is elected. Hard links
are not the same identity. The same options file means the same instance.

## Election

A sidecar lock file beside the resolved options file elects the primary:
open with create, take a non-blocking exclusive advisory lock, and keep it for
the primary's lifetime. This needs one small LGI addition, `LFile::Lock()`
(LockFileEx on Windows, `fcntl` elsewhere, verify `flock` on Haiku).

- Lock winner is primary: it removes any stale socket name, binds, and listens.
- Lock loser connects to the primary; it retries briefly while the primary is
  starting, and may re-attempt election only if it can actually acquire the lock.
- The lock file is never removed or replaced. A failed connect or failed lock
  is never authority to delete a socket or start a second primary. Unsupported
  locking is an error, not permission to run a second instance.

Socket name: a short hash of the lock file's device and file ID, inside a
securely created per-user runtime directory with owner-only permissions (0700,
or SDDL at create on Windows). Only ownership is checked; auditing inherited
ACLs or every ancestor component is not required — the runtime directory is in
the user's own private space.

## Transport

Use `LSocket`, not raw sockets. Add path mode to `LSocket` (`OpenPath()` /
`ListenPath()` over `AF_UNIX`); that is the only LGI change needed for the
transport, and it covers all four targets (Windows 10 1803+). If the project
wants zero LGI changes, the fallback is loopback TCP through unmodified
`LSocket` with an ephemeral port recorded in the sidecar — pick one, do not
implement both.

Primary side: one non-blocking `LSocket`, polled from the existing UI pulse
loop via `IsReadable()`/`LSelect`. No worker thread, no mutex, no std::deque —
accepted requests go into an `LArray<Request>` (bounded, e.g. 64) and are
dispatched on the UI thread after startup. The initial launch's own arguments
are processed once at startup. Shutdown stops accepting before releasing the
lock.

Sender side: connect, send, wait for one acknowledgment byte.

## Wire format

No binary codec. Frame as simple text with NUL-terminated strings, which
`LString` can never contain, so termination is unambiguous:

    'S' + version byte
    working directory, NUL
    arg count (one byte, capped at 1,024)
    each argument, NUL

Total request capped at 1 MiB. Arguments are delivered as an array, never
rebuilt into a shell command line; empty strings, quotes, Unicode and spaces
pass through `LStringPipe`/`LStream` as-is. An empty argument list means
"activate the window". The working directory lets the primary resolve relative
paths as the sender would.

Response: one byte. `A` accepted into the queue, `B` queue full, `I` malformed.
Acknowledgment means accepted, not acted on. A timeout or disconnect after the
send has an unknown outcome; report it and do not resend. Exactly-once delivery
is out of scope.

## Access

Cross-user protection comes from the private sidecar and runtime directory alone:
another OS user cannot read them, so connections from them fail naturally. This
is not a security boundary against the same user.

## What this removes

From `ScribeIpc.cpp` (currently ~2,200 lines, most of it hand-rolled):

- `ProfileLock` (~190 lines) → `LFile::Lock()` in LGI (~30 lines total).
- `SecureWindowsDirectory` (~115 lines of SDDL/SID/ACE walking) → owner check only.
- `PrivateParentPath` full ancestor audit → removed.
- `LocalUnixServer` raw socket/poll layer (~430 lines) → `LSocket` path mode.
- `std::thread`/`std::mutex`/`std::deque`/`std::map`/`chrono` → existing
  `LSelect`/`LThreadEvent`, `LArray`, `LStringPipe`, `LError` throughout.
- The `AppendUInt32`/`ReadUInt32` binary codec (~115 lines) → NUL framing.
- Shared-memory `ScribeIpcInstance` and `SocketIpc` legacy paths, `MulPassword`
  from `ScribeIpc::OnLoad`, and `ScribeIpcArgs.h`.

Expected result: about 400–500 lines in Scribe plus two small LGI additions,
one code path on all platforms.

## Testing

Simultaneous start on one options file; two separate installs; first run;
request during startup; empty argument list; quoting, Unicode, long values;
multiple senders; primary crash and stale socket; queue full; malformed
request; lost acknowledgment. Run on Windows, macOS, Linux and Haiku, covering
lock, socket cleanup and permission failure per platform.
