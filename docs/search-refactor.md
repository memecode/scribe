# Search in Scribe

## Status and motivation

This is a proposed design, not an implemented API. Its first goal is a
responsive Find window; faster repeated searches and indexing are later
optimizations.

The current [Find window](../src/ScribeFinder.cpp) walks `ScribeFolder::Items`
and matches `Thing`, `Mail` and `Contact` objects on the UI thread. It prepares
message IDs synchronously before starting, then searches in 250 ms slices. A
slice is not an upper bound: a single getter can take arbitrarily longer. In a
reported hang, `Mail::GetBody()` called `ImapMail::ReadMime()`, which decoded a
whole IMAP message, including MIME attachments, on the UI thread.

[Store3](../../../lgi/trunk/include/lgi/common/Store3.h) currently exposes
synchronous property getters and explicitly non-thread-safe iterators.
`LDataI` has a UI-side `UserData` relationship and can be freed after a delete
event. A `GetStream()` return value is not necessarily a detached stream:
Mail3's stream can use the live store's SQLite connection. Moving the existing
loop or its pointers to a worker is therefore not safe.

## Goals and non-goals

- Search a folder, optionally including descendants, across the supported
  item types and fields without blocking the UI on loading or matching.
- Preserve Find's useful behavior, including progressive results, opening and
  dragging items, cancellation, and partial/offline reporting.
- Keep each backend responsible for safe access to its data. No worker may
  access UI-owned `Thing`, `ScribeFolder`, `LDataI`, iterator or widget
  pointers, or a store-owned stream, unless that backend defines and
  implements a separate thread-safe ownership contract.
- Make errors, unsupported fields and unavailable content visible. A search
  with incomplete coverage must not be presented as complete with zero
  matches.
- Do not require an FTS index or the proposed IMAP/Mail3 storage merge for
  correctness or for the first implementation.

Search is read-only. In particular it must not create message IDs, mark
messages read, or alter messages merely to search them. Search should not
decode binary attachments to match body text.

## Store3 API

The first interface draft is in
[Store3.h](../../../lgi/trunk/include/lgi/common/Store3.h). It adds search
operations to `LDataStoreI` and a search event to `LDataEventsI`:

```text
StartSearch(SearchId id, LDataFolderI* root, SearchRequest request) -> Store3Status
CancelSearch(SearchId id) -> Store3Status
OnSearchEvent(SearchEvent event)
```

The condition tree is forward-declared for now; its value types and XML
adapter remain future work. The default methods return `Store3NotImpl`, and
no backend implements search yet. Adding virtual methods and changing `Post`
to return `bool` changes the interface ABI and requires updates to overrides;
consumers and backends must be rebuilt together.

- The caller allocates a process-unique, non-reused search ID before starting.
  A Find window spanning several stores uses a distinct ID per store and
  keeps its own generation for the overall search.
- `StartSearch` is called on the store-owning thread, copies or takes ownership
  of an immutable request, and returns promptly. An accepted operation returns
  `Store3Delayed`; validation, unsupported requests, and startup failures return
  an explicit status without starting a job. The caller registers the search
  ID and event sink before starting: worker callbacks may arrive before
  `StartSearch` returns. A failed start must not emit events.
- Events for a search are serialized and carry its ID and an increasing
  sequence number. Result batches
  contain `LDataI*` objects owned by the store, as with `OnNew`; progress and
  completion carry owned value data. Completion uses `Store3Status`:
  `Store3Success`, `Store3Partial`, `Store3Cancelled`, or a failure status.
  `Store3Delayed` is not a terminal status. Partial and cancelled are below the
  existing success threshold; callers must handle partial results explicitly.
  No matches is a successful empty result. The draft provides a detail string;
  structured reasons remain to be designed.
- `CancelSearch` is non-blocking and idempotent. Cancellation requests stop
  new work promptly; already queued batches may arrive before the terminal
  event and are ignored by a cancelled or superseded UI generation.
