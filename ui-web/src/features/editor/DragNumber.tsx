import { useRef, useState } from "react";

export interface DragNumberProps {
  value: number;
  min: number;
  max: number;
  step?: number;
  defaultValue?: number;
  unit?: string;
  precision?: number;
  ariaLabel?: string;
  onChange: (next: number) => void;
  onCommit?: (finalVal: number) => void;
}

function clampVal(v: number, min: number, max: number): number {
  return Math.max(min, Math.min(max, v));
}

export function DragNumber({
  value,
  min,
  max,
  step = 0.01,
  defaultValue,
  unit = "",
  precision,
  ariaLabel,
  onChange,
  onCommit,
}: DragNumberProps) {
  const [editing, setEditing] = useState(false);
  const [draft, setDraft] = useState("");
  const dragRef = useRef<{
    pointerId: number;
    startX: number;
    startVal: number;
    moved: boolean;
    lastVal: number;
  } | null>(null);

  const dec =
    precision ??
    (step >= 1 ? 0 : step >= 0.1 ? 1 : step >= 0.01 ? 2 : 3);

  const formatVal = (v: number) => {
    const fixed = Number.isFinite(v) ? v.toFixed(dec) : "0";
    return unit ? `${fixed} ${unit}` : fixed;
  };

  if (editing) {
    return (
      <input
        type="number"
        aria-label={ariaLabel}
        autoFocus
        value={draft}
        min={min}
        max={max}
        step={step}
        onChange={(e) => setDraft(e.target.value)}
        onBlur={() => {
          const parsed = Number(draft);
          if (Number.isFinite(parsed)) {
            const clamped = clampVal(parsed, min, max);
            onChange(clamped);
            onCommit?.(clamped);
          }
          setEditing(false);
        }}
        onKeyDown={(e) => {
          if (e.key === "Enter") {
            const parsed = Number(draft);
            if (Number.isFinite(parsed)) {
              const clamped = clampVal(parsed, min, max);
              onChange(clamped);
              onCommit?.(clamped);
            }
            setEditing(false);
          } else if (e.key === "Escape") {
            setEditing(false);
          }
        }}
        className="w-18 rounded border border-(--rl-accent) bg-(--rl-bg-surface) px-1.5 py-0.5 text-right font-mono text-[11px] text-(--rl-text-primary) tabular-nums outline-none"
      />
    );
  }

  return (
    <button
      type="button"
      aria-label={ariaLabel}
      title={ariaLabel}
      onDoubleClick={(e) => {
        e.stopPropagation();
        if (defaultValue !== undefined) {
          const clamped = clampVal(defaultValue, min, max);
          onChange(clamped);
          onCommit?.(clamped);
        }
      }}
      onPointerDown={(e) => {
        if (e.button !== 0) return;
        e.currentTarget.setPointerCapture(e.pointerId);
        dragRef.current = {
          pointerId: e.pointerId,
          startX: e.clientX,
          startVal: value,
          moved: false,
          lastVal: value,
        };
      }}
      onPointerMove={(e) => {
        const st = dragRef.current;
        if (!st || st.pointerId !== e.pointerId) return;
        const dx = e.clientX - st.startX;
        if (!st.moved && Math.abs(dx) < 3) return;
        st.moved = true;
        const scale = e.shiftKey ? 0.1 : 1.0;
        const delta = dx * step * scale;
        const next = clampVal(
          Math.round((st.startVal + delta) / (step * scale)) * (step * scale),
          min,
          max
        );
        if (Math.abs(next - st.lastVal) > 1e-6) {
          st.lastVal = next;
          onChange(next);
        }
      }}
      onPointerUp={(e) => {
        const st = dragRef.current;
        if (!st || st.pointerId !== e.pointerId) return;
        dragRef.current = null;
        if (e.currentTarget.hasPointerCapture(e.pointerId)) {
          e.currentTarget.releasePointerCapture(e.pointerId);
        }
        if (!st.moved) {
          setDraft(Number.isFinite(value) ? value.toFixed(dec) : "0");
          setEditing(true);
        } else {
          onCommit?.(st.lastVal);
        }
      }}
      className="min-w-16 cursor-ew-resize select-none rounded border border-(--rl-border-subtle) bg-(--rl-bg-surface) px-1.5 py-0.5 text-right font-mono text-[11px] text-(--rl-text-primary) tabular-nums transition-colors hover:border-(--rl-accent)"
    >
      {formatVal(value)}
    </button>
  );
}
