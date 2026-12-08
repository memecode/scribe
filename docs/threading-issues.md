# Threading issues

1. **In progress: Script downloads** - Fixed callback argument ownership and
   worker cleanup when the callback is missing or cannot be queued, and
   coordinated outstanding downloads with shutdown via a lifetime token and
   the reap pass in OnPulseSecond (tracked downloads are cancelled before
   joining the worker). `ScriptDownloadTest` now covers callback execution,
   tracked-download reap, and shutdown suppression; it passes in the app
   integration run (`scribe --portable --unittest` plus the JSON socket
   trigger). Note: `GetUri` callback user data requires the optional third
   argument, and the test must hold only a weak reference to the lifetime or
   shutdown suppression is defeated. Remaining:
   - `LibraryTest` fails because `test/Images` fixtures are absent, so the
     suite cannot be run green; add the fixtures or skip when they are missing.
   - Only the failure path is exercised (`cb_fail`); the success path with
     delivered `Data` is not covered.
   - The app's own `OnPulseSecond` reap pass is not exercised - the test calls
     `ReapScriptDownloads()` directly.
   - `--unittest` needs an external JSON client on port 3154, and
     `unittests/Main.cpp` is Windows-only (`conio.h`), so the run is not
     reproducible in CI without an auto-trigger or a cross-platform client.
 2. **Completed: Remote calendar and GPG workers** - Workers now stop before
    derived state is destroyed, and calendar notifications use non-reused
    source IDs instead of raw pointers; stale notifications for deleted
    sources are dropped. GPG jobs are now owned by a mutexed job queue, so
    jobs cancelled while queued are freed instead of leaking. LGI event-sink
    handles are generation-tracked so delayed notifications resolved by handle
    cannot cross a reused handle; image-resize jobs and GPG job responses post
    to the recorded generation, and the regression covers stale and current
    generation through `AddSinkAt()`. The app integration run passed
    `RemoteCalendarDispatchTest` and `ThreadingRegressionTest`; the overall
    suite is still reported red only because issue 1 `LibraryTest` fixtures are
    missing.
3. **In progress: Bayesian filter** - Shutdown state and result-queue access
   are synchronized; the worker exits cooperatively before its resources are
   destroyed. Spell-check responses are matched to the active request by ID
   under the lock. Isolated concurrent regression passed. Concern: the
   destructor now waits for worker exit with no bail-out, so a worker
   blocked between state checks can hang shutdown; consider a timeout plus
   trace fallback. Integration testing remains.
4. **Open: Capability installer** - Synchronize shutdown and release progress
   references held by queued jobs.
5. **Open: Contact image loader** - Cancel downloads before waiting for the
   worker during close or replacement.

Review concerns from recent fixes (not blocking, worth follow-up):

- Remote calendar event ID exhaustion now asserts instead of aborting.
  `LAssert` is debug-only, so release builds fall through with ID 0, but it
  is realistically unreachable; left as-is.
- Image resize post failure is now checked in `AddResizeImage`; the job is
  freed and false returned when the post fails. Remaining nits: the `!j`
  check after plain `new` is dead, and the `//else: free the job` comment in
  `Resize()` has no code, though the caller's auto-pointer covers the event
  path.
- The no-matching-attachment `LAssert` is debug-only; the runtime race
  (attachment removed during resize) can still trip it in debug runs.
- Docs need integration runs to confirm before items 1-3 can be closed.
