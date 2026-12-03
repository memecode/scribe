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
3. **Open: Bayesian filter** - Synchronize shutdown state and result-queue
   access.
4. **Open: Capability installer** - Synchronize shutdown and release progress
   references held by queued jobs.
5. **Open: Contact image loader** - Cancel downloads before waiting for the
   worker during close or replacement.