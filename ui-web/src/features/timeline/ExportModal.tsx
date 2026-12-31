import { useEffect, useRef, useState } from "react";
import { rpcBridge } from "../../bridge/rpc";
import { useI18n } from "../../i18n/useI18n";
import type { ToastKind } from "../../stores/appStore";

type DeliveryPresetId =
  | "whatsapp_720p"
  | "match_1080p"
  | "broadcast_4k"
  | "custom";

export interface ExportModalProps {
  open: boolean;
  hardwareTier: 0 | 1 | 2;
  totalDurationMs?: number;
  markInMs?: number | null;
  markOutMs?: number | null;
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
  totalDurationMs = 60000,
  markInMs = null,
  markOutMs = null,
  activeFeatures,
  onClose,
  onPushToast,
}: ExportModalProps) {
  const { t } = useI18n();
  const hasValidInOut =
    markInMs !== null && markOutMs !== null && markOutMs > markInMs;

  const [preset, setPreset] = useState<DeliveryPresetId>("match_1080p");
  const [useInOutRange, setUseInOutRange] = useState<boolean>(hasValidInOut);
  const [advancedOpen, setAdvancedOpen] = useState(false);

  const [format, setFormat] = useState<"mp4" | "mkv" | "mov">("mp4");
  const [resolution, setResolution] = useState<"source" | "1080p" | "720p" | "4k">("1080p");
  const [fps, setFps] = useState<30 | 60>(30);
  const [videoBitrateKbps, setVideoBitrateKbps] = useState<number>(12000);
  const [includeAudio, setIncludeAudio] = useState(true);
  const [useHwEncode, setUseHwEncode] = useState(hardwareTier > 0);
  const [outputPath, setOutputPath] = useState("");
  const [submitting, setSubmitting] = useState(false);

  const dialogRef = useRef<HTMLDivElement | null>(null);

  useEffect(() => {
    setUseInOutRange(hasValidInOut);
  }, [hasValidInOut, open]);

  // Escape close + keyboard Tab focus trap
  useEffect(() => {
    if (!open) return;
    const prevFocused = document.activeElement as HTMLElement | null;
    window.setTimeout(() => {
      const first = dialogRef.current?.querySelector<HTMLElement>(
        "input:not([disabled]), select:not([disabled]), button:not([disabled])"
      );
      first?.focus();
    }, 0);

    const onKeyDown = (e: KeyboardEvent) => {
      if (e.key === "Escape") {
        e.preventDefault();
        onClose();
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
  }, [open, onClose]);

  if (!open) return null;

  const selectPreset = (p: DeliveryPresetId) => {
    setPreset(p);
    if (p === "whatsapp_720p") {
      setResolution("720p");
      setVideoBitrateKbps(4000);
      setFps(30);
      setFormat("mp4");
    } else if (p === "match_1080p") {
      setResolution("1080p");
      setVideoBitrateKbps(12000);
      setFps(30);
      setFormat("mp4");
    } else if (p === "broadcast_4k") {
      setResolution("4k");
      setVideoBitrateKbps(28000);
      setFps(60);
      setFormat("mp4");
    } else {
      setAdvancedOpen(true);
    }
  };

  const exportDurationMs =
    useInOutRange && hasValidInOut
      ? Math.max(1000, markOutMs! - markInMs!)
      : Math.max(1000, totalDurationMs);
  const exportDurationSec = exportDurationMs / 1000;
  const audioBitrateKbps = includeAudio ? 192 : 0;
  const estimatedMb =
    ((videoBitrateKbps + audioBitrateKbps) * exportDurationSec) / 8 / 1024;

  const handlePickOutput = async () => {
    try {
      const res = await rpcBridge.invoke<{
        canceled?: boolean;
        outputPath?: string;
      }>("export.pickVideoOutputDialog", { format });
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
      const res = await rpcBridge.invoke<{
        canceled?: boolean;
        outputPath?: string;
      }>("export.pickVideoOutputDialog", { format });
      if (res.canceled || !res.outputPath) return;
      targetPath = res.outputPath;
      setOutputPath(targetPath);
    }

    setSubmitting(true);
    try {
      await rpcBridge.invoke("export.start", {
        outputPath: targetPath,
        preset,
        format,
        codec: "h264",
        resolution,
        fps,
        videoBitrateKbps,
        includeAudio,
        useHwEncode,
        useInOutRange: useInOutRange && hasValidInOut,
        markInMs: useInOutRange && hasValidInOut ? markInMs : undefined,
        markOutMs: useInOutRange && hasValidInOut ? markOutMs : undefined,
      });
      onPushToast(t("export_e5.queued_toast"), "success");
      // Non-blocking: close modal immediately so user can keep working and monitor via BackgroundJobsDrawer!
      onClose();
    } catch (err) {
      onPushToast(
        err instanceof Error ? err.message : "Failed to start export",
        "error"
      );
    } finally {
      setSubmitting(false);
    }
  };

  const handleExportStillPng = async () => {
    try {
      const res = await rpcBridge.invoke<{
        canceled?: boolean;
        outputPath?: string;
      }>("export.exportStillPngDialog");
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

  const presets: Array<{
    id: DeliveryPresetId;
    titleKey: string;
    meta: string;
  }> = [
    { id: "whatsapp_720p", titleKey: "export_e5.preset_whatsapp", meta: "720p - ~4 Mbps" },
    { id: "match_1080p", titleKey: "export_e5.preset_match_hd", meta: "1080p - ~12 Mbps" },
    { id: "broadcast_4k", titleKey: "export_e5.preset_broadcast_4k", meta: "4K 60fps - ~28 Mbps" },
    { id: "custom", titleKey: "export_e5.preset_custom", meta: `${resolution} - ${(videoBitrateKbps / 1000).toFixed(0)} Mbps` },
  ];

  return (
    <div
      className="fixed inset-0 z-50 flex items-center justify-center p-4"
      style={{ backgroundColor: "var(--rl-bg-scrim)" }}
      onClick={onClose}
    >
      <div
        ref={dialogRef}
        role="dialog"
        aria-modal="true"
        aria-labelledby="rl-export-modal-title"
        className="rl-glass flex w-full max-w-lg flex-col gap-3.5 rounded-2xl p-5 text-xs"
        onClick={(e) => e.stopPropagation()}
      >
        {/* Header */}
        <div className="flex items-center justify-between">
          <div>
            <h2 id="rl-export-modal-title" className="text-base font-bold">
              {t("export_v2.title")}
            </h2>
            <p className="text-[11px] text-(--rl-text-secondary)">
              {t("export_v2.subtitle")}
            </p>
          </div>
          <button
            type="button"
            className="rl-btn rl-btn-ghost px-2 py-1"
            title={t("common.close")}
            aria-label={t("common.close")}
            onClick={onClose}
          >
            x
          </button>
        </div>

        {/* Top-Level 1-Click Football Delivery Preset Cards */}
        <div className="grid grid-cols-2 gap-2">
          {presets.map((p) => {
            const active = preset === p.id;
            return (
              <button
                key={p.id}
                type="button"
                onClick={() => selectPreset(p.id)}
                className={`flex flex-col items-start gap-0.5 rounded-xl border p-2.5 text-left transition-colors ${
                  active
                    ? "border-(--rl-accent) bg-(--rl-accent-soft)"
                    : "border-(--rl-border-subtle) bg-(--rl-bg-elevated) hover:border-(--rl-border-strong)"
                }`}
              >
                <span className="text-xs font-bold text-(--rl-text-primary)">
                  {t(p.titleKey)}
                </span>
                <span className="font-mono text-[10px] text-(--rl-text-secondary)">
                  {p.meta}
                </span>
              </button>
            );
          })}
        </div>

        {/* Export In/Out Range Toggle + Estimated Output File Size */}
        <div className="flex items-center justify-between gap-2 rounded-lg border border-(--rl-border-subtle) bg-(--rl-bg-elevated) px-3 py-2">
          <label className="flex items-center gap-2 text-[11px]">
            <input
              type="checkbox"
              disabled={!hasValidInOut}
              checked={useInOutRange && hasValidInOut}
              onChange={(e) => setUseInOutRange(e.target.checked)}
              className="accent-(--rl-accent)"
            />
            <span className={hasValidInOut ? "font-semibold" : "text-(--rl-text-muted)"}>
              {t("export_e5.in_out_range")}
              {hasValidInOut
                ? ` (${formatDurationMs(markInMs!)} - ${formatDurationMs(markOutMs!)})`
                : ""}
            </span>
          </label>
          <span className="rounded-full bg-(--rl-bg-surface) px-2 py-0.5 font-mono text-[10px] font-semibold text-(--rl-accent-text) tabular-nums">
            ~{estimatedMb.toFixed(1)} MB
          </span>
        </div>

        {/* Active v2.0 Feature Summary Badges */}
        {featureBadges.length > 0 && (
          <div className="flex flex-wrap gap-1.5">
            {featureBadges.map((b) => (
              <span
                key={b.label}
                className="rounded-full bg-(--rl-accent-soft) px-2.5 py-0.5 text-[10px] font-semibold text-(--rl-accent-text)"
              >
                {b.label}
              </span>
            ))}
          </div>
        )}

        {/* Output File Picker */}
        <div className="flex flex-col gap-1">
          <label className="text-[11px] font-semibold">
            {t("export_v2.output_file")}
          </label>
          <div className="flex gap-2">
            <input
              type="text"
              value={outputPath}
              onChange={(e) => setOutputPath(e.target.value)}
              placeholder={t("export_v2.output_placeholder")}
              className="min-w-0 flex-1 rounded-md border border-(--rl-border-subtle) bg-(--rl-bg-elevated) px-2.5 py-1.5 font-mono text-[11px]"
            />
            <button
              type="button"
              className="rl-btn"
              onClick={() => void handlePickOutput()}
            >
              {t("tagging.browse")}
            </button>
          </div>
        </div>

        {/* Collapsible Advanced Codec Settings Drawer */}
        <div className="rounded-lg border border-(--rl-border-subtle) bg-(--rl-bg-elevated)">
          <button
            type="button"
            onClick={() => setAdvancedOpen((v) => !v)}
            className="flex w-full items-center justify-between px-3 py-2 text-[11px] font-semibold"
          >
            <span>{t("export_e5.advanced_codec")}</span>
            <span className="font-mono text-[10px] text-(--rl-text-muted)">
              {advancedOpen ? "▲" : "▼"}
            </span>
          </button>

          {advancedOpen && (
            <div className="space-y-2.5 border-t border-(--rl-border-subtle) p-3">
              <div className="grid grid-cols-3 gap-2">
                <label className="flex flex-col gap-1">
                  <span className="text-[10px] font-semibold">
                    {t("export_v2.container")}
                  </span>
                  <select
                    value={format}
                    onChange={(e) =>
                      setFormat(e.target.value as "mp4" | "mkv" | "mov")
                    }
                    className="rounded-md border border-(--rl-border-subtle) bg-(--rl-bg-surface) px-2 py-1 text-[11px]"
                  >
                    <option value="mp4">MP4 (H.264)</option>
                    <option value="mkv">MKV (H.264)</option>
                    <option value="mov">MOV (H.264)</option>
                  </select>
                </label>

                <label className="flex flex-col gap-1">
                  <span className="text-[10px] font-semibold">
                    {t("export_v2.resolution")}
                  </span>
                  <select
                    value={resolution}
                    onChange={(e) => {
                      setPreset("custom");
                      setResolution(
                        e.target.value as "source" | "1080p" | "720p" | "4k"
                      );
                    }}
                    className="rounded-md border border-(--rl-border-subtle) bg-(--rl-bg-surface) px-2 py-1 text-[11px]"
                  >
                    <option value="source">{t("export_v2.res_source")}</option>
                    <option value="720p">{t("export_v2.res_720p")}</option>
                    <option value="1080p">{t("export_v2.res_1080p")}</option>
                    <option value="4k">4K (2160p)</option>
                  </select>
                </label>

                <label className="flex flex-col gap-1">
                  <span className="text-[10px] font-semibold">
                    {t("export_v2.fps")}
                  </span>
                  <select
                    value={fps}
                    onChange={(e) => {
                      setPreset("custom");
                      setFps(Number(e.target.value) as 30 | 60);
                    }}
                    className="rounded-md border border-(--rl-border-subtle) bg-(--rl-bg-surface) px-2 py-1 text-[11px]"
                  >
                    <option value={30}>30 fps</option>
                    <option value={60}>60 fps</option>
                  </select>
                </label>
              </div>

              <label className="flex flex-col gap-1">
                <div className="flex justify-between text-[10px]">
                  <span className="font-semibold">{t("export_e5.bitrate_label")}</span>
                  <span className="font-mono tabular-nums">
                    {(videoBitrateKbps / 1000).toFixed(1)} Mbps
                  </span>
                </div>
                <input
                  type="range"
                  min={2000}
                  max={40000}
                  step={1000}
                  value={videoBitrateKbps}
                  onChange={(e) => {
                    setPreset("custom");
                    setVideoBitrateKbps(Number(e.target.value));
                  }}
                  className="w-full accent-(--rl-accent)"
                />
              </label>

              <div className="flex items-center justify-between pt-1">
                <label className="flex items-center gap-2 text-[11px]">
                  <input
                    type="checkbox"
                    checked={useHwEncode}
                    onChange={(e) => setUseHwEncode(e.target.checked)}
                    className="accent-(--rl-accent)"
                  />
                  <span className="font-semibold">
                    {useHwEncode
                      ? t("export_v2.hw_encoder")
                      : t("export_v2.sw_encoder")}
                  </span>
                </label>
                <label className="flex items-center gap-2 text-[11px]">
                  <input
                    type="checkbox"
                    checked={includeAudio}
                    onChange={(e) => setIncludeAudio(e.target.checked)}
                    className="accent-(--rl-accent)"
                  />
                  <span>{t("transport.audio")}</span>
                </label>
              </div>
            </div>
          )}
        </div>

        {/* Footer Actions */}
        <div className="flex items-center justify-between gap-2 pt-1">
          <button
            type="button"
            disabled={submitting}
            className="rl-btn"
            onClick={() => void handleExportStillPng()}
          >
            {t("export_v2.still_png")}
          </button>

          <div className="flex items-center gap-2">
            <button type="button" className="rl-btn" onClick={onClose}>
              {t("common.close")}
            </button>
            <button
              type="button"
              disabled={submitting}
              className="rl-btn rl-btn-primary px-4 disabled:opacity-50"
              onClick={() => void handleStartExport()}
            >
              {t("export_v2.start_render")}
            </button>
          </div>
        </div>
      </div>
    </div>
  );
}
