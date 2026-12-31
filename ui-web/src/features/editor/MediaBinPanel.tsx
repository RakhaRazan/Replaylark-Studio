import { memo, useCallback, useEffect, useMemo, useRef, useState } from "react";
import {
  rpcBridge,
  type MediaBinAssetItem,
  type TimelineSequencePayload,
} from "../../bridge/rpc";
import { useI18n } from "../../i18n/useI18n";
import type { ToastKind } from "../../stores/appStore";

export const MEDIA_BIN_DRAG_MIME = "application/x-replaylark-media-asset";

function formatDur(ms: number): string {
  const totalSec = Math.max(0, Math.floor(ms / 1000));
  const m = Math.floor(totalSec / 60);
  const s = totalSec % 60;
  return `${String(m).padStart(2, "0")}:${String(s).padStart(2, "0")}`;
}

export interface MediaBinPanelProps {
  projectId: string;
  onSequenceChange: (seq: TimelineSequencePayload) => void;
  onPushToast: (message: string, kind?: ToastKind) => void;
}

export const MediaBinPanel = memo(function MediaBinPanel({
  projectId,
  onSequenceChange,
  onPushToast,
}: MediaBinPanelProps) {
  const { t } = useI18n();
  const [assets, setAssets] = useState<MediaBinAssetItem[]>([]);
  const [loading, setLoading] = useState(false);
  const [viewMode, setViewMode] = useState<"grid" | "list">("grid");
  const [search, setSearch] = useState("");
  const [typeFilter, setTypeFilter] = useState<"all" | "video" | "audio">("all");
  const [sortBy, setSortBy] = useState<"name" | "duration">("name");

  // Imperative hover-scrub refs + decoded URL cache (ZERO React re-renders & ZERO image churn on mousemove!)
  const thumbImgRefs = useRef<Map<string, HTMLImageElement>>(new Map());
  const hairlineRefs = useRef<Map<string, HTMLDivElement>>(new Map());
  const lastThumbIdxRef = useRef<Map<string, number>>(new Map());
  const preloadedUrlsRef = useRef<Set<string>>(new Set());

  const loadAssets = useCallback(async () => {
    setLoading(true);
    try {
      const res = await rpcBridge.invoke<{ assets?: MediaBinAssetItem[] }>(
        "media.listAssets"
      );
      if (Array.isArray(res.assets)) {
        setAssets(res.assets);
      }
    } catch {
      // Ignore in headless/demo mode
    } finally {
      setLoading(false);
    }
  }, []);

  useEffect(() => {
    void loadAssets();
  }, [projectId, loadAssets]);

  const filteredAssets = useMemo(() => {
    const q = search.trim().toLowerCase();
    return assets
      .filter((a) => {
        if (typeFilter !== "all" && a.mediaType !== typeFilter) return false;
        if (q && !a.filename.toLowerCase().includes(q)) return false;
        return true;
      })
      .sort((a, b) => {
        if (sortBy === "duration") return b.durationMs - a.durationMs;
        return a.filename.localeCompare(b.filename);
      });
  }, [assets, search, typeFilter, sortBy]);

  const handleImport = async () => {
    try {
      const res = await rpcBridge.invoke<{ canceled?: boolean }>(
        "media.importDialog",
        { autoCreateProject: false }
      );
      if (!res.canceled) {
        await loadAssets();
        onPushToast(t("mediabin_e2.imported_toast"), "success");
      }
    } catch (err) {
      onPushToast(
        err instanceof Error ? err.message : t("mediabin_e2.import_failed"),
        "error"
      );
    }
  };

  const handleRelocate = async (assetId: string) => {
    try {
      const res = await rpcBridge.invoke<{
        canceled?: boolean;
        sequence?: TimelineSequencePayload;
      }>("media.relocateAsset", { assetId });
      if (!res.canceled) {
        if (res.sequence) onSequenceChange(res.sequence);
        await loadAssets();
        onPushToast(t("mediabin_e2.relocated_toast"), "success");
      }
    } catch (err) {
      onPushToast(
        err instanceof Error ? err.message : t("mediabin_e2.relocate_failed"),
        "error"
      );
    }
  };

  const handleDragStart = (
    e: React.DragEvent<HTMLElement>,
    asset: MediaBinAssetItem
  ) => {
    e.dataTransfer.effectAllowed = "copy";
    e.dataTransfer.setData(
      MEDIA_BIN_DRAG_MIME,
      JSON.stringify({
        assetId: asset.id,
        filename: asset.filename,
        mediaType: asset.mediaType,
        durationMs: asset.durationMs,
      })
    );
  };

  return (
    <div className="flex h-full min-h-0 flex-col gap-2 p-2 text-xs">
      {/* Header + Import CTA + View Mode Toggle */}
      <div className="flex items-center justify-between gap-1">
        <span className="font-semibold tracking-tight">
          {t("mediabin_e2.title")}
        </span>
        <div className="flex items-center gap-1">
          <button
            type="button"
            className="rl-btn px-1.5 py-0.5 text-[10px]"
            onClick={() => setViewMode((m) => (m === "grid" ? "list" : "grid"))}
            title={
              viewMode === "grid"
                ? t("mediabin_e2.view_list")
                : t("mediabin_e2.view_grid")
            }
          >
            {viewMode === "grid" ? "List" : "Grid"}
          </button>
          <button
            type="button"
            className="rl-btn rl-btn-primary px-2 py-0.5 text-[10px]"
            onClick={() => void handleImport()}
          >
            + {t("mediabin_e2.import")}
          </button>
        </div>
      </div>

      {/* Search + Filter + Sort */}
      <input
        type="text"
        value={search}
        onChange={(e) => setSearch(e.target.value)}
        placeholder={t("mediabin_e2.search_placeholder")}
        className="w-full rounded border px-2 py-1 text-[11px] outline-none focus:ring-1 focus:ring-(--rl-accent)"
        style={{
          backgroundColor: "var(--rl-bg-elevated)",
          borderColor: "var(--rl-border-subtle)",
        }}
      />

      <div className="flex items-center justify-between gap-1 text-[10px]">
        <div className="flex items-center gap-0.5">
          {(["all", "video", "audio"] as const).map((ft) => (
            <button
              key={ft}
              type="button"
              onClick={() => setTypeFilter(ft)}
              className={`rounded px-1.5 py-0.5 transition-colors ${
                typeFilter === ft ? "bg-(--rl-accent) text-white" : "opacity-75 hover:opacity-100"
              }`}
            >
              {t(`mediabin_e2.filter_${ft}`)}
            </button>
          ))}
        </div>
        <select
          value={sortBy}
          onChange={(e) => setSortBy(e.target.value as "name" | "duration")}
          className="rounded border px-1 py-0.5 text-[10px]"
          style={{
            backgroundColor: "var(--rl-bg-elevated)",
            borderColor: "var(--rl-border-subtle)",
          }}
        >
          <option value="name">{t("mediabin_e2.sort_name")}</option>
          <option value="duration">{t("mediabin_e2.sort_duration")}</option>
        </select>
      </div>

      {/* Asset List / Grid */}
      <div className="min-h-0 flex-1 space-y-1.5 overflow-y-auto pr-0.5">
        {loading && assets.length === 0 && (
          <div className="py-6 text-center text-[11px] opacity-60">
            {t("common.loading")}
          </div>
        )}
        {!loading && filteredAssets.length === 0 && (
          <div className="rounded-lg border border-dashed p-3 text-center text-[11px] opacity-65" style={{ borderColor: "var(--rl-border-subtle)" }}>
            {t("mediabin_e2.empty_hint")}
          </div>
        )}

        {filteredAssets.map((asset) => {
          const defaultThumb = asset.thumbnailUrls[0] ?? "";

          if (asset.missing) {
            return (
              <div
                key={asset.id}
                className="flex flex-col gap-1.5 rounded-lg border border-red-500/40 bg-red-500/10 p-2"
              >
                <div className="flex items-center justify-between gap-1">
                  <span className="truncate font-semibold text-red-300">
                    {asset.filename}
                  </span>
                  <span className="shrink-0 rounded bg-red-600 px-1 py-0.5 text-[9px] font-bold text-white">
                    {t("mediabin_e2.missing_badge")}
                  </span>
                </div>
                <button
                  type="button"
                  onClick={() => void handleRelocate(asset.id)}
                  className="rl-btn rl-btn-primary py-1 text-[10px]"
                >
                  {t("mediabin_e2.relocate_cta")}
                </button>
              </div>
            );
          }

          if (viewMode === "list") {
            return (
              <div
                key={asset.id}
                draggable
                onDragStart={(e) => handleDragStart(e, asset)}
                className="flex cursor-grab items-center justify-between gap-1.5 rounded border px-2 py-1.5 transition-colors hover:border-(--rl-accent)"
                style={{
                  backgroundColor: "var(--rl-bg-elevated)",
                  borderColor: "var(--rl-border-subtle)",
                }}
              >
                <div className="min-w-0 flex-1">
                  <div className="truncate text-[11px] font-medium">
                    {asset.filename}
                  </div>
                  <div className="flex items-center gap-1.5 text-[9px] opacity-65">
                    <span>{formatDur(asset.durationMs)}</span>
                    {asset.width > 0 && (
                      <span>
                        {asset.width}x{asset.height}
                      </span>
                    )}
                    {asset.inTimelineCount > 0 && (
                      <span className="rounded bg-(--rl-accent)/20 px-1 text-(--rl-accent-highlight)">
                        {t("mediabin_e2.in_timeline")} ({asset.inTimelineCount})
                      </span>
                    )}
                  </div>
                </div>
              </div>
            );
          }

          return (
            <div
              key={asset.id}
              draggable
              onDragStart={(e) => handleDragStart(e, asset)}
              className="group cursor-grab overflow-hidden rounded-lg border transition-colors hover:border-(--rl-accent)"
              style={{
                backgroundColor: "var(--rl-bg-elevated)",
                borderColor: "var(--rl-border-subtle)",
              }}
            >
              {/* Zero-click imperative hover-scrubbing thumbnail preview (0 React re-renders, cached URLs) */}
              <div
                className="relative h-22 w-full overflow-hidden bg-black/50"
                onMouseEnter={() => {
                  // Pre-warm browser decode cache once per asset thumbnail strip
                  for (const url of asset.thumbnailUrls) {
                    if (url && !preloadedUrlsRef.current.has(url)) {
                      preloadedUrlsRef.current.add(url);
                      const img = new Image();
                      img.src = url;
                    }
                  }
                }}
                onMouseMove={(e) => {
                  const rect = e.currentTarget.getBoundingClientRect();
                  const ratio = Math.max(
                    0,
                    Math.min(0.999, (e.clientX - rect.left) / Math.max(1, rect.width))
                  );
                  const hairline = hairlineRefs.current.get(asset.id);
                  if (hairline) {
                    hairline.style.display = "block";
                    hairline.style.left = `${(ratio * 100).toFixed(1)}%`;
                  }
                  if (asset.thumbnailUrls.length > 1) {
                    const nextIdx = Math.min(
                      asset.thumbnailUrls.length - 1,
                      Math.floor(ratio * asset.thumbnailUrls.length)
                    );
                    if (lastThumbIdxRef.current.get(asset.id) !== nextIdx) {
                      lastThumbIdxRef.current.set(asset.id, nextIdx);
                      const imgEl = thumbImgRefs.current.get(asset.id);
                      const nextSrc = asset.thumbnailUrls[nextIdx];
                      if (imgEl && nextSrc && imgEl.src !== nextSrc) {
                        imgEl.src = nextSrc;
                      }
                    }
                  }
                }}
                onMouseLeave={() => {
                  const hairline = hairlineRefs.current.get(asset.id);
                  if (hairline) hairline.style.display = "none";
                  if (lastThumbIdxRef.current.get(asset.id) !== 0) {
                    lastThumbIdxRef.current.set(asset.id, 0);
                    const imgEl = thumbImgRefs.current.get(asset.id);
                    if (imgEl && defaultThumb) {
                      imgEl.src = defaultThumb;
                    }
                  }
                }}
              >
                {defaultThumb ? (
                  <img
                    ref={(el) => {
                      if (el) thumbImgRefs.current.set(asset.id, el);
                      else thumbImgRefs.current.delete(asset.id);
                    }}
                    src={defaultThumb}
                    alt={asset.filename}
                    className="h-full w-full object-cover"
                    draggable={false}
                  />
                ) : (
                  <div className="flex h-full w-full items-center justify-center text-[10px] font-mono opacity-60">
                    {asset.mediaType === "audio" ? "AUDIO" : "VIDEO"}
                  </div>
                )}

                {/* Imperative hover-scrub vertical hairline */}
                <div
                  ref={(el) => {
                    if (el) hairlineRefs.current.set(asset.id, el);
                    else hairlineRefs.current.delete(asset.id);
                  }}
                  className="pointer-events-none absolute top-0 bottom-0 hidden w-0.5 bg-(--rl-accent-highlight)"
                />

                {/* Duration badge */}
                <span className="pointer-events-none absolute right-1 bottom-1 rounded bg-black/75 px-1 py-0.5 font-mono text-[9px] text-white">
                  {formatDur(asset.durationMs)}
                </span>

                {/* Proxy Ready badge */}
                {asset.proxyStatus === "ready" && (
                  <span className="pointer-events-none absolute top-1 left-1 rounded bg-emerald-600/90 px-1 py-0.5 text-[8px] font-bold text-white">
                    {t("mediabin_e2.proxy_ready")}
                  </span>
                )}
              </div>

              <div className="flex flex-col gap-1 p-1.5">
                <div className="truncate text-[11px] font-medium" title={asset.filename}>
                  {asset.filename}
                </div>
                <div className="flex flex-wrap items-center gap-1 text-[9px] opacity-70">
                  {asset.width > 0 && (
                    <span>
                      {asset.width}x{asset.height}
                    </span>
                  )}
                  {asset.fps > 0 && <span>{asset.fps.toFixed(0)}fps</span>}
                  {asset.inTimelineCount > 0 && (
                    <span className="rounded bg-(--rl-accent)/25 px-1 font-semibold text-(--rl-accent-highlight)">
                      {t("mediabin_e2.in_timeline")} ({asset.inTimelineCount})
                    </span>
                  )}
                </div>
              </div>
            </div>
          );
        })}
      </div>
    </div>
  );
});
