<script lang="ts">
  import { api, errorText, onEvent } from "./lib/api";
  import { piano, addKey, addLog, addPanic, applyBoardStatus } from "./lib/piano.svelte";
  import ConnectPage from "./pages/ConnectPage.svelte";
  import FirmwarePage from "./pages/FirmwarePage.svelte";
  import LivePage from "./pages/LivePage.svelte";
  import LogsPage from "./pages/LogsPage.svelte";
  import SettingsPage from "./pages/SettingsPage.svelte";
  import StatsPage from "./pages/StatsPage.svelte";

  const PAGES = [
    { name: "Connect", page: ConnectPage },
    { name: "Live", page: LivePage },
    { name: "Logs", page: LogsPage },
    { name: "Settings", page: SettingsPage },
    { name: "Firmware", page: FirmwarePage },
    { name: "Health", page: StatsPage },
  ];
  let pageName = $state("Connect");
  const Current = $derived(PAGES.find((entry) => entry.name === pageName)?.page ?? ConnectPage);

  let stopText = $state("");

  /* STOP ALL skips the job queue. It needs a working link: it is not a power switch. */
  async function stopAll() {
    try {
      const report = await api.stopAll();
      stopText = report.text;
    } catch (error) {
      stopText = errorText(error);
    }
    addLog(`STOP ALL: ${stopText}`);
  }

  $effect(() => {
    const stops = [
      onEvent("board:state", applyBoardStatus),
      onEvent("board:log", (batch) => batch.lines.forEach((line) => addLog(line, batch.source))),
      onEvent("board:panic", addPanic),
      onEvent("board:key", addKey),
      onEvent("board:ota-status", (status) => (piano.otaStatus = status)),
    ];
    api.boardState().then(applyBoardStatus);
    api.defaultFirmwareElf().then((elfPath) => (piano.firmwareElfPath ||= elfPath ?? ""));
    return () => {
      stops.forEach((stop) => stop.then((unlisten) => unlisten()));
    };
  });
</script>

<header>
  <strong>Piano64</strong>
  <nav>
    {#each PAGES as entry (entry.name)}
      <button class:active={pageName === entry.name} onclick={() => (pageName = entry.name)}>{entry.name}</button>
    {/each}
  </nav>
  <span class="status">
    {#if piano.isConnected}🟢 {String(piano.deviceInfo?.name ?? "")} over {piano.transport.toUpperCase()}
      {#if piano.board?.job_name}· {piano.board.job_name}…{/if}
    {:else if piano.board?.state === "reconnecting"}🟡 link lost, trying again
    {:else if piano.board?.state === "connecting"}🟡 connecting
    {:else}⚪ not connected{/if}
  </span>
  <button class="stop" title="Cancels the running job, drops the queue, stops an update and silences the piano. Needs a working link: it is not a power switch." onclick={stopAll}>STOP ALL</button>
</header>
{#if stopText}<div class="stop-text">{stopText} <button onclick={() => (stopText = "")}>OK</button></div>{/if}
<main>
  <Current />
</main>

<style>
  header { display: flex; align-items: center; gap: 16px; padding: 10px 16px; background: var(--panel); border-bottom: 1px solid var(--line); }
  nav { display: flex; gap: 4px; flex: 1; }
  nav button { border-color: transparent; background: transparent; }
  nav button.active { background: var(--panel-raised); border-color: var(--line); color: var(--accent); }
  .status { color: var(--dim); }
  .stop { background: #b3261e; border-color: #b3261e; color: #fff; font-weight: bold; }
  .stop-text { padding: 8px 16px; background: var(--panel-raised); border-bottom: 1px solid var(--line); }
  main { padding: 16px; max-width: 1200px; margin: 0 auto; }
</style>
