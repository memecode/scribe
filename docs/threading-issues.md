# Threading issues

1. **In progress: Script downloads** - Fixed callback argument ownership and
   worker cleanup when the callback is missing or cannot be queued. Isolated
   ownership and lifetime tests passed. Still needed: coordinate outstanding
   downloads with application shutdown and run an integration test.
2. **Open: Remote calendar and GPG workers** - Stop workers before destroying
   derived state; review queued calendar notifications that hold a raw source
   pointer.
3. **Open: Bayesian filter** - Synchronize shutdown state and result-queue
   access.
4. **Open: Capability installer** - Synchronize shutdown and release progress
   references held by queued jobs.
5. **Open: Contact image loader** - Cancel downloads before waiting for the
   worker during close or replacement.