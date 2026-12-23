// SPDX-License-Identifier: GPL-2.0-or-later
// The session's statistics, as the pill Andarium draws over the guest: the
// app process's CPU share, the guest's own memory and the presented frame
// rate. The model reads them only while this pill shows.
import { SessionModel } from '../model/SessionModel';
import { Theme } from './ProductUI';

@Component
export struct StatsPill {
  @ObjectLink model: SessionModel;

  build() {
    Text(this.model.statsText())
      .fontSize(12)
      .fontColor(Theme.text)
      .backgroundColor('#A6000000')
      .padding({ left: 10, right: 10, top: 6, bottom: 6 })
      .borderRadius(12)
      .position({ x: 16, y: 12 })
  }
}
