import { memo, useCallback, useEffect, useMemo, useRef, useState } from "react";
import {
  createCoalescedInvoker,
  rpcBridge,
  type PlaybackStatePayload,
  type PlayheadTelemetry,
  type ViewportCompositionMode,
} from "../bridge/rpc";
import { useI18n } from "../i18n/useI18n";
import { formatTimecodeFrames } from "../utils/timecode";

const PLAYBACK_RATES = [0.25, 0.5, 1, 1.5, 2] as const;
const FORWARD_SHUTTLE_STEPS = [1, 2, 4] as const;
const REVERSE_SHUTTLE_STEPS = [-1, -2, -4] as const;

export interface TransportBarProps {
  viewportMode: ViewportCompositionMode;
  hardwareTier: 0 | 1 | 2;
  /** Optional ref to track pointer stillness over the video stage in DirectComposition mode */
  stageContainerRef?: React.RefObject<HTMLDivElement | null>;
  /** Optional imperative ref updated at 60Hz with current playhead ms (0 React re-renders) */
  playheadMsRef?: React.MutableRefObject<number>;
  /** Optional In/Out range persisted in store (ready for E2 timeline range bar) */
  inMs?: number | null;
  outMs?: number | null;
  onSetInMs?: (ms: number) => void;
  onSetOutMs?: (ms: number) => void;
}

