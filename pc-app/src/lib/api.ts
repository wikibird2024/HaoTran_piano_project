// Typed calls into the Rust side (src-tauri/src/lib.rs). Tauri wants
// camelCase argument names here for the snake_case Rust parameters.
import { invoke } from "@tauri-apps/api/core";
import { listen, type UnlistenFn } from "@tauri-apps/api/event";

export type SerialPortEntry = { path: string; description: string; is_piano: boolean; is_uart_bridge: boolean };
export type BleDeviceEntry = { address: string; name: string };
export type KeyEvent = { key_index: number; is_pressed: boolean; velocity: number; midi_note: number | null };
export type OtaStatus = { state: string; source: string; received_bytes: number; total_bytes: number; message: string };
export type OtaProgress = { sent_bytes: number; total_bytes: number; resend_count: number };
export type RescueProgress = { done_bytes: number; total_bytes: number };
export type MidiMessage = { time_us: number; bytes: number[] };
export type Json = Record<string, unknown>;

export type PianoEvent =
  | { kind: "Log"; data: string }
  | { kind: "Key"; data: KeyEvent }
  | { kind: "OtaStatus"; data: OtaStatus }
  | { kind: "Disconnected" };

export const api = {
  listSerialPorts: () => invoke<SerialPortEntry[]>("list_serial_ports"),
  scanBle: () => invoke<BleDeviceEntry[]>("scan_ble"),
  connectSerial: (path: string) => invoke<Json>("connect_serial", { path }),
  connectBle: (address: string) => invoke<Json>("connect_ble", { address }),
  disconnect: () => invoke<void>("disconnect"),
  getSettings: () => invoke<Json>("get_settings"),
  setSettings: (change: Json) => invoke<Json>("set_settings", { change }),
  getStats: () => invoke<Json>("get_stats"),
  playNote: (midiNote: number, velocity: number) => invoke<void>("play_note", { midiNote, velocity }),
  setWifi: (ssid: string, password: string) => invoke<void>("set_wifi", { ssid, password }),
  updateFromUrl: (url: string) => invoke<void>("update_from_url", { url }),
  abortUpdate: () => invoke<void>("abort_update"),
  reboot: (toBootloader: boolean) => invoke<void>("reboot", { toBootloader }),
  uploadFirmware: (path: string) => invoke<void>("upload_firmware", { path }),
  rescueFlash: (port: string, path: string) => invoke<void>("rescue_flash", { port, path }),
  listMidiInputs: () => invoke<string[]>("list_midi_inputs"),
  openMidiInput: (name: string) => invoke<void>("open_midi_input", { name }),
  closeMidiInput: () => invoke<void>("close_midi_input"),
};

export function onPianoEvent(handler: (event: PianoEvent) => void): Promise<UnlistenFn> {
  return listen<PianoEvent>("piano-event", (message) => handler(message.payload));
}

export function onEvent<T>(name: "ota-progress" | "rescue-progress" | "midi-message", handler: (payload: T) => void): Promise<UnlistenFn> {
  return listen<T>(name, (message) => handler(message.payload));
}

export function errorText(error: unknown): string {
  return typeof error === "string" ? error : error instanceof Error ? error.message : JSON.stringify(error);
}

const NOTE_NAMES = ["C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"];

export function noteName(midiNote: number): string {
  return `${NOTE_NAMES[midiNote % 12]}${Math.floor(midiNote / 12) - 1}`;
}
