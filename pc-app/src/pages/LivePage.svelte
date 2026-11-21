<script lang="ts">
  import KeyStrip from "../components/KeyStrip.svelte";
  import { api, errorText, noteName, onEvent, type MidiMessage } from "../lib/api";
  import { piano } from "../lib/piano.svelte";

  const MIDI_LINES_MAX = 30;
  let errorMessage = $state("");
  let midiInputs = $state<string[]>([]);
  let chosenInput = $state("");
  let isListening = $state(false);
  let midiLines = $state<string[]>([]);

  function describeMidi(bytes: number[]): string {
    const status = bytes[0] & 0xf0;
    const channel = (bytes[0] & 0x0f) + 1;
    if (status === 0x90 && bytes[2] > 0) return `ch ${channel} note on  ${noteName(bytes[1])} velocity ${bytes[2]}`;
    if (status === 0x80 || status === 0x90) return `ch ${channel} note off ${noteName(bytes[1])}`;
    if (status === 0xb0) return `ch ${channel} control ${bytes[1]} = ${bytes[2]}`;
    return bytes.map((byte) => byte.toString(16).padStart(2, "0")).join(" ");
  }

  async function loadInputs() {
    try {
      midiInputs = await api.listMidiInputs();
      chosenInput = midiInputs.find((name) => name.includes("Piano64")) ?? midiInputs[0] ?? "";
    } catch (error) {
      errorMessage = errorText(error);
    }
  }

  async function toggleListening() {
    try {
      if (isListening) {
        await api.closeMidiInput();
        isListening = false;
      } else {
        await api.openMidiInput(chosenInput);
        isListening = true;
      }
    } catch (error) {
      errorMessage = errorText(error);
    }
  }

  $effect(() => {
    loadInputs();
    const stop = onEvent<MidiMessage>("midi-message", (message) => {
      midiLines.unshift(describeMidi(message.bytes));
      if (midiLines.length > MIDI_LINES_MAX) midiLines.length = MIDI_LINES_MAX;
    });
    return () => {
      stop.then((unlisten) => unlisten());
    };
  });
</script>

<div class="panel">
  <h2>Keys</h2>
  <p class="dim">Lights up as you play. Click a key to hear a test note on the piano's speaker.</p>
  <KeyStrip onError={(text) => (errorMessage = text)} />
</div>

<div class="row" style="align-items: flex-start">
  <div class="panel" style="flex: 1">
    <h2>Last key events</h2>
    <table class="mono">
      <thead><tr><th>time</th><th>key</th><th>note</th><th>event</th><th>velocity</th></tr></thead>
      <tbody>
        {#each piano.keyHistory as item, index (index)}
          <tr>
            <td>{item.time}</td>
            <td>{item.key_index}</td>
            <td>{item.midi_note === null ? "-" : noteName(item.midi_note)}</td>
            <td>{item.is_pressed ? "press" : "release"}</td>
            <td>{item.is_pressed ? item.velocity : ""}</td>
          </tr>
        {/each}
      </tbody>
    </table>
  </div>

  <div class="panel" style="flex: 1">
    <h2>USB MIDI monitor</h2>
    <p class="dim">Checks the MIDI path on its own: what a DAW would receive.</p>
    <div class="row">
      <select bind:value={chosenInput} disabled={isListening}>
        {#each midiInputs as name (name)}<option value={name}>{name}</option>{/each}
      </select>
      <button onclick={loadInputs} disabled={isListening}>Refresh</button>
      <button class="primary" disabled={!chosenInput} onclick={toggleListening}>{isListening ? "Stop" : "Listen"}</button>
    </div>
    <div class="mono" style="margin-top: 8px">
      {#each midiLines as line, index (index)}<div>{line}</div>{/each}
    </div>
  </div>
</div>
{#if errorMessage}<p class="error">🔴 {errorMessage}</p>{/if}
