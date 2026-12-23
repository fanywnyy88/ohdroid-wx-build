// SPDX-License-Identifier: GPL-2.0-or-later
// The App's end of the guest's Bluetooth stream: an LE controller for the
// Android stack, speaking the HCI commands the guest's HAL forwards on vsock
// 5561 and answering with events. Andarium's host side is the model. The
// controller initializes; scanning follows the guest's LE Set Scan Enable
// through the device's BLE scanner and every scan result becomes an LE
// Advertising Report; and LE Create Connection now opens a real GATT client
// link, with the ACL transport that the L2CAP and ATT stages build on.
import { ble, constant } from '@kit.ConnectivityKit';
import { hilog } from '@kit.PerformanceAnalysisKit';
import {
  L2CAP_ATT, L2CAP_SIGNALING, L2CAP_SMP, L2capReassembler, SmpRefusal, l2capFrame,
  l2capSignalingAnswer,
} from './BluetoothL2cap';
import {
  AttEntry, AttTable, KIND_CHAR_VALUE, PROP_INDICATE, PROP_NOTIFY, PROP_READ,
  PROP_WRITE, PROP_WRITE_WITHOUT_RESPONSE, PeerCharacteristic, PeerDescriptor, PeerService,
  PeerTree, canonicalUuid,
} from './BluetoothAttTable';
import { AttRadio, AttServer } from './BluetoothAttServer';
import terminal from 'libohdroid_terminal.so';

// The stream's control kinds and the HCI constants the controller answers.
const CONTROL_OPEN = 1;
const CONTROL_CLOSED = 3;
const EVENT_COMMAND_COMPLETE = 0x0e;
const EVENT_COMMAND_STATUS = 0x0f;
const EVENT_LE_META = 0x3e;
const LE_ADVERTISING_REPORT = 0x02;
const STATUS_SUCCESS = 0;
const STATUS_UNKNOWN_COMMAND = 0x01;
const STATUS_COMMAND_DISALLOWED = 0x0c;
const STATUS_INVALID_PARAMETERS = 0x12;
const HCI_VERSION = 0x09;
const COMPANY = 0xffff;

// HCI 5.0 LE-only features: LE supported and LE 2M PHY are not claimed beyond
// what the controller answers; the stack only needs a well-formed answer.
const LMP_FEATURES: number[] = [0, 0, 0, 0, 0x40, 0, 0x08, 0];
const LE_FEATURES: number[] = [0x01, 0, 0, 0, 0, 0, 0, 0];
const LE_STATES: number[] = [0xff, 0xff, 0xff, 0xff, 0xff, 0x03, 0, 0];
const DEFAULT_PRIMARY_MASK: number[] = [0xff, 0xff, 0xff, 0xff, 0xff, 0x1f, 0, 0];
const DEFAULT_LE_MASK: number[] = [0x1f, 0, 0, 0, 0, 0, 0, 0];
const LE_CREDITS = 16;
const ACCEPT_LIST_SIZE = 16;
const MAX_ACL_DATA = 251;
// Connection stage: the controller keeps at most four links, retries a failed
// connect after one and two seconds (the third failure ends the procedure),
// and holds a peer off for a second after the guest disconnects it.
const MAX_LINKS = 4;
const CONNECT_RETRY_DELAYS_MS: number[] = [1000, 2000];
const CONNECT_ATTEMPT_TIMEOUT_MS = 12000;
const EVENT_DISCONNECTION_COMPLETE = 0x05;
const EVENT_REMOTE_VERSION_COMPLETE = 0x0c;
const EVENT_NUMBER_OF_COMPLETED_PACKETS = 0x13;
const LE_CONNECTION_COMPLETE = 0x01;
const LE_CONNECTION_UPDATE_COMPLETE = 0x03;
const LE_REMOTE_FEATURES_COMPLETE = 0x04;
const STATUS_UNKNOWN_HANDLE = 0x02;
const STATUS_MEMORY_CAPACITY_EXCEEDED = 0x07;
const STATUS_REJECTED_SECURITY = 0x0b;
const STATUS_CONNECTION_FAILED = 0x3e;
const STATUS_LOCAL_HOST_TERMINATED = 0x16;

// One frame from the stream, as the native client describes it.
interface HciFrame {
  kind?: number;
  cmd?: number;
  params?: string;
  acl?: number;
  data?: string;
}

interface CommandSpec {
  opcode: number;
  minimum: number;
  returns: number;
  status: boolean;
  supported: number; // index into the supported-commands bitmap, or -1
  action: string;
}

// The commands the controller answers (Core Specification Vol 4 Part E 7.1-7.8),
// with the bitmap position each occupies in Read Local Supported Commands.
function commandSpecs(): CommandSpec[] {
  const specs: CommandSpec[] = [];
  const complete = (opcode: number, minimum: number, returns: number, bit: number,
    action: string): void => {
    specs.push({ opcode: opcode, minimum: minimum, returns: returns, status: false,
      supported: bit, action: action });
  };
  const status = (opcode: number, minimum: number, bit: number, action: string): void => {
    specs.push({ opcode: opcode, minimum: minimum, returns: 0, status: true,
      supported: bit, action: action });
  };
  // Link control.
  status(0x0401, 5, 0, 'inquiry');
  complete(0x0402, 0, 1, 1, 'inquiryCancel');
  status(0x0405, 13, 4, 'createConnection');
  status(0x0406, 3, 5, 'disconnect');
  complete(0x0408, 6, 7, 7, 'createConnectionCancel');
  status(0x0419, 10, 19, 'remoteNameRequest');
  complete(0x041a, 6, 7, 20, 'remoteNameRequestCancel');
  status(0x041d, 2, 23, 'readRemoteVersion');
  // Link policy.
  complete(0x080d, 4, 3, 42, 'refuse');
  complete(0x080f, 2, 1, 44, 'accept');
  // Controller and baseband.
  complete(0x0c01, 8, 1, 46, 'setEventMask');
  complete(0x0c03, 0, 1, 47, 'reset');
  complete(0x0c05, 1, 1, 48, 'accept');
  complete(0x0c0a, 1, 1, 51, 'accept');
  complete(0x0c12, 7, 3, 55, 'deleteStoredLinkKey');
  complete(0x0c13, 248, 1, 56, 'writeLocalName');
  complete(0x0c14, 0, 249, 57, 'readLocalName');
  complete(0x0c17, 0, 3, 60, 'readPageTimeout');
  complete(0x0c18, 2, 1, 61, 'writePageTimeout');
  complete(0x0c19, 0, 2, 62, 'readScanEnable');
  complete(0x0c1a, 1, 1, 63, 'writeScanEnable');
  complete(0x0c1c, 4, 1, 65, 'accept');
  complete(0x0c1e, 4, 1, 67, 'accept');
  complete(0x0c20, 1, 1, 69, 'accept');
  complete(0x0c23, 0, 4, 72, 'readClassOfDevice');
  complete(0x0c24, 3, 1, 73, 'writeClassOfDevice');
  complete(0x0c26, 2, 1, 75, 'accept');
  complete(0x0c28, 4, 3, 77, 'refuse');
  complete(0x0c31, 1, 1, 85, 'accept');
  complete(0x0c33, 7, 1, 86, 'accept');
  complete(0x0c35, 1, 0, 87, 'completedPackets');
  complete(0x0c37, 4, 3, 89, 'refuse');
  complete(0x0c3a, 1, 1, 92, 'accept');
  complete(0x0c43, 1, 1, 101, 'accept');
  complete(0x0c45, 1, 1, 103, 'accept');
  complete(0x0c47, 1, 1, 105, 'accept');
  complete(0x0c52, 241, 1, 137, 'accept');
  complete(0x0c56, 1, 1, 142, 'writeSimplePairing');
  complete(0x0c63, 8, 1, 178, 'setEventMaskPage2');
  complete(0x0c6d, 2, 1, 198, 'writeLeHostSupport');
  complete(0x0c7a, 1, 1, -1, 'writeSecureConnectionsHost');
  // Informational.
  complete(0x1001, 0, 9, 115, 'readLocalVersion');
  complete(0x1002, 0, 65, -1, 'readLocalCommands');
  complete(0x1003, 0, 9, 117, 'readLocalFeatures');
  complete(0x1004, 1, 11, 118, 'readLocalExtendedFeatures');
  complete(0x1005, 0, 8, 119, 'readBufferSize');
  complete(0x1009, 0, 7, 121, 'readBdAddr');
  complete(0x1405, 2, 4, 125, 'readRssi');
  // LE.
  complete(0x2001, 8, 1, 200, 'leSetEventMask');
  complete(0x2002, 0, 4, 201, 'leReadBufferSize');
  complete(0x2003, 0, 9, 202, 'leReadFeatures');
  complete(0x2005, 6, 1, 204, 'leSetRandomAddress');
  complete(0x2006, 15, 1, 205, 'leSetAdvertisingParameters');
  complete(0x2007, 0, 2, 206, 'leReadAdvertisingTxPower');
  complete(0x2008, 32, 1, 207, 'leSetAdvertisingData');
  complete(0x2009, 32, 1, 208, 'leSetScanResponseData');
  complete(0x200a, 1, 1, 209, 'leSetAdvertisingEnable');
  complete(0x200b, 7, 1, 210, 'leSetScanParameters');
  complete(0x200c, 2, 1, 211, 'leSetScanEnable');
  status(0x200d, 25, 212, 'leCreateConnection');
  complete(0x200e, 0, 1, 213, 'leCreateConnectionCancel');
  complete(0x200f, 0, 2, 214, 'leReadAcceptListSize');
  complete(0x2010, 0, 1, 215, 'leClearAcceptList');
  complete(0x2011, 7, 1, 216, 'leAddAcceptList');
  complete(0x2012, 7, 1, 217, 'leRemoveAcceptList');
  status(0x2013, 14, 218, 'leConnectionUpdate');
  complete(0x2014, 5, 1, 219, 'leSetChannelClassification');
  status(0x2016, 2, 221, 'leReadRemoteFeatures');
  complete(0x2018, 0, 9, 223, 'leRand');
  status(0x2019, 28, 224, 'leStartEncryption');
  complete(0x201c, 0, 9, 227, 'leReadStates');
  return specs;
}

// The opcodes the specification answers with Command Status when they are
// unknown (the controller sends Command Complete for the rest).
const STATUS_OPCODES: number[] = [
  0x0401, 0x0405, 0x0406, 0x0407, 0x0409, 0x040a, 0x040f, 0x0411, 0x0413, 0x0415,
  0x0417, 0x0419, 0x041b, 0x041c, 0x041d, 0x041f, 0x0428, 0x0429, 0x042a, 0x043d,
  0x043e, 0x0801, 0x0803, 0x0804, 0x0805, 0x0806, 0x0807, 0x080b, 0x0810, 0x0c53,
  0x0c5f, 0x200d, 0x2013, 0x2016, 0x2019, 0x2025, 0x2026, 0x2032, 0x2043, 0x2044,
  0x205e, 0x2064, 0x2066, 0x2068, 0x206a, 0x206b, 0x206d, 0x2077, 0x207e, 0x208a,
  0x208c, 0x208e, 0x2090, 0x2094, 0x2096,
];

function toHex(bytes: number[]): string {
  let text = '';
  for (let index = 0; index < bytes.length; ++index) {
    const value = bytes[index] & 0xff;
    text += (value < 16 ? '0' : '') + value.toString(16);
  }
  return text;
}

function fromHex(text: string): number[] {
  const bytes: number[] = [];
  for (let index = 0; index + 1 < text.length; index += 2)
    bytes.push(parseInt(text.substring(index, index + 2), 16));
  return bytes;
}

function le16(value: number): number[] {
  return [value & 0xff, (value >> 8) & 0xff];
}

function connectionParametersValid(minimum: number, maximum: number, latency: number, timeout: number): boolean {
  return minimum >= 6 && maximum >= minimum && maximum <= 0x0c80 &&
    latency <= 0x01f3 && timeout >= 10 && timeout <= 0x0c80 && (1 + latency) * maximum < timeout * 4;
}

function addressBytes(deviceId: string): number[] {
  const parts = deviceId.split(':');
  const bytes: number[] = [];
  for (let index = parts.length - 1; index >= 0; --index) {
    const value = parseInt(parts[index], 16);
    bytes.push(isNaN(value) ? 0 : value & 0xff);
  }
  while (bytes.length < 6) bytes.push(0);
  return bytes.length > 6 ? bytes.slice(0, 6) : bytes;
}

// The printed form the device's GATT client knows: last HCI byte first.
function addressText(address: number[]): string {
  const parts: string[] = [];
  for (let index = 5; index >= 0; --index) {
    const value = (address.length > index ? address[index] : 0) & 0xff;
    parts.push((value < 16 ? '0' : '') + value.toString(16).toUpperCase());
  }
  return parts.join(':');
}

function bufferBytes(buffer: ArrayBuffer): number[] {
  const view = new Uint8Array(buffer);
  const bytes: number[] = [];
  for (let index = 0; index < view.length; ++index) bytes.push(view[index]);
  return bytes;
}

function bytesBuffer(bytes: number[]): ArrayBuffer {
  const buffer = new ArrayBuffer(bytes.length);
  const view = new Uint8Array(buffer);
  for (let index = 0; index < bytes.length; ++index) view[index] = bytes[index] & 0xff;
  return buffer;
}

function propertiesByte(properties: ble.GattProperties | undefined): number {
  if (properties === undefined) return 0;
  let byte = 0;
  if (properties.broadcast) byte |= 0x01;
  if (properties.read) byte |= PROP_READ;
  if (properties.writeNoResponse) byte |= PROP_WRITE_WITHOUT_RESPONSE;
  if (properties.write) byte |= PROP_WRITE;
  if (properties.notify) byte |= PROP_NOTIFY;
  if (properties.indicate) byte |= PROP_INDICATE;
  if (properties.authenticatedSignedWrite) byte |= 0x40;
  if (properties.extendedProperties) byte |= 0x80;
  return byte;
}

interface AcceptListEntry {
  address: number[];
  type: number;
}

// The parameters the guest asked for, and the radio attempt in flight.
interface PendingConnection {
  peer: number[];
  peerType: number;
  usesAcceptList: boolean;
  exhaustedPeers: Set<string>;
  interval: number;
  latency: number;
  timeout: number;
  failures: number;
  attempt: number;
  device: ble.GattClientDevice | undefined;
  attemptTimer: number;
  waitTimer: number;
}

