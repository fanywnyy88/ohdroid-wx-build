// SPDX-License-Identifier: GPL-2.0-or-later
// The attribute table the bridge shows the guest: two synthetic services
// (Generic Access and Generic Attribute) and the peer's own, with handles
// assigned in order from 1. The layout follows AndariumCore's AttTable.swift;
// values the radio holds are marked, so the ATT server asks the radio only
// for those.

export const KIND_SERVICE = 0;
export const KIND_INCLUDE = 1;
export const KIND_CHAR_DECL = 2;
export const KIND_CHAR_VALUE = 3;
export const KIND_DESCRIPTOR = 4;

export const PROP_READ = 0x02;
export const PROP_WRITE_WITHOUT_RESPONSE = 0x04;
export const PROP_WRITE = 0x08;
export const PROP_NOTIFY = 0x10;
export const PROP_INDICATE = 0x20;

export const UUID_PRIMARY_SERVICE = '2800';
export const UUID_SECONDARY_SERVICE = '2801';
export const UUID_CHARACTERISTIC = '2803';
export const UUID_CCCD = '2902';
export const UUID_GAP = '1800';
export const UUID_GATT = '1801';

const MAX_HANDLES = 1024;
const MAX_SERVICES = 64;
const MAX_DESCRIPTORS = 8;

// The peer as the radio discovered it, in the form the table consumes.
export interface PeerDescriptor {
  uuid: string;
  value: number[];
}

export interface PeerCharacteristic {
  uuid: string;
  properties: number;
  value: number[];
  descriptors: PeerDescriptor[];
}

export interface PeerService {
  uuid: string;
  primary: boolean;
  characteristics: PeerCharacteristic[];
}

export interface PeerTree {
  name: string;
  services: PeerService[];
}

export interface AttEntry {
  kind: number;
  uuid: string;
  value: number[];
  holdsValue: boolean;
  readable: boolean;
  writable: boolean;
  writableWithoutResponse: boolean;
  notify: boolean;
  indicate: boolean;
  // For a service: the last handle of its group.
  endGroup: number;
  // For a Client Characteristic Configuration: the characteristic value it configures.
  cccdFor: number;
  serviceIndex: number;
  characteristicIndex: number;
  descriptorIndex: number;
}

export function isDeclarationType(uuid: string): boolean {
  return uuid === UUID_PRIMARY_SERVICE || uuid === UUID_SECONDARY_SERVICE || uuid === UUID_CHARACTERISTIC;
}

// The canonical spelling: a standard 16-bit UUID becomes four hex digits, any
// other 128-bit UUID becomes 32.
export function canonicalUuid(text: string): string {
  const hex = text.replace(/-/g, '').toUpperCase();
  if (hex.length === 32 &&
      hex.startsWith('0000') && hex.endsWith('00001000800000805F9B34FB'))
    return hex.substring(4, 8);
  return hex;
}

export function isShortUuid(uuid: string): boolean {
  return uuid.length === 4;
}

// The UUID as ATT carries it: little-endian, two or sixteen bytes.
export function attUuidBytes(uuid: string): number[] {
  if (isShortUuid(uuid)) {
    const value = parseInt(uuid, 16);
    return [value & 0xff, (value >> 8) & 0xff];
  }
  const bytes: number[] = [];
  for (let index = 15; index >= 0; --index) {
    const value = parseInt(uuid.substring(index * 2, index * 2 + 2), 16);
    bytes.push(isNaN(value) ? 0 : value);
  }
  return bytes;
}

// The canonical spelling of an ATT UUID field of two or sixteen bytes, or ''
// when the length is neither.
export function uuidFromAttBytes(bytes: number[]): string {
  if (bytes.length === 2) {
    const value = bytes[0] | (bytes[1] << 8);
    let text = value.toString(16).toUpperCase();
    while (text.length < 4) text = '0' + text;
    return text;
  }
  if (bytes.length === 16) {
    let text = '';
    for (let index = 15; index >= 0; --index) {
      const value = bytes[index] & 0xff;
      text += (value < 16 ? '0' : '') + value.toString(16).toUpperCase();
    }
    return text;
  }
  return '';
}

function le16(value: number): number[] {
  return [value & 0xff, (value >> 8) & 0xff];
}

export class AttTable {
  readonly entries: AttEntry[] = [];
  // Services, characteristics and descriptors the limits left out.
  omitted = 0;
  // `${serviceIndex}:${characteristicIndex}` -> the characteristic value handle.
  private readonly valueHandles: Map<string, number> = new Map<string, number>();
  // `${serviceIndex}:${characteristicIndex}` -> the CCCD handle.
  private readonly cccdHandles: Map<string, number> = new Map<string, number>();

