import { useCallback, useEffect, useMemo, useRef, useState } from "react";
import {
  rpcBridge,
  type CameraKeyframeItem,
  type PlayheadTelemetry,
  type SpeedRampItem,
  type TimelineSequencePayload,
  type TimelineStripItem,
} from "../../bridge/rpc";
import { useI18n } from "../../i18n/useI18n";
import type { ToastKind } from "../../stores/appStore";

const LABEL_COL_W = 112;
const RULER_H = 28;
const TRACK_H = 26;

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

function chooseTickStepMs(pps: number): number {
  const steps = [1000, 2000, 5000, 10000, 15000, 30000, 60000, 120000, 300000, 600000, 1800000];
  for (const step of steps) {
    if ((step / 1000) * pps >= 72) return step;
  }
  return 1800000;
}

export interface ProTimelineProps {
  sequence: TimelineSequencePayload;
  playheadMsRef: React.MutableRefObject<number>;
  onSequenceChange: (next: TimelineSequencePayload) => void;
  onSelectTelestrationId: (id: string) => void;
  onOpenExportModal: () => void;
  onPushToast: (message: string, kind?: ToastKind) => void;
}

export function ProTimeline({
  sequence,
  playheadMsRef,
  onSequenceChange,
  onSelectTelestrationId,
  onOpenExportModal,
  onPushToast,
}: ProTimelineProps) {
  const { t } = useI18n();
  const [heightPx, setHeightPx] = useState(224);
  const [zoomNorm, setZoomNorm] = useState(0.35); // 0..1 logarithmic zoom
  const [scrollX, setScrollX] = useState(0);
  const [selectedStrip, setSelectedStrip] = useState<{ track: number; id: string } | null>(null);
  const [addMenuOpen, setAddMenuOpen] = useState(false);
  const [stopFrameDurMs, setStopFrameDurMs] = useState(2000);
  const [voElapsedSec, setVoElapsedSec] = useState(0);

  // Inline popovers for Speed Ramp, Transition, and Camera Zoom Keyframe
  const [rampEditorStrip, setRampEditorStrip] = useState<TimelineStripItem | null>(null);
  const [rampSpeed, setRampSpeed] = useState(0.5);
  const [transEditor, setTransEditor] = useState<{
    clipId: string;
    edge: "in" | "out";
    type: "none" | "crossfade" | "dip_to_black";
    durationMs: number;
  } | null>(null);
  const [kfEditorIndex, setKfEditorIndex] = useState<number | null>(null);

  // Cached waveform peaks keyed by strip id (or "video_main")
  const [waveforms, setWaveforms] = useState<Record<string, Array<[number, number]>>>({});

  const trackViewportRef = useRef<HTMLDivElement | null>(null);
  const canvasRef = useRef<HTMLCanvasElement | null>(null);
  const playheadLineRef = useRef<HTMLDivElement | null>(null);
  const [viewportW, setViewportW] = useState(720);

  // Dynamic min_pps scales seamlessly from 10s up to 3+ hour matches
  const totalSec = Math.max(10, (sequence.totalDurationMs || 60000) / 1000);
  const minPps = Math.max(0.05, (viewportW - 24) / totalSec);
  const maxPps = Math.max(minPps * 2, 160);
  const pps = minPps * Math.pow(maxPps / minPps, zoomNorm);

  // Observe track viewport width
  useEffect(() => {
    const el = trackViewportRef.current;
    if (!el) return;
    const syncW = () => setViewportW(Math.max(200, el.clientWidth));
    syncW();
    const obs = new ResizeObserver(syncW);
    obs.observe(el);
    return () => obs.disconnect();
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

  // Fetch real streaming audio waveforms for Video / Music / Voice-Over strips
  useEffect(() => {
    let active = true;
    const audioStrips = sequence.strips.filter(
      (s) => s.track === 0 || s.track === 5 || s.track === 6
    );
    for (const st of audioStrips) {
      if (waveforms[st.id]) continue;
      void rpcBridge
        .invoke<{ peaks?: Array<[number, number]> }>("timeline.getAudioWaveform", {
          track: st.track,
          itemId: st.id,
          startMs: st.sourceInMs,
          endMs: st.sourceOutMs || st.durationMs,
          bins: 96,
        })
        .then((res) => {
          if (active && Array.isArray(res.peaks)) {
            setWaveforms((prev) => ({ ...prev, [st.id]: res.peaks! }));
          }
        })
        .catch(() => {});
    }
    return () => {
      active = false;
    };
  }, [sequence.strips, waveforms]);

  // Imperative 60Hz playhead cursor sync (0 React re-renders!)
  useEffect(() => {
    const updateCursor = (timeMs: number) => {
      if (!playheadLineRef.current) return;
      const x = (timeMs / 1000) * pps - scrollX;
      playheadLineRef.current.style.transform = `translateX(${x.toFixed(1)}px)`;
    };
    updateCursor(playheadMsRef.current);
    return rpcBridge.subscribeTelemetry<PlayheadTelemetry>(
      "telemetry.playhead",
      (ev) => {
        const tMs = typeof ev.timeMs === "number" ? ev.timeMs : ev.time_ms ?? 0;
        playheadMsRef.current = tMs;
        updateCursor(tMs);
      }
    );
  }, [playheadMsRef, pps, scrollX]);

  // Keyboard 'S' to split at playhead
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
      if (!e.ctrlKey && !e.altKey && !e.metaKey && e.key.toLowerCase() === "s") {
        e.preventDefault();
        void rpcBridge
          .invoke<{ sequence?: TimelineSequencePayload }>("timeline.splitAtPlayhead", {
            timeMs: playheadMsRef.current,
          })
          .then((res) => {
            if (res.sequence) onSequenceChange(res.sequence);
          })
          .catch(() => {});
      }
    };
    window.addEventListener("keydown", onKeyDown);
    return () => window.removeEventListener("keydown", onKeyDown);
  }, [onSequenceChange, playheadMsRef]);

  // Paint 60fps Canvas Track Renderer (Ruler + Excitement Curve + 7 Tracks + Waveforms + Ducking Preview)
  useEffect(() => {
    const canvas = canvasRef.current;
    if (!canvas) return;
    const dpr = window.devicePixelRatio || 1;
    const totalH = RULER_H + 7 * TRACK_H;
    canvas.width = Math.max(1, Math.round(viewportW * dpr));
    canvas.height = Math.max(1, Math.round(totalH * dpr));
    const ctx = canvas.getContext("2d");
    if (!ctx) return;

    ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
    ctx.clearRect(0, 0, viewportW, totalH);

    // 1. Ruler background + adaptive non-overlapping ticks
    ctx.fillStyle = "rgba(15, 16, 18, 0.72)";
    ctx.fillRect(0, 0, viewportW, RULER_H);

    const stepMs = chooseTickStepMs(pps);
    const showHours = sequence.totalDurationMs >= 3600000;
    const startMs = Math.max(0, Math.floor((scrollX / pps) * 1000 / stepMs) * stepMs);
    const endMs = Math.ceil(((scrollX + viewportW) / pps) * 1000);

    ctx.strokeStyle = "rgba(255,255,255,0.16)";
    ctx.fillStyle = "#a1a7b5";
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
      ctx.fillStyle = "rgba(248, 180, 203, 0.35)";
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

    // 2. Track lanes
    for (let i = 0; i < 7; ++i) {
      const y = RULER_H + i * TRACK_H;
      ctx.fillStyle = i % 2 === 0 ? "rgba(255,255,255,0.025)" : "rgba(0,0,0,0.08)";
      ctx.fillRect(0, y, viewportW, TRACK_H);
      ctx.strokeStyle = "rgba(255,255,255,0.07)";
      ctx.beginPath();
      ctx.moveTo(0, y + TRACK_H);
      ctx.lineTo(viewportW, y + TRACK_H);
      ctx.stroke();
    }

    const voStrips = sequence.strips.filter((s) => s.track === 6);

    // 3. Draw strips + audio waveforms + ducking envelope
    for (const st of sequence.strips) {
      const x = (st.startMs / 1000) * pps - scrollX;
      const w = Math.max(10, (st.durationMs / 1000) * pps);
      if (x + w < 0 || x > viewportW) continue;
      const y = RULER_H + st.track * TRACK_H + 3;
      const h = TRACK_H - 6;
      const isSel = selectedStrip?.id === st.id && selectedStrip?.track === st.track;

      ctx.fillStyle = st.colorHex || "#5B4CE6";
      ctx.globalAlpha = isSel ? 0.95 : 0.72;
      ctx.fillRect(x, y, w, h);
      ctx.globalAlpha = 1.0;

      if (isSel) {
        ctx.strokeStyle = "#f8b4cb";
        ctx.lineWidth = 1.5;
        ctx.strokeRect(x + 0.5, y + 0.5, w - 1, h - 1);
      }

      // Audio Waveform overlay on Video (0), Music (5), Voice-Over (6)
      const peaks = waveforms[st.id];
      if (peaks && peaks.length > 0 && (st.track === 0 || st.track === 5 || st.track === 6)) {
        ctx.fillStyle = "rgba(255,255,255,0.34)";
        const binW = w / peaks.length;
        const midY = y + h * 0.5;
        for (let b = 0; b < peaks.length; ++b) {
          const amp = Math.max(Math.abs(peaks[b][0]), Math.abs(peaks[b][1]));
          const barH = Math.max(1, amp * (h * 0.85));
          ctx.fillRect(x + b * binW, midY - barH * 0.5, Math.max(1, binW - 0.5), barH);
        }
      }

      // Visual Auto-Ducking attenuation preview on Music (Track 5) where VO overlaps
      if (st.track === 5 && sequence.audioDucking.enabled && voStrips.length > 0) {
        ctx.fillStyle = "rgba(15, 16, 18, 0.45)";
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

      // Transition markers on Video track
      if (st.track === 0 && st.transitionIn?.type && st.transitionIn.type !== "none") {
        ctx.fillStyle = "#fbbf24";
        ctx.fillRect(x, y, Math.min(12, w * 0.25), h);
      }
      if (st.track === 0 && st.transitionOut?.type && st.transitionOut.type !== "none") {
        ctx.fillStyle = "#fbbf24";
        ctx.fillRect(x + w - Math.min(12, w * 0.25), y, Math.min(12, w * 0.25), h);
      }

      // Label text
      if (w > 28) {
        ctx.fillStyle = "#ffffff";
        ctx.font = "600 10px Segoe UI, sans-serif";
        const suffix = st.speedRamps.length > 0 ? ` [${st.speedRamps[0].speed}x]` : "";
        ctx.save();
        ctx.beginPath();
        ctx.rect(x + 3, y, w - 6, h);
        ctx.clip();
        ctx.fillText(`${st.label}${suffix}`, x + 4, y + h - 5);
        ctx.restore();
      }
    }

    // 4. Camera Zoom Keyframe diamonds on Ruler
    for (const kf of sequence.cameraKeyframes) {
      const kx = (kf.timeline_ms / 1000) * pps - scrollX;
      if (kx < -10 || kx > viewportW + 10) continue;
      const ky = RULER_H - 9;
      ctx.fillStyle = "#f8b4cb";
      ctx.strokeStyle = "#0f1012";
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
  }, [pps, scrollX, selectedStrip, sequence, viewportW, waveforms]);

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

  const handleCanvasPointerDown = (e: React.PointerEvent<HTMLCanvasElement>) => {
    const rect = e.currentTarget.getBoundingClientRect();
    const lx = e.clientX - rect.left;
    const ly = e.clientY - rect.top;
    const clickMs = Math.max(0, Math.round(((lx + scrollX) / pps) * 1000));

    // Ruler click: check Camera Zoom Keyframe diamond first, else seek playhead
    if (ly < RULER_H) {
      const kfIdx = sequence.cameraKeyframes.findIndex((kf) => {
        const kx = (kf.timeline_ms / 1000) * pps - scrollX;
        return Math.abs(kx - lx) <= 8;
      });
      if (kfIdx >= 0) {
        setKfEditorIndex(kfIdx);
        return;
      }
      void rpcBridge.invoke("playback.seek", { timeMs: clickMs }).catch(() => {});
      return;
    }

    const trackIdx = Math.floor((ly - RULER_H) / TRACK_H);
    const hit = sequence.strips.find(
      (s) =>
        s.track === trackIdx &&
        clickMs >= s.startMs &&
        clickMs <= s.startMs + s.durationMs
    );
    if (hit) {
      setSelectedStrip({ track: hit.track, id: hit.id });
      if (hit.track === 3) {
        onSelectTelestrationId(hit.id);
      }
      // Check if user clicked transition edge on Video strip
      const sx = (hit.startMs / 1000) * pps - scrollX;
      const sw = (hit.durationMs / 1000) * pps;
      if (hit.track === 0 && lx - sx <= 10) {
        setTransEditor({
          clipId: hit.id,
          edge: "in",
          type: hit.transitionIn?.type ?? "none",
          durationMs: hit.transitionIn?.duration_ms ?? 350,
        });
      } else if (hit.track === 0 && sx + sw - lx <= 10) {
        setTransEditor({
          clipId: hit.id,
          edge: "out",
          type: hit.transitionOut?.type ?? "none",
          durationMs: hit.transitionOut?.duration_ms ?? 350,
        });
      }
    } else {
      setSelectedStrip(null);
      void rpcBridge.invoke("playback.seek", { timeMs: clickMs }).catch(() => {});
    }
  };

  const selectedVideoStrip = useMemo(
    () =>
      selectedStrip?.track === 0
        ? sequence.strips.find((s) => s.id === selectedStrip.id) ?? null
        : null,
    [selectedStrip, sequence.strips]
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
      style={{ height: `${heightPx}px` }}
      className="rl-surface relative flex shrink-0 flex-col border-t text-xs"
    >
      {/* 6px Smooth Horizontal Resizable Top Splitter */}
      <div
        onPointerDown={handleSplitterDown}
        className="h-1.5 w-full shrink-0 cursor-ns-resize transition-colors hover:bg-(--rl-accent)"
        style={{ backgroundColor: "var(--rl-border-subtle)" }}
        title="Resize Timeline"
      />

      {/* Action Toolbar (6 Scannable Groups) */}
      <div
        className="flex shrink-0 flex-wrap items-center justify-between gap-1.5 border-b px-2.5 py-1"
        style={{ borderColor: "var(--rl-border-subtle)" }}
      >
        {/* Group 1: Undo / Redo */}
        <div className="flex items-center gap-1">
          <button
            type="button"
            disabled={!sequence.canUndo}
            className="rl-btn px-2 py-0.5 text-[11px] disabled:opacity-40"
            onClick={() =>
              void rpcBridge
                .invoke<{ sequence?: TimelineSequencePayload }>("timeline.undo")
                .then((r) => r.sequence && onSequenceChange(r.sequence))
            }
          >
            Undo
          </button>
          <button
            type="button"
            disabled={!sequence.canRedo}
            className="rl-btn px-2 py-0.5 text-[11px] disabled:opacity-40"
            onClick={() =>
              void rpcBridge
                .invoke<{ sequence?: TimelineSequencePayload }>("timeline.redo")
                .then((r) => r.sequence && onSequenceChange(r.sequence))
            }
          >
            Redo
          </button>
        </div>

        {/* Group 2: Split (S) | Stop-Frame | Duplicate | Delete | Speed Ramp */}
        <div className="flex items-center gap-1">
          <button
            type="button"
            className="rl-btn px-2 py-0.5 text-[11px]"
            onClick={() =>
              void rpcBridge
                .invoke<{ sequence?: TimelineSequencePayload }>("timeline.splitAtPlayhead", {
                  timeMs: playheadMsRef.current,
                })
                .then((r) => r.sequence && onSequenceChange(r.sequence))
                .catch(() => {})
            }
          >
            {t("timeline_v2.split")} (S)
          </button>

          <button
            type="button"
            className="rl-btn px-2 py-0.5 text-[11px]"
            onClick={() =>
              void rpcBridge
                .invoke<{ sequence?: TimelineSequencePayload }>("timeline.addStopFrame", {
                  timeMs: playheadMsRef.current,
                  durationMs: stopFrameDurMs,
                })
                .then((r) => r.sequence && onSequenceChange(r.sequence))
                .catch(() => {})
            }
          >
            Stop-Frame ({(stopFrameDurMs / 1000).toFixed(1)}s)
          </button>

          <select
            value={stopFrameDurMs}
            onChange={(e) => setStopFrameDurMs(Number(e.target.value))}
            className="rounded border px-1 py-0.5 text-[10px]"
            style={{
              backgroundColor: "var(--rl-bg-elevated)",
              borderColor: "var(--rl-border-subtle)",
            }}
          >
            <option value={1000}>1.0s</option>
            <option value={2000}>2.0s</option>
            <option value={3000}>3.0s</option>
            <option value={5000}>5.0s</option>
          </select>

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

          {selectedStrip && (
            <>
              <button
                type="button"
                className="rl-btn px-2 py-0.5 text-[11px]"
                onClick={() =>
                  void rpcBridge
                    .invoke<{ sequence?: TimelineSequencePayload }>("timeline.duplicateClip", {
                      clipId: selectedStrip.id,
                    })
                    .then((r) => r.sequence && onSequenceChange(r.sequence))
                    .catch(() => {})
                }
              >
                {t("mini_toolbar.duplicate")}
              </button>
              <button
                type="button"
                className="rl-btn px-2 py-0.5 text-[11px] text-red-400"
                onClick={() =>
                  void rpcBridge
                    .invoke<{ sequence?: TimelineSequencePayload }>("timeline.deleteItem", {
                      track: selectedStrip.track,
                      id: selectedStrip.id,
                    })
                    .then((r) => {
                      if (r.sequence) onSequenceChange(r.sequence);
                      setSelectedStrip(null);
                    })
                    .catch(() => {})
                }
              >
                {t("mini_toolbar.delete")}
              </button>
            </>
          )}
        </div>

        {/* Group 3: + Add Dropdown & Live VO Recording Pill */}
        <div className="relative flex items-center gap-1">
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
            onClick={() => setAddMenuOpen((v) => !v)}
          >
            + {t("timeline_v2.add_menu")} v
          </button>
          {addMenuOpen && (
            <div
              className="rl-glass absolute bottom-8 left-0 z-40 flex w-48 flex-col gap-0.5 rounded-xl p-1.5 text-xs"
              onMouseLeave={() => setAddMenuOpen(false)}
            >
              <button
                type="button"
                className="rl-btn rl-btn-ghost justify-start px-2 py-1 text-[11px]"
                onClick={() => {
                  setAddMenuOpen(false);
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
                  void rpcBridge
                    .invoke<{ sequence?: TimelineSequencePayload }>("timeline.removeGaps", {
                      track: 0,
                    })
                    .then((r) => r.sequence && onSequenceChange(r.sequence));
                }}
              >
                {t("timeline_v2.remove_gaps")}
              </button>
            </div>
          )}
        </div>

        {/* Group 4: Audio Ducking Toggle Pill */}
        <button
          type="button"
          className={`rl-btn px-2 py-0.5 text-[11px] ${
            sequence.audioDucking.enabled ? "rl-btn-primary" : ""
          }`}
          onClick={() =>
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
              )
          }
        >
          {t("timeline_v2.auto_ducking")}
        </button>

        {/* Group 5: Logarithmic Zoom Controls + Fit */}
        <div className="flex items-center gap-1">
          <button
            type="button"
            className="rl-btn px-1.5 py-0.5 text-[11px]"
            onClick={() => setZoomNorm((z) => Math.max(0, z - 0.12))}
          >
            -
          </button>
          <input
            type="range"
            min={0}
            max={1}
            step={0.02}
            value={zoomNorm}
            onChange={(e) => setZoomNorm(Number(e.target.value))}
            className="h-1 w-20 accent-(--rl-accent)"
            aria-label="Timeline Zoom"
          />
          <button
            type="button"
            className="rl-btn px-1.5 py-0.5 text-[11px]"
            onClick={() => setZoomNorm((z) => Math.min(1, z + 0.12))}
          >
            +
          </button>
          <button
            type="button"
            className="rl-btn px-2 py-0.5 text-[10px]"
            onClick={() => {
              setZoomNorm(0);
              setScrollX(0);
            }}
          >
            Fit
          </button>
        </div>

        {/* Group 6: Render Video CTA */}
        <button
          type="button"
          className="rl-btn rl-btn-primary px-3 py-1 text-[11px]"
          onClick={onOpenExportModal}
        >
          {t("export_v2.render_video")}
        </button>
      </div>

      {/* 7-Track Canvas Body */}
      <div className="flex min-h-0 flex-1 overflow-y-auto overflow-x-hidden">
        {/* Left Track Header Column */}
        <div
          style={{ width: `${LABEL_COL_W}px`, borderColor: "var(--rl-border-subtle)" }}
          className="shrink-0 border-r"
        >
          <div
            style={{ height: `${RULER_H}px`, borderColor: "var(--rl-border-subtle)" }}
            className="flex items-center border-b px-2 text-[10px] font-bold uppercase tracking-wider opacity-70"
          >
            Tracks
          </div>
          {sequence.tracks.map((tr) => (
            <div
              key={tr.id}
              style={{ height: `${TRACK_H}px`, borderColor: "var(--rl-border-subtle)" }}
              className="flex items-center truncate border-b px-2 text-[11px] font-medium"
            >
              {tr.label}
            </div>
          ))}
        </div>

        {/* Right Scrollable 60fps Canvas + Imperative Playhead Line */}
        <div
          ref={trackViewportRef}
          className="relative min-w-0 flex-1 overflow-hidden"
          onWheel={(e) => {
            if (e.ctrlKey) {
              e.preventDefault();
              setZoomNorm((z) =>
                Math.max(0, Math.min(1, z + (e.deltaY < 0 ? 0.08 : -0.08)))
              );
            } else {
              const maxScroll = Math.max(0, totalSec * pps - viewportW + 40);
              setScrollX((sx) =>
                Math.max(0, Math.min(maxScroll, sx + (e.deltaX || e.deltaY)))
              );
            }
          }}
        >
          <canvas
            ref={canvasRef}
            onPointerDown={handleCanvasPointerDown}
            className="block h-full w-full cursor-pointer"
            style={{ height: `${RULER_H + 7 * TRACK_H}px` }}
          />
          <div
            ref={playheadLineRef}
            className="pointer-events-none absolute top-0 bottom-0 left-0 w-0.5"
            style={{ backgroundColor: "var(--rl-accent-highlight)" }}
          >
            <div
              className="h-2.5 w-2.5 -translate-x-1 rotate-45"
              style={{ backgroundColor: "var(--rl-accent)" }}
            />
          </div>
        </div>
      </div>

      {/* Inline Speed Ramp Popover */}
      {rampEditorStrip && (
        <div className="rl-glass absolute right-4 bottom-12 z-40 flex w-64 flex-col gap-2 rounded-xl p-3 text-xs">
          <div className="flex items-center justify-between font-bold">
            <span>{t("timeline_v2.speed_ramps")}: {rampEditorStrip.label}</span>
            <button type="button" onClick={() => setRampEditorStrip(null)}>x</button>
          </div>
          <label className="flex flex-col gap-1 text-[11px]">
            <span>Speed: {rampSpeed.toFixed(2)}x</span>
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
        <div className="rl-glass absolute right-4 bottom-12 z-40 flex w-60 flex-col gap-2 rounded-xl p-3 text-xs">
          <div className="flex items-center justify-between font-bold">
            <span>{t("timeline_v2.transitions")} ({transEditor.edge})</span>
            <button type="button" onClick={() => setTransEditor(null)}>x</button>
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
            style={{ backgroundColor: "var(--rl-bg-elevated)", borderColor: "var(--rl-border-subtle)" }}
          >
            <option value="none">None</option>
            <option value="crossfade">Crossfade</option>
            <option value="dip_to_black">Dip to Black</option>
          </select>
          <button
            type="button"
            className="rl-btn rl-btn-primary py-1 text-[11px]"
            onClick={() =>
              void rpcBridge
                .invoke<{ sequence?: TimelineSequencePayload }>("timeline.setTransition", transEditor)
                .then((r) => {
                  if (r.sequence) onSequenceChange(r.sequence);
                  setTransEditor(null);
                })
            }
          >
            {t("common.apply")}
          </button>
        </div>
      )}

      {/* Inline Camera Zoom Keyframe Editor Popover */}
      {kfEditorIndex !== null && sequence.cameraKeyframes[kfEditorIndex] && (
        <div className="rl-glass absolute left-32 bottom-12 z-40 flex w-60 flex-col gap-2 rounded-xl p-3 text-xs">
          <div className="flex items-center justify-between font-bold">
            <span>{t("timeline_v2.zoom_keyframes")}</span>
            <button type="button" onClick={() => setKfEditorIndex(null)}>x</button>
          </div>
          <label className="flex flex-col gap-1 text-[11px]">
            <span>Zoom: {sequence.cameraKeyframes[kfEditorIndex].zoom.toFixed(1)}x</span>
            <input
              type="range"
              min={1.0}
              max={3.5}
              step={0.1}
              value={sequence.cameraKeyframes[kfEditorIndex].zoom}
              onChange={(e) => {
                const next = sequence.cameraKeyframes.map((k, idx) =>
                  idx === kfEditorIndex ? { ...k, zoom: Number(e.target.value) } : k
                );
                void rpcBridge
                  .invoke<{ sequence?: TimelineSequencePayload }>("timeline.setCameraKeyframes", {
                    keyframes: next,
                  })
                  .then((r) => r.sequence && onSequenceChange(r.sequence));
              }}
              className="accent-(--rl-accent)"
            />
          </label>
          <button
            type="button"
            className="rl-btn text-red-400"
            onClick={() => {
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
}