// One live LE link: the handle the guest knows it by, its radio connection,
// its L2CAP state and the ATT view of the peer built from the radio's discovery.
interface Link {
  handle: number;
  attempt: number;
  address: number[];
  type: number;
  device: ble.GattClientDevice;
  reassembler: L2capReassembler;
  smp: SmpRefusal;
  att: AttServer | undefined;
  attQueue: number[][];
  characteristics: Map<string, ble.BLECharacteristic>;
  descriptors: Map<string, ble.BLEDescriptor>;
  valueHandleChars: Map<number, ble.BLECharacteristic>;
  charValueHandles: Map<string, number>;
  radioWriteLength: number;
  rssi: number;
}

// The radio behind one link's ATT server: the device's GATT client.
class OhosAttRadio implements AttRadio {
  private readonly link: Link;

  constructor(link: Link) {
    this.link = link;
  }

  async read(entry: AttEntry): Promise<number[]> {
    const link = this.link;
    if (entry.kind === KIND_CHAR_VALUE) {
      const characteristic =
        link.characteristics.get(entry.serviceIndex + ':' + entry.characteristicIndex);
      if (characteristic === undefined) return [];
      const result = await link.device.readCharacteristicValue(characteristic);
      return bufferBytes(result.characteristicValue);
    }
    const descriptor = link.descriptors.get(entry.serviceIndex + ':' +
      entry.characteristicIndex + ':' + entry.descriptorIndex);
    if (descriptor === undefined) return [];
    const result = await link.device.readDescriptorValue(descriptor);
    return bufferBytes(result.descriptorValue);
  }

  async write(entry: AttEntry, value: number[], withResponse: boolean): Promise<void> {
    const link = this.link;
    if (entry.kind === KIND_CHAR_VALUE) {
      const characteristic =
        link.characteristics.get(entry.serviceIndex + ':' + entry.characteristicIndex);
      if (characteristic === undefined) throw new Error('no characteristic for the write');
      const target: ble.BLECharacteristic = {
        serviceUuid: characteristic.serviceUuid,
        characteristicUuid: characteristic.characteristicUuid,
        characteristicValue: bytesBuffer(value),
        descriptors: characteristic.descriptors,
      };
      await link.device.writeCharacteristicValue(target,
        withResponse ? ble.GattWriteType.WRITE : ble.GattWriteType.WRITE_NO_RESPONSE);
      return;
    }
    const descriptor = link.descriptors.get(entry.serviceIndex + ':' +
      entry.characteristicIndex + ':' + entry.descriptorIndex);
    if (descriptor === undefined) throw new Error('no descriptor for the write');
    const target: ble.BLEDescriptor = {
      serviceUuid: descriptor.serviceUuid,
      characteristicUuid: descriptor.characteristicUuid,
      descriptorUuid: descriptor.descriptorUuid,
      descriptorValue: bytesBuffer(value),
    };
    await link.device.writeDescriptorValue(target);
  }

  async setNotify(cccd: AttEntry, on: boolean): Promise<void> {
    const characteristic = this.link.valueHandleChars.get(cccd.cccdFor);
    if (characteristic === undefined) throw new Error('no characteristic for the subscription');
    await this.link.device.setCharacteristicChangeNotification(characteristic, on);
  }

  maximumWriteLength(withResponse: boolean): number {
    return this.link.radioWriteLength;
  }
}

// Whether the advertisement already carries a complete local name: AD type 8
// (shortened) or 9 (complete) that fits in the packet. A name cut off by the
// 31-byte limit is completed from the scan response instead.
function hasLocalName(data: number[]): boolean {
  let index = 0;
  while (index + 1 < data.length) {
    const length = data[index];
    if (length === 0 || index + 1 + length > data.length)
      return false;
    if (data[index + 1] === 0x08 || data[index + 1] === 0x09)
      return true;
    index += length + 1;
  }
  return false;
}

// One complete-local-name AD structure for the scan response's 31-byte
// payload, in UTF-8 and cut on a character boundary.
function nameStructure(name: string): number[] {
  const bytes: number[] = [];
  for (let index = 0; index < name.length; ++index) {
    const code = name.charCodeAt(index);
    const encoded: number[] = code < 0x80 ? [code] :
      code < 0x800 ? [0xc0 | (code >> 6), 0x80 | (code & 0x3f)] :
      [0xe0 | (code >> 12), 0x80 | ((code >> 6) & 0x3f), 0x80 | (code & 0x3f)];
    if (bytes.length + encoded.length > 29)
      break;
    for (const byte of encoded) bytes.push(byte);
  }
  return [bytes.length + 1, 0x09].concat(bytes);
}

export class BluetoothController {
  private specs: CommandSpec[] = commandSpecs();
  private byOpcode: Map<number, CommandSpec> = new Map<number, CommandSpec>();
  private bitmap: number[] = new Array<number>(64).fill(0);
  // The controller's stored values, as the stack sets them.
  private eventMask: number[] = DEFAULT_PRIMARY_MASK.slice();
  private eventMaskPage2: number[] = [0, 0, 0, 0, 0, 0, 0, 0];
  private leEventMask: number[] = DEFAULT_LE_MASK.slice();
  private hostFeatures: number[] = [0, 0, 0, 0, 0, 0, 0, 0];
  private localName: number[] = new Array<number>(248).fill(0);
  private classOfDevice: number[] = [0, 0, 0];
  private pageTimeout = 0x2000;
  private scanEnable = 0;
  private randomAddress: number[] = [1, 0, 0, 0, 0, 0];
  private scanEnabled = false;
  private scanActive = false;
  private scanUsesAcceptList = false;
  private scanning = false;
  private acceptList: AcceptListEntry[] = [];
  private address: number[] = BluetoothController.randomAddress();
  private pending: PendingConnection | undefined = undefined;
  private links: Map<number, Link> = new Map<number, Link>();
  private nextHandle = 1;
  private attemptSerial = 0;

  constructor() {
    for (const spec of this.specs) {
      this.byOpcode.set(spec.opcode, spec);
      if (spec.supported >= 0) {
        const octet = spec.supported >> 3;
        if (octet < 64)
          this.bitmap[octet] |= 1 << (spec.supported & 7);
      }
    }
  }

  private static randomAddress(): number[] {
    const bytes: number[] = [0, 0, 0, 0, 0, 0];
    for (let index = 0; index < 6; ++index)
      bytes[index] = Math.floor(Math.random() * 256);
    bytes[5] = (bytes[5] & 0xfc) | 0x02;
    return bytes;
  }

  private open(): void {
    // The HAL connects again after each restart of its stack.
    terminal.bluetoothReady();
    hilog.info(0x0000, 'OhdroidBluetooth', 'controller ready');
  }

  closed(): void {
    this.stopScan();
    this.endAllLinks();
    hilog.info(0x0000, 'OhdroidBluetooth', 'guest stack closed');
  }

