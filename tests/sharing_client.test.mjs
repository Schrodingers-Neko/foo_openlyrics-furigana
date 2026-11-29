import test from "node:test";
import assert from "node:assert/strict";
import {LyricsClient, activeLine, renderLine} from "../src/sharing/client.js";

function fixture() {
  let time = 1000;
  const client = new LyricsClient("http://127.0.0.1:1", "test", {
    now: () => time, eventSource: class {}, fetcher: async () => { throw Error("unused"); }
  });
  client.clockOffset = 100;
  client.clockInstance = "one";
  const sample = {api_version: 1, instance_id: "one", track_id: "one:1", sequence: 1, revision: 1,
    track: {duration_seconds: 30}, playback: {state: "playing", position_seconds: 5, sampled_at_ms: 1100}};
  return {client, sample, tick: delta => { time += delta; }};
}
test("interpolates monotonic time, retains pause position, and freezes stale playback", () => {
  const {client, sample, tick} = fixture();
  client.accept(sample);
  tick(500); assert.equal(client.position(), 5.5);
  client.accept({...sample, sequence: 2, playback: {...sample.playback, state: "paused", position_seconds: 8}});
  tick(500); assert.equal(client.position(), 8);
  client.accept({...sample, sequence: 3, playback: {...sample.playback, position_seconds: 10, sampled_at_ms: 2100}});
  tick(500); assert.equal(client.position(), 10.5);
  tick(3000); assert.equal(client.position(), 10.5); assert.equal(client.stale(), true);
});
test("rejects mismatched playback and resets for a new instance", () => {
  const {client, sample} = fixture(); client.accept(sample);
  client.accept({...sample, track_id: "other", sequence: 9}, true);
  assert.equal(client.state.sequence, 1);
  client.accept({...sample, revision: 2, sequence: 9}, true);
  assert.equal(client.state.sequence, 1);
  client.accept({...sample, instance_id: "two", track_id: "two:1", sequence: 0});
  assert.equal(client.state.instance_id, "two");
});
test("calibrates from the lowest round-trip sample without a wall clock", async () => {
  const {client, tick} = fixture();
  let time = 1000, count = 0;
  client.now = () => time;
  client.fetcher = async () => {
    const before = time; const delay = [30, 10, 20][count++]; time += delay;
    return {ok: true, json: async () => ({instance_id: "one", server_time_ms: before + delay / 2 + 500})};
  };
  await client.calibrate(); assert.equal(client.clockOffset, 500); assert.equal(count, 3);
});
test("timed blanks, boundaries, concurrent lines, and untimed lyrics", () => {
  const lines = [{time_seconds: 1}, {time_seconds: 2, text: ""}, {time_seconds: 2}, {time_seconds: null}];
  assert.equal(activeLine(lines, .9), -1);
  assert.equal(activeLine(lines, 1), 0);
  assert.equal(activeLine(lines, 2), 2);
  assert.equal(activeLine(lines, 100), 2);
  assert.equal(activeLine([{time_seconds: null}], 10), -1);
});
test("renders UTF-16 ruby spans and malicious text as text nodes", () => {
  const document = {
    createTextNode: text => ({type: "text", text}),
    createElement: tag => ({tag, children: [], append(...nodes) {this.children.push(...nodes);}})
  };
  const line = {text: "😀日<script>", furigana: [{start: 2, length: 1, reading: "ひ"}]};
  const node = renderLine(document, line);
  assert.equal(node.children[0].text, "😀");
  assert.equal(node.children[1].tag, "ruby");
  assert.equal(node.children[2].text, "<script>");
  assert.equal(renderLine(document, line, false).children[0].text, line.text);
});
test("starts EventSource retries even when initial calibration cannot reach the listener", async () => {
  const {client, sample, tick} = fixture();
  let stream;
  client.eventSource = class {
    constructor() { stream = this; }
    addEventListener() {}
    close() { this.closed = true; }
  };
  client.clockInstance = null;
  await client.connect();
  assert.ok(stream);
  client.accept(sample); tick(500);
  assert.equal(client.position(), 5);
  client.disconnect(); assert.equal(stream.closed, true);
});
