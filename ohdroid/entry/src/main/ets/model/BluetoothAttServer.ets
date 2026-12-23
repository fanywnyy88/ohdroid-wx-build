// SPDX-License-Identifier: GPL-2.0-or-later
// The ATT server of one link: the guest is the client, the bridge is the
// server, and the attribute table is what the radio discovered of the peer.
// The request rules follow AndariumCore's AttServer.swift: one request in
// service at a time, four more queued, values the radio holds read or written
// through it, and the CCCD of a characteristic deciding what a radio change
// becomes on the link.

import {
  AttEntry, AttTable, KIND_SERVICE, UUID_PRIMARY_SERVICE, UUID_SECONDARY_SERVICE,
  attUuidBytes, isDeclarationType, uuidFromAttBytes,
} from './BluetoothAttTable';

// The radio side the server asks for values and subscriptions.
export interface AttRadio {
  read(entry: AttEntry): Promise<number[]>;
  write(entry: AttEntry, value: number[], withResponse: boolean): Promise<void>;
  setNotify(cccd: AttEntry, on: boolean): Promise<void>;
  maximumWriteLength(withResponse: boolean): number;
}

const ERROR_INVALID_HANDLE = 0x01;
const ERROR_READ_NOT_PERMITTED = 0x02;
const ERROR_WRITE_NOT_PERMITTED = 0x03;
const ERROR_INVALID_PDU = 0x04;
const ERROR_REQUEST_NOT_SUPPORTED = 0x06;
const ERROR_INVALID_OFFSET = 0x07;
const ERROR_ATTRIBUTE_NOT_FOUND = 0x0a;
const ERROR_INVALID_LENGTH = 0x0d;
const ERROR_UNLIKELY = 0x0e;
const ERROR_VALUE_NOT_ALLOWED = 0x13;

const ATT_MINIMUM_MTU = 23;
const ATT_MAXIMUM_MTU = 517;
const LARGEST_LISTED_VALUE = 253;

function u16(bytes: number[], offset: number): number {
  return (bytes[offset] | (bytes[offset + 1] << 8)) & 0xffff;
}

export class AttServer {
  private readonly table: AttTable;
  private readonly radio: AttRadio;
  private readonly send: (pdu: number[]) => void;
  private mtuValue = ATT_MINIMUM_MTU;
  private mtuExchanged = false;
  // The guest's own value for each CCCD, and the ones that turn delivery on.
  private readonly cccd: Map<number, number> = new Map<number, number>();
  // What a radio read last returned for a handle, for a blob read continuing it.
  private readonly cache: Map<number, number[]> = new Map<number, number[]>();
  private busy = false;
  private readonly queue: number[][] = [];
  private readonly maxQueue = 4;

  constructor(table: AttTable, radio: AttRadio, send: (pdu: number[]) => void) {
    this.table = table;
    this.radio = radio;
    this.send = send;
  }

  get mtu(): number {
    return this.mtuValue;
  }

  // One PDU from the guest. Requests are served one at a time; the ones
  // beyond the queue are dropped, as Andarium drops them.
  handle(pdu: number[]): void {
    if (pdu.length === 0) return;
    if (this.busy) {
      if (this.queue.length < this.maxQueue) this.queue.push(pdu);
      return;
    }
    void this.serve(pdu);
  }

  // A value the radio sent for a characteristic: what the guest subscribed to.
  notify(valueHandle: number, value: number[]): void {
    for (let index = 0; index < this.table.entries.length; ++index) {
      const entry = this.table.entries[index];
      if (entry.cccdFor !== valueHandle) continue;
      const handle = index + 1;
      const mode = this.cccdValue(handle);
      if (mode === 0) continue;
      const room = Math.max(this.mtuValue - 3, 0);
      const body = value.slice(0, room);
      const opcode = (mode & 1) !== 0 ? 0x1b : 0x1d;
      this.send([opcode, valueHandle & 0xff, (valueHandle >> 8) & 0xff].concat(body));
    }
  }

  private cccdValue(handle: number): number {
    const value = this.cccd.get(handle);
    return value === undefined ? 0 : value;
  }

  private async serve(pdu: number[]): Promise<void> {
    this.busy = true;
    try {
      const response = await this.answer(pdu);
      if (response !== undefined) this.send(response);
    } catch (err) {
      this.send(this.error(pdu[0], 0, ERROR_UNLIKELY));
    } finally {
      this.busy = false;
      const next = this.queue.shift();
      if (next !== undefined) void this.serve(next);
    }
  }

