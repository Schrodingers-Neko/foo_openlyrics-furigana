import {LyricsClient, activeLine, renderLine} from "/client.js";

const token = new URLSearchParams(location.hash.slice(1)).get("token");
history.replaceState(null, "", location.pathname);
const connection = document.querySelector("#connection");
const status = document.querySelector("#status");
const lyrics = document.querySelector("#lyrics");
const reducedMotion = matchMedia("(prefers-reduced-motion: reduce)").matches;
let renderedRevision = null;
let renderedInstance = null;
let previousActive = -1;

if (!token || token.length !== 64) {
  connection.textContent = "Connection details needed";
  status.textContent = "Open this display using the demo link in Preferences → OpenLyrics → Sharing.";
} else {
  const client = new LyricsClient(location.origin, token);
  client.addEventListener("connection", event => { connection.textContent = event.detail; });
  client.addEventListener("state", ({detail: state}) => {
    if (state.revision === renderedRevision && state.instance_id === renderedInstance) return;
    renderedRevision = state.revision;
    renderedInstance = state.instance_id;
    previousActive = -1;
    document.querySelector("#title").textContent = state.track?.title || "Current lyrics";
    document.querySelector("#artist").textContent = state.track?.artist || "";
    const labels = {
      waiting_metadata: "Waiting for stream track information", searching: "Searching for lyrics…",
      not_found: "No lyrics found", skipped: "Automatic search restricted", unavailable: "Lyrics unavailable"
    };
    status.textContent = !state.track ? "Waiting for playback" : state.lyrics?.status === "ready"
      ? state.lyrics.timed ? "" : "Untimed lyrics" : labels[state.lyrics?.status] || "Lyrics unavailable";
    if (state.lyrics?.reason) status.textContent += ` (${state.lyrics.reason.replaceAll("_", " ")})`;
    lyrics.replaceChildren(...(state.lyrics?.lines || []).map(line => renderLine(document, line, state.display.furigana_enabled)));
  });
  function frame() {
    const state = client.state;
    const active = activeLine(state?.lyrics?.lines || [], client.position());
    connection.classList.toggle("stale", client.stale());
    if (active !== previousActive) {
      const activeTime = active >= 0 ? state.lyrics.lines[active].time_seconds : null;
      [...lyrics.children].forEach((node, index) => {
        const concurrent = active >= 0 && state.lyrics.lines[index].time_seconds === activeTime;
        node.classList.toggle("active", concurrent);
        node.classList.toggle("past", active >= 0 && index < active && !concurrent);
      });
      if (active >= 0) lyrics.children[active]?.scrollIntoView({block: "center", behavior: reducedMotion ? "instant" : "smooth"});
      previousActive = active;
    }
    requestAnimationFrame(frame);
  }
  client.connect().catch(() => {
    connection.textContent = "Cannot connect";
    status.textContent = "Check that sharing is enabled and open a fresh demo link from Preferences.";
  });
  document.addEventListener("visibilitychange", () => {
    if (!document.hidden) client.refresh().catch(() => {});
  });
  addEventListener("pagehide", () => client.disconnect());
  requestAnimationFrame(frame);
}
