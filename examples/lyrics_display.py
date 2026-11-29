"""Read-only terminal display for OpenLyrics v1 (Python standard library)."""
import argparse
import json
import os
import time
from urllib.error import HTTPError, URLError
from urllib.request import Request, urlopen


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", type=int, default=27636)
    args = parser.parse_args()
    token = os.environ.get("OPENLYRICS_API_TOKEN", "")
    if len(token) != 64:
        parser.error("Set OPENLYRICS_API_TOKEN to the token copied from Sharing preferences")
    base = f"http://127.0.0.1:{args.port}"
    headers = {"Authorization": f"Bearer {token}"}
    state, previous = None, None

    def read(path):
        with urlopen(Request(base + path, headers=headers), timeout=5) as response:
            return json.load(response)

    while True:
        try:
            samples = []
            for _ in range(3):
                before = time.perf_counter() * 1000
                sample = read("/v1/playback")
                after = time.perf_counter() * 1000
                samples.append((after - before, sample["server_time_ms"] - (before + after) / 2))
            offset = min(samples)[1]
            with urlopen(Request(base + "/v1/events", headers=headers), timeout=5) as stream:
                print("Connected", flush=True)
                for raw in stream:
                    line = raw.decode("utf-8").rstrip("\r\n")
                    if not line.startswith("data: "):
                        continue
                    update = json.loads(line[6:])
                    if "lyrics" in update:
                        state = update
                    elif state and (update["instance_id"], update["track_id"], update["revision"]) == (
                        state["instance_id"], state["track_id"], state["revision"]
                    ):
                        state.update(update)
                    else:
                        continue
                    timing = state["playback"]
                    position = timing["position_seconds"]
                    if position is not None and timing["state"] == "playing":
                        position += max(0, time.perf_counter() * 1000 + offset - timing["sampled_at_ms"]) / 1000
                    lines = (state.get("lyrics") or {}).get("lines", [])
                    active = [item for item in lines if position is not None and item["time_seconds"] is not None
                              and item["time_seconds"] <= position]
                    lyrics = state.get("lyrics") or {}
                    if lyrics.get("timed"):
                        active_time = active[-1]["time_seconds"] if active else None
                        text = "\n".join(item["text"] for item in active if item["time_seconds"] == active_time)
                    else:
                        text = lyrics.get("plain_text", "")
                    identity = (state["track_id"], text)
                    if identity != previous:
                        print(text or "(no active lyrics)", flush=True)
                        previous = identity
        except HTTPError as error:
            if error.code in (401, 403):
                raise SystemExit("Access denied: check the copied token and endpoint") from None
            print(f"Sharing returned HTTP {error.code}; reconnecting", flush=True)
        except (URLError, TimeoutError, ConnectionError, OSError):
            print("Disconnected; reconnecting", flush=True)
        state = None
        time.sleep(1)


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        pass
