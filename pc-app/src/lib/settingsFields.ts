// Settings the PC app shows. Names, ranges and choices are the same as the
// firmware table in firmware/components/settings/settings_json.c.

export type FieldKind = "number" | "choice" | "bool" | "text";

export type Field = {
  name: string;
  label: string;
  kind: FieldKind;
  group: string;
  min?: number;
  max?: number;
  choices?: string[];
  unit?: string;
  help?: string;
};

export const FIELDS: Field[] = [
  { name: "contacts_per_key", label: "Contacts per key", kind: "number", group: "Keys", min: 1, max: 2, help: "1 = no touch sensing, 2 = velocity" },
  { name: "base_note", label: "Note of the lowest key", kind: "number", group: "Keys", min: 0, max: 127, help: "MIDI note, 36 = C2" },
  { name: "velocity_curve", label: "Touch curve", kind: "choice", group: "Keys", choices: ["soft", "normal", "hard"] },
  { name: "fixed_velocity", label: "Fixed velocity", kind: "number", group: "Keys", min: 1, max: 127, help: "Used with 1 contact per key" },
  { name: "velocity_fast_us", label: "Fastest strike", kind: "number", group: "Keys", min: 200, max: 20000, unit: "us", help: "This travel time or less = velocity 127" },
  { name: "velocity_slow_us", label: "Slowest strike", kind: "number", group: "Keys", min: 5000, max: 300000, unit: "us", help: "This travel time or more = velocity 1" },
  { name: "release_debounce_us", label: "Release debounce", kind: "number", group: "Keys", min: 0, max: 30000, unit: "us" },
  { name: "midi_channel", label: "MIDI channel", kind: "number", group: "MIDI", min: 1, max: 16 },
  { name: "octave_shift", label: "Octave shift", kind: "number", group: "MIDI", min: -3, max: 3 },
  { name: "transpose", label: "Transpose", kind: "number", group: "MIDI", min: -12, max: 12, unit: "semitones" },
  { name: "volume_percent", label: "Volume", kind: "number", group: "Sound", min: 0, max: 100, unit: "%" },
  { name: "volume_max_percent", label: "Volume limit", kind: "number", group: "Sound", min: 10, max: 100, unit: "%", help: "Protects the speaker and ears" },
  { name: "sound_patch", label: "Sound patch", kind: "number", group: "Sound", min: 0, max: 1023, help: "AMY patch, 256 = piano" },
  { name: "screen_brightness_percent", label: "Screen brightness", kind: "number", group: "Screen and power", min: 5, max: 100, unit: "%" },
  { name: "battery_type", label: "Battery", kind: "choice", group: "Screen and power", choices: ["none", "li_ion_2s", "aa_6"] },
  { name: "is_ble_enabled", label: "Bluetooth on", kind: "bool", group: "Bluetooth", help: "Needs a restart" },
  { name: "ble_name", label: "Bluetooth name", kind: "text", group: "Bluetooth", min: 1, max: 23 },
  { name: "ota_url", label: "Update URL", kind: "text", group: "Update", min: 0, max: 159, help: "https:// only" },
];

export const GROUPS = [...new Set(FIELDS.map((field) => field.group))];

const CURVE_POWER: Record<string, number> = { soft: 0.5, normal: 1.0, hard: 2.0 };

/** Same formula as KeyLogic_VelocityFromTravelTime (key_logic.c), for the curve preview. */
export function velocityFromTravelTime(travelUs: number, fastUs: number, slowUs: number, curve: string): number {
  if (slowUs <= fastUs || travelUs <= fastUs) {
    return 127;
  }
  if (travelUs >= slowUs) {
    return 1;
  }
  const strength = Math.pow(Math.log(slowUs / travelUs) / Math.log(slowUs / fastUs), CURVE_POWER[curve] ?? 1);
  return Math.min(127, 1 + Math.floor(strength * 126 + 0.5));
}