- For every accepted job, the store-side dispatcher produces exactly one
  terminal event, including for cancellation and backend failure. A failed
  start produces none. Store shutdown must cancel/drain jobs and queued
  payloads before destroying the event sink; the UI may unsubscribe or close
  earlier without leaving callbacks referencing the window. Define explicit
  ownership and delivery failure handling when integrating with `Post` /
  `M_STORAGE_EVENT`; do not rely on a queued raw pointer being consumed.
  `LDataEventsI::Post` returns whether the event was queued, not whether it was
  delivered. The search sender must retain or dispose of its payload if posting
  fails; successful queueing still needs a shutdown-safe ownership strategy.
- Like other `LDataEventsI` callbacks, `OnSearchEvent` may be called on a
  worker thread. The receiver must synchronize access or marshal to the UI
  thread. Copying an `LDataI*` does not extend its lifetime: a worker-thread
  callback cannot simply post those pointers to the UI. For Scribe, the
  backend must marshal internal value-only results to the store/UI-owning
  thread, resolve them there, and invoke the callback there, matching
  `ScribeWnd`'s existing thread expectations. Preserve per-search order, check
  the search generation at delivery, and dispose of queued payloads after
  cancellation, window close or failed posting.

The call takes a store-owned root folder pointer, recursive flag, requested
item types and an expression as defined below. The root pointer is used only
on the store-owning thread to establish search scope; workers must receive
independently owned identifiers or snapshots. The initial availability policy
is cached content only.
The backend reports unsupported term/type combinations rather than weakening
the expression. A synthetic Scribe root spanning stores is split into
per-store requests; aggregate completion is only successful when all
requested portions completed successfully.

### Results, identity and lifetime

The Find UI receives `LDataI*` results, not public search result keys. The
backend remains responsible for ensuring each pointer is a current,
store-owned object when the callback runs; it does not transfer ownership to
the UI. Create or find the corresponding `Thing` / `ResultItem` on the owning
thread and preserve existing open, drag, sorting and path behavior.

A search worker cannot safely retain or send live object pointers. Internally,
the backend needs value-based identifiers or another safe handoff mechanism to
resolve matches on the owning thread before emitting the result callback.
These identities must not confuse reused IDs, closed/reopened stores, moves or
deleted items. For IMAP, a server UID is scoped to account, mailbox and
UIDVALIDITY; pending local items may have no UID. Define the backend's
identity and invalidation rules without requiring them in the public result.
Resolution must not synchronously load an entire folder or decode MIME on the
UI thread. If resolution needs loading, defer delivery; report an error or
partial coverage if a match cannot be resolved.

The default consistency model is a **best-effort snapshot**, not a live query:
each backend defines when it captures its candidate set. Changes during a
search may be missed or observed, but must never crash or resolve to the wrong
item. On delete, remove or mark an existing row unavailable; on move, update
the path and remove it if it is no longer in scope. Changed content may make a
row stale; either revalidate it asynchronously or mark it stale until refresh.
New items need not appear until the next search. Store close, folder deletion,
UIDVALIDITY changes and concurrent moves invalidate relevant internal identities. Do not
assume all changes can be observed through Find's current event handlers:
audit event coverage and ordering for every backend.

### Delivery and resource limits

Results and progress are batched and the UI inserts a bounded amount per
event-loop turn. Queue internal value-only results, not resolved pointers;
resolve each bounded batch immediately before its callback. Result rows must
follow the existing deletion and move notifications to avoid retaining
invalid pointers. Use a bounded per-search queue with coalesced wakeups and
worker-side backpressure; the UI thread must never wait for queue space.
Cancellation wakes a blocked producer and releases queued payloads. Progress
includes examined items, matches, unavailable items and, when known, a total;
an unknown total is not reported as zero. Never log query text, message
content, addresses or local cache paths as part of routine timing output.
Initial limits to validate: at most 128 results and 1 MiB of owned payload per
batch, with at most four result batches queued per job. Bound copied display
fields as well; do not copy bodies into result events. Account separately for
the producer's current batch and the batch being consumed by the UI. Progress
updates should be coalesced rather than consuming an unbounded queue.

## Search expression

