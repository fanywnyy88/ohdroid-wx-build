export interface TerminalRead {
  bytes: ArrayBuffer;
  dropped: number;
  running: boolean;
  exited: boolean;
  error: number;
  entry: number;
  shutdown: number;
  stage: string;
  guestReady: boolean;
  desktop: number;
  desktopRevision: number;
}

export const start: (cache: string, files: string,
  initramfsFd: number, initramfsOffset: number, initramfsLength: number,
  dataSeedFd: number, dataSeedOffset: number, dataSeedLength: number,
  cmdlineFd: number, cmdlineOffset: number, cmdlineLength: number,
  width: number, height: number, cpuCount: number, memoryBytes: number,
  dataBytes: number, bluetooth: boolean, camera: boolean, microphone: boolean,
  dpi: number, bootEdges: string) => number;
// Matches UmlWorkerCameraState in runtime/session/worker_camera.h.
export const getCameraState: () => number;
export const provisionSystem: (files: string, fd: number, offset: number, length: number,
  digest: string) => Promise<number>;
export const provisionProgress: () => number;
export const read: () => TerminalRead;
export const write: (bytes: ArrayBuffer) => number;
// rotation is the guest display rotation in quarter turns (0..3).
export const present: (surfaceId: bigint, width: number, height: number, rotation: number,
  repaint: boolean) => number;
// Frames the worker presented since the session's frame channel connected,
// the GPU scanout included; the session statistics read the delta as the
// frame rate.
export const presentedFrames: () => number;
export const resizeDisplay: (width: number, height: number, reconnect: boolean) => number;
export const displayExtent: () => number;
export const input: (action: number, first: number, second: number) => number;
export const stop: () => number;
export const stopGuest: () => number;
export const disconnect: () => number;
export const setenv: (name: string, value: string) => number;
export const getenvNumber: (name: string) => number;
// The guest adb channel over the worker's vsock, available while a session
// runs. The list is one entry per line: mode, size, mtime and name, tab
// separated. Push and pull take App-sandbox paths and resolve to the bytes
// moved; install pushes an APK and runs pm install -r.
export const adbShell: (command: string, idleMs?: number) => Promise<string>;
export const adbList: (path: string) => Promise<string>;
export const adbPush: (local: string, remote: string) => Promise<number>;
export const adbPull: (remote: string, local: string) => Promise<number>;
export const adbInstall: (local: string) => Promise<string>;
// Install an APK from a descriptor range the App already holds open, such as
// a rawfile, without copying it into the sandbox first.
export const adbInstallFd: (fd: number, offset: number, length: number) => Promise<string>;
// ADB over the network: a TCP listener on port 5555 that joins each client
// to the guest's adbd over the same vsock channel. Start returns 0 or a
// negative errno; stop closes the listener and every connection it made.
export const adbBridgeStart: () => number;
export const adbBridgeStop: () => void;
// The guest vibrator HAL on vsock 5557. The callback receives one JSON frame
// descriptor: {"kind":1,"duration":<ms>,"intensity":<0..1>},
// {"kind":2,"intensity":<0..1>} or {"kind":3}. Start keeps one connection
// while the App is in front and returns normally; stop ends it.
export const hapticsStart: (callback: (frame: string) => void) => void;
export const hapticsStop: () => void;
// The guest's virtio-gnss receiver. Report one fix (NaN for an unknown field,
// utcMs in milliseconds); the receiver repeats it while it is current. The
// power hook says when Android opens the receiver.
export const gnssReport: (latitude: number, longitude: number, altitude: number,
  horizontalAccuracy: number, verticalAccuracy: number, speed: number, course: number,
  utcMs: number, approximate: boolean) => number;
export const gnssClear: () => void;
export const gnssPowered: () => number;
export const gnssSetPowerHook: (callback: (powered: boolean) => void) => void;
// The guest's motion sub-HAL on vsock 5556. The demand callback receives
// {"mask":<active sensors>,"accelUs":<period>,"gyroUs":<period>} whenever the
// guest changes what applications use; the page reads OHOS sensors while they
// are asked for and hands each reading back with motionSample (type 1
// accelerometer, 4 gyroscope; m/s^2 and rad/s in the device frame).
export const motionStart: (callback: (demand: string) => void) => void;
export const motionStop: () => void;
export const motionSample: (type: number, x: number, y: number, z: number) => void;
// The guest's Bluetooth HAL on vsock 5561 (wire: KBLE v1). The callback
// receives {"kind":1|3} for OPEN/CLOSED and {"cmd":<opcode>,"params":"<hex>"}
// or {"acl":<handle-flags>,"data":"<hex>"}. The page is the LE controller:
// it answers with bluetoothReady when initialized and with bluetoothEvent.
export const bluetoothStart: (callback: (frame: string) => void) => void;
export const bluetoothStop: () => void;
export const bluetoothReady: () => void;
export const bluetoothSetAccess: (granted: boolean) => void;
export const bluetoothEvent: (code: number, paramsHex: string) => void;
// One ACL data packet to the guest: the handle and PB/BC flags word, and the
// payload as hex. The packet is dropped when no stream is open.
export const bluetoothAcl: (handleFlags: number, dataHex: string) => void;
// The guest's gamepad relay on vsock 5558 (wire: AGP1). The native bridge
// follows the OHOS Game Controller Kit and creates one uhid gamepad per
// controller; the callback receives {"event":"device"|"created"|"output"...}
// records for diagnostics.
export const gamepadStart: (callback: (event: string) => void) => void;
export const gamepadStop: () => void;
