<script lang="ts">
  // Preview of the touch curve: strike travel time -> velocity.
  import { velocityFromTravelTime } from "../lib/settingsFields";

  let { fastUs, slowUs, curve }: { fastUs: number; slowUs: number; curve: string } = $props();
  const WIDTH = 300;
  const HEIGHT = 130;
  const MIN_US = 500;
  const MAX_US = 200000;

  const points = $derived.by(() => {
    const result: string[] = [];
    for (let step = 0; step <= 100; step++) {
      const travelUs = MIN_US * Math.pow(MAX_US / MIN_US, step / 100);
      const velocity = velocityFromTravelTime(travelUs, fastUs, slowUs, curve);
      result.push(`${(step / 100) * WIDTH},${HEIGHT - (velocity / 127) * HEIGHT}`);
    }
    return result.join(" ");
  });
</script>

<svg width={WIDTH} height={HEIGHT + 18} role="img" aria-label="touch curve">
  <rect x="0" y="0" width={WIDTH} height={HEIGHT} fill="var(--background)" stroke="var(--line)" />
  <polyline {points} fill="none" stroke="var(--accent)" stroke-width="2" />
  <text x="2" y={HEIGHT + 14} fill="var(--dim)" font-size="11">0.5 ms (hard strike)</text>
  <text x={WIDTH - 2} y={HEIGHT + 14} fill="var(--dim)" font-size="11" text-anchor="end">200 ms (soft)</text>
</svg>
