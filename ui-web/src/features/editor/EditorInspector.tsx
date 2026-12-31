import { memo, useEffect, useMemo, useRef, useState } from "react";
import {
  createCoalescedInvoker,
  rpcBridge,
  type AudioDuckingState,
  type AudioFadeCurve,
  type BrandingStatePayload,
  type EffectDescriptorItem,
  type EffectInstanceItem,
  type GraphicObjectItem,
  type JobsTelemetryPayload,
  type KeyframeInterpMode,
  type PitchModeId,
  type SceneDimmingState,
  type StabilizationMode,
  type StabilizationStatusPayload,
  type TimelineSequencePayload,
  type TimelineStripItem,
  type TurfKeyingState,
} from "../../bridge/rpc";
import { useI18n } from "../../i18n/useI18n";
import { DragNumber } from "./DragNumber";
import { KeyframeCurveDrawer } from "./KeyframeCurveDrawer";
import { ProColorPicker } from "./ProColorPicker";

const TICKS_PER_MS = 90;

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
  // Phase E3: Selected timeline strip EffectStack & Audio Mastering
  selectedStrip?: TimelineStripItem | null;
  audioDucking?: AudioDuckingState;
  effectDescriptors?: EffectDescriptorItem[];
  playheadMsRef?: React.MutableRefObject<number>;
  onSequenceChange?: (next: TimelineSequencePayload) => void;
  onSeekTimelineMs?: (timelineMs: number) => void;
  // Phase E4: Video Transform2D Gizmo toggle & Auto-Keyframe state
  gizmoActive?: boolean;
  autoKeyframe?: boolean;
  onToggleGizmo?: () => void;
  onToggleAutoKeyframe?: () => void;
}

