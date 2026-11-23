// State shared by all pages, filled by piano events.
import { api, errorText, type BoardStatus, type DecodedPanic, type Json, type KeyEvent, type LogSource, type OtaStatus, type PanicEvent } from "./api";

export const KEY_COUNT = 64;
const LOG_LINES_MAX = 2000;
const KEY_HISTORY_MAX = 40;

const PANICS_MAX = 20;

/** "app" lines are the app's own notes (link lost, STOP ALL, ...). */
export type LogLine = { time: string; text: string; source: LogSource | "app" };
export type PanicRecord = PanicEvent & { time: string; decoded: DecodedPanic | null; decodeError: string };
export type KeyHistoryItem = KeyEvent & { time: string };

export const piano = $state({
  isConnected: false,
  board: null as BoardStatus | null,
  transport: "" as "" | "usb" | "ble",
  deviceInfo: null as Json | null,
  settings: null as Json | null,
  logs: [] as LogLine[],
  keyVelocity: new Array<number>(KEY_COUNT).fill(0),
  keyHistory: [] as KeyHistoryItem[],
  otaStatus: null as OtaStatus | null,
  panics: [] as PanicRecord[],
  /** Firmware ELF used to decode panics; the build in this repo by default. */
  firmwareElfPath: "",
});

function clockText(): string {
  return new Date().toLocaleTimeString([], { hour12: false });
}

export function addLog(text: string, source: LogLine["source"] = "app"): void {
  piano.logs.push({ time: clockText(), text, source });
  if (piano.logs.length > LOG_LINES_MAX) {
    piano.logs.splice(0, piano.logs.length - LOG_LINES_MAX);
  }
}

export function addKey(event: KeyEvent): void {
  piano.keyVelocity[event.key_index] = event.is_pressed ? Math.max(event.velocity, 1) : 0;
  piano.keyHistory.unshift({ ...event, time: clockText() });
  if (piano.keyHistory.length > KEY_HISTORY_MAX) {
    piano.keyHistory.length = KEY_HISTORY_MAX;
  }
}

const LINK_UP_STATES = ["connected", "busy", "updating"];

/** Follows the board worker: it owns the link, so its state is the truth. */
export function applyBoardStatus(status: BoardStatus): void {
  const previous = piano.board;
  piano.board = status;
  if (status.error_text && status.error_text !== previous?.error_text) {
    addLog(status.error_text);
  }
  if (LINK_UP_STATES.includes(status.state)) {
    const isNewLink = !piano.isConnected;
    piano.isConnected = true;
    piano.transport = status.target?.kind === "ble" ? "ble" : "usb";
    piano.deviceInfo = status.device_info;
    if (isNewLink) {
      /* Also after an automatic reconnect: the pages need the settings. */
      api.getSettings().then((settings) => (piano.settings = settings), (error) => addLog(`read settings: ${error}`));
    }
  } else if (piano.isConnected) {
    addLog(status.state === "reconnecting" ? "link lost, trying again" : "link closed");
    forgetDevice();
  }
}

export function forgetDevice(): void {
  piano.isConnected = false;
  piano.transport = "";
  piano.deviceInfo = null;
  piano.settings = null;
  piano.keyVelocity.fill(0);
}

/** MIDI note a key gives with the current settings (same formula as note_router.c). */
export function noteForKey(keyIndex: number): number | null {
  const settings = piano.settings;
  if (!settings) {
    return null;
  }
  const note =
    Number(settings.base_note) + keyIndex + 12 * Number(settings.octave_shift) + Number(settings.transpose);
  return note >= 0 && note <= 127 ? note : null;
}

export function addPanic(event: PanicEvent): void {
  piano.panics.unshift({ ...event, time: clockText(), decoded: null, decodeError: "" });
  piano.panics.splice(PANICS_MAX);
  decodePanic(piano.panics[0]);
}

/** Looks the backtrace up in the firmware ELF; the result lands on the record. */
export async function decodePanic(record: PanicRecord): Promise<void> {
  record.decodeError = "";
  if (!piano.firmwareElfPath) {
    record.decodeError = "no firmware ELF file set";
    return;
  }
  try {
    record.decoded = await api.decodePanic(record.block, piano.firmwareElfPath);
  } catch (error) {
    record.decodeError = errorText(error);
  }
}
