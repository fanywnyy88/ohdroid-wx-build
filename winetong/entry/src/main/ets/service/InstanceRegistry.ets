// Instance registry for WineTong: the bookkeeping behind the Launch
// protocol's reply handling — the ring of instances this session accepted,
// the display names of launches sent but not yet replied, and the request-id
// serial the frames are sent with. The reply *fields* the pages watch
// (launchReply*, taskReply*) stay on SessionController: they are the
// observable facade surface. The controller keeps assigning them itself and
// calls into this registry only for the ring/pending-name mechanics, at the
// same call positions as the statements it replaces.
//
// The module imports nothing: the registry is plain bookkeeping over
// primitives and its own record type.

// One Launch-protocol instance accepted in this session: the running page's
// list data. Registration happens on the OK Launch reply, so guest processes
// started outside the protocol (the desktop/explorer session among them) can
// never enter the list.
export interface LaunchedInstance {
  requestId: number;
  name: string;
}

export class InstanceRegistry {
  private ctlRequestId: number = 100;
  // Display names of launches sent but not yet replied (request_id keyed): an
  // OK reply moves the name into instances, any other reply drops it.
  private pendingNames: Map<number, string> = new Map();
  // Launch-protocol instances accepted in this session, in acceptance order;
  // the session start clears it with the guest it replaces.
  private instances: LaunchedInstance[] = [];

  // Request id of the next ctl frame (sendLaunch consumes one per attempt —
  // also when the relay rejects the frame, matching the former counter).
  nextRequestId(): number {
    return this.ctlRequestId++;
  }

  // Remembers the display name of a sent launch until its reply arrives.
  recordPendingName(requestId: number, name: string): void {
    this.pendingNames.set(requestId, name);
  }

  // Settles a reply's pending name: get and drop in one step, so an error
  // reply drops the name exactly like an OK reply that registered it.
  consumePendingName(requestId: number): string | undefined {
    const name = this.pendingNames.get(requestId);
    this.pendingNames.delete(requestId);
    return name;
  }

  // A new session means a new guest: every instance and pending name of the
  // previous one is gone. Returns the cleared ring for the controller's
  // observable field assignment.
  resetSession(): LaunchedInstance[] {
    this.instances = [];
    this.pendingNames.clear();
    return this.instances;
  }

  // Registers an accepted launch on the running page's ring and returns the
  // ring (new array after an append). The dedup keeps the duplicate-request
  // resend (the same request_id answered OK again) at one entry.
  registerAccepted(requestId: number, name: string): LaunchedInstance[] {
    const known = this.instances.some((instance: LaunchedInstance): boolean =>
      instance.requestId === requestId);
    if (!known) {
      this.instances = this.instances.concat([{ requestId: requestId, name: name }]);
    }
    return this.instances;
  }
}