Use a common, value-owned object tree for decoded conditions, shared by
search and Scribe filters. The tree is independent of XML, UI controls, live
store objects, SQL and IMAP commands. This does **not** require a shared
editor or evaluator: retain the existing filter UI and evaluation behavior
while implementing a separate worker-safe search evaluator.

The tree needs:

- Ordered AND and OR groups with child nodes, and negation on conditions as
  supported by existing filter XML. Define empty-group behavior explicitly
  when validating each consumer.
- Condition leaves with a field/source, operator, operand and applicable
  matching options. Represent known fields and operators with typed values;
  operands distinguish literals from filter DOM expressions. Preserve source
  names and values that cannot yet be mapped without treating them as valid
  searchable fields.
- Owned strings and child nodes; a search request contains an immutable copy
  or transfers ownership. No UI, `Mail`, DOM, XML tree or store pointers cross
  the worker boundary.

Existing filter conditions use `<Conditions>`, nested `<And>` / `<Or>`, and
`<Condition Field="..." Op="..." Value="..." Not="...">`; operators may be
stored as numbers or names. Add a dedicated XML adapter to decode and encode
this tree, with round-trip tests for existing files, including nested groups,
negation and both operator encodings. Preserve unknown or unsupported
conditions and report conversion errors explicitly: never discard or
reinterpret saved filters silently. Filter scripts and actions are separate
from the condition tree and remain unchanged. The existing editor's XML
adapter can remain in place initially; migration to the common tree should
not alter saved-filter behavior.

Find's simple controls produce a tree whose root is AND. Each text term
expands to an OR of field-specific conditions; the other constraints become
additional children. This represents the current UI without restricting the
common model to AND-only searches. For example:

```text
types: mail
scope: folder key, recursive
AND:
  OR:
    Condition(field=subject, op=contains, value="meeting", case=insensitive)
    Condition(field=from, op=contains, value="meeting", case=insensitive)
    Condition(field=body, op=contains, value="meeting", case=insensitive)
  OR:
    Condition(field=subject, op=contains, value="next week", case=insensitive)
    Condition(field=from, op=contains, value="next week", case=insensitive)
    Condition(field=body, op=contains, value="next week", case=insensitive)
  Condition(field=size, op=greater-or-equal, value=1048576 bytes)
  OR:
    Condition(field=mark-colour, op=equals, value=red)
    Condition(field=mark-colour, op=equals, value=blue)
```

Different text groups may match different fields. Address fields match both
display name and email address, with To and Cc distinguished by recipient
type. Attachment-name matching searches names, not attachment contents.
`FIELD_MEMBER_OF_GROUP` depends on contact/group data outside a mail backend;
the application must provide an immutable membership snapshot or an
explicitly asynchronous cross-store join. It must not pass `LGroupMap*` to
the worker. Unsupported group data produces a partial/unsupported status.

### Find input and compatibility

The Find UI translates its existing controls into this typed expression:

- Split on whitespace; single or double quotes group a phrase, e.g.
  `meeting "next week"` becomes two text clauses. Quoted phrases are literal
  substring patterns, not tokenized full-text phrases.
- In the current mail and contact search all text terms must match; for
  unrestricted fields each term may match any eligible field. Mail colour
  selections are an additional OR-of-colours constraint. No selected colours
  means no colour constraint.
- Size is a numeric comparison, not text: support `=`, `!=`, `<`, `<=`, `>`
  and `>=`, and K/M/G binary multipliers. Parse once with checked arithmetic
  into a byte value; reject malformed, negative, fractional-byte or overflow
  inputs with a visible validation error. Do not silently interpret an invalid
  expression as zero.
- Case-sensitive matching is literal substring matching. Case-insensitive and
  whole-word matching will be Unicode-aware and consistent across supported
  item types and backends, rather than delegated to SQL collations or IMAP
  servers. Apply both Find checkboxes to contacts and filter items as well as
  mail; this is an intentional change from current contact behavior. The
  precise Unicode folding, normalization and word-boundary rules remain to be
  specified and tested. Whole-word matching must consider overlapping
  occurrences and always advance. Saved-filter evaluation remains unchanged.
