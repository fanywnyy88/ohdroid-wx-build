// Pure theme-mode rules for WineTong (UI-1a): the three launcher theme
// modes (follow system / pinned light / pinned dark) and the field-level
// adoption of the stored pinned choice. The module imports nothing on
// purpose: tests/theme-plan-test.mjs transpiles this exact source on the
// build host and asserts on it, so the shipped rules and the checked rules
// cannot drift. Everything with kit dependencies (the setColorMode call)
// stays in ThemeService.ets.
//
// The mode is derived from two persisted booleans instead of a third
// stored enum: followSystemTheme keeps its name and meaning from schema 2
// (follow the system color mode vs pin the app's own appearance), and
// darkPinned picks the pinned appearance. The pair maps onto the platform
// color modes as: follow -> COLOR_MODE_NOT_SET, follow-off + dark -> DARK,
// follow-off + light -> LIGHT.

// The three theme modes the launcher can be in.
export type ThemeMode = 'system' | 'light' | 'dark';

// Field-level adoption of the stored pinned-appearance choice. Only an
// explicit false means light; a missing (undefined, pre-field schema-2 file)
// or corrupted value keeps dark — the appearance every pre-UI-1a build
// pinned. Pure.
export function adoptDarkPinned(darkPinned: boolean): boolean {
  return darkPinned !== false;
}

// The theme mode for the persisted settings pair. followSystemTheme wins
// when set; otherwise darkPinned picks the pinned appearance. Pure.
export function modeFromSettings(followSystemTheme: boolean, darkPinned: boolean): ThemeMode {
  if (followSystemTheme) {
    return 'system';
  }
  return darkPinned ? 'dark' : 'light';
}
