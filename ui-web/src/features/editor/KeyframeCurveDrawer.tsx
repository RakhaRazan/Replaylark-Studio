import { useMemo, useRef, useState } from "react";
import type { KeyframeInterpMode, KeyframeItem } from "../../bridge/rpc";
import { useI18n } from "../../i18n/useI18n";

const TICKS_PER_MS = 90;

export interface KeyframeCurveDrawerProps {
  clipStartMs: number;
  clipDurationMs: number;
  minVal: number;
  maxVal: number;
  keyframes: KeyframeItem[];
  onSeekTimelineMs: (timelineMs: number) => void;
  onUpsertKeyframe: (kf: {
    timeMs: number;
    value: number;
    interp: KeyframeInterpMode;
    outTangentX: number;
    outTangentY: number;
    inTangentX: number;
    inTangentY: number;
  }) => void;
  onDeleteKeyframe: (timeMs: number) => void;
}

interface EasingPreset {
  id: string;
  labelKey: string;
  interp: KeyframeInterpMode;
  outX: number;
  outY: number;
  inX: number;
  inY: number;
}

const EASING_PRESETS: EasingPreset[] = [
  { id: "linear", labelKey: "effects_e3.ease_linear", interp: "linear", outX: 0.33, outY: 0, inX: 0.67, inY: 0 },
  { id: "hold", labelKey: "effects_e3.ease_hold", interp: "hold", outX: 0.33, outY: 0, inX: 0.67, inY: 0 },
  { id: "smooth", labelKey: "effects_e3.ease_smooth", interp: "monotonic_hermite", outX: 0.33, outY: 0, inX: 0.67, inY: 0 },
  { id: "ease_in", labelKey: "effects_e3.ease_in", interp: "cubic_bezier", outX: 0.42, outY: 0, inX: 1.0, inY: 0 },
  { id: "ease_out", labelKey: "effects_e3.ease_out", interp: "cubic_bezier", outX: 0.0, outY: 0, inX: 0.58, inY: 0 },
  { id: "ease_in_out", labelKey: "effects_e3.ease_in_out", interp: "cubic_bezier", outX: 0.42, outY: 0, inX: 0.58, inY: 0 },
];

function evalSegmentBezier(
  u: number,
  y0: number,
  y1: number,
  x1: number,
  dy1: number,
  x2: number,
  dy2: number
): number {
  const c = 3 * x1;
  const b = 3 * (x2 - x1) - c;
  const a = 1 - c - b;
  let lo = 0;
  let hi = 1;
  let s = u;
  for (let i = 0; i < 4; i++) {
    const x = ((a * s + b) * s + c) * s;
    const err = x - u;
    if (Math.abs(err) < 1e-6) break;
    if (err < 0) lo = s;
    else hi = s;
    const dx = (3 * a * s + 2 * b) * s + c;
    if (Math.abs(dx) > 1e-5) {
      const ns = s - err / dx;
      s = ns > lo && ns < hi ? ns : 0.5 * (lo + hi);
    } else {
      s = 0.5 * (lo + hi);
    }
  }
  const inv = 1 - s;
  return (
    inv * inv * inv * y0 +
    3 * inv * inv * s * (y0 + dy1) +
    3 * inv * s * s * (y1 + dy2) +
    s * s * s * y1
  );
}

