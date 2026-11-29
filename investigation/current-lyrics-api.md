# Exposing current lyrics to other processes

Historical investigation from 2026-10-12, before implementation. The approved HTTP/SSE design has now been implemented; see the [API documentation](../docs/lyrics-sharing-api.md) and [verification report](../docs/lyrics-sharing-verification.md). The observations below describe the original code.

## Recommendation

For other local Windows processes, expose a versioned JSON request/response API over a named pipe. First introduce a component-wide current-lyrics store, independent of panel lifetime. Both the panels and the IPC service should consume the accepted lyric state.

If the intended consumers are browser pages, browser overlays, or tools that specifically need `fetch()`/`curl`, use loopback HTTP over the same store instead. The state integration is the substantial part of the work and is useful with either transport.

Assumption: “current lyrics” means the full accepted lyrics for the currently playing track, including timestamps where available. Returning the active lyric line can be an optional extension; it requires an explicit timing contract.

## What exists today

| Location | Finding | Consequence |
| --- | --- | --- |
| `src/ui_lyrics_panel.h:116` | Each panel owns `m_lyrics` and its own playback metadata. | There is no authoritative component-wide current-lyrics getter. |
| `src/ui_lyrics_panel.cpp:1822` | `announce_lyric_update()` dispatches to the main thread, processes the update once, then copies the result to matching active panels. | Capture accepted lyrics here, after processing, even when there are no panels. |
| `src/lyric_io.cpp:703` | Processing can apply configured edits, save, and schedule uploads; empty updates are ignored. | IPC reads should serve a snapshot, never rerun this processing or initiate searches. Clearing state needs a separate operation. |
| `src/lyric_search.cpp:95` | The manager polls completed searches and broadcasts successful results. A no-result completion only broadcasts an avoidance reason when search was restricted. | Add explicit search-start and completion signals to distinguish loading, not found, and skipped. |
| `src/ui_lyric_editor.cpp:581`, `src/ui_lyric_manual_search.cpp:405` | Editor saves and selected manual results use the normal broadcast. | These can flow through the shared store. |
| `src/ui_lyrics_panel.cpp:1619` | Context-menu auto-edits process and replace only that panel's copy. Deletion and marking instrumental also clear a panel directly. | Route these changes through the shared state, including explicit clears, to keep the API and panels consistent. |
| `src/metadb_index_search_avoidance.cpp:106`, `src/lyric_search.cpp:135` | With no visible panels and the corresponding preference off, automatic searches still check local sources but omit remote sources. | Local lyrics can be available without a UI; remote availability depends on the existing search preference. |
| `src/ui_lyrics_panel.cpp:319`, `src/ui_lyrics_panel.cpp:1803` | Radio track changes arrive as dynamic metadata; display time subtracts a stream-position baseline. | The store needs metadata epochs and the same track-relative timing. |
| `src/lyric_data.h`, `src/lyric_data.cpp:31` | Parsed lines already contain text, timestamps, and embedded furigana. `LineTimestamp(i)` subtracts the LRC offset. | Serialize this model rather than reverse-engineering rendered text or saved files. |
| `src/ui_lyrics_panel.cpp:49` | Generated furigana lives in a temporary, per-panel display copy. | A source-lyrics API will include embedded readings but will not automatically include generated readings. |
| `src/http.cpp:44` | Existing HTTP support is an outbound libcurl client. | It is not an HTTP listener. libcurl is a transfer library; a server requires a separate implementation. [libcurl documentation](https://curl.se/libcurl/) |

A source search found no existing named-pipe server, socket listener, shared-memory export, `WM_COPYDATA` handler, or public current-lyrics service in `src`. The exported test runner is unrelated to runtime IPC. Exporting a function from the DLL or registering a foobar2000 SDK service would provide an in-process interface; external processes still need IPC.

## Transport choices

| Option | Advantages | Costs / fit |
| --- | --- | --- |
| Named pipe + JSON | Native Windows IPC, no TCP port, access controlled through Windows security, usable by native apps and scripts. | Clients need a pipe client rather than ordinary browser `fetch()`. Recommended for local processes. |
| Loopback HTTP + JSON | Easy integration with scripts, curl, web interfaces, and overlays. | Requires a server, port/configuration/discovery, and browser origin/authentication decisions. Prefer if those consumers are the goal. |
| Snapshot file | Very simple consumer; an atomic replacement can publish UTF-8 JSON. | Polling, disk writes, stale files after shutdown, and weaker live-state semantics. Reasonable lightweight fallback. |
| Shared memory or window messages | Native IPC alternatives. | Introduce binary layout/versioning or window lifetime/message issues without a clear benefit for small lyric snapshots. |

For pipes, use `CreateNamedPipeW` with overlapped I/O and `PIPE_REJECT_REMOTE_CLIENTS`; specify an explicit ACL limited to the intended user/session. Default pipe security includes broader read access, so the defaults are unsuitable for a private listening-history endpoint. These mechanisms are documented by Microsoft in [CreateNamedPipe](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-createnamedpipea) and [named-pipe security](https://learn.microsoft.com/en-us/windows/win32/ipc/named-pipe-security-and-access-rights).

For HTTP, bind an opt-in embedded server to `127.0.0.1` (and explicitly configured IPv6 loopback if needed), serve read-only endpoints, and avoid wildcard CORS. Require a per-profile token for browser-facing access and validate the allowed Host/origin policy. Choose a maintained server implementation rather than building an HTTP parser. Windows HTTP Server API is another option, but its URL namespace permissions can require administrator-created reservations, adding setup friction for portable installations. See [Microsoft's namespace reservation documentation](https://learn.microsoft.com/en-us/windows/win32/http/namespace-reservations-registrations-and-routing).

## Shared state and lifecycle

Suggested files: `src/current_lyrics.h/.cpp` for state and serialization; `src/lyrics_ipc.h/.cpp` for pipe lifecycle and request handling. Add them to the Visual Studio project and filters. Reuse the existing cJSON dependency and UTF-8 conversion helpers.

1. Own the store for the component's lifetime through `initquit`; register playback callbacks and initialize from current playback when enabled during an existing session.
2. On a new track, update track metadata and clear previous lyrics. On a radio metadata change, increment the track epoch, clear lyrics, and record the playback-position baseline. On a real stop, publish idle state. Pause retains lyrics.
3. After `process_available_lyric_update()` returns accepted lyrics, publish to the store, then notify panels. A single publisher should handle editor/manual results, context-menu edits, and explicit clears. Seed newly created panels from the store so they also benefit from retained results.
4. Match results against the active track and its metadata epoch. Carry an epoch/search identifier through automatic searches and completion notifications. Handle identity alone is insufficient for radio; rapidly leaving and returning to the same local track can also allow obsolete results to match. Define ordering so an older search cannot overwrite a later manual selection or edit.
5. Keep persistence processing for noncurrent-track edits separate from publication to the current snapshot. Such edits may legitimately save lyrics, but must not replace the currently playing track's API response.
6. Add terminal search status reporting. When local-only search finds nothing, report the restriction reason; for an unrestricted unsuccessful search, report `not_found`. Missing-file and awaiting-radio-metadata cases must not remain `searching` indefinitely. If distinguishing source errors from no matches is needed, extend the search result contract; it is not available as a structured outcome today.
7. Publish immutable snapshots under a short mutex or shared-pointer exchange. IPC workers only read these snapshots. Playback callbacks and `playback_control` calls stay on the main thread, as required by the vendored SDK (`play_callback.h:4`, `playback_control.h:4`). Serialize and write responses outside the lock; never wait for a client on the UI thread.
8. On disable/shutdown, stop accepting clients, cancel outstanding I/O, join the worker, unregister callbacks, and guard pending callbacks against destroyed state. Shutdown must not depend on a blocked main-thread round trip.

For the first version, preserve the existing search-without-panels preference. API reads do not count as visible panels and do not bypass skip filters or instrumental/repeated-failure rules. If full remote acquisition without panels is required, expose that as an explicit preference and explain its existing search/save effects. Enabling IPC mid-track should initialize state and arrange one search if no accepted result was retained; repeated fetches must not create repeated searches.

## Proposed v1 contract

Pipe name: `\\.\pipe\foo_openlyrics.v1.<foobar-pid>`. Clients enumerate foobar2000 processes and choose a PID; multiple portable instances get distinct endpoints. Return instance identity in responses. PID reuse is possible, so do not use PID as the only persistent identity.

Use a byte stream with a four-byte unsigned little-endian UTF-8 payload length followed by JSON. One request/response per connection is sufficient initially. Handle partial reads/writes, client disconnects, bounded concurrency, and explicit I/O deadlines. Suggested caps: 4 KiB requests and 8 MiB responses; return a structured size error instead of truncating lyrics. These are proposed limits, not measured requirements.

Request:

```json
{"version":1,"method":"get_current_lyrics"}
```

Example response (synthetic):

```json
{
  "version": 1,
  "instance_id": "opaque-id-for-this-plugin-session",
  "revision": 12,
  "track_id": "opaque-id-for-this-track-epoch",
  "playback": {"state": "playing"},
  "track": {"artist": "Example Artist", "title": "Example Song", "album": "Example Album"},
  "lyrics": {
    "status": "ready",
    "timed": true,
    "plain_text": "First line\nSecond line",
    "lines": [
      {"text": "First line", "time_seconds": 10.25},
      {"text": "Second line", "time_seconds": 14.5}
    ]
  }
}
```

- `revision` changes for externally visible state/content updates. `track_id` changes for each logical track epoch, including radio tracks sharing the same handle.
- Playback states: `idle`, `playing`, `paused`. Lyric statuses: `waiting_metadata`, `searching`, `ready`, `not_found`, `skipped`, `unavailable`; provide an optional machine-readable reason. With no track, return `track: null` and `lyrics: null`. Pending/unavailable lyric states carry no prior track's lines.
- Track metadata comes from playback metadata; source metadata may be returned separately because provider artist/title values can differ. Default responses omit filesystem paths and raw metadata tags.
- All text is UTF-8. Build `plain_text` from parsed line text, preserving blanks and order. `expand_text()` produces LRC/save metadata and is not a plain-text serializer.
- `time_seconds` is the effective track-relative start from `LyricData::LineTimestamp()`. Do not subtract the LRC offset again in clients. Preserve negative effective timestamps. Untimed timestamps become JSON `null`, not the internal `DBL_MAX` sentinel.
- Embedded furigana may be added as per-line spans with a declared indexing unit. Existing spans index Windows text; use/document UTF-16 code units if returning those offsets to JavaScript/.NET consumers. Generated readings need a component-wide annotation request and revision updates if later included.
- Unknown version/method, malformed input, oversized data, and internal failures return stable structured errors. A valid idle/not-found response is not a transport error.

For HTTP, the equivalent operation would be `GET /v1/current-lyrics`, returning the same JSON. Polling is enough for v1. Add subscriptions/SSE only if needed by actual consumers.

An optional timing endpoint can add a sampled `position_seconds`, sample age, and current line index. Sample playback on the main thread and retain the radio baseline. The SDK's `on_playback_time` callback runs once per second; smooth overlays need a more frequent sample or client interpolation that resets on pause, seek, and track change. Specify behavior before the first timestamp, at equal timestamps, and for untimed lyrics; the panel's visual scroll/highlight transition should not silently become the API contract.

## Implementation order and verification

1. Introduce and test the state reducer/serializer before adding transport. Cover track changes, stop/pause, radio epochs, stale completions, manual edits overriding old searches, clears, untimed/null timestamps, offsets, multiline text, and non-BMP Unicode.
2. Consolidate publication paths and search status reporting. Verify editor saves, manual selections, panel auto-edits, successful deletion, instrumental marking, no-panel searches, and panel creation during playback all yield consistent state.
3. Add opt-in IPC preferences, pipe worker, and an example client. Exercise partial I/O, malformed/oversized requests, multiple readers, stalled/disconnected clients, access restrictions, and shutdown with pending connections.
4. Build/test Win32 and x64 using the existing solution/test runner. Test external clients of either bitness against both plugin builds; JSON has no shared C++ ABI dependency.
5. Run a foobar2000 smoke test covering rapid next/previous, replaying the same track, pause/resume/seek, radio metadata changes, toggling IPC mid-track, two portable instances, and operation without any lyric panel.

The key deliverable is the shared current-lyrics state and consistent publication. A listener attached directly to one panel would be a short prototype, but would inherit panel lifetime, missed updates, and radio identity problems.