export const EditorInspector = memo(function EditorInspector({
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
  selectedStrip = null,
  audioDucking,
  effectDescriptors = [],
  playheadMsRef,
  onSequenceChange,
  onSeekTimelineMs,
  gizmoActive = false,
  autoKeyframe = false,
  onToggleGizmo,
  onToggleAutoKeyframe,
}: EditorInspectorProps) {
  const { t } = useI18n();
  const [turfOpen, setTurfOpen] = useState(false);
  const [ltTitle, setLtTitle] = useState("");
  const [ltSub, setLtSub] = useState("");
  const [addFxOpen, setAddFxOpen] = useState(false);
  const [openCurveKeys, setOpenCurveKeys] = useState<Record<string, boolean>>({});
  const [stabStatus, setStabStatus] = useState<StabilizationStatusPayload | null>(null);
  const [stabBusy, setStabBusy] = useState(false);
  const [customColorTarget, setCustomColorTarget] = useState<
    null | "primary" | "text_color" | "text_bg_color" | "batch"
  >(null);

  const selectedVideoStripId =
    selectedStrip && selectedStrip.track === 0 ? selectedStrip.id : null;

  useEffect(() => {
    if (!selectedVideoStripId) {
      setStabStatus(null);
      setStabBusy(false);
      return;
    }
    let cancelled = false;
    const fetchStatus = () => {
      void rpcBridge
        .invoke<StabilizationStatusPayload>("stabilize.getStatus", {
          stripId: selectedVideoStripId,
        })
        .then((res) => {
          if (!cancelled && res) setStabStatus(res);
        })
        .catch(() => {});
    };
    fetchStatus();

    const unsub = rpcBridge.subscribeTelemetry<JobsTelemetryPayload>(
      "telemetry.jobs",
      (ev) => {
        const myJob = (ev.jobs ?? []).find(
          (j) => j.kind === "stabilize" && j.stripId === selectedVideoStripId
        );
        if (!myJob) return;
        const active =
          myJob.state === "waiting" ||
          myJob.state === "processing" ||
          myJob.state === "paused";
        setStabBusy(active);
        if (myJob.state === "done") {
          fetchStatus();
        }
      }
    );
    return () => {
      cancelled = true;
      unsub();
    };
  }, [selectedVideoStripId]);

  const onSequenceChangeRef = useRef(onSequenceChange);
  onSequenceChangeRef.current = onSequenceChange;

  // Latest-wins in-flight RPC coalescers for high-frequency Inspector sliders & DragNumber
  const coalescedStabParams = useMemo(
    () =>
      createCoalescedInvoker((payload: Record<string, unknown>) =>
        rpcBridge
          .invoke<StabilizationStatusPayload>("stabilize.setParams", payload)
          .then((res) => {
            if (res && res.settings) setStabStatus(res);
          })
      ),
    []
  );

  const coalescedEffectParam = useMemo(
    () =>
      createCoalescedInvoker((payload: Record<string, unknown>) =>
        rpcBridge
          .invoke<{ sequence?: TimelineSequencePayload }>("effects.setParam", payload)
          .then((res) => {
            if (res.sequence) onSequenceChangeRef.current?.(res.sequence);
          })
      ),
    []
  );

  useEffect(() => {
    return () => {
      coalescedStabParams.cancel();
      coalescedEffectParam.cancel();
    };
  }, [coalescedEffectParam, coalescedStabParams]);

  const updateStabParams = (
    patch: Partial<{
      enabled: boolean;
      mode: StabilizationMode;
      smoothingFrames: number;
      maxZoomPct: number;
      zoomSpeed: number;
    }>
  ) => {
    if (!selectedVideoStripId || !stabStatus) return;
    const next = {
      enabled: patch.enabled ?? stabStatus.settings.enabled,
      mode: patch.mode ?? stabStatus.settings.mode,
      smoothingFrames: patch.smoothingFrames ?? stabStatus.settings.smoothingFrames,
      maxZoomPct: patch.maxZoomPct ?? stabStatus.settings.maxZoomPct,
      zoomSpeed: patch.zoomSpeed ?? stabStatus.settings.zoomSpeed,
    };
    setStabStatus((prev) =>
      prev
        ? {
            ...prev,
            settings: {
              ...prev.settings,
              ...next,
              maxZoomCap: next.maxZoomPct / 100,
            },
          }
        : prev
    );
    coalescedStabParams.call({
      stripId: selectedVideoStripId,
      ...next,
    });
  };

  const selectedObjects = objects.filter((o) => selectedIds.includes(o.id));
  const single = selectedObjects.length === 1 ? selectedObjects[0] : null;
  const is2D = pitchMode === "2d";

  const isAudioBearingStrip =
    selectedStrip !== null &&
    (selectedStrip.track === 0 || selectedStrip.track === 5 || selectedStrip.track === 6);

  const descriptorById = new Map<string, EffectDescriptorItem>();
  for (const d of effectDescriptors) {
    descriptorById.set(d.effectId, d);
  }

  const getClipLocalMs = () => {
    if (!selectedStrip) return 0;
    const playhead = playheadMsRef?.current ?? selectedStrip.startMs;
    return Math.max(0, Math.min(selectedStrip.durationMs, Math.round(playhead - selectedStrip.startMs)));
  };

  const commitAudioFade = (patch: {
    gainDb?: number;
    fadeInMs?: number;
    fadeOutMs?: number;
    fadeCurve?: AudioFadeCurve;
  }) => {
    if (!selectedStrip) return;
    void rpcBridge
      .invoke<{ sequence?: TimelineSequencePayload }>("timeline.setAudioFade", {
        stripId: selectedStrip.id,
        ...patch,
      })
      .then((res) => {
        if (res.sequence) onSequenceChange?.(res.sequence);
      })
      .catch(() => {});
  };

  const invokeEffectRpc = (method: string, params: Record<string, unknown>) => {
    if (method === "effects.setParam") {
      coalescedEffectParam.call(params);
      return;
    }
    void rpcBridge
      .invoke<{ sequence?: TimelineSequencePayload }>(method, params)
      .then((res) => {
        if (res.sequence) onSequenceChange?.(res.sequence);
      })
      .catch(() => {});
  };

  const renderEffectCard = (inst: EffectInstanceItem, idx: number, all: EffectInstanceItem[]) => {
    const desc = descriptorById.get(inst.effectId);
    const title = desc ? t(desc.labelKey) : inst.effectId;
    const paramsList = desc?.params ?? [];

    return (
      <div
        key={inst.instanceId}
        className="space-y-2 rounded-lg border border-(--rl-border-subtle) bg-(--rl-bg-elevated) p-2"
      >
        <div className="flex items-center justify-between gap-1">
          <span className="truncate text-[11px] font-bold text-(--rl-text-primary)">
            {title}
          </span>
          <div className="flex shrink-0 items-center gap-0.5">
            <button
              type="button"
              title={inst.enabled ? t("effects_e3.bypass") : t("effects_e3.enable")}
              aria-label={inst.enabled ? t("effects_e3.bypass") : t("effects_e3.enable")}
              onClick={() =>
                selectedStrip &&
                invokeEffectRpc("effects.setEnabled", {
                  stripId: selectedStrip.id,
                  instanceId: inst.instanceId,
                  enabled: !inst.enabled,
                })
              }
              className={`rl-btn rl-btn-ghost px-1 py-0.5 text-[10px] ${
                inst.enabled ? "text-(--rl-accent-text)" : "text-(--rl-text-muted) line-through"
              }`}
            >
              {inst.enabled ? t("common.on") : t("common.off")}
            </button>
            <button
              type="button"
              disabled={idx === 0}
              title={t("effects_e3.move_up")}
              aria-label={t("effects_e3.move_up")}
              onClick={() => {
                if (!selectedStrip || idx === 0) return;
                const ids = all.map((e) => e.instanceId);
                [ids[idx - 1], ids[idx]] = [ids[idx], ids[idx - 1]];
                invokeEffectRpc("effects.reorder", {
                  stripId: selectedStrip.id,
                  orderedInstanceIds: ids,
                });
              }}
              className="rl-btn rl-btn-ghost px-1 py-0.5 text-[10px] disabled:opacity-40"
            >
              ^
            </button>
            <button
              type="button"
              disabled={idx === all.length - 1}
              title={t("effects_e3.move_down")}
              aria-label={t("effects_e3.move_down")}
              onClick={() => {
                if (!selectedStrip || idx >= all.length - 1) return;
                const ids = all.map((e) => e.instanceId);
                [ids[idx], ids[idx + 1]] = [ids[idx + 1], ids[idx]];
                invokeEffectRpc("effects.reorder", {
                  stripId: selectedStrip.id,
                  orderedInstanceIds: ids,
                });
              }}
              className="rl-btn rl-btn-ghost px-1 py-0.5 text-[10px] disabled:opacity-40"
            >
              v
            </button>
            <button
              type="button"
              title={t("effects_e3.reset_all")}
              aria-label={t("effects_e3.reset_all")}
              onClick={() =>
                selectedStrip &&
                invokeEffectRpc("effects.resetInstance", {
                  stripId: selectedStrip.id,
                  instanceId: inst.instanceId,
                })
              }
              className="rl-btn rl-btn-ghost px-1 py-0.5 text-[10px]"
            >
              R
            </button>
            <button
              type="button"
              title={t("mini_toolbar.delete")}
              aria-label={t("mini_toolbar.delete")}
              onClick={() =>
                selectedStrip &&
                invokeEffectRpc("effects.removeFromStrip", {
                  stripId: selectedStrip.id,
                  instanceId: inst.instanceId,
                })
              }
              className="rl-btn rl-btn-ghost px-1 py-0.5 text-[10px] text-red-400"
            >
              x
            </button>
          </div>
        </div>

        {inst.enabled && (
          <div className="space-y-2">
            {inst.effectId === "transform_2d" && onToggleGizmo && (
              <div className="flex items-center gap-1.5">
                <button
                  type="button"
                  onClick={onToggleGizmo}
                  className={`rl-btn flex-1 py-1 text-[10px] ${
                    gizmoActive ? "rl-btn-primary" : ""
                  }`}
                >
                  {t("transform_e4.gizmo_btn")}
                </button>
                {onToggleAutoKeyframe && (
                  <button
                    type="button"
                    onClick={onToggleAutoKeyframe}
                    title={t("transform_e4.auto_kf_tip")}
                    className={`rl-btn px-2 py-1 text-[10px] ${
                      autoKeyframe ? "rl-btn-primary" : ""
                    }`}
                  >
                    {t("transform_e4.auto_kf")}
                  </button>
                )}
              </div>
            )}
            {paramsList.map((pd) => {
              const rawVal = inst.params[pd.id] ?? pd.defaultVal;
              const numVal = typeof rawVal === "number" ? rawVal : Number(pd.defaultVal ?? 0);
              const defNum = typeof pd.defaultVal === "number" ? pd.defaultVal : 0;
              const curve = inst.curves?.[pd.id] ?? [];
              const curveKey = `${inst.instanceId}:${pd.id}`;
              const curveOpen = Boolean(openCurveKeys[curveKey]);

              if (pd.type === "enum") {
                return (
                  <div key={pd.id} className="flex items-center justify-between gap-2 text-[11px]">
                    <span className="truncate text-(--rl-text-secondary)">{t(pd.labelKey)}</span>
                    <select
                      value={Math.round(numVal)}
                      onChange={(e) =>
                        selectedStrip &&
                        invokeEffectRpc("effects.setParam", {
                          stripId: selectedStrip.id,
                          instanceId: inst.instanceId,
                          paramId: pd.id,
                          value: Number(e.target.value),
                        })
                      }
                      className="rounded border border-(--rl-border-subtle) bg-(--rl-bg-surface) px-1.5 py-0.5 text-[11px] text-(--rl-text-primary)"
                    >
                      {pd.enumLabels.map((lbl, i) => (
                        <option key={lbl} value={i}>
                          {lbl}
                        </option>
                      ))}
                    </select>
                  </div>
                );
              }

              return (
                <div key={pd.id} className="space-y-1">
                  <div className="flex items-center justify-between gap-1 text-[11px]">
                    <span className="truncate text-(--rl-text-secondary)">{t(pd.labelKey)}</span>
                    <div className="flex items-center gap-1">
                      <DragNumber
                        value={numVal}
                        min={pd.minVal}
                        max={pd.maxVal}
                        step={pd.step}
                        defaultValue={defNum}
                        unit={pd.unit}
                        ariaLabel={t(pd.labelKey)}
                        onChange={(v) =>
                          selectedStrip &&
                          invokeEffectRpc("effects.setParam", {
                            stripId: selectedStrip.id,
                            instanceId: inst.instanceId,
                            paramId: pd.id,
                            value: v,
                          })
                        }
                      />
                      <button
                        type="button"
                        title={t("effects_e3.reset_param")}
                        aria-label={t("effects_e3.reset_param")}
                        onClick={() =>
                          selectedStrip &&
                          invokeEffectRpc("effects.setParam", {
                            stripId: selectedStrip.id,
                            instanceId: inst.instanceId,
                            paramId: pd.id,
                            value: defNum,
                          })
                        }
                        className="rl-btn rl-btn-ghost px-1 py-0.5 text-[9px] text-(--rl-text-muted)"
                      >
                        R
                      </button>
                      {pd.animatable && selectedStrip && (
                        <div className="flex items-center">
                          <button
                            type="button"
                            title={t("effects_e3.prev_keyframe")}
                            aria-label={t("effects_e3.prev_keyframe")}
                            onClick={() => {
                              const curTicks = getClipLocalMs() * TICKS_PER_MS;
                              const prev = [...curve]
                                .sort((a, b) => a.ticks - b.ticks)
                                .reverse()
                                .find((k) => k.ticks < curTicks - TICKS_PER_MS * 10);
                              if (prev) {
                                onSeekTimelineMs?.(
                                  selectedStrip.startMs + Math.round(prev.ticks / TICKS_PER_MS)
                                );
                              }
                            }}
                            className="rl-btn rl-btn-ghost px-0.5 py-0.5 text-[10px]"
                          >
                            &lt;
                          </button>
                          <button
                            type="button"
                            title={t("effects_e3.toggle_keyframe")}
                            aria-label={t("effects_e3.toggle_keyframe")}
                            onClick={() => {
                              const localMs = getClipLocalMs();
                              const curTicks = localMs * TICKS_PER_MS;
                              const exists = curve.find(
                                (k) => Math.abs(k.ticks - curTicks) <= TICKS_PER_MS * 20
                              );
                              if (exists) {
                                invokeEffectRpc("effects.deleteKeyframe", {
                                  stripId: selectedStrip.id,
                                  instanceId: inst.instanceId,
                                  paramId: pd.id,
                                  timeMs: Math.round(exists.ticks / TICKS_PER_MS),
                                });
                              } else {
                                invokeEffectRpc("effects.upsertKeyframe", {
                                  stripId: selectedStrip.id,
                                  instanceId: inst.instanceId,
                                  paramId: pd.id,
                                  timeMs: localMs,
                                  value: numVal,
                                  interp: "linear",
                                });
                              }
                            }}
                            className={`rl-btn rl-btn-ghost px-1 py-0.5 text-[10px] ${
                              curve.length > 0 ? "text-(--rl-accent-text)" : "text-(--rl-text-muted)"
                            }`}
                          >
                            ◆
                          </button>
                          <button
                            type="button"
                            title={t("effects_e3.next_keyframe")}
                            aria-label={t("effects_e3.next_keyframe")}
                            onClick={() => {
                              const curTicks = getClipLocalMs() * TICKS_PER_MS;
                              const next = [...curve]
                                .sort((a, b) => a.ticks - b.ticks)
                                .find((k) => k.ticks > curTicks + TICKS_PER_MS * 10);
                              if (next) {
                                onSeekTimelineMs?.(
                                  selectedStrip.startMs + Math.round(next.ticks / TICKS_PER_MS)
                                );
                              }
                            }}
                            className="rl-btn rl-btn-ghost px-0.5 py-0.5 text-[10px]"
                          >
                            &gt;
                          </button>
                          <button
                            type="button"
                            title={t("effects_e3.toggle_curve_graph")}
                            aria-label={t("effects_e3.toggle_curve_graph")}
                            onClick={() =>
                              setOpenCurveKeys((prev) => ({
                                ...prev,
                                [curveKey]: !prev[curveKey],
                              }))
                            }
                            className={`rl-btn rl-btn-ghost px-1 py-0.5 text-[9px] ${
                              curveOpen ? "text-(--rl-accent-text)" : "text-(--rl-text-muted)"
                            }`}
                          >
                            ~
                          </button>
                        </div>
                      )}
                    </div>
                  </div>
                  <input
                    type="range"
                    min={pd.minVal}
                    max={pd.maxVal}
                    step={pd.step}
                    value={numVal}
                    onChange={(e) =>
                      selectedStrip &&
                      invokeEffectRpc("effects.setParam", {
                        stripId: selectedStrip.id,
                        instanceId: inst.instanceId,
                        paramId: pd.id,
                        value: Number(e.target.value),
                      })
                    }
                    className="w-full accent-(--rl-accent)"
                  />
                  {curveOpen && selectedStrip && (
                    <KeyframeCurveDrawer
                      clipStartMs={selectedStrip.startMs}
                      clipDurationMs={selectedStrip.durationMs}
                      minVal={pd.minVal}
                      maxVal={pd.maxVal}
                      keyframes={curve}
                      onSeekTimelineMs={(ms) => onSeekTimelineMs?.(ms)}
                      onUpsertKeyframe={(kf: {
                        timeMs: number;
                        value: number;
                        interp: KeyframeInterpMode;
                        outTangentX: number;
                        outTangentY: number;
                        inTangentX: number;
                        inTangentY: number;
                      }) =>
                        invokeEffectRpc("effects.upsertKeyframe", {
                          stripId: selectedStrip.id,
                          instanceId: inst.instanceId,
                          paramId: pd.id,
                          ...kf,
                        })
                      }
                      onDeleteKeyframe={(timeMs) =>
                        invokeEffectRpc("effects.deleteKeyframe", {
                          stripId: selectedStrip.id,
                          instanceId: inst.instanceId,
                          paramId: pd.id,
                          timeMs,
                        })
                      }
                    />
                  )}
                </div>
              );
            })}
          </div>
        )}
      </div>
    );
  };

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
              <div className="flex flex-wrap items-center gap-1.5">
                {QUICK_SWATCHES.map((hex) => (
                  <button
                    key={hex}
                    type="button"
                    className="h-5 w-5 rounded-full border border-(--rl-border-strong)"
                    style={{ backgroundColor: hex }}
                    onClick={() =>
                      onUpdateObjects(selectedIds, { primary_color: hex })
                    }
                  />
                ))}
                <button
                  type="button"
                  onClick={() =>
                    setCustomColorTarget((prev) => (prev === "batch" ? null : "batch"))
                  }
                  className="flex items-center gap-1.5 rounded-full border border-(--rl-border-strong) bg-(--rl-bg-elevated) px-2 py-0.5 text-[10px] font-semibold text-(--rl-text-primary)"
                >
                  <span
                    className="h-3.5 w-3.5 rounded-full"
                    style={{
                      background:
                        "conic-gradient(#ef4444, #facc15, #10b981, #22d3ee, #5b4ce6, #e879f9, #ef4444)",
                    }}
                  />
                  <span>{t("color_picker.custom")}</span>
                </button>
              </div>
              {customColorTarget === "batch" && (
                <ProColorPicker
                  color={selectedObjects[0]?.style.primary_color || "#F8B4CB"}
                  alpha={selectedObjects[0]?.style.opacity ?? 0.9}
                  onChange={(hex, a) =>
                    onUpdateObjects(
                      selectedIds,
                      { primary_color: hex, opacity: a },
                      "batch_color"
                    )
                  }
                  onClose={() => setCustomColorTarget(null)}
                />
              )}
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

            {/* Color Swatches + Inline Pro Color Picker */}
            <div className="space-y-2">
              <div className="flex flex-wrap items-center gap-1.5">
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
                <button
                  type="button"
                  onClick={() =>
                    setCustomColorTarget((prev) => (prev === "primary" ? null : "primary"))
                  }
                  title={t("color_picker.open_custom")}
                  className="flex items-center gap-1.5 rounded-full border border-(--rl-border-strong) bg-(--rl-bg-elevated) px-2 py-0.5 font-mono text-[10px] font-semibold text-(--rl-text-primary)"
                >
                  <span
                    className="h-3.5 w-3.5 rounded-full border border-white/40"
                    style={{ backgroundColor: single.style.primary_color || "#F8B4CB" }}
                  />
                  <span>{(single.style.primary_color || "#F8B4CB").toUpperCase()}</span>
                </button>
              </div>
              {customColorTarget === "primary" && (
                <ProColorPicker
                  color={single.style.primary_color || "#F8B4CB"}
                  alpha={single.style.opacity}
                  onChange={(hex, a) =>
                    onUpdateObjects(
                      [single.id],
                      { primary_color: hex, opacity: a },
                      `color_${single.id}`
                    )
                  }
                  onClose={() => setCustomColorTarget(null)}
                />
              )}
            </div>

            {/* Rotation (DragNumber) */}
            <div className="flex items-center justify-between gap-2 text-[11px]">
              <span className="text-(--rl-text-secondary)">
                {t("gizmo_telestration.rotation")}
              </span>
              <DragNumber
                value={Number(single.rotation_deg ?? 0)}
                min={-180}
                max={180}
                step={1}
                defaultValue={0}
                unit="deg"
                precision={1}
                ariaLabel={t("gizmo_telestration.rotation")}
                onChange={(v) =>
                  onUpdateObjects(
                    [single.id],
                    { rotation_deg: v },
                    `rot_${single.id}`
                  )
                }
              />
            </div>

            {/* Text Callout Full Controls */}
            {single.object_type === "text_callout" && (
              <div className="space-y-2.5 rounded-lg border border-(--rl-border-subtle) bg-(--rl-bg-elevated) p-2.5">
                <div className="text-[11px] font-bold text-(--rl-text-primary)">
                  {t("text_tool.inspector_title")}
                </div>
                <textarea
                  rows={2}
                  value={String(single.geometry.text ?? "")}
                  onChange={(e) =>
                    onUpdateObjects(
                      [single.id],
                      { text: e.target.value },
                      `txt_${single.id}`
                    )
                  }
                  placeholder={t("telestration.callout_placeholder")}
                  aria-label={t("text_tool.content_label")}
                  className="w-full resize-none rounded-md border border-(--rl-border-subtle) bg-(--rl-bg-surface) px-2 py-1.5 text-xs text-(--rl-text-primary) outline-none focus:border-(--rl-accent)"
                />
                <div className="flex items-center justify-between gap-2 text-[11px]">
                  <span className="text-(--rl-text-secondary)">
                    {t("text_tool.font_size")}
                  </span>
                  <DragNumber
                    value={Number(single.style.font_size_px ?? 28)}
                    min={14}
                    max={96}
                    step={1}
                    defaultValue={28}
                    unit="px"
                    precision={0}
                    ariaLabel={t("text_tool.font_size")}
                    onChange={(v) =>
                      onUpdateObjects(
                        [single.id],
                        { font_size_px: Math.round(v) },
                        `fsz_${single.id}`
                      )
                    }
                  />
                </div>
                <div className="flex items-center justify-between gap-2 text-[11px]">
                  <label className="flex items-center gap-1.5">
                    <input
                      type="checkbox"
                      checked={Boolean(single.style.font_bold ?? true)}
                      onChange={(e) =>
                        onUpdateObjects([single.id], { font_bold: e.target.checked })
                      }
                      className="accent-(--rl-accent)"
                    />
                    <span>{t("text_tool.bold")}</span>
                  </label>
                  <label className="flex items-center gap-1.5">
                    <input
                      type="checkbox"
                      checked={Boolean(single.style.text_border_enabled ?? true)}
                      onChange={(e) =>
                        onUpdateObjects([single.id], {
                          text_border_enabled: e.target.checked,
                        })
                      }
                      className="accent-(--rl-accent)"
                    />
                    <span>{t("text_tool.border")}</span>
                  </label>
                </div>

                {/* Text Color Trigger */}
                <div className="flex items-center justify-between gap-2 text-[11px]">
                  <span className="text-(--rl-text-secondary)">
                    {t("text_tool.text_color")}
                  </span>
                  <button
                    type="button"
                    onClick={() =>
                      setCustomColorTarget((prev) =>
                        prev === "text_color" ? null : "text_color"
                      )
                    }
                    className="flex items-center gap-1.5 rounded-md border border-(--rl-border-strong) bg-(--rl-bg-surface) px-2 py-0.5 font-mono text-[10px]"
                  >
                    <span
                      className="h-3 w-3 rounded-sm border border-white/40"
                      style={{ backgroundColor: single.style.text_color || "#FFFFFF" }}
                    />
                    <span>{(single.style.text_color || "#FFFFFF").toUpperCase()}</span>
                  </button>
                </div>
                {customColorTarget === "text_color" && (
                  <ProColorPicker
                    color={single.style.text_color || "#FFFFFF"}
                    showAlpha={false}
                    onChange={(hex) =>
                      onUpdateObjects(
                        [single.id],
                        { text_color: hex },
                        `tcol_${single.id}`
                      )
                    }
                    onClose={() => setCustomColorTarget(null)}
                  />
                )}

                {/* Background Pill Toggle + Color + Opacity */}
                <div className="flex items-center justify-between gap-2 text-[11px]">
                  <label className="flex items-center gap-1.5">
                    <input
                      type="checkbox"
                      checked={Boolean(single.style.text_bg_enabled ?? true)}
                      onChange={(e) =>
                        onUpdateObjects([single.id], {
                          text_bg_enabled: e.target.checked,
                        })
                      }
                      className="accent-(--rl-accent)"
                    />
                    <span>{t("text_tool.bg_pill")}</span>
                  </label>
                  <button
                    type="button"
                    onClick={() =>
                      setCustomColorTarget((prev) =>
                        prev === "text_bg_color" ? null : "text_bg_color"
                      )
                    }
                    className="flex items-center gap-1.5 rounded-md border border-(--rl-border-strong) bg-(--rl-bg-surface) px-2 py-0.5 font-mono text-[10px]"
                  >
                    <span
                      className="h-3 w-3 rounded-sm border border-white/40"
                      style={{ backgroundColor: single.style.text_bg_color || "#0F1012" }}
                    />
                    <span>{(single.style.text_bg_color || "#0F1012").toUpperCase()}</span>
                  </button>
                </div>
                {customColorTarget === "text_bg_color" && (
                  <ProColorPicker
                    color={single.style.text_bg_color || "#0F1012"}
                    alpha={Number(single.style.text_bg_opacity ?? 0.86)}
                    onChange={(hex, a) =>
                      onUpdateObjects(
                        [single.id],
                        { text_bg_color: hex, text_bg_opacity: a },
                        `tbg_${single.id}`
                      )
                    }
                    onClose={() => setCustomColorTarget(null)}
                  />
                )}
                {Boolean(single.style.text_bg_enabled ?? true) && (
                  <label className="flex flex-col gap-1">
                    <div className="flex justify-between text-[10px] text-(--rl-text-secondary)">
                      <span>{t("text_tool.bg_opacity")}</span>
                      <span className="font-mono tabular-nums">
                        {Math.round(Number(single.style.text_bg_opacity ?? 0.86) * 100)}%
                      </span>
                    </div>
                    <input
                      type="range"
                      min={0}
                      max={1}
                      step={0.05}
                      value={Number(single.style.text_bg_opacity ?? 0.86)}
                      onChange={(e) =>
                        onUpdateObjects(
                          [single.id],
                          { text_bg_opacity: Number(e.target.value) },
                          `tbgop_${single.id}`
                        )
                      }
                      className="accent-(--rl-accent)"
                    />
                  </label>
                )}
              </div>
            )}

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
        ) : selectedStrip ? (
          /* CASE C1: TIMELINE CLIP SELECTED — AUDIO MASTERING & DECLARATIVE EFFECT STACK */
          <div className="space-y-3">
            <div className="flex items-center justify-between gap-2">
              <span className="truncate text-xs font-bold text-(--rl-text-primary)">
                {selectedStrip.label}
              </span>
              <span className="shrink-0 font-mono text-[10px] text-(--rl-text-muted)">
                {(selectedStrip.durationMs / 1000).toFixed(1)}s
              </span>
            </div>

            {/* Audio Mastering Card (Tracks 0, 5, 6) */}
            {isAudioBearingStrip && (
              <div className="space-y-2 rounded-lg border border-(--rl-border-subtle) bg-(--rl-bg-elevated) p-2.5">
                <div className="flex items-center justify-between">
                  <span className="text-[11px] font-bold text-(--rl-text-primary)">
                    {t("audio_e3.mastering_title")}
                  </span>
                  {audioDucking?.enabled && (
                    <span className="rounded bg-(--rl-accent-soft) px-1.5 py-0.5 text-[9px] font-semibold text-(--rl-accent-text)">
                      {t("audio_e3.vo_duck_active")} ({audioDucking.duck_db} dB)
                    </span>
                  )}
                </div>

                {/* Clip Gain (-24..+12 dB) */}
                <div className="space-y-1">
                  <div className="flex items-center justify-between text-[11px]">
                    <span className="text-(--rl-text-secondary)">
                      {t("audio_e3.clip_gain")}
                    </span>
                    <DragNumber
                      value={selectedStrip.gainDb ?? 0}
                      min={-24}
                      max={12}
                      step={0.5}
                      defaultValue={0}
                      unit="dB"
                      precision={1}
                      ariaLabel={t("audio_e3.clip_gain")}
                      onChange={(v) => commitAudioFade({ gainDb: v })}
                    />
                  </div>
                  <input
                    type="range"
                    min={-24}
                    max={12}
                    step={0.5}
                    value={selectedStrip.gainDb ?? 0}
                    onChange={(e) => commitAudioFade({ gainDb: Number(e.target.value) })}
                    className="w-full accent-(--rl-accent)"
                  />
                </div>

                {/* Fade In & Fade Out (ms) */}
                <div className="grid grid-cols-2 gap-2">
                  <div className="space-y-0.5">
                    <div className="text-[10px] text-(--rl-text-secondary)">
                      {t("audio_e3.fade_in")}
                    </div>
                    <DragNumber
                      value={selectedStrip.fadeInMs ?? 0}
                      min={0}
                      max={Math.max(0, selectedStrip.durationMs - (selectedStrip.fadeOutMs ?? 0))}
                      step={25}
                      defaultValue={0}
                      unit="ms"
                      precision={0}
                      ariaLabel={t("audio_e3.fade_in")}
                      onChange={(v) => commitAudioFade({ fadeInMs: Math.round(v) })}
                    />
                  </div>
                  <div className="space-y-0.5">
                    <div className="text-[10px] text-(--rl-text-secondary)">
                      {t("audio_e3.fade_out")}
                    </div>
                    <DragNumber
                      value={selectedStrip.fadeOutMs ?? 0}
                      min={0}
                      max={Math.max(0, selectedStrip.durationMs - (selectedStrip.fadeInMs ?? 0))}
                      step={25}
                      defaultValue={0}
                      unit="ms"
                      precision={0}
                      ariaLabel={t("audio_e3.fade_out")}
                      onChange={(v) => commitAudioFade({ fadeOutMs: Math.round(v) })}
                    />
                  </div>
                </div>

                {/* Fade Curve Selector */}
                <div className="flex items-center justify-between gap-2 text-[11px]">
                  <span className="text-(--rl-text-secondary)">
                    {t("audio_e3.fade_curve")}
                  </span>
                  <select
                    value={selectedStrip.fadeCurve ?? "equal_power"}
                    onChange={(e) =>
                      commitAudioFade({
                        fadeCurve: e.target.value as AudioFadeCurve,
                      })
                    }
                    className="rounded border border-(--rl-border-subtle) bg-(--rl-bg-surface) px-1.5 py-0.5 text-[11px] text-(--rl-text-primary)"
                  >
                    <option value="equal_power">{t("audio_e3.curve_equal_power")}</option>
                    <option value="linear">{t("audio_e3.curve_linear")}</option>
                    <option value="s_curve">{t("audio_e3.curve_s_curve")}</option>
                  </select>
                </div>
              </div>
            )}

            {/* Phase E5: 2-Pass Sideline Stabilization Card (0 extra VRAM) */}
            {selectedVideoStripId && (
              <div className="space-y-2 rounded-lg border border-(--rl-border-subtle) bg-(--rl-bg-elevated) p-2.5">
                <div className="flex items-center justify-between gap-2">
                  <span className="text-[11px] font-bold text-(--rl-text-primary)">
                    {t("stabilize_e5.title")}
                  </span>
                  {stabStatus?.analyzed && (
                    <button
                      type="button"
                      onClick={() =>
                        updateStabParams({ enabled: !stabStatus.settings.enabled })
                      }
                      className={`rl-btn rl-btn-ghost px-1.5 py-0.5 text-[10px] ${
                        stabStatus.settings.enabled
                          ? "text-(--rl-accent-text)"
                          : "text-(--rl-text-muted) line-through"
                      }`}
                    >
                      {stabStatus.settings.enabled ? t("common.on") : t("common.off")}
                    </button>
                  )}
                </div>

                {!stabStatus?.analyzed ? (
                  <div className="space-y-1.5">
                    <p className="text-[10px] text-(--rl-text-muted)">
                      {t("stabilize_e5.desc_card")}
                    </p>
                    <button
                      type="button"
                      disabled={stabBusy}
                      onClick={() => {
                        setStabBusy(true);
                        void rpcBridge
                          .invoke("stabilize.analyze", {
                            stripId: selectedVideoStripId,
                          })
                          .catch(() => setStabBusy(false));
                      }}
                      className="rl-btn rl-btn-primary w-full py-1.5 text-[11px] disabled:opacity-50"
                    >
                      {stabBusy
                        ? t("stabilize_e5.analyzing_pill")
                        : t("stabilize_e5.analyze_btn")}
                    </button>
                  </div>
                ) : (
                  <div className="space-y-2">
                    <div className="flex items-center justify-between font-mono text-[10px] text-(--rl-text-secondary) tabular-nums">
                      <span>{stabStatus.frameCount} f</span>
                      <span>
                        {Math.round(stabStatus.avgConfidence * 100)}% conf
                      </span>
                    </div>

                    <div className="flex items-center justify-between gap-2 text-[11px]">
                      <span className="text-(--rl-text-secondary)">
                        {t("stabilize_e5.mode_label")}
                      </span>
                      <select
                        value={stabStatus.settings.mode}
                        onChange={(e) =>
                          updateStabParams({
                            mode: e.target.value as StabilizationMode,
                          })
                        }
                        className="rounded border border-(--rl-border-subtle) bg-(--rl-bg-surface) px-1.5 py-0.5 text-[10px] text-(--rl-text-primary)"
                      >
                        <option value="football_pan">
                          {t("stabilize_e5.mode_football_pan")}
                        </option>
                        <option value="gaussian_smooth">
                          {t("stabilize_e5.mode_gaussian")}
                        </option>
                        <option value="tripod_lock">
                          {t("stabilize_e5.mode_tripod")}
                        </option>
                      </select>
                    </div>

                    <label className="flex flex-col gap-1">
                      <div className="flex justify-between text-[10px]">
                        <span className="text-(--rl-text-secondary)">
                          {t("stabilize_e5.smoothing_label")}
                        </span>
                        <span className="font-mono tabular-nums">
                          {stabStatus.settings.smoothingFrames} f
                        </span>
                      </div>
                      <input
                        type="range"
                        min={5}
                        max={60}
                        step={1}
                        value={stabStatus.settings.smoothingFrames}
                        onChange={(e) =>
                          updateStabParams({
                            smoothingFrames: Number(e.target.value),
                          })
                        }
                        className="w-full accent-(--rl-accent)"
                      />
                    </label>

                    <label className="flex flex-col gap-1">
                      <div className="flex justify-between text-[10px]">
                        <span className="text-(--rl-text-secondary)">
                          {t("stabilize_e5.max_zoom_label")}
                        </span>
                        <span className="font-mono tabular-nums">
                          {stabStatus.settings.maxZoomPct}%
                        </span>
                      </div>
                      <input
                        type="range"
                        min={100}
                        max={125}
                        step={1}
                        value={stabStatus.settings.maxZoomPct}
                        onChange={(e) =>
                          updateStabParams({
                            maxZoomPct: Number(e.target.value),
                          })
                        }
                        className="w-full accent-(--rl-accent)"
                      />
                    </label>

                    <label className="flex flex-col gap-1">
                      <div className="flex justify-between text-[10px]">
                        <span className="text-(--rl-text-secondary)">
                          {t("stabilize_e5.zoom_speed_label")}
                        </span>
                        <span className="font-mono tabular-nums">
                          {stabStatus.settings.zoomSpeed.toFixed(2)}
                        </span>
                      </div>
                      <input
                        type="range"
                        min={0.05}
                        max={0.5}
                        step={0.05}
                        value={stabStatus.settings.zoomSpeed}
                        onChange={(e) =>
                          updateStabParams({
                            zoomSpeed: Number(e.target.value),
                          })
                        }
                        className="w-full accent-(--rl-accent)"
                      />
                    </label>

                    <button
                      type="button"
                      onClick={() => {
                        void rpcBridge
                          .invoke("stabilize.clear", {
                            stripId: selectedVideoStripId,
                          })
                          .then(() =>
                            setStabStatus((prev) =>
                              prev
                                ? { ...prev, analyzed: false, frameCount: 0 }
                                : null
                            )
                          );
                      }}
                      className="rl-btn w-full py-1 text-[10px] text-red-400"
                    >
                      {t("stabilize_e5.clear_btn")}
                    </button>
                  </div>
                )}
              </div>
            )}

            {/* Declarative Effect Stack Section */}
            <div className="space-y-2">
              <div className="relative flex items-center justify-between">
                <span className="text-[11px] font-bold uppercase tracking-wider text-(--rl-text-secondary)">
                  {t("effects_e3.stack_title")} ({selectedStrip.effectStack?.length ?? 0})
                </span>
                <button
                  type="button"
                  onClick={() => setAddFxOpen((v) => !v)}
                  className="rl-btn rl-btn-primary px-2 py-0.5 text-[10px]"
                >
                  + {t("effects_e3.add_effect")}
                </button>
                {addFxOpen && (
                  <div className="absolute right-0 top-7 z-30 w-48 space-y-0.5 rounded-lg border border-(--rl-border-strong) bg-(--rl-bg-surface) p-1 shadow-lg">
                    {effectDescriptors.map((d) => (
                      <button
                        key={d.effectId}
                        type="button"
                        onClick={() => {
                          setAddFxOpen(false);
                          invokeEffectRpc("effects.addToStrip", {
                            stripId: selectedStrip.id,
                            effectId: d.effectId,
                          });
                        }}
                        className="flex w-full cursor-pointer items-center justify-between rounded px-2 py-1 text-left text-[11px] text-(--rl-text-primary) hover:bg-(--rl-bg-hover)"
                      >
                        <span className="truncate">{t(d.labelKey)}</span>
                        <span className="text-[9px] uppercase text-(--rl-text-muted)">
                          {d.category}
                        </span>
                      </button>
                    ))}
                  </div>
                )}
              </div>

              {(selectedStrip.effectStack?.length ?? 0) === 0 ? (
                <div className="rounded-lg border border-dashed border-(--rl-border-subtle) p-3 text-center text-[11px] text-(--rl-text-muted)">
                  {t("effects_e3.empty_stack")}
                </div>
              ) : (
                <div className="space-y-2">
                  {(selectedStrip.effectStack ?? []).map((inst, idx, arr) =>
                    renderEffectCard(inst, idx, arr)
                  )}
                </div>
              )}
            </div>
          </div>
        ) : (
          /* CASE C2: NOTHING SELECTED — SCENE-LEVEL CONTROLS */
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
});
