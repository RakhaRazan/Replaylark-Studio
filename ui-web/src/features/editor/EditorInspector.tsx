import { useState } from "react";
import type {
  BrandingStatePayload,
  GraphicObjectItem,
  PitchModeId,
  SceneDimmingState,
  TurfKeyingState,
} from "../../bridge/rpc";
import { useI18n } from "../../i18n/useI18n";

const QUICK_SWATCHES = [
  "#F8B4CB",
  "#5B4CE6",
  "#FBBF24",
  "#34D399",
  "#F87171",
  "#FFFFFF",
] as const;

export interface EditorInspectorProps {
  pitchMode: PitchModeId;
  objects: GraphicObjectItem[];
  selectedIds: string[];
  dimming: SceneDimmingState;
  turfKeying: TurfKeyingState;
  branding: BrandingStatePayload;
  trackingProgress: { objectId: string; progress: number } | null;
  onSelectIds: (ids: string[]) => void;
  onToggleVisibility: (id: string, visible: boolean) => void;
  onUpdateObjects: (
    ids: string[],
    patch: Record<string, unknown>,
    coalesceKey?: string
  ) => void;
  onDuplicateObjects: (ids: string[]) => void;
  onDeleteObjects: (ids: string[]) => void;
  onUpdateDimming: (patch: Partial<SceneDimmingState>) => void;
  onUpdateTurfKeying: (patch: Partial<TurfKeyingState>) => void;
  onStartTrack: (objectId: string) => void;
  onCancelTrack: () => void;
  onStartReanchor: (objectId: string) => void;
  onUpdateWatermark: (patch: Record<string, unknown>) => void;
  onPickWatermarkImage: () => void;
  onUpsertLowerThird: (lt: Record<string, unknown>) => void;
  onDeleteLowerThird: (id: string) => void;
}

