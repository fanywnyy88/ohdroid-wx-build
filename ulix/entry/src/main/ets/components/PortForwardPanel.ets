// Port forwarding rules: host ports forwarded to guest TCP/UDP services. The
// rules text is shared with the page, which hands it to the next session start
// and persists it.
import {
  FORWARD_MAX_RULES,
  ForwardRule,
  forwardRuleSummary,
  makeForwardSpec,
  parseForwardRule,
  parseForwardRules,
} from '../service/PortForwarding';

@Component
export struct PortForwardPanel {
  @Link forwardsText: string;
  onPersist: () => void = () => {};
  onClose: () => void = () => {};
  @State private hostPort: string = '';
  @State private guestPort: string = '';
  @State private protocol: string = 'tcp';

  private rules(): ForwardRule[] {
    return parseForwardRules(this.forwardsText);
  }

  private toast(message: string): void {
    this.getUIContext().getPromptAction().showToast({ message: message });
  }

  private addRule(): void {
    const hostPort = Number(this.hostPort.trim());
    const guestPort = Number(this.guestPort.trim());
    if (!Number.isInteger(hostPort) || hostPort < 1024 || hostPort > 65535) {
      this.toast('宿主端口需在 1024–65535');
      return;
    }
    if (!Number.isInteger(guestPort) || guestPort < 1 || guestPort > 65535) {
      this.toast('guest 端口需在 1–65535');
      return;
    }
    // The panel edits ports only; the rule keeps the host and guest address
    // defaults (127.0.0.1 and the DHCP lease).
    const spec = makeForwardSpec(this.protocol, '', hostPort, '', guestPort);
    if (!parseForwardRule(spec).valid) {
      this.toast('端口不合法');
      return;
    }
    const lines: string[] = [];
    for (const line of this.forwardsText.split('\n')) {
      const trimmed = line.trim();
      if (trimmed.length > 0) lines.push(trimmed);
    }
    if (lines.length >= FORWARD_MAX_RULES) {
      this.toast('最多 16 条映射');
      return;
    }
    if (lines.includes(spec)) {
      this.toast('规则已存在');
      return;
    }
    lines.push(spec);
    this.forwardsText = lines.join('\n');
    this.hostPort = '';
    this.guestPort = '';
    this.onPersist();
  }

  private removeRule(rule: ForwardRule): void {
    const lines: string[] = [];
    let removed = false;
    for (const line of this.forwardsText.split('\n')) {
      const trimmed = line.trim();
      if (trimmed.length === 0) continue;
      if (!removed && trimmed === rule.spec) {
        removed = true;
        continue;
      }
      lines.push(trimmed);
    }
    this.forwardsText = lines.join('\n');
    this.onPersist();
  }

  build() {
    Column() {
      Scroll() {
        Column({ space: 12 }) {
          Row() {
            Text($r('app.string.port_forwarding')).fontSize(20).fontWeight(FontWeight.Medium).fontColor('#202124')
            Blank()
            Button('关闭', { buttonStyle: ButtonStyleMode.TEXTUAL, controlSize: ControlSize.SMALL })
              .onClick(() => this.onClose())
          }
          .width('100%')
          Text('宿主端口转发到 guest 的 TCP/UDP 服务；宿主默认只监听 127.0.0.1，端口需不小于 1024，最多 16 条，下次启动桌面生效。')
            .fontSize(12).fontColor('#5F6368').width('100%')
          if (this.rules().length === 0) {
            Text('还没有映射规则')
              .fontSize(14).fontColor('#9AA0A6').width('100%').textAlign(TextAlign.Center)
              .padding({ top: 12, bottom: 12 })
          } else {
            Column({ space: 8 }) {
              ForEach(this.rules(), (rule: ForwardRule, index: number) => {
                Row({ space: 10 }) {
                  Text(rule.valid ? rule.protocol.toUpperCase() : '?')
                    .fontSize(11).fontColor('#FFFFFF')
                    .padding({ left: 6, right: 6, top: 2, bottom: 2 })
                    .backgroundColor(rule.valid ? (rule.protocol === 'udp' ? '#772953' : '#E95420') : '#9AA0A6')
                    .borderRadius(5)
                  Column({ space: 2 }) {
                    Text(forwardRuleSummary(rule))
                      .fontSize(13).fontColor('#202124').maxLines(1)
                      .textOverflow({ overflow: TextOverflow.Ellipsis })
                      .width('100%').textAlign(TextAlign.Start)
                    Text(rule.spec)
                      .fontSize(11).fontColor('#5F6368').maxLines(1)
                      .textOverflow({ overflow: TextOverflow.Ellipsis })
                      .width('100%').textAlign(TextAlign.Start)
                  }
                  .alignItems(HorizontalAlign.Start)
                  .layoutWeight(1)
                  Button({ type: ButtonType.Circle }) {
                    SymbolGlyph($r('sys.symbol.xmark')).fontSize(14).fontColor(['#5F6368'])
                  }
                  .width(32)
                  .height(32)
                  .buttonStyle(ButtonStyleMode.TEXTUAL)
                  .onClick(() => this.removeRule(rule))
                }
                .width('100%')
                .padding(10)
                .backgroundColor('#F5F5F5')
                .borderRadius(12)
              }, (rule: ForwardRule, index: number) => rule.spec + ':' + index)
            }
            .width('100%')
          }
          Divider().color('#E0E0E0').width('100%')
          Text('添加规则').fontSize(14).fontWeight(FontWeight.Medium).fontColor('#202124').width('100%')
          Row({ space: 8 }) {
            TextInput({ text: this.hostPort, placeholder: '宿主端口' })
              .type(InputType.Number)
              .layoutWeight(1)
              .onChange((value: string) => { this.hostPort = value; })
            Text('→').fontSize(16).fontColor('#5F6368')
            TextInput({ text: this.guestPort, placeholder: 'guest 端口' })
              .type(InputType.Number)
              .layoutWeight(1)
              .onChange((value: string) => { this.guestPort = value; })
          }
          .width('100%')
          Row({ space: 8 }) {
            Button('TCP', {
              buttonStyle: this.protocol === 'tcp' ? ButtonStyleMode.NORMAL : ButtonStyleMode.TEXTUAL
            }).onClick(() => { this.protocol = 'tcp'; })
            Button('UDP', {
              buttonStyle: this.protocol === 'udp' ? ButtonStyleMode.NORMAL : ButtonStyleMode.TEXTUAL
            }).onClick(() => { this.protocol = 'udp'; })
            Blank()
            Button('添加').onClick(() => this.addRule())
          }
          .width('100%')
        }
        .width('92%')
        .constraintSize({ maxWidth: 560 })
        .padding(20)
        .backgroundColor('#FFFFFF')
        .borderRadius(20)
        .margin({ top: 20, bottom: 20 })
      }
      .width('100%')
      .height('100%')
      .align(Alignment.Center)
      .scrollBar(BarState.Auto)
    }
    .width('100%')
    .height('100%')
    .backgroundColor('#CC000000')
    .hitTestBehavior(HitTestMode.Default)
  }
}
