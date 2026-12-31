// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 theghostonline
// The stream engine as the screens see it. This polls the console engine's HTTP control API
// (ps5stream-engine.elf on 127.0.0.1:9962) and exposes:
//   {phase: 'waiting' | 'ready' | 'starting' | 'live', viewer: {ip} | null, obs: {connected, url} | null,
//    stream: {codec, encoder, capture, width, height, fps, bitrate, audio, liveSec} | null,
//    stats: {fps, latencyMs, mbps, linkPct, slicesLost, dropped, frames, encodeMs, rttMs} | null,
//    history: {fps: [], latency: [], mbps: []}, consoleIp, engineUp, engineVersion, event, start(), stop()}
// On the Mac preview, tools/stub_engine.py answers on the same port.
import {useCallback, useEffect, useRef, useState} from 'react';
import {Http, FileSystem} from '@ps5-react/core';

const ENGINE = 'http://127.0.0.1:9962';
const PAYLOAD_MANAGER = 'http://127.0.0.1:8084';
// Payload Manager keeps uploads under local/; older layouts in their own folder.
const ENGINE_ELFS = [
  '/data/pldmgr/payloads/local/ps5stream-engine/ps5stream-engine.elf',
  '/data/pldmgr/payloads/ps5stream-engine/ps5stream-engine.elf',
];
const POLL_LIVE_MS = 500;   // while streaming, refresh stats this often
const POLL_IDLE_MS = 900;   // when idle, poll less
const MISSES_BEFORE_LOAD = 3;  // one slow answer must not reload (and so cut) a live engine
const HISTORY = 60;         // samples kept for the sparklines (30 s while live)

function engineElf() {
  try {
    return ENGINE_ELFS.find(path => FileSystem.exists(path)) || null;
  } catch (err) {
    return null;
  }
}

// An abort signal that fires after ms (the transport has no AbortController).
function timeoutSignal(ms) {
  const listeners = new Set();
  const signal = {aborted: false,
    addEventListener: (t, fn) => { if (t === 'abort') listeners.add(fn); },
    removeEventListener: (t, fn) => listeners.delete(fn)};
  const id = setTimeout(() => { signal.aborted = true; for (const fn of [...listeners]) fn(); }, ms);
  return {signal, clear: () => clearTimeout(id)};
}

async function call(path, {method = 'GET', timeoutMs = 4000} = {}) {
  const timer = timeoutSignal(timeoutMs);
  try {
    const res = await Http.request(ENGINE + path, {method, maxBytes: 65536, signal: timer.signal});
    const text = await res.text();
    const data = text ? JSON.parse(text) : {};
    if (!res.ok) { const e = new Error(data.error || `HTTP ${res.status}`); e.data = data; throw e; }
    return data;
  } finally {
    timer.clear();
  }
}

// Ask Payload Manager to load the engine when it isn't answering yet. PM 0.6
// needs POST + the request marker; older versions take a GET.
async function startEngine() {
  const elf = engineElf();
  if (!elf) return false;
  const url = `${PAYLOAD_MANAGER}/loadpayload:${elf}`;
  try {
    const timer = timeoutSignal(15000);
    let res = await Http.request(url, {method: 'POST', headers: {'X-PLDMGR-Request': '1'}, body: '', maxBytes: 65536, signal: timer.signal});
    if (res.status === 404 || res.status === 405) res = await Http.request(url, {method: 'GET', maxBytes: 65536});
    timer.clear();
    return res.ok;
  } catch (err) {
    return false;
  }
}

const hostOf = url => (/^https?:\/\/([^/:]+)/.exec(url || '') || [])[1] || null;
const push = (list, value) => [...list.slice(-(HISTORY - 1)), value];
const EMPTY = {fps: [], latency: [], mbps: []};

export function useStreamEngine(settings) {
  const [state, setState] = useState({phase: 'waiting', viewer: null, obs: null, stream: null, stats: null,
    consoleIp: null, engineUp: false, engineVersion: null, history: EMPTY});
  const [event, setEvent] = useState(null);
  const lastEvent = useRef(0);
  const loading = useRef(false);
  const misses = useRef(0);
  const phaseRef = useRef('waiting');

  // Keep the engine's viewer choice in step with Settings.
  useEffect(() => {
    call(`/api/config?viewer=${settings.viewer}`, {method: 'POST', timeoutMs: 2000}).catch(() => {});
  }, [settings.viewer]);

  // Poll the engine; start it through Payload Manager if it isn't answering.
  useEffect(() => {
    let alive = true;
    let timer = null;
    const poll = async () => {
      if (!alive) return;
      try {
        const s = await call('/api/status');
        if (!alive) return;
        misses.current = 0;
        phaseRef.current = s.phase || 'waiting';
        setState(prev => {
          const live = s.phase === 'live' && s.stats;
          const history = live ? {
            fps: push(prev.history.fps, s.stats.fps || 0),
            latency: push(prev.history.latency, s.stats.latencyMs || 0),
            mbps: push(prev.history.mbps, s.stats.mbps || 0),
          } : s.phase === 'live' ? prev.history : EMPTY;
          return {phase: s.phase || 'waiting', viewer: s.viewer || null,
            obs: s.obsUrl ? {connected: !!s.obs, url: s.obsUrl} : null, stream: s.stream || null,
            stats: s.stats || null, consoleIp: hostOf(s.obsUrl), engineUp: true, engineVersion: s.version || null, history};
        });
        if (s.event && s.event !== lastEvent.current) {
          lastEvent.current = s.event;
          if (s.eventText) setEvent({id: s.event, text: s.eventText});
        }
      } catch (err) {
        if (!alive) return;
        phaseRef.current = 'waiting';
        setState(prev => ({...prev, phase: 'waiting', viewer: null, obs: null, stream: null, stats: null,
          engineUp: false, engineVersion: null, history: EMPTY}));
        misses.current += 1;
        if (misses.current >= MISSES_BEFORE_LOAD && !loading.current) {
          loading.current = true; misses.current = 0; await startEngine(); loading.current = false;
        }
      }
      if (alive) timer = setTimeout(poll, phaseRef.current === 'live' ? POLL_LIVE_MS : POLL_IDLE_MS);
    };
    poll();
    return () => { alive = false; clearTimeout(timer); };
  }, []);

  const start = useCallback(async () => {
    const q = `resolution=${settings.resolution}&fps=${settings.fps}&codec=${settings.codec}` +
      `&bitrate=${settings.bitrate}&capture=${settings.capture}`;
    try {
      const r = await call(`/api/start?${q}`, {method: 'POST', timeoutMs: 6000});
      if (r.notice) setEvent({id: Date.now(), text: r.notice});
      phaseRef.current = 'starting';
      setState(prev => ({...prev, phase: 'starting'}));
      return true;
    } catch (err) {
      setEvent({id: Date.now(), text: err.message || 'Could not start'});
      return false;
    }
  }, [settings]);

  const stop = useCallback(async () => {
    try { await call('/api/stop', {method: 'POST', timeoutMs: 4000}); } catch (err) { /* ignore */ }
    setState(prev => ({...prev, stats: null}));
  }, []);

  return {...state, event, start, stop};
}