  private error(request: number, handle: number, code: number): number[] {
    return [0x01, request, handle & 0xff, (handle >> 8) & 0xff, code];
  }

  private localValue(handle: number, entry: AttEntry): number[] | undefined {
    if (entry.cccdFor !== 0) {
      const mode = this.cccdValue(handle);
      return [mode & 0xff, (mode >> 8) & 0xff];
    }
    return entry.holdsValue ? entry.value : undefined;
  }

  private respondValue(value: number[], request: number, handle: number, offset: number): number[] {
    if (offset > value.length) return this.error(request, handle, ERROR_INVALID_OFFSET);
    return [request + 1].concat(value.slice(offset, offset + this.mtuValue - 1));
  }

  private async answer(pdu: number[]): Promise<number[] | undefined> {
    switch (pdu[0]) {
      case 0x02: return this.exchangeMtu(pdu);
      case 0x04: return this.findInformation(pdu);
      case 0x06: return this.findByTypeValue(pdu);
      case 0x08: return this.readByType(pdu);
      case 0x0a:
      case 0x0c: return this.read(pdu);
      case 0x10: return this.readByGroupType(pdu);
      case 0x12: return this.writeRequest(pdu);
      case 0x16: return this.error(0x16, 0, ERROR_REQUEST_NOT_SUPPORTED);
      case 0x18: return this.error(0x18, 0, ERROR_REQUEST_NOT_SUPPORTED);
      case 0x52: return this.writeCommand(pdu);
      case 0x1e: return undefined;
      default: return this.error(pdu[0], 0, ERROR_REQUEST_NOT_SUPPORTED);
    }
  }

  private exchangeMtu(pdu: number[]): number[] {
    if (pdu.length !== 3) return this.error(0x02, 0, ERROR_INVALID_PDU);
    if (this.mtuExchanged) return this.error(0x02, 0, ERROR_REQUEST_NOT_SUPPORTED);
    this.mtuExchanged = true;
    const radioWrite = Math.min(Math.max(this.radio.maximumWriteLength(false), 0), ATT_MAXIMUM_MTU);
    const server = Math.min(Math.max(radioWrite + 3, ATT_MINIMUM_MTU), ATT_MAXIMUM_MTU);
    const client = Math.max(u16(pdu, 1), ATT_MINIMUM_MTU);
    this.mtuValue = Math.min(server, client);
    return [0x03, server & 0xff, (server >> 8) & 0xff];
  }

  private findInformation(pdu: number[]): number[] {
    if (pdu.length !== 5) return this.error(0x04, 0, ERROR_INVALID_PDU);
    const start = u16(pdu, 1);
    const end = u16(pdu, 3);
    if (start === 0 || start > end) return this.error(0x04, start, ERROR_INVALID_HANDLE);
    if (start > this.table.lastHandle) return this.error(0x04, start, ERROR_ATTRIBUTE_NOT_FOUND);
    const first = this.table.entry(start);
    if (first === undefined) return this.error(0x04, start, ERROR_ATTRIBUTE_NOT_FOUND);
    const short = first.uuid.length === 4;
    const out: number[] = [0x05, short ? 1 : 2];
    let handle = start;
    while (handle <= Math.min(end, this.table.lastHandle)) {
      const entry = this.table.entry(handle);
      if (entry === undefined || (entry.uuid.length === 4) !== short) break;
      const uuidBytes = attUuidBytes(entry.uuid);
      const item = [handle & 0xff, (handle >> 8) & 0xff].concat(uuidBytes);
      if (out.length + item.length > this.mtuValue) break;
      for (const byte of item) out.push(byte);
      handle += 1;
    }
    return out;
  }

  private matches(entry: AttEntry, type: string): boolean {
    return entry.uuid === type;
  }

