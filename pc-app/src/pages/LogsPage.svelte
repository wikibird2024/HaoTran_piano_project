<script lang="ts">
  import { piano } from "../lib/piano.svelte";

  let filterText = $state("");
  let isPaused = $state(false);
  let frozen = $state<typeof piano.logs>([]);
  // ESP-IDF colours its log lines; the codes are noise here.
  const COLOR_CODES = /\x1b\[[0-9;]*m/g;

  const shown = $derived.by(() => {
    const lines = isPaused ? frozen : piano.logs;
    const wanted = filterText.trim().toLowerCase();
    const matching = wanted ? lines.filter((line) => line.text.toLowerCase().includes(wanted)) : lines;
    return [...matching].reverse(); /* newest on top */
  });

  function togglePause() {
    frozen = [...piano.logs];
    isPaused = !isPaused;
  }

  function levelOf(text: string): string {
    const clean = text.replace(COLOR_CODES, "");
    return clean.startsWith("E ") ? "bad" : clean.startsWith("W ") ? "warn" : "";
  }

  async function copyAll() {
    await navigator.clipboard.writeText([...shown].reverse().map((line) => `${line.time} ${line.text.replace(COLOR_CODES, "")}`).join("\n"));
  }
</script>

<div class="panel">
  <div class="row">
    <h2 style="margin: 0; flex: 1">Firmware log</h2>
    <input placeholder="filter" bind:value={filterText} />
    <button onclick={togglePause}>{isPaused ? "Go on" : "Pause"}</button>
    <button onclick={copyAll}>Copy</button>
    <button onclick={() => (piano.logs.length = 0)}>Clear</button>
  </div>
  <div class="log mono">
    {#each shown as line, index (index)}
      <div class={levelOf(line.text)}><span class="dim">{line.time}</span> {line.text.replace(COLOR_CODES, "")}</div>
    {:else}
      <div class="dim">No log lines yet. They come while the app is connected.</div>
    {/each}
  </div>
</div>

<style>
  .log { height: 560px; overflow-y: auto; margin-top: 12px; white-space: pre-wrap; }
  .bad { color: var(--bad); }
  .warn { color: var(--warn); }
</style>
