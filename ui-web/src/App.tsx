import { useCallback, useEffect, useRef, useState } from "react";
import {
  rpcBridge,
  type HardwareInfoResult,
  type PingResult,
  type PlayheadTelemetry,
  type ViewportToggleResult,
} from "./bridge/rpc";

export function App() {
  const stageRef = useRef<HTMLDivElement | null>(null);
  const fpsValueRef = useRef<HTMLSpanElement | null>(null);
  const timecodeRef = useRef<HTMLSpanElement | null>(null);

  const [hwInfo, setHwInfo] = useState<HardwareInfoResult | null>(null);
  const [reducedEffects, setReducedEffects] = useState<boolean>(false);
  const [theme, setTheme] = useState<"dark" | "light">("dark");
  const [patternLabel, setPatternLabel] = useState<string>(
    "Animated 60fps Tactical Pitch"
  );
  const [pingStatus, setPingStatus] = useState<string>("Idle");
  const [stageDims, setStageDims] = useState<string>("0 x 0 @ 1.00x");

  // Sync HTML root attributes for theme & 2015 Tier-0 solid guardrail
  useEffect(() => {
    document.documentElement.dataset.theme = theme;
  }, [theme]);

  useEffect(() => {
    document.documentElement.dataset.reducedEffects = reducedEffects
      ? "true"
      : "false";
  }, [reducedEffects]);

  // Initial hardware probe from C++ host
  useEffect(() => {
    let active = true;
    rpcBridge
      .invoke<HardwareInfoResult>("system.getHardwareInfo")
      .then((info) => {
        if (!active) return;
        setHwInfo(info);
        if (info.hardware_tier === 0 || info.reduced_effects_default) {
          setReducedEffects(true);
        }
      })
      .catch(() => {
        // Ignore if host is still booting
      });

    return () => {
      active = false;
    };
  }, []);

  // Separated 60 Hz telemetry channel: updates DOM refs directly without React re-render
  useEffect(() => {
    return rpcBridge.subscribeTelemetry<PlayheadTelemetry>(
      "telemetry.playhead",
      (t) => {
        if (fpsValueRef.current) {
          fpsValueRef.current.textContent = `${t.fps.toFixed(1)} FPS`;
        }
        if (timecodeRef.current) {
          const totalSec = Math.floor(t.time_ms / 1000);
          const mins = String(Math.floor(totalSec / 60)).padStart(2, "0");
          const secs = String(totalSec % 60).padStart(2, "0");
          const ms = String(t.time_ms % 1000).padStart(3, "0");
          timecodeRef.current.textContent = `${mins}:${secs}.${ms}`;
        }
      }
    );
  }, []);

  // Track central transparent video cutout via ResizeObserver + DPR changes
  useEffect(() => {
    const el = stageRef.current;
    if (!el) return;

    const sendRect = () => {
      const rect = el.getBoundingClientRect();
      const dpr = window.devicePixelRatio || 1;
      const payload = {
        x: Math.round(rect.left),
        y: Math.round(rect.top),
        width: Math.max(1, Math.round(rect.width)),
        height: Math.max(1, Math.round(rect.height)),
        dpr,
      };
      setStageDims(`${payload.width} x ${payload.height} @ ${dpr.toFixed(2)}x`);
      void rpcBridge.invoke("viewport.setRect", payload).catch(() => {});
    };

    sendRect();
    const observer = new ResizeObserver(sendRect);
    observer.observe(el);
    window.addEventListener("resize", sendRect);

    return () => {
      observer.disconnect();
      window.removeEventListener("resize", sendRect);
    };
  }, []);

  const handlePing = useCallback(async () => {
    const t0 = performance.now();
    try {
      const res = await rpcBridge.invoke<PingResult>("system.ping", {
        client_ts_ms: Date.now(),
      });
      const rtt = (performance.now() - t0).toFixed(2);
      setPingStatus(res.pong ? `OK (${rtt} ms)` : "Unexpected reply");
    } catch (err) {
      setPingStatus(err instanceof Error ? err.message : "Ping failed");
    }
  }, []);

  const handleTogglePattern = useCallback(async () => {
    try {
      const res = await rpcBridge.invoke<ViewportToggleResult>(
        "viewport.toggleTestPattern"
      );
      setPatternLabel(res.label);
    } catch {
      // Keep previous label on error
    }
  }, []);

  const compositionLabel =
    hwInfo?.composition_mode === "child_hwnd_fallback"
      ? "Child-HWND 2015 Fallback"
      : "DirectComposition";

  const tierLabel =
    hwInfo !== null ? `Tier ${hwInfo.hardware_tier}` : "Probing...";

  return (
    <div className="flex h-full w-full flex-col bg-transparent">
      {/* Top Studio Header Bar */}
      <header className="rl-chrome-bar flex h-11 shrink-0 items-center justify-between border-b px-4">
        <div className="flex items-center gap-2.5">
          <span
            className="inline-block h-2.5 w-2.5 rounded-full"
            style={{ backgroundColor: "var(--rl-accent-indigo)" }}
          />
          <span className="text-sm font-semibold tracking-tight">
            Replaylark v2.0
          </span>
          <span
            className="rounded px-1.5 py-0.5 text-[11px] font-medium"
            style={{
              backgroundColor: "var(--rl-bg-elevated)",
              color: "var(--rl-accent-lark-pink)",
            }}
          >
            Phase 0 Bridge PoC
          </span>
        </div>

        <div className="flex items-center gap-3 text-xs">
          <span style={{ color: "var(--rl-text-secondary)" }}>
            Stage: <strong className="font-mono">{stageDims}</strong>
          </span>
          <button
            type="button"
            className="rl-btn"
            onClick={() => setTheme((prev) => (prev === "dark" ? "light" : "dark"))}
          >
            {theme === "dark" ? "Daylight Paper" : "Sumi Graphite"}
          </button>
        </div>
      </header>

      {/* Transparent Zero-Copy Video Cutout Stage */}
      <main className="relative flex-1 bg-transparent">
        <div
          ref={stageRef}
          className="h-full w-full bg-transparent"
          data-testid="viewport-cutout-stage"
        />

        {/* Floating Frosted-Glass Transport / Status Pill */}
        <div className="pointer-events-none absolute inset-x-0 bottom-5 flex justify-center px-4">
          <div className="rl-glass-pill pointer-events-auto flex flex-wrap items-center gap-3 rounded-2xl px-4 py-2.5">
            {/* Live Telemetry (Imperative DOM refs -> 0 Hz React re-renders) */}
            <div className="flex items-center gap-2 border-r pr-3" style={{ borderColor: "var(--rl-border-subtle)" }}>
              <span
                className="inline-block h-2 w-2 rounded-full"
                style={{ backgroundColor: "var(--rl-status-ok)" }}
              />
              <span
                ref={fpsValueRef}
                className="font-mono text-xs font-semibold tabular-nums"
              >
                60.0 FPS
              </span>
              <span
                ref={timecodeRef}
                className="font-mono text-xs tabular-nums"
                style={{ color: "var(--rl-text-secondary)" }}
              >
                00:00.000
              </span>
            </div>

            {/* Hardware Tier & Composition Mode Badges */}
            <div className="flex items-center gap-2 border-r pr-3 text-xs" style={{ borderColor: "var(--rl-border-subtle)" }}>
              <span
                className="rounded px-2 py-0.5 font-semibold"
                style={{
                  backgroundColor: "var(--rl-bg-elevated)",
                  color:
                    hwInfo?.hardware_tier === 0
                      ? "var(--rl-status-warn)"
                      : "var(--rl-accent-lark-pink)",
                }}
              >
                {tierLabel}
              </span>
              <span style={{ color: "var(--rl-text-secondary)" }}>
                {compositionLabel}
              </span>
            </div>

            {/* Phase 0 Controls */}
            <div className="flex flex-wrap items-center gap-2">
              <button
                type="button"
                className="rl-btn rl-btn-primary"
                onClick={() => void handlePing()}
              >
                Ping C++ Core
              </button>
              <button
                type="button"
                className="rl-btn"
                onClick={() => setReducedEffects((prev) => !prev)}
              >
                {reducedEffects
                  ? "Tier-0 Solid: ON"
                  : "Toggle Tier-0 Solid Mode"}
              </button>
              <button
                type="button"
                className="rl-btn"
                onClick={() => void handleTogglePattern()}
              >
                {patternLabel === "Animated 60fps Tactical Pitch"
                  ? "Load Demo Pattern"
                  : "Load Tactical Pitch"}
              </button>
            </div>

            {/* Ping Readout */}
            <span
              className="font-mono text-[11px]"
              style={{ color: "var(--rl-text-muted)" }}
            >
              RPC: {pingStatus}
            </span>
          </div>
        </div>
      </main>
    </div>
  );
}

export default App;