  handleFrame(text: string): void {
    let frame: HciFrame;
    try {
      frame = JSON.parse(text) as HciFrame;
    } catch (err) {
      return;
    }
    if (frame.kind === CONTROL_OPEN) {
      this.open();
      return;
    }
    if (frame.kind === CONTROL_CLOSED) {
      this.closed();
      return;
    }
    if (frame.cmd !== undefined) {
      this.execute(frame.cmd, fromHex(frame.params ?? ''));
      return;
    }
    if (frame.acl !== undefined) {
      this.aclData(frame.acl, fromHex(frame.data ?? ''));
      return;
    }
  }

  private event(code: number, parameters: number[]): void {
    terminal.bluetoothEvent(code, toHex(parameters));
  }

  private complete(opcode: number, returns: number[]): void {
    this.event(EVENT_COMMAND_COMPLETE, [1].concat(le16(opcode), returns));
  }

  private status(opcode: number, status: number): void {
    this.event(EVENT_COMMAND_STATUS, [status, 1].concat(le16(opcode)));
  }

  private refuse(spec: CommandSpec, status: number): void {
    if (spec.status) {
      this.status(spec.opcode, status);
    } else {
      const returns: number[] = [status];
      while (returns.length < spec.returns) returns.push(0);
      this.complete(spec.opcode, returns);
    }
  }

  private execute(opcode: number, params: number[]): void {
    const spec = this.byOpcode.get(opcode);
    if (spec === undefined) {
      if (opcode >> 10 === 0x3f || STATUS_OPCODES.indexOf(opcode) >= 0)
        this.status(opcode, STATUS_UNKNOWN_COMMAND);
      else
        this.complete(opcode, [STATUS_UNKNOWN_COMMAND]);
      return;
    }
    if (params.length < spec.minimum) {
      this.refuse(spec, STATUS_INVALID_PARAMETERS);
      return;
    }
    this.run(spec, params);
  }

  private ok(opcode: number, more: number[]): void {
    this.complete(opcode, [STATUS_SUCCESS].concat(more));
  }

  private run(spec: CommandSpec, p: number[]): void {
    switch (spec.action) {
      case 'reset':
        this.reset();
        this.ok(spec.opcode, []);
        break;
      case 'setEventMask':
        this.eventMask = p.slice(0, 8);
        this.ok(spec.opcode, []);
        break;
      case 'setEventMaskPage2':
        this.eventMaskPage2 = p.slice(0, 8);
        this.ok(spec.opcode, []);
        break;
      case 'leSetEventMask':
        this.leEventMask = p.slice(0, 8);
        this.ok(spec.opcode, []);
        break;
      case 'writeLEHostSupport':
        this.ok(spec.opcode, []);
        break;
      case 'writeSimplePairing':
        this.ok(spec.opcode, []);
        break;
      case 'writeSecureConnectionsHost':
        this.ok(spec.opcode, []);
        break;
      case 'readLocalVersion':
        this.ok(spec.opcode, [HCI_VERSION, 0, 0, HCI_VERSION, COMPANY & 0xff, COMPANY >> 8, 0, 0]);
        break;
      case 'readLocalCommands':
        this.ok(spec.opcode, this.bitmap.slice());
        break;
      case 'readLocalFeatures':
        this.ok(spec.opcode, LMP_FEATURES.slice());
        break;
      case 'readLocalExtendedFeatures':
        if (p[0] === 0) this.ok(spec.opcode, [0, 2].concat(LMP_FEATURES));
        else if (p[0] === 1) this.ok(spec.opcode, [1, 2].concat(this.hostFeatures));
        else if (p[0] === 2) this.ok(spec.opcode, [2, 2, 0, 0, 0, 0, 0, 0, 0, 0]);
        else this.refuse(spec, STATUS_INVALID_PARAMETERS);
        break;
      case 'readBufferSize':
        this.ok(spec.opcode, [0xfd, 0x03, 0, 4, 0, 0, 0]);
        break;
      case 'readBdAddr':
        this.ok(spec.opcode, this.address.slice());
        break;
      case 'leReadBufferSize':
        this.ok(spec.opcode, le16(MAX_ACL_DATA).concat([LE_CREDITS]));
        break;
      case 'leReadFeatures':
        this.ok(spec.opcode, LE_FEATURES.slice());
        break;
      case 'leReadStates':
        this.ok(spec.opcode, LE_STATES.slice());
        break;
      case 'leReadAcceptListSize':
        this.ok(spec.opcode, [ACCEPT_LIST_SIZE]);
        break;
      case 'leReadAdvertisingTxPower':
        this.ok(spec.opcode, [0]);
        break;
      case 'leRand': {
        const bytes: number[] = [];
        for (let index = 0; index < 8; ++index) bytes.push(Math.floor(Math.random() * 256));
        this.ok(spec.opcode, bytes);
        break;
      }
      case 'writeLocalName':
        this.localName = p.slice(0, 248);
        while (this.localName.length < 248) this.localName.push(0);
        this.ok(spec.opcode, []);
        break;
      case 'readLocalName':
        this.ok(spec.opcode, this.localName.slice());
        break;
      case 'writeClassOfDevice':
        this.classOfDevice = p.slice(0, 3);
        this.ok(spec.opcode, []);
        break;
      case 'readClassOfDevice':
        this.ok(spec.opcode, this.classOfDevice.slice());
        break;
      case 'readPageTimeout':
        this.ok(spec.opcode, le16(this.pageTimeout));
        break;
      case 'writePageTimeout':
        if (((p[0] | (p[1] << 8)) & 0xffff) === 0) this.refuse(spec, STATUS_INVALID_PARAMETERS);
        else {
          this.pageTimeout = p[0] | (p[1] << 8);
          this.ok(spec.opcode, []);
        }
        break;
      case 'readScanEnable':
        this.ok(spec.opcode, [this.scanEnable]);
        break;
      case 'writeScanEnable':
        if (p[0] > 3) this.refuse(spec, STATUS_INVALID_PARAMETERS);
        else {
          this.scanEnable = p[0];
          this.ok(spec.opcode, []);
        }
        break;
      case 'accept':
        this.ok(spec.opcode, []);
        break;
      case 'refuse':
        this.refuse(spec, STATUS_COMMAND_DISALLOWED);
        break;
      case 'deleteStoredLinkKey':
        this.ok(spec.opcode, [0, 0]);
        break;
      case 'completedPackets': {
        // A valid Host Number Of Completed Packets command has no reply.
        if (p[0] === 0 || p.length !== 1 + p[0] * 4) this.refuse(spec, STATUS_INVALID_PARAMETERS);
        break;
      }
      case 'leSetRandomAddress':
        this.randomAddress = p.slice(0, 6);
        this.ok(spec.opcode, []);
        break;
      case 'leSetChannelClassification':
        this.ok(spec.opcode, []);
        break;
      case 'leSetAdvertisingParameters':
      case 'leSetAdvertisingData':
      case 'leSetScanResponseData':
      case 'leSetAdvertisingEnable':
        this.ok(spec.opcode, []);
        break;
      case 'leSetScanParameters':
        if (this.scanEnabled) this.refuse(spec, STATUS_COMMAND_DISALLOWED);
        else {
          this.scanActive = p[0] === 1;
          this.scanUsesAcceptList = (p[6] & 1) !== 0;
          this.ok(spec.opcode, []);
        }
        break;
      case 'leSetScanEnable':
        if (p[0] > 1 || p[1] > 1) this.refuse(spec, STATUS_INVALID_PARAMETERS);
        else {
          this.scanEnabled = p[0] === 1;
          if (this.applyScan()) {
            this.ok(spec.opcode, []);
          } else {
            this.scanEnabled = false;
            this.refuse(spec, STATUS_COMMAND_DISALLOWED);
          }
        }
        break;
      case 'leClearAcceptList':
      case 'leAddAcceptList':
      case 'leRemoveAcceptList':
        this.updateAcceptList(spec, p);
        break;
      case 'leCreateConnection':
        this.leCreateConnection(p);
        break;
      case 'leCreateConnectionCancel':
        this.cancelConnection(spec);
        break;
      case 'disconnect':
        this.disconnectLink(p, spec);
        break;
      case 'leConnectionUpdate':
        this.updateConnection(spec, p);
        break;
      case 'leReadRemoteFeatures':
      case 'readRemoteVersion':
        this.readRemoteInformation(spec, p);
        break;
      case 'readRssi':
        this.readRssi(spec, p);
        break;
      case 'leStartEncryption':
        this.status(spec.opcode, STATUS_COMMAND_DISALLOWED);
        break;
      case 'inquiry':
        this.status(spec.opcode, STATUS_SUCCESS);
        this.event(0x01, [STATUS_SUCCESS]);
        break;
      case 'inquiryCancel':
      case 'createConnectionCancel':
      case 'remoteNameRequestCancel':
        this.refuse(spec, STATUS_COMMAND_DISALLOWED);
        break;
      case 'createConnection':
        this.status(spec.opcode, STATUS_SUCCESS);
        this.event(0x03, [0x04, 0, 0].concat(this.randomAddress.slice(0, 6), [1, 0]));
        break;
      case 'remoteNameRequest':
        this.status(spec.opcode, STATUS_SUCCESS);
        this.event(0x07, [0x02].concat(p.slice(0, 6), new Array<number>(248).fill(0)));
        break;
      default:
        this.ok(spec.opcode, []);
        break;
    }
  }

