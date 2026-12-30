import type { GraphicObjectItem, ViewportCompositionMode } from "../../bridge/rpc";
import { useI18n } from "../../i18n/useI18n";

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
  onRecolor: (hex: string) => void;
  onToggleDashed: () => void;
  onSetMagnifierZoom: (zoom: number) => void;
  onAdjustSize: (delta: number) => void;
  onDuplicate: () => void;
  onDelete: () => void;
}

export function MiniToolbar({
  selectedObjects,
  viewportMode,
  onRecolor,
  onToggleDashed,
  onSetMagnifierZoom,
  onAdjustSize,
  onDuplicate,
  onDelete,
}: MiniToolbarProps) {
  const { t } = useI18n();
  if (selectedObjects.length === 0) return null;

  const isChildHwnd = viewportMode === "child_hwnd_fallback";
  const single = selectedObjects.length === 1 ? selectedObjects[0] : null;
  const magZoom =
    single?.object_type === "magnifier"
      ? Number(single.geometry.zoom_factor ?? 2.2)
      : 2.2;

  // Compute anchor position in DirectComposition mode
  let stylePos: React.CSSProperties | undefined;
  if (!isChildHwnd) {
    let minX = 1;
    let maxX = 0;
    let minY = 1;
    for (const o of selectedObjects) {
      minX = Math.min(minX, o.bounds.x);
      maxX = Math.max(maxX, o.bounds.x + o.bounds.w);
      minY = Math.min(minY, o.bounds.y);
    }
    const cx = Math.max(0.18, Math.min(0.82, (minX + maxX) * 0.5));
    const topPct = minY > 0.14 ? (minY - 0.08) * 100 : Math.min(82, (minY + 0.18) * 100);
    stylePos = {
      left: `${(cx * 100).toFixed(1)}%`,
      top: `${topPct.toFixed(1)}%`,
      transform: "translateX(-50%)",
    };
  }

  return (
    <div
      style={stylePos}
      className={
        isChildHwnd
          ? "rl-surface flex shrink-0 flex-wrap items-center justify-center gap-2 border-b px-3 py-1.5 text-xs"
          : "rl-glass pointer-events-auto absolute z-30 flex items-center gap-1.5 rounded-xl px-2.5 py-1.5 text-xs"
      }
      onPointerDown={(e) => e.stopPropagation()}
    >
      {/* 6 Turf-Readable Color Swatches */}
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
                single?.style.primary_color?.toUpperCase() === hex
                  ? "var(--rl-accent)"
                  : "var(--rl-border-strong)",
            }}
            aria-label={hex}
          />
        ))}
      </div>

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
