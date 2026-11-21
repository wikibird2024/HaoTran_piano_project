<script lang="ts">
  import { api, errorText, type Json } from "../lib/api";
  import { piano } from "../lib/piano.svelte";

  const POLL_MS = 1000;
  let stats = $state<Json | null>(null);
  let errorMessage = $state("");

  type Check = { label: string; shown: string; light: "🟢" | "🟡" | "🔴" | "⚪"; meaning: string };

  function number(name: string): number {
    return Number(stats?.[name] ?? NaN);
  }

  const checks = $derived.by((): Check[] => {
    if (!stats) return [];
    const periodUs = number("scan_period_us");
    const scanMaxUs = number("scan_max_us");
    const load = number("sound_load_percent");
    const heapKb = Math.round(number("heap_free_bytes") / 1024);
    const level = String(stats.power_level);
    return [
      { label: "Key scan time (max)", shown: `${scanMaxUs} of ${periodUs} us`, light: scanMaxUs < periodUs * 0.5 ? "🟢" : scanMaxUs < periodUs ? "🟡" : "🔴", meaning: "must stay well under the scan period" },
      { label: "Late scans", shown: String(stats.scan_late_count), light: number("scan_late_count") === 0 ? "🟢" : "🟡", meaning: "a scan started late: velocity gets less exact" },
      { label: "Dropped key inputs", shown: String(stats.router_dropped), light: number("router_dropped") === 0 ? "🟢" : "🔴", meaning: "a lost note: the router queue was full" },
      { label: "Sound engine load", shown: `${load}%`, light: !stats.sound_running ? "⚪" : load < 70 ? "🟢" : load < 90 ? "🟡" : "🔴", meaning: "over 100% the sound breaks up" },
      { label: "Sound out of memory", shown: String(stats.sound_out_of_memory), light: number("sound_out_of_memory") === 0 ? "🟢" : "🔴", meaning: "AMY could not get memory for a voice" },
      { label: "Free internal RAM", shown: `${heapKb} KB`, light: heapKb > 40 ? "🟢" : heapKb > 15 ? "🟡" : "🔴", meaning: "WiFi, BLE and USB need it" },
      { label: "Power", shown: `${stats.power_source}, ${level}${stats.power_source === "battery" ? `, ${stats.battery_percent}% (${stats.battery_mv} mV)` : ""}`, light: level === "ok" ? "🟢" : level === "low" ? "🟡" : "🔴", meaning: "" },
      { label: "Link errors (this link)", shown: `${stats.link_crc_errors} CRC, ${stats.link_framing_errors} framing`, light: number("link_crc_errors") + number("link_framing_errors") === 0 ? "🟢" : "🟡", meaning: "a few are fine: the PC resends" },
    ];
  });

  $effect(() => {
    if (!piano.isConnected) return;
    const poll = async () => {
      try {
        stats = await api.getStats();
        errorMessage = "";
      } catch (error) {
        errorMessage = errorText(error);
      }
    };
    poll();
    const timer = setInterval(poll, POLL_MS);
    return () => clearInterval(timer);
  });
</script>

{#if !piano.isConnected}
  <p class="dim">Connect to a piano first.</p>
{:else}
  <div class="panel">
    <h2>Health</h2>
    <table>
      <tbody>
        {#each checks as check (check.label)}
          <tr><td>{check.light}</td><td>{check.label}</td><td class="mono">{check.shown}</td><td class="dim">{check.meaning}</td></tr>
        {/each}
      </tbody>
    </table>
  </div>
  {#if stats}
    <div class="panel">
      <h2>All numbers</h2>
      <table class="mono">
        <tbody>
          {#each Object.entries(stats) as [name, shown] (name)}<tr><th>{name}</th><td>{String(shown)}</td></tr>{/each}
        </tbody>
      </table>
    </div>
  {/if}
{/if}
{#if errorMessage}<p class="error">🔴 {errorMessage}</p>{/if}