  private reset(): void {
    this.eventMask = DEFAULT_PRIMARY_MASK.slice();
    this.eventMaskPage2 = [0, 0, 0, 0, 0, 0, 0, 0];
    this.leEventMask = DEFAULT_LE_MASK.slice();
    this.scanEnable = 0;
    this.scanEnabled = false;
    this.scanActive = false;
    this.scanUsesAcceptList = false;
    this.acceptList = [];
    this.stopScan();
    this.endAllLinks();
  }

  // The controller lost its state (HCI Reset or the guest's stack closed):
  // radio connections end without events the guest no longer wants.
  private endAllLinks(): void {
    const pending = this.pending;
    this.pending = undefined;
    if (pending !== undefined) {
      this.clearAttemptTimers(pending);
      this.closeAttemptDevice(pending);
    }
    this.links.forEach((link: Link): void => {
      try {
        link.device.off('BLEConnectionStateChange');
        link.device.close();
      } catch (err) {
        hilog.warn(0x0000, 'OhdroidBluetooth', 'cannot close a link: %{public}s', JSON.stringify(err));
      }
    });
    this.links.clear();
  }

  private findLinkByAddress(address: number[]): Link | undefined {
    let found: Link | undefined = undefined;
    this.links.forEach((link: Link): void => {
      if (found !== undefined || link.address.length !== address.length)
        return;
      let same = true;
      for (let index = 0; index < address.length; ++index) {
        if (link.address[index] !== address[index]) {
          same = false;
          break;
        }
      }
      if (same) found = link;
    });
    return found;
  }

  private allocateHandle(): number {
    for (let count = 0; count < 0x0eff; ++count) {
      const handle = this.nextHandle;
      this.nextHandle = handle >= 0x0eff ? 1 : handle + 1;
      if (!this.links.has(handle)) return handle;
    }
    return 0;
  }

  private clearAttemptTimers(pending: PendingConnection): void {
    if (pending.attemptTimer !== 0) {
      clearTimeout(pending.attemptTimer);
      pending.attemptTimer = 0;
    }
    if (pending.waitTimer !== 0) {
      clearTimeout(pending.waitTimer);
      pending.waitTimer = 0;
    }
  }

  private closeAttemptDevice(pending: PendingConnection): void {
    const device = pending.device;
    pending.device = undefined;
    if (device === undefined) return;
    try {
      device.off('BLEConnectionStateChange');
      device.close();
    } catch (err) {
      hilog.warn(0x0000, 'OhdroidBluetooth', 'cannot close a failed attempt: %{public}s',
        JSON.stringify(err));
    }
  }

  // LE Create Connection: validate the parameters as the specification and
  // Andarium do, open the procedure, and let the device's GATT client connect
  // to the peer. A failure retries after one and two seconds; the third ends
  // the procedure with 0x3e. The accept-list policy stays open if every entry
  // is already connected, so an entry can be tried when its link ends.
  private leCreateConnection(p: number[]): void {
    const opcode = 0x200d;
    if (p.length < 25) {
      this.status(opcode, STATUS_INVALID_PARAMETERS);
      return;
    }
    const scanInterval = p[0] | (p[1] << 8);
    const scanWindow = p[2] | (p[3] << 8);
    const policy = p[4];
    const peerType = p[5];
    const ownType = p[12];
    const minimum = p[13] | (p[14] << 8);
    const maximum = p[15] | (p[16] << 8);
    const latency = p[17] | (p[18] << 8);
    const timeout = p[19] | (p[20] << 8);
    const valid = scanInterval >= 4 && scanInterval <= 0x4000 &&
      scanWindow >= 4 && scanWindow <= 0x4000 && scanWindow <= scanInterval &&
      policy <= 1 && peerType <= 1 && ownType <= 3 &&
      connectionParametersValid(minimum, maximum, latency, timeout);
    if (!valid) {
      this.status(opcode, STATUS_INVALID_PARAMETERS);
      return;
    }
    if (this.pending !== undefined) {
      this.status(opcode, STATUS_COMMAND_DISALLOWED);
      return;
    }
    const peer = p.slice(6, 12);
    if (policy === 0 && this.findLinkByAddress(peer) !== undefined) {
      this.status(opcode, STATUS_REJECTED_SECURITY);
      return;
    }
    this.status(opcode, STATUS_SUCCESS);
    const pending: PendingConnection = {
      peer: peer, peerType: peerType, usesAcceptList: policy === 1, exhaustedPeers: new Set<string>(),
      interval: maximum, latency: latency, timeout: timeout,
      failures: 0, attempt: 0, device: undefined, attemptTimer: 0, waitTimer: 0,
    };
    this.pending = pending;
    this.startPendingIfRoom();
  }

  private updateAcceptList(spec: CommandSpec, params: number[]): void {
    if (this.pending?.usesAcceptList || (this.scanEnabled && this.scanUsesAcceptList)) {
      this.refuse(spec, STATUS_COMMAND_DISALLOWED);
      return;
    }
    if (spec.opcode === 0x2010) {
      this.acceptList = [];
    } else {
      const type = params[0];
      if (type > 1) {
        this.refuse(spec, STATUS_INVALID_PARAMETERS);
        return;
      }
      const address = params.slice(1, 7);
      const addressKey = toHex(address);
      const index = this.acceptList.findIndex((entry: AcceptListEntry): boolean =>
        entry.type === type && toHex(entry.address) === addressKey);
      if (spec.opcode === 0x2012) {
        if (index >= 0) this.acceptList.splice(index, 1);
      } else if (index < 0) {
        if (this.acceptList.length >= ACCEPT_LIST_SIZE) {
          this.refuse(spec, STATUS_MEMORY_CAPACITY_EXCEEDED);
          return;
        }
        this.acceptList.push({ address: address, type: type });
      }
    }
    this.ok(spec.opcode, []);
  }

