// Port-forwarding rule parsing for the Ulix settings panel.
// A rule is [tcp:|udp:][HOSTADDR:]HOSTPORT-[GUESTADDR:]GUESTPORT.
// The panel edits only the ports; stored rules may still carry addresses.
// Defaults: host 127.0.0.1, guest 10.0.2.15. The host port must be at least
// 1024 because the app cannot listen on privileged ports.
export const FORWARD_DEFAULT_HOST_ADDRESS: string = '127.0.0.1';
export const FORWARD_DEFAULT_GUEST_ADDRESS: string = '10.0.2.15';
export const FORWARD_MAX_RULES: number = 16;
export const FORWARD_MAX_LENGTH: number = 127;

export interface ForwardRule {
  protocol: string;
  hostAddress: string;
  hostPort: number;
  guestAddress: string;
  guestPort: number;
  spec: string;
  valid: boolean;
}

interface Endpoint {
  address: string;
  port: number;
  valid: boolean;
}

function allDigits(text: string): boolean {
  if (text.length === 0) return false;
  for (let i = 0; i < text.length; i++) {
    const code = text.charCodeAt(i);
    if (code < 48 || code > 57) return false;
  }
  return true;
}

function validAddress(address: string): boolean {
  if (address.length === 0) return true;
  const parts = address.split('.');
  if (parts.length !== 4) return false;
  for (let i = 0; i < parts.length; i++) {
    if (!allDigits(parts[i])) return false;
    const value = Number(parts[i]);
    if (value < 0 || value > 255) return false;
  }
  return true;
}

function parseEndpoint(text: string): Endpoint {
  const colon = text.lastIndexOf(':');
  let address = '';
  let portText = text;
  if (colon >= 0) {
    address = text.substring(0, colon);
    portText = text.substring(colon + 1);
  }
  if (!allDigits(portText)) return { address: address, port: 0, valid: false };
  const port = Number(portText);
  return { address: address, port: port, valid: port >= 1 && port <= 65535 };
}

export function parseForwardRule(line: string): ForwardRule {
  const spec = line.trim();
  const invalid: ForwardRule = {
    protocol: 'tcp', hostAddress: '', hostPort: 0, guestAddress: '', guestPort: 0,
    spec: spec, valid: false
  };
  if (spec.length === 0 || spec.length > FORWARD_MAX_LENGTH) return invalid;
  let protocol = 'tcp';
  let body = spec;
  if (body.startsWith('udp:')) {
    protocol = 'udp';
    body = body.substring(4);
  } else if (body.startsWith('tcp:')) {
    body = body.substring(4);
  }
  const dash = body.indexOf('-');
  if (dash <= 0 || dash !== body.lastIndexOf('-')) return invalid;
  const host = parseEndpoint(body.substring(0, dash));
  const guest = parseEndpoint(body.substring(dash + 1));
  if (!host.valid || host.port < 1024 || !guest.valid) return invalid;
  const hostAddress = host.address.length > 0 ? host.address : FORWARD_DEFAULT_HOST_ADDRESS;
  const guestAddress = guest.address.length > 0 ? guest.address : FORWARD_DEFAULT_GUEST_ADDRESS;
  if (!validAddress(hostAddress) || !validAddress(guestAddress)) return invalid;
  return {
    protocol: protocol, hostAddress: hostAddress, hostPort: host.port,
    guestAddress: guestAddress, guestPort: guest.port, spec: spec, valid: true
  };
}

export function parseForwardRules(text: string): ForwardRule[] {
  const rules: ForwardRule[] = [];
  const lines = text.split('\n');
  for (let i = 0; i < lines.length; i++) {
    if (lines[i].trim().length === 0) continue;
    rules.push(parseForwardRule(lines[i]));
  }
  return rules;
}

export function makeForwardSpec(protocol: string, hostAddress: string, hostPort: number,
  guestAddress: string, guestPort: number): string {
  const prefix = protocol === 'udp' ? 'udp:' : '';
  const host = hostAddress.length > 0 && hostAddress !== FORWARD_DEFAULT_HOST_ADDRESS ?
    hostAddress + ':' + hostPort : String(hostPort);
  const guest = guestAddress.length > 0 && guestAddress !== FORWARD_DEFAULT_GUEST_ADDRESS ?
    guestAddress + ':' + guestPort : String(guestPort);
  return prefix + host + '-' + guest;
}

export function forwardRuleSummary(rule: ForwardRule): string {
  if (!rule.valid) return '无法识别的规则';
  const host = rule.hostAddress === FORWARD_DEFAULT_HOST_ADDRESS ?
    String(rule.hostPort) : rule.hostAddress + ':' + rule.hostPort;
  const guest = rule.guestAddress === FORWARD_DEFAULT_GUEST_ADDRESS ?
    String(rule.guestPort) : rule.guestAddress + ':' + rule.guestPort;
  return host + ' → ' + guest;
}
