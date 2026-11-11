// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 theghostonline
// Ghost Stream theme: the theghostonline chrome (Ghost Store's inks and greys) with Ghost Stream's own
// pair, rose to violet, which the GPU stage, the halo, the main action and the wordmark take. Red is
// kept for one thing: being live.
export default {theme: {extend: {
  colors: {
    ink: '#0d0c16', panel: '#16142a', raised: '#1f1c36', lifted: '#29254a', line: '#332e55',
    muted: '#9b97b8', soft: '#d0cce6', snow: '#f4f2fa',
    rose: '#ff4d7d', 'rose-hi': '#ff7a9d', violet: '#7a4dff', 'violet-hi': '#a08aff',
    accent: '#8466ff', 'accent-lo': '#5b3df0', 'accent-hi': '#a08aff',
    live: '#ff3b5c', good: '#4cc38a', warn: '#f5b82e', bad: '#ff5d73',
  },
  fontFamily: {
    inter: './assets/Inter-Regular.ttf', mid: './assets/Inter-Medium.ttf',
    semi: './assets/Inter-SemiBold.ttf', heavy: './assets/Inter-Bold.ttf',
    display: './assets/Archivo-ExtraBold.ttf', title: './assets/Archivo-Bold.ttf',
  },
}}};