  private nextAcceptedPeer(pending: PendingConnection): AcceptListEntry | undefined {
    return this.acceptList.find((entry: AcceptListEntry): boolean =>
      !pending.exhaustedPeers.has(`${entry.type}:${toHex(entry.address)}`) &&
      this.findLinkByAddress(entry.address) === undefined);
  }

  private updateConnection(spec: CommandSpec, params: number[]): void {
    const handle = params[0] | (params[1] << 8);
    const minimum = params[2] | (params[3] << 8);
    const maximum = params[4] | (params[5] << 8);
    const latency = params[6] | (params[7] << 8);
    const timeout = params[8] | (params[9] << 8);
    if (!connectionParametersValid(minimum, maximum, latency, timeout)) {
      this.status(spec.opcode, STATUS_INVALID_PARAMETERS);
      return;
    }
    if (!this.links.has(handle)) {
      this.status(spec.opcode, STATUS_UNKNOWN_HANDLE);
      return;
    }
    // As upstream does, report the virtual link parameters to Android. The
    // host radio manages its physical connection separately.
    this.status(spec.opcode, STATUS_SUCCESS);
    this.event(EVENT_LE_META, [LE_CONNECTION_UPDATE_COMPLETE, STATUS_SUCCESS].concat(
      le16(handle), le16(maximum), le16(latency), le16(timeout)));
  }

  private readRemoteInformation(spec: CommandSpec, params: number[]): void {
    const handle = params[0] | (params[1] << 8);
    if (!this.links.has(handle)) {
      this.status(spec.opcode, STATUS_UNKNOWN_HANDLE);
      return;
    }
    this.status(spec.opcode, STATUS_SUCCESS);
    if (spec.opcode === 0x2016) {
      this.event(EVENT_LE_META, [LE_REMOTE_FEATURES_COMPLETE, STATUS_SUCCESS].concat(le16(handle), LE_FEATURES));
    } else {
      this.event(EVENT_REMOTE_VERSION_COMPLETE, [STATUS_SUCCESS].concat(le16(handle), [HCI_VERSION],
        le16(COMPANY), le16(0)));
    }
  }

  private readRssi(spec: CommandSpec, params: number[]): void {
    const handle = params[0] | (params[1] << 8);
    const link = this.links.get(handle);
    if (link === undefined) {
      this.complete(spec.opcode, [STATUS_UNKNOWN_HANDLE].concat(le16(handle), [0]));
      return;
    }
    this.ok(spec.opcode, le16(handle).concat([link.rssi & 0xff]));
    try {
      link.device.getRssiValue().then((rssi: number): void => {
        link.rssi = rssi;
      }).catch((): void => {});
    } catch (err) {
      // Keep the last reading if the radio cannot refresh it.
    }
  }

  private startAttempt(): void {
    const pending = this.pending;
    if (pending === undefined || this.links.size >= MAX_LINKS) return;
    if (pending.usesAcceptList && pending.attempt === 0) {
      const peer = this.nextAcceptedPeer(pending);
      if (peer === undefined) return;
      pending.peer = peer.address;
      pending.peerType = peer.type;
    }
    const attempt = ++this.attemptSerial;
    pending.attempt = attempt;
    let created: ble.GattClientDevice | undefined = undefined;
    try {
      created = ble.createGattClientDevice(addressText(pending.peer));
    } catch (err) {
      hilog.warn(0x0000, 'OhdroidBluetooth', 'cannot create the GATT client: %{public}s',
        JSON.stringify(err));
    }
    if (created === undefined) {
      this.connectFailed(attempt);
      return;
    }
    const device = created;
    pending.device = device;
    try {
      device.on('BLEConnectionStateChange', (state: ble.BLEConnectionChangeState): void => {
        this.onConnectionState(attempt, state);
      });
      device.connect();
    } catch (err) {
      hilog.warn(0x0000, 'OhdroidBluetooth', 'cannot connect: %{public}s', JSON.stringify(err));
      this.connectFailed(attempt);
      return;
    }
    pending.attemptTimer = setTimeout((): void => {
      this.connectTimedOut(attempt);
    }, CONNECT_ATTEMPT_TIMEOUT_MS);
    hilog.info(0x0000, 'OhdroidBluetooth', 'connecting %{public}s attempt=%{public}d',
      addressText(pending.peer), attempt);
  }

  private onConnectionState(attempt: number, state: ble.BLEConnectionChangeState): void {
    const pending = this.pending;
    if (pending === undefined || pending.attempt !== attempt) {
      this.onPublishedLinkState(attempt, state);
      return;
    }
    if (state.state === constant.ProfileConnectionState.STATE_CONNECTED) {
      this.publishConnection(pending);
      return;
    }
    if (state.state === constant.ProfileConnectionState.STATE_DISCONNECTED) {
      hilog.info(0x0000, 'OhdroidBluetooth', 'connect failed reason=%{public}d',
        state.reason === undefined ? 0 : state.reason);
      this.connectFailed(attempt);
    }
  }

  private onPublishedLinkState(attempt: number, state: ble.BLEConnectionChangeState): void {
    if (state.state !== constant.ProfileConnectionState.STATE_DISCONNECTED) return;
    const link = this.findLinkByAddress(addressBytes(state.deviceId));
    if (link?.attempt === attempt) this.endLink(link.handle, 0x08);
  }

  private publishConnection(pending: PendingConnection): void {
    this.clearAttemptTimers(pending);
    const device = pending.device;
    const handle = this.allocateHandle();
    this.pending = undefined;
    pending.device = undefined;
    if (device === undefined || handle === 0) {
      if (device !== undefined) {
        try {
          device.off('BLEConnectionStateChange');
          device.close();
        } catch (err) {
          hilog.warn(0x0000, 'OhdroidBluetooth', 'cannot close an unplaced link: %{public}s',
            JSON.stringify(err));
        }
      }
      return;
    }
    const link: Link = {
      handle: handle, attempt: pending.attempt, address: pending.peer.slice(0, 6), type: pending.peerType,
      device: device, reassembler: new L2capReassembler(), smp: new SmpRefusal(),
      att: undefined, attQueue: [], characteristics: new Map<string, ble.BLECharacteristic>(),
      descriptors: new Map<string, ble.BLEDescriptor>(),
      valueHandleChars: new Map<number, ble.BLECharacteristic>(),
      charValueHandles: new Map<string, number>(), radioWriteLength: 20, rssi: 127,
    };
    this.links.set(handle, link);
    this.connectionComplete(STATUS_SUCCESS, handle, pending.peer, pending.peerType,
      pending.interval, pending.latency, pending.timeout);
    hilog.info(0x0000, 'OhdroidBluetooth', 'link connected handle=%{public}d peer=%{public}s',
      handle, addressText(pending.peer));
    void this.discover(link);
  }

