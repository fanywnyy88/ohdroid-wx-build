// Window-size breakpoint for the WineTong launcher. Threshold semantics
// follow the HarmonyOS multi-device recommendation (320/600/840vp) the same
// way the WineHua reference app splits its shells; the navigation decision is
// the 600vp line (<600vp bottom bar, >=600vp side rail), and the 840vp line
// is reserved for page layouts such as the library card grid.
export type Breakpoint = 'sm' | 'md' | 'lg';

const BREAKPOINT_MD_MIN_VP: number = 600;
const BREAKPOINT_LG_MIN_VP: number = 840;

// Maps a window width in vp (Area.width as fed back by onAreaChange) to its
// breakpoint.
export function breakpointOf(widthVp: number): Breakpoint {
  if (widthVp < BREAKPOINT_MD_MIN_VP) {
    return 'sm';
  }
  if (widthVp < BREAKPOINT_LG_MIN_VP) {
    return 'md';
  }
  return 'lg';
}