- Reject empty quoted terms rather than allowing a zero-length whole-word
  match to loop indefinitely. The current parser accepts unmatched quotes as
  the rest of the input; preserve that initially or explicitly approve a
  validation change.
- Empty input currently matches mail subject to colours, but not contacts or
  filters. Filters currently use OR across terms and are searched regardless
  of the mail/contact checkboxes. Preserve these behaviors in a compatibility
  mode until an intentional UI change is agreed; represent those differences
  explicitly in the tree.
- Inventory field support against the actual matcher, not just the field
  dropdown. For example, message-ID matching is commented out and attachment
  data search is unsupported. Do not promise that every listed field works
  until implemented and tested. Keep contact field semantics and filter
  name/script/conditions/actions distinct from mail semantics.

Search text, field mapping, size parsing and comparison should have a
backend-independent search reference implementation, separate from the
existing filter evaluator. Conditions that require unavailable data evaluate
to unknown, not false; NOT preserves unknown, AND is false if any child is
false and otherwise unknown if any child is unknown, and OR is true if any
child is true and otherwise unknown if any child is unknown. Unresolved
unknowns contribute to partial coverage, not matches or definitive non-matches.
A backend may push a predicate down only if it preserves these results. If a server/index
produces candidates, they must be a **superset** and be verified using the
reference semantics. In particular, ordinary FTS token matching is not a
drop-in replacement for arbitrary substrings or the existing word boundaries.
No shared UI or evaluator, regular expressions, general OR/NOT Find UI, or
attachment-content search is required for the first release. A valid filter
condition not supported by search must produce an explicit unsupported result,
not be silently omitted. Do not execute dynamic filter DOM expressions in a
search worker; support them only after defining a safe value snapshot.

## Backend execution

### IMAP

Implement IMAP search primarily in a new source file under `src/Store3Imap`,
keeping changes to the store and network worker focused on integration and
lifecycle. First implement **offline cache search**, using locally available
metadata and message content on a dedicated search worker, independent of the
IMAP network worker. It must not issue IMAP commands or require the account to
be online. The search worker must not use live `ImapMail`, folder, iterator or
store-owned stream objects.

Give the search worker independently owned metadata and stable sources of
RFC822 data, obtained without decoding MIME on the UI thread. Define a safe
snapshot/handoff protocol for folder enumeration, metadata, file replacement
and deletion, unsaved items and in-memory streams; the IMAP worker may update
the cache concurrently. `ImapMail::GetStream()` can return a proxy to a live
stream, so it cannot simply be handed to the worker. Parse text parts without
decoding binary attachment payloads; retain attachment names when requested.
Preserve charset and MIME behavior through comparison fixtures. Cancellation
must be checked during reads, parsing and matching, including a single large
message.

The initial availability policy is **cached content only**. Evaluate every
condition for which sufficient local data is available; count items whose
result remains unknown and mark completion partial. In particular, do not
treat an uncached body as a non-match or silently fetch an entire account.

Server-side search is a separate later enhancement. Any `UID SEARCH` must run
through the existing IMAP protocol worker, serialize mailbox selection and
encode/escape query values correctly. It can provide candidates only where
proven to yield a safe superset of the requested semantics; otherwise a
different strategy or explicit partial coverage is needed.
`MailIMap::Search` currently returns false for an empty result as well as
failure, so it needs a result/error distinction before use. Decide online
search/download consent, errors and retries before adding that mode.

### Mail3

Mail3 already stores searchable metadata in SQLite and MIME segments
separately. Search with backend-owned read access and decode only required
textual parts. Do not call `Children()`, `GetStr()` or `GetStream()` on the
live Mail3 object from a worker: the store records its owning thread and its
statements assert that affinity.

An independent read-only SQLite connection/snapshot is a candidate, not an
assumed guarantee: validate SQLite build options, locking/journal mode,
concurrent writes, BLOB lifetimes, compaction, shutdown and database errors.
Alternatively the owner can provide bounded immutable data to a worker, but
the handoff itself must not perform unbounded UI-thread work. Resolve this
against the single-connection ownership proposed in
[refactor-IMAP-storage.md](refactor-IMAP-storage.md) before implementation.
Unsaved in-memory changes also require an explicit policy; a database snapshot
alone cannot claim to include them.