  private connectTimedOut(attempt: number): void {
    const pending = this.pending;
    if (pending === undefined || pending.attempt !== attempt) return;
    hilog.info(0x0000, 'OhdroidBluetooth', 'connect timed out attempt=%{public}d', attempt);
    this.connectFailed(attempt);
  }

  private connectFailed(attempt: number): void {
    const pending = this.pending;
    if (pending === undefined || pending.attempt !== attempt) return;
    this.clearAttemptTimers(pending);
    this.closeAttemptDevice(pending);
    pending.failures += 1;
    if (pending.failures > CONNECT_RETRY_DELAYS_MS.length) {
      if (pending.usesAcceptList) {
        pending.exhaustedPeers.add(`${pending.peerType}:${toHex(pending.peer)}`);
        if (this.nextAcceptedPeer(pending) !== undefined) {
          pending.attempt = 0;
          pending.failures = 0;
          this.startAttempt();
          return;
        }
      }
      this.finishPending(pending);
      return;
    }
    const delay = CONNECT_RETRY_DELAYS_MS[pending.failures - 1];
    pending.waitTimer = setTimeout((): void => {
      this.startAttempt();
    }, delay);
  }

  private finishPending(pending: PendingConnection): void {
    this.closeAttemptDevice(pending);
    this.pending = undefined;
    this.connectionComplete(STATUS_CONNECTION_FAILED, 0, pending.peer, pending.peerType, 0, 0, 0);
    hilog.info(0x0000, 'OhdroidBluetooth', 'connection failed peer=%{public}s',
      addressText(pending.peer));
  }

  private cancelConnection(spec: CommandSpec): void {
    const pending = this.pending;
    if (pending === undefined) {
      this.refuse(spec, STATUS_COMMAND_DISALLOWED);
      return;
    }
    this.clearAttemptTimers(pending);
    this.closeAttemptDevice(pending);
    this.pending = undefined;
    this.ok(spec.opcode, []);
    this.connectionComplete(STATUS_UNKNOWN_HANDLE, 0, [], 0, 0, 0, 0);
  }

  private disconnectLink(p: number[], spec: CommandSpec): void {
    if (p.length < 3) {
      this.refuse(spec, STATUS_INVALID_PARAMETERS);
      return;
    }
    const handle = p[0] | (p[1] << 8);
    const link = this.links.get(handle);
    if (link === undefined) {
      this.refuse(spec, STATUS_UNKNOWN_HANDLE);
      return;
    }
    this.status(spec.opcode, STATUS_SUCCESS);
    try {
      link.device.disconnect();
    } catch (err) {
      hilog.warn(0x0000, 'OhdroidBluetooth', 'cannot ask the link to go: %{public}s',
        JSON.stringify(err));
    }
    this.endLink(handle, STATUS_LOCAL_HOST_TERMINATED);
  }

  private endLink(handle: number, reason: number): void {
    const link = this.links.get(handle);
    if (link === undefined) return;
    this.links.delete(handle);
    try {
      link.device.off('BLEConnectionStateChange');
      link.device.off('BLECharacteristicChange');
      link.device.off('BLEMtuChange');
      link.device.close();
    } catch (err) {
      hilog.warn(0x0000, 'OhdroidBluetooth', 'cannot close the link: %{public}s', JSON.stringify(err));
    }
    this.event(EVENT_DISCONNECTION_COMPLETE, [0].concat(le16(handle), [reason]));
    this.startPendingIfRoom();
  }

  private startPendingIfRoom(): void {
    const pending = this.pending;
    if (pending !== undefined && pending.attempt === 0 && pending.waitTimer === 0 &&
        this.links.size < MAX_LINKS)
      this.startAttempt();
  }

  private connectionComplete(status: number, handle: number, peer: number[], peerType: number,
    interval: number, latency: number, timeout: number): void {
    const parameters: number[] = [LE_CONNECTION_COMPLETE, status];
    const body = le16(handle).concat([0, peerType], peer, le16(interval), le16(latency),
      le16(timeout), [0]);
    this.event(EVENT_LE_META, parameters.concat(body));
  }

  // An ACL packet from the guest: its fragments feed the link's L2CAP
  // reassembler. Signaling commands and pairing PDUs are answered here; ATT
  // PDUs will go to the ATT server. Every packet is completed so the stack's
  // credits do not stall.
  private aclData(handleFlags: number, data: number[]): void {
    if (data.length > MAX_ACL_DATA) return;
    const handle = handleFlags & 0x0fff;
    const link = this.links.get(handle);
    if (link === undefined) return;
    const boundary = (handleFlags >> 12) & 0x3;
    for (const item of link.reassembler.feed(boundary, data)) {
      if (item.dropped) {
        hilog.info(0x0000, 'OhdroidBluetooth', 'l2cap drop handle=%{public}d', handle);
        continue;
      }
      if (item.channel === L2CAP_SIGNALING) {
        const answer = l2capSignalingAnswer(item.payload);
        if (answer !== undefined) this.sendL2cap(link, L2CAP_SIGNALING, answer);
        continue;
      }
      if (item.channel === L2CAP_SMP) {
        const answer = link.smp.answer(item.payload, Date.now());
        if (answer !== undefined) this.sendL2cap(link, L2CAP_SMP, answer);
        continue;
      }
      if (item.channel === L2CAP_ATT) {
        if (link.att === undefined) {
          // The radio's discovery is still running: the guest's first
          // requests wait here for the table they name.
          if (link.attQueue.length < 8) link.attQueue.push(item.payload);
        } else {
          link.att.handle(item.payload);
        }
      }
    }
    this.completedPackets(handle, 1);
  }

  private sendL2cap(link: Link, channel: number, payload: number[]): void {
    this.sendAcl(link, l2capFrame(channel, payload));
  }

  // The advertised LE credits apply to packets sent by Android. On the way
  // back, the vsock stream transports each fragment in order.
  private sendAcl(link: Link, pdu: number[]): void {
    let offset = 0;
    while (offset < pdu.length) {
      const count = Math.min(MAX_ACL_DATA, pdu.length - offset);
      const boundary = offset === 0 ? 2 : 1;
      const data = pdu.slice(offset, offset + count);
      terminal.bluetoothAcl(link.handle | (boundary << 12), toHex(data));
      offset += count;
    }
  }

  private completedPackets(handle: number, count: number): void {
    this.event(EVENT_NUMBER_OF_COMPLETED_PACKETS, [1].concat(le16(handle), le16(count)));
  }

