# Threading issues

1. **In progress: Script downloads** - Fixed callback argument ownership and
   worker cleanup when the callback is missing or cannot be queued. Isolated
   ownership and lifetime tests passed. Still needed: coordinate outstanding
   downloads with application shutdown and run an integration test.
2. **In progress: Remote calendar and GPG workers** - Workers now stop before
   derived state is destroyed, and calendar notifications use non-reused source
   IDs instead of raw pointers. An isolated dispatch regression passed; the
   added application test still needs an integration run. GPG jobs cancelled
   while queued can still leak:
   the shared event-thread queue discards messages without owning their payloads.
   LGI event-sink handles can be reused, so a delayed calendar notification
   cannot safely resolve one without generation tracking or non-reused IDs.
3. **In progress: Bayesian filter** - Shutdown state and result-queue access
   are synchronized; the worker exits cooperatively before its resources are
   destroyed. An isolated concurrent regression passed. Spell-check responses
   still access shared state across threads without synchronization and need a
   separate fix. Integration testing remains.
4. **Open: Capability installer** - Synchronize shutdown and release progress
   references held by queued jobs.
5. **Open: Contact image loader** - Cancel downloads before waiting for the
   worker during close or replacement.