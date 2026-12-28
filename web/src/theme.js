const KEY = 'cuf-theme';

export function storedTheme() {
  try { return localStorage.getItem(KEY) || 'auto'; } catch { return 'auto'; }
}

/** @param {'auto'|'light'|'dark'} [mode] remembered when given; without it the stored one is used. */
export function applyTheme(mode) {
  if (mode) {
    try { localStorage.setItem(KEY, mode); } catch { /* private mode */ }
  } else {
    mode = storedTheme();
  }
  if (mode === 'auto') document.documentElement.removeAttribute('data-theme');
  else document.documentElement.setAttribute('data-theme', mode);
}
