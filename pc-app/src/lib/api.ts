// Typed calls into the Rust side (src-tauri/src/commands.rs). Tauri wants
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

// Mirrors piano_protocol::panic_text and piano_core::{console, backtrace}.
export type LogSource = "link" | "console";
export type BacktraceFrame = { pc: number; sp: number };
export type PanicBlock = {
  reason: string;
  core: number | null;
  frames: BacktraceFrame[];
  is_corrupted: boolean;
  elf_sha256: string | null;
  lines: string[];
};
export type PanicEvent = { source: LogSource; block: PanicBlock };
export type FrameLocation = { address: number; function: string | null; file: string | null; line: number | null; is_inlined: boolean };
export type DecodedPanic = { elf_path: string; elf_sha256: string; is_elf_mismatch: boolean; locations: FrameLocation[] };

// Mirrors piano_core::board (BoardStatus, StopReport).
export type BoardState = "disconnected" | "connecting" | "connected" | "busy" | "updating" | "reconnecting";
export type BoardStatus = {
  state: BoardState;
  target: { kind: "serial" | "ble"; address: string } | null;
  device_info: Json | null;
  job_name: string | null;
  error_text: string | null;
};
export type StopReport = {
  outcome: "confirmed" | "notes_released_only" | "not_connected" | "no_reply";
  dropped_job_count: number;
  released_note_count: number;
  text: string;
};

export const api = {
  listSerialPorts: () => invoke<SerialPortEntry[]>("list_serial_ports"),
  scanBle: () => invoke<BleDeviceEntry[]>("scan_ble"),
  connectSerial: (path: string) => invoke<Json>("connect_serial", { path }),
  connectBle: (address: string) => invoke<Json>("connect_ble", { address }),
  disconnect: () => invoke<void>("disconnect"),
  boardState: () => invoke<BoardStatus>("board_state"),
  stopAll: () => invoke<StopReport>("stop_all"),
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
  openConsolePort: (port: string) => invoke<void>("open_console_port", { port }),
  closeConsolePort: () => invoke<void>("close_console_port"),
  consolePort: () => invoke<string | null>("console_port"),
  defaultFirmwareElf: () => invoke<string | null>("default_firmware_elf"),
  decodePanic: (block: PanicBlock, elfPath: string) => invoke<DecodedPanic>("decode_panic", { block, elfPath }),
};

// Event names: the same constants as piano_core::events.
export type EventPayloads = {
  "board:state": BoardStatus;
  "board:log": { source: LogSource; lines: string[] };
  "board:panic": PanicEvent;
  "board:key": KeyEvent;
  "board:ota-status": OtaStatus;
  "ota:progress": OtaProgress;
  "rescue:progress": RescueProgress;
  "midi:message": MidiMessage;
};

export function onEvent<Name extends keyof EventPayloads>(
  name: Name,
  handler: (payload: EventPayloads[Name]) => void,
): Promise<UnlistenFn> {
  return listen<EventPayloads[Name]>(name, (message) => handler(message.payload));
}

export function errorText(error: unknown): string {
  return typeof error === "string" ? error : error instanceof Error ? error.message : JSON.stringify(error);
}

const NOTE_NAMES = ["C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"];

export function noteName(midiNote: number): string {
  return `${NOTE_NAMES[midiNote % 12]}${Math.floor(midiNote / 12) - 1}`;
}
