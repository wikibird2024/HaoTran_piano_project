<script lang="ts">
  // 64 keys as the piano sees them. Colour = velocity. Press with the mouse
  // to play a test note on the piano's own speaker.
  import { api, errorText } from "../lib/api";
  import { piano, noteForKey, KEY_COUNT } from "../lib/piano.svelte";

  let { onError }: { onError: (text: string) => void } = $props();
  const BLACK = [false, true, false, true, false, false, true, false, true, false, true, false];
  const TEST_VELOCITY = 100;
  let heldNote: number | null = null;

  function isBlack(keyIndex: number): boolean {
    const note = noteForKey(keyIndex);
    return note !== null && BLACK[note % 12];
  }

  async function press(keyIndex: number) {
    const note = noteForKey(keyIndex);
    if (note === null || !piano.isConnected) {
      return;
    }
    heldNote = note;
    try {
      await api.playNote(note, TEST_VELOCITY);
    } catch (error) {
      onError(errorText(error));
    }
  }

  async function release() {
    if (heldNote === null) {
      return;
    }
    const note = heldNote;
    heldNote = null;
    try {
      await api.playNote(note, 0);
    } catch (error) {
      onError(errorText(error));
    }
  }
</script>

<svelte:window onmouseup={release} />
<div class="strip">
  {#each Array.from({ length: KEY_COUNT }, (_, index) => index) as keyIndex (keyIndex)}
    {@const velocity = piano.keyVelocity[keyIndex]}
    <button
      class="key"
      class:black={isBlack(keyIndex)}
      class:down={velocity > 0}
      style:--strength={velocity / 127}
      title={`key ${keyIndex}${velocity ? ` velocity ${velocity}` : ""}`}
      onmousedown={() => press(keyIndex)}
      aria-label={`key ${keyIndex}`}
    ></button>
  {/each}
</div>

<style>
  .strip { display: grid; grid-template-columns: repeat(64, 1fr); gap: 2px; height: 120px; }
  .key { padding: 0; border: none; border-radius: 0 0 4px 4px; background: var(--white-key); min-width: 0; }
  .key.black { background: var(--black-key); height: 70%; }
  .key.down { background: color-mix(in srgb, var(--accent) calc(40% + 60% * var(--strength)), var(--white-key)); }
</style>
