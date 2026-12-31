import { useCallback, useEffect, useRef, useState } from "react";
import { useI18n } from "../../i18n/useI18n";

export const BROADCAST_SWATCHES = [
  { hex: "#FACC15", name: "Neon Yellow" },
  { hex: "#F8B4CB", name: "Lark Pink" },
  { hex: "#5B4CE6", name: "Royal Indigo" },
  { hex: "#22D3EE", name: "Electric Cyan" },
  { hex: "#EF4444", name: "Signal Red" },
  { hex: "#FFFFFF", name: "Pure White" },
  { hex: "#0F1012", name: "Pitch Black" },
  { hex: "#F97316", name: "Bright Orange" },
  { hex: "#10B981", name: "Emerald" },
  { hex: "#84CC16", name: "Lime" },
  { hex: "#38BDF8", name: "Sky Blue" },
  { hex: "#E879F9", name: "Magenta" },
  { hex: "#FBBF24", name: "Gold" },
  { hex: "#A855F7", name: "Vivid Violet" },
  { hex: "#FB7185", name: "Coral Rose" },
  { hex: "#14B8A6", name: "Broadcast Teal" },
  { hex: "#94A3B8", name: "Slate Silver" },
  { hex: "#1E293B", name: "Deep Navy" },
] as const;

const RECENT_STORAGE_KEY = "replaylark_recent_colors_v1";
const MAX_RECENT = 8;

interface Hsva {
  h: number; // 0..360
  s: number; // 0..1
  v: number; // 0..1
  a: number; // 0..1
}

function clamp(v: number, lo: number, hi: number): number {
  return Math.max(lo, Math.min(hi, v));
}

function rgbToHsv(r: number, g: number, b: number): { h: number; s: number; v: number } {
  const rn = r / 255;
  const gn = g / 255;
  const bn = b / 255;
  const max = Math.max(rn, gn, bn);
  const min = Math.min(rn, gn, bn);
  const d = max - min;
  let h = 0;
  if (d > 1e-6) {
    if (max === rn) h = 60 * (((gn - bn) / d) % 6);
    else if (max === gn) h = 60 * ((bn - rn) / d + 2);
    else h = 60 * ((rn - gn) / d + 4);
  }
  if (h < 0) h += 360;
  const s = max > 1e-6 ? d / max : 0;
  return { h, s, v: max };
}

function hsvToRgb(h: number, s: number, v: number): { r: number; g: number; b: number } {
  const hh = ((h % 360) + 360) % 360;
  const c = v * s;
  const x = c * (1 - Math.abs(((hh / 60) % 2) - 1));
  const m = v - c;
  let r1 = 0;
  let g1 = 0;
  let b1 = 0;
  if (hh < 60) [r1, g1, b1] = [c, x, 0];
  else if (hh < 120) [r1, g1, b1] = [x, c, 0];
  else if (hh < 180) [r1, g1, b1] = [0, c, x];
  else if (hh < 240) [r1, g1, b1] = [0, x, c];
  else if (hh < 300) [r1, g1, b1] = [x, 0, c];
  else [r1, g1, b1] = [c, 0, x];
  return {
    r: Math.round((r1 + m) * 255),
    g: Math.round((g1 + m) * 255),
    b: Math.round((b1 + m) * 255),
  };
}

function byteToHex(n: number): string {
  return clamp(Math.round(n), 0, 255).toString(16).padStart(2, "0").toUpperCase();
}

