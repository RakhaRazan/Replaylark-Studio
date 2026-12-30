import { useState, type DragEvent } from "react";
import { rpcBridge, type RecentProjectItem } from "../bridge/rpc";
import { useI18n } from "../i18n/useI18n";

interface StartScreenProps {
  hardwareTier: 0 | 1 | 2;
  gpuName: string;
  viewportMode: string;
  recentProjects: RecentProjectItem[];
  onOpenDemo3D: () => void;
  onImportVideo: () => void;
  onOpenProjectDialog: () => void;
  onOpenRecent: (path: string) => void;
  onRemoveRecent: (path: string) => void;
}

export function StartScreen({
  hardwareTier,
  gpuName,
  viewportMode,
  recentProjects,
  onOpenDemo3D,
  onImportVideo,
  onOpenProjectDialog,
  onOpenRecent,
  onRemoveRecent,
}: StartScreenProps) {
  const { t } = useI18n();
  const [dragging, setDragging] = useState(false);

  const handleDragOver = (e: DragEvent<HTMLDivElement>) => {
    e.preventDefault();
    if (!dragging) setDragging(true);
  };

  const handleDragLeave = () => {
    setDragging(false);
  };

  const handleDrop = (e: DragEvent<HTMLDivElement>) => {
    e.preventDefault();
    setDragging(false);
    if (e.dataTransfer.files && e.dataTransfer.files.length > 0) {
      rpcBridge.postDroppedFiles(e.dataTransfer.files);
    }
  };

  const visibleRecents = recentProjects.slice(0, 6);

  return (
    <main className="rl-canvas rl-pitch-motif relative flex flex-1 flex-col items-center justify-center overflow-y-auto px-6 py-8">
      <div className="w-full max-w-3xl space-y-6">
        {/* Hero Title */}
        <div className="text-center">
          <span
            className="inline-flex items-center gap-2 rounded-full px-3 py-1 text-[11px] font-semibold text-(--rl-accent-text)"
            style={{
              backgroundColor: "var(--rl-accent-soft)",
            }}
          >
            Replaylark v2.0 Studio - {t("start_screen.tier_label")} {hardwareTier} ({gpuName})
          </span>
          <h1 className="mt-3 text-2xl font-bold tracking-tight">
            {t("start_screen.headline")}
          </h1>
          <p
            className="mt-1 text-sm"
            style={{ color: "var(--rl-text-secondary)" }}
          >
            {t("start_screen.subtitle")} (
            {viewportMode === "child_hwnd_fallback"
              ? t("start_screen.mode_child_hwnd")
              : t("start_screen.mode_dcomp")}
            )
          </p>
        </div>

        {/* Central Drag-and-Drop Dropzone Card */}
        <div
          onDragOver={handleDragOver}
          onDragLeave={handleDragLeave}
          onDrop={handleDrop}
          className="rl-surface rounded-2xl border-2 border-dashed p-8 text-center transition-colors"
          style={{
            borderColor: dragging
              ? "var(--rl-accent)"
              : "var(--rl-border-strong)",
            backgroundColor: dragging
              ? "var(--rl-accent-soft)"
              : "var(--rl-bg-surface)",
          }}
        >
          <div
            className="mx-auto mb-3 flex h-12 w-12 items-center justify-center rounded-xl"
            style={{
              backgroundColor: "var(--rl-accent-soft)",
              color: "var(--rl-accent)",
            }}
          >
            <svg
              width="24"
              height="24"
              viewBox="0 0 24 24"
              fill="none"
              stroke="currentColor"
              strokeWidth="2"
            >
              <path d="M21 15v4a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2v-4" />
              <polyline points="17 8 12 3 7 8" />
              <line x1="12" y1="3" x2="12" y2="15" />
            </svg>
          </div>
          <p className="text-sm font-semibold">{t("start_screen.drop_title")}</p>
          <p
            className="mt-1 text-xs"
            style={{ color: "var(--rl-text-muted)" }}
          >
            {t("start_screen.drop_hint")}
          </p>

          <div className="mt-5 flex flex-wrap items-center justify-center gap-3">
            <button
              type="button"
              className="rl-btn rl-btn-primary px-4 py-2 text-xs"
              onClick={onOpenDemo3D}
              data-tour="demo-cta"
            >
              {t("start_screen.try_demo")}
            </button>
            <button
              type="button"
              className="rl-btn px-4 py-2 text-xs"
              onClick={onImportVideo}
            >
              {t("start_screen.import_video")}
            </button>
            <button
              type="button"
              className="rl-btn px-4 py-2 text-xs"
              onClick={onOpenProjectDialog}
            >
              {t("start_screen.open_project")}
            </button>
          </div>
        </div>

        {/* Recent Projects Grid (up to 6 items) */}
        <div>
          <div className="mb-2.5 flex items-center justify-between">
            <h2
              className="text-xs font-semibold uppercase tracking-wider"
              style={{ color: "var(--rl-text-muted)" }}
            >
              {t("start_screen.recent_projects")}
            </h2>
            <span
              className="text-[11px]"
              style={{ color: "var(--rl-text-muted)" }}
            >
              {visibleRecents.length} / 6
            </span>
          </div>

          {visibleRecents.length === 0 ? (
            <div
              className="rl-surface rounded-xl border p-4 text-center text-xs"
              style={{ color: "var(--rl-text-muted)" }}
            >
              {t("start_screen.no_recent")}
            </div>
          ) : (
            <div className="grid grid-cols-1 gap-2.5 sm:grid-cols-2 md:grid-cols-3">
              {visibleRecents.map((item) => (
                <div
                  key={item.path}
                  className="rl-surface group flex items-center justify-between rounded-xl border p-3 transition-colors hover:border-(--rl-accent)"
                >
                  <button
                    type="button"
                    onClick={() => onOpenRecent(item.path)}
                    className="min-w-0 flex-1 cursor-pointer text-left"
                  >
                    <div className="truncate text-xs font-semibold">
                      {item.name}
                    </div>
                    <div
                      className="mt-0.5 truncate font-mono text-[10px]"
                      style={{ color: "var(--rl-text-muted)" }}
                    >
                      {item.dbExists ? item.path : t("start_screen.missing_db")}
                    </div>
                  </button>
                  <button
                    type="button"
                    onClick={() => onRemoveRecent(item.path)}
                    className="ml-2 cursor-pointer rounded p-1 text-xs opacity-60 hover:opacity-100"
                    style={{ color: "var(--rl-text-muted)" }}
                    title={t("start_screen.remove_recent")}
                    aria-label={t("start_screen.remove_recent")}
                  >
                    x
                  </button>
                </div>
              ))}
            </div>
          )}
        </div>
      </div>
    </main>
  );
}
