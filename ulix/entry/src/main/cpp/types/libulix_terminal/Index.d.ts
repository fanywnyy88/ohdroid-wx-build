export interface TerminalRead {
  bytes: ArrayBuffer;
  dropped: number;
  running: boolean;
  exited: boolean;
  error: number;
  entry: number;
  shutdown: number;
  stopError: number;
  guestReady: boolean;
  desktop: number;
  desktopRevision: number;
}

// downloadFd is a borrowed directory descriptor for the shared Download
// folder (hostfs slot 0), or -1 to start without the share. dpi is the
// effective desktop DPI; it reaches the guest as ulix.dpi=N on the kernel
// command line.
export const start: (cache: string, files: string, seedFd: number, seedOffset: number, seedLength: number,
  width: number, height: number, cpuCount: number, memoryBytes: number, hostForwards: string[],
  downloadFd: number, dpi: number) => number;
export const read: () => TerminalRead;
export const resizeDisplay: (width: number, height: number, reconnect: boolean) => number;
// Last successfully presented guest frame: high 16 bits width, low 16 bits height.
export const displayExtent: () => number;
// rotation is the guest display rotation in quarter turns (0..3).
export const present: (surfaceId: bigint, width: number, height: number, rotation: number,
  repaint: boolean) => number;
export const input: (action: number, first: number, second: number) => number;
export const disconnect: () => number;
export const stop: () => number;
export const resetDisk: (files: string) => number;

// Query with (0, ""), then submit using the returned editor context. Errors are negative errno.
export const desktopImeStart: (onFocus: (context: number, automatic: boolean) => void) => number;
export const desktopImeStop: () => number;
export const desktopImeSend: (context: number, operation: number, text: string, count: number) => number;
