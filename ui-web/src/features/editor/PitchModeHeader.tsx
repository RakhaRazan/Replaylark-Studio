import type { PitchModeId } from "../../bridge/rpc";
import { useI18n } from "../../i18n/useI18n";

export interface PitchModeHeaderProps {
  pitchMode: PitchModeId;
  calibrated: boolean;
  calibratingManual: boolean;
  turfKeyEnabled: boolean;
  dimmingEnabled: boolean;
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
  onSetPitchMode,
  onAutoCalibrate,
  onToggleManualCalibration,
  onResetCalibration,
  onToggleTurfKey,
  onToggleDimming,
}: PitchModeHeaderProps) {
  const { t } = useI18n();

  const modes: Array<{ id: PitchModeId; label: string }> = [
    { id: "2d", label: t("pitch_mode.mode_2d") },
    { id: "3d_pitch", label: t("pitch_mode.mode_3d") },
    { id: "3d_tracked", label: t("pitch_mode.mode_tracked") },
  ];

  return (
    <div
      className="rl-surface flex shrink-0 flex-wrap items-center justify-between gap-2 border-b px-3 py-1.5 text-xs"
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
                  backgroundColor: "rgba(52, 211, 153, 0.16)",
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

      {/* Quick Turf Keying & Scene Dimming toggles */}
      <div className="flex items-center gap-1.5">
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
    </div>
  );
}