  // After the link is up, the radio's GATT database becomes the ATT table the
  // guest sees. The guest's first requests may arrive before the discovery
  // finishes: they wait in the link's queue for it.
  private async discover(link: Link): Promise<void> {
    let services: ble.GattService[] = [];
    try {
      services = await link.device.getServices();
    } catch (err) {
      hilog.warn(0x0000, 'OhdroidBluetooth', 'cannot discover: %{public}s', JSON.stringify(err));
      if (this.links.get(link.handle) === link) this.endLink(link.handle, 0x1f);
      return;
    }
    if (this.links.get(link.handle) !== link) return;
    let name = '';
    try {
      name = await link.device.getDeviceName();
    } catch (err) {
      name = '';
    }
    if (this.links.get(link.handle) !== link) return;
    const table = AttTable.build(this.peerTree(services, link, name));
    this.recordHandles(table, link);
    link.att = new AttServer(table, this.radioFor(link), (pdu: number[]): void => {
      this.sendL2cap(link, L2CAP_ATT, pdu);
    });
    try {
      link.device.on('BLECharacteristicChange', (change: ble.BLECharacteristic): void => {
        this.onCharacteristicChange(link, change);
      });
      link.device.on('BLEMtuChange', (mtu: number): void => {
        link.radioWriteLength = Math.max(mtu - 3, 20);
      });
      link.device.setBLEMtuSize(517);
    } catch (err) {
      hilog.warn(0x0000, 'OhdroidBluetooth', 'cannot watch the link: %{public}s',
        JSON.stringify(err));
    }
    for (const pdu of link.attQueue) link.att.handle(pdu);
    link.attQueue = [];
    hilog.info(0x0000, 'OhdroidBluetooth',
      'att ready handle=%{public}d services=%{public}d handles=%{public}d',
      link.handle, services.length, table.lastHandle);
  }

  private peerTree(services: ble.GattService[], link: Link, name: string): PeerTree {
    const tree: PeerTree = { name: name, services: [] };
    for (let serviceIndex = 0; serviceIndex < services.length; ++serviceIndex) {
      const service = services[serviceIndex];
      const peerService: PeerService = {
        uuid: canonicalUuid(service.serviceUuid),
        primary: service.isPrimary,
        characteristics: [],
      };
      for (let characteristicIndex = 0; characteristicIndex < service.characteristics.length;
        ++characteristicIndex) {
        const characteristic = service.characteristics[characteristicIndex];
        const peerDescriptors: PeerDescriptor[] = [];
        for (let descriptorIndex = 0; descriptorIndex < characteristic.descriptors.length;
          ++descriptorIndex) {
          const descriptor = characteristic.descriptors[descriptorIndex];
          peerDescriptors.push({
            uuid: canonicalUuid(descriptor.descriptorUuid),
            value: bufferBytes(descriptor.descriptorValue),
          });
          link.descriptors.set(serviceIndex + ':' + characteristicIndex + ':' + descriptorIndex,
            descriptor);
        }
        peerService.characteristics.push({
          uuid: canonicalUuid(characteristic.characteristicUuid),
          properties: propertiesByte(characteristic.properties),
          value: bufferBytes(characteristic.characteristicValue),
          descriptors: peerDescriptors,
        });
        link.characteristics.set(serviceIndex + ':' + characteristicIndex, characteristic);
      }
      tree.services.push(peerService);
    }
    return tree;
  }

  private recordHandles(table: AttTable, link: Link): void {
    link.characteristics.forEach((characteristic: ble.BLECharacteristic, key: string): void => {
      const parts = key.split(':');
      const handle = table.valueHandle(Number(parts[0]), Number(parts[1]));
      if (handle === undefined) return;
      link.valueHandleChars.set(handle, characteristic);
      link.charValueHandles.set(
        canonicalUuid(characteristic.serviceUuid) + '/' +
        canonicalUuid(characteristic.characteristicUuid), handle);
    });
  }

  private radioFor(link: Link): AttRadio {
    return new OhosAttRadio(link);
  }

  private onCharacteristicChange(link: Link, change: ble.BLECharacteristic): void {
    if (!this.links.has(link.handle) || link.att === undefined) return;
    const key = canonicalUuid(change.serviceUuid) + '/' +
      canonicalUuid(change.characteristicUuid);
    const handle = link.charValueHandles.get(key);
    if (handle === undefined) return;
    link.att.notify(handle, bufferBytes(change.characteristicValue));
  }

  // The scan follows the stack only while LE Set Scan Enable says so. Returns
  // false when the device's scanner cannot start, so the command is refused
  // rather than acknowledged.
  private applyScan(): boolean {
    if (this.scanEnabled && !this.scanning) {
      if (!this.startScan()) return false;
    }
    if (!this.scanEnabled) this.stopScan();
    return true;
  }

  private startScan(): boolean {
    try {
      ble.on('BLEDeviceFind', (results: Array<ble.ScanResult>): void => {
        this.report(results);
      });
      const options: ble.ScanOptions = {
        interval: 500,
        dutyMode: ble.ScanDuty.SCAN_MODE_LOW_POWER,
        matchMode: ble.MatchMode.MATCH_MODE_AGGRESSIVE,
      };
      // An empty filter array is refused (401); one filter with no conditions
      // matches every advertiser, which is what the API does for null too.
      const matchAll: ble.ScanFilter = {};
      ble.startBLEScan([matchAll], options);
      this.scanning = true;
      hilog.info(0x0000, 'OhdroidBluetooth', 'scan started');
      return true;
    } catch (err) {
      hilog.warn(0x0000, 'OhdroidBluetooth', 'cannot scan: %{public}s', JSON.stringify(err));
      try {
        ble.off('BLEDeviceFind');
      } catch (offErr) {
        hilog.warn(0x0000, 'OhdroidBluetooth', 'cannot drop the scan listener: %{public}s',
          JSON.stringify(offErr));
      }
      return false;
    }
  }

  private stopScan(): void {
    if (!this.scanning) return;
    try {
      ble.stopBLEScan();
      ble.off('BLEDeviceFind');
    } catch (err) {
      hilog.warn(0x0000, 'OhdroidBluetooth', 'cannot stop the scan: %{public}s', JSON.stringify(err));
    }
    this.scanning = false;
    hilog.info(0x0000, 'OhdroidBluetooth', 'scan stopped');
  }

  // Each found device becomes one LE Advertising Report; the stack's own
  // duplicate filter decides what reaches applications. A name that only the
  // scan response carries goes out as a scan-response report of its own, which
  // the stack merges into the device's record.
  private report(results: Array<ble.ScanResult>): void {
    if (!this.scanEnabled) return;
    for (const result of results) {
      const data: number[] = [];
      const raw = result.data;
      if (raw !== undefined) {
        const view = new Uint8Array(raw);
        for (let index = 0; index < view.length && index < 31; ++index) data.push(view[index]);
      }
      const address = addressBytes(result.deviceId);
      if (this.scanUsesAcceptList && !this.acceptList.some((entry: AcceptListEntry): boolean =>
        entry.type === 1 && toHex(entry.address) === toHex(address))) continue;
      const rssi = result.rssi === undefined ? 0 : result.rssi & 0xff;
      this.advertisingReport(result.connectable ? 0 : 3, address, data, rssi);
      if (result.deviceName.length > 0 && !hasLocalName(data)) {
        hilog.info(0x0000, 'OhdroidBluetooth', 'scan response name %{public}s %{public}s',
          result.deviceId, result.deviceName);
        this.advertisingReport(4, address, nameStructure(result.deviceName), rssi);
      }
    }
  }

  private advertisingReport(type: number, address: number[], data: number[], rssi: number): void {
    const parameters: number[] = [1, type, 1];
    for (let index = 0; index < address.length; ++index) parameters.push(address[index]);
    parameters.push(data.length);
    for (let index = 0; index < data.length; ++index) parameters.push(data[index]);
    parameters.push(rssi);
    this.event(EVENT_LE_META, [LE_ADVERTISING_REPORT].concat(parameters));
  }
}
