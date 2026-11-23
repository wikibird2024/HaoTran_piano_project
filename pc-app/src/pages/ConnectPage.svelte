<script lang="ts">
  import { api, errorText, type BleDeviceEntry, type SerialPortEntry } from "../lib/api";
  import { piano, addLog, forgetDevice } from "../lib/piano.svelte";

  let serialPorts = $state<SerialPortEntry[]>([]);
  let bleDevices = $state<BleDeviceEntry[]>([]);
  let isBusy = $state(false);
  let isScanning = $state(false);
  let errorMessage = $state("");
  /* For ports the list cannot see, e.g. the fake piano (`just fake-piano`). */
  let otherPortPath = $state("/tmp/piano64");

  async function refreshPorts() {
    serialPorts = await api.listSerialPorts();
  }

  async function scan() {
    isScanning = true;
    errorMessage = "";
    try {
      bleDevices = await api.scanBle();
    } catch (error) {
      errorMessage = errorText(error);
    } finally {
      isScanning = false;
    }
  }

  async function connect(transport: "usb" | "ble", target: string) {
    isBusy = true;
    errorMessage = "";
    try {
      piano.deviceInfo = transport === "usb" ? await api.connectSerial(target) : await api.connectBle(target);
      addLog(`connected over ${transport.toUpperCase()} to ${String(piano.deviceInfo.name)}`);
    } catch (error) {
      errorMessage = errorText(error);
    } finally {
      isBusy = false;
    }
  }

  async function disconnect() {
    await api.disconnect();
    forgetDevice();
  }

  $effect(() => {
    refreshPorts();
  });
</script>

{#if piano.isConnected && piano.deviceInfo}
  <div class="panel">
    <h2>Connected over {piano.transport.toUpperCase()}</h2>
    <table>
      <tbody>
        {#each Object.entries(piano.deviceInfo) as [name, shown] (name)}
          <tr><th>{name}</th><td class="mono">{String(shown)}</td></tr>
        {/each}
      </tbody>
    </table>
    <div class="row" style="margin-top: 12px"><button onclick={disconnect}>Disconnect</button></div>
  </div>
{:else}
  <div class="panel">
    <h2>USB</h2>
    <p class="dim">Use the board's native USB port. The "UART" port is for logs and rescue flashing.</p>
    <div class="row"><button onclick={refreshPorts}>Refresh</button></div>
    <table style="margin-top: 8px">
      <tbody>
        {#each serialPorts as port (port.path)}
          <tr>
            <td class="mono">{port.path}</td>
            <td>{port.description}</td>
            <td>{port.is_piano ? "🟢 Piano64" : port.is_uart_bridge ? "UART bridge" : ""}</td>
            <td><button class="primary" disabled={isBusy} onclick={() => connect("usb", port.path)}>Connect</button></td>
          </tr>
        {:else}
          <tr><td class="dim">No USB serial port found.</td></tr>
        {/each}
      </tbody>
    </table>
    <div class="row" style="margin-top: 8px">
      <span class="dim">Other port path:</span>
      <input class="mono" bind:value={otherPortPath} />
      <button disabled={isBusy || !otherPortPath} onclick={() => connect("usb", otherPortPath)}>Connect</button>
    </div>
  </div>

  <div class="panel">
    <h2>Bluetooth</h2>
    <p class="dim">The first time, your PC asks for the 6-digit code shown on the piano screen.</p>
    <div class="row"><button disabled={isScanning} onclick={scan}>{isScanning ? "Scanning..." : "Scan"}</button></div>
    <table style="margin-top: 8px">
      <tbody>
        {#each bleDevices as device (device.address)}
          <tr>
            <td>{device.name}</td>
            <td class="mono">{device.address}</td>
            <td><button class="primary" disabled={isBusy} onclick={() => connect("ble", device.address)}>Connect</button></td>
          </tr>
        {/each}
      </tbody>
    </table>
  </div>
{/if}
{#if errorMessage}<p class="error">🔴 {errorMessage}</p>{/if}
