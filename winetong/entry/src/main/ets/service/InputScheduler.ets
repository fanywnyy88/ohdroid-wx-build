import { PointerAction } from './PointerTimeline';

// The only timer behind absolute-pointer button timing. Gesture code submits
// complete timelines; this class sorts them, runs the next due edge and keeps
// exactly one outstanding timer. Cancelling a group drops its unexecuted
// edges and releases a button that group is holding, so a new gesture can
// never inherit a stranded press.
type PointerExecutor = (action: PointerAction) => boolean;

interface ScheduledPointerAction {
  action: PointerAction;
  group: number;
  sequence: number;
}

export class InputScheduler {
  private queue: ScheduledPointerAction[] = [];
  private timer: number = -1;
  private sequence: number = 0;
  private groupSequence: number = 0;
  private heldButton: number = -1;
  private heldGroup: number = -1;
  private readonly execute: PointerExecutor;

  constructor(execute: PointerExecutor) {
    this.execute = execute;
  }

  nextGroup(): number {
    this.groupSequence += 1;
    return this.groupSequence;
  }

  schedule(group: number, actions: PointerAction[]): void {
    for (const action of actions) {
      this.queue.push({ action, group, sequence: this.sequence++ });
    }
    this.queue.sort((a: ScheduledPointerAction, b: ScheduledPointerAction): number =>
      a.action.at !== b.action.at ? a.action.at - b.action.at : a.sequence - b.sequence);
    this.arm();
  }

  cancel(group: number): void {
    this.queue = this.queue.filter((entry: ScheduledPointerAction) => entry.group !== group);
    if (this.heldGroup === group) this.flushHeld();
    this.arm();
  }

  cancelAll(): void {
    if (this.timer >= 0) {
      clearTimeout(this.timer);
      this.timer = -1;
    }
    this.queue = [];
    this.flushHeld();
  }

  // Ends a held press immediately. A later scheduled release for the same
  // press finds heldButton already -1 and is skipped.
  flushHeld(): void {
    const button = this.heldButton;
    this.heldButton = -1;
    this.heldGroup = -1;
    if (button >= 0) {
      this.execute({ at: Date.now(), down: false, button, x: 0, y: 0 });
    }
  }

  private arm(): void {
    if (this.timer >= 0) {
      clearTimeout(this.timer);
      this.timer = -1;
    }
    if (this.queue.length === 0) return;
    const delay = Math.max(0, this.queue[0].action.at - Date.now());
    this.timer = setTimeout(() => this.drain(), delay);
  }

  private drain(): void {
    this.timer = -1;
    const now = Date.now();
    while (this.queue.length > 0 && this.queue[0].action.at <= now) {
      const entry = this.queue.shift();
      if (entry === undefined) break;
      const action = entry.action;
      if (action.down) {
        if (this.heldButton >= 0) this.flushHeld();
        if (this.execute(action)) {
          this.heldButton = action.button;
          this.heldGroup = entry.group;
        }
      } else if (this.heldButton === action.button) {
        this.execute(action);
        this.heldButton = -1;
        this.heldGroup = -1;
      }
    }
    this.arm();
  }
}
