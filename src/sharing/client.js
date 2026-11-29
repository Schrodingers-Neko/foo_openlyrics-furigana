// Reusable browser client. All lyric content remains data; rendering is the caller's responsibility.
export class LyricsClient extends EventTarget {
  constructor(base, token, {fetcher = fetch, eventSource = EventSource, now = () => performance.now()} = {}) {
    super();
    this.base = base.replace(/\/$/, "");
    this.token = token;
    this.fetcher = fetcher;
    this.eventSource = eventSource;
    this.now = now;
    this.state = null;
    this.clockOffset = 0;
    this.clockInstance = null;
    this.lastFresh = -Infinity;
    this.lastPosition = null;
    this.generation = 0;
  }
  async read(path) {
    const response = await this.fetcher(`${this.base}${path}`, {
      headers: {Authorization: `Bearer ${this.token}`}, cache: "no-store", credentials: "omit"
    });
    if (!response.ok) throw new Error(`Sharing request failed (${response.status})`);
    return response.json();
  }
  async calibrate() {
    const generation = this.generation;
    let best = null;
    for (let i = 0; i < 3; ++i) {
      const before = this.now();
      const sample = await this.read("/v1/playback");
      const after = this.now();
      if (!best || best.instance !== sample.instance_id || after - before < best.rtt) best = {
        rtt: after - before, offset: sample.server_time_ms - (before + after) / 2,
        instance: sample.instance_id
      };
    }
    if (generation !== this.generation) return;
    this.clockOffset = best.offset;
    this.clockInstance = best.instance;
  }
  async connect() {
    this.disconnect();
    const generation = this.generation;
    // EventSource owns retries, including when the listener is temporarily disabled.
    // Until calibration succeeds, render the sampled position without interpolation.
    await this.calibrate().catch(() => {});
    if (generation !== this.generation) return;
    const stream = new this.eventSource(`${this.base}/v1/events?access_token=${encodeURIComponent(this.token)}`);
    this.stream = stream;
    stream.addEventListener("snapshot", event => {
      if (this.stream !== stream) return;
      this.accept(JSON.parse(event.data));
      if (this.state && this.clockInstance !== this.state.instance_id) this.calibrate().catch(() => {});
    });
    stream.addEventListener("playback", event => {
      if (this.stream !== stream) return;
      this.accept(JSON.parse(event.data), true);
    });
    stream.onopen = () => {
      if (this.stream !== stream) return;
      this.dispatchEvent(new CustomEvent("connection", {detail: "Connected"}));
      this.calibrate().catch(() => {});
    };
    stream.onerror = () => {
      if (this.stream !== stream) return;
      this.dispatchEvent(new CustomEvent("connection", {detail: "Disconnected — reconnecting"}));
    };
  }
  accept(sample, playbackOnly = false) {
    if (!sample || sample.api_version !== 1 || !sample.playback) return;
    if (playbackOnly) {
      if (!this.state || this.state.instance_id !== sample.instance_id || this.state.track_id !== sample.track_id
          || this.state.revision !== sample.revision || sample.sequence < this.state.sequence) return;
      this.state = {...this.state, ...sample};
    } else {
      if (this.state?.instance_id === sample.instance_id && sample.sequence < this.state.sequence) return;
      this.state = sample;
    }
    this.lastFresh = this.now();
    this.lastPosition = sample.playback.position_seconds;
    this.dispatchEvent(new CustomEvent("state", {detail: this.state}));
  }
  stale() { return this.now() - this.lastFresh >= 3000; }
  position() {
    const timing = this.state?.playback;
    if (!timing || timing.position_seconds == null) return null;
    if (this.stale()) return this.lastPosition;
    let position = timing.position_seconds;
    if (timing.state === "playing" && this.clockInstance === this.state.instance_id)
      position += Math.max(0, this.now() + this.clockOffset - timing.sampled_at_ms) / 1000;
    const duration = this.state.track?.duration_seconds;
    this.lastPosition = Math.max(0, duration == null ? position : Math.min(position, duration));
    return this.lastPosition;
  }
  async refresh() {
    const generation = this.generation;
    await this.calibrate();
    const snapshot = await this.read("/v1/current-lyrics");
    if (generation === this.generation) this.accept(snapshot);
  }
  disconnect() {
    ++this.generation;
    if (this.stream) this.stream.close();
    this.stream = null;
  }
}

export function activeLine(lines, position) {
  if (position == null) return -1;
  let active = -1;
  for (let i = 0; i < lines.length; ++i) {
    if (lines[i].time_seconds != null && lines[i].time_seconds <= position) active = i;
  }
  return active;
}

export function renderLine(document, line, readingsVisible = true) {
  const node = document.createElement("p");
  node.className = "line";
  let cursor = 0;
  for (const span of readingsVisible ? line.furigana : []) {
    if (!Number.isInteger(span.start) || !Number.isInteger(span.length) || span.start < cursor || span.length <= 0
        || span.start + span.length > line.text.length) continue;
    node.append(document.createTextNode(line.text.slice(cursor, span.start)));
    const ruby = document.createElement("ruby");
    ruby.append(document.createTextNode(line.text.slice(span.start, span.start + span.length)));
    const reading = document.createElement("rt");
    reading.textContent = span.reading;
    ruby.append(reading); node.append(ruby);
    cursor = span.start + span.length;
  }
  node.append(document.createTextNode(line.text.slice(cursor)));
  return node;
}