  private findByTypeValue(pdu: number[]): number[] {
    if (pdu.length < 7) return this.error(0x06, 0, ERROR_INVALID_PDU);
    const start = u16(pdu, 1);
    const end = u16(pdu, 3);
    const type = u16(pdu, 5);
    if (start === 0 || start > end) return this.error(0x06, start, ERROR_INVALID_HANDLE);
    if (type !== 0x2800 && type !== 0x2801) return this.error(0x06, start, ERROR_ATTRIBUTE_NOT_FOUND);
    const wanted = uuidFromAttBytes(pdu.slice(7));
    if (wanted === '') return this.error(0x06, start, ERROR_ATTRIBUTE_NOT_FOUND);
    const out: number[] = [0x07];
    for (let handle = start; handle <= Math.min(end, this.table.lastHandle); ++handle) {
      const entry = this.table.entry(handle);
      if (entry === undefined || entry.kind !== KIND_SERVICE || entry.uuid !==
          (type === 0x2800 ? UUID_PRIMARY_SERVICE : UUID_SECONDARY_SERVICE))
        continue;
      if (uuidFromAttBytes(entry.value) !== wanted) continue;
      if (out.length + 4 > this.mtuValue) break;
      out.push(handle & 0xff, (handle >> 8) & 0xff, entry.endGroup & 0xff, (entry.endGroup >> 8) & 0xff);
    }
    return out.length > 1 ? out : this.error(0x06, start, ERROR_ATTRIBUTE_NOT_FOUND);
  }

  private async readByType(pdu: number[]): Promise<number[]> {
    if (pdu.length !== 7 && pdu.length !== 21) return this.error(0x08, 0, ERROR_INVALID_PDU);
    const start = u16(pdu, 1);
    const end = u16(pdu, 3);
    const type = uuidFromAttBytes(pdu.slice(5));
    if (start === 0 || start > end) return this.error(0x08, start, ERROR_INVALID_HANDLE);
    if (type === '') return this.error(0x08, start, ERROR_ATTRIBUTE_NOT_FOUND);
    const listed = isDeclarationType(type);
    const matches: number[] = [];
    if (start <= this.table.lastHandle) {
      for (let handle = start; handle <= Math.min(end, this.table.lastHandle); ++handle) {
        const entry = this.table.entry(handle);
        if (entry === undefined || !this.matches(entry, type)) continue;
        matches.push(handle);
        if (matches.length === (listed ? 64 : 1)) break;
      }
    }
    if (matches.length === 0) return this.error(0x08, start, ERROR_ATTRIBUTE_NOT_FOUND);
    const firstEntry = this.table.entry(matches[0]);
    if (firstEntry === undefined || !firstEntry.readable) return this.error(0x08, matches[0], ERROR_READ_NOT_PERMITTED);
    let firstValue = this.localValue(matches[0], firstEntry);
    if (firstValue === undefined) {
      firstValue = await this.radio.read(firstEntry);
      this.cache.set(matches[0], firstValue);
      const length = Math.min(firstValue.length, this.mtuValue - 4, LARGEST_LISTED_VALUE);
      return [0x09, 2 + length, matches[0] & 0xff, (matches[0] >> 8) & 0xff]
        .concat(firstValue.slice(0, length));
    }
    const length = Math.min(firstValue.length, this.mtuValue - 4, LARGEST_LISTED_VALUE);
    const out: number[] = [0x09, 2 + length];
    for (const handle of matches) {
      const entry = this.table.entry(handle);
      if (entry === undefined) break;
      const value = this.localValue(handle, entry);
      if (value === undefined || !entry.readable || value.length < length) break;
      const item = [handle & 0xff, (handle >> 8) & 0xff].concat(value.slice(0, length));
      if (out.length + item.length > this.mtuValue) break;
      for (const byte of item) out.push(byte);
    }
    return out;
  }

  private readByGroupType(pdu: number[]): number[] {
    if (pdu.length !== 7 && pdu.length !== 21) return this.error(0x10, 0, ERROR_INVALID_PDU);
    const start = u16(pdu, 1);
    const end = u16(pdu, 3);
    const type = uuidFromAttBytes(pdu.slice(5));
    if (start === 0 || start > end) return this.error(0x10, start, ERROR_INVALID_HANDLE);
    if (type !== UUID_PRIMARY_SERVICE && type !== UUID_SECONDARY_SERVICE)
      return this.error(0x10, start, ERROR_REQUEST_NOT_SUPPORTED);
    let itemLength = 0;
    const out: number[] = [0x11, 0];
    if (start <= this.table.lastHandle) {
      for (let handle = start; handle <= Math.min(end, this.table.lastHandle); ++handle) {
        const entry = this.table.entry(handle);
        if (entry === undefined || entry.kind !== KIND_SERVICE || entry.uuid !== type) continue;
        if (itemLength === 0) itemLength = 4 + entry.value.length;
        if (4 + entry.value.length !== itemLength || out.length + itemLength > this.mtuValue) break;
        out.push(handle & 0xff, (handle >> 8) & 0xff, entry.endGroup & 0xff,
          (entry.endGroup >> 8) & 0xff);
        for (const byte of entry.value) out.push(byte);
      }
    }
    if (itemLength === 0) return this.error(0x10, start, ERROR_ATTRIBUTE_NOT_FOUND);
    out[1] = itemLength;
    return out;
  }