### Other backends

Mapi, WebDAV, Mail2 and any other active Store3 implementation need a
capability inventory and an implementation or explicit `Store3NotImpl` /
partial result. A generic fallback that calls expensive Store3 getters on the
UI thread is not an acceptable substitute. Backends may implement narrower
item-type or field sets, but cannot silently return an incomplete success.

## Rollout and validation

1. Capture representative legacy Find behavior and the agreed changes in
   fixtures. Agree the remaining compatibility and availability decisions below.
2. Define the common condition tree and filter XML adapter; test round trips
   and unsupported values without changing existing filter execution.
   Implement search request validation, reference matching and
   lifecycle/dispatch tests independent of UI and backend.
3. Implement the separate IMAP offline-cache search component and integrate
   Find behind a temporary opt-in. Exercise an artificial large base64
   attachment with a body search; no MIME decoding or synchronous folder load
   may run on the UI thread. Verify it works offline and while the IMAP network
   worker is busy. Subject-only and no-match searches must be covered too.
4. Implement Mail3, then contacts, filters and other supported stores. Keep
   unsupported portions explicitly partial until implemented. Test mixed
   store roots, progress and aggregation.
5. After correctness and responsiveness are established, evaluate an
   optional derived index. It needs a versioned schema, initial build,
   transactional updates or reliable invalidation, restart/rebuild recovery,
   coverage tracking, and tests for new/change/move/delete. Do not report a
   partial or stale index as complete; verify candidates against the reference
   matcher. Review disk usage and privacy of indexed mail.
6. Remove the old Find path only once the new path meets the agreed feature
   and platform coverage. Do not silently fall back to the freezing path.

Minimum acceptance tests:

- Query parsing, phrases, multiple fields/terms, size limits and invalid
  inputs, colour filtering, Unicode case/word options across item types,
  empty input, and unchanged saved-filter behavior.
- Cached and uncached IMAP mail, large/nested MIME, charset handling,
  attachment names, no matches versus errors, and online/offline transitions.
- Result batching and backpressure, cancel during a large decode and while
  delivery is blocked, restart immediately, close the window/store, and
  exactly one terminal event for every accepted job.
- Concurrent delete, move, modification, folder removal, store reopen and
  reused identities; no stale result opens an unrelated item.
- Multiple stores and unloaded folders, explicit partial/unsupported states,
  opening/dragging/sorting results, and Mail3 concurrent writes and shutdown.
- An automated UI heartbeat during a synthetic slow search, including one
  large message: record p95 and maximum event-loop delay, cancellation latency,
  memory/queue high-water marks and total search time. Initial target for a
  20 ms heartbeat over at least 30 seconds: p95 interval at most 50 ms, maximum
  at most 250 ms, and cancellation terminal event within one second. Verify on
  representative supported platforms with a locally generated message
  containing a 100 MiB base64 attachment; document hardware and background
  load. These targets are proposed budgets, not measured results.

## Decisions to settle before implementation

1. Exact Unicode case-folding, normalization and word-boundary rules, including
   behavior for invalid text; which saved Find behavior changes beyond applying
   the case and whole-word options consistently.
2. How offline-cache search handles unsaved edits and unloaded folders, and
   how partial coverage is worded in the UI. Uncached IMAP bodies are already
   decided: do not fetch them in the first implementation; report unknown
   results as partial. Consent for online fetching is a later decision.
3. Backend-internal identity and safe pointer resolution, including IMAP
   UIDVALIDITY, local unsynced items and store close/reopen. The public result
   is an `LDataI*`, as with other Store3 events.
4. Mail3 reader/snapshot strategy and its relationship to the planned shared
   Mail3/IMAP storage ownership.
5. Supported item types/fields per backend, handling of cross-store group
   membership, progress and error presentation, and measurable UI budgets.