export function KeyframeCurveDrawer({
  clipStartMs,
  clipDurationMs,
  minVal,
  maxVal,
  keyframes,
  onSeekTimelineMs,
  onUpsertKeyframe,
  onDeleteKeyframe,
}: KeyframeCurveDrawerProps) {
  const { t } = useI18n();
  const [graphOpen, setGraphOpen] = useState(false);
  const [selectedIdx, setSelectedIdx] = useState<number>(0);
  const svgRef = useRef<SVGSVGElement | null>(null);
  const [dragHandle, setDragHandle] = useState<null | {
    kind: "out" | "in";
    segIdx: number;
  }>(null);

  const sorted = useMemo(
    () => [...keyframes].sort((a, b) => a.ticks - b.ticks),
    [keyframes]
  );

  const safeDurMs = Math.max(100, clipDurationMs);
  const safeSpan = Math.max(1e-4, maxVal - minVal);
  const activeIdx = Math.min(selectedIdx, Math.max(0, sorted.length - 1));
  const activeKf = sorted[activeIdx] ?? null;

  const W = 228;
  const H = 92;
  const PAD_X = 10;
  const PAD_Y = 10;
  const innerW = W - PAD_X * 2;
  const innerH = H - PAD_Y * 2;

  const toX = (ticks: number) => {
    const ms = ticks / TICKS_PER_MS;
    const norm = Math.max(0, Math.min(1, ms / safeDurMs));
    return PAD_X + norm * innerW;
  };
  const toY = (val: number) => {
    const norm = Math.max(0, Math.min(1, (val - minVal) / safeSpan));
    return PAD_Y + (1 - norm) * innerH;
  };

  // Build SVG polyline path honoring outgoing k0.interp (zero midpoint jump!)
  const curvePath = useMemo(() => {
    const mapX = (ticks: number) => {
      const ms = ticks / TICKS_PER_MS;
      const norm = Math.max(0, Math.min(1, ms / safeDurMs));
      return PAD_X + norm * innerW;
    };
    const mapY = (val: number) => {
      const norm = Math.max(0, Math.min(1, (val - minVal) / safeSpan));
      return PAD_Y + (1 - norm) * innerH;
    };
    if (sorted.length === 0) return "";
    if (sorted.length === 1) {
      const y = mapY(sorted[0].value);
      return `M ${PAD_X} ${y.toFixed(1)} L ${W - PAD_X} ${y.toFixed(1)}`;
    }
    const pts: string[] = [];
    const firstX = mapX(sorted[0].ticks);
    const firstY = mapY(sorted[0].value);
    pts.push(`M ${PAD_X} ${firstY.toFixed(1)} L ${firstX.toFixed(1)} ${firstY.toFixed(1)}`);

    for (let i = 0; i < sorted.length - 1; i++) {
      const k0 = sorted[i];
      const k1 = sorted[i + 1];
      const x0 = mapX(k0.ticks);
      const x1 = mapX(k1.ticks);
      const y0 = mapY(k0.value);
      const y1 = mapY(k1.value);

      if (k0.interp === "hold") {
        pts.push(`L ${x1.toFixed(1)} ${y0.toFixed(1)} L ${x1.toFixed(1)} ${y1.toFixed(1)}`);
      } else if (k0.interp === "linear") {
        pts.push(`L ${x1.toFixed(1)} ${y1.toFixed(1)}`);
      } else if (k0.interp === "cubic_bezier") {
        const steps = 14;
        for (let s = 1; s <= steps; s++) {
          const u = s / steps;
          const v = evalSegmentBezier(
            u,
            k0.value,
            k1.value,
            Math.max(0, Math.min(1, k0.outTangentX)),
            k0.outTangentY,
            Math.max(0, Math.min(1, k1.inTangentX)),
            k1.inTangentY
          );
          const px = x0 + (x1 - x0) * u;
          const py = mapY(v);
          pts.push(`L ${px.toFixed(1)} ${py.toFixed(1)}`);
        }
      } else {
        // Monotonic Hermite preview (Fritsch-Carlson smoothstep approximation)
        const steps = 12;
        for (let s = 1; s <= steps; s++) {
          const u = s / steps;
          const smooth = u * u * (3 - 2 * u);
          const v = k0.value + (k1.value - k0.value) * smooth;
          const px = x0 + (x1 - x0) * u;
          const py = mapY(v);
          pts.push(`L ${px.toFixed(1)} ${py.toFixed(1)}`);
        }
      }
    }

    const lastY = mapY(sorted[sorted.length - 1].value);
    pts.push(`L ${W - PAD_X} ${lastY.toFixed(1)}`);
    return pts.join(" ");
  }, [sorted, safeDurMs, minVal, safeSpan, innerW, innerH]);

  const handleSvgPointerMove = (e: React.PointerEvent<SVGSVGElement>) => {
    if (!dragHandle || !svgRef.current) return;
    const rect = svgRef.current.getBoundingClientRect();
    const px = ((e.clientX - rect.left) / rect.width) * W;
    const py = ((e.clientY - rect.top) / rect.height) * H;
    const k0 = sorted[dragHandle.segIdx];
    const k1 = sorted[dragHandle.segIdx + 1];
    if (!k0 || !k1) return;

    const x0 = toX(k0.ticks);
    const x1 = toX(k1.ticks);
    const segW = Math.max(1, x1 - x0);
    const normX = Math.max(0, Math.min(1, (px - x0) / segW));
    const valAtY = minVal + (1 - Math.max(0, Math.min(1, (py - PAD_Y) / innerH))) * safeSpan;

    if (dragHandle.kind === "out") {
      onUpsertKeyframe({
        timeMs: Math.round(k0.ticks / TICKS_PER_MS),
        value: k0.value,
        interp: "cubic_bezier",
        outTangentX: normX,
        outTangentY: valAtY - k0.value,
        inTangentX: k0.inTangentX,
        inTangentY: k0.inTangentY,
      });
    } else {
      onUpsertKeyframe({
        timeMs: Math.round(k1.ticks / TICKS_PER_MS),
        value: k1.value,
        interp: k1.interp,
        outTangentX: k1.outTangentX,
        outTangentY: k1.outTangentY,
        inTangentX: normX,
        inTangentY: valAtY - k1.value,
      });
    }
  };

  return (
    <div className="mt-1 space-y-1.5 rounded-md border border-(--rl-border-subtle) bg-(--rl-bg-surface) p-1.5">
      {/* Compact single-row inline keyframe scrubber */}
      <div className="flex items-center gap-1.5">
        <div className="relative h-4 flex-1 rounded bg-(--rl-bg-elevated)">
          <div className="absolute inset-x-1 top-1/2 h-px -translate-y-1/2 bg-(--rl-border-strong)" />
          {sorted.map((kf, idx) => {
            const ms = kf.ticks / TICKS_PER_MS;
            const pct = Math.max(2, Math.min(98, (ms / safeDurMs) * 100));
            const isSel = idx === activeIdx;
            return (
              <button
                key={`${kf.ticks}_${idx}`}
                type="button"
                title={`${Math.round(ms)} ms (${kf.value.toFixed(2)}) - ${t("effects_e3.alt_click_delete")}`}
                aria-label={`${Math.round(ms)} ms`}
                style={{ left: `${pct}%` }}
                onClick={(e) => {
                  e.stopPropagation();
                  if (e.altKey) {
                    onDeleteKeyframe(Math.round(ms));
                    return;
                  }
                  setSelectedIdx(idx);
                  onSeekTimelineMs(clipStartMs + Math.round(ms));
                }}
                className={`absolute top-1/2 h-2.5 w-2.5 -translate-x-1/2 -translate-y-1/2 rotate-45 cursor-pointer border transition-transform hover:scale-125 ${
                  isSel
                    ? "border-(--rl-text-primary) bg-(--rl-accent)"
                    : "border-(--rl-accent) bg-(--rl-bg-surface)"
                }`}
              />
            );
          })}
        </div>
        <button
          type="button"
          onClick={() => setGraphOpen((v) => !v)}
          title={t("effects_e3.toggle_curve_graph")}
          aria-label={t("effects_e3.toggle_curve_graph")}
          className="rl-btn rl-btn-ghost px-1.5 py-0.5 text-[10px]"
        >
          {graphOpen ? t("effects_e3.hide_curve") : t("effects_e3.show_curve")}
        </button>
      </div>

      {/* Expandable SVG Curve Graph with Bezier handles & Easing Preset Pills */}
      {graphOpen && (
        <div className="space-y-1.5">
          <svg
            ref={svgRef}
            viewBox={`0 0 ${W} ${H}`}
            className="h-24 w-full select-none rounded border border-(--rl-border-subtle) bg-(--rl-bg-elevated)"
            onPointerMove={handleSvgPointerMove}
            onPointerUp={() => setDragHandle(null)}
            onPointerLeave={() => setDragHandle(null)}
          >
            {/* Subtle horizontal guide lines */}
            <line
              x1={PAD_X}
              y1={PAD_Y + innerH * 0.5}
              x2={W - PAD_X}
              y2={PAD_Y + innerH * 0.5}
              stroke="var(--rl-border-subtle)"
              strokeDasharray="3 3"
              strokeWidth={1}
            />
            {curvePath && (
              <path
                d={curvePath}
                fill="none"
                stroke="var(--rl-accent)"
                strokeWidth={1.75}
              />
            )}

            {/* Draggable Cubic Bezier tangent handles for active segment */}
            {activeKf &&
              activeKf.interp === "cubic_bezier" &&
              activeIdx < sorted.length - 1 &&
              (() => {
                const k0 = activeKf;
                const k1 = sorted[activeIdx + 1];
                const x0 = toX(k0.ticks);
                const y0 = toY(k0.value);
                const x1 = toX(k1.ticks);
                const y1 = toY(k1.value);
                const hx1 = x0 + (x1 - x0) * Math.max(0, Math.min(1, k0.outTangentX));
                const hy1 = toY(k0.value + k0.outTangentY);
                const hx2 = x0 + (x1 - x0) * Math.max(0, Math.min(1, k1.inTangentX));
                const hy2 = toY(k1.value + k1.inTangentY);
                return (
                  <g>
                    <line x1={x0} y1={y0} x2={hx1} y2={hy1} stroke="var(--rl-text-muted)" strokeWidth={1} />
                    <circle
                      cx={hx1}
                      cy={hy1}
                      r={4}
                      fill="var(--rl-accent-text)"
                      className="cursor-grab"
                      onPointerDown={(e) => {
                        e.stopPropagation();
                        setDragHandle({ kind: "out", segIdx: activeIdx });
                      }}
                    />
                    <line x1={x1} y1={y1} x2={hx2} y2={hy2} stroke="var(--rl-text-muted)" strokeWidth={1} />
                    <circle
                      cx={hx2}
                      cy={hy2}
                      r={4}
                      fill="var(--rl-accent-text)"
                      className="cursor-grab"
                      onPointerDown={(e) => {
                        e.stopPropagation();
                        setDragHandle({ kind: "in", segIdx: activeIdx });
                      }}
                    />
                  </g>
                );
              })()}

            {/* Keyframe diamonds */}
            {sorted.map((kf, idx) => {
              const cx = toX(kf.ticks);
              const cy = toY(kf.value);
              const isSel = idx === activeIdx;
              return (
                <rect
                  key={`pt_${kf.ticks}_${idx}`}
                  x={cx - 3.5}
                  y={cy - 3.5}
                  width={7}
                  height={7}
                  transform={`rotate(45 ${cx} ${cy})`}
                  fill={isSel ? "var(--rl-accent)" : "var(--rl-bg-surface)"}
                  stroke="var(--rl-text-primary)"
                  strokeWidth={1}
                  className="cursor-pointer"
                  onClick={(e) => {
                    e.stopPropagation();
                    if (e.altKey) {
                      onDeleteKeyframe(Math.round(kf.ticks / TICKS_PER_MS));
                    } else {
                      setSelectedIdx(idx);
                      onSeekTimelineMs(clipStartMs + Math.round(kf.ticks / TICKS_PER_MS));
                    }
                  }}
                />
              );
            })}
          </svg>

          {/* Quick Easing Preset Pills */}
          {activeKf && (
            <div className="flex flex-wrap gap-1">
              {EASING_PRESETS.map((preset) => {
                const isActive =
                  activeKf.interp === preset.interp &&
                  (preset.interp !== "cubic_bezier" ||
                    (Math.abs(activeKf.outTangentX - preset.outX) < 0.08 &&
                      Math.abs(activeKf.inTangentX - preset.inX) < 0.08));
                return (
                  <button
                    key={preset.id}
                    type="button"
                    onClick={() =>
                      onUpsertKeyframe({
                        timeMs: Math.round(activeKf.ticks / TICKS_PER_MS),
                        value: activeKf.value,
                        interp: preset.interp,
                        outTangentX: preset.outX,
                        outTangentY: preset.outY,
                        inTangentX: preset.inX,
                        inTangentY: preset.inY,
                      })
                    }
                    className={`cursor-pointer rounded px-1.5 py-0.5 text-[10px] font-medium transition-colors ${
                      isActive
                        ? "bg-(--rl-accent) text-white"
                        : "bg-(--rl-bg-elevated) text-(--rl-text-secondary) hover:text-(--rl-text-primary)"
                    }`}
                  >
                    {t(preset.labelKey)}
                  </button>
                );
              })}
            </div>
          )}
        </div>
      )}
    </div>
  );
}
