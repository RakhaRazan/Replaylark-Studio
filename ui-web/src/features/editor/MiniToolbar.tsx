import { useEffect, useLayoutEffect, useRef, useState } from "react";
import type {
  GraphicObjectItem,
  VideoContentRect,
  ViewportCompositionMode,
} from "../../bridge/rpc";
import { useI18n } from "../../i18n/useI18n";
import { ProColorPicker } from "./ProColorPicker";

const TURF_SWATCHES = [
  "#F8B4CB", // Lark Pink
  "#5B4CE6", // Brand Indigo
  "#FBBF24", // Amber Gold
  "#34D399", // Emerald Mint
  "#F87171", // Crimson Red
  "#FFFFFF", // Crisp White
] as const;

export interface MiniToolbarProps {
  selectedObjects: GraphicObjectItem[];
  viewportMode: ViewportCompositionMode;
  videoContentRect?: VideoContentRect;
  stageSize?: { width: number; height: number };
  acquireAirspaceLock?: (id: string) => void;
  releaseAirspaceLock?: (id: string) => void;
  onRecolor: (hex: string, alpha?: number) => void;
  onToggleDashed: () => void;
  onSetMagnifierZoom: (zoom: number) => void;
  onAdjustSize: (delta: number) => void;
  onDuplicate: () => void;
  onDelete: () => void;
}

