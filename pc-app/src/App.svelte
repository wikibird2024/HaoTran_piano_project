<script lang="ts">
  import { onPianoEvent } from "./lib/api";
  import { piano, addKey, addLog, forgetDevice } from "./lib/piano.svelte";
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

  $effect(() => {
    const stop = onPianoEvent((event) => {
      if (event.kind === "Log") addLog(event.data);
      else if (event.kind === "Key") addKey(event.data);
      else if (event.kind === "OtaStatus") piano.otaStatus = event.data;
      else if (event.kind === "Disconnected") {
        addLog("link closed");
        forgetDevice();
      }
    });
    return () => {
      stop.then((unlisten) => unlisten());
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
    {#if piano.isConnected}🟢 {String(piano.deviceInfo?.name ?? "")} over {piano.transport.toUpperCase()}{:else}⚪ not connected{/if}
  </span>
</header>
<main>
  <Current />
</main>

<style>
  header { display: flex; align-items: center; gap: 16px; padding: 10px 16px; background: var(--panel); border-bottom: 1px solid var(--line); }
  nav { display: flex; gap: 4px; flex: 1; }
  nav button { border-color: transparent; background: transparent; }
  nav button.active { background: var(--panel-raised); border-color: var(--line); color: var(--accent); }
  .status { color: var(--dim); }
  main { padding: 16px; max-width: 1200px; margin: 0 auto; }
</style>