export const TransportBar = memo(function TransportBar({
  viewportMode,
  hardwareTier,
  stageContainerRef,
  playheadMsRef,
  inMs,
  outMs,
  onSetInMs,
  onSetOutMs,
}: TransportBarProps) {
  const { t } = useI18n();
  const isChildHwnd = viewportMode === "child_hwnd_fallback";

  // Low-frequency control states (only change on user click or play/pause transition)
  const [playing, setPlaying] = useState(false);
  const [rate, setRate] = useState(1);
  const [loopEnabled, setLoopEnabled] = useState(false);
  const [volume, setVolume] = useState(0.85);
  const [muted, setMuted] = useState(false);
  const [visible, setVisible] = useState(true);
  const [hovered, setHovered] = useState(false);

  // Imperative 60Hz DOM refs (ZERO React re-renders during playback!)
  const timecodeRef = useRef<HTMLSpanElement | null>(null);
  const shuttleBadgeRef = useRef<HTMLSpanElement | null>(null);
  const scrubberTrackRef = useRef<HTMLDivElement | null>(null);
  const scrubberFillRef = useRef<HTMLDivElement | null>(null);
  const scrubberThumbRef = useRef<HTMLDivElement | null>(null);
  const hoverTooltipRef = useRef<HTMLDivElement | null>(null);

  const durationMsRef = useRef(0);
  const mediaFpsRef = useRef(30);
  const playingRef = useRef(false);
  const shuttleRateRef = useRef(0);
  const draggingRef = useRef(false);
  const hideTimerRef = useRef<number | null>(null);

  const updateShuttleBadgeDom = useCallback((shuttleRate: number) => {
    shuttleRateRef.current = shuttleRate;
    const el = shuttleBadgeRef.current;
    if (!el) return;
    if (Math.abs(shuttleRate) > 0.01 && Math.abs(shuttleRate - 1) > 0.01) {
      el.style.display = "inline-flex";
      el.textContent = `${shuttleRate > 0 ? "" : ""}${shuttleRate}x`;
    } else {
      el.style.display = "none";
    }
  }, []);

  const updateScrubberDom = useCallback((timeMs: number, durMs: number, fps: number) => {
    const pct = durMs > 0 ? Math.max(0, Math.min(100, (timeMs / durMs) * 100)) : 0;
    if (scrubberFillRef.current) {
      scrubberFillRef.current.style.width = `${pct.toFixed(3)}%`;
    }
    if (scrubberThumbRef.current) {
      scrubberThumbRef.current.style.left = `${pct.toFixed(3)}%`;
    }
    if (timecodeRef.current) {
      timecodeRef.current.textContent = `${formatTimecodeFrames(timeMs, fps)} / ${formatTimecodeFrames(
        durMs,
        fps
      )}`;
    }
    if (playheadMsRef) {
      playheadMsRef.current = timeMs;
    }
  }, [playheadMsRef]);

  // Hydrate initial playback state on mount
  useEffect(() => {
    let active = true;
    void rpcBridge
      .invoke<PlaybackStatePayload>("playback.getState")
      .then((st) => {
        if (!active || !st) return;
        durationMsRef.current = st.durationMs ?? 0;
        mediaFpsRef.current = st.mediaFps || 30;
        playingRef.current = Boolean(st.playing);
        setPlaying(Boolean(st.playing));
        setRate(st.rate || 1);
        setLoopEnabled(Boolean(st.loopEnabled));
        setVolume(typeof st.volume === "number" ? st.volume : 0.85);
        setMuted(Boolean(st.muted));
        updateScrubberDom(st.timeMs ?? 0, st.durationMs ?? 0, st.mediaFps || 30);
      })
      .catch(() => {});
    return () => {
      active = false;
    };
  }, [updateScrubberDom]);

  // 60Hz imperative telemetry subscription
  useEffect(() => {
    return rpcBridge.subscribeTelemetry<PlayheadTelemetry>(
      "telemetry.playhead",
      (ev) => {
        const tMs = typeof ev.timeMs === "number" ? ev.timeMs : ev.time_ms ?? 0;
        const dMs = typeof ev.durationMs === "number" ? ev.durationMs : durationMsRef.current;
        const mFps = ev.mediaFps && ev.mediaFps > 1 ? ev.mediaFps : mediaFpsRef.current;
        durationMsRef.current = dMs;
        mediaFpsRef.current = mFps;

        if (!draggingRef.current) {
          updateScrubberDom(tMs, dMs, mFps);
        }

        if (typeof ev.shuttleRate === "number") {
          updateShuttleBadgeDom(ev.shuttleRate);
        } else if (!ev.playing) {
          updateShuttleBadgeDom(0);
        }

        if (ev.playing !== playingRef.current) {
          playingRef.current = Boolean(ev.playing);
          setPlaying(Boolean(ev.playing));
        }
      }
    );
  }, [updateScrubberDom, updateShuttleBadgeDom]);

  // Auto-hide after 2.6s of pointer stillness in DirectComposition mode during playback
  const prefersReducedMotion =
    typeof window !== "undefined" &&
    window.matchMedia("(prefers-reduced-motion: reduce)").matches;
  const keepAlwaysVisible =
    isChildHwnd || hardwareTier === 0 || prefersReducedMotion || !playing || hovered;

  const scheduleAutoHide = useCallback(() => {
    if (hideTimerRef.current !== null) {
      window.clearTimeout(hideTimerRef.current);
      hideTimerRef.current = null;
    }
    setVisible(true);
    if (!keepAlwaysVisible) {
      hideTimerRef.current = window.setTimeout(() => {
        setVisible(false);
      }, 2600);
    }
  }, [keepAlwaysVisible]);

  useEffect(() => {
    scheduleAutoHide();
    const target = stageContainerRef?.current;
    if (!target || isChildHwnd) return;

    const onMove = () => scheduleAutoHide();
    target.addEventListener("pointermove", onMove, { passive: true });
    return () => {
      target.removeEventListener("pointermove", onMove);
      if (hideTimerRef.current !== null) {
        window.clearTimeout(hideTimerRef.current);
      }
    };
  }, [scheduleAutoHide, stageContainerRef, isChildHwnd]);

  // Global Space / Left / Right / J-K-L Shuttle / I / O shortcuts when focus is outside text inputs
  useEffect(() => {
    const applyShuttle = (nextRate: number) => {
      updateShuttleBadgeDom(nextRate);
      void rpcBridge.invoke("playback.setShuttle", { rate: nextRate }).catch(() => {});
    };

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
      if (e.code === "Space") {
        e.preventDefault();
        void rpcBridge.invoke("playback.toggle").catch(() => {});
      } else if (e.key === "ArrowLeft") {
        e.preventDefault();
        void rpcBridge.invoke("playback.stepFrame", { delta: -1 }).catch(() => {});
      } else if (e.key === "ArrowRight") {
        e.preventDefault();
        void rpcBridge.invoke("playback.stepFrame", { delta: 1 }).catch(() => {});
      } else if (lower === "k") {
        e.preventDefault();
        applyShuttle(0);
      } else if (lower === "j") {
        e.preventDefault();
        if (e.shiftKey) {
          applyShuttle(-0.5);
        } else {
          const cur = shuttleRateRef.current;
          if (cur > 0) {
            applyShuttle(0);
          } else {
            const idx = REVERSE_SHUTTLE_STEPS.findIndex((s) => Math.abs(s - cur) < 0.05);
            const next =
              idx < 0
                ? REVERSE_SHUTTLE_STEPS[0]
                : REVERSE_SHUTTLE_STEPS[Math.min(REVERSE_SHUTTLE_STEPS.length - 1, idx + 1)];
            applyShuttle(next);
          }
        }
      } else if (lower === "l") {
        e.preventDefault();
        if (e.shiftKey) {
          applyShuttle(0.5);
        } else {
          const cur = shuttleRateRef.current;
          if (cur < 0) {
            applyShuttle(0);
          } else {
            const idx = FORWARD_SHUTTLE_STEPS.findIndex((s) => Math.abs(s - cur) < 0.05);
            const next =
              idx < 0
                ? FORWARD_SHUTTLE_STEPS[0]
                : FORWARD_SHUTTLE_STEPS[Math.min(FORWARD_SHUTTLE_STEPS.length - 1, idx + 1)];
            applyShuttle(next);
          }
        }
      } else if (lower === "i" && onSetInMs && playheadMsRef) {
        e.preventDefault();
        onSetInMs(playheadMsRef.current);
      } else if (lower === "o" && onSetOutMs && playheadMsRef) {
        e.preventDefault();
        onSetOutMs(playheadMsRef.current);
      }
    };
    window.addEventListener("keydown", onKeyDown);
    return () => window.removeEventListener("keydown", onKeyDown);
  }, [onSetInMs, onSetOutMs, playheadMsRef, updateShuttleBadgeDom]);

  // Latest-wins in-flight RPC coalescer for playback.scrubTo (max 1 in-flight call)
  const coalescedScrub = useMemo(
    () =>
      createCoalescedInvoker((timeMs: number, audioProbe: boolean) =>
        rpcBridge.invoke("playback.scrubTo", { timeMs, audioProbe })
      ),
    []
  );

  useEffect(() => () => coalescedScrub.cancel(), [coalescedScrub]);

  const scrubToClientX = useCallback(
    (clientX: number, audioProbe: boolean, flushFinal = false) => {
      const track = scrubberTrackRef.current;
      if (!track || durationMsRef.current <= 0) return;
      const rect = track.getBoundingClientRect();
      const ratio = Math.max(0, Math.min(1, (clientX - rect.left) / Math.max(1, rect.width)));
      const targetMs = Math.round(ratio * durationMsRef.current);
      updateScrubberDom(targetMs, durationMsRef.current, mediaFpsRef.current);
      if (flushFinal) {
        void coalescedScrub.flush(targetMs, audioProbe);
      } else {
        coalescedScrub.call(targetMs, audioProbe);
      }
    },
    [coalescedScrub, updateScrubberDom]
  );

  const handleScrubberPointerDown = (e: React.PointerEvent<HTMLDivElement>) => {
    e.currentTarget.setPointerCapture(e.pointerId);
    draggingRef.current = true;
    void rpcBridge.invoke("playback.scrubStart").catch(() => {});
    scrubToClientX(e.clientX, true);
  };

  const handleScrubberPointerMove = (e: React.PointerEvent<HTMLDivElement>) => {
    const track = scrubberTrackRef.current;
    if (track && hoverTooltipRef.current && durationMsRef.current > 0) {
      const rect = track.getBoundingClientRect();
      const ratio = Math.max(0, Math.min(1, (e.clientX - rect.left) / Math.max(1, rect.width)));
      const hoverMs = Math.round(ratio * durationMsRef.current);
      hoverTooltipRef.current.textContent = formatTimecodeFrames(hoverMs, mediaFpsRef.current);
      hoverTooltipRef.current.style.left = `${(ratio * 100).toFixed(2)}%`;
      hoverTooltipRef.current.style.opacity = "1";
    }
    if (draggingRef.current) {
      scrubToClientX(e.clientX, true);
    }
  };

  const handleScrubberPointerUp = (e: React.PointerEvent<HTMLDivElement>) => {
    if (!draggingRef.current) return;
    draggingRef.current = false;
    try {
      e.currentTarget.releasePointerCapture(e.pointerId);
    } catch {
      // Ignore
    }
    scrubToClientX(e.clientX, false, true);
    void rpcBridge.invoke("playback.scrubEnd").catch(() => {});
  };

  const handleScrubberPointerLeave = () => {
    if (hoverTooltipRef.current) {
      hoverTooltipRef.current.style.opacity = "0";
    }
  };

  const handleCycleRate = () => {
    const idx = PLAYBACK_RATES.findIndex((r) => Math.abs(r - rate) < 0.01);
    const next = PLAYBACK_RATES[(idx + 1) % PLAYBACK_RATES.length];
    setRate(next);
    void rpcBridge.invoke("playback.setRate", { rate: next }).catch(() => {});
  };

  const handleToggleLoop = () => {
    const next = !loopEnabled;
    setLoopEnabled(next);
    void rpcBridge.invoke("playback.setLoop", { enabled: next }).catch(() => {});
  };

  const handleToggleMute = () => {
    const next = !muted;
    setMuted(next);
    void rpcBridge.invoke("playback.setVolume", { volume, muted: next }).catch(() => {});
  };

  const handleVolumeChange = (nextVol: number) => {
    setVolume(nextVol);
    const nextMuted = nextVol <= 0.001;
    setMuted(nextMuted);
    void rpcBridge
      .invoke("playback.setVolume", { volume: nextVol, muted: nextMuted })
      .catch(() => {});
  };

  const barContent = (
    <div
      onMouseEnter={() => {
        setHovered(true);
        setVisible(true);
      }}
      onMouseLeave={() => setHovered(false)}
      className={
        isChildHwnd
          ? "rl-surface flex w-full flex-col gap-1.5 border-t px-3 py-2"
          : `rl-glass pointer-events-auto flex w-full max-w-3xl flex-col gap-1.5 rounded-2xl px-3.5 py-2 transition-opacity duration-200 ${
              visible || keepAlwaysVisible ? "opacity-100" : "pointer-events-none opacity-0"
            }`
      }
    >
      {/* Interactive Scrubber Bar with Hover Timestamp Preview */}
      <div
        ref={scrubberTrackRef}
        onPointerDown={handleScrubberPointerDown}
        onPointerMove={handleScrubberPointerMove}
        onPointerUp={handleScrubberPointerUp}
        onPointerLeave={handleScrubberPointerLeave}
        className="group relative flex h-4 w-full cursor-pointer items-center"
      >
        <div
          ref={hoverTooltipRef}
          className="pointer-events-none absolute -top-6 -translate-x-1/2 rounded px-1.5 py-0.5 font-mono text-[10px] font-semibold tabular-nums opacity-0 transition-opacity"
          style={{
            backgroundColor: "var(--rl-bg-elevated)",
            color: "var(--rl-text-primary)",
            border: "1px solid var(--rl-border-strong)",
          }}
        >
          00:00.00
        </div>
        <div
          className="relative h-1.5 w-full overflow-hidden rounded-full transition-all group-hover:h-2"
          style={{ backgroundColor: "var(--rl-border-strong)" }}
        >
          <div
            ref={scrubberFillRef}
            className="h-full rounded-full"
            style={{ width: "0%", backgroundColor: "var(--rl-accent)" }}
          />
        </div>
        <div
          ref={scrubberThumbRef}
          className="pointer-events-none absolute top-1/2 h-3 w-3 -translate-x-1/2 -translate-y-1/2 rounded-full shadow transition-transform group-hover:scale-125"
          style={{
            left: "0%",
            backgroundColor: "var(--rl-accent-highlight)",
            border: "2px solid var(--rl-accent)",
          }}
        />
      </div>

      {/* Transport Controls Row */}
      <div className="flex flex-wrap items-center justify-between gap-2 text-xs">
        <div className="flex items-center gap-1">
          <button
            type="button"
            className="rl-btn rl-btn-ghost px-1.5 py-1"
            title={t("transport.jump_back_5s")}
            onClick={() => void rpcBridge.invoke("playback.jump", { deltaMs: -5000 })}
          >
            <svg className="h-3.5 w-3.5" viewBox="0 0 24 24" fill="none" stroke="currentColor" strokeWidth="2">
              <path d="M3 12a9 9 0 1 0 3-6.7L3 8" />
              <path d="M3 3v5h5" />
            </svg>
            <span className="text-[10px]">5s</span>
          </button>

          <button
            type="button"
            className="rl-btn rl-btn-ghost px-1.5 py-1"
            title={t("transport.step_back")}
            onClick={() => void rpcBridge.invoke("playback.stepFrame", { delta: -1 })}
          >
            <svg className="h-3.5 w-3.5" viewBox="0 0 24 24" fill="none" stroke="currentColor" strokeWidth="2">
              <path d="m15 18-6-6 6-6" />
            </svg>
          </button>

          <button
            type="button"
            className="rl-btn rl-btn-primary px-2.5 py-1"
            title={playing ? t("transport.pause") : t("transport.play")}
            onClick={() => void rpcBridge.invoke("playback.toggle")}
          >
            {playing ? (
              <svg className="h-3.5 w-3.5" viewBox="0 0 24 24" fill="currentColor">
                <rect x="6" y="4" width="4" height="16" rx="1" />
                <rect x="14" y="4" width="4" height="16" rx="1" />
              </svg>
            ) : (
              <svg className="h-3.5 w-3.5" viewBox="0 0 24 24" fill="currentColor">
                <polygon points="6,4 20,12 6,20" />
              </svg>
            )}
          </button>

          <button
            type="button"
            className="rl-btn rl-btn-ghost px-1.5 py-1"
            title={t("transport.step_forward")}
            onClick={() => void rpcBridge.invoke("playback.stepFrame", { delta: 1 })}
          >
            <svg className="h-3.5 w-3.5" viewBox="0 0 24 24" fill="none" stroke="currentColor" strokeWidth="2">
              <path d="m9 18 6-6-6-6" />
            </svg>
          </button>

          <button
            type="button"
            className="rl-btn rl-btn-ghost px-1.5 py-1"
            title={t("transport.jump_forward_5s")}
            onClick={() => void rpcBridge.invoke("playback.jump", { deltaMs: 5000 })}
          >
            <span className="text-[10px]">5s</span>
            <svg className="h-3.5 w-3.5" viewBox="0 0 24 24" fill="none" stroke="currentColor" strokeWidth="2">
              <path d="M21 12a9 9 0 1 1-3-6.7L21 8" />
              <path d="M21 3v5h-5" />
            </svg>
          </button>
        </div>

        {/* Crisp tabular-nums Timecode + Imperative J-K-L Shuttle Speed Pill */}
        <div className="flex items-center gap-1.5">
          <span
            ref={timecodeRef}
            className="font-mono text-xs font-semibold tabular-nums"
            style={{ color: "var(--rl-text-primary)" }}
          >
            00:00.00 / 00:00.00
          </span>
          <span
            ref={shuttleBadgeRef}
            style={{
              display: "none",
              backgroundColor: "var(--rl-accent)",
              color: "#ffffff",
            }}
            className="items-center rounded-full px-1.5 py-0.5 font-mono text-[10px] font-bold tabular-nums"
            title={t("playback_e1.shuttle_tip")}
          />
          {onSetInMs && onSetOutMs && (
            <div className="hidden items-center gap-0.5 sm:flex">
              <button
                type="button"
                className={`rl-btn px-1.5 py-0.5 font-mono text-[10px] ${
                  inMs !== null && inMs !== undefined ? "rl-btn-primary" : "rl-btn-ghost"
                }`}
                title={t("playback_e1.set_in_tip")}
                onClick={() => {
                  if (playheadMsRef) onSetInMs(playheadMsRef.current);
                }}
              >
                I
              </button>
              <button
                type="button"
                className={`rl-btn px-1.5 py-0.5 font-mono text-[10px] ${
                  outMs !== null && outMs !== undefined ? "rl-btn-primary" : "rl-btn-ghost"
                }`}
                title={t("playback_e1.set_out_tip")}
                onClick={() => {
                  if (playheadMsRef) onSetOutMs(playheadMsRef.current);
                }}
              >
                O
              </button>
            </div>
          )}
        </div>

        {/* Speed, Loop, Volume */}
        <div className="flex items-center gap-1.5">
          <button
            type="button"
            className="rl-btn px-2 py-0.5 font-mono text-[11px] tabular-nums"
            onClick={handleCycleRate}
            title={t("transport.speed")}
          >
            {rate}x
          </button>

          <button
            type="button"
            className={`rl-btn px-1.5 py-1 ${loopEnabled ? "rl-btn-primary" : "rl-btn-ghost"}`}
            title={t("tagging.loop_clip")}
            onClick={handleToggleLoop}
          >
            <svg className="h-3.5 w-3.5" viewBox="0 0 24 24" fill="none" stroke="currentColor" strokeWidth="2">
              <path d="m17 2 4 4-4 4" />
              <path d="M3 11V9a4 4 0 0 1 4-4h14" />
              <path d="m7 22-4-4 4-4" />
              <path d="M21 13v2a4 4 0 0 1-4 4H3" />
            </svg>
          </button>

          <button
            type="button"
            className="rl-btn rl-btn-ghost px-1.5 py-1"
            title={muted ? t("transport.muted") : t("transport.audio")}
            onClick={handleToggleMute}
          >
            {muted || volume <= 0.001 ? (
              <svg className="h-3.5 w-3.5" viewBox="0 0 24 24" fill="none" stroke="currentColor" strokeWidth="2">
                <polygon points="11 5 6 9 2 9 2 15 6 15 11 19 11 5" />
                <line x1="22" y1="9" x2="16" y2="15" />
                <line x1="16" y1="9" x2="22" y2="15" />
              </svg>
            ) : (
              <svg className="h-3.5 w-3.5" viewBox="0 0 24 24" fill="none" stroke="currentColor" strokeWidth="2">
                <polygon points="11 5 6 9 2 9 2 15 6 15 11 19 11 5" />
                <path d="M15.54 8.46a5 5 0 0 1 0 7.07" />
                <path d="M19.07 4.93a10 10 0 0 1 0 14.14" />
              </svg>
            )}
          </button>

          <input
            type="range"
            min={0}
            max={1}
            step={0.05}
            value={muted ? 0 : volume}
            onChange={(e) => handleVolumeChange(Number(e.target.value))}
            className="h-1 w-16 cursor-pointer accent-(--rl-accent)"
            aria-label={t("transport.audio")}
          />
        </div>
      </div>
    </div>
  );

  if (isChildHwnd) {
    return <div className="w-full shrink-0">{barContent}</div>;
  }

  return (
    <div className="pointer-events-none absolute inset-x-0 bottom-3.5 z-20 flex justify-center px-4">
      {barContent}
    </div>
  );
});
