# Real-time lyrics sharing (v1)

Enable **Preferences → OpenLyrics → Sharing**, apply the settings, and choose **Open demo**. Sharing is disabled by default. The service binds only to `127.0.0.1`; its default port is `27636`. Set a different port for each portable foobar2000 instance. An occupied port is reported in Preferences.

The demo link includes a credential in its URL fragment. The demo removes that fragment from its address bar and keeps the token in memory. Reopening or reloading it requires a fresh demo link. **Regenerate token** disconnects existing displays; copy a new demo link afterward.

## Authentication and browser setup

Use the base URL copied from Preferences and the token copied separately. Native clients send `Authorization: Bearer <token>`. Browser `EventSource` clients may instead use `access_token` on `/v1/events` only. Other endpoints require the header.

The bundled demo's origin is allowed automatically. For a page hosted elsewhere, enter its exact origin (scheme, hostname, and optional port, without a path or trailing slash), one per line. Wildcards, credentials, and `null` origins are rejected. Serve local HTML through an HTTP server rather than opening a `file:` URL. External websites may additionally need the browser's [Local Network Access permission](https://developer.chrome.com/blog/local-network-access); CORS does not grant that permission.

Tokens permit reading your current playback/lyrics. Keep them private. The service does not enable LAN access, remote editing, or playback controls, and does not use cookies.

## Endpoints

| Method and route | Result |
| --- | --- |
| `GET /v1/current-lyrics` | Full JSON snapshot |
| `GET /v1/playback` | Playback and clock envelope without lyric content |
| `GET /v1/current-lyrics.lrc` | UTF-8 LRC; 204 while lyrics are unavailable |
| `GET /v1/album-art` | Front album cover image; 204 when unavailable (`?format=png&max_size=256` optional) |
| `GET /v1/events` | SSE stream, starting with a full snapshot |
| `GET /overlay` | Public demo assets; lyric requests still require a token |
| `OPTIONS /v1/*` | Validated CORS preflight; never creates display demand |

GET/HEAD are read-only. HTTP errors contain `{"error":{"code":"..."}}`. Common codes are `unauthorized` (401), `invalid_host`/`origin_not_allowed` (403), `method_not_allowed` (405), and `subscriber_limit` (503). Idle playback or unsuccessful lyric acquisition is a normal 200 snapshot. API responses use `Cache-Control: no-store`.

The LRC response includes `X-OpenLyrics-Instance-Id`, `X-OpenLyrics-Revision`, `X-OpenLyrics-Status`, and, when playing, `X-OpenLyrics-Track-Id`.

## Snapshot and lyric data

The envelope has `api_version: 1`, `instance_id`, `sequence`, `revision`, `track_id`, `server_time_ms`, and `playback`. Full snapshots also include `track`, `lyrics`, `artwork`, and `display`.

- `instance_id` identifies this component session. `track_id` identifies a logical track occurrence, including successive songs on the same radio URL. It is null while stopped.
- `sequence` increases for published updates. `revision` changes for lyric content/status, track identity, album-art updates, and display-preference changes; routine timing updates retain it. Gaps are valid.
- `track` contains playback artist/title/album and nullable `duration_seconds`. No local file paths or SDK handles are exposed.
- `artwork` is `null` while stopped, or `{available, revision, mime_type, width, height, byte_length, hash}` describing bounded album art served at `/v1/album-art` (max 512 px / 2 MiB; `/v1/album-art?format=png&max_size=256` scales to RGBA PNG with `max_size` in `64..512`). Supports `HEAD` and `If-None-Match` (`ETag`).
- `playback` contains `state` (`playing`, `paused`, or `stopped`), nullable `position_seconds`, and `sampled_at_ms`.
- `lyrics.status` is `waiting_metadata`, `searching`, `ready`, `not_found`, `skipped`, or `unavailable`. Optional `reason` values include `no_display_demand`, `instrumental`, `skip_filter`, `repeated_failures`, `missing_file`, `deleted`, `metadata_changed`, and `payload_too_large`. While stopped, `track` and `lyrics` are null.
- Ready lyrics include `timed`, `plain_text`, `lines`, and `kana_metadata: {present, valid}`. Each line has `text`, nullable `time_seconds`, and `furigana: [{start, length, reading}]`.
- Text preserves parsed order, blank lines, and concurrent multiline blocks. JSON timestamps already subtract the LRC offset. Negative effective timestamps are valid; untimed lines use null.
- Furigana span indices count **UTF-16 code units**, matching JavaScript string slicing. Invalid kana records yield no decoded spans. Empty reading placeholders remain represented through LRC metadata rather than fabricated ruby readings.
- Embedded readings remain available when `display.furigana_enabled` is false; that setting tells a display whether the plugin currently shows readings. Generated dictionary readings are excluded.

The LRC endpoint uses the existing nonmerged local-save representation, with source timestamps and its offset tag. Apply the offset once when parsing LRC. Metadata is preserved/regenerated using the same association rules as local saves; this is a serialized representation, not the original byte stream.

Documents exceeding the 8 MiB API limit are reported as unavailable rather than truncated. They remain usable by ordinary OpenLyrics panels.

## SSE and automatic acquisition

```text
retry: 1000

id: <instance>:<sequence>
event: snapshot
data: { ...full snapshot... }

event: playback
data: { ...playback envelope... }

```

Every initial connection and reconnection receives a full `snapshot`. The server accepts `Last-Event-ID` but does not replay history. `playback` events carry the corresponding track ID and content revision. Discard mismatched/out-of-order updates. Slow readers can skip intermediate states and receive the newest snapshot. The stream emits heartbeat comments between changes.

Only authenticated, admitted SSE connections count as external displays. The first display can enable normal automatic searches without visible panels; existing skip/instrumental/repeated-failure policies still apply. Existing valid lyrics are reused. More clients do not repeat acquisition. After the last disconnect, a 15-second grace period accommodates reconnects, then the existing search-without-panels preference applies again. Snapshot reads and merely enabling the listener do not enable remote acquisition.

Pause/seek/track/stop updates are immediate; timing samples are refreshed once per second. There are at most eight subscribers and twelve HTTP workers. A stalled reader is disconnected through bounded network I/O. Use one stream per browser display rather than one per lyric line; browsers also impose per-origin HTTP/1.1 connection limits.

## Synchronization

`server_time_ms` and `playback.sampled_at_ms` share a QueryPerformanceCounter clock measured from component initialization, not a wall clock. Internet-radio positions are relative to the latest dynamic-track baseline.

Calibrate the client monotonic clock with three `/v1/playback` requests. For each request measure client send/receive times, calculate `offset = server_time_ms - (send + receive) / 2`, and retain the sample with the lowest round-trip duration. While playing:

```text
position = position_seconds + (client_monotonic_ms + offset - sampled_at_ms) / 1000
```

Pause retains the sampled position. Reset immediately on seek/track change, recalibrate after reconnection/visibility restoration, and freeze interpolation after three seconds without a fresh playback sample. This is line synchronization, not word-level karaoke timing.

The reusable browser module is served at `/client.js` and its source is in `src/sharing/client.js`. It handles calibration, SSE, revision checks, stale timing, and safe UTF-16 ruby rendering. Import `LyricsClient`, listen for its `state` event, and call `position()` during your animation loop.

## Client examples

PowerShell with a token stored in `OPENLYRICS_API_TOKEN`:

```powershell
curl.exe -H "Authorization: Bearer $env:OPENLYRICS_API_TOKEN" http://127.0.0.1:27636/v1/current-lyrics
curl.exe -N -H "Authorization: Bearer $env:OPENLYRICS_API_TOKEN" http://127.0.0.1:27636/v1/events
python examples/lyrics_display.py --port 27636
```

Python uses only the standard library. The sample prints changed active lyric blocks and reconnects with a fresh snapshot. It does not change playback or lyric files.

## Building and testing

CivetWeb v1.16 is downloaded by the existing dependency fetcher, verified by SHA-256, and built statically with TLS, CGI, filesystem serving, scripting, WebSockets, and HTTP/2 disabled. Its upstream MIT license is included in component release packages. Use CMake 3.31.6 or newer and the existing Visual Studio solution.

Native MVTF tests cover state ordering, offsets/kana/Unicode, display-demand grace, HTTP authentication/origins, SSE reconnects, port conflicts, subscriber limits, album artwork scaling/caching/loop preservation, and shutdown. Run browser-client tests with Node 20 or newer using `node --test tests/sharing_client.test.mjs`. Test both Win32 and x64 component configurations.

For a bounded browser preview using the real HTTP backend and embedded assets with synthetic playback, set `OPENLYRICS_SHARING_PREVIEW_MS=180000` before running the Debug MVTF runner. It prints an ephemeral preview port. Open `/overlay#token=` followed by 64 `a` characters at that port. This test credential is fixed, the data is synthetic, and the listener exits when the preview interval ends; it does not verify SDK playback integration.