export function EditorInspector({
  pitchMode,
  objects,
  selectedIds,
  dimming,
  turfKeying,
  branding,
  trackingProgress,
  onSelectIds,
  onToggleVisibility,
  onUpdateObjects,
  onDuplicateObjects,
  onDeleteObjects,
  onUpdateDimming,
  onUpdateTurfKeying,
  onStartTrack,
  onCancelTrack,
  onStartReanchor,
  onUpdateWatermark,
  onPickWatermarkImage,
  onUpsertLowerThird,
  onDeleteLowerThird,
}: EditorInspectorProps) {
  const { t } = useI18n();
  const [turfOpen, setTurfOpen] = useState(false);
  const [ltTitle, setLtTitle] = useState("");
  const [ltSub, setLtSub] = useState("");

  const selectedObjects = objects.filter((o) => selectedIds.includes(o.id));
  const single = selectedObjects.length === 1 ? selectedObjects[0] : null;
  const is2D = pitchMode === "2d";

  return (
    <aside className="rl-surface flex w-68 shrink-0 flex-col border-l text-xs xl:w-77.5">
      {/* Top Active Layers List */}
      <div
        className="flex max-h-52 flex-col border-b"
        style={{ borderColor: "var(--rl-border-subtle)" }}
      >
        <div className="flex items-center justify-between px-3 py-2">
          <span className="text-[11px] font-bold uppercase tracking-wider">
            {t("telestration.layers_title")} ({objects.length})
          </span>
        </div>
        <div className="flex-1 space-y-1 overflow-y-auto px-2.5 pb-2.5">
          {objects.length === 0 ? (
            <div
              className="rounded-lg border border-dashed p-3 text-center text-[11px]"
              style={{
                borderColor: "var(--rl-border-subtle)",
                color: "var(--rl-text-muted)",
              }}
            >
              {t("telestration.no_layers")}
            </div>
          ) : (
            objects.map((obj) => {
              const isSel = selectedIds.includes(obj.id);
              return (
                <div
                  key={obj.id}
                  onClick={(e) => {
                    if (e.shiftKey) {
                      onSelectIds(
                        isSel
                          ? selectedIds.filter((id) => id !== obj.id)
                          : [...selectedIds, obj.id]
                      );
                    } else {
                      onSelectIds([obj.id]);
                    }
                  }}
                  className="flex cursor-pointer items-center justify-between gap-2 rounded-md border px-2 py-1.5"
                  style={{
                    backgroundColor: isSel
                      ? "var(--rl-accent-soft)"
                      : "var(--rl-bg-elevated)",
                    borderColor: isSel
                      ? "var(--rl-accent)"
                      : "var(--rl-border-subtle)",
                  }}
                >
                  <div className="flex min-w-0 items-center gap-2">
                    <span
                      className="h-2.5 w-2.5 shrink-0 rounded-full"
                      style={{
                        backgroundColor:
                          obj.style.primary_color || "var(--rl-accent)",
                      }}
                    />
                    <span className="truncate font-semibold">
                      {obj.object_type === "text_callout" && obj.geometry.text
                        ? String(obj.geometry.text)
                        : obj.object_type.replaceAll("_", " ")}
                    </span>
                  </div>
                  <div className="flex shrink-0 items-center gap-1">
                    <button
                      type="button"
                      className="rl-btn rl-btn-ghost px-1 py-0.5 text-[10px]"
                      onClick={(e) => {
                        e.stopPropagation();
                        onToggleVisibility(obj.id, !obj.is_visible);
                      }}
                      title={
                        obj.is_visible
                          ? t("common.hide")
                          : t("common.show")
                      }
                      aria-label={
                        obj.is_visible
                          ? t("common.hide")
                          : t("common.show")
                      }
                    >
                      {obj.is_visible ? t("common.on") : t("common.off")}
                    </button>
                    <button
                      type="button"
                      className="rl-btn rl-btn-ghost px-1 py-0.5 text-[10px] text-red-400"
                      onClick={(e) => {
                        e.stopPropagation();
                        onDeleteObjects([obj.id]);
                      }}
                      title={t("mini_toolbar.delete")}
                      aria-label={t("mini_toolbar.delete")}
                    >
                      x
                    </button>
                  </div>
                </div>
              );
            })
          )}
        </div>
      </div>

      {/* Adaptive Dynamic Context Card */}
      <div className="flex-1 space-y-3 overflow-y-auto p-3">
        {/* CASE A: MULTIPLE OBJECTS SELECTED */}
        {selectedObjects.length > 1 ? (
          <div className="space-y-3">
            <div className="text-xs font-bold">
              {selectedObjects.length} {t("multi_select.selected_suffix")}
            </div>

            <div className="space-y-1.5">
              <div
                className="text-[11px] font-semibold"
                style={{ color: "var(--rl-text-secondary)" }}
              >
                {t("multi_select.shared_color")}
              </div>
              <div className="flex items-center gap-1.5">
                {QUICK_SWATCHES.map((hex) => (
                  <button
                    key={hex}
                    type="button"
                    className="h-5 w-5 rounded-full border"
                    style={{
                      backgroundColor: hex,
                      borderColor: "var(--rl-border-strong)",
                    }}
                    onClick={() =>
                      onUpdateObjects(selectedIds, { primary_color: hex })
                    }
                  />
                ))}
              </div>
            </div>

            <label className="flex flex-col gap-1">
              <span
                className="text-[11px]"
                style={{ color: "var(--rl-text-secondary)" }}
              >
                {t("dimming.opacity")}
              </span>
              <input
                type="range"
                min={0.1}
                max={1}
                step={0.05}
                defaultValue={0.9}
                onChange={(e) =>
                  onUpdateObjects(
                    selectedIds,
                    { opacity: Number(e.target.value) },
                    "batch_opacity"
                  )
                }
                className="accent-(--rl-accent)"
              />
            </label>

            <div className="flex gap-2">
              <button
                type="button"
                className="rl-btn flex-1"
                onClick={() => onDuplicateObjects(selectedIds)}
              >
                {t("mini_toolbar.duplicate")}
              </button>
              <button
                type="button"
                className="rl-btn flex-1 text-red-400"
                onClick={() => onDeleteObjects(selectedIds)}
              >
                {t("mini_toolbar.delete")}
              </button>
            </div>
          </div>
        ) : single ? (
          /* CASE B: SINGLE OBJECT SELECTED */
          <div className="space-y-3">
            <div className="flex items-center justify-between">
              <span className="text-xs font-bold capitalize">
                {single.object_type.replaceAll("_", " ")}
              </span>
              <span
                className="font-mono text-[10px]"
                style={{ color: "var(--rl-text-muted)" }}
              >
                {single.id}
              </span>
            </div>

            {/* Color Swatches */}
            <div className="flex items-center gap-1.5">
              {QUICK_SWATCHES.map((hex) => (
                <button
                  key={hex}
                  type="button"
                  className="h-5 w-5 rounded-full border"
                  style={{
                    backgroundColor: hex,
                    borderColor:
                      single.style.primary_color?.toUpperCase() === hex
                        ? "var(--rl-accent-highlight)"
                        : "var(--rl-border-strong)",
                  }}
                  onClick={() =>
                    onUpdateObjects([single.id], { primary_color: hex })
                  }
                />
              ))}
            </div>

            {/* Opacity */}
            <label className="flex flex-col gap-1">
              <div className="flex justify-between text-[11px]">
                <span style={{ color: "var(--rl-text-secondary)" }}>
                  {t("dimming.opacity")}
                </span>
                <span className="font-mono tabular-nums">
                  {Math.round(single.style.opacity * 100)}%
                </span>
              </div>
              <input
                type="range"
                min={0.1}
                max={1}
                step={0.05}
                value={single.style.opacity}
                onChange={(e) =>
                  onUpdateObjects(
                    [single.id],
                    { opacity: Number(e.target.value) },
                    `op_${single.id}`
                  )
                }
                className="accent-(--rl-accent)"
              />
            </label>

            {/* Magnifier-Specific Controls */}
            {single.object_type === "magnifier" && (
              <div
                className="space-y-2.5 rounded-lg border p-2.5"
                style={{
                  backgroundColor: "var(--rl-bg-elevated)",
                  borderColor: "var(--rl-border-subtle)",
                }}
              >
                <div className="text-[11px] font-bold">
                  {t("magnifier.controls_title")}
                </div>
                <label className="flex flex-col gap-1">
                  <div className="flex justify-between text-[11px]">
                    <span>{t("magnifier.zoom")}</span>
                    <span className="font-mono tabular-nums">
                      {Number(single.geometry.zoom_factor ?? 2.2).toFixed(1)}x
                    </span>
                  </div>
                  <input
                    type="range"
                    min={1.5}
                    max={4.0}
                    step={0.1}
                    value={Number(single.geometry.zoom_factor ?? 2.2)}
                    onChange={(e) =>
                      onUpdateObjects(
                        [single.id],
                        { zoom_factor: Number(e.target.value) },
                        `mag_zoom_${single.id}`
                      )
                    }
                    className="accent-(--rl-accent)"
                  />
                </label>

                <label className="flex flex-col gap-1">
                  <div className="flex justify-between text-[11px]">
                    <span>{t("magnifier.radius")}</span>
                    <span className="font-mono tabular-nums">
                      {Math.round(Number(single.geometry.radius_norm ?? 0.09) * 100)}%
                    </span>
                  </div>
                  <input
                    type="range"
                    min={0.04}
                    max={0.22}
                    step={0.01}
                    value={Number(single.geometry.radius_norm ?? 0.09)}
                    onChange={(e) =>
                      onUpdateObjects(
                        [single.id],
                        { radius_norm: Number(e.target.value) },
                        `mag_rad_${single.id}`
                      )
                    }
                    className="accent-(--rl-accent)"
                  />
                </label>

                <label className="flex items-center justify-between text-[11px]">
                  <span>{t("magnifier.crosshair")}</span>
                  <input
                    type="checkbox"
                    checked={Boolean(single.geometry.show_crosshair ?? true)}
                    onChange={(e) =>
                      onUpdateObjects([single.id], {
                        show_crosshair: e.target.checked,
                      })
                    }
                    className="accent-(--rl-accent)"
                  />
                </label>
              </div>
            )}

            {/* Size / Stroke (strictly hide metric 'm' units when in 2D Overlay mode!) */}
            {(single.object_type === "player_ring" ||
              single.object_type === "spotlight") && (
              <label className="flex flex-col gap-1">
                <div className="flex justify-between text-[11px]">
                  <span style={{ color: "var(--rl-text-secondary)" }}>
                    {t("telestration.size")}
                  </span>
                  <span className="font-mono tabular-nums">
                    {is2D
                      ? `${Math.round(single.style.diameter_m * 10)}`
                      : `${single.style.diameter_m.toFixed(1)} m`}
                  </span>
                </div>
                <input
                  type="range"
                  min={0.8}
                  max={6.0}
                  step={0.1}
                  value={single.style.diameter_m}
                  onChange={(e) =>
                    onUpdateObjects(
                      [single.id],
                      { diameter_m: Number(e.target.value) },
                      `sz_${single.id}`
                    )
                  }
                  className="accent-(--rl-accent)"
                />
              </label>
            )}

            {/* Arrow Dashed Toggle */}
            {single.object_type === "arrow_path" && (
              <label className="flex items-center justify-between text-[11px]">
                <span>{t("mini_toolbar.dashed")}</span>
                <input
                  type="checkbox"
                  checked={single.style.dashed}
                  onChange={(e) =>
                    onUpdateObjects([single.id], { dashed: e.target.checked })
                  }
                  className="accent-(--rl-accent)"
                />
              </label>
            )}

            {/* 3D Tracked Player Controls */}
            {pitchMode === "3d_tracked" &&
              (single.object_type === "player_ring" ||
                single.object_type === "spotlight") && (
                <div
                  className="space-y-2 rounded-lg border p-2.5"
                  style={{
                    backgroundColor: "var(--rl-bg-elevated)",
                    borderColor: "var(--rl-border-subtle)",
                  }}
                >
                  <div className="text-[11px] font-bold">
                    {t("telestration.player_tracking")}
                  </div>
                  {trackingProgress &&
                  trackingProgress.objectId === single.id ? (
                    <div className="space-y-1.5">
                      <div
                        className="h-1.5 w-full overflow-hidden rounded-full"
                        style={{ backgroundColor: "var(--rl-border-strong)" }}
                      >
                        <div
                          className="h-full"
                          style={{
                            width: `${Math.round(trackingProgress.progress * 100)}%`,
                            backgroundColor: "var(--rl-accent)",
                          }}
                        />
                      </div>
                      <button
                        type="button"
                        className="rl-btn w-full py-1 text-[11px]"
                        onClick={onCancelTrack}
                      >
                        {t("common.cancel")}
                      </button>
                    </div>
                  ) : (
                    <div className="flex gap-1.5">
                      <button
                        type="button"
                        className="rl-btn rl-btn-primary flex-1 py-1 text-[11px]"
                        onClick={() => onStartTrack(single.id)}
                      >
                        {t("telestration.track_player")}
                      </button>
                      <button
                        type="button"
                        className="rl-btn flex-1 py-1 text-[11px]"
                        onClick={() => onStartReanchor(single.id)}
                      >
                        {t("telestration.correct_position")}
                      </button>
                    </div>
                  )}
                </div>
              )}
          </div>
        ) : (
          /* CASE C: NOTHING SELECTED — SCENE-LEVEL CONTROLS */
          <div className="space-y-3">
            {/* Scene Dimming */}
            <div
              className="space-y-2 rounded-lg border p-2.5"
              style={{
                backgroundColor: "var(--rl-bg-elevated)",
                borderColor: "var(--rl-border-subtle)",
              }}
            >
              <label className="flex items-center justify-between text-xs font-bold">
                <span>{t("dimming.title")}</span>
                <input
                  type="checkbox"
                  checked={dimming.enabled}
                  onChange={(e) =>
                    onUpdateDimming({ enabled: e.target.checked })
                  }
                  className="accent-(--rl-accent)"
                />
              </label>
              {dimming.enabled && (
                <>
                  <label className="flex flex-col gap-1">
                    <div className="flex justify-between text-[11px]">
                      <span>{t("dimming.opacity")}</span>
                      <span className="font-mono tabular-nums">
                        {Math.round(dimming.opacity * 100)}%
                      </span>
                    </div>
                    <input
                      type="range"
                      min={0}
                      max={0.75}
                      step={0.05}
                      value={dimming.opacity}
                      onChange={(e) =>
                        onUpdateDimming({ opacity: Number(e.target.value) })
                      }
                      className="accent-(--rl-accent)"
                    />
                  </label>
                  <label className="flex flex-col gap-1">
                    <div className="flex justify-between text-[11px]">
                      <span>{t("dimming.feather")}</span>
                      <span className="font-mono tabular-nums">
                        {Math.round(dimming.feather_px)} px
                      </span>
                    </div>
                    <input
                      type="range"
                      min={4}
                      max={160}
                      step={4}
                      value={dimming.feather_px}
                      onChange={(e) =>
                        onUpdateDimming({ feather_px: Number(e.target.value) })
                      }
                      className="accent-(--rl-accent)"
                    />
                  </label>
                </>
              )}
            </div>

            {/* Turf Keying Collapsible Fine-Tune */}
            <div
              className="rounded-lg border p-2.5"
              style={{
                backgroundColor: "var(--rl-bg-elevated)",
                borderColor: "var(--rl-border-subtle)",
              }}
            >
              <div className="flex items-center justify-between">
                <button
                  type="button"
                  className="text-xs font-bold"
                  onClick={() => setTurfOpen((v) => !v)}
                >
                  {t("telestration.turf_keying")} {turfOpen ? "-" : "+"}
                </button>
                <input
                  type="checkbox"
                  checked={turfKeying.enabled}
                  onChange={(e) =>
                    onUpdateTurfKeying({ enabled: e.target.checked })
                  }
                  className="accent-(--rl-accent)"
                />
              </div>
              {turfOpen && (
                <div className="mt-2 space-y-2">
                  <label className="flex flex-col gap-1 text-[11px]">
                    <span>Hue Min ({Math.round(turfKeying.hueMin)})</span>
                    <input
                      type="range"
                      min={10}
                      max={80}
                      value={turfKeying.hueMin}
                      onChange={(e) =>
                        onUpdateTurfKeying({ hueMin: Number(e.target.value) })
                      }
                      className="accent-(--rl-accent)"
                    />
                  </label>
                  <label className="flex flex-col gap-1 text-[11px]">
                    <span>Hue Max ({Math.round(turfKeying.hueMax)})</span>
                    <input
                      type="range"
                      min={50}
                      max={140}
                      value={turfKeying.hueMax}
                      onChange={(e) =>
                        onUpdateTurfKeying({ hueMax: Number(e.target.value) })
                      }
                      className="accent-(--rl-accent)"
                    />
                  </label>
                </div>
              )}
            </div>

            {/* Club Watermark */}
            <div
              className="space-y-2 rounded-lg border p-2.5"
              style={{
                backgroundColor: "var(--rl-bg-elevated)",
                borderColor: "var(--rl-border-subtle)",
              }}
            >
              <label className="flex items-center justify-between text-xs font-bold">
                <span>{t("branding.watermark_title")}</span>
                <input
                  type="checkbox"
                  checked={branding.watermark.enabled}
                  onChange={(e) =>
                    onUpdateWatermark({ enabled: e.target.checked })
                  }
                  className="accent-(--rl-accent)"
                />
              </label>
              <button
                type="button"
                className="rl-btn w-full py-1 text-[11px]"
                onClick={onPickWatermarkImage}
              >
                {t("branding.pick_image")}
              </button>
              <div className="grid grid-cols-2 gap-1.5">
                <select
                  value={branding.watermark.corner}
                  onChange={(e) =>
                    onUpdateWatermark({ corner: e.target.value })
                  }
                  className="rounded border px-1.5 py-1 text-[11px]"
                  style={{
                    backgroundColor: "var(--rl-bg-surface)",
                    borderColor: "var(--rl-border-subtle)",
                  }}
                >
                  <option value="top_left">{t("branding.corner_top_left")}</option>
                  <option value="top_right">{t("branding.corner_top_right")}</option>
                  <option value="bottom_left">{t("branding.corner_bottom_left")}</option>
                  <option value="bottom_right">{t("branding.corner_bottom_right")}</option>
                </select>
                <input
                  type="range"
                  min={0.1}
                  max={1}
                  step={0.05}
                  value={branding.watermark.opacity}
                  onChange={(e) =>
                    onUpdateWatermark({ opacity: Number(e.target.value) })
                  }
                  className="accent-(--rl-accent)"
                />
              </div>
            </div>

            {/* Lower-Third Quick Manager */}
            <div
              className="space-y-2 rounded-lg border p-2.5"
              style={{
                backgroundColor: "var(--rl-bg-elevated)",
                borderColor: "var(--rl-border-subtle)",
              }}
            >
              <div className="text-xs font-bold">
                {t("branding.lower_third_title")} ({branding.lowerThirds.length})
              </div>
              <input
                type="text"
                value={ltTitle}
                onChange={(e) => setLtTitle(e.target.value)}
                placeholder={t("branding.lt_title_placeholder")}
                className="w-full rounded border px-2 py-1 text-[11px]"
                style={{
                  backgroundColor: "var(--rl-bg-surface)",
                  borderColor: "var(--rl-border-subtle)",
                }}
              />
              <div className="flex gap-1">
                <input
                  type="text"
                  value={ltSub}
                  onChange={(e) => setLtSub(e.target.value)}
                  placeholder={t("branding.lt_subtitle_placeholder")}
                  className="min-w-0 flex-1 rounded border px-2 py-1 text-[11px]"
                  style={{
                    backgroundColor: "var(--rl-bg-surface)",
                    borderColor: "var(--rl-border-subtle)",
                  }}
                />
                <button
                  type="button"
                  className="rl-btn rl-btn-primary px-2 py-1 text-[11px]"
                  title={t("report_v2.add_btn")}
                  aria-label={t("report_v2.add_btn")}
                  onClick={() => {
                    if (!ltTitle.trim()) return;
                    onUpsertLowerThird({
                      title: ltTitle.trim(),
                      subtitle: ltSub.trim(),
                      accent_color: "#5B4CE6",
                    });
                    setLtTitle("");
                    setLtSub("");
                  }}
                >
                  +
                </button>
              </div>
              {branding.lowerThirds.map((lt) => (
                <div
                  key={lt.id}
                  className="flex items-center justify-between rounded px-2 py-1 text-[11px]"
                  style={{ backgroundColor: "var(--rl-bg-surface)" }}
                >
                  <span className="truncate font-semibold">{lt.title}</span>
                  <button
                    type="button"
                    className="cursor-pointer text-red-400"
                    title={t("mini_toolbar.delete")}
                    aria-label={t("mini_toolbar.delete")}
                    onClick={() => onDeleteLowerThird(lt.id)}
                  >
                    x
                  </button>
                </div>
              ))}
            </div>
          </div>
        )}
      </div>
    </aside>
  );
}
