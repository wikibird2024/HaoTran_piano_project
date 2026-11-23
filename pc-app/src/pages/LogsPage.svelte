<script lang="ts">
  import { api, errorText, type SerialPortEntry } from "../lib/api";
  import { piano, addLog } from "../lib/piano.svelte";
  import PanicCard from "../lib/PanicCard.svelte";

  // The DevKit "UART" port: ESP-IDF prints a crash only there, not on the link.
  const OTHER_PORT = "other";
  let ports = $state<SerialPortEntry[]>([]);
  let chosenPort = $state("");
  let otherPortPath = $state("/tmp/piano64-console"); /* `just fake-piano` */
  let consolePort = $state<string | null>(null);

  async function findPorts() {
    ports = await api.listSerialPorts();
    consolePort = await api.consolePort();
    chosenPort ||= ports.find((port) => port.is_uart_bridge)?.path ?? OTHER_PORT;
  }

  async function openConsole() {
    const port = chosenPort === OTHER_PORT ? otherPortPath.trim() : chosenPort;
    try {
      await api.openConsolePort(port);
      consolePort = port;
      addLog(`reading the UART port ${port}`);
    } catch (error) {
      addLog(`UART port: ${errorText(error)}`);
    }
  }

  async function closeConsole() {
    await api.closeConsolePort();
    consolePort = null;
  }

  $effect(() => {
    findPorts();
  });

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
    <strong>UART port</strong>
    {#if consolePort}
      <span class="dim">reading {consolePort}</span>
      <button onclick={closeConsole}>Close</button>
    {:else}
      <select bind:value={chosenPort}>
        {#each ports as port (port.path)}
          <option value={port.path}>{port.path} {port.description}</option>
        {/each}
        <option value={OTHER_PORT}>Other path…</option>
      </select>
      {#if chosenPort === OTHER_PORT}<input bind:value={otherPortPath} />{/if}
      <button onclick={openConsole}>Open</button>
      <button onclick={findPorts}>Refresh</button>
    {/if}
  </div>
  <div class="row" style="margin-top: 8px">
    <strong>Firmware ELF</strong>
    <input class="mono" style="flex: 1" placeholder="firmware/build/piano64.elf" bind:value={piano.firmwareElfPath} />
  </div>
  {#each piano.panics as panic, index (index)}
    <PanicCard {panic} />
  {/each}
</div>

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
      <div class={levelOf(line.text)}><span class="dim">{line.time}</span> {#if line.source === "console"}<span class="tag">UART</span>{/if}{line.text.replace(COLOR_CODES, "")}</div>
    {:else}
      <div class="dim">No log lines yet. They come while the app is connected.</div>
    {/each}
  </div>
</div>

<style>
  .log { height: 560px; overflow-y: auto; margin-top: 12px; white-space: pre-wrap; }
  .bad { color: var(--bad); }
  .warn { color: var(--warn); }
  .tag { color: var(--accent); margin-right: 1ch; }
</style>
