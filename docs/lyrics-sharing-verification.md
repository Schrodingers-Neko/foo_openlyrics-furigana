# Lyrics sharing implementation and verification

Verified on Windows on 2026-10-12. Sharing ships disabled by default. Setup, protocol details, and client examples are in [lyrics-sharing-api.md](lyrics-sharing-api.md).

## Implementation

The component has one accepted source-lyrics model, including while the listener is disabled. The playback/search adapter mutates it on the foobar2000 main thread. Panels receive replacements from that model; HTTP workers receive ordinary immutable snapshots. Generated dictionary readings remain panel-local.

| Module | Responsibility |
| --- | --- |
| `src/lyrics_shared_state.*` | Track epochs, acquisition/content generations, clock samples, demand grace, JSON/LRC serialization, and output limits |
| `src/current_lyrics.*` | Main-thread SDK adapter and guarded publication before processing/saving automatic results |
| `src/lyric_search.cpp` | Playback transitions, search-start/terminal notifications, headless acquisition, and retained asynchronous handles |
| `src/lyrics_http_server.*` | Authenticated loopback routes, CORS/Host checks, bounded SSE subscriptions, and latest-state delivery |
| `src/lyrics_sharing.*` | Listener administration outside the UI thread, credentials, embedded resources, and callback-generation guards |
| `src/config/ui_preferences_sharing.cpp` | Sharing configuration, status, credential rotation, and demo links |
| `src/sharing/` | Embedded demo and reusable browser client |

CivetWeb v1.16 is pinned by SHA-256 and linked statically. Filesystem serving, TLS, CGI, scripting, WebSockets, and HTTP/2 are disabled. The dependency build uses a 100 ms socket polling quantum so listener shutdown stays within the two-second budget.

## Completed verification

| Configuration | Build | Native MVTF suite |
| --- | --- | --- |
| Win32 Debug | Passed | 136 passed, 0 failed |
| x64 Debug | Passed | 136 passed, 0 failed |
| Win32 Release | Passed | Tests are compiled out in Release |
| x64 Release | Passed | Tests are compiled out in Release |

The final Release builds report 31 warnings from existing assert-only variables and unused parameters, and no errors. The final Debug builds report zero warnings and zero errors.

The native suites include the existing parser, editing, kana, and dictionary tests. Sharing coverage includes:

- A→B→A, replay, radio epochs, metadata changes, and obsolete acquisition results after user changes.
- Search-handle lifetime after a final result, terminal acquisition statuses, first-subscriber retry eligibility, reconnect grace, and obsolete/reordered main-thread subscription callbacks.
- Offsets, negative effective timestamps, blank/concurrent/mixed lines, emoji, supplementary kanji, invalid kana associations, and oversized output.
- Actual loopback HTTP requests: authentication, query-token restrictions, Host/Origin/preflight validation, methods/bodies, header limits, idle LRC, public assets, and occupied ports.
- Actual chunked SSE: initial/reconnect snapshots, pause/resume/seek/track/stop, eight-subscriber admission, ordinary-request capacity, stalled readers, token replacement, and disable/restart.
- Releasing obsolete lyric documents before a stalled network write, bounded publication time, and listener shutdown.

`node --test tests/sharing_client.test.mjs` passed all six tests. These cover interpolation, stale/paused samples, track/revision/instance ordering, lowest-round-trip clock calibration, block selection, safe ruby rendering, and retry after an initially unavailable listener.

The dependency-free demo was opened in the browser against the real native HTTP server with synthetic playback. Its connection status, synchronized block changes, Japanese ruby annotations, narrow layout, and removal of the credential fragment were visually checked. Independent Python HTTP requests checked UTF-8 JSON, decoded kana spans, LRC kana preservation, and clock calibration. The Python example compiled successfully.

Final native fixture measurements:

| Measurement | Win32 | x64 |
| --- | ---: | ---: |
| Pause publication to SSE receipt | 15.6 ms | 16.1 ms |
| Connected SSE shutdown | 93.1 ms | 92.9 ms |
| Stalled-reader shutdown | 125.4 ms | 109.5 ms |
| Eight-subscriber shutdown | 123.3 ms | 122.6 ms |

These measure the server/model fixture, not callback-to-render latency in a running foobar2000 process. They establish backend delivery/shutdown behavior; they do not establish the 100 ms SDK-position accuracy target or complete end-to-end timing acceptance.

## Reproducing automated checks

Use Visual Studio 2022 and CMake 3.31.6 or newer. Put the intended CMake installation first on `PATH`. From the repository root, build each combination of `Debug`/`Release` and `x86`/`x64`:

```powershell
msbuild build/foo_openlyrics.sln '/t:foo_openlyrics;test_foo_openlyrics' /m:1 /nr:false /p:Configuration=Debug /p:Platform=x64
```

For the complete Debug suite, prepare the optional dictionary using `build/build_furigana_dictionary.ps1`, then set the dictionary paths as in `.github/workflows/run_tests.yml`:

```powershell
$env:OPENLYRICS_GENERATION_DICTIONARY = (Resolve-Path build/furigana-dictionary/ipadic-utf8-20070801).Path
$env:OPENLYRICS_DICTIONARY_ARCHIVE = (Resolve-Path build/furigana-dictionary/openlyrics-ipadic-utf8-20070801-v1.zip).Path
$env:OPENLYRICS_DICTIONARY_TEST_ROOT = Join-Path $PWD 'build/furigana-dictionary/sharing-ci-x64'
build/x64/Debug/test_foo_openlyrics.exe build/x64/Debug/foo_openlyrics.dll
node --test tests/sharing_client.test.mjs
```

The Win32 runner and component are under `build/Debug/`. Network tests bind ephemeral loopback ports and use synthetic data. The bounded browser-preview option is documented in the API guide.

## Live host checks still required

The computer-use tool did not approve launching the isolated foobar2000 test application. The user's installed component/profile was not replaced. Actual SDK playback, Preferences interactions, and the following host scenarios remain unverified:

1. In separate Win32 and x64 portable profiles, enable Sharing, open the demo, and confirm ready lyrics with every OpenLyrics panel closed. Add clients and confirm that acquisition runs once. Close/reconnect within and beyond the grace period and exercise the existing avoidance preferences.
2. Compare panel/source/API content after automatic searches, selected manual results, editor saves, panel auto-edits, bulk results, deletion, and instrumental marking. Delay automatic results and verify they cannot restore cleared or replaced lyrics or trigger stale autosaving. Edit another track without replacing the playing snapshot.
3. Replay a file; switch rapidly A→B→A; restore paused playback; and test successive radio songs on one stream handle. Confirm immediate clearing and correct track-relative radio timing.
4. Measure actual callback-to-demo delivery for pause, seek, and track changes against the 250 ms target. Compare interpolated position with sampled SDK position against the 100 ms target. Test browser visibility restoration and lost connectivity.
5. Exercise Preferences at normal/high DPI, startup errors, occupied ports, origin edits, token rotation, disable/re-enable, and two portable instances on explicitly different ports. Confirm no listener while disabled and no credential/lyric-body logging.
6. Exit foobar2000 with connected and stalled clients and measure full component shutdown against the two-second target.

The implementation and automated checks are complete; these are remaining release-validation checks, not claims of observed host behavior.
