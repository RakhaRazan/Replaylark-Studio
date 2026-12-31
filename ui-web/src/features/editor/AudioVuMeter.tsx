import { memo, useEffect, useMemo, useRef } from "react";
import { rpcBridge, type AudioLevelsTelemetry } from "../../bridge/rpc";
import { useI18n } from "../../i18n/useI18n";
import type { ResolvedTheme } from "../../stores/appStore";

export interface AudioVuMeterProps {
  resolvedTheme: ResolvedTheme;
}

const MIN_DB = -60;
const MAX_DB = 0;

function dbToNorm(db: number): number {
  if (!Number.isFinite(db)) return 0;
  return Math.max(0, Math.min(1, (db - MIN_DB) / (MAX_DB - MIN_DB)));
}

/**
 * Slim 28 px (w-7) vertical Stereo VU Meter docked immediately right of the video cutout.
 * Driven purely by imperative telemetry.audioLevels + requestAnimationFrame Canvas2D paint:
 * ZERO React re-renders per second.
 */
export const AudioVuMeter = memo(function AudioVuMeter({ resolvedTheme }: AudioVuMeterProps) {
  const { t } = useI18n();
  const canvasRef = useRef<HTMLCanvasElement | null>(null);
  const clipLedRef = useRef<HTMLButtonElement | null>(null);

  const levelsRef = useRef({
    leftRms: MIN_DB,
    rightRms: MIN_DB,
    leftPeak: MIN_DB,
    rightPeak: MIN_DB,
    holdLeft: MIN_DB,
    holdRight: MIN_DB,
    clipLeft: false,
    clipRight: false,
    lastTs: 0,
  });

  const palette = useMemo(() => {
    void resolvedTheme;
    if (typeof window === "undefined") {
      return {
        bg: "#17191e",
        track: "rgba(255,255,255,0.08)",
        tick: "rgba(255,255,255,0.22)",
        ok: "#34d399",
        warn: "#fbbf24",
        err: "#f87171",
      };
    }
    const styles = getComputedStyle(document.documentElement);
    const read = (name: string, fallback: string) =>
      styles.getPropertyValue(name).trim() || fallback;
    return {
      bg: read("--rl-bg-surface", "#17191e"),
      track: read("--rl-border-subtle", "rgba(255,255,255,0.08)"),
      tick: read("--rl-border-strong", "rgba(255,255,255,0.22)"),
      ok: read("--rl-status-ok", "#34d399"),
      warn: read("--rl-status-warn", "#fbbf24"),
      err: read("--rl-status-err", "#f87171"),
    };
  }, [resolvedTheme]);

  // Event-driven imperative 30 Hz telemetry + on-demand RAF decay (ZERO idle RAF loops when paused/silent!)
  useEffect(() => {
    let rafId = 0;

    const paintFrame = (ts: number) => {
      rafId = 0;
      const canvas = canvasRef.current;
      if (!canvas) return;
      const rect = canvas.getBoundingClientRect();
      const w = Math.max(1, Math.round(rect.width));
      const h = Math.max(1, Math.round(rect.height));
      const dpr = window.devicePixelRatio || 1;
      const targetW = Math.round(w * dpr);
      const targetH = Math.round(h * dpr);
      if (canvas.width !== targetW || canvas.height !== targetH) {
        canvas.width = targetW;
        canvas.height = targetH;
      }

      const ctx = canvas.getContext("2d");
      if (!ctx) return;

      const s = levelsRef.current;
      const dtSec = s.lastTs > 0 ? Math.min(0.1, (ts - s.lastTs) / 1000) : 0.016;
      s.lastTs = ts;
      // Smooth peak-hold decay (~18 dB/sec)
      s.holdLeft = Math.max(s.leftPeak, s.holdLeft - 18 * dtSec);
      s.holdRight = Math.max(s.rightPeak, s.holdRight - 18 * dtSec);

      ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
      ctx.clearRect(0, 0, w, h);
      ctx.fillStyle = palette.bg;
      ctx.fillRect(0, 0, w, h);

      const padX = 4;
      const gap = 3;
      const barW = Math.max(4, Math.floor((w - padX * 2 - gap) / 2));
      const padTop = 4;
      const padBot = 4;
      const barH = Math.max(12, h - padTop - padBot);

      const drawChannel = (x: number, rmsDb: number, holdDb: number) => {
        ctx.fillStyle = palette.track;
        ctx.fillRect(x, padTop, barW, barH);

        const segments = 24;
        const segGap = 1.5;
        const segH = Math.max(1, (barH - (segments - 1) * segGap) / segments);
        const norm = dbToNorm(rmsDb);
        const lit = Math.round(norm * segments);

        for (let i = 0; i < lit; ++i) {
          const frac = (i + 1) / segments;
          const segDb = MIN_DB + frac * (MAX_DB - MIN_DB);
          ctx.fillStyle =
            segDb > -3 ? palette.err : segDb > -12 ? palette.warn : palette.ok;
          const y = padTop + barH - (i + 1) * segH - i * segGap;
          ctx.fillRect(x, y, barW, segH);
        }

        // Decaying peak-hold tick
        const holdNorm = dbToNorm(holdDb);
        if (holdNorm > 0.02) {
          const hy = padTop + barH - holdNorm * barH;
          ctx.fillStyle = holdDb > -3 ? palette.err : palette.warn;
          ctx.fillRect(x, Math.max(padTop, hy - 1), barW, 2);
        }
      };

      drawChannel(padX, s.leftRms, s.holdLeft);
      drawChannel(padX + barW + gap, s.rightRms, s.holdRight);

      // Scale ticks (-24 dB, -12 dB and -6 dB markers)
      ctx.fillStyle = palette.tick;
      for (const markDb of [-24, -12, -6]) {
        const my = padTop + barH - dbToNorm(markDb) * barH;
        ctx.fillRect(1, my, 2, 1);
        ctx.fillRect(w - 3, my, 2, 1);
      }

      // Continue RAF only while peak-hold is still decaying above floor
      const stillDecaying =
        s.holdLeft > Math.max(s.leftPeak, MIN_DB + 0.5) ||
        s.holdRight > Math.max(s.rightPeak, MIN_DB + 0.5);
      if (stillDecaying) {
        rafId = window.requestAnimationFrame(paintFrame);
      } else {
        s.lastTs = 0;
      }
    };

    const schedulePaint = () => {
      if (rafId === 0) {
        rafId = window.requestAnimationFrame(paintFrame);
      }
    };

    // Paint initial idle state once + repaint on resize
    schedulePaint();
    const ro =
      canvasRef.current ? new ResizeObserver(schedulePaint) : null;
    if (ro && canvasRef.current) ro.observe(canvasRef.current);

    const unsub = rpcBridge.subscribeTelemetry<AudioLevelsTelemetry>(
      "telemetry.audioLevels",
      (ev) => {
        const s = levelsRef.current;
        s.leftRms = typeof ev.leftRmsDb === "number" ? ev.leftRmsDb : MIN_DB;
        s.rightRms = typeof ev.rightRmsDb === "number" ? ev.rightRmsDb : MIN_DB;
        s.leftPeak = typeof ev.leftPeakDb === "number" ? ev.leftPeakDb : MIN_DB;
        s.rightPeak = typeof ev.rightPeakDb === "number" ? ev.rightPeakDb : MIN_DB;
        if (s.leftPeak > s.holdLeft) s.holdLeft = s.leftPeak;
        if (s.rightPeak > s.holdRight) s.holdRight = s.rightPeak;
        if (ev.clipLeft) s.clipLeft = true;
        if (ev.clipRight) s.clipRight = true;
        if (clipLedRef.current) {
          const clipped = s.clipLeft || s.clipRight;
          clipLedRef.current.dataset.clipped = clipped ? "true" : "false";
          clipLedRef.current.style.backgroundColor = clipped
            ? palette.err
            : palette.track;
        }
        schedulePaint();
      }
    );

    return () => {
      unsub();
      ro?.disconnect();
      if (rafId !== 0) window.cancelAnimationFrame(rafId);
    };
  }, [palette]);

  const handleResetClip = () => {
    const s = levelsRef.current;
    s.clipLeft = false;
    s.clipRight = false;
    if (clipLedRef.current) {
      clipLedRef.current.dataset.clipped = "false";
      clipLedRef.current.style.backgroundColor = palette.track;
    }
    void rpcBridge.invoke("playback.resetAudioClipLatch").catch(() => {});
  };

  return (
    <div
      className="rl-surface flex w-7 shrink-0 flex-col items-center border-l py-1.5"
      aria-label={t("monitor_e1.vu_meter")}
    >
      <button
        ref={clipLedRef}
        type="button"
        data-clipped="false"
        onClick={handleResetClip}
        title={t("monitor_e1.clip_reset")}
        aria-label={t("monitor_e1.clip_reset")}
        className="mb-1 h-2 w-4 cursor-pointer rounded-xs transition-colors"
        style={{ backgroundColor: "var(--rl-border-subtle)" }}
      />
      <canvas ref={canvasRef} className="min-h-0 w-full flex-1" />
      <div
        className="mt-1 flex w-full justify-around font-mono text-[8px] font-bold"
        style={{ color: "var(--rl-text-muted)" }}
      >
        <span>L</span>
        <span>R</span>
      </div>
    </div>
  );
});
