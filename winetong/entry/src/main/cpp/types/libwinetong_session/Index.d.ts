export interface TerminalRead {
  bytes: ArrayBuffer;
  dropped: number;
  running: boolean;
  exited: boolean;
  error: number;
  entry: number;
  shutdown: number;
  // Nonzero when an asynchronous poweroff request failed. Delivered once,
  // together with the first read after the failure.
  stopError: number;
}

export interface CtlReadResult {
  bytes: ArrayBuffer | null;
  pending: boolean;
  error: number;
}

// The download directory descriptor is borrowed. Pass -1 for C-only use.
// Audio and the default Direct3D renderer apply at session start.
export const start: (cache: string, files: string, seedFd: number, seedOffset: number,
  seedLength: number, downloadFd: number, desktopWidth: number, desktopHeight: number,
  dpi: number, hostfsProbe: boolean, cpuCount: number, guestMemoryMiB: number,
  audioEnabled: boolean, defaultRenderer: number) => number;
export const read: () => TerminalRead;
export const ctlSend: (bytes: ArrayBuffer) => number;
export const ctlRead: () => CtlReadResult;
// rotation is the guest display rotation in quarter turns (0..3).
export const present: (surfaceId: bigint, width: number, height: number, rotation: number,
  repaint: boolean) => number;
export const input: (action: number, first: number, second: number) => number;
export const disconnect: () => number;
// True while a worker session holds the console. Does not consume console
// output or the worker-exit edge; use it instead of read() for status probes.
export const running: () => boolean;
// Asks the guest kernel to power off through its management console. Returns
// 0 when the request was queued; the worker exit arrives through read().exited
// and an asynchronous request failure through read().stopError.
export const stop: () => number;
export const spikeEnv: (name: string, value: string) => number;
// HWCAP/HWCAP2, page size and uname for the field diagnostics record. One
// pure string read; no session state is touched.
export const cpuFeatures: () => string;

// Query with (0, ""), then submit using the returned editor context. Errors are negative errno.
export const desktopImeStart: (onFocus: (context: number, automatic: boolean) => void) => number;
export const desktopImeStop: () => number;
export const desktopImeSend: (context: number, operation: number, text: string, count: number) => number;
