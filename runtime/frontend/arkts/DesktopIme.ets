// SPDX-License-Identifier: GPL-2.0-or-later
import { UIContext } from '@kit.ArkUI';
import { inputMethod } from '@kit.IMEKit';
import { hilog } from '@kit.PerformanceAnalysisKit';

// Matches the editing operations in text_input_wire.h.
enum Edit { Commit = 4, Backspace, Delete, Enter }

interface Binding {
  context: number;
  link: number;
  shown: boolean;
}

type OnFocus = (context: number, automatic: boolean) => void;
type Start = (onFocus: OnFocus) => number;
type Stop = () => number;
type Send = (context: number, operation: number, text: string, count: number) => number;

export class DesktopIme {
  private controller: inputMethod.InputMethodController = inputMethod.getController();
  private binding: Binding | undefined = undefined;
  private connected: boolean = false;
  private link: number = 0;
  private context: number = 0;
  private automatic: boolean = false;
  private autoAllowed: boolean = false;
  private customKeyboard: boolean = false;
  private dismissed: number = 0;
  private revision: number = 0;
  private lifecycle: Promise<void> = Promise.resolve();
  private start: Start;
  private stop: Stop;
  private send: Send;

  constructor(start: Start, stop: Stop, send: Send) {
    this.start = start;
    this.stop = stop;
    this.send = send;
  }

  // Called by the existing page lifecycle and session updates. The guest
  // publishes editor focus independently of mouse and touch activity.
  update(ui: UIContext, visible: boolean, autoAllowed: boolean, customKeyboard: boolean): void {
    if (!visible) {
      this.close(ui);
      return;
    }
    if (!this.connected) {
      const link = ++this.link;
      if (this.start((context: number, automatic: boolean) => {
        if (this.link !== link || !this.connected) return;
        this.context = context;
        this.automatic = automatic;
        if (this.customKeyboard) this.dismissed = context;
        this.schedule(ui);
      }) !== 0) {
        hilog.warn(0, 'DesktopIme', 'Cannot start the desktop input connection');
        return;
      }
      this.connected = true;
    }
    if (this.autoAllowed === autoAllowed && this.customKeyboard === customKeyboard) return;
    this.autoAllowed = autoAllowed;
    this.customKeyboard = customKeyboard;
    if (customKeyboard) this.dismissed = this.context;
    this.schedule(ui);
  }

  occupiesViewport(): boolean {
    return this.binding?.shown === true || this.wantsKeyboard();
  }

  close(ui: UIContext): void {
    if (!this.connected) return;
    this.connected = false;
    ++this.link;
    this.stop();
    this.context = 0;
    this.automatic = false;
    this.dismissed = 0;
    this.schedule(ui);
  }

  private wants(binding: Binding): boolean {
    return this.connected && !this.customKeyboard && binding.link === this.link &&
      binding.context === this.context && binding.context !== 0;
  }

  private wantsKeyboard(): boolean {
    return this.context !== 0 && this.dismissed !== this.context && this.autoAllowed && this.automatic;
  }

  private schedule(ui: UIContext): void {
    const revision = ++this.revision;
    this.lifecycle = this.lifecycle.then(async () => {
      if (revision === this.revision) await this.syncBinding(ui);
    }).catch((error: Error) => {
      hilog.warn(0, 'DesktopIme', 'Cannot update the system input binding: %{public}s', JSON.stringify(error));
    });
  }

  private async syncBinding(ui: UIContext): Promise<void> {
    if (this.binding !== undefined && !this.wants(this.binding)) {
      this.binding = undefined;
      try {
        this.controller.off('insertText');
        this.controller.off('deleteLeft');
        this.controller.off('deleteRight');
        this.controller.off('sendFunctionKey');
        this.controller.off('sendKeyboardStatus');
      } catch (_) {
        // The system may already have detached this client on page focus loss.
      }
      await this.controller.detach().catch(() => {});
    }
    if (!this.connected || this.context === 0 || this.customKeyboard) return;

    if (this.binding === undefined) {
      const binding: Binding = { context: this.context, link: this.link, shown: false };
      const config: inputMethod.TextConfig = {
        inputAttribute: {
          textInputType: inputMethod.TextInputType.TEXT,
          enterKeyType: inputMethod.EnterKeyType.NEWLINE,
        },
        newEditBox: true,
      };
      // Operation listeners require a successful attach.
      await this.controller.attachWithUIContext(ui, config, { showKeyboard: false });
      this.binding = binding;
      if (!this.wants(binding)) return;
      this.subscribe(binding);
    }
    const shown = this.wantsKeyboard();
    if (this.binding.shown === shown) return;
    if (shown) await this.controller.showTextInput();
    else await this.controller.hideTextInput();
    this.binding.shown = shown;
  }

  private edit(binding: Binding, operation: Edit, text: string, count: number): void {
    if (this.binding !== binding || !this.wants(binding)) return;
    const error = this.send(binding.context, operation, text, Math.min(count, 64));
    if (error !== 0) hilog.warn(0, 'DesktopIme', 'Cannot send desktop input: %{public}d', error);
  }

  private subscribe(binding: Binding): void {
    // HarmonyOS owns the composition until the keyboard commits the result.
    this.controller.on('insertText', (text: string) => {
      if (text.length > 0) this.edit(binding, Edit.Commit, text, 0);
    });
    this.controller.on('deleteLeft', (count: number) => {
      if (count > 0) this.edit(binding, Edit.Backspace, '', count);
    });
    this.controller.on('deleteRight', (count: number) => {
      if (count > 0) this.edit(binding, Edit.Delete, '', count);
    });
    this.controller.on('sendFunctionKey', (_key: inputMethod.FunctionKey) => {
      this.edit(binding, Edit.Enter, '', 1);
    });
    this.controller.on('sendKeyboardStatus', (status: inputMethod.KeyboardStatus) => {
      if (this.binding !== binding || !this.wants(binding)) return;
      if (status === inputMethod.KeyboardStatus.SHOW) binding.shown = true;
      if (status === inputMethod.KeyboardStatus.HIDE && binding.shown) {
        binding.shown = false;
        this.dismissed = binding.context;
      }
    });
  }
}
