import { memo, useCallback, useEffect, useMemo, useRef, useState } from "react";
import {
  createCoalescedInvoker,
  rpcBridge,
  type CameraKeyframeItem,
  type PlayheadTelemetry,
  type SpeedRampItem,
  type TimelineOverlapItem,
  type TimelineSequencePayload,
  type TimelineStripItem,
  type TimelineTrackStateItem,
  type ViewportCompositionMode,
} from "../../bridge/rpc";
import { useI18n } from "../../i18n/useI18n";
import type { ResolvedTheme, ToastKind } from "../../stores/appStore";
import { MEDIA_BIN_DRAG_MIME } from "../editor/MediaBinPanel";

const RULER_H = 28;
const TRACK_H = 26;
const TRACK_COLLAPSED_H = 14;

type TimelineToolMode = "select" | "razor";
type DragOpKind =
  | "move"
  | "trim_left"
  | "trim_right"
  | "rolling"
  | "slip"
  | "slide"
  | "stop_frame"
  | "fade_in"
  | "fade_out"
  | "mark_in"
  | "mark_out"
  | "marquee";

interface ActiveDragState {
  kind: DragOpKind;
  stripId?: string;
  rightStripId?: string;
  track: number;
  startClientX: number;
  startClientY: number;
  origStartMs: number;
  origDurMs: number;
  origFadeMs?: number;
  otherFadeMs?: number;
  deltaMs: number;
  snapped: boolean;
  guideMs: number | null;
  clientX: number;
  clientY: number;
  shiftKey: boolean;
  altKey: boolean;
  // For marquee rubber-band selection
  anchorX?: number;
  anchorY?: number;
  currX?: number;
  currY?: number;
}

interface ContextMenuState {
  kind: "clip" | "overlap" | "track" | "ruler";
  x: number;
  y: number;
  strip?: TimelineStripItem;
  overlap?: TimelineOverlapItem;
  trackIndex?: number;
  timeMs?: number;
}

function formatRulerTick(ms: number, showHours: boolean): string {
  const totalSec = Math.max(0, Math.floor(ms / 1000));
  const hrs = Math.floor(totalSec / 3600);
  const mins = Math.floor((totalSec % 3600) / 60);
  const secs = totalSec % 60;
  if (showHours) {
    return `${hrs}:${String(mins).padStart(2, "0")}:${String(secs).padStart(2, "0")}`;
  }
  return `${String(mins).padStart(2, "0")}:${String(secs).padStart(2, "0")}`;
}

function formatTimecodePill(ms: number): string {
  const clamped = Math.max(0, Math.round(ms));
  const totalSec = Math.floor(clamped / 1000);
  const mins = Math.floor(totalSec / 60);
  const secs = totalSec % 60;
  const tenths = Math.floor((clamped % 1000) / 100);
  return `${String(mins).padStart(2, "0")}:${String(secs).padStart(2, "0")}.${tenths}`;
}

function chooseTickStepMs(pps: number): number {
  const steps = [
    1000, 2000, 5000, 10000, 15000, 30000, 60000, 120000, 300000, 600000, 1800000,
  ];
  for (const step of steps) {
    if ((step / 1000) * pps >= 72) return step;
  }
  return 1800000;
}

export interface ProTimelineProps {
  sequence: TimelineSequencePayload;
  viewportMode: ViewportCompositionMode;
  resolvedTheme: ResolvedTheme;
  playheadMsRef: React.MutableRefObject<number>;
  inMs?: number | null;
  outMs?: number | null;
  onSetInMs?: (ms: number) => void;
  onSetOutMs?: (ms: number) => void;
  acquireAirspaceLock: (id: string) => void;
  releaseAirspaceLock: (id: string) => void;
  onDomainActive: () => void;
  onSequenceChange: (next: TimelineSequencePayload) => void;
  onSelectStripId?: (id: string | null) => void;
  onSelectOverlapId?: (overlapId: string | null) => void;
  onSelectTelestrationId: (id: string) => void;
  onOpenExportModal: () => void;
  onPushToast: (message: string, kind?: ToastKind) => void;
}