  static build(tree: PeerTree): AttTable {
    const table = new AttTable();
    table.addSynthetic(tree.name);
    table.addPeer(tree);
    return table;
  }

  get lastHandle(): number {
    return this.entries.length;
  }

  entry(handle: number): AttEntry | undefined {
    return handle >= 1 && handle <= this.entries.length ? this.entries[handle - 1] : undefined;
  }

  valueHandle(serviceIndex: number, characteristicIndex: number): number | undefined {
    return this.valueHandles.get(serviceIndex + ':' + characteristicIndex);
  }

  cccdHandle(serviceIndex: number, characteristicIndex: number): number | undefined {
    return this.cccdHandles.get(serviceIndex + ':' + characteristicIndex);
  }

  private append(entry: AttEntry): number {
    this.entries.push(entry);
    return this.entries.length;
  }

  private addSynthetic(name: string): void {
    // Generic Access: Device Name and Appearance, both held here.
    this.append({ kind: KIND_SERVICE, uuid: UUID_PRIMARY_SERVICE, value: attUuidBytes(UUID_GAP),
      holdsValue: true, readable: true, writable: false, writableWithoutResponse: false, notify: false,
      indicate: false, endGroup: 0, cccdFor: 0, serviceIndex: -1, characteristicIndex: -1, descriptorIndex: -1 });
    this.append({ kind: KIND_CHAR_DECL, uuid: UUID_CHARACTERISTIC, value: this.charDecl(PROP_READ, 3, '2A00'),
      holdsValue: true, readable: true, writable: false, writableWithoutResponse: false, notify: false,
      indicate: false, endGroup: 0, cccdFor: 0, serviceIndex: -1, characteristicIndex: -1, descriptorIndex: -1 });
    const nameBytes: number[] = [];
    for (let index = 0; index < name.length && index < 20; ++index) {
      const code = name.charCodeAt(index);
      if (code < 0x80) nameBytes.push(code);
      else if (code < 0x800) nameBytes.push(0xc0 | (code >> 6), 0x80 | (code & 0x3f));
      else nameBytes.push(0xe0 | (code >> 12), 0x80 | ((code >> 6) & 0x3f), 0x80 | (code & 0x3f));
    }
    this.append({ kind: KIND_CHAR_VALUE, uuid: '2A00', value: nameBytes, holdsValue: true, readable: true,
      writable: false, writableWithoutResponse: false, notify: false, indicate: false, endGroup: 0,
      cccdFor: 0, serviceIndex: -1, characteristicIndex: -1, descriptorIndex: -1 });
    this.append({ kind: KIND_CHAR_DECL, uuid: UUID_CHARACTERISTIC, value: this.charDecl(PROP_READ, 5, '2A01'),
      holdsValue: true, readable: true, writable: false, writableWithoutResponse: false, notify: false,
      indicate: false, endGroup: 0, cccdFor: 0, serviceIndex: -1, characteristicIndex: -1, descriptorIndex: -1 });
    this.append({ kind: KIND_CHAR_VALUE, uuid: '2A01', value: [0, 0], holdsValue: true, readable: true,
      writable: false, writableWithoutResponse: false, notify: false, indicate: false, endGroup: 0,
      cccdFor: 0, serviceIndex: -1, characteristicIndex: -1, descriptorIndex: -1 });
    this.entries[0].endGroup = 5;

    // Generic Attribute: Service Changed, indication only, kept here.
    this.append({ kind: KIND_SERVICE, uuid: UUID_PRIMARY_SERVICE, value: attUuidBytes(UUID_GATT),
      holdsValue: true, readable: true, writable: false, writableWithoutResponse: false, notify: false,
      indicate: false, endGroup: 0, cccdFor: 0, serviceIndex: -1, characteristicIndex: -1, descriptorIndex: -1 });
    this.append({ kind: KIND_CHAR_DECL, uuid: UUID_CHARACTERISTIC, value: this.charDecl(PROP_INDICATE, 8, '2A05'),
      holdsValue: true, readable: true, writable: false, writableWithoutResponse: false, notify: false,
      indicate: false, endGroup: 0, cccdFor: 0, serviceIndex: -1, characteristicIndex: -1, descriptorIndex: -1 });
    this.append({ kind: KIND_CHAR_VALUE, uuid: '2A05', value: [], holdsValue: true, readable: true,
      writable: false, writableWithoutResponse: false, notify: false, indicate: true, endGroup: 0,
      cccdFor: 0, serviceIndex: -1, characteristicIndex: -1, descriptorIndex: -1 });
    this.append({ kind: KIND_DESCRIPTOR, uuid: UUID_CCCD, value: [0, 0], holdsValue: true, readable: true,
      writable: true, writableWithoutResponse: false, notify: false, indicate: false, endGroup: 0,
      cccdFor: 8, serviceIndex: -1, characteristicIndex: -1, descriptorIndex: -1 });
    this.entries[5].endGroup = 9;
  }

