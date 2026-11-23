<script lang="ts">
  import VelocityCurve from "../components/VelocityCurve.svelte";
  import { api, errorText, type Json } from "../lib/api";
  import { piano } from "../lib/piano.svelte";
  import { FIELDS, GROUPS } from "../lib/settingsFields";

  let draft = $state<Json>({});
  let message = $state("");
  let isError = $state(false);
  let wifiSsid = $state("");
  let wifiPassword = $state("");

  $effect(() => {
    if (piano.settings) {
      draft = { ...piano.settings };
      wifiSsid = String(piano.settings.wifi_ssid ?? "");
    }
  });

  const changedFields = $derived(FIELDS.filter((field) => piano.settings && draft[field.name] !== piano.settings[field.name]));

  function show(text: string, error: boolean) {
    message = text;
    isError = error;
  }

  async function reload() {
    piano.settings = await api.getSettings();
    show("Loaded from the piano.", false);
  }

  async function save() {
    const change: Json = {};
    for (const field of changedFields) {
      change[field.name] = field.kind === "number" ? Number(draft[field.name]) : draft[field.name];
    }
    /* Named before the await: once the piano answers, nothing differs any more. */
    const changedNames = Object.keys(change);
    try {
      piano.settings = await api.setSettings(change);
      show(`Saved ${changedNames.length === 0 ? "nothing (no change)" : changedNames.join(", ")}.`, false);
    } catch (error) {
      show(errorText(error), true);
    }
  }

  async function saveWifi() {
    try {
      await api.setWifi(wifiSsid, wifiPassword);
      wifiPassword = "";
      piano.settings = await api.getSettings();
      show("WiFi saved on the piano. It is only used for updates.", false);
    } catch (error) {
      show(errorText(error), true);
    }
  }
</script>

{#if !piano.settings}
  <p class="dim">Connect to a piano first.</p>
{:else}
  <div class="row" style="margin-bottom: 12px">
    <button class="primary" disabled={changedFields.length === 0} onclick={save}>Save {changedFields.length || ""} change{changedFields.length === 1 ? "" : "s"}</button>
    <button onclick={reload}>Reload</button>
    {#if message}<span class:error={isError} class:dim={!isError}>{isError ? "🔴" : "🟢"} {message}</span>{/if}
  </div>

  <div class="grid">
    {#each GROUPS as group (group)}
      <div class="panel">
        <h2>{group}</h2>
        {#each FIELDS.filter((field) => field.group === group) as field (field.name)}
          <label class="field" class:changed={changedFields.includes(field)}>
            <span>{field.label}{field.unit ? ` (${field.unit})` : ""}</span>
            {#if field.kind === "choice"}
              <select bind:value={draft[field.name]}>
                {#each field.choices ?? [] as choice (choice)}<option value={choice}>{choice}</option>{/each}
              </select>
            {:else if field.kind === "bool"}
              <input type="checkbox" bind:checked={draft[field.name] as boolean} />
            {:else if field.kind === "number"}
              <input type="number" min={field.min} max={field.max} bind:value={draft[field.name]} />
            {:else}
              <input type="text" maxlength={field.max} bind:value={draft[field.name]} />
            {/if}
            {#if field.help}<small class="dim">{field.help}</small>{/if}
          </label>
        {/each}
        {#if group === "Keys"}
          <VelocityCurve fastUs={Number(draft.velocity_fast_us)} slowUs={Number(draft.velocity_slow_us)} curve={String(draft.velocity_curve)} />
        {/if}
      </div>
    {/each}

    <div class="panel">
      <h2>WiFi (for updates only)</h2>
      <label class="field"><span>Network name</span><input bind:value={wifiSsid} /></label>
      <label class="field">
        <span>Password {piano.settings.has_wifi_password ? "(saved, type to change)" : ""}</span>
        <input type="password" bind:value={wifiPassword} />
      </label>
      <button disabled={!wifiSsid} onclick={saveWifi}>Save WiFi</button>
    </div>
  </div>
{/if}

<style>
  .grid { display: grid; grid-template-columns: repeat(auto-fill, minmax(320px, 1fr)); gap: 16px; align-items: start; }
  .grid .panel { margin: 0; }
  .field { display: grid; gap: 4px; margin-bottom: 10px; }
  .field.changed span { color: var(--accent); }
</style>
