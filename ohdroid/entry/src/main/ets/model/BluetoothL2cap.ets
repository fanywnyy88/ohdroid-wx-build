// SPDX-License-Identifier: GPL-2.0-or-later
// The L2CAP layer between the guest's HCI ACL packets and the bridge's ATT
// server: the fixed channels Andarium's bridge serves, the reassembly of PDUs
// from ACL fragments, the answer to each signaling command, and the refusal
// of pairing. The rules are AndariumCore's L2cap.swift and Smp.swift.

export const L2CAP_ATT = 0x0004;
export const L2CAP_SIGNALING = 0x0005;
export const L2CAP_SMP = 0x0006;

const ATT_PAYLOAD_LIMIT = 521;
const SIGNALING_PAYLOAD_LIMIT = 64;
const SMP_PAYLOAD_LIMIT = 65;
const SMP_REFUSAL_INTERVAL_MS = 100;

// The largest payload accepted for a channel, or -1 for one the bridge does
// not serve.
export function l2capPayloadLimit(channel: number): number {
  if (channel === L2CAP_ATT) return ATT_PAYLOAD_LIMIT;
  if (channel === L2CAP_SIGNALING) return SIGNALING_PAYLOAD_LIMIT;
  if (channel === L2CAP_SMP) return SMP_PAYLOAD_LIMIT;
  return -1;
}

// One ACL fragment's result: a whole PDU, or a drop. At most one PDU comes
// out of a fragment, and a fragment can cause at most two drops.
export interface L2capItem {
  dropped: boolean;
  channel: number;
  payload: number[];
}

function dropped(): L2capItem {
  return { dropped: true, channel: 0, payload: [] };
}

function pdu(channel: number, payload: number[]): L2capItem {
  return { dropped: false, channel: channel, payload: payload };
}

// A PDU as it goes to the controller, which fragments it: the basic header,
// then the payload.
export function l2capFrame(channel: number, payload: number[]): number[] {
  const length = payload.length & 0xffff;
  return [length & 0xff, (length >> 8) & 0xff, channel & 0xff, (channel >> 8) & 0xff].concat(payload);
}

enum ReassemblerState { idle, header, collecting, skipping }

// Puts the fragments of one link's ACL data back together. A PDU starts with
// its basic header in a start fragment (packet boundary 0 or 2) and goes on in
// continuation fragments (1). One PDU is kept at most; anything over the
// channel's bound or of an unserved channel is dropped without being kept.
export class L2capReassembler {
  private state: ReassemblerState = ReassemblerState.idle;
  private header: number[] = [];
  private channel = 0;
  private length = 0;
  private payload: number[] = [];
  private remaining = 0;

  reset(): void {
    this.state = ReassemblerState.idle;
    this.header = [];
    this.payload = [];
    this.remaining = 0;
  }

  feed(boundary: number, data: number[]): L2capItem[] {
    const items: L2capItem[] = [];
    if (boundary !== 1) {
      if (this.state === ReassemblerState.header || this.state === ReassemblerState.collecting)
        items.push(dropped());
      this.reset();
      this.start(data, items);
    } else {
      this.continuation(data, items);
    }
    return items;
  }

  private start(data: number[], items: L2capItem[]): void {
    if (data.length < 4) {
      if (data.length === 0) items.push(dropped());
      else {
        this.state = ReassemblerState.header;
        this.header = data.slice();
      }
      return;
    }
    this.begin(data.slice(0, 4), data.slice(4), items);
  }

  private begin(header: number[], rest: number[], items: L2capItem[]): void {
    const length = header[0] | (header[1] << 8);
    const channel = header[2] | (header[3] << 8);
    const limit = l2capPayloadLimit(channel);
    if (limit < 0 || length > limit) {
      items.push(dropped());
      if (rest.length < length) {
        this.state = ReassemblerState.skipping;
        this.remaining = length - rest.length;
      } else {
        this.reset();
      }
      return;
    }
    if (rest.length > length) {
      items.push(dropped());
      this.reset();
      return;
    }
    if (rest.length === length) {
      items.push(pdu(channel, rest));
      this.reset();
    } else {
      this.state = ReassemblerState.collecting;
      this.channel = channel;
      this.length = length;
      this.payload = rest.slice();
    }
  }

  private continuation(data: number[], items: L2capItem[]): void {
    switch (this.state) {
      case ReassemblerState.idle:
        items.push(dropped());
        break;
      case ReassemblerState.header: {
        const combined = this.header.concat(data);
        if (combined.length < 4) {
          this.header = combined;
        } else {
          this.reset();
          this.begin(combined.slice(0, 4), combined.slice(4), items);
        }
        break;
      }
      case ReassemblerState.collecting: {
        if (this.payload.length + data.length > this.length) {
          this.reset();
          items.push(dropped());
          break;
        }
        this.payload = this.payload.concat(data);
        if (this.payload.length === this.length) {
          items.push(pdu(this.channel, this.payload));
          this.reset();
        }
        break;
      }
      case ReassemblerState.skipping: {
        const remaining = this.remaining;
        if (data.length < remaining) {
          this.remaining = remaining - data.length;
        } else {
          this.state = ReassemblerState.idle;
          this.remaining = 0;
          if (data.length > remaining) items.push(dropped());
        }
        break;
      }
    }
  }
}

function response(code: number, identifier: number, data: number[]): number[] {
  return [code, identifier, data.length & 0xff, (data.length >> 8) & 0xff].concat(data);
}

function reject(identifier: number, reason: number, data: number[] = []): number[] {
  return response(0x01, identifier, [reason & 0xff, (reason >> 8) & 0xff].concat(data));
}

// The answer to one signaling command, or undefined for nothing: a command
// with no identifier is ignored, and a command reject is never answered. The
// bridge opens no channel, so every request to open one is refused.
export function l2capSignalingAnswer(payload: number[]): number[] | undefined {
  if (payload.length < 4) {
    if (payload.length >= 2 && payload[1] !== 0) return reject(payload[1], 0);
    return undefined;
  }
  const code = payload[0];
  const identifier = payload[1];
  const length = payload[2] | (payload[3] << 8);
  if (identifier === 0 || code === 0x01) return undefined;
  const data = payload.slice(4);
  if (length !== data.length) return reject(identifier, 0);
  if (code === 0x12 && data.length === 8) return response(0x13, identifier, [0x01, 0x00]);
  if (code === 0x14 && data.length === 10)
    return response(0x15, identifier, [0, 0, 0, 0, 0, 0, 0, 0, 0x02, 0x00]);
  if (code === 0x17 && data.length >= 10 && data.length <= 18 && data.length % 2 === 0) {
    const channels = (data.length - 8) / 2;
    const answer: number[] = [0, 0, 0, 0, 0, 0, 0x02, 0x00];
    for (let index = 0; index < channels * 2; ++index) answer.push(0);
    return response(0x18, identifier, answer);
  }
  if (code === 0x06 && data.length === 4) return reject(identifier, 0x0002, data);
  return reject(identifier, 0);
}

// The security manager channel: pairing is refused with Pairing Not
// Supported, at most once per link in the interval. Pairing Failed itself is
// not answered.
export class SmpRefusal {
  private lastRefusal = -1;

  answer(pdu: number[], nowMs: number): number[] | undefined {
    if (pdu.length === 0 || pdu[0] === 0x05) return undefined;
    if (this.lastRefusal >= 0 && nowMs >= this.lastRefusal &&
        nowMs - this.lastRefusal < SMP_REFUSAL_INTERVAL_MS)
      return undefined;
    this.lastRefusal = nowMs;
    return [0x05, 0x05];
  }
}