export const ProTimeline = memo(function ProTimeline({
  sequence,
  viewportMode,
  resolvedTheme,
  playheadMsRef,
  inMs,
  outMs,
  onSetInMs,
  onSetOutMs,
  acquireAirspaceLock,
  releaseAirspaceLock,
  onDomainActive,
  onSequenceChange,
  onSelectStripId,
  onSelectOverlapId,
  onSelectTelestrationId,
  onOpenExportModal,
  onPushToast,
}: ProTimelineProps) {
  const { t } = useI18n();
  const isChildHwnd = viewportMode === "child_hwnd_fallback";

  const [heightPx, setHeightPx] = useState(236);
  const [zoomNorm, setZoomNorm] = useState(0.35);
  const [scrollX, setScrollX] = useState(0);
  const [toolMode, setToolMode] = useState<TimelineToolMode>("select");
  const [selectedIds, setSelectedIds] = useState<string[]>([]);
  const [selectedTrack, setSelectedTrack] = useState<number>(0);
  const [hoverCursor, setHoverCursor] = useState<string>("pointer");
  const [lockedPulseTrack, setLockedPulseTrack] = useState<number | null>(null);
  const [compactHeader, setCompactHeader] = useState(() =>
    typeof window !== "undefined" ? window.innerWidth < 1280 : false
  );

  // Popovers & Context Menus (all strictly inside timeline bounds + airspace-locked)
  const [addMenuOpen, setAddMenuOpen] = useState(false);
  const [stopFrameDurMs, setStopFrameDurMs] = useState(2000);
  const [stopFramePresetOpen, setStopFramePresetOpen] = useState(false);
  const [voElapsedSec, setVoElapsedSec] = useState(0);
  const [rampEditorStrip, setRampEditorStrip] = useState<TimelineStripItem | null>(null);
  const [rampSpeed, setRampSpeed] = useState(0.5);
  const [transEditor, setTransEditor] = useState<{
    clipId: string;
    edge: "in" | "out";
    type: "none" | "crossfade" | "dip_to_black";
    durationMs: number;
  } | null>(null);
  const [overlapPopover, setOverlapPopover] = useState<TimelineOverlapItem | null>(null);
  const [gainPopoverTrack, setGainPopoverTrack] = useState<number | null>(null);
  const [kfEditorIndex, setKfEditorIndex] = useState<number | null>(null);
  const [contextMenu, setContextMenu] = useState<ContextMenuState | null>(null);

  // Active pointer drag (base-layer clip/fade/mark preview only; marquee & hover live on imperative overlay!)
  const [dragState, setDragState] = useState<ActiveDragState | null>(null);

  // 4-Level LOD Waveform cache keyed by strip id (debounced on zoom/scroll, zero self-loops)
  const [waveforms, setWaveforms] = useState<Record<string, Array<[number, number]>>>({});
  const waveformReqIdRef = useRef(0);
  const lockedPulseTimerRef = useRef<number | null>(null);

  const sectionRef = useRef<HTMLElement | null>(null);
  const trackViewportRef = useRef<HTMLDivElement | null>(null);
  // Dual-Layer Canvas2D split:
  // 1. baseCanvasRef: static ruler, tracks, clips, overlaps, fades, waveforms (repaints ONLY on model/zoom/selection change)
  // 2. overlayCanvasRef: 60 Hz imperative playhead needle, snap guide, razor line, marquee rect, floating timecode pill (0 React re-renders!)
  const baseCanvasRef = useRef<HTMLCanvasElement | null>(null);
  const overlayCanvasRef = useRef<HTMLCanvasElement | null>(null);
  const holdBadgeRef = useRef<HTMLSpanElement | null>(null);
  const [viewportW, setViewportW] = useState(720);

  // Imperative 60Hz overlay refs (ZERO React re-renders on playhead move, razor hover, marquee, or ruler scrub)
  const razorHoverMsRef = useRef<number | null>(null);
  const dropPreviewMsRef = useRef<number | null>(null);
  const snapGuideMsRef = useRef<number | null>(null);
  const marqueeRectRef = useRef<{ x1: number; y1: number; x2: number; y2: number } | null>(null);
  const scrubPillMsRef = useRef<number | null>(null);
  const rulerScrubbingRef = useRef(false);

  // Latest-wins in-flight RPC coalescer for timeline ruler scrubbing (playback.scrubTo)
  const coalescedScrub = useMemo(
    () =>
      createCoalescedInvoker((timeMs: number, audioProbe: boolean) =>
        rpcBridge.invoke("playback.scrubTo", { timeMs, audioProbe })
      ),
    []
  );

  useEffect(() => {
    return () => {
      coalescedScrub.cancel();
      if (lockedPulseTimerRef.current !== null) {
        window.clearTimeout(lockedPulseTimerRef.current);
      }
    };
  }, [coalescedScrub]);

  // Responsive track header width (148px default, 96px on < 1280px)
  useEffect(() => {
    const onResize = () => setCompactHeader(window.innerWidth < 1280);
    window.addEventListener("resize", onResize);
    return () => window.removeEventListener("resize", onResize);
  }, []);

  // Airspace lock for ALL timeline popovers and context menus in child_hwnd_fallback
  const anyPopoverOpen =
    addMenuOpen ||
    stopFramePresetOpen ||
    rampEditorStrip !== null ||
    transEditor !== null ||
    overlapPopover !== null ||
    gainPopoverTrack !== null ||
    kfEditorIndex !== null ||
    contextMenu !== null;

  useEffect(() => {
    if (isChildHwnd && anyPopoverOpen) {
      acquireAirspaceLock("timelinePopover");
    } else {
      releaseAirspaceLock("timelinePopover");
    }
    return () => releaseAirspaceLock("timelinePopover");
  }, [isChildHwnd, anyPopoverOpen, acquireAirspaceLock, releaseAirspaceLock]);

  // Helper to read track state cleanly
  const getTrackState = useCallback(
    (trackIndex: number): TimelineTrackStateItem => {
      const found = sequence.trackStates?.find((ts) => ts.trackIndex === trackIndex);
      return (
        found ?? {
          trackIndex,
          muted: false,
          soloed: false,
          locked: false,
          visible: true,
          collapsed: false,
          gainDb: 0,
          audible: true,
        }
      );
    },
    [sequence.trackStates]
  );

  // Track vertical geometry supporting collapsed tracks
  const trackLayout = useMemo(() => {
    let y = RULER_H;
    const rows: Array<{ index: number; y: number; h: number; collapsed: boolean }> = [];
    for (let i = 0; i < 7; ++i) {
      const collapsed = getTrackState(i).collapsed;
      const h = collapsed ? TRACK_COLLAPSED_H : TRACK_H;
      rows.push({ index: i, y, h, collapsed });
      y += h;
    }
    return { rows, totalH: y };
  }, [getTrackState]);

  const trackIndexAtY = useCallback(
    (ly: number): number => {
      for (const r of trackLayout.rows) {
        if (ly >= r.y && ly < r.y + r.h) return r.index;
      }
      return -1;
    },
    [trackLayout]
  );

  const triggerLockedTrackFeedback = useCallback(
    (trackIndex: number) => {
      setLockedPulseTrack(trackIndex);
      onPushToast(t("timeline_e2.track_locked_toast"), "warning");
      if (lockedPulseTimerRef.current !== null) {
        window.clearTimeout(lockedPulseTimerRef.current);
      }
      lockedPulseTimerRef.current = window.setTimeout(() => {
        lockedPulseTimerRef.current = null;
        setLockedPulseTrack((cur) => (cur === trackIndex ? null : cur));
      }, 650);
    },
    [onPushToast, t]
  );

  // Cached Canvas2D semantic theme colors resolved from CSS tokens
  const canvasColors = useMemo(() => {
    if (typeof window === "undefined") {
      return {
        rulerBg: "rgba(15, 16, 18, 0.72)",
        tick: "rgba(255, 255, 255, 0.16)",
        tickText: "#a1a7b5",
        laneAlt: "rgba(255, 255, 255, 0.025)",
        laneOdd: "rgba(0, 0, 0, 0.08)",
        laneBorder: "rgba(255, 255, 255, 0.07)",
        waveform: "rgba(255, 255, 255, 0.42)",
        duckScrim: "rgba(15, 16, 18, 0.45)",
        excitement: "rgba(248, 180, 203, 0.35)",
        accent: "#5b4ce6",
        accentHighlight: "#f8b4cb",
        statusWarn: "#fbbf24",
        bgCanvas: "#0f1012",
      };
    }
    const styles = getComputedStyle(document.documentElement);
    const read = (name: string, fallback: string) =>
      styles.getPropertyValue(name).trim() || fallback;
    void resolvedTheme;
    return {
      rulerBg: read("--rl-tl-ruler-bg", "rgba(15, 16, 18, 0.72)"),
      tick: read("--rl-tl-tick", "rgba(255, 255, 255, 0.16)"),
      tickText: read("--rl-tl-tick-text", "#a1a7b5"),
      laneAlt: read("--rl-tl-lane-alt", "rgba(255, 255, 255, 0.025)"),
      laneOdd: read("--rl-tl-lane-odd", "rgba(0, 0, 0, 0.08)"),
      laneBorder: read("--rl-tl-lane-border", "rgba(255, 255, 255, 0.07)"),
      waveform: read("--rl-tl-waveform", "rgba(255, 255, 255, 0.42)"),
      duckScrim: read("--rl-tl-duck-scrim", "rgba(15, 16, 18, 0.45)"),
      excitement: read("--rl-tl-excitement", "rgba(248, 180, 203, 0.35)"),
      accent: read("--rl-accent", "#5b4ce6"),
      accentHighlight: read("--rl-accent-highlight", "#f8b4cb"),
      statusWarn: read("--rl-status-warn", "#fbbf24"),
      bgCanvas: read("--rl-bg-canvas", "#0f1012"),
    };
  }, [resolvedTheme]);

  // Dynamic logarithmic zoom scale
  const totalSec = Math.max(10, (sequence.totalDurationMs || 60000) / 1000);
  const minPps = Math.max(0.05, (viewportW - 24) / totalSec);
  const maxPps = Math.max(minPps * 2, 160);
  const pps = minPps * Math.pow(maxPps / minPps, zoomNorm);
  const pxPerMs = pps / 1000;
  const contentWidthPx = Math.max(viewportW, totalSec * pps + 40);
  const maxScrollX = Math.max(0, contentWidthPx - viewportW);

  // Sync effective In/Out range from either SequenceModel or appStore props
  const effectiveInMs =
    typeof sequence.markInMs === "number" && sequence.markInMs >= 0
      ? sequence.markInMs
      : inMs ?? null;
  const effectiveOutMs =
    typeof sequence.markOutMs === "number" && sequence.markOutMs >= 0
      ? sequence.markOutMs
      : outMs ?? null;

  // Observe track viewport width (debounced cleanly via requestAnimationFrame)
  useEffect(() => {
    const el = trackViewportRef.current;
    if (!el) return;
    let rafId = 0;
    const syncW = () => {
      if (rafId) window.cancelAnimationFrame(rafId);
      rafId = window.requestAnimationFrame(() => {
        rafId = 0;
        const nextW = Math.max(200, el.clientWidth);
        setViewportW((prev) => (prev === nextW ? prev : nextW));
      });
    };
    setViewportW(Math.max(200, el.clientWidth));
    const obs = new ResizeObserver(syncW);
    obs.observe(el);
    return () => {
      if (rafId) window.cancelAnimationFrame(rafId);
      obs.disconnect();
    };
  }, []);

  // Voice-Over live recording timer
  useEffect(() => {
    if (!sequence.voiceOverRecording) {
      setVoElapsedSec(0);
      return;
    }
    const id = window.setInterval(() => setVoElapsedSec((s) => s + 1), 1000);
    return () => window.clearInterval(id);
  }, [sequence.voiceOverRecording]);

  // Debounced 4-Level LOD Waveform query on zoom/scroll/strips change (with request cancellation!)
  useEffect(() => {
    const reqId = ++waveformReqIdRef.current;
    const timer = window.setTimeout(() => {
      const audioStrips = sequence.strips.filter(
        (s) => s.track === 0 || s.track === 5 || s.track === 6
      );
      for (const st of audioStrips) {
        const clipPx = Math.max(24, Math.min(512, Math.round((st.durationMs / 1000) * pps)));
        void rpcBridge
          .invoke<{ peaks?: Array<[number, number]> }>("timeline.getWaveformLod", {
            stripId: st.id,
            startMs: st.sourceInMs,
            endMs: st.sourceOutMs || st.durationMs,
            widthPx: clipPx,
          })
          .then((res) => {
            if (waveformReqIdRef.current === reqId && Array.isArray(res.peaks)) {
              setWaveforms((prev) => ({ ...prev, [st.id]: res.peaks! }));
            }
          })
          .catch(() => {});
      }
    }, 90);
    return () => {
      window.clearTimeout(timer);
    };
  }, [sequence.strips, pps]);

  // Layer 2 (Dynamic 60Hz Imperative Overlay): Playhead needle, snap guide, razor line, marquee, drop line, timecode pill
  const paintOverlay = useCallback(() => {
    const canvas = overlayCanvasRef.current;
    if (!canvas) return;
    const dpr = window.devicePixelRatio || 1;
    const totalH = trackLayout.totalH;
    const targetW = Math.max(1, Math.round(viewportW * dpr));
    const targetH = Math.max(1, Math.round(totalH * dpr));
    if (canvas.width !== targetW || canvas.height !== targetH) {
      canvas.width = targetW;
      canvas.height = targetH;
    }
    const ctx = canvas.getContext("2d");
    if (!ctx) return;

    ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
    ctx.clearRect(0, 0, viewportW, totalH);

    // 1. Magnetic Snap 2px Full-Height Vertical Guide Line
    if (snapGuideMsRef.current !== null) {
      const gx = (snapGuideMsRef.current / 1000) * pps - scrollX;
      ctx.fillStyle = canvasColors.accentHighlight;
      ctx.fillRect(gx - 1, 0, 2, totalH);
    }

    // 2. Razor Hover Line
    if (toolMode === "razor" && razorHoverMsRef.current !== null) {
      const rx = (razorHoverMsRef.current / 1000) * pps - scrollX;
      ctx.strokeStyle = "#f43f5e";
      ctx.lineWidth = 1.5;
      ctx.setLineDash([4, 3]);
      ctx.beginPath();
      ctx.moveTo(rx, RULER_H);
      ctx.lineTo(rx, totalH);
      ctx.stroke();
      ctx.setLineDash([]);
    }

    // 3. Media Bin Drag-and-Drop Cursor Line
    if (dropPreviewMsRef.current !== null) {
      const dx = (dropPreviewMsRef.current / 1000) * pps - scrollX;
      ctx.fillStyle = canvasColors.accent;
      ctx.fillRect(dx - 1, 0, 2, totalH);
    }

    // 4. Marquee Rubber-Band Selection Box
    if (marqueeRectRef.current) {
      const m = marqueeRectRef.current;
      const rx = Math.min(m.x1, m.x2);
      const ry = Math.min(m.y1, m.y2);
      const rw = Math.abs(m.x2 - m.x1);
      const rh = Math.abs(m.y2 - m.y1);
      ctx.fillStyle = "rgba(91, 76, 230, 0.2)";
      ctx.strokeStyle = canvasColors.accentHighlight;
      ctx.lineWidth = 1;
      ctx.fillRect(rx, ry, rw, rh);
      ctx.strokeRect(rx, ry, rw, rh);
    }

    // 5. 2px Playhead Needle + Diamond Head
    const px = (playheadMsRef.current / 1000) * pps - scrollX;
    if (px >= -10 && px <= viewportW + 10) {
      ctx.fillStyle = canvasColors.accentHighlight;
      ctx.fillRect(px - 1, 0, 2, totalH);
      ctx.fillStyle = canvasColors.accent;
      ctx.beginPath();
      ctx.moveTo(px, 0);
      ctx.lineTo(px + 6, 6);
      ctx.lineTo(px, 12);
      ctx.lineTo(px - 6, 6);
      ctx.closePath();
      ctx.fill();
    }

    // 6. Floating Timecode Pill during Ruler Scrubbing
    if (scrubPillMsRef.current !== null) {
      const label = formatTimecodePill(scrubPillMsRef.current);
      ctx.font = "600 10px monospace";
      const tw = ctx.measureText(label).width + 10;
      const pillX = Math.max(4, Math.min(viewportW - tw - 4, px - tw * 0.5));
      ctx.fillStyle = "rgba(15, 16, 18, 0.92)";
      ctx.fillRect(pillX, 4, tw, 16);
      ctx.strokeStyle = canvasColors.accentHighlight;
      ctx.lineWidth = 1;
      ctx.strokeRect(pillX + 0.5, 4.5, tw - 1, 15);
      ctx.fillStyle = "#ffffff";
      ctx.fillText(label, pillX + 5, 15);
    }
  }, [canvasColors.accent, canvasColors.accentHighlight, playheadMsRef, pps, scrollX, toolMode, trackLayout.totalH, viewportW]);

  // Imperative 60Hz playhead overlay + Stop-Frame hold badge sync (0 React re-renders, 0 base-layer repaints!)
  useEffect(() => {
    paintOverlay();
    return rpcBridge.subscribeTelemetry<PlayheadTelemetry>(
      "telemetry.playhead",
      (ev) => {
        const tMs = typeof ev.timeMs === "number" ? ev.timeMs : ev.time_ms ?? 0;
        if (!rulerScrubbingRef.current) {
          playheadMsRef.current = tMs;
        }
        paintOverlay();

        const badge = holdBadgeRef.current;
        if (badge) {
          const isHold = Boolean(ev.inStopFrame);
          if (isHold) {
            const remMs =
              typeof ev.stopFrameRemainingMs === "number" ? ev.stopFrameRemainingMs : 0;
            const durMs =
              typeof ev.stopFrameDurationMs === "number" ? ev.stopFrameDurationMs : 0;
            badge.dataset.active = "true";
            badge.style.display = "inline-flex";
            badge.textContent = `HOLD ${(remMs / 1000).toFixed(1)}s / ${(durMs / 1000).toFixed(1)}s`;
          } else if (badge.dataset.active === "true") {
            badge.dataset.active = "false";
            badge.style.display = "none";
          }
        }
      }
    );
  }, [paintOverlay, playheadMsRef]);

  // Local exact magnetic snap matching C++ TimelineSnapIndex (20px attract, 4px break-free)
  const computeLocalSnap = useCallback(
    (
      movingEdgesMs: number[],
      rawDeltaMs: number,
      excludedIds: Set<string>,
      prevGuideMs: number | null
    ): { snappedDeltaMs: number; snapped: boolean; guideMs: number | null } => {
      const candidates: number[] = [0, playheadMsRef.current];
      for (const st of sequence.strips) {
        if (excludedIds.has(st.id)) continue;
        candidates.push(st.startMs, st.startMs + st.durationMs);
      }
      if (effectiveInMs !== null) candidates.push(effectiveInMs);
      if (effectiveOutMs !== null) candidates.push(effectiveOutMs);
      for (const m of sequence.markers ?? []) {
        candidates.push(m.timeMs);
      }

      const attractMs = Math.max(20 / Math.max(1e-5, pxPerMs), 67); // >= 2 frames @ 30fps
      const breakFreeMs = Math.max(1, attractMs / 5); // 4px pull-out resistance

      if (prevGuideMs !== null) {
        for (const edge of movingEdgesMs) {
          const proposed = edge + rawDeltaMs;
          if (Math.abs(prevGuideMs - proposed) <= breakFreeMs) {
            return {
              snappedDeltaMs: prevGuideMs - edge,
              snapped: true,
              guideMs: prevGuideMs,
            };
          }
        }
      }

      let bestDist = attractMs + 1;
      let bestDelta = rawDeltaMs;
      let bestGuide: number | null = null;
      for (const edge of movingEdgesMs) {
        const proposed = edge + rawDeltaMs;
        for (const c of candidates) {
          const d = Math.abs(c - proposed);
          if (d <= attractMs && d < bestDist) {
            bestDist = d;
            bestDelta = c - edge;
            bestGuide = c;
          }
        }
      }

      return {
        snappedDeltaMs: bestDelta,
        snapped: bestGuide !== null,
        guideMs: bestGuide,
      };
    },
    [effectiveInMs, effectiveOutMs, playheadMsRef, pxPerMs, sequence.markers, sequence.strips]
  );

  // Sync In/Out to C++ SequenceModel and appStore
  const updateInOut = useCallback(
    (nextInMs: number | null, nextOutMs: number | null) => {
      onDomainActive();
      if (nextInMs !== null && onSetInMs) onSetInMs(nextInMs);
      if (nextOutMs !== null && onSetOutMs) onSetOutMs(nextOutMs);
      void rpcBridge
        .invoke<{ sequence?: TimelineSequencePayload }>("timeline.setInOut", {
          markInMs: nextInMs ?? -1,
          markOutMs: nextOutMs ?? -1,
        })
        .then((res) => {
          if (res.sequence) onSequenceChange(res.sequence);
        })
        .catch(() => {});
    },
    [onDomainActive, onSequenceChange, onSetInMs, onSetOutMs]
  );

  // Update per-track state (Mute, Solo, Lock, Visible, Collapsed, Gain)
  const updateTrackState = useCallback(
    (
      trackIndex: number,
      patch: Partial<{
        muted: boolean;
        soloed: boolean;
        locked: boolean;
        visible: boolean;
        collapsed: boolean;
        gainDb: number;
      }>
    ) => {
      onDomainActive();
      void rpcBridge
        .invoke<{ sequence?: TimelineSequencePayload }>("timeline.setTrackState", {
          trackIndex,
          ...patch,
        })
        .then((res) => {
          if (res.sequence) onSequenceChange(res.sequence);
        })
        .catch(() => {});
    },
    [onDomainActive, onSequenceChange]
  );

  // Keyboard shortcuts: V (Select), C (Razor), S (Split), H (Stop-Frame), I/O (In/Out), M (Marker)
  useEffect(() => {
    const onKeyDown = (e: KeyboardEvent) => {
      const target = e.target as HTMLElement | null;
      if (
        target &&
        (target.tagName === "INPUT" ||
          target.tagName === "TEXTAREA" ||
          target.tagName === "SELECT" ||
          target.isContentEditable)
      ) {
        return;
      }
      if (e.ctrlKey || e.altKey || e.metaKey) return;
      const lower = e.key.toLowerCase();
      if (lower === "c") {
        e.preventDefault();
        setToolMode("razor");
      } else if (lower === "v") {
        setToolMode("select");
      } else if (lower === "s") {
        e.preventDefault();
        onDomainActive();
        void rpcBridge
          .invoke<{ sequence?: TimelineSequencePayload }>("timeline.splitAtPlayhead", {
            timeMs: playheadMsRef.current,
          })
          .then((res) => {
            if (res.sequence) onSequenceChange(res.sequence);
          })
          .catch(() => {});
      } else if (lower === "h") {
        e.preventDefault();
        onDomainActive();
        void rpcBridge
          .invoke<{ sequence?: TimelineSequencePayload }>("timeline.addStopFrame", {
            timeMs: playheadMsRef.current,
            durationMs: stopFrameDurMs,
          })
          .then((res) => {
            if (res.sequence) onSequenceChange(res.sequence);
          })
          .catch(() => {});
      } else if (lower === "i") {
        e.preventDefault();
        updateInOut(playheadMsRef.current, effectiveOutMs);
      } else if (lower === "o") {
        e.preventDefault();
        updateInOut(effectiveInMs, playheadMsRef.current);
      } else if (lower === "m") {
        e.preventDefault();
        onDomainActive();
        void rpcBridge
          .invoke<{ sequence?: TimelineSequencePayload }>("timeline.addMarker", {
            timeMs: playheadMsRef.current,
            label: `M${(sequence.markers?.length ?? 0) + 1}`,
            color: "#F8B4CB",
          })
          .then((res) => {
            if (res.sequence) onSequenceChange(res.sequence);
          })
          .catch(() => {});
      }
    };
    window.addEventListener("keydown", onKeyDown);
    return () => window.removeEventListener("keydown", onKeyDown);
  }, [
    effectiveInMs,
    effectiveOutMs,
    onDomainActive,
    onSequenceChange,
    playheadMsRef,
    sequence.markers?.length,
    stopFrameDurMs,
    updateInOut,
  ]);

  // Layer 1 (Base Static Canvas): Ruler + In/Out Curtains + 7 Tracks + Waveforms + Overlaps
  // Repaints ONLY on sequence, zoom/scroll, selection, waveform, theme, or clip-drag preview changes!
  useEffect(() => {
    const canvas = baseCanvasRef.current;
    if (!canvas) return;
    const dpr = window.devicePixelRatio || 1;
    const totalH = trackLayout.totalH;
    const targetW = Math.max(1, Math.round(viewportW * dpr));
    const targetH = Math.max(1, Math.round(totalH * dpr));
    if (canvas.width !== targetW || canvas.height !== targetH) {
      canvas.width = targetW;
      canvas.height = targetH;
    }
    const ctx = canvas.getContext("2d");
    if (!ctx) return;

    ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
    ctx.clearRect(0, 0, viewportW, totalH);

    // 1. Ruler background + adaptive non-overlapping ticks
    ctx.fillStyle = canvasColors.rulerBg;
    ctx.fillRect(0, 0, viewportW, RULER_H);

    const stepMs = chooseTickStepMs(pps);
    const showHours = sequence.totalDurationMs >= 3600000;
    const startMs = Math.max(0, Math.floor(((scrollX / pps) * 1000) / stepMs) * stepMs);
    const endMs = Math.ceil(((scrollX + viewportW) / pps) * 1000);

    ctx.strokeStyle = canvasColors.tick;
    ctx.fillStyle = canvasColors.tickText;
    ctx.font = "10px monospace";
    ctx.beginPath();
    for (let tMs = startMs; tMs <= endMs; tMs += stepMs) {
      const x = (tMs / 1000) * pps - scrollX;
      ctx.moveTo(x, RULER_H - 8);
      ctx.lineTo(x, RULER_H);
      ctx.fillText(formatRulerTick(tMs, showHours), x + 3, 12);
    }
    ctx.stroke();

    // Crowd Excitement Ridge along bottom of ruler
    if (sequence.excitementCurve.length > 1) {
      ctx.fillStyle = canvasColors.excitement;
      ctx.beginPath();
      ctx.moveTo(0, RULER_H);
      for (let i = 0; i < sequence.excitementCurve.length; ++i) {
        const tSec = i * 2;
        const x = tSec * pps - scrollX;
        const h = Math.max(0, Math.min(1, sequence.excitementCurve[i])) * 10;
        ctx.lineTo(x, RULER_H - h);
      }
      ctx.lineTo(viewportW, RULER_H);
      ctx.closePath();
      ctx.fill();
    }

    // In/Out Range Bar on Ruler
    const liveInMs =
      dragState?.kind === "mark_in"
        ? Math.max(0, dragState.origStartMs + dragState.deltaMs)
        : effectiveInMs;
    const liveOutMs =
      dragState?.kind === "mark_out"
        ? Math.max(0, dragState.origStartMs + dragState.deltaMs)
        : effectiveOutMs;

    if (liveInMs !== null || liveOutMs !== null) {
      const xIn = liveInMs !== null ? (liveInMs / 1000) * pps - scrollX : 0;
      const xOut =
        liveOutMs !== null
          ? (liveOutMs / 1000) * pps - scrollX
          : (sequence.totalDurationMs / 1000) * pps - scrollX;
      ctx.fillStyle = "rgba(91, 76, 230, 0.35)";
      ctx.fillRect(Math.max(0, xIn), 0, Math.max(2, xOut - xIn), 6);
      // Draggable bracket caps
      ctx.fillStyle = canvasColors.accentHighlight;
      if (liveInMs !== null) ctx.fillRect(xIn - 2, 0, 4, 10);
      if (liveOutMs !== null) ctx.fillRect(xOut - 2, 0, 4, 10);
    }

    // 2. Track lanes
    for (const row of trackLayout.rows) {
      const ts = getTrackState(row.index);
      ctx.fillStyle = row.index % 2 === 0 ? canvasColors.laneAlt : canvasColors.laneOdd;
      ctx.fillRect(0, row.y, viewportW, row.h);
      if (ts.locked) {
        ctx.fillStyle = "rgba(255, 255, 255, 0.02)";
        ctx.fillRect(0, row.y, viewportW, row.h);
      }
      ctx.strokeStyle = canvasColors.laneBorder;
      ctx.beginPath();
      ctx.moveTo(0, row.y + row.h);
      ctx.lineTo(viewportW, row.y + row.h);
      ctx.stroke();
    }

    const voStrips = sequence.strips.filter((s) => s.track === 6);

    // 3. Draw strips + 4-Level LOD waveforms + ducking envelope
    for (const st of sequence.strips) {
      const row = trackLayout.rows[st.track];
      if (!row) continue;
      const ts = getTrackState(st.track);
      if (!ts.visible && st.track <= 4) continue;

      let previewStartMs = st.startMs;
      let previewDurMs = st.durationMs;
      if (dragState && dragState.stripId === st.id) {
        if (dragState.kind === "move" || dragState.kind === "slide") {
          previewStartMs = Math.max(0, st.startMs + dragState.deltaMs);
        } else if (dragState.kind === "trim_left") {
          const d = Math.min(st.durationMs - 100, Math.max(-st.startMs, dragState.deltaMs));
          previewStartMs = st.startMs + d;
          previewDurMs = st.durationMs - d;
        } else if (dragState.kind === "trim_right" || dragState.kind === "rolling") {
          previewDurMs = Math.max(100, st.durationMs + dragState.deltaMs);
        } else if (dragState.kind === "stop_frame") {
          previewDurMs = Math.max(500, Math.min(60000, dragState.origDurMs + dragState.deltaMs));
        }
      } else if (dragState && dragState.kind === "rolling" && dragState.rightStripId === st.id) {
        previewStartMs = Math.max(0, st.startMs + dragState.deltaMs);
        previewDurMs = Math.max(100, st.durationMs - dragState.deltaMs);
      }

      const x = (previewStartMs / 1000) * pps - scrollX;
      const w = Math.max(10, (previewDurMs / 1000) * pps);
      if (x + w < 0 || x > viewportW) continue;
      const padY = row.collapsed ? 2 : 3;
      const y = row.y + padY;
      const h = Math.max(6, row.h - padY * 2);
      const isSel = selectedIds.includes(st.id);

      ctx.fillStyle = st.colorHex || canvasColors.accent;
      ctx.globalAlpha = !ts.audible && (st.track === 5 || st.track === 6) ? 0.35 : isSel ? 0.96 : 0.78;
      ctx.fillRect(x, y, w, h);
      ctx.globalAlpha = 1.0;

      if (isSel) {
        ctx.strokeStyle = canvasColors.accentHighlight;
        ctx.lineWidth = 1.5;
        ctx.strokeRect(x + 0.5, y + 0.5, w - 1, h - 1);
      }

      // Linked ClipGroup subtle top bar indicator
      if (st.groupId) {
        ctx.fillStyle = canvasColors.accentHighlight;
        ctx.fillRect(x, y, w, 2);
      }

      // Trim handle caps when clipWidth > 20px (strict guardrail: Math.min(12, clipWidth / 3))
      if (w > 20 && !row.collapsed && !ts.locked) {
        const handleW = Math.min(12, w / 3);
        ctx.fillStyle = "rgba(255,255,255,0.18)";
        ctx.fillRect(x, y, Math.min(3, handleW), h);
        ctx.fillRect(x + w - Math.min(3, handleW), y, Math.min(3, handleW), h);
      }

      // Phase E3: Translucent shaded Fade-In / Fade-Out curves + drag-able corner handles on Track 0, 5, 6
      if (!row.collapsed && (st.track === 0 || st.track === 5 || st.track === 6)) {
        const isDraggingIn = dragState?.kind === "fade_in" && dragState.stripId === st.id;
        const isDraggingOut = dragState?.kind === "fade_out" && dragState.stripId === st.id;
        const fiMs = isDraggingIn
          ? Math.max(0, Math.min(st.durationMs - (st.fadeOutMs ?? 0), (dragState.origFadeMs ?? 0) + dragState.deltaMs))
          : (st.fadeInMs ?? 0);
        const foMs = isDraggingOut
          ? Math.max(0, Math.min(st.durationMs - (st.fadeInMs ?? 0), (dragState.origFadeMs ?? 0) - dragState.deltaMs))
          : (st.fadeOutMs ?? 0);

        if (fiMs > 0) {
          const fiW = Math.min(w, (fiMs / 1000) * pps);
          ctx.fillStyle = "rgba(15, 16, 18, 0.36)";
          ctx.beginPath();
          ctx.moveTo(x, y);
          ctx.lineTo(x + fiW, y);
          ctx.quadraticCurveTo(x + fiW * 0.35, y + h * 0.2, x, y + h);
          ctx.closePath();
          ctx.fill();
          ctx.strokeStyle = "rgba(255, 255, 255, 0.72)";
          ctx.lineWidth = 1.25;
          ctx.beginPath();
          ctx.moveTo(x, y + h);
          ctx.quadraticCurveTo(x + fiW * 0.35, y + h * 0.2, x + fiW, y);
          ctx.stroke();
        }
        if (foMs > 0) {
          const foW = Math.min(w, (foMs / 1000) * pps);
          const rx = x + w;
          ctx.fillStyle = "rgba(15, 16, 18, 0.36)";
          ctx.beginPath();
          ctx.moveTo(rx, y);
          ctx.lineTo(rx - foW, y);
          ctx.quadraticCurveTo(rx - foW * 0.35, y + h * 0.2, rx, y + h);
          ctx.closePath();
          ctx.fill();
          ctx.strokeStyle = "rgba(255, 255, 255, 0.72)";
          ctx.lineWidth = 1.25;
          ctx.beginPath();
          ctx.moveTo(rx - foW, y);
          ctx.quadraticCurveTo(rx - foW * 0.35, y + h * 0.2, rx, y + h);
          ctx.stroke();
        }
        if (!ts.locked && w > 24) {
          const fiHandleX = x + Math.min(w - 6, (fiMs / 1000) * pps);
          const foHandleX = x + w - Math.min(w - 6, (foMs / 1000) * pps);
          ctx.fillStyle = isDraggingIn ? "#f8b4cb" : "rgba(255,255,255,0.88)";
          ctx.beginPath();
          ctx.arc(fiHandleX + 3, y + 4, 3.5, 0, Math.PI * 2);
          ctx.fill();
          ctx.fillStyle = isDraggingOut ? "#f8b4cb" : "rgba(255,255,255,0.88)";
          ctx.beginPath();
          ctx.arc(foHandleX - 3, y + 4, 3.5, 0, Math.PI * 2);
          ctx.fill();
        }
      }

      // 4-Level LOD Audio Waveform overlay (min/max envelope)
      const peaks = waveforms[st.id];
      if (!row.collapsed && peaks && peaks.length > 0 && (st.track === 0 || st.track === 5 || st.track === 6)) {
        ctx.fillStyle = canvasColors.waveform;
        const binW = w / peaks.length;
        const midY = y + h * 0.5;
        for (let b = 0; b < peaks.length; ++b) {
          const mn = peaks[b][0];
          const mx = peaks[b][1];
          const topY = midY - Math.min(1, Math.max(0, mx)) * (h * 0.45);
          const botY = midY - Math.max(-1, Math.min(0, mn)) * (h * 0.45);
          const barH = Math.max(1, botY - topY);
          ctx.fillRect(x + b * binW, topY, Math.max(1, binW - 0.35), barH);
        }
      }

      // Auto-Ducking attenuation preview on Music (Track 5)
      if (!row.collapsed && st.track === 5 && sequence.audioDucking.enabled && voStrips.length > 0) {
        ctx.fillStyle = canvasColors.duckScrim;
        for (const vo of voStrips) {
          const ovStart = Math.max(st.startMs, vo.startMs);
          const ovEnd = Math.min(st.startMs + st.durationMs, vo.startMs + vo.durationMs);
          if (ovEnd > ovStart) {
            const dx = (ovStart / 1000) * pps - scrollX;
            const dw = ((ovEnd - ovStart) / 1000) * pps;
            ctx.fillRect(dx, y, dw, h * 0.55);
          }
        }
      }

      // Label text
      if (!row.collapsed && w > 28) {
        ctx.fillStyle = "#ffffff";
        ctx.font = "600 10px Segoe UI, sans-serif";
        const suffix = st.speedRamps.length > 0 ? ` [${st.speedRamps[0].speed}x]` : "";
        ctx.save();
        ctx.beginPath();
        ctx.rect(x + 4, y, w - 8, h);
        ctx.clip();
        ctx.fillText(`${st.label}${suffix}`, x + 5, y + h - 5);
        ctx.restore();
      }
    }

    // 4. Overlap / Auto-Crossfade Bowtie Pills
    for (const ov of sequence.overlaps ?? []) {
      const row = trackLayout.rows[ov.trackIndex];
      if (!row || row.collapsed) continue;
      const ox1 = (ov.startMs / 1000) * pps - scrollX;
      const ox2 = (ov.endMs / 1000) * pps - scrollX;
      const ow = Math.max(14, ox2 - ox1);
      const oy = row.y + 3;
      const oh = row.h - 6;

      ctx.fillStyle = "rgba(251, 191, 36, 0.28)";
      ctx.fillRect(ox1, oy, ow, oh);
      ctx.strokeStyle = canvasColors.statusWarn;
      ctx.lineWidth = 1.25;
      ctx.beginPath();
      ctx.moveTo(ox1, oy);
      ctx.lineTo(ox1 + ow, oy + oh);
      ctx.moveTo(ox1 + ow, oy);
      ctx.lineTo(ox1, oy + oh);
      ctx.stroke();

      // Pill badge in center
      if (ow >= 18) {
        const cx = ox1 + ow * 0.5;
        ctx.fillStyle = canvasColors.statusWarn;
        ctx.fillRect(cx - 8, oy + oh * 0.5 - 5, 16, 10);
        ctx.fillStyle = "#0f1012";
        ctx.font = "bold 8px monospace";
        const code =
          ov.transitionType === "dip_to_black"
            ? "DB"
            : ov.transitionType === "equal_power"
              ? "EQ"
              : "XF";
        ctx.fillText(code, cx - 5, oy + oh * 0.5 + 3);
      }
    }

    // 5. Named Markers on Ruler
    for (const mk of sequence.markers ?? []) {
      const mx = (mk.timeMs / 1000) * pps - scrollX;
      if (mx < -12 || mx > viewportW + 12) continue;
      ctx.fillStyle = mk.color || canvasColors.accentHighlight;
      ctx.beginPath();
      ctx.moveTo(mx - 4, 2);
      ctx.lineTo(mx + 4, 2);
      ctx.lineTo(mx + 4, 9);
      ctx.lineTo(mx, 13);
      ctx.lineTo(mx - 4, 9);
      ctx.closePath();
      ctx.fill();
    }

    // 6. Camera Zoom Keyframe diamonds on Ruler
    for (const kf of sequence.cameraKeyframes) {
      const kx = (kf.timeline_ms / 1000) * pps - scrollX;
      if (kx < -10 || kx > viewportW + 10) continue;
      const ky = RULER_H - 9;
      ctx.fillStyle = canvasColors.accentHighlight;
      ctx.strokeStyle = canvasColors.bgCanvas;
      ctx.lineWidth = 1.5;
      ctx.beginPath();
      ctx.moveTo(kx, ky - 6);
      ctx.lineTo(kx + 6, ky);
      ctx.lineTo(kx, ky + 6);
      ctx.lineTo(kx - 6, ky);
      ctx.closePath();
      ctx.fill();
      ctx.stroke();
    }

    // 7. 50% Dimming Curtains outside [mark_in, mark_out]
    if (liveInMs !== null && liveInMs > 0) {
      const xIn = Math.max(0, (liveInMs / 1000) * pps - scrollX);
      if (xIn > 0) {
        ctx.fillStyle = "rgba(0, 0, 0, 0.48)";
        ctx.fillRect(0, RULER_H, Math.min(viewportW, xIn), totalH - RULER_H);
      }
    }
    if (liveOutMs !== null) {
      const xOut = (liveOutMs / 1000) * pps - scrollX;
      if (xOut < viewportW) {
        ctx.fillStyle = "rgba(0, 0, 0, 0.48)";
        ctx.fillRect(Math.max(0, xOut), RULER_H, viewportW - Math.max(0, xOut), totalH - RULER_H);
      }
    }
  }, [
    canvasColors,
    dragState,
    effectiveInMs,
    effectiveOutMs,
    getTrackState,
    pps,
    scrollX,
    selectedIds,
    sequence,
    trackLayout,
    viewportW,
    waveforms,
  ]);

  // Resizable top splitter (150px..440px)
  const handleSplitterDown = (e: React.PointerEvent<HTMLDivElement>) => {
    const startY = e.clientY;
    const startH = heightPx;
    const onMove = (ev: PointerEvent) => {
      const next = Math.max(150, Math.min(440, startH + (startY - ev.clientY)));
      setHeightPx(next);
    };
    const onUp = () => {
      window.removeEventListener("pointermove", onMove);
      window.removeEventListener("pointerup", onUp);
    };
    window.addEventListener("pointermove", onMove);
    window.addEventListener("pointerup", onUp);
  };

  // Detect shared cut seam between two adjacent strips for Rolling Edit
  const findSharedSeamAt = useCallback(
    (trackIdx: number, lx: number): { left: TimelineStripItem; right: TimelineStripItem } | null => {
      const onTrack = sequence.strips
        .filter((s) => s.track === trackIdx)
        .sort((a, b) => a.startMs - b.startMs);
      for (let i = 0; i + 1 < onTrack.length; ++i) {
        const a = onTrack[i];
        const b = onTrack[i + 1];
        const aEnd = a.startMs + a.durationMs;
        if (Math.abs(aEnd - b.startMs) <= 20) {
          const seamX = (aEnd / 1000) * pps - scrollX;
          if (Math.abs(lx - seamX) <= 6) {
            return { left: a, right: b };
          }
        }
      }
      return null;
    },
    [pps, scrollX, sequence.strips]
  );

  // Canvas Hover: dynamic directional cursors (Razor, Rolling, Trim, Slip, Select)
  const handleCanvasPointerMove = (e: React.PointerEvent<HTMLCanvasElement>) => {
    const canvas = baseCanvasRef.current;
    if (!canvas) return;
    const rect = canvas.getBoundingClientRect();
    const lx = e.clientX - rect.left;
    const ly = e.clientY - rect.top;
    const hoverMs = Math.max(0, Math.round(((lx + scrollX) / pps) * 1000));

    if (toolMode === "razor" && ly >= RULER_H) {
      razorHoverMsRef.current = hoverMs;
      paintOverlay();
      if (hoverCursor !== "crosshair") setHoverCursor("crosshair");
      return;
    }
    if (razorHoverMsRef.current !== null) {
      razorHoverMsRef.current = null;
      paintOverlay();
    }

    if (ly < RULER_H) {
      setHoverCursor("pointer");
      return;
    }
    const trackIdx = trackIndexAtY(ly);
    if (trackIdx < 0) {
      setHoverCursor("default");
      return;
    }

    if (findSharedSeamAt(trackIdx, lx)) {
      setHoverCursor("col-resize");
      return;
    }

    const hit = sequence.strips.find(
      (s) => s.track === trackIdx && hoverMs >= s.startMs && hoverMs <= s.startMs + s.durationMs
    );
    if (hit) {
      const sx = (hit.startMs / 1000) * pps - scrollX;
      const sw = Math.max(10, (hit.durationMs / 1000) * pps);
      const handleW = sw > 20 ? Math.min(12, sw / 3) : 0;
      if (handleW > 0 && (lx - sx <= handleW || sx + sw - lx <= handleW)) {
        setHoverCursor("ew-resize");
      } else if (e.altKey) {
        setHoverCursor("ew-resize");
      } else {
        setHoverCursor("grab");
      }
      const nextTitle = `${hit.label} (${(hit.durationMs / 1000).toFixed(1)}s)`;
      if (canvas.title !== nextTitle) canvas.title = nextTitle;
    } else {
      setHoverCursor("default");
      if (canvas.title) canvas.title = "";
    }
  };

  // Start interactive drag (Move / Trim / Ripple / Rolling / Slip / Stop-Frame / In-Out / Marquee)
  const beginDragSession = (initial: ActiveDragState) => {
    if (initial.kind === "marquee") {
      marqueeRectRef.current = {
        x1: initial.anchorX ?? 0,
        y1: initial.anchorY ?? 0,
        x2: initial.currX ?? initial.anchorX ?? 0,
        y2: initial.currY ?? initial.anchorY ?? 0,
      };
      paintOverlay();
    } else {
      setDragState(initial);
    }
    let latest = initial;

    const onMove = (ev: PointerEvent) => {
      const dxPx = ev.clientX - initial.startClientX;
      const rawDeltaMs = Math.round((dxPx / pps) * 1000);

      if (initial.kind === "marquee") {
        const rect = baseCanvasRef.current?.getBoundingClientRect();
        const cx = rect ? ev.clientX - rect.left : initial.anchorX ?? 0;
        const cy = rect ? ev.clientY - rect.top : initial.anchorY ?? 0;
        latest = {
          ...latest,
          currX: cx,
          currY: cy,
          clientX: ev.clientX,
          clientY: ev.clientY,
        };
        marqueeRectRef.current = {
          x1: initial.anchorX ?? 0,
          y1: initial.anchorY ?? 0,
          x2: cx,
          y2: cy,
        };
        paintOverlay();
        return;
      }

      if (initial.kind === "stop_frame") {
        const d = Math.round(rawDeltaMs / 100) * 100;
        latest = {
          ...latest,
          deltaMs: d,
          clientX: ev.clientX,
          clientY: ev.clientY,
        };
        setDragState(latest);
        return;
      }

      const excluded = new Set<string>(initial.stripId ? [initial.stripId] : []);
      const movingEdges: number[] =
        initial.kind === "trim_left" || initial.kind === "mark_in" || initial.kind === "mark_out"
          ? [initial.origStartMs]
          : initial.kind === "trim_right" || initial.kind === "rolling"
            ? [initial.origStartMs + initial.origDurMs]
            : [initial.origStartMs, initial.origStartMs + initial.origDurMs];

      const snap =
        initial.kind === "slip" || initial.kind === "fade_in" || initial.kind === "fade_out"
          ? { snappedDeltaMs: rawDeltaMs, snapped: false, guideMs: null }
          : computeLocalSnap(movingEdges, rawDeltaMs, excluded, latest.guideMs);

      snapGuideMsRef.current = snap.snapped ? snap.guideMs : null;
      paintOverlay();

      latest = {
        ...latest,
        deltaMs: snap.snappedDeltaMs,
        snapped: snap.snapped,
        guideMs: snap.guideMs,
        clientX: ev.clientX,
        clientY: ev.clientY,
        shiftKey: ev.shiftKey,
        altKey: ev.altKey,
      };
      setDragState(latest);
    };

    const onUp = () => {
      window.removeEventListener("pointermove", onMove);
      window.removeEventListener("pointerup", onUp);
      snapGuideMsRef.current = null;
      marqueeRectRef.current = null;
      paintOverlay();
      if (initial.kind !== "marquee") {
        setDragState(null);
      }

      if (latest.kind === "marquee") {
        if (
          latest.anchorX !== undefined &&
          latest.currX !== undefined &&
          latest.anchorY !== undefined &&
          latest.currY !== undefined
        ) {
          const x1 = Math.min(latest.anchorX, latest.currX);
          const x2 = Math.max(latest.anchorX, latest.currX);
          const y1 = Math.min(latest.anchorY, latest.currY);
          const y2 = Math.max(latest.anchorY, latest.currY);
          const ms1 = ((x1 + scrollX) / pps) * 1000;
          const ms2 = ((x2 + scrollX) / pps) * 1000;
          const hits: string[] = [];
          for (const st of sequence.strips) {
            if (getTrackState(st.track).locked) continue;
            const row = trackLayout.rows[st.track];
            if (!row) continue;
            const yOverlap = row.y < y2 && y1 < row.y + row.h;
            const xOverlap = st.startMs < ms2 && ms1 < st.startMs + st.durationMs;
            if (xOverlap && yOverlap) hits.push(st.id);
          }
          setSelectedIds(hits);
        }
        return;
      }

      if (latest.deltaMs === 0) return;

      if (latest.kind === "mark_in") {
        updateInOut(Math.max(0, latest.origStartMs + latest.deltaMs), effectiveOutMs);
        return;
      }
      if (latest.kind === "mark_out") {
        updateInOut(effectiveInMs, Math.max(0, latest.origStartMs + latest.deltaMs));
        return;
      }
      if (latest.kind === "fade_in" && latest.stripId) {
        const maxFi = Math.max(0, latest.origDurMs - (latest.otherFadeMs ?? 0));
        const nextFi = Math.max(0, Math.min(maxFi, Math.round((latest.origFadeMs ?? 0) + latest.deltaMs)));
        void rpcBridge
          .invoke<{ sequence?: TimelineSequencePayload }>("timeline.setAudioFade", {
            stripId: latest.stripId,
            fadeInMs: nextFi,
          })
          .then((r) => r.sequence && onSequenceChange(r.sequence))
          .catch(() => {});
        return;
      }
      if (latest.kind === "fade_out" && latest.stripId) {
        const maxFo = Math.max(0, latest.origDurMs - (latest.otherFadeMs ?? 0));
        const nextFo = Math.max(0, Math.min(maxFo, Math.round((latest.origFadeMs ?? 0) - latest.deltaMs)));
        void rpcBridge
          .invoke<{ sequence?: TimelineSequencePayload }>("timeline.setAudioFade", {
            stripId: latest.stripId,
            fadeOutMs: nextFo,
          })
          .then((r) => r.sequence && onSequenceChange(r.sequence))
          .catch(() => {});
        return;
      }
      if (latest.kind === "stop_frame" && latest.stripId) {
        const nextDur = Math.max(500, Math.min(60000, latest.origDurMs + latest.deltaMs));
        setStopFrameDurMs(nextDur);
        void rpcBridge
          .invoke<{ sequence?: TimelineSequencePayload }>("timeline.updateStopFrame", {
            id: latest.stripId,
            durationMs: nextDur,
          })
          .then((r) => r.sequence && onSequenceChange(r.sequence))
          .catch(() => {});
        return;
      }
      if (latest.kind === "rolling" && latest.stripId && latest.rightStripId) {
        void rpcBridge
          .invoke<{ sequence?: TimelineSequencePayload }>("timeline.rollingEdit", {
            leftStripId: latest.stripId,
            rightStripId: latest.rightStripId,
            deltaMs: latest.deltaMs,
          })
          .then((r) => r.sequence && onSequenceChange(r.sequence))
          .catch(() => {});
        return;
      }
      if (latest.kind === "slip" && latest.stripId) {
        void rpcBridge
          .invoke<{ sequence?: TimelineSequencePayload }>("timeline.slipEdit", {
            stripId: latest.stripId,
            deltaMs: latest.deltaMs,
          })
          .then((r) => r.sequence && onSequenceChange(r.sequence))
          .catch(() => {});
        return;
      }
      if (latest.kind === "slide" && latest.stripId) {
        void rpcBridge
          .invoke<{ sequence?: TimelineSequencePayload }>("timeline.slideEdit", {
            stripId: latest.stripId,
            deltaMs: latest.deltaMs,
          })
          .then((r) => r.sequence && onSequenceChange(r.sequence))
          .catch(() => {});
        return;
      }
      if (latest.kind === "move" && latest.stripId) {
        void rpcBridge
          .invoke<{ sequence?: TimelineSequencePayload }>("timeline.moveItem", {
            track: latest.track,
            id: latest.stripId,
            newStartMs: Math.max(0, latest.origStartMs + latest.deltaMs),
            bypassGroup: latest.altKey,
          })
          .then((r) => r.sequence && onSequenceChange(r.sequence))
          .catch(() => {});
        return;
      }
      if ((latest.kind === "trim_left" || latest.kind === "trim_right") && latest.stripId) {
        const edge = latest.kind === "trim_left" ? "left" : "right";
        const newMs =
          latest.kind === "trim_left"
            ? Math.max(0, latest.origStartMs + latest.deltaMs)
            : Math.max(0, latest.origStartMs + latest.origDurMs + latest.deltaMs);
        void rpcBridge
          .invoke<{ sequence?: TimelineSequencePayload }>("timeline.trimItem", {
            track: latest.track,
            id: latest.stripId,
            edge,
            newMs,
            ripple: latest.shiftKey,
            bypassGroup: latest.altKey,
          })
          .then((r) => r.sequence && onSequenceChange(r.sequence))
          .catch(() => {});
      }
    };

    window.addEventListener("pointermove", onMove);
    window.addEventListener("pointerup", onUp);
  };

  const handleCanvasPointerDown = (e: React.PointerEvent<HTMLCanvasElement>) => {
    if (e.button !== 0) return;
    setContextMenu(null);
    onDomainActive();
    const rect = e.currentTarget.getBoundingClientRect();
    const lx = e.clientX - rect.left;
    const ly = e.clientY - rect.top;
    const clickMs = Math.max(0, Math.round(((lx + scrollX) / pps) * 1000));

    // Ruler click: In/Out handles, Camera Zoom Keyframe diamond, or seek playhead
    if (ly < RULER_H) {
      if (effectiveInMs !== null && Math.abs((effectiveInMs / 1000) * pps - scrollX - lx) <= 7) {
        beginDragSession({
          kind: "mark_in",
          track: 0,
          startClientX: e.clientX,
          startClientY: e.clientY,
          origStartMs: effectiveInMs,
          origDurMs: 0,
          deltaMs: 0,
          snapped: false,
          guideMs: null,
          clientX: e.clientX,
          clientY: e.clientY,
          shiftKey: e.shiftKey,
          altKey: e.altKey,
        });
        return;
      }
      if (effectiveOutMs !== null && Math.abs((effectiveOutMs / 1000) * pps - scrollX - lx) <= 7) {
        beginDragSession({
          kind: "mark_out",
          track: 0,
          startClientX: e.clientX,
          startClientY: e.clientY,
          origStartMs: effectiveOutMs,
          origDurMs: 0,
          deltaMs: 0,
          snapped: false,
          guideMs: null,
          clientX: e.clientX,
          clientY: e.clientY,
          shiftKey: e.shiftKey,
          altKey: e.altKey,
        });
        return;
      }
      const kfIdx = sequence.cameraKeyframes.findIndex((kf) => {
        const kx = (kf.timeline_ms / 1000) * pps - scrollX;
        return Math.abs(kx - lx) <= 8;
      });
      if (kfIdx >= 0) {
        setKfEditorIndex(kfIdx);
        return;
      }
      // Coalesced imperative ruler scrub (0 React re-renders, 0 base-layer repaints!)
      rulerScrubbingRef.current = true;
      playheadMsRef.current = clickMs;
      scrubPillMsRef.current = clickMs;
      paintOverlay();
      void rpcBridge.invoke("playback.scrubStart").catch(() => {});
      coalescedScrub.call(clickMs, true);

      const onScrubMove = (ev: PointerEvent) => {
        const r = baseCanvasRef.current?.getBoundingClientRect();
        if (!r) return;
        const x = ev.clientX - r.left;
        const ms = Math.max(0, Math.round(((x + scrollX) / pps) * 1000));
        playheadMsRef.current = ms;
        scrubPillMsRef.current = ms;
        paintOverlay();
        coalescedScrub.call(ms, true);
      };
      const onScrubUp = (ev: PointerEvent) => {
        window.removeEventListener("pointermove", onScrubMove);
        window.removeEventListener("pointerup", onScrubUp);
        const r = baseCanvasRef.current?.getBoundingClientRect();
        const ms = r
          ? Math.max(0, Math.round(((ev.clientX - r.left + scrollX) / pps) * 1000))
          : playheadMsRef.current;
        rulerScrubbingRef.current = false;
        playheadMsRef.current = ms;
        scrubPillMsRef.current = null;
        paintOverlay();
        void coalescedScrub.flush(ms, false).then(() => {
          void rpcBridge.invoke("playback.scrubEnd").catch(() => {});
        });
      };
      window.addEventListener("pointermove", onScrubMove);
      window.addEventListener("pointerup", onScrubUp);
      return;
    }

    const trackIdx = trackIndexAtY(ly);
    if (trackIdx < 0) return;
    setSelectedTrack(trackIdx);

    // 1. Check Overlap / Auto-Crossfade pill click first
    const hitOverlap = (sequence.overlaps ?? []).find((ov) => {
      if (ov.trackIndex !== trackIdx) return false;
      return clickMs >= ov.startMs && clickMs <= ov.endMs;
    });
    if (hitOverlap && toolMode === "select") {
      setOverlapPopover(hitOverlap);
      onSelectOverlapId?.(hitOverlap.id);
      return;
    }

    // 2. Check Shared Cut Seam (Rolling Edit)
    if (toolMode === "select") {
      const seam = findSharedSeamAt(trackIdx, lx);
      if (seam) {
        if (getTrackState(trackIdx).locked) {
          triggerLockedTrackFeedback(trackIdx);
          return;
        }
        beginDragSession({
          kind: "rolling",
          stripId: seam.left.id,
          rightStripId: seam.right.id,
          track: trackIdx,
          startClientX: e.clientX,
          startClientY: e.clientY,
          origStartMs: seam.left.startMs,
          origDurMs: seam.left.durationMs,
          deltaMs: 0,
          snapped: false,
          guideMs: null,
          clientX: e.clientX,
          clientY: e.clientY,
          shiftKey: e.shiftKey,
          altKey: e.altKey,
        });
        return;
      }
    }

    // 3. Hit test strips
    const hit = sequence.strips.find(
      (s) => s.track === trackIdx && clickMs >= s.startMs && clickMs <= s.startMs + s.durationMs
    );

    if (hit) {
      if (getTrackState(trackIdx).locked) {
        triggerLockedTrackFeedback(trackIdx);
        return;
      }

      // Razor Tool (C): split clicked strip + ClipGroup peers at clickMs
      if (toolMode === "razor") {
        void rpcBridge
          .invoke<{ sequence?: TimelineSequencePayload }>("timeline.razorCut", {
            stripId: hit.id,
            timeMs: clickMs,
          })
          .then((r) => {
            if (r.sequence) onSequenceChange(r.sequence);
          })
          .catch((err) => {
            onPushToast(
              err instanceof Error ? err.message : t("timeline_e2.razor_blocked"),
              "warning"
            );
          });
        return;
      }

      // Multi-select with Shift/Ctrl, else single select
      if (e.shiftKey || e.ctrlKey) {
        setSelectedIds((prev) =>
          prev.includes(hit.id) ? prev.filter((id) => id !== hit.id) : [...prev, hit.id]
        );
      } else {
        setSelectedIds([hit.id]);
      }

      if (hit.track === 1) {
        setStopFrameDurMs(Math.max(500, Math.min(60000, hit.durationMs)));
      }
      if (hit.track === 3) {
        onSelectTelestrationId(hit.id);
      } else {
        onSelectStripId?.(hit.id);
      }

      const sx = (hit.startMs / 1000) * pps - scrollX;
      const sw = Math.max(10, (hit.durationMs / 1000) * pps);

      // Phase E3: Top-left Fade-In and Top-right Fade-Out corner handles on Track 0, 5, 6
      const rowInfo = trackLayout.rows[hit.track];
      if (rowInfo && !rowInfo.collapsed && (hit.track === 0 || hit.track === 5 || hit.track === 6) && sw > 24) {
        const relY = ly - (rowInfo.y + 3);
        if (relY >= -2 && relY <= 12) {
          const fiX = sx + Math.min(sw - 6, ((hit.fadeInMs ?? 0) / 1000) * pps) + 3;
          const foX = sx + sw - Math.min(sw - 6, ((hit.fadeOutMs ?? 0) / 1000) * pps) - 3;
          if (Math.abs(lx - fiX) <= 8) {
            beginDragSession({
              kind: "fade_in",
              stripId: hit.id,
              track: hit.track,
              startClientX: e.clientX,
              startClientY: e.clientY,
              origStartMs: hit.startMs,
              origDurMs: hit.durationMs,
              origFadeMs: hit.fadeInMs ?? 0,
              otherFadeMs: hit.fadeOutMs ?? 0,
              deltaMs: 0,
              snapped: false,
              guideMs: null,
              clientX: e.clientX,
              clientY: e.clientY,
              shiftKey: e.shiftKey,
              altKey: e.altKey,
            });
            return;
          }
          if (Math.abs(lx - foX) <= 8) {
            beginDragSession({
              kind: "fade_out",
              stripId: hit.id,
              track: hit.track,
              startClientX: e.clientX,
              startClientY: e.clientY,
              origStartMs: hit.startMs,
              origDurMs: hit.durationMs,
              origFadeMs: hit.fadeOutMs ?? 0,
              otherFadeMs: hit.fadeInMs ?? 0,
              deltaMs: 0,
              snapped: false,
              guideMs: null,
              clientX: e.clientX,
              clientY: e.clientY,
              shiftKey: e.shiftKey,
              altKey: e.altKey,
            });
            return;
          }
        }
      }

      // Stop-Frame right edge resize
      if (hit.track === 1 && Math.abs(lx - (sx + sw)) <= 8) {
        beginDragSession({
          kind: "stop_frame",
          stripId: hit.id,
          track: 1,
          startClientX: e.clientX,
          startClientY: e.clientY,
          origStartMs: hit.startMs,
          origDurMs: hit.durationMs,
          deltaMs: 0,
          snapped: false,
          guideMs: null,
          clientX: e.clientX,
          clientY: e.clientY,
          shiftKey: e.shiftKey,
          altKey: e.altKey,
        });
        return;
      }

      // Trim handle width strictly parenthesized: Math.min(12, sw / 3), disabled when sw <= 20
      const handleW = sw > 20 ? Math.min(12, sw / 3) : 0;
      if (handleW > 0 && lx - sx <= handleW) {
        beginDragSession({
          kind: "trim_left",
          stripId: hit.id,
          track: hit.track,
          startClientX: e.clientX,
          startClientY: e.clientY,
          origStartMs: hit.startMs,
          origDurMs: hit.durationMs,
          deltaMs: 0,
          snapped: false,
          guideMs: null,
          clientX: e.clientX,
          clientY: e.clientY,
          shiftKey: e.shiftKey,
          altKey: e.altKey,
        });
        return;
      }
      if (handleW > 0 && sx + sw - lx <= handleW) {
        beginDragSession({
          kind: "trim_right",
          stripId: hit.id,
          track: hit.track,
          startClientX: e.clientX,
          startClientY: e.clientY,
          origStartMs: hit.startMs,
          origDurMs: hit.durationMs,
          deltaMs: 0,
          snapped: false,
          guideMs: null,
          clientX: e.clientX,
          clientY: e.clientY,
          shiftKey: e.shiftKey,
          altKey: e.altKey,
        });
        return;
      }

      // Body Drag: Alt+Drag = Slip Edit, Shift+Alt+Drag = Slide Edit, plain Drag = Move
      const kind: DragOpKind =
        e.altKey && e.shiftKey ? "slide" : e.altKey ? "slip" : "move";
      beginDragSession({
        kind,
        stripId: hit.id,
        track: hit.track,
        startClientX: e.clientX,
        startClientY: e.clientY,
        origStartMs: hit.startMs,
        origDurMs: hit.durationMs,
        deltaMs: 0,
        snapped: false,
        guideMs: null,
        clientX: e.clientX,
        clientY: e.clientY,
        shiftKey: e.shiftKey,
        altKey: e.altKey,
      });
      return;
    }

    // Empty timeline space -> Marquee Rubber-Band Selection
    setSelectedIds([]);
    beginDragSession({
      kind: "marquee",
      track: trackIdx,
      startClientX: e.clientX,
      startClientY: e.clientY,
      origStartMs: clickMs,
      origDurMs: 0,
      deltaMs: 0,
      snapped: false,
      guideMs: null,
      clientX: e.clientX,
      clientY: e.clientY,
      shiftKey: e.shiftKey,
      altKey: e.altKey,
      anchorX: lx,
      anchorY: ly,
      currX: lx,
      currY: ly,
    });
  };

  // Dedicated Right-Click Context Menus (Clip, Overlap, Ruler) clamped strictly inside timeline rect!
  const openClampedContextMenu = (
    clientX: number,
    clientY: number,
    state: Omit<ContextMenuState, "x" | "y">
  ) => {
    const hostRect = sectionRef.current?.getBoundingClientRect();
    if (!hostRect) return;
    const menuW = 168;
    const menuH = 148;
    const relX = Math.max(4, Math.min(hostRect.width - menuW - 4, clientX - hostRect.left));
    const relY = Math.max(32, Math.min(hostRect.height - menuH - 4, clientY - hostRect.top));
    setContextMenu({ ...state, x: relX, y: relY });
  };

  const handleCanvasContextMenu = (e: React.MouseEvent<HTMLCanvasElement>) => {
    e.preventDefault();
    onDomainActive();
    const rect = e.currentTarget.getBoundingClientRect();
    const lx = e.clientX - rect.left;
    const ly = e.clientY - rect.top;
    const clickMs = Math.max(0, Math.round(((lx + scrollX) / pps) * 1000));

    if (ly < RULER_H) {
      openClampedContextMenu(e.clientX, e.clientY, { kind: "ruler", timeMs: clickMs });
      return;
    }

    const trackIdx = trackIndexAtY(ly);
    const hitOv = (sequence.overlaps ?? []).find(
      (ov) => ov.trackIndex === trackIdx && clickMs >= ov.startMs && clickMs <= ov.endMs
    );
    if (hitOv) {
      openClampedContextMenu(e.clientX, e.clientY, { kind: "overlap", overlap: hitOv });
      return;
    }

    const hitStrip = sequence.strips.find(
      (s) => s.track === trackIdx && clickMs >= s.startMs && clickMs <= s.startMs + s.durationMs
    );
    if (hitStrip) {
      if (!selectedIds.includes(hitStrip.id)) setSelectedIds([hitStrip.id]);
      openClampedContextMenu(e.clientX, e.clientY, {
        kind: "clip",
        strip: hitStrip,
        timeMs: clickMs,
      });
    }
  };

  // Cursor-anchored Ctrl+Wheel zoom + regular horizontal scroll
  const handleWheel = (e: React.WheelEvent<HTMLDivElement>) => {
    if (e.ctrlKey) {
      e.preventDefault();
      const rect = trackViewportRef.current?.getBoundingClientRect();
      const cursorX = rect ? e.clientX - rect.left : viewportW * 0.5;
      const anchorTimeSec = (cursorX + scrollX) / pps;
      const nextZoom = Math.max(0, Math.min(1, zoomNorm + (e.deltaY < 0 ? 0.08 : -0.08)));
      const nextPps = minPps * Math.pow(maxPps / minPps, nextZoom);
      const nextScroll = Math.max(
        0,
        Math.min(Math.max(0, totalSec * nextPps + 40 - viewportW), anchorTimeSec * nextPps - cursorX)
      );
      setZoomNorm(nextZoom);
      setScrollX(nextScroll);
    } else {
      setScrollX((sx) => Math.max(0, Math.min(maxScrollX, sx + (e.deltaX || e.deltaY))));
    }
  };

  // HTML5 Drag-and-Drop from Media Bin onto Timeline tracks
  const handleDragOver = (e: React.DragEvent<HTMLDivElement>) => {
    const hasMedia = e.dataTransfer.types.includes(MEDIA_BIN_DRAG_MIME);
    const hasFx = e.dataTransfer.types.includes("application/x-replaylark-fx");
    const hasTrans = e.dataTransfer.types.includes("application/x-replaylark-transition");
    if (!hasMedia && !hasFx && !hasTrans) return;
    e.preventDefault();
    e.dataTransfer.dropEffect = "copy";
    const rect = baseCanvasRef.current?.getBoundingClientRect();
    if (!rect) return;
    const lx = e.clientX - rect.left;
    const timeMs = Math.max(0, Math.round(((lx + scrollX) / pps) * 1000));
    dropPreviewMsRef.current = timeMs;
    paintOverlay();
  };

  const handleDrop = (e: React.DragEvent<HTMLDivElement>) => {
    const fxId = e.dataTransfer.getData("application/x-replaylark-fx");
    const transType = e.dataTransfer.getData("application/x-replaylark-transition");
    const raw = e.dataTransfer.getData(MEDIA_BIN_DRAG_MIME);
    dropPreviewMsRef.current = null;
    paintOverlay();

    const rect = baseCanvasRef.current?.getBoundingClientRect();
    const lx = rect ? e.clientX - rect.left : 0;
    const ly = rect ? e.clientY - rect.top : RULER_H;
    const targetTrack = Math.max(0, trackIndexAtY(ly));
    const dropMs = Math.max(0, Math.round(((lx + scrollX) / pps) * 1000));

    if (fxId) {
      e.preventDefault();
      const targetStrip = sequence.strips.find(
        (s) =>
          s.track === targetTrack &&
          dropMs >= s.startMs &&
          dropMs <= s.startMs + s.durationMs
      ) ?? sequence.strips.find((s) => dropMs >= s.startMs && dropMs <= s.startMs + s.durationMs);
      if (targetStrip) {
        onDomainActive();
        void rpcBridge
          .invoke<{ sequence?: TimelineSequencePayload }>("effects.addToStrip", {
            stripId: targetStrip.id,
            effectId: fxId,
          })
          .then((res) => {
            if (res.sequence) onSequenceChange(res.sequence);
            onSelectStripId?.(targetStrip.id);
          })
          .catch(() => {});
      }
      return;
    }

    if (transType) {
      e.preventDefault();
      const targetOv = (sequence.overlaps ?? []).find(
        (ov) =>
          ov.trackIndex === targetTrack &&
          dropMs >= ov.startMs - 500 &&
          dropMs <= ov.endMs + 500
      ) ?? (sequence.overlaps ?? [])[0];
      if (targetOv) {
        onDomainActive();
        void rpcBridge
          .invoke<{ sequence?: TimelineSequencePayload }>("transition.setType", {
            overlapId: targetOv.id,
            type: transType,
          })
          .then((res) => {
            if (res.sequence) onSequenceChange(res.sequence);
            onSelectOverlapId?.(targetOv.id);
          })
          .catch(() => {});
      }
      return;
    }

    if (!raw) return;
    e.preventDefault();
    try {
      const payload = JSON.parse(raw) as {
        assetId: string;
        filename: string;
        mediaType: string;
        durationMs: number;
      };
      const mediaTrack =
        payload.mediaType === "audio" ? 5 : targetTrack;
      if (getTrackState(mediaTrack).locked) {
        triggerLockedTrackFeedback(mediaTrack);
        return;
      }
      onDomainActive();
      void rpcBridge
        .invoke<{ sequence?: TimelineSequencePayload }>("timeline.insertMediaAsset", {
          assetId: payload.assetId,
          trackIndex: mediaTrack,
          startMs: dropMs,
          durationMs: payload.durationMs,
          label: payload.filename,
        })
        .then((res) => {
          if (res.sequence) onSequenceChange(res.sequence);
        })
        .catch(() => {});
    } catch {
      // Ignore malformed drop
    }
  };

  // Dual-Thumb Horizontal Zoom Scrollbar geometry & pointer handlers
  const visibleFraction = Math.min(1, viewportW / Math.max(1, contentWidthPx));
  const thumbLeftPct = (scrollX / Math.max(1, contentWidthPx)) * 100;
  const thumbWidthPct = Math.max(8, visibleFraction * 100);

  const handleScrollbarPanDown = (e: React.PointerEvent<HTMLDivElement>) => {
    e.stopPropagation();
    const startX = e.clientX;
    const initScroll = scrollX;
    const barW = e.currentTarget.parentElement?.clientWidth || 300;
    const onMove = (ev: PointerEvent) => {
      const dx = ev.clientX - startX;
      const deltaScroll = (dx / barW) * contentWidthPx;
      setScrollX(Math.max(0, Math.min(maxScrollX, initScroll + deltaScroll)));
    };
    const onUp = () => {
      window.removeEventListener("pointermove", onMove);
      window.removeEventListener("pointerup", onUp);
    };
    window.addEventListener("pointermove", onMove);
    window.addEventListener("pointerup", onUp);
  };

  const handleScrollbarZoomCapDown = (
    side: "left" | "right",
    e: React.PointerEvent<HTMLDivElement>
  ) => {
    e.stopPropagation();
    const startX = e.clientX;
    const initZoom = zoomNorm;
    const onMove = (ev: PointerEvent) => {
      const dx = ev.clientX - startX;
      const dir = side === "right" ? -dx : dx;
      setZoomNorm(Math.max(0, Math.min(1, initZoom + dir / 220)));
    };
    const onUp = () => {
      window.removeEventListener("pointermove", onMove);
      window.removeEventListener("pointerup", onUp);
    };
    window.addEventListener("pointermove", onMove);
    window.addEventListener("pointerup", onUp);
  };

  const primarySelectedStrip = useMemo(
    () =>
      selectedIds.length > 0
        ? sequence.strips.find((s) => s.id === selectedIds[0]) ?? null
        : null,
    [selectedIds, sequence.strips]
  );

  const selectedVideoStrip =
    primarySelectedStrip?.track === 0 ? primarySelectedStrip : null;
  const selectedStopFrameStrip =
    primarySelectedStrip?.track === 1 ? primarySelectedStrip : null;

  const commitStopFrameDurationSec = useCallback(
    (secVal: number) => {
      if (!Number.isFinite(secVal)) return;
      const clampedMs = Math.max(500, Math.min(60000, Math.round(secVal * 1000)));
      setStopFrameDurMs(clampedMs);
      if (selectedStopFrameStrip) {
        void rpcBridge
          .invoke<{ sequence?: TimelineSequencePayload }>("timeline.updateStopFrame", {
            id: selectedStopFrameStrip.id,
            durationMs: clampedMs,
          })
          .then((r) => r.sequence && onSequenceChange(r.sequence))
          .catch(() => {});
      }
    },
    [onSequenceChange, selectedStopFrameStrip]
  );

  const handleAddZoomKeyframe = useCallback(async () => {
    const nextKfs: CameraKeyframeItem[] = [
      ...sequence.cameraKeyframes,
      {
        timeline_ms: playheadMsRef.current,
        zoom: 1.8,
        center_x: 0.5,
        center_y: 0.5,
        easing: "ease_in_out_cubic",
      },
    ];
    const res = await rpcBridge.invoke<{ sequence?: TimelineSequencePayload }>(
      "timeline.setCameraKeyframes",
      { keyframes: nextKfs }
    );
    if (res.sequence) onSequenceChange(res.sequence);
  }, [onSequenceChange, playheadMsRef, sequence.cameraKeyframes]);

  const handleToggleVoiceOver = async () => {
    try {
      if (sequence.voiceOverRecording) {
        const res = await rpcBridge.invoke<{ sequence?: TimelineSequencePayload }>(
          "timeline.stopVoiceOver"
        );
        if (res.sequence) onSequenceChange(res.sequence);
        onPushToast(t("timeline_v2.vo_saved_toast"), "success");
      } else {
        await rpcBridge.invoke("timeline.startVoiceOver");
        onSequenceChange({ ...sequence, voiceOverRecording: true });
      }
    } catch (err) {
      onPushToast(err instanceof Error ? err.message : "Voice-Over failed", "error");
    }
  };

  return (
    <section
      ref={sectionRef}
      style={{ height: `${heightPx}px` }}
      className="rl-surface relative flex shrink-0 flex-col border-t text-xs"
      onPointerDown={onDomainActive}
    >
      {/* 6px Smooth Horizontal Resizable Top Splitter */}
      <div
        onPointerDown={handleSplitterDown}
        className="h-1.5 w-full shrink-0 cursor-ns-resize transition-colors hover:bg-(--rl-accent)"
        style={{ backgroundColor: "var(--rl-border-subtle)" }}
        title={t("timeline_v2.resize_timeline")}
      />

      {/* Action Toolbar: Strict Single-Row */}
      <div
        className="flex shrink-0 flex-nowrap items-center justify-between gap-1.5 overflow-x-auto border-b px-2.5 py-1"
        style={{ borderColor: "var(--rl-border-subtle)" }}
      >
        {/* Group 1: Select (V) / Razor (C) + Undo / Redo */}
        <div className="flex shrink-0 items-center gap-1">
          <button
            type="button"
            className={`rl-btn px-2 py-0.5 text-[11px] ${toolMode === "select" ? "rl-btn-primary" : ""}`}
            title={t("timeline_e2.tool_select_tip")}
            onClick={() => setToolMode("select")}
          >
            {t("timeline_e2.tool_select")} (V)
          </button>
          <button
            type="button"
            className={`rl-btn px-2 py-0.5 text-[11px] ${toolMode === "razor" ? "rl-btn-primary" : ""}`}
            title={t("timeline_e2.tool_razor_tip")}
            onClick={() => setToolMode("razor")}
          >
            {t("timeline_e2.tool_razor")} (C)
          </button>
          <span className="mx-0.5 h-3.5 w-px opacity-25" style={{ backgroundColor: "var(--rl-text-primary)" }} />
          <button
            type="button"
            disabled={!sequence.canUndo}
            className="rl-btn px-2 py-0.5 text-[11px] disabled:opacity-40"
            onClick={() => {
              onDomainActive();
              void rpcBridge
                .invoke<{ sequence?: TimelineSequencePayload }>("timeline.undo")
                .then((r) => r.sequence && onSequenceChange(r.sequence));
            }}
          >
            {t("menus.edit_undo")}
          </button>
          <button
            type="button"
            disabled={!sequence.canRedo}
            className="rl-btn px-2 py-0.5 text-[11px] disabled:opacity-40"
            onClick={() => {
              onDomainActive();
              void rpcBridge
                .invoke<{ sequence?: TimelineSequencePayload }>("timeline.redo")
                .then((r) => r.sequence && onSequenceChange(r.sequence));
            }}
          >
            {t("menus.edit_redo")}
          </button>
        </div>

        {/* Group 2: Split (S) | Stop-Frame (H) | Duration | Selected Actions */}
        <div className="flex shrink-0 items-center gap-1">
          <button
            type="button"
            className="rl-btn px-2 py-0.5 text-[11px]"
            onClick={() => {
              onDomainActive();
              void rpcBridge
                .invoke<{ sequence?: TimelineSequencePayload }>("timeline.splitAtPlayhead", {
                  timeMs: playheadMsRef.current,
                })
                .then((r) => r.sequence && onSequenceChange(r.sequence))
                .catch(() => {});
            }}
          >
            {t("timeline_v2.split")} (S)
          </button>

          <button
            type="button"
            className="rl-btn px-2 py-0.5 text-[11px]"
            title={`${t("timeline_v2.stop_frame")} (H)`}
            onClick={() => {
              onDomainActive();
              void rpcBridge
                .invoke<{ sequence?: TimelineSequencePayload }>("timeline.addStopFrame", {
                  timeMs: playheadMsRef.current,
                  durationMs: stopFrameDurMs,
                })
                .then((r) => r.sequence && onSequenceChange(r.sequence))
                .catch(() => {});
            }}
          >
            {t("timeline_v2.stop_frame")} ({(stopFrameDurMs / 1000).toFixed(1)}s)
          </button>

          <label
            className="flex shrink-0 items-center rounded border px-1.5 py-0.5 text-[11px]"
            style={{
              backgroundColor: "var(--rl-bg-elevated)",
              borderColor: selectedStopFrameStrip
                ? "var(--rl-accent)"
                : "var(--rl-border-subtle)",
            }}
            title={t("timeline_v2.stop_frame_dur_tip")}
          >
            <input
              type="number"
              min={0.5}
              max={60}
              step={0.5}
              value={Number((stopFrameDurMs / 1000).toFixed(2))}
              onChange={(e) => {
                const v = parseFloat(e.target.value);
                if (Number.isFinite(v)) {
                  onDomainActive();
                  commitStopFrameDurationSec(v);
                }
              }}
              onFocus={() => {
                setAddMenuOpen(false);
                setStopFramePresetOpen(true);
              }}
              className="w-10 bg-transparent text-right font-mono text-[11px] outline-none"
              aria-label={t("timeline_v2.stop_frame_dur_tip")}
            />
            <span className="ml-0.5 font-mono text-[10px] opacity-70">s</span>
          </label>

          {/* Imperative 60Hz Stop-Frame HOLD countdown badge */}
          <span
            ref={holdBadgeRef}
            data-active="false"
            style={{
              display: "none",
              backgroundColor: "var(--rl-accent)",
              color: "#ffffff",
            }}
            className="shrink-0 items-center gap-1 rounded-full px-2 py-0.5 font-mono text-[10px] font-semibold tabular-nums"
          />

          {selectedVideoStrip && (
            <button
              type="button"
              className="rl-btn px-2 py-0.5 text-[11px]"
              onClick={() => {
                setRampEditorStrip(selectedVideoStrip);
                setRampSpeed(selectedVideoStrip.speedRamps[0]?.speed ?? 0.5);
              }}
            >
              {t("timeline_v2.speed_ramps")}
            </button>
          )}

          {selectedIds.length >= 2 && (
            <button
              type="button"
              className="rl-btn px-2 py-0.5 text-[11px]"
              onClick={() => {
                onDomainActive();
                void rpcBridge
                  .invoke<{ sequence?: TimelineSequencePayload }>("timeline.linkClips", {
                    stripIds: selectedIds,
                  })
                  .then((r) => r.sequence && onSequenceChange(r.sequence))
                  .catch(() => {});
              }}
            >
              {t("timeline_e2.link_av")}
            </button>
          )}

          {primarySelectedStrip && (
            <button
              type="button"
              className="rl-btn px-2 py-0.5 text-[11px] text-red-400"
              onClick={() => {
                onDomainActive();
                void rpcBridge
                  .invoke<{ sequence?: TimelineSequencePayload }>("timeline.rippleDelete", {
                    stripIds: selectedIds,
                  })
                  .then((r) => {
                    if (r.sequence) onSequenceChange(r.sequence);
                    setSelectedIds([]);
                  })
                  .catch(() => {});
              }}
            >
              {t("timeline_e2.ripple_delete")}
            </button>
          )}
        </div>

        {/* Group 3: + Add Dropdown & VO Recording */}
        <div className="flex shrink-0 items-center gap-1">
          {sequence.voiceOverRecording && (
            <button
              type="button"
              onClick={() => void handleToggleVoiceOver()}
              className="flex items-center gap-1.5 rounded-md bg-red-600 px-2 py-0.5 text-[11px] font-bold text-white"
            >
              <span className="h-2 w-2 animate-pulse rounded-full bg-white" />
              REC {voElapsedSec}s
            </button>
          )}
          <button
            type="button"
            className="rl-btn px-2 py-0.5 text-[11px]"
            aria-expanded={addMenuOpen}
            onClick={() => {
              setStopFramePresetOpen(false);
              setAddMenuOpen((v) => !v);
            }}
          >
            + {t("timeline_v2.add_menu")} v
          </button>
        </div>

        {/* Group 4: Auto Ducking + Fit + Render Video */}
        <div className="flex shrink-0 items-center gap-1">
          <button
            type="button"
            className={`rl-btn shrink-0 px-2 py-0.5 text-[11px] ${
              sequence.audioDucking.enabled ? "rl-btn-primary" : ""
            }`}
            onClick={() => {
              onDomainActive();
              void rpcBridge
                .invoke("timeline.setAudioDucking", {
                  enabled: !sequence.audioDucking.enabled,
                })
                .then(() =>
                  onSequenceChange({
                    ...sequence,
                    audioDucking: {
                      ...sequence.audioDucking,
                      enabled: !sequence.audioDucking.enabled,
                    },
                  })
                );
            }}
          >
            {t("timeline_v2.auto_ducking")}
          </button>
          <button
            type="button"
            className="rl-btn px-2 py-0.5 text-[10px]"
            onClick={() => {
              setZoomNorm(0);
              setScrollX(0);
            }}
          >
            {t("report_v2.zoom_fit")}
          </button>
          <button
            type="button"
            className="rl-btn rl-btn-primary shrink-0 px-3 py-1 text-[11px]"
            onClick={onOpenExportModal}
          >
            {t("export_v2.render_video")}
          </button>
        </div>
      </div>

      {/* Stop-Frame Presets Popover */}
      {stopFramePresetOpen && (
        <div
          className="rl-glass absolute top-10 left-56 z-40 flex items-center gap-1 rounded-lg p-1.5 text-[10px]"
          onMouseLeave={() => setStopFramePresetOpen(false)}
        >
          {[1, 2, 3, 5, 10].map((sec) => (
            <button
              key={sec}
              type="button"
              className={`rl-btn px-1.5 py-0.5 font-mono text-[10px] ${
                Math.abs(stopFrameDurMs - sec * 1000) < 50 ? "rl-btn-primary" : ""
              }`}
              onClick={() => {
                onDomainActive();
                commitStopFrameDurationSec(sec);
                setStopFramePresetOpen(false);
              }}
            >
              {sec}s
            </button>
          ))}
        </div>
      )}

      {/* + Add Dropdown */}
      {addMenuOpen && (
        <div
          className="rl-glass absolute top-10 right-44 z-40 flex w-48 flex-col gap-0.5 rounded-xl p-1.5 text-xs"
          onMouseLeave={() => setAddMenuOpen(false)}
        >
          <button
            type="button"
            className="rl-btn rl-btn-ghost justify-start px-2 py-1 text-[11px]"
            onClick={() => {
              setAddMenuOpen(false);
              onDomainActive();
              void rpcBridge
                .invoke<{ sequence?: TimelineSequencePayload }>("timeline.addTitleCard", {
                  title: "Tactical Breakdown",
                  startMs: playheadMsRef.current,
                })
                .then((r) => r.sequence && onSequenceChange(r.sequence));
            }}
          >
            {t("timeline_v2.add_title_card")}
          </button>
          <button
            type="button"
            className="rl-btn rl-btn-ghost justify-start px-2 py-1 text-[11px]"
            onClick={() => {
              setAddMenuOpen(false);
              onDomainActive();
              void rpcBridge
                .invoke<{ sequence?: TimelineSequencePayload }>("timeline.addLowerThird", {
                  title: "Key Moment",
                  subtitle: "Analysis",
                  startMs: playheadMsRef.current,
                })
                .then((r) => r.sequence && onSequenceChange(r.sequence));
            }}
          >
            {t("timeline_v2.add_lower_third")}
          </button>
          <button
            type="button"
            className="rl-btn rl-btn-ghost justify-start px-2 py-1 text-[11px]"
            onClick={() => {
              setAddMenuOpen(false);
              onDomainActive();
              void rpcBridge
                .invoke<{ canceled?: boolean; sequence?: TimelineSequencePayload }>(
                  "timeline.addMusicDialog"
                )
                .then((r) => !r.canceled && r.sequence && onSequenceChange(r.sequence));
            }}
          >
            {t("timeline_v2.add_music")}
          </button>
          <button
            type="button"
            className="rl-btn rl-btn-ghost justify-start px-2 py-1 text-[11px]"
            onClick={() => {
              setAddMenuOpen(false);
              onDomainActive();
              void handleToggleVoiceOver();
            }}
          >
            {sequence.voiceOverRecording
              ? t("timeline_v2.stop_vo")
              : t("timeline_v2.record_vo")}
          </button>
          <button
            type="button"
            className="rl-btn rl-btn-ghost justify-start px-2 py-1 text-[11px]"
            onClick={() => {
              setAddMenuOpen(false);
              onDomainActive();
              void handleAddZoomKeyframe();
            }}
          >
            {t("timeline_v2.add_zoom_kf")}
          </button>
          <button
            type="button"
            className="rl-btn rl-btn-ghost justify-start px-2 py-1 text-[11px]"
            onClick={() => {
              setAddMenuOpen(false);
              onDomainActive();
              void rpcBridge
                .invoke<{ sequence?: TimelineSequencePayload }>("timeline.removeGaps", {
                  track: selectedTrack,
                })
                .then((r) => r.sequence && onSequenceChange(r.sequence));
            }}
          >
            {t("timeline_v2.remove_gaps")}
          </button>
        </div>
      )}

      {/* 7-Track Canvas Body */}
      <div className="flex min-h-0 flex-1 overflow-y-auto overflow-x-hidden">
        {/* Left Track Header Column (148px w-37 default, 96px w-24 compact on < 1280px) */}
        <div
          className={`shrink-0 border-r ${compactHeader ? "w-24" : "w-37"}`}
          style={{ borderColor: "var(--rl-border-subtle)" }}
        >
          <div
            style={{ height: `${RULER_H}px`, borderColor: "var(--rl-border-subtle)" }}
            className="flex items-center justify-between border-b px-2 text-[10px] font-bold uppercase tracking-wider opacity-70"
          >
            <span className="truncate">{t("timeline_v2.tracks_header")}</span>
          </div>
          {sequence.tracks.map((tr) => {
            const ts = getTrackState(tr.index);
            const row = trackLayout.rows[tr.index];
            const isPulsing = lockedPulseTrack === tr.index;
            const isAudio = tr.index === 0 || tr.index === 5 || tr.index === 6;
            const isVisual = tr.index <= 4;
            return (
              <div
                key={tr.id}
                onContextMenu={(e) => {
                  e.preventDefault();
                  openClampedContextMenu(e.clientX, e.clientY, {
                    kind: "track",
                    trackIndex: tr.index,
                  });
                }}
                style={{
                  height: `${row?.h ?? TRACK_H}px`,
                  borderColor: "var(--rl-border-subtle)",
                }}
                className="flex items-center justify-between gap-0.5 border-b px-1.5 text-[10px]"
              >
                <button
                  type="button"
                  onClick={() => updateTrackState(tr.index, { collapsed: !ts.collapsed })}
                  className="shrink-0 cursor-pointer font-mono text-[9px] opacity-60 hover:opacity-100"
                  title={t("timeline_e2.toggle_collapse")}
                >
                  {ts.collapsed ? ">" : "v"}
                </button>
                <span className="min-w-0 flex-1 truncate font-medium" title={tr.label}>
                  {tr.label}
                </span>
                {!ts.collapsed && (
                  <div className="flex shrink-0 items-center gap-0.5">
                    <button
                      type="button"
                      onClick={() => updateTrackState(tr.index, { locked: !ts.locked })}
                      title={t("timeline_e2.track_lock")}
                      className={`rounded px-1 font-mono text-[9px] font-bold transition-transform ${
                        ts.locked
                          ? "bg-amber-500/80 text-black"
                          : "opacity-55 hover:opacity-100"
                      } ${isPulsing ? "scale-125 ring-2 ring-amber-400" : ""}`}
                    >
                      L
                    </button>
                    {isAudio && (
                      <>
                        <button
                          type="button"
                          onClick={() => updateTrackState(tr.index, { muted: !ts.muted })}
                          title={t("timeline_e2.track_mute")}
                          className={`rounded px-1 font-mono text-[9px] font-bold ${
                            ts.muted
                              ? "bg-red-500/80 text-white"
                              : "opacity-55 hover:opacity-100"
                          }`}
                        >
                          M
                        </button>
                        <button
                          type="button"
                          onClick={() => updateTrackState(tr.index, { soloed: !ts.soloed })}
                          title={t("timeline_e2.track_solo")}
                          className={`rounded px-1 font-mono text-[9px] font-bold ${
                            ts.soloed
                              ? "bg-emerald-500/80 text-black"
                              : "opacity-55 hover:opacity-100"
                          }`}
                        >
                          S
                        </button>
                        {!compactHeader && (
                          <button
                            type="button"
                            onClick={() =>
                              setGainPopoverTrack((cur) => (cur === tr.index ? null : tr.index))
                            }
                            title={t("timeline_e2.track_gain")}
                            className="rounded px-1 font-mono text-[8px] opacity-65 hover:opacity-100"
                          >
                            {ts.gainDb === 0 ? "0dB" : `${ts.gainDb > 0 ? "+" : ""}${ts.gainDb.toFixed(0)}`}
                          </button>
                        )}
                      </>
                    )}
                    {isVisual && !isAudio && (
                      <button
                        type="button"
                        onClick={() => updateTrackState(tr.index, { visible: !ts.visible })}
                        title={t("timeline_e2.track_visible")}
                        className={`rounded px-1 font-mono text-[9px] font-bold ${
                          !ts.visible
                            ? "bg-zinc-600 text-white"
                            : "opacity-55 hover:opacity-100"
                        }`}
                      >
                        V
                      </button>
                    )}
                  </div>
                )}
              </div>
            );
          })}
        </div>

        {/* Right Scrollable Dual-Layer Canvas2D (Base Static + 60Hz Imperative Overlay) */}
        <div
          ref={trackViewportRef}
          className="relative min-w-0 flex-1 overflow-hidden"
          onWheel={handleWheel}
          onDragOver={handleDragOver}
          onDragLeave={() => {
            dropPreviewMsRef.current = null;
            paintOverlay();
          }}
          onDrop={handleDrop}
        >
          <canvas
            ref={baseCanvasRef}
            onPointerDown={handleCanvasPointerDown}
            onPointerMove={handleCanvasPointerMove}
            onPointerLeave={() => {
              if (razorHoverMsRef.current !== null) {
                razorHoverMsRef.current = null;
                paintOverlay();
              }
            }}
            onContextMenu={handleCanvasContextMenu}
            className="block w-full"
            style={{
              height: `${trackLayout.totalH}px`,
              cursor: hoverCursor,
            }}
          />
          <canvas
            ref={overlayCanvasRef}
            className="pointer-events-none absolute top-0 left-0 block w-full"
            style={{
              height: `${trackLayout.totalH}px`,
            }}
          />
        </div>
      </div>

      {/* Dual-Thumb Horizontal Zoom Scrollbar */}
      <div
        className="flex h-3.5 shrink-0 items-center border-t px-1"
        style={{
          borderColor: "var(--rl-border-subtle)",
          backgroundColor: "var(--rl-bg-elevated)",
        }}
      >
        <div className="relative h-2 w-full rounded-full bg-black/25">
          <div
            onPointerDown={handleScrollbarPanDown}
            style={{
              left: `${thumbLeftPct.toFixed(2)}%`,
              width: `${thumbWidthPct.toFixed(2)}%`,
            }}
            className="absolute top-0 bottom-0 flex cursor-grab items-center justify-between rounded-full bg-(--rl-accent)/70 hover:bg-(--rl-accent)"
          >
            <div
              onPointerDown={(e) => handleScrollbarZoomCapDown("left", e)}
              className="h-full w-2 cursor-ew-resize rounded-l-full bg-(--rl-accent-highlight)"
              title={t("timeline_v2.zoom_label")}
            />
            <div
              onPointerDown={(e) => handleScrollbarZoomCapDown("right", e)}
              className="h-full w-2 cursor-ew-resize rounded-r-full bg-(--rl-accent-highlight)"
              title={t("timeline_v2.zoom_label")}
            />
          </div>
        </div>
      </div>

      {/* Floating Timecode Pill during Drag / Trim / Drop */}
      {dragState && dragState.kind !== "marquee" && (
        <div
          className="pointer-events-none fixed z-50 rounded-md px-2 py-0.5 font-mono text-[11px] font-semibold text-white shadow-lg"
          style={{
            left: `${dragState.clientX + 12}px`,
            top: `${dragState.clientY - 28}px`,
            backgroundColor: "var(--rl-accent)",
          }}
        >
          {dragState.kind === "fade_in"
            ? `${t("audio_e3.fade_in")}: ${Math.max(
                0,
                Math.min(
                  dragState.origDurMs - (dragState.otherFadeMs ?? 0),
                  Math.round((dragState.origFadeMs ?? 0) + dragState.deltaMs)
                )
              )} ms`
            : dragState.kind === "fade_out"
              ? `${t("audio_e3.fade_out")}: ${Math.max(
                  0,
                  Math.min(
                    dragState.origDurMs - (dragState.otherFadeMs ?? 0),
                    Math.round((dragState.origFadeMs ?? 0) - dragState.deltaMs)
                  )
                )} ms`
              : dragState.kind === "stop_frame"
                ? `${((dragState.origDurMs + dragState.deltaMs) / 1000).toFixed(1)}s`
                : `${formatTimecodePill(dragState.origStartMs + dragState.deltaMs)} (${
                    dragState.deltaMs >= 0 ? "+" : ""
                  }${(dragState.deltaMs / 1000).toFixed(2)}s)`}
        </div>
      )}

      {/* Track Gain Popover (strictly inside timeline rect, airspace-safe) */}
      {gainPopoverTrack !== null && (
        <div className="rl-glass absolute bottom-5 left-38 z-40 flex w-48 flex-col gap-1.5 rounded-xl p-2.5 text-xs">
          <div className="flex items-center justify-between font-bold">
            <span>
              {sequence.tracks[gainPopoverTrack]?.label} {t("timeline_e2.track_gain")}
            </span>
            <button
              type="button"
              className="cursor-pointer rounded px-1 hover:bg-(--rl-bg-hover)"
              onClick={() => setGainPopoverTrack(null)}
            >
              x
            </button>
          </div>
          <input
            type="range"
            min={-36}
            max={12}
            step={0.5}
            value={getTrackState(gainPopoverTrack).gainDb}
            onChange={(e) =>
              updateTrackState(gainPopoverTrack, { gainDb: Number(e.target.value) })
            }
            className="accent-(--rl-accent)"
          />
          <div className="flex items-center justify-between font-mono text-[10px]">
            <span>{getTrackState(gainPopoverTrack).gainDb.toFixed(1)} dB</span>
            <button
              type="button"
              className="rl-btn px-1.5 py-0.5 text-[10px]"
              onClick={() => updateTrackState(gainPopoverTrack, { gainDb: 0 })}
            >
              {t("timeline_e2.reset_gain")}
            </button>
          </div>
        </div>
      )}

      {/* Overlap / 5-Transition Suite Popover (strictly inside timeline rect, airspace-safe) */}
      {overlapPopover && (
        <div className="rl-glass absolute right-4 bottom-5 z-40 flex w-60 flex-col gap-2 rounded-xl p-3 text-xs">
          <div className="flex items-center justify-between font-bold">
            <span>{t("timeline_e2.overlap_transition")}</span>
            <button
              type="button"
              className="cursor-pointer rounded px-1 hover:bg-(--rl-bg-hover)"
              onClick={() => setOverlapPopover(null)}
            >
              x
            </button>
          </div>
          <div className="grid grid-cols-2 gap-1">
            {(
              [
                { id: "dissolve", label: t("transitions_e4.dissolve") },
                { id: "dip_to_black", label: t("transitions_e4.dip_to_black") },
                { id: "wipe", label: t("transitions_e4.wipe") },
                { id: "slide", label: t("transitions_e4.slide") },
                { id: "push", label: t("transitions_e4.push") },
                { id: "equal_power", label: t("timeline_e2.ov_equal_power") },
              ] as const
            ).map((tp) => {
              const isActive =
                overlapPopover.transitionType === tp.id ||
                (tp.id === "dissolve" && overlapPopover.transitionType === "crossfade");
              return (
                <button
                  key={tp.id}
                  type="button"
                  className={`rl-btn justify-start px-2 py-1 text-[10px] ${
                    isActive ? "rl-btn-primary" : ""
                  }`}
                  onClick={() => {
                    onDomainActive();
                    void rpcBridge
                      .invoke<{ sequence?: TimelineSequencePayload }>(
                        "transition.setType",
                        {
                          overlapId: overlapPopover.id,
                          type: tp.id,
                          direction: overlapPopover.direction ?? 0,
                          feather: overlapPopover.feather ?? 0.02,
                        }
                      )
                      .then((r) => {
                        if (r.sequence) onSequenceChange(r.sequence);
                        setOverlapPopover((prev) =>
                          prev ? { ...prev, transitionType: tp.id } : null
                        );
                      });
                  }}
                >
                  {tp.label}
                </button>
              );
            })}
          </div>
          {(overlapPopover.transitionType === "wipe" ||
            overlapPopover.transitionType === "slide" ||
            overlapPopover.transitionType === "push") && (
            <div className="flex items-center justify-between gap-2 text-[10px]">
              <span className="text-(--rl-text-secondary)">{t("transitions_e4.direction")}</span>
              <select
                value={overlapPopover.direction ?? 0}
                onChange={(e) => {
                  const dir = Number(e.target.value);
                  onDomainActive();
                  void rpcBridge
                    .invoke<{ sequence?: TimelineSequencePayload }>(
                      "transition.setType",
                      {
                        overlapId: overlapPopover.id,
                        type: overlapPopover.transitionType,
                        direction: dir,
                        feather: overlapPopover.feather ?? 0.02,
                      }
                    )
                    .then((r) => {
                      if (r.sequence) onSequenceChange(r.sequence);
                      setOverlapPopover((prev) =>
                        prev ? { ...prev, direction: dir } : null
                      );
                    });
                }}
                className="rounded border border-(--rl-border-subtle) bg-(--rl-bg-surface) px-1.5 py-0.5 text-[10px]"
              >
                <option value={0}>{t("transitions_e4.dir_lr")}</option>
                <option value={1}>{t("transitions_e4.dir_rl")}</option>
                <option value={2}>{t("transitions_e4.dir_tb")}</option>
                <option value={3}>{t("transitions_e4.dir_bt")}</option>
              </select>
            </div>
          )}
          {overlapPopover.transitionType === "wipe" && (
            <label className="flex items-center justify-between gap-2 text-[10px]">
              <span className="text-(--rl-text-secondary)">{t("transitions_e4.feather")}</span>
              <input
                type="range"
                min={0.005}
                max={0.2}
                step={0.005}
                value={overlapPopover.feather ?? 0.02}
                onChange={(e) => {
                  const f = Number(e.target.value);
                  setOverlapPopover((prev) => (prev ? { ...prev, feather: f } : null));
                  void rpcBridge
                    .invoke<{ sequence?: TimelineSequencePayload }>(
                      "transition.setType",
                      {
                        overlapId: overlapPopover.id,
                        type: "wipe",
                        direction: overlapPopover.direction ?? 0,
                        feather: f,
                      }
                    )
                    .then((r) => {
                      if (r.sequence) onSequenceChange(r.sequence);
                    });
                }}
                className="w-28 accent-(--rl-accent)"
              />
            </label>
          )}
        </div>
      )}

      {/* Dedicated Context Menus (Clip, Overlap, Track Header, Ruler) strictly inside timeline rect */}
      {contextMenu && (
        <div
          className="rl-glass absolute z-50 flex w-42 flex-col gap-0.5 rounded-xl p-1.5 text-[11px] shadow-xl"
          style={{ left: `${contextMenu.x}px`, top: `${contextMenu.y}px` }}
          onMouseLeave={() => setContextMenu(null)}
        >
          {contextMenu.kind === "clip" && contextMenu.strip && (
            <>
              <button
                type="button"
                className="rl-btn rl-btn-ghost justify-start px-2 py-1"
                onClick={() => {
                  const st = contextMenu.strip!;
                  const cutAt = contextMenu.timeMs ?? playheadMsRef.current;
                  setContextMenu(null);
                  void rpcBridge
                    .invoke<{ sequence?: TimelineSequencePayload }>("timeline.razorCut", {
                      stripId: st.id,
                      timeMs: cutAt,
                    })
                    .then((r) => r.sequence && onSequenceChange(r.sequence))
                    .catch(() => {});
                }}
              >
                {t("timeline_v2.split")}
              </button>
              <button
                type="button"
                className="rl-btn rl-btn-ghost justify-start px-2 py-1"
                onClick={() => {
                  const ids = selectedIds.length > 0 ? selectedIds : [contextMenu.strip!.id];
                  setContextMenu(null);
                  void rpcBridge
                    .invoke<{ sequence?: TimelineSequencePayload }>("timeline.rippleDelete", {
                      stripIds: ids,
                    })
                    .then((r) => {
                      if (r.sequence) onSequenceChange(r.sequence);
                      setSelectedIds([]);
                    });
                }}
              >
                {t("timeline_e2.ripple_delete")}
              </button>
              <button
                type="button"
                className="rl-btn rl-btn-ghost justify-start px-2 py-1"
                onClick={() => {
                  const st = contextMenu.strip!;
                  setContextMenu(null);
                  const method = st.groupId ? "timeline.unlinkClips" : "timeline.linkClips";
                  const ids = st.groupId
                    ? [st.id]
                    : selectedIds.length >= 2
                      ? selectedIds
                      : [st.id];
                  void rpcBridge
                    .invoke<{ sequence?: TimelineSequencePayload }>(method, { stripIds: ids })
                    .then((r) => r.sequence && onSequenceChange(r.sequence))
                    .catch(() => {});
                }}
              >
                {contextMenu.strip.groupId
                  ? t("timeline_e2.unlink_av")
                  : t("timeline_e2.link_av")}
              </button>
              <button
                type="button"
                className="rl-btn rl-btn-ghost justify-start px-2 py-1"
                onClick={() => {
                  const st = contextMenu.strip!;
                  setContextMenu(null);
                  void rpcBridge
                    .invoke<{ sequence?: TimelineSequencePayload }>("timeline.duplicateClip", {
                      clipId: st.id,
                    })
                    .then((r) => r.sequence && onSequenceChange(r.sequence));
                }}
              >
                {t("mini_toolbar.duplicate")}
              </button>
              <button
                type="button"
                className="rl-btn rl-btn-ghost justify-start px-2 py-1 text-red-400"
                onClick={() => {
                  const st = contextMenu.strip!;
                  setContextMenu(null);
                  void rpcBridge
                    .invoke<{ sequence?: TimelineSequencePayload }>("timeline.deleteItem", {
                      track: st.track,
                      id: st.id,
                    })
                    .then((r) => {
                      if (r.sequence) onSequenceChange(r.sequence);
                      setSelectedIds([]);
                    });
                }}
              >
                {t("mini_toolbar.delete")}
              </button>
            </>
          )}

          {contextMenu.kind === "overlap" && contextMenu.overlap && (
            <>
              {(["crossfade", "dip_to_black", "equal_power"] as const).map((tp) => (
                <button
                  key={tp}
                  type="button"
                  className="rl-btn rl-btn-ghost justify-start px-2 py-1"
                  onClick={() => {
                    const ov = contextMenu.overlap!;
                    setContextMenu(null);
                    void rpcBridge
                      .invoke<{ sequence?: TimelineSequencePayload }>(
                        "timeline.setOverlapTransition",
                        { overlapId: ov.id, transitionType: tp }
                      )
                      .then((r) => r.sequence && onSequenceChange(r.sequence));
                  }}
                >
                  {t(`timeline_e2.ov_${tp}`)}
                </button>
              ))}
            </>
          )}

          {contextMenu.kind === "track" && contextMenu.trackIndex !== undefined && (
            <>
              <button
                type="button"
                className="rl-btn rl-btn-ghost justify-start px-2 py-1"
                onClick={() => {
                  const ti = contextMenu.trackIndex!;
                  setContextMenu(null);
                  updateTrackState(ti, { muted: !getTrackState(ti).muted });
                }}
              >
                {t("timeline_e2.track_mute")}
              </button>
              <button
                type="button"
                className="rl-btn rl-btn-ghost justify-start px-2 py-1"
                onClick={() => {
                  const ti = contextMenu.trackIndex!;
                  setContextMenu(null);
                  updateTrackState(ti, { soloed: !getTrackState(ti).soloed });
                }}
              >
                {t("timeline_e2.track_solo")}
              </button>
              <button
                type="button"
                className="rl-btn rl-btn-ghost justify-start px-2 py-1"
                onClick={() => {
                  const ti = contextMenu.trackIndex!;
                  setContextMenu(null);
                  updateTrackState(ti, { locked: !getTrackState(ti).locked });
                }}
              >
                {t("timeline_e2.track_lock")}
              </button>
              <button
                type="button"
                className="rl-btn rl-btn-ghost justify-start px-2 py-1"
                onClick={() => {
                  const ti = contextMenu.trackIndex!;
                  setContextMenu(null);
                  updateTrackState(ti, { gainDb: 0 });
                }}
              >
                {t("timeline_e2.reset_gain")}
              </button>
            </>
          )}

          {contextMenu.kind === "ruler" && (
            <>
              <button
                type="button"
                className="rl-btn rl-btn-ghost justify-start px-2 py-1"
                onClick={() => {
                  const tm = contextMenu.timeMs ?? playheadMsRef.current;
                  setContextMenu(null);
                  updateInOut(tm, effectiveOutMs);
                }}
              >
                {t("timeline_e2.set_mark_in")}
              </button>
              <button
                type="button"
                className="rl-btn rl-btn-ghost justify-start px-2 py-1"
                onClick={() => {
                  const tm = contextMenu.timeMs ?? playheadMsRef.current;
                  setContextMenu(null);
                  updateInOut(effectiveInMs, tm);
                }}
              >
                {t("timeline_e2.set_mark_out")}
              </button>
              <button
                type="button"
                className="rl-btn rl-btn-ghost justify-start px-2 py-1"
                onClick={() => {
                  setContextMenu(null);
                  updateInOut(null, null);
                }}
              >
                {t("timeline_e2.clear_in_out")}
              </button>
              <button
                type="button"
                className="rl-btn rl-btn-ghost justify-start px-2 py-1"
                onClick={() => {
                  const tm = contextMenu.timeMs ?? playheadMsRef.current;
                  setContextMenu(null);
                  void rpcBridge
                    .invoke<{ sequence?: TimelineSequencePayload }>("timeline.addMarker", {
                      timeMs: tm,
                      label: `M${(sequence.markers?.length ?? 0) + 1}`,
                      color: "#F8B4CB",
                    })
                    .then((r) => r.sequence && onSequenceChange(r.sequence));
                }}
              >
                {t("timeline_e2.add_marker")}
              </button>
            </>
          )}
        </div>
      )}

      {/* Inline Speed Ramp Popover */}
      {rampEditorStrip && (
        <div className="rl-glass absolute right-4 bottom-5 z-40 flex max-h-[calc(100%-2.5rem)] w-64 flex-col gap-2 overflow-y-auto rounded-xl p-3 text-xs">
          <div className="flex items-center justify-between font-bold">
            <span className="truncate">
              {t("timeline_v2.speed_ramps")}: {rampEditorStrip.label}
            </span>
            <button
              type="button"
              className="cursor-pointer rounded px-1 hover:bg-(--rl-bg-hover)"
              onClick={() => setRampEditorStrip(null)}
            >
              x
            </button>
          </div>
          <label className="flex flex-col gap-1 text-[11px]">
            <span>
              {t("timeline_v2.speed_label")}: {rampSpeed.toFixed(2)}x
            </span>
            <input
              type="range"
              min={0.25}
              max={4.0}
              step={0.05}
              value={rampSpeed}
              onChange={(e) => setRampSpeed(Number(e.target.value))}
              className="accent-(--rl-accent)"
            />
          </label>
          <button
            type="button"
            className="rl-btn rl-btn-primary py-1 text-[11px]"
            onClick={() => {
              onDomainActive();
              const seg: SpeedRampItem = {
                source_start_ms: rampEditorStrip.sourceInMs,
                source_end_ms: rampEditorStrip.sourceOutMs || rampEditorStrip.durationMs,
                speed: rampSpeed,
                ease_ms: 200,
                mute_during_slowmo: rampSpeed < 0.9,
              };
              void rpcBridge
                .invoke<{ sequence?: TimelineSequencePayload }>("timeline.setSpeedRamp", {
                  clipId: rampEditorStrip.id,
                  segments: Math.abs(rampSpeed - 1.0) < 0.02 ? [] : [seg],
                })
                .then((r) => {
                  if (r.sequence) onSequenceChange(r.sequence);
                  setRampEditorStrip(null);
                });
            }}
          >
            {t("common.apply")}
          </button>
        </div>
      )}

      {/* Inline Transition Popover */}
      {transEditor && (
        <div className="rl-glass absolute right-4 bottom-5 z-40 flex max-h-[calc(100%-2.5rem)] w-60 flex-col gap-2 overflow-y-auto rounded-xl p-3 text-xs">
          <div className="flex items-center justify-between font-bold">
            <span>
              {t("timeline_v2.transitions")} ({transEditor.edge})
            </span>
            <button
              type="button"
              className="cursor-pointer rounded px-1 hover:bg-(--rl-bg-hover)"
              onClick={() => setTransEditor(null)}
            >
              x
            </button>
          </div>
          <select
            value={transEditor.type}
            onChange={(e) =>
              setTransEditor({
                ...transEditor,
                type: e.target.value as "none" | "crossfade" | "dip_to_black",
              })
            }
            className="rounded border px-2 py-1 text-xs"
            style={{
              backgroundColor: "var(--rl-bg-elevated)",
              borderColor: "var(--rl-border-subtle)",
            }}
          >
            <option value="none">{t("timeline_v2.trans_none")}</option>
            <option value="crossfade">{t("timeline_v2.trans_crossfade")}</option>
            <option value="dip_to_black">{t("timeline_v2.trans_dip_black")}</option>
          </select>
          <button
            type="button"
            className="rl-btn rl-btn-primary py-1 text-[11px]"
            onClick={() => {
              onDomainActive();
              void rpcBridge
                .invoke<{ sequence?: TimelineSequencePayload }>("timeline.setTransition", transEditor)
                .then((r) => {
                  if (r.sequence) onSequenceChange(r.sequence);
                  setTransEditor(null);
                });
            }}
          >
            {t("common.apply")}
          </button>
        </div>
      )}

      {/* Inline Camera Zoom Keyframe Editor Popover */}
      {kfEditorIndex !== null && sequence.cameraKeyframes[kfEditorIndex] && (
        <div className="rl-glass absolute bottom-5 left-38 z-40 flex max-h-[calc(100%-2.5rem)] w-60 flex-col gap-2 overflow-y-auto rounded-xl p-3 text-xs">
          <div className="flex items-center justify-between font-bold">
            <span>{t("timeline_v2.zoom_keyframes")}</span>
            <button
              type="button"
              className="cursor-pointer rounded px-1 hover:bg-(--rl-bg-hover)"
              onClick={() => setKfEditorIndex(null)}
            >
              x
            </button>
          </div>
          <label className="flex flex-col gap-1 text-[11px]">
            <span>
              {t("timeline_v2.zoom_label")}:{" "}
              {sequence.cameraKeyframes[kfEditorIndex].zoom.toFixed(1)}x
            </span>
            <input
              type="range"
              min={1.0}
              max={3.5}
              step={0.1}
              value={sequence.cameraKeyframes[kfEditorIndex].zoom}
              onChange={(e) => {
                onDomainActive();
                const next = sequence.cameraKeyframes.map((k, idx) =>
                  idx === kfEditorIndex ? { ...k, zoom: Number(e.target.value) } : k
                );
                void rpcBridge
                  .invoke<{ sequence?: TimelineSequencePayload }>(
                    "timeline.setCameraKeyframes",
                    { keyframes: next }
                  )
                  .then((r) => r.sequence && onSequenceChange(r.sequence));
              }}
              className="accent-(--rl-accent)"
            />
          </label>
          <button
            type="button"
            className="rl-btn text-red-400"
            onClick={() => {
              onDomainActive();
              const next = sequence.cameraKeyframes.filter((_, idx) => idx !== kfEditorIndex);
              setKfEditorIndex(null);
              void rpcBridge
                .invoke<{ sequence?: TimelineSequencePayload }>("timeline.setCameraKeyframes", {
                  keyframes: next,
                })
                .then((r) => r.sequence && onSequenceChange(r.sequence));
            }}
          >
            {t("mini_toolbar.delete")}
          </button>
        </div>
      )}
    </section>
  );
});