export function MiniToolbar({
  selectedObjects,
  viewportMode,
  videoContentRect,
  stageSize,
  acquireAirspaceLock,
  releaseAirspaceLock,
  onRecolor,
  onToggleDashed,
  onSetMagnifierZoom,
  onAdjustSize,
  onDuplicate,
  onDelete,
}: MiniToolbarProps) {
  const { t } = useI18n();
  const [pickerOpen, setPickerOpen] = useState(false);
  const toolbarRef = useRef<HTMLDivElement | null>(null);
  const [toolbarSize, setToolbarSize] = useState<{ w: number; h: number }>({
    w: 290,
    h: 36,
  });

  const isChildHwnd = viewportMode === "child_hwnd_fallback";
  const firstObjectType = selectedObjects[0]?.object_type ?? "";

  useLayoutEffect(() => {
    const el = toolbarRef.current;
    if (!el || isChildHwnd) return;
    const r = el.getBoundingClientRect();
    if (r.width > 10 && r.height > 10) {
      setToolbarSize((prev) =>
        Math.abs(prev.w - r.width) > 2 || Math.abs(prev.h - r.height) > 2
          ? { w: r.width, h: r.height }
          : prev
      );
    }
  }, [isChildHwnd, selectedObjects.length, firstObjectType]);

  useEffect(() => {
    if (isChildHwnd && pickerOpen) {
      acquireAirspaceLock?.("colorPickerPopover");
    } else {
      releaseAirspaceLock?.("colorPickerPopover");
    }
    return () => {
      releaseAirspaceLock?.("colorPickerPopover");
    };
  }, [isChildHwnd, pickerOpen, acquireAirspaceLock, releaseAirspaceLock]);

  useEffect(() => {
    if (selectedObjects.length === 0) {
      setPickerOpen(false);
    }
  }, [selectedObjects.length]);

  if (selectedObjects.length === 0) return null;

  const single = selectedObjects.length === 1 ? selectedObjects[0] : null;
  const activeHex =
    single?.object_type === "text_callout"
      ? single.style.text_color || "#FFFFFF"
      : single?.style.primary_color || "#F8B4CB";
  const activeAlpha = single?.style.opacity ?? 0.9;
  const magZoom =
    single?.object_type === "magnifier"
      ? Number(single.geometry.zoom_factor ?? 2.2)
      : 2.2;

  // Smart collision-free anchor in DirectComposition mode relative to videoContentRect
  let stylePos: React.CSSProperties | undefined;
  if (!isChildHwnd) {
    let minX = 1;
    let maxX = 0;
    let minY = 1;
    let maxY = 0;
    for (const o of selectedObjects) {
      minX = Math.min(minX, o.bounds.x);
      maxX = Math.max(maxX, o.bounds.x + o.bounds.w);
      minY = Math.min(minY, o.bounds.y);
      maxY = Math.max(maxY, o.bounds.y + o.bounds.h);
    }
    if (videoContentRect && stageSize && stageSize.width > 0 && stageSize.height > 0) {
      const stageW = stageSize.width;
      const stageH = stageSize.height;
      const tbW = Math.min(toolbarSize.w, Math.max(180, stageW - 16));
      const tbH = toolbarSize.h;
      const pad = 8;

      const boxLeft = videoContentRect.x + minX * videoContentRect.width;
      const boxRight = videoContentRect.x + maxX * videoContentRect.width;
      const boxTop = videoContentRect.y + minY * videoContentRect.height;
      const boxBottom = videoContentRect.y + maxY * videoContentRect.height;
      const boxCenterX = (boxLeft + boxRight) * 0.5;
      const boxCenterY = (boxTop + boxBottom) * 0.5;

      const isOffsideOnly =
        selectedObjects.length === 1 &&
        selectedObjects[0].object_type === "offside_line";
      const hasRotationStalk = selectedObjects.some(
        (o) =>
          o.object_type !== "arrow_path" &&
          o.object_type !== "ruler_measure" &&
          o.object_type !== "connected_line" &&
          o.object_type !== "offside_line"
      );
      // Full rotation stalk height: 24px stalk + 7px handle radius + 13px gap = 44px
      const stalkClearance = hasRotationStalk ? 44 : 16;

      const aboveTop = boxTop - stalkClearance - tbH;
      const belowTop = boxBottom + 14;

      let leftPx = boxCenterX - tbW * 0.5;
      let topPx = aboveTop;

      if (!isOffsideOnly && aboveTop >= pad) {
        // 1. Default: cleanly above object + rotation handle
        topPx = aboveTop;
      } else if (!isOffsideOnly && belowTop + tbH <= stageH - pad) {
        // 2. Top-edge flip: cleanly below object
        topPx = belowTop;
      } else {
        // 3. Full-height fallback (e.g. vertical Offside line): dock cleanly to right or left side
        const rightSideLeft = boxRight + 16;
        const leftSideLeft = boxLeft - 16 - tbW;
        if (rightSideLeft + tbW <= stageW - pad) {
          leftPx = rightSideLeft;
        } else if (leftSideLeft >= pad) {
          leftPx = leftSideLeft;
        } else {
          leftPx = boxCenterX - tbW * 0.5;
        }
        topPx = boxCenterY - tbH * 0.5;
      }

      const clampedLeft = Math.max(pad, Math.min(stageW - tbW - pad, leftPx));
      const clampedTop = Math.max(pad, Math.min(stageH - tbH - pad, topPx));
      stylePos = {
        left: `${Math.round(clampedLeft)}px`,
        top: `${Math.round(clampedTop)}px`,
      };
    } else {
      const cx = Math.max(0.18, Math.min(0.82, (minX + maxX) * 0.5));
      const topPct = minY > 0.14 ? (minY - 0.08) * 100 : Math.min(82, (minY + 0.18) * 100);
      stylePos = {
        left: `${(cx * 100).toFixed(1)}%`,
        top: `${topPct.toFixed(1)}%`,
        transform: "translateX(-50%)",
      };
    }
  }

  return (
    <div
      ref={toolbarRef}
      style={stylePos}
      className={
        isChildHwnd
          ? "rl-surface relative flex shrink-0 flex-wrap items-center justify-center gap-2 border-b px-3 py-1.5 text-xs"
          : "rl-glass pointer-events-auto absolute z-30 flex items-center gap-1.5 rounded-xl px-2.5 py-1.5 text-xs"
      }
      onPointerDown={(e) => e.stopPropagation()}
    >
      {/* 6 Turf-Readable Color Swatches + Spectrum Custom Trigger */}
      <div className="flex items-center gap-1">
        {TURF_SWATCHES.map((hex) => (
          <button
            key={hex}
            type="button"
            onClick={() => onRecolor(hex)}
            title={hex}
            className="h-4 w-4 rounded-full border transition-transform hover:scale-125"
            style={{
              backgroundColor: hex,
              borderColor:
                activeHex.toUpperCase() === hex
                  ? "var(--rl-accent)"
                  : "var(--rl-border-strong)",
            }}
            aria-label={hex}
          />
        ))}
        <button
          type="button"
          onClick={() => setPickerOpen((prev) => !prev)}
          title={t("color_picker.open_custom")}
          aria-label={t("color_picker.open_custom")}
          className="flex h-4.5 w-4.5 items-center justify-center rounded-full border border-(--rl-border-strong) text-[10px] font-bold text-white shadow-sm transition-transform hover:scale-115"
          style={{
            background:
              "conic-gradient(#ef4444, #facc15, #10b981, #22d3ee, #5b4ce6, #e879f9, #ef4444)",
          }}
        >
          +
        </button>
      </div>

      {pickerOpen && (
        <div
          className="absolute top-full left-0 z-50 mt-2"
          onPointerDown={(e) => e.stopPropagation()}
        >
          <ProColorPicker
            color={activeHex}
            alpha={activeAlpha}
            compact
            onChange={(hex, a) => onRecolor(hex, a)}
            onClose={() => setPickerOpen(false)}
          />
        </div>
      )}

      <span className="h-4 w-px" style={{ backgroundColor: "var(--rl-border-strong)" }} />

      {/* Object-Specific Quick Controls */}
      {single?.object_type === "arrow_path" && (
        <button
          type="button"
          className={`rl-btn px-2 py-0.5 text-[11px] ${
            single.style.dashed ? "rl-btn-primary" : ""
          }`}
          onClick={onToggleDashed}
        >
          {t("mini_toolbar.dashed")}
        </button>
      )}

      {single?.object_type === "magnifier" && (
        <div className="flex items-center gap-1">
          {[1.5, 2.2, 3.0].map((z) => (
            <button
              key={z}
              type="button"
              className={`rl-btn px-1.5 py-0.5 font-mono text-[10px] tabular-nums ${
                Math.abs(magZoom - z) < 0.15 ? "rl-btn-primary" : ""
              }`}
              onClick={() => onSetMagnifierZoom(z)}
            >
              {z}x
            </button>
          ))}
        </div>
      )}

      {(single?.object_type === "player_ring" || single?.object_type === "spotlight") && (
        <div className="flex items-center gap-1">
          <button
            type="button"
            className="rl-btn px-1.5 py-0.5 text-[11px]"
            onClick={() => onAdjustSize(-0.35)}
            title={t("mini_toolbar.smaller")}
            aria-label={t("mini_toolbar.smaller")}
          >
            -
          </button>
          <button
            type="button"
            className="rl-btn px-1.5 py-0.5 text-[11px]"
            onClick={() => onAdjustSize(0.35)}
            title={t("mini_toolbar.larger")}
            aria-label={t("mini_toolbar.larger")}
          >
            +
          </button>
        </div>
      )}

      {/* Duplicate (Ctrl+D) & Delete (Del) */}
      <button
        type="button"
        className="rl-btn rl-btn-ghost px-2 py-0.5 text-[11px]"
        onClick={onDuplicate}
        title="Duplicate (Ctrl+D)"
      >
        {t("mini_toolbar.duplicate")}
      </button>
      <button
        type="button"
        className="rl-btn rl-btn-ghost px-2 py-0.5 text-[11px] text-red-400"
        onClick={onDelete}
        title="Delete (Del)"
      >
        {t("mini_toolbar.delete")}
      </button>
    </div>
  );
}
