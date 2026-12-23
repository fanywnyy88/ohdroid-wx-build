export interface SessionRead {
  bytes: ArrayBuffer;
  exited: boolean;
  error: number;
  stopError: number;
}

export const provisionSystem: (path: string, fd: number, offset: number, length: number) => Promise<number>;
export const start: (cache: string, files: string, system: string, stateSize: number,
  ramdiskFd: number, ramdiskOffset: number, ramdiskLength: number,
  seedFd: number, seedOffset: number, seedLength: number, guestArgs: string[]) => number;
export const read: () => SessionRead;
export const write: (bytes: ArrayBuffer) => number;
export const present: (surface: bigint, width: number, height: number, rotation: number, repaint: boolean) => number;
export const input: (action: number, first: number, second: number) => number;
export const stopGuest: () => number;
export const running: () => boolean;
