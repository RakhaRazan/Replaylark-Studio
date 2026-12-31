import { useEffect, useRef, useState } from "react";
import {
  rpcBridge,
  type EditorToolId,
  type GizmoReadoutTelemetry,
  type MonitorZoomMode,
  type PitchModeId,
  type ViewportCompositionMode,
} from "../../bridge/rpc";
import { useI18n } from "../../i18n/useI18n";

export interface PitchModeHeaderProps {
  pitchMode: PitchModeId;
  calibrated: boolean;
  calibratingManual: boolean;
  turfKeyEnabled: boolean;
  dimmingEnabled: boolean;
  gizmoActive?: boolean;
  autoKeyframe?: boolean;
  onToggleGizmo?: () => void;
  onToggleAutoKeyframe?: () => void;
  videoWidth?: number;
  videoHeight?: number;
  monitorZoom?: MonitorZoomMode;
  safeAreaEnabled?: boolean;
  ruleOfThirdsEnabled?: boolean;
  onChangeMonitorView?: (next: {
    zoomMode: MonitorZoomMode;
    safeArea: boolean;
    ruleOfThirds: boolean;
  }) => void;
  viewportMode?: ViewportCompositionMode;
  activeTool?: EditorToolId;
  onSubmitDockedTextCallout?: (text: string) => void;
  onCancelDockedTextCallout?: () => void;
  onSetPitchMode: (mode: PitchModeId) => void;
  onAutoCalibrate: () => void;
  onToggleManualCalibration: () => void;
  onResetCalibration: () => void;
  onToggleTurfKey: () => void;
  onToggleDimming: () => void;
}