  private charDecl(properties: number, valueHandle: number, uuid: string): number[] {
    return [properties].concat(le16(valueHandle), attUuidBytes(uuid));
  }

  private addPeer(tree: PeerTree): void {
    let services = 0;
    for (let serviceIndex = 0; serviceIndex < tree.services.length; ++serviceIndex) {
      const service = tree.services[serviceIndex];
      if (service.uuid === UUID_GAP || service.uuid === UUID_GATT) continue;
      if (services >= MAX_SERVICES || this.entries.length >= MAX_HANDLES) {
        this.omitted += 1;
        continue;
      }
      services += 1;
      const serviceHandle = this.append({
        kind: KIND_SERVICE, uuid: service.primary ? UUID_PRIMARY_SERVICE : UUID_SECONDARY_SERVICE,
        value: attUuidBytes(service.uuid), holdsValue: true, readable: true, writable: false,
        writableWithoutResponse: false, notify: false, indicate: false, endGroup: 0, cccdFor: 0,
        serviceIndex: serviceIndex, characteristicIndex: -1, descriptorIndex: -1,
      });
      for (let characteristicIndex = 0; characteristicIndex < service.characteristics.length;
        ++characteristicIndex) {
        if (this.entries.length >= MAX_HANDLES) {
          this.omitted += 1;
          continue;
        }
        const characteristic = service.characteristics[characteristicIndex];
        const valueHandle = this.entries.length + 2;
        this.append({
          kind: KIND_CHAR_DECL, uuid: UUID_CHARACTERISTIC,
          value: this.charDecl(characteristic.properties, valueHandle, characteristic.uuid),
          holdsValue: true, readable: true, writable: false, writableWithoutResponse: false,
          notify: false, indicate: false, endGroup: 0, cccdFor: 0,
          serviceIndex: serviceIndex, characteristicIndex: characteristicIndex, descriptorIndex: -1,
        });
        this.append({
          kind: KIND_CHAR_VALUE, uuid: characteristic.uuid, value: characteristic.value,
          holdsValue: false, readable: (characteristic.properties & PROP_READ) !== 0,
          writable: (characteristic.properties & PROP_WRITE) !== 0,
          writableWithoutResponse: (characteristic.properties & PROP_WRITE_WITHOUT_RESPONSE) !== 0,
          notify: (characteristic.properties & PROP_NOTIFY) !== 0,
          indicate: (characteristic.properties & PROP_INDICATE) !== 0,
          endGroup: 0, cccdFor: 0, serviceIndex: serviceIndex,
          characteristicIndex: characteristicIndex, descriptorIndex: -1,
        });
        this.valueHandles.set(serviceIndex + ':' + characteristicIndex, valueHandle);
        let listedCccd = false;
        const descriptors = Math.min(characteristic.descriptors.length, MAX_DESCRIPTORS);
        this.omitted += characteristic.descriptors.length - descriptors;
        for (let descriptorIndex = 0; descriptorIndex < descriptors; ++descriptorIndex) {
          if (this.entries.length >= MAX_HANDLES) {
            this.omitted += 1;
            continue;
          }
          const descriptor = characteristic.descriptors[descriptorIndex];
          const isCccd = descriptor.uuid === UUID_CCCD;
          if (isCccd) listedCccd = true;
          const descriptorHandle = this.append({
            kind: KIND_DESCRIPTOR, uuid: descriptor.uuid, value: descriptor.value,
            holdsValue: isCccd, readable: true, writable: true, writableWithoutResponse: false,
            notify: false, indicate: false, endGroup: 0, cccdFor: isCccd ? valueHandle : 0,
            serviceIndex: serviceIndex, characteristicIndex: characteristicIndex,
            descriptorIndex: descriptorIndex,
          });
          if (isCccd) this.cccdHandles.set(serviceIndex + ':' + characteristicIndex, descriptorHandle);
        }
        if (!listedCccd && ((characteristic.properties & (PROP_NOTIFY | PROP_INDICATE)) !== 0) &&
            this.entries.length < MAX_HANDLES) {
          const cccdHandle = this.append({
            kind: KIND_DESCRIPTOR, uuid: UUID_CCCD, value: [0, 0], holdsValue: true, readable: true,
            writable: true, writableWithoutResponse: false, notify: false, indicate: false, endGroup: 0,
            cccdFor: valueHandle, serviceIndex: serviceIndex,
            characteristicIndex: characteristicIndex, descriptorIndex: -1,
          });
          this.cccdHandles.set(serviceIndex + ':' + characteristicIndex, cccdHandle);
        }
      }
      const last = this.entries.length;
      this.entries[serviceHandle - 1].endGroup = last;
    }
  }
}