function parseHexToHsva(hex: string, fallbackAlpha: number): Hsva {
  const clean = hex.trim().replace(/^#/, "");
  if (/^[0-9a-fA-F]{6}$/.test(clean)) {
    const r = parseInt(clean.slice(0, 2), 16);
    const g = parseInt(clean.slice(2, 4), 16);
    const b = parseInt(clean.slice(4, 6), 16);
    return { ...rgbToHsv(r, g, b), a: clamp(fallbackAlpha, 0, 1) };
  }
  if (/^[0-9a-fA-F]{8}$/.test(clean)) {
    const r = parseInt(clean.slice(0, 2), 16);
    const g = parseInt(clean.slice(2, 4), 16);
    const b = parseInt(clean.slice(4, 6), 16);
    const a = parseInt(clean.slice(6, 8), 16) / 255;
    return { ...rgbToHsv(r, g, b), a: clamp(a, 0, 1) };
  }
  return { h: 246, s: 0.67, v: 0.9, a: clamp(fallbackAlpha, 0, 1) };
}

function loadRecentColors(): string[] {
  try {
    const raw = localStorage.getItem(RECENT_STORAGE_KEY);
    if (!raw) return [];
    const arr = JSON.parse(raw);
    if (Array.isArray(arr)) {
      return arr
        .filter((x): x is string => typeof x === "string" && /^#[0-9a-fA-F]{6}([0-9a-fA-F]{2})?$/.test(x))
        .slice(0, MAX_RECENT);
    }
  } catch {
    // Ignore storage errors
  }
  return [];
}

function saveRecentColor(hex: string): string[] {
  const upper = hex.toUpperCase();
  const prev = loadRecentColors().filter((c) => c.toUpperCase() !== upper);
  const next = [upper, ...prev].slice(0, MAX_RECENT);
  try {
    localStorage.setItem(RECENT_STORAGE_KEY, JSON.stringify(next));
  } catch {
    // Ignore storage errors
  }
  return next;
}

interface EyeDropperCtor {
  new (): { open: () => Promise<{ sRGBHex: string }> };
}

export interface ProColorPickerProps {
  color: string;
  alpha?: number;
  showAlpha?: boolean;
  compact?: boolean;
  onChange: (hex: string, alpha: number) => void;
  onClose?: () => void;
}

export function ProColorPicker({
  color,
  alpha = 1,
  showAlpha = true,
  compact = false,
  onChange,
  onClose,
}: ProColorPickerProps) {
  const { t } = useI18n();
  const [hsva, setHsva] = useState<Hsva>(() => parseHexToHsva(color, alpha));
  const [hexDraft, setHexDraft] = useState<string>(() => {
    const c = color.trim().toUpperCase();
    return c.startsWith("#") ? c : `#${c}`;
  });
  const [recentColors, setRecentColors] = useState<string[]>(() => loadRecentColors());

  const svRef = useRef<HTMLDivElement | null>(null);
  const hueRef = useRef<HTMLDivElement | null>(null);
  const alphaRef = useRef<HTMLDivElement | null>(null);
  const draggingRef = useRef<"sv" | "hue" | "alpha" | null>(null);

  const hasEyeDropper =
    typeof window !== "undefined" &&
    "EyeDropper" in window &&
    typeof (window as unknown as { EyeDropper?: EyeDropperCtor }).EyeDropper === "function";

  // Sync external color/alpha changes when not actively dragging
  useEffect(() => {
    if (draggingRef.current) return;
    const parsed = parseHexToHsva(color, alpha);
    setHsva(parsed);
    const rgb = hsvToRgb(parsed.h, parsed.s, parsed.v);
    const baseHex = `#${byteToHex(rgb.r)}${byteToHex(rgb.g)}${byteToHex(rgb.b)}`;
    setHexDraft(
      showAlpha && parsed.a < 0.995
        ? `${baseHex}${byteToHex(parsed.a * 255)}`
        : baseHex
    );
  }, [color, alpha, showAlpha]);

  const emitHsva = useCallback(
    (next: Hsva, recordRecent = false) => {
      setHsva(next);
      const rgb = hsvToRgb(next.h, next.s, next.v);
      const hex6 = `#${byteToHex(rgb.r)}${byteToHex(rgb.g)}${byteToHex(rgb.b)}`;
      const displayHex =
        showAlpha && next.a < 0.995
          ? `${hex6}${byteToHex(next.a * 255)}`
          : hex6;
      setHexDraft(displayHex);
      onChange(hex6, Number(next.a.toFixed(2)));
      if (recordRecent) {
        setRecentColors(saveRecentColor(hex6));
      }
    },
    [onChange, showAlpha]
  );

  const updateSvFromClient = (clientX: number, clientY: number) => {
    const el = svRef.current;
    if (!el) return;
    const r = el.getBoundingClientRect();
    const s = clamp((clientX - r.left) / Math.max(1, r.width), 0, 1);
    const v = clamp(1 - (clientY - r.top) / Math.max(1, r.height), 0, 1);
    emitHsva({ ...hsva, s, v });
  };

  const updateHueFromClient = (clientX: number) => {
    const el = hueRef.current;
    if (!el) return;
    const r = el.getBoundingClientRect();
    const h = clamp((clientX - r.left) / Math.max(1, r.width), 0, 1) * 360;
    emitHsva({ ...hsva, h });
  };

  const updateAlphaFromClient = (clientX: number) => {
    const el = alphaRef.current;
    if (!el) return;
    const r = el.getBoundingClientRect();
    const a = clamp((clientX - r.left) / Math.max(1, r.width), 0, 1);
    emitHsva({ ...hsva, a });
  };

  const commitHexDraft = () => {
    const clean = hexDraft.trim().replace(/^#/, "");
    if (/^[0-9a-fA-F]{6}$/.test(clean) || /^[0-9a-fA-F]{8}$/.test(clean)) {
      const parsed = parseHexToHsva(`#${clean}`, hsva.a);
      emitHsva(parsed, true);
    } else {
      const rgb = hsvToRgb(hsva.h, hsva.s, hsva.v);
      setHexDraft(`#${byteToHex(rgb.r)}${byteToHex(rgb.g)}${byteToHex(rgb.b)}`);
    }
  };

  const handleEyeDropper = async () => {
    if (!hasEyeDropper) return;
    try {
      const Ctor = (window as unknown as { EyeDropper: EyeDropperCtor }).EyeDropper;
      const dropper = new Ctor();
      const res = await dropper.open();
      if (res?.sRGBHex) {
        const parsed = parseHexToHsva(res.sRGBHex, hsva.a);
        emitHsva(parsed, true);
      }
    } catch {
      // User canceled eyedropper
    }
  };

  const rgb = hsvToRgb(hsva.h, hsva.s, hsva.v);
  const pureHueRgb = hsvToRgb(hsva.h, 1, 1);
  const pureHueCss = `rgb(${pureHueRgb.r}, ${pureHueRgb.g}, ${pureHueRgb.b})`;
  const currentHex6 = `#${byteToHex(rgb.r)}${byteToHex(rgb.g)}${byteToHex(rgb.b)}`;

  return (
    <div
      className={`space-y-2.5 rounded-xl border border-(--rl-border-strong) bg-(--rl-bg-surface) p-2.5 text-xs shadow-xl ${
        compact ? "w-60" : "w-full"
      }`}
      onPointerDown={(e) => e.stopPropagation()}
    >
      {/* Header */}
      <div className="flex items-center justify-between gap-2">
        <span className="text-[11px] font-bold text-(--rl-text-primary)">
          {t("color_picker.title")}
        </span>
        <div className="flex items-center gap-1">
          {hasEyeDropper && (
            <button
              type="button"
              onClick={() => void handleEyeDropper()}
              title={t("color_picker.eyedropper")}
              aria-label={t("color_picker.eyedropper")}
              className="rl-btn rl-btn-ghost flex items-center gap-1 px-1.5 py-0.5 text-[10px]"
            >
              <svg className="h-3.5 w-3.5" viewBox="0 0 24 24" fill="none" stroke="currentColor" strokeWidth="2">
                <path d="m2 22 1-1h3l9-9" />
                <path d="M3 21v-3l9-9" />
                <path d="m15 6 3.4-3.4a2.1 2.1 0 1 1 3 3L18 9l.4.4a2.1 2.1 0 1 1-3 3l-3.8-3.8a2.1 2.1 0 1 1 3-3l.4.4Z" />
              </svg>
              <span>{t("color_picker.pick")}</span>
            </button>
          )}
          {onClose && (
            <button
              type="button"
              onClick={onClose}
              aria-label={t("common.close")}
              className="rl-btn rl-btn-ghost px-1.5 py-0.5 text-[10px]"
            >
              x
            </button>
          )}
        </div>
      </div>

      {/* 2D Saturation / Value Square */}
      <div
        ref={svRef}
        className={`relative w-full cursor-crosshair overflow-hidden rounded-lg border border-(--rl-border-strong) select-none ${
          compact ? "h-28" : "h-32"
        }`}
        style={{ backgroundColor: pureHueCss }}
        onPointerDown={(e) => {
          e.currentTarget.setPointerCapture(e.pointerId);
          draggingRef.current = "sv";
          updateSvFromClient(e.clientX, e.clientY);
        }}
        onPointerMove={(e) => {
          if (draggingRef.current === "sv") {
            updateSvFromClient(e.clientX, e.clientY);
          }
        }}
        onPointerUp={(e) => {
          if (draggingRef.current === "sv") {
            draggingRef.current = null;
            try {
              e.currentTarget.releasePointerCapture(e.pointerId);
            } catch {
              // Ignore
            }
            setRecentColors(saveRecentColor(currentHex6));
          }
        }}
      >
        <div
          className="pointer-events-none absolute inset-0"
          style={{
            background: "linear-gradient(to right, #ffffff, rgba(255,255,255,0))",
          }}
        />
        <div
          className="pointer-events-none absolute inset-0"
          style={{
            background: "linear-gradient(to top, #000000, rgba(0,0,0,0))",
          }}
        />
        <div
          className="pointer-events-none absolute h-3.5 w-3.5 -translate-x-1/2 -translate-y-1/2 rounded-full border-2 border-white shadow"
          style={{
            left: `${(hsva.s * 100).toFixed(2)}%`,
            top: `${((1 - hsva.v) * 100).toFixed(2)}%`,
            backgroundColor: currentHex6,
            boxShadow: "0 0 0 1px rgba(0,0,0,0.65)",
          }}
        />
      </div>

      {/* Hue Rainbow Bar */}
      <div
        ref={hueRef}
        className="relative h-3.5 w-full cursor-ew-resize rounded-full border border-(--rl-border-strong) select-none"
        style={{
          background:
            "linear-gradient(to right, #ff0000 0%, #ffff00 17%, #00ff00 33%, #00ffff 50%, #0000ff 67%, #ff00ff 83%, #ff0000 100%)",
        }}
        onPointerDown={(e) => {
          e.currentTarget.setPointerCapture(e.pointerId);
          draggingRef.current = "hue";
          updateHueFromClient(e.clientX);
        }}
        onPointerMove={(e) => {
          if (draggingRef.current === "hue") {
            updateHueFromClient(e.clientX);
          }
        }}
        onPointerUp={(e) => {
          if (draggingRef.current === "hue") {
            draggingRef.current = null;
            try {
              e.currentTarget.releasePointerCapture(e.pointerId);
            } catch {
              // Ignore
            }
          }
        }}
      >
        <div
          className="pointer-events-none absolute top-1/2 h-4 w-4 -translate-x-1/2 -translate-y-1/2 rounded-full border-2 border-white shadow"
          style={{
            left: `${((hsva.h / 360) * 100).toFixed(2)}%`,
            backgroundColor: pureHueCss,
            boxShadow: "0 0 0 1px rgba(0,0,0,0.65)",
          }}
        />
      </div>

      {/* Alpha Checkerboard Slider */}
      {showAlpha && (
        <div className="space-y-1">
          <div className="flex items-center justify-between text-[10px] text-(--rl-text-secondary)">
            <span>{t("color_picker.alpha")}</span>
            <span className="font-mono tabular-nums">{Math.round(hsva.a * 100)}%</span>
          </div>
          <div
            ref={alphaRef}
            className="relative h-3.5 w-full cursor-ew-resize overflow-hidden rounded-full border border-(--rl-border-strong) select-none"
            style={{
              backgroundImage:
                "repeating-conic-gradient(#52525b 0% 25%, #27272a 0% 50%)",
              backgroundSize: "8px 8px",
            }}
            onPointerDown={(e) => {
              e.currentTarget.setPointerCapture(e.pointerId);
              draggingRef.current = "alpha";
              updateAlphaFromClient(e.clientX);
            }}
            onPointerMove={(e) => {
              if (draggingRef.current === "alpha") {
                updateAlphaFromClient(e.clientX);
              }
            }}
            onPointerUp={(e) => {
              if (draggingRef.current === "alpha") {
                draggingRef.current = null;
                try {
                  e.currentTarget.releasePointerCapture(e.pointerId);
                } catch {
                  // Ignore
                }
              }
            }}
          >
            <div
              className="pointer-events-none absolute inset-0"
              style={{
                background: `linear-gradient(to right, rgba(${rgb.r},${rgb.g},${rgb.b},0), rgba(${rgb.r},${rgb.g},${rgb.b},1))`,
              }}
            />
            <div
              className="pointer-events-none absolute top-1/2 h-3.5 w-3.5 -translate-x-1/2 -translate-y-1/2 rounded-full border-2 border-white shadow"
              style={{
                left: `${(hsva.a * 100).toFixed(2)}%`,
                backgroundColor: `rgba(${rgb.r},${rgb.g},${rgb.b},${hsva.a})`,
                boxShadow: "0 0 0 1px rgba(0,0,0,0.65)",
              }}
            />
          </div>
        </div>
      )}

      {/* Hex Input + RGB Readout */}
      <div className="flex items-center gap-1.5">
        <div
          className="h-6 w-6 shrink-0 rounded-md border border-(--rl-border-strong)"
          style={{
            backgroundColor: `rgba(${rgb.r}, ${rgb.g}, ${rgb.b}, ${showAlpha ? hsva.a : 1})`,
          }}
        />
        <input
          type="text"
          value={hexDraft}
          onChange={(e) => setHexDraft(e.target.value)}
          onBlur={commitHexDraft}
          onKeyDown={(e) => {
            if (e.key === "Enter") {
              e.preventDefault();
              commitHexDraft();
            }
          }}
          aria-label={t("color_picker.hex_label")}
          className="min-w-0 flex-1 rounded-md border border-(--rl-border-subtle) bg-(--rl-bg-elevated) px-2 py-1 font-mono text-[11px] font-semibold uppercase text-(--rl-text-primary) outline-none focus:border-(--rl-accent)"
        />
        <span className="shrink-0 font-mono text-[10px] text-(--rl-text-muted) tabular-nums">
          {rgb.r},{rgb.g},{rgb.b}
        </span>
      </div>

      {/* Curated 18-Swatch Football Broadcast Palette */}
      <div className="space-y-1">
        <div className="text-[10px] font-semibold text-(--rl-text-secondary)">
          {t("color_picker.broadcast_palette")}
        </div>
        <div className="grid grid-cols-9 gap-1">
          {BROADCAST_SWATCHES.map((sw) => {
            const active = currentHex6 === sw.hex;
            return (
              <button
                key={sw.hex}
                type="button"
                title={`${sw.name} (${sw.hex})`}
                aria-label={sw.name}
                onClick={() => emitHsva(parseHexToHsva(sw.hex, hsva.a), true)}
                className="h-5 w-5 rounded-md border transition-transform hover:scale-110"
                style={{
                  backgroundColor: sw.hex,
                  borderColor: active
                    ? "var(--rl-accent-highlight)"
                    : "var(--rl-border-strong)",
                  boxShadow: active ? "0 0 0 1.5px var(--rl-accent)" : undefined,
                }}
              />
            );
          })}
        </div>
      </div>

      {/* Recent Custom Colors Row */}
      {recentColors.length > 0 && (
        <div className="space-y-1">
          <div className="text-[10px] font-semibold text-(--rl-text-secondary)">
            {t("color_picker.recent")}
          </div>
          <div className="flex flex-wrap items-center gap-1">
            {recentColors.map((rc) => (
              <button
                key={rc}
                type="button"
                title={rc}
                aria-label={rc}
                onClick={() => emitHsva(parseHexToHsva(rc, hsva.a), false)}
                className="h-4.5 w-4.5 rounded-full border border-(--rl-border-strong) transition-transform hover:scale-110"
                style={{ backgroundColor: rc }}
              />
            ))}
          </div>
        </div>
      )}
    </div>
  );
}
