<script lang="ts">
  import { open } from "@tauri-apps/plugin-dialog";
  import { api, errorText, onEvent, type OtaProgress, type RescueProgress, type SerialPortEntry } from "../lib/api";
  import { piano, forgetDevice } from "../lib/piano.svelte";

  let appImagePath = $state("");
  let uploadProgress = $state<OtaProgress | null>(null);
  let isUploading = $state(false);
  let isUploaded = $state(false);
  let updateUrl = $state("");
  let rescuePorts = $state<SerialPortEntry[]>([]);
  let rescuePort = $state("");
  let mergedImagePath = $state("");
  let rescueProgress = $state<RescueProgress | null>(null);
  let isFlashing = $state(false);
  let message = $state("");
  let isError = $state(false);

  function show(text: string, error: boolean) {
    message = text;
    isError = error;
  }

  async function pickFile(): Promise<string> {
    const picked = await open({ multiple: false, filters: [{ name: "Firmware", extensions: ["bin"] }] });
    return typeof picked === "string" ? picked : "";
  }

  async function pickRescueFile(): Promise<string> {
    const picked = await open({ multiple: false, filters: [{ name: "Flash files", extensions: ["json", "bin"] }] });
    return typeof picked === "string" ? picked : "";
  }

  async function upload() {
    isUploading = true;
    isUploaded = false;
    uploadProgress = null;
    show("", false);
    try {
      await api.uploadFirmware(appImagePath);
      isUploaded = true;
      show("Firmware written and checked. Restart the piano to run it.", false);
    } catch (error) {
      show(errorText(error), true);
    } finally {
      isUploading = false;
    }
  }

  async function restart(toBootloader: boolean) {
    try {
      await api.reboot(toBootloader);
    } catch (error) {
      show(errorText(error), true);
    }
    forgetDevice();
    show(toBootloader ? "Piano is in download mode: use Rescue flash." : "Piano restarts. Connect again.", false);
  }

  async function startUrlUpdate() {
    try {
      await api.updateFromUrl(updateUrl);
      show("The piano is downloading. Progress is below.", false);
    } catch (error) {
      show(errorText(error), true);
    }
  }

  async function rescue() {
    isFlashing = true;
    rescueProgress = null;
    try {
      await api.rescueFlash(rescuePort, mergedImagePath);
      show("Rescue flash done. The piano restarts with the new firmware.", false);
    } catch (error) {
      show(errorText(error), true);
    } finally {
      isFlashing = false;
    }
  }

  function percent(done: number, total: number): number {
    return total > 0 ? Math.round((done * 100) / total) : 0;
  }

  $effect(() => {
    updateUrl = String(piano.settings?.ota_url ?? "");
  });

  $effect(() => {
    api.listSerialPorts().then((ports) => {
      rescuePorts = ports;
      rescuePort = ports.find((port) => port.is_uart_bridge)?.path ?? ports[0]?.path ?? "";
    });
    const stopOta = onEvent<OtaProgress>("ota-progress", (progress) => (uploadProgress = progress));
    const stopRescue = onEvent<RescueProgress>("rescue-progress", (progress) => (rescueProgress = progress));
    return () => {
      stopOta.then((unlisten) => unlisten());
      stopRescue.then((unlisten) => unlisten());
    };
  });
</script>

{#if message}<p class:error={isError}>{isError ? "🔴" : "🟢"} {message}</p>{/if}

<div class="panel">
  <h2>Update over {piano.transport ? piano.transport.toUpperCase() : "the link"}</h2>
  {#if piano.deviceInfo}
    <p class="dim">Running {String(piano.deviceInfo.firmware)} from {String(piano.deviceInfo.partition)}.
      {piano.deviceInfo.is_pending_verify ? "🟡 On trial boot: it keeps itself only if its self-test passes." : ""}</p>
  {/if}
  <p class="dim">Pick the app image: firmware/build/piano64.bin. The old firmware stays as a backup until the new one passes its self-test.</p>
  <div class="row">
    <button onclick={async () => (appImagePath = await pickFile())}>Choose .bin</button>
    <span class="mono">{appImagePath || "no file"}</span>
  </div>
  <div class="row" style="margin-top: 8px">
    <button class="primary" disabled={!piano.isConnected || !appImagePath || isUploading} onclick={upload}>Upload</button>
    <button disabled={!isUploaded} onclick={() => restart(false)}>Restart now</button>
  </div>
  {#if uploadProgress}
    <progress max="100" value={percent(uploadProgress.sent_bytes, uploadProgress.total_bytes)}></progress>
    <div class="dim">{Math.round(uploadProgress.sent_bytes / 1024)} / {Math.round(uploadProgress.total_bytes / 1024)} KB, {uploadProgress.resend_count} resends</div>
  {/if}
</div>

<div class="panel">
  <h2>Update from a URL (the piano downloads it over WiFi)</h2>
  <div class="row">
    <input style="flex: 1" placeholder="https://.../piano64.bin (empty = the saved one)" bind:value={updateUrl} />
    <button class="primary" disabled={!piano.isConnected} onclick={startUrlUpdate}>Start</button>
    <button disabled={!piano.isConnected} onclick={() => api.abortUpdate()}>Stop</button>
  </div>
  {#if piano.otaStatus}
    <p>
      {piano.otaStatus.state === "failed" ? "🔴" : piano.otaStatus.state === "ready" ? "🟢" : "🟡"}
      {piano.otaStatus.state} ({piano.otaStatus.source}): {piano.otaStatus.message}
    </p>
    {#if piano.otaStatus.total_bytes > 0}
      <progress max="100" value={percent(piano.otaStatus.received_bytes, piano.otaStatus.total_bytes)}></progress>
    {/if}
    {#if piano.otaStatus.state === "ready"}<button onclick={() => restart(false)}>Restart now</button>{/if}
  {/if}
</div>

<div class="panel">
  <h2>Rescue flash</h2>
  <p class="dim">When the piano no longer starts. Use the board's UART port.
    Pick <span class="mono">firmware/build/flasher_args.json</span> to keep the saved settings,
    or a merged .bin (<span class="mono">idf.py merge-bin</span>): 🟡 that one also resets the settings.</p>
  <div class="row">
    <select bind:value={rescuePort}>
      {#each rescuePorts as port (port.path)}<option value={port.path}>{port.path} {port.is_uart_bridge ? "(UART)" : ""}</option>{/each}
    </select>
    <button onclick={async () => (mergedImagePath = await pickRescueFile())}>Choose flasher_args.json or .bin</button>
    <span class="mono">{mergedImagePath || "no file"}</span>
  </div>
  <div class="row" style="margin-top: 8px">
    <button class="danger" disabled={!rescuePort || !mergedImagePath || isFlashing} onclick={rescue}>Flash</button>
    <button disabled={!piano.isConnected} onclick={() => restart(true)}>Restart piano into download mode</button>
  </div>
  {#if rescueProgress}<progress max="100" value={percent(rescueProgress.done_bytes, rescueProgress.total_bytes)}></progress>{/if}
</div>