export function PitchModeHeader({
  pitchMode,
  calibrated,
  calibratingManual,
  turfKeyEnabled,
  dimmingEnabled,
  gizmoActive = false,
  autoKeyframe = false,
  onToggleGizmo,
  onToggleAutoKeyframe,
  videoWidth = 1280,
  videoHeight = 720,
  monitorZoom = "fit",
  safeAreaEnabled = false,
  ruleOfThirdsEnabled = false,
  onChangeMonitorView,
  viewportMode,
  activeTool,
  onSubmitDockedTextCallout,
  onCancelDockedTextCallout,
  onSetPitchMode,
  onAutoCalibrate,
  onToggleManualCalibration,
  onResetCalibration,
  onToggleTurfKey,
  onToggleDimming,
}: PitchModeHeaderProps) {
  const { t } = useI18n();
  const [dockedText, setDockedText] = useState("");
  const gizmoReadoutRef = useRef<HTMLSpanElement | null>(null);
  const showDockedTextInput =
    viewportMode === "child_hwnd_fallback" && activeTool === "text_callout";

  // 60 Hz hygiene: imperative live readout for child_hwnd_fallback Gizmo drags (0 React re-renders!)
  useEffect(() => {
    const unsub = rpcBridge.subscribeTelemetry<GizmoReadoutTelemetry>(
      "telemetry.gizmoReadout",
      (ev) => {
        const el = gizmoReadoutRef.current;
        if (!el) return;
        if (ev.dragging && typeof ev.scalePct === "number") {
          el.style.display = "inline-block";
          el.textContent = `Pos ${Math.round(ev.posX ?? 0)},${Math.round(ev.posY ?? 0)} | ${Math.round(ev.scalePct)}% | ${(ev.rotationDeg ?? 0).toFixed(1)}deg`;
        } else {
          el.style.display = "none";
        }
      }
    );
    return () => unsub();
  }, []);

  const aspectBadge =
    videoWidth > 0 && videoHeight > 0
      ? `${Math.abs(videoWidth / videoHeight - 16 / 9) < 0.05 ? "16:9" : `${videoWidth}x${videoHeight}`} - ${videoHeight}p`
      : "16:9 - 720p";

  const modes: Array<{ id: PitchModeId; label: string }> = [
    { id: "2d", label: t("pitch_mode.mode_2d") },
    { id: "3d_pitch", label: t("pitch_mode.mode_3d") },
    { id: "3d_tracked", label: t("pitch_mode.mode_tracked") },
  ];

  return (
    <div
      className="rl-surface flex shrink-0 flex-nowrap items-center justify-between gap-2 overflow-x-auto border-b px-3 py-1.5 text-xs"
      style={{ borderColor: "var(--rl-border-subtle)" }}
    >
      {/* Segmented 2D / 3D Pitch / 3D Tracked */}
      <div
        className="flex items-center gap-0.5 rounded-lg p-0.5"
        style={{ backgroundColor: "var(--rl-bg-elevated)" }}
      >
        {modes.map((m) => {
          const active = pitchMode === m.id;
          return (
            <button
              key={m.id}
              type="button"
              onClick={() => onSetPitchMode(m.id)}
              className={`rounded-md px-2.5 py-1 text-[11px] font-semibold transition-colors ${
                active ? "text-white" : ""
              }`}
              style={
                active
                  ? { backgroundColor: "var(--rl-accent)" }
                  : { color: "var(--rl-text-secondary)" }
              }
            >
              {m.label}
            </button>
          );
        })}
      </div>

      {/* Inline Calibration Status & Actions (visible in 3D modes) */}
      {pitchMode !== "2d" && (
        <div className="flex items-center gap-1.5">
          {!calibrated ? (
            <>
              <button
                type="button"
                className="rl-btn rl-btn-primary px-2 py-1 text-[11px]"
                onClick={onAutoCalibrate}
              >
                {t("pitch_mode.auto_calibrate")}
              </button>
              <button
                type="button"
                className={`rl-btn px-2 py-1 text-[11px] ${
                  calibratingManual ? "rl-btn-primary" : ""
                }`}
                onClick={onToggleManualCalibration}
              >
                {t("pitch_mode.manual_4pt")}
              </button>
            </>
          ) : (
            <div className="flex items-center gap-1.5">
              <span
                className="rounded-full px-2 py-0.5 text-[10px] font-semibold"
                style={{
                  backgroundColor: "var(--rl-status-ok-soft)",
                  color: "var(--rl-status-ok)",
                }}
              >
                {t("pitch_mode.calibrated")}
              </span>
              <button
                type="button"
                className="rl-btn rl-btn-ghost px-1.5 py-0.5 text-[10px]"
                onClick={onResetCalibration}
              >
                {t("common.reset")}
              </button>
            </div>
          )}
        </div>
      )}

      {/* Compact Monitor Controls (Zoom, Aspect Badge, Safe-Area, Rule-of-Thirds) + Turf/Dimming */}
      <div className="flex shrink-0 items-center gap-1.5">
        {onChangeMonitorView && (
          <>
            <span
              className="hidden rounded px-1.5 py-0.5 font-mono text-[10px] font-semibold tabular-nums xl:inline-block"
              style={{
                backgroundColor: "var(--rl-bg-elevated)",
                color: "var(--rl-text-secondary)",
              }}
              title={t("monitor_e1.resolution_badge")}
            >
              {aspectBadge}
            </span>
            <select
              value={monitorZoom}
              aria-label={t("monitor_e1.zoom_label")}
              title={t("monitor_e1.zoom_label")}
              onChange={(e) =>
                onChangeMonitorView({
                  zoomMode: e.target.value as MonitorZoomMode,
                  safeArea: safeAreaEnabled,
                  ruleOfThirds: ruleOfThirdsEnabled,
                })
              }
              className="rounded border px-1.5 py-0.5 font-mono text-[10px] font-semibold outline-none"
              style={{
                backgroundColor: "var(--rl-bg-elevated)",
                borderColor: "var(--rl-border-subtle)",
                color: "var(--rl-text-primary)",
              }}
            >
              <option value="fit">{t("monitor_e1.zoom_fit")}</option>
              <option value="50">50%</option>
              <option value="100">100%</option>
              <option value="200">200%</option>
            </select>
            <button
              type="button"
              onClick={() =>
                onChangeMonitorView({
                  zoomMode: monitorZoom,
                  safeArea: !safeAreaEnabled,
                  ruleOfThirds: ruleOfThirdsEnabled,
                })
              }
              title={t("monitor_e1.safe_area_tip")}
              className={`rl-btn px-1.5 py-0.5 text-[10px] ${
                safeAreaEnabled ? "rl-btn-primary" : ""
              }`}
            >
              {t("monitor_e1.safe_area")}
            </button>
            <button
              type="button"
              onClick={() =>
                onChangeMonitorView({
                  zoomMode: monitorZoom,
                  safeArea: safeAreaEnabled,
                  ruleOfThirds: !ruleOfThirdsEnabled,
                })
              }
              title={t("monitor_e1.grid_tip")}
              className={`rl-btn px-1.5 py-0.5 text-[10px] ${
                ruleOfThirdsEnabled ? "rl-btn-primary" : ""
              }`}
            >
              {t("monitor_e1.grid")}
            </button>
          </>
        )}
        {onToggleGizmo && (
          <button
            type="button"
            onClick={onToggleGizmo}
            title={t("transform_e4.gizmo_toggle_tip")}
            className={`rl-btn px-2 py-1 text-[11px] ${
              gizmoActive ? "rl-btn-primary" : ""
            }`}
          >
            {t("transform_e4.gizmo_btn")}
          </button>
        )}
        {gizmoActive && onToggleAutoKeyframe && (
          <button
            type="button"
            onClick={onToggleAutoKeyframe}
            title={t("transform_e4.auto_kf_tip")}
            className={`rl-btn px-1.5 py-1 text-[10px] ${
              autoKeyframe ? "rl-btn-primary" : ""
            }`}
          >
            {t("transform_e4.auto_kf")}
          </button>
        )}
        <span
          ref={gizmoReadoutRef}
          className="hidden rounded bg-(--rl-bg-elevated) px-1.5 py-0.5 font-mono text-[10px] font-semibold text-(--rl-accent-text) tabular-nums"
        />
        <button
          type="button"
          onClick={onToggleTurfKey}
          className={`rl-btn px-2 py-1 text-[11px] ${
            turfKeyEnabled ? "rl-btn-primary" : ""
          }`}
        >
          {t("telestration.turf_keying")}
        </button>
        <button
          type="button"
          onClick={onToggleDimming}
          className={`rl-btn px-2 py-1 text-[11px] ${
            dimmingEnabled ? "rl-btn-primary" : ""
          }`}
        >
          {t("dimming.title")}
        </button>
      </div>

      {/* Docked inline Text Callout input for 2015 child_hwnd_fallback (never covered by gl_hwnd_) */}
      {showDockedTextInput && (
        <form
          className="flex w-full items-center gap-1.5 border-t pt-1.5"
          style={{ borderColor: "var(--rl-border-subtle)" }}
          onSubmit={(e) => {
            e.preventDefault();
            const val = dockedText.trim();
            if (val) {
              onSubmitDockedTextCallout?.(val);
              setDockedText("");
            }
          }}
        >
          <input
            type="text"
            autoFocus
            value={dockedText}
            onChange={(e) => setDockedText(e.target.value)}
            onKeyDown={(e) => {
              if (e.key === "Escape") {
                e.preventDefault();
                setDockedText("");
                onCancelDockedTextCallout?.();
              }
            }}
            placeholder={t("telestration.callout_placeholder")}
            aria-label={t("telestration.callout_placeholder")}
            className="min-w-0 flex-1 rounded-md border px-2 py-1 text-xs outline-none focus:border-(--rl-accent)"
            style={{
              backgroundColor: "var(--rl-bg-elevated)",
              borderColor: "var(--rl-border-strong)",
              color: "var(--rl-text-primary)",
            }}
          />
          <button
            type="submit"
            className="rl-btn rl-btn-primary px-2.5 py-1 text-[11px]"
          >
            {t("common.apply")}
          </button>
          <button
            type="button"
            className="rl-btn px-2 py-1 text-[11px]"
            onClick={() => {
              setDockedText("");
              onCancelDockedTextCallout?.();
            }}
          >
            {t("common.cancel")}
          </button>
        </form>
      )}
    </div>
  );
}
