// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 theghostonline
// Colours and sizes shared by the screens. Class sizes are logical px (1280 wide); numbers in a style
// are render px (1920 wide), so they go through px().

export const S = 1920 / 1280;
export const px = v => Math.round(v * S);

export const ROSE = '#ff4d7d';
export const VIOLET = '#7a4dff';
export const WASH = [ROSE, VIOLET];
export const INK = '#0d0c16';
export const LIVE = '#ff3b5c';

export const COLOR = {ink: INK, snow: '#f4f2fa', soft: '#d0cce6', muted: '#9b97b8', line: '#332e55',
  rose: ROSE, violet: VIOLET, accent: '#a08aff', white: '#ffffff', live: LIVE, good: '#4cc38a',
  warn: '#f5b82e', bad: '#ff5d73'};

export const CONTENT_X = 64;   // the screens' left edge, logical px
export const CONTENT_Y = 112;  // below the top bar

/** '#rrggbb' + alpha 0..1 as '#rrggbbaa'. */
export function alpha(hex, a) {
  return String(hex).slice(0, 7) + Math.round(Math.max(0, Math.min(1, a)) * 255).toString(16).padStart(2, '0');
}

/** Mixes '#rrggbb' toward another colour by k (0..1). */
export function mix(hex, target, k) {
  const rgb = h => [16, 8, 0].map(shift => (parseInt(String(h).slice(1, 7), 16) >> shift) & 255);
  const a = rgb(hex), b = rgb(target);
  return `#${a.map((v, i) => Math.round(v + (b[i] - v) * k).toString(16).padStart(2, '0')).join('')}`;
}

export const hexNum = hex => parseInt(String(hex).slice(1, 7), 16);
