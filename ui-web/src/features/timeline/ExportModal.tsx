import { useEffect, useRef, useState } from "react";
import {
  rpcBridge,
  type ExportCompleteEvent,
  type ExportProgressEvent,
} from "../../bridge/rpc";
import { useI18n } from "../../i18n/useI18n";
import type { ToastKind } from "../../stores/appStore";

export interface ExportModalProps {
  open: boolean;
  hardwareTier: 0 | 1 | 2;
  activeFeatures: {
    hasSpeedRamps: boolean;
    hasZoomKeyframes: boolean;
    hasTransitions: boolean;
    hasAutoDucking: boolean;
    hasWatermark: boolean;
  };
  onClose: () => void;
  onPushToast: (message: string, kind?: ToastKind) => void;
}

function formatDurationMs(ms: number): string {
  const s = Math.max(0, Math.floor(ms / 1000));
  const m = Math.floor(s / 60);
  const rem = s % 60;
  return `${String(m).padStart(2, "0")}:${String(rem).padStart(2, "0")}`;
}

export default function ExportModal({
  open,
  hardwareTier,
  activeFeatures,
  onClose,
  onPushToast,
}: ExportModalProps) {
  const { t } = useI18n();
  const [format, setFormat] = useState<"mp4" | "mkv" | "mov">("mp4");
  const [resolution, setResolution] = useState<"source" | "1080p" | "720p">("source");
  const [fps, setFps] = useState<30 | 60>(30);
  const [includeAudio, setIncludeAudio] = useState(true);
  const [useHwEncode, setUseHwEncode] = useState(hardwareTier > 0);
  const [outputPath, setOutputPath] = useState("");

  const [exporting, setExporting] = useState(false);
  const [progress, setProgress] = useState<ExportProgressEvent | null>(null);
  const [completedPath, setCompletedPath] = useState<string | null>(null);
  const dialogRef = useRef<HTMLDivElement | null>(null);

  // Escape close + keyboard Tab focus trap (QW-5); airspace lock is managed centrally in App/EditorWorkspace (QW-1)
  useEffect(() => {
    if (!open) return;
    const prevFocused = document.activeElement as HTMLElement | null;
    window.setTimeout(() => {
      const first = dialogRef.current?.querySelector<HTMLElement>(
        'input:not([disabled]), select:not([disabled]), button:not([disabled])'
      );
      first?.focus();
    }, 0);

    const onKeyDown = (e: KeyboardEvent) => {
      if (e.key === "Escape") {
        if (!exporting) {
          e.preventDefault();
          onClose();
        }
        return;
      }
      if (e.key !== "Tab" || !dialogRef.current) return;
      const focusables = dialogRef.current.querySelectorAll<HTMLElement>(
        'input:not([disabled]), select:not([disabled]), button:not([disabled]), [tabindex]:not([tabindex="-1"])'
      );
      if (focusables.length === 0) return;
      const first = focusables[0];
      const last = focusables[focusables.length - 1];
      if (e.shiftKey && document.activeElement === first) {
        e.preventDefault();
        last.focus();
      } else if (!e.shiftKey && document.activeElement === last) {
        e.preventDefault();
        first.focus();
      }
    };
    window.addEventListener("keydown", onKeyDown);
    return () => {
      window.removeEventListener("keydown", onKeyDown);
      prevFocused?.focus();
    };
  }, [open, exporting, onClose]);

  useEffect(() => {
    if (!open) return;
    const unsubProg = rpcBridge.subscribeTelemetry<ExportProgressEvent>(
      "export.progress",
      (ev) => setProgress(ev)
    );
    const unsubDone = rpcBridge.subscribeTelemetry<ExportCompleteEvent>(
      "export.complete",
      (ev) => {
        setExporting(false);
        if (ev.ok) {
          setCompletedPath(ev.outputPath);
          onPushToast(t("export_v2.complete_toast"), "success");
        } else if (ev.cancelled) {
          onPushToast(t("export_v2.cancelled_toast"), "info");
        } else if (ev.error) {
          onPushToast(ev.error, "error");
        }
      }
    );
    return () => {
      unsubProg();
      unsubDone();
    };
  }, [open, onPushToast, t]);

  if (!open) return null;

  const handlePickOutput = async () => {
    try {
      const res = await rpcBridge.invoke<{ canceled?: boolean; outputPath?: string }>(
        "export.pickVideoOutputDialog",
        { format }
      );
      if (!res.canceled && res.outputPath) {
        setOutputPath(res.outputPath);
      }
    } catch {
      // Ignore
    }
  };

  const handleStartExport = async () => {
    let targetPath = outputPath;
    if (!targetPath) {
      const res = await rpcBridge.invoke<{ canceled?: boolean; outputPath?: string }>(
        "export.pickVideoOutputDialog",
        { format }
      );
      if (res.canceled || !res.outputPath) return;
      targetPath = res.outputPath;
      setOutputPath(targetPath);
    }

    setCompletedPath(null);
    setProgress(null);
    setExporting(true);
    try {
      await rpcBridge.invoke("export.startVideo", {
        outputPath: targetPath,
        format,
        codec: "h264",
        resolution,
        fps,
        includeAudio,
        useHwEncode,
      });
    } catch (err) {
      setExporting(false);
      onPushToast(
        err instanceof Error ? err.message : "Failed to start export",
        "error"
      );
    }
  };

  const handleCancelExport = async () => {
    await rpcBridge.invoke("export.cancelVideo").catch(() => {});
  };

  const handleExportStillPng = async () => {
    try {
      const res = await rpcBridge.invoke<{ canceled?: boolean; outputPath?: string }>(
        "export.exportStillPngDialog"
      );
      if (!res.canceled && res.outputPath) {
        onPushToast(t("export_v2.still_saved_toast"), "success");
      }
    } catch (err) {
      onPushToast(
        err instanceof Error ? err.message : "Failed to export PNG",
        "error"
      );
    }
  };

  const featureBadges: Array<{ active: boolean; label: string }> = [
    { active: activeFeatures.hasSpeedRamps, label: t("timeline_v2.speed_ramps") },
    { active: activeFeatures.hasZoomKeyframes, label: t("timeline_v2.zoom_keyframes") },
    { active: activeFeatures.hasTransitions, label: t("timeline_v2.transitions") },
    { active: activeFeatures.hasAutoDucking, label: t("timeline_v2.auto_ducking") },
    { active: activeFeatures.hasWatermark, label: t("branding.watermark_title") },
  ].filter((b) => b.active);

  return (
    <div
      className="fixed inset-0 z-50 flex items-center justify-center p-4"
      style={{ backgroundColor: "var(--rl-bg-scrim)" }}
      onClick={() => {
        if (!exporting) onClose();
      }}
    >
      <div
        ref={dialogRef}
        role="dialog"
        aria-modal="true"
        aria-labelledby="rl-export-modal-title"
        className="rl-glass flex w-full max-w-lg flex-col gap-4 rounded-2xl p-5 text-xs"
        onClick={(e) => e.stopPropagation()}
      >
        {/* Header */}
        <div className="flex items-center justify-between">
          <div>
            <h2 id="rl-export-modal-title" className="text-base font-bold">
              {t("export_v2.title")}
            </h2>
            <p className="text-[11px]" style={{ color: "var(--rl-text-secondary)" }}>
              {t("export_v2.subtitle")}
            </p>
          </div>
          <button
            type="button"
            disabled={exporting}
            className="rl-btn rl-btn-ghost px-2 py-1 disabled:opacity-40"
            title={t("common.close")}
            aria-label={t("common.close")}
            onClick={onClose}
          >
            x
          </button>
        </div>

        {/* Active v2.0 Feature Summary Badges */}
        {featureBadges.length > 0 && (
          <div className="flex flex-wrap gap-1.5">
            {featureBadges.map((b) => (
              <span
                key={b.label}
                className="rounded-full px-2.5 py-0.5 text-[10px] font-semibold text-(--rl-accent-text)"
                style={{
                  backgroundColor: "var(--rl-accent-soft)",
                }}
              >
                {b.label}
              </span>
            ))}
          </div>
        )}

        {/* Output File Picker */}
        <div className="flex flex-col gap-1">
          <label className="text-[11px] font-semibold">{t("export_v2.output_file")}</label>
          <div className="flex gap-2">
            <input
              type="text"
              value={outputPath}
              onChange={(e) => setOutputPath(e.target.value)}
              placeholder={t("export_v2.output_placeholder")}
              disabled={exporting}
              className="min-w-0 flex-1 rounded-md border px-2.5 py-1.5 font-mono text-[11px]"
              style={{
                backgroundColor: "var(--rl-bg-elevated)",
                borderColor: "var(--rl-border-subtle)",
              }}
            />
            <button
              type="button"
              disabled={exporting}
              className="rl-btn"
              onClick={() => void handlePickOutput()}
            >
              {t("tagging.browse")}
            </button>
          </div>
        </div>

        {/* Format, Resolution, FPS Grid */}
        <div className="grid grid-cols-3 gap-2.5">
          <label className="flex flex-col gap-1">
            <span className="text-[11px] font-semibold">{t("export_v2.container")}</span>
            <select
              value={format}
              disabled={exporting}
              onChange={(e) => setFormat(e.target.value as "mp4" | "mkv" | "mov")}
              className="rounded-md border px-2 py-1.5 text-xs"
              style={{
                backgroundColor: "var(--rl-bg-elevated)",
                borderColor: "var(--rl-border-subtle)",
              }}
            >
              <option value="mp4">MP4 (H.264)</option>
              <option value="mkv">MKV (H.264)</option>
              <option value="mov">MOV (H.264)</option>
            </select>
          </label>

          <label className="flex flex-col gap-1">
            <span className="text-[11px] font-semibold">{t("export_v2.resolution")}</span>
            <select
              value={resolution}
              disabled={exporting}
              onChange={(e) =>
                setResolution(e.target.value as "source" | "1080p" | "720p")
              }
              className="rounded-md border px-2 py-1.5 text-xs"
              style={{
                backgroundColor: "var(--rl-bg-elevated)",
                borderColor: "var(--rl-border-subtle)",
              }}
            >
              <option value="source">{t("export_v2.res_source")}</option>
              <option value="1080p">{t("export_v2.res_1080p")}</option>
              <option value="720p">{t("export_v2.res_720p")}</option>
            </select>
          </label>

          <label className="flex flex-col gap-1">
            <span className="text-[11px] font-semibold">{t("export_v2.fps")}</span>
            <select
              value={fps}
              disabled={exporting}
              onChange={(e) => setFps(Number(e.target.value) as 30 | 60)}
              className="rounded-md border px-2 py-1.5 text-xs"
              style={{
                backgroundColor: "var(--rl-bg-elevated)",
                borderColor: "var(--rl-border-subtle)",
              }}
            >
              <option value={30}>30 fps</option>
              <option value={60}>60 fps</option>
            </select>
          </label>
        </div>

        {/* Encoder & Audio Toggles */}
        <div className="flex items-center justify-between rounded-lg border p-2.5" style={{ backgroundColor: "var(--rl-bg-elevated)", borderColor: "var(--rl-border-subtle)" }}>
          <label className="flex items-center gap-2">
            <input
              type="checkbox"
              disabled={exporting}
              checked={useHwEncode}
              onChange={(e) => setUseHwEncode(e.target.checked)}
              className="accent-(--rl-accent)"
            />
            <span className="font-semibold">
              {useHwEncode ? t("export_v2.hw_encoder") : t("export_v2.sw_encoder")}
            </span>
          </label>
          <label className="flex items-center gap-2">
            <input
              type="checkbox"
              disabled={exporting}
              checked={includeAudio}
              onChange={(e) => setIncludeAudio(e.target.checked)}
              className="accent-(--rl-accent)"
            />
            <span>{t("transport.audio")}</span>
          </label>
        </div>

        {/* Live Export Progress */}
        {exporting && (
          <div className="space-y-1.5 rounded-lg border p-3" style={{ backgroundColor: "var(--rl-bg-elevated)", borderColor: "var(--rl-accent)" }}>
            <div className="flex items-center justify-between text-[11px]">
              <span className="font-semibold">
                {progress?.activeEncoder || t("export_v2.rendering")}
              </span>
              <span className="font-mono tabular-nums">
                {Math.round((progress?.progress ?? 0) * 100)}%
              </span>
            </div>
            <div
              className="h-2 w-full overflow-hidden rounded-full"
              style={{ backgroundColor: "var(--rl-border-strong)" }}
            >
              <div
                className="h-full transition-all duration-150"
                style={{
                  width: `${Math.round((progress?.progress ?? 0) * 100)}%`,
                  backgroundColor: "var(--rl-accent)",
                }}
              />
            </div>
            {progress && (
              <div className="flex justify-between font-mono text-[10px] tabular-nums" style={{ color: "var(--rl-text-secondary)" }}>
                <span>
                  {progress.currentFrame} / {progress.totalFrames} f
                </span>
                <span>
                  {formatDurationMs(progress.elapsedMs)} / ETA {formatDurationMs(progress.etaMs)}
                </span>
              </div>
            )}
          </div>
        )}

        {/* Completed State */}
        {completedPath && !exporting && (
          <div
            className="flex items-center justify-between rounded-lg border p-2.5"
            style={{
              backgroundColor: "var(--rl-status-ok-soft)",
              borderColor: "var(--rl-status-ok)",
            }}
          >
            <span className="truncate font-semibold" style={{ color: "var(--rl-status-ok)" }}>
              {t("export_v2.complete_toast")}
            </span>
            <button
              type="button"
              className="rl-btn rl-btn-primary ml-2 shrink-0 px-2.5 py-1 text-[11px]"
              onClick={() =>
                void rpcBridge.invoke("export.openOutputFolder", {
                  outputPath: completedPath,
                })
              }
            >
              {t("export_v2.open_folder")}
            </button>
          </div>
        )}

        {/* Footer Actions */}
        <div className="flex items-center justify-between gap-2 pt-1">
          <button
            type="button"
            disabled={exporting}
            className="rl-btn"
            onClick={() => void handleExportStillPng()}
          >
            {t("export_v2.still_png")}
          </button>

          <div className="flex items-center gap-2">
            {exporting ? (
              <button
                type="button"
                className="rl-btn text-red-400"
                onClick={() => void handleCancelExport()}
              >
                {t("common.cancel")}
              </button>
            ) : (
              <>
                <button type="button" className="rl-btn" onClick={onClose}>
                  {t("common.close")}
                </button>
                <button
                  type="button"
                  className="rl-btn rl-btn-primary px-4"
                  onClick={() => void handleStartExport()}
                >
                  {t("export_v2.start_render")}
                </button>
              </>
            )}
          </div>
        </div>
      </div>
    </div>
  );
}
