<script lang="ts">
  // One firmware crash: reason, then each backtrace frame as function and file:line.
  // Pattern from Face_unlock pc_tool `PanicCard.svelte`.
  import { decodePanic, type PanicRecord } from "./piano.svelte";

  let { panic }: { panic: PanicRecord } = $props();
  let isRawShown = $state(false);

  const block = $derived(panic.block);

  function hex(value: number): string {
    return `0x${value.toString(16).padStart(8, "0")}`;
  }

  /** Paths in the ELF are absolute; from `firmware/` or `esp-idf…/` on is enough to find the file. */
  function shortFile(file: string): string {
    const at = Math.max(file.lastIndexOf("/firmware/"), file.lastIndexOf("/esp-idf"));
    return at >= 0 ? file.slice(at + 1) : file;
  }
</script>

<div class="panic-card">
  <div class="reason">{block.reason}</div>
  <div class="dim">
    {panic.time} · {panic.source === "console" ? "UART port" : "link"} · core {block.core ?? "?"} ·
    {block.frames.length} frames{block.is_corrupted ? " · stack cut short (corrupted)" : ""}
    {#if block.elf_sha256}· build {block.elf_sha256.slice(0, 8)}{/if}
  </div>
  {#if panic.decoded?.is_elf_mismatch}
    <div class="bad">
      Other build: the piano ran {block.elf_sha256}, the ELF file is {panic.decoded.elf_sha256.slice(0, 16)}.
      The places below can be wrong. Build or pick the ELF of the firmware on the piano.
    </div>
  {/if}
  {#if panic.decoded}
    <ol class="frames mono">
      {#each panic.decoded.locations as location, index (index)}
        <li class:inlined={location.is_inlined}>
          <span class="dim">{hex(location.address)}</span>
          {location.function ?? "?"}
          {#if location.file && location.line}<span class="place">{shortFile(location.file)}:{location.line}</span>{/if}
          {#if location.is_inlined}<span class="dim">(inlined)</span>{/if}
        </li>
      {/each}
    </ol>
  {:else if panic.decodeError}
    <div class="bad">Cannot decode: {panic.decodeError}</div>
  {:else if block.frames.length > 0}
    <div class="dim">decoding…</div>
  {/if}
  <div class="row">
    <button onclick={() => decodePanic(panic)}>Decode again</button>
    <button onclick={() => (isRawShown = !isRawShown)}>{isRawShown ? "Hide text" : "Show text"}</button>
    <button onclick={() => navigator.clipboard.writeText(block.lines.join("\n"))}>Copy text</button>
  </div>
  {#if isRawShown}
    <pre class="mono">{block.lines.join("\n")}</pre>
  {/if}
</div>

<style>
  .panic-card { border: 1px solid var(--bad); border-radius: 6px; padding: 8px 10px; margin-top: 12px; background: #1d1416; }
  .reason { color: #ff8a80; font-weight: 600; white-space: pre-wrap; }
  .frames { margin: 6px 0; padding-left: 22px; }
  .frames li.inlined { color: var(--dim); }
  .place { color: var(--accent); }
  .bad { color: var(--bad); margin: 4px 0; }
  pre { max-height: 200px; overflow: auto; white-space: pre-wrap; }
</style>