  private async read(pdu: number[]): Promise<number[]> {
    const opcode = pdu[0];
    const blob = opcode === 0x0c;
    if (pdu.length !== (blob ? 5 : 3)) return this.error(opcode, 0, ERROR_INVALID_PDU);
    const handle = u16(pdu, 1);
    const entry = this.table.entry(handle);
    if (entry === undefined) return this.error(opcode, handle, ERROR_INVALID_HANDLE);
    if (!entry.readable) return this.error(opcode, handle, ERROR_READ_NOT_PERMITTED);
    const offset = blob ? u16(pdu, 3) : 0;
    const local = this.localValue(handle, entry);
    if (local !== undefined) return this.respondValue(local, opcode, handle, offset);
    if (blob && offset > 0 && this.cache.has(handle)) {
      const cached = this.cache.get(handle);
      if (cached !== undefined) return this.respondValue(cached, opcode, handle, offset);
    }
    const value = await this.radio.read(entry);
    this.cache.set(handle, value);
    return this.respondValue(value, opcode, handle, offset);
  }

  private async writeRequest(pdu: number[]): Promise<number[]> {
    if (pdu.length < 3) return this.error(0x12, 0, ERROR_INVALID_PDU);
    const handle = u16(pdu, 1);
    const value = pdu.slice(3);
    const entry = this.table.entry(handle);
    if (entry === undefined) return this.error(0x12, handle, ERROR_INVALID_HANDLE);
    if (entry.cccdFor !== 0) return this.writeCccd(entry, handle, value);
    if (!entry.writable || entry.holdsValue) return this.error(0x12, handle, ERROR_WRITE_NOT_PERMITTED);
    const limit = this.radio.maximumWriteLength(true);
    if (limit > 0 && value.length > limit) return this.error(0x12, handle, ERROR_INVALID_LENGTH);
    this.cache.delete(handle);
    await this.radio.write(entry, value, true);
    return [0x13];
  }

  private async writeCommand(pdu: number[]): Promise<number[] | undefined> {
    if (pdu.length < 3 || pdu.length > this.mtuValue) return undefined;
    const handle = u16(pdu, 1);
    const value = pdu.slice(3);
    const entry = this.table.entry(handle);
    if (entry === undefined || !entry.writableWithoutResponse || entry.cccdFor !== 0 ||
        entry.holdsValue)
      return undefined;
    const limit = this.radio.maximumWriteLength(false);
    if (limit > 0 && value.length > limit) return undefined;
    this.cache.delete(handle);
    try {
      await this.radio.write(entry, value, false);
    } catch (err) {
      // A command has no response; a failed write is dropped.
    }
    return undefined;
  }

  private async writeCccd(entry: AttEntry, handle: number, value: number[]): Promise<number[]> {
    if (value.length !== 2) return this.error(0x12, handle, ERROR_INVALID_LENGTH);
    const mode = value[0] | (value[1] << 8);
    const synthetic = entry.serviceIndex === -1;
    if (synthetic) {
      // Service Changed only indicates.
      if (mode !== 0 && mode !== 2) return this.error(0x12, handle, ERROR_VALUE_NOT_ALLOWED);
      this.cccd.set(handle, mode);
      return [0x13];
    }
    if (mode > 3) return this.error(0x12, handle, ERROR_VALUE_NOT_ALLOWED);
    const wasOn = (this.cccd.has(handle) ? this.cccd.get(handle) ?? 0 : 0) !== 0;
    const on = mode !== 0;
    if (on !== wasOn) {
      try {
        await this.radio.setNotify(entry, on);
      } catch (err) {
        return this.error(0x12, handle, ERROR_UNLIKELY);
      }
    }
    this.cccd.set(handle, mode);
    return [0x13];
  }
}
