// Launch option bitfield for the ctl Launch frame; mirrors wine_ctl.h.
//
// OPEN_DIRECTORY carries no renderer or Windows version: winetong_ctl.c
// rejects that combination, so a caller's default renderer (the product media
// reports DXVK) must not leak into a folder launch.
export const CTL_OPEN_DIRECTORY: number = 4;
export const CTL_WINDOWS_SHIFT: number = 8;

export function launchOptions(directory: boolean, windowsVersion: number,
  renderer: number): number {
  if (directory) {
    return CTL_OPEN_DIRECTORY;
  }
  return (windowsVersion << CTL_WINDOWS_SHIFT) | renderer;
}
