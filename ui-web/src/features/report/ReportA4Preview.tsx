import { useEffect, useState } from "react";
import type {
  ReportConfigData,
  ReportStatsData,
  ReportStoryboardItem,
} from "../../bridge/rpc";
import { SUPPORTED_LOCALES, useI18n } from "../../i18n/useI18n";

interface ReportA4PreviewProps {
  config: ReportConfigData;
  stats: ReportStatsData;
  storyboard: ReportStoryboardItem[];
}

type FlatDict = Record<string, string>;

const PDF_LOCALE_CACHE = new Map<string, FlatDict>();

function flattenJson(obj: unknown, prefix = "", out: FlatDict = {}): FlatDict {
  if (!obj || typeof obj !== "object") return out;
  for (const [k, v] of Object.entries(obj as Record<string, unknown>)) {
    const full = prefix ? `${prefix}.${k}` : k;
    if (typeof v === "string") {
      out[full] = v;
    } else if (v && typeof v === "object" && !Array.isArray(v)) {
      flattenJson(v, full, out);
    }
  }
  return out;
}

async function loadPdfOutputDict(code: string): Promise<FlatDict> {
  const cached = PDF_LOCALE_CACHE.get(code);
  if (cached) return cached;

  const baseUrl =
    typeof window !== "undefined" &&
    window.location.hostname === "app.replaylark.local"
      ? "https://assets.replaylark.local/locales"
      : "/locales";

  try {
    const res = await fetch(`${baseUrl}/${code}.json`);
    if (!res.ok) return {};
    const json = (await res.json()) as unknown;
    const flat = flattenJson(json);
    PDF_LOCALE_CACHE.set(code, flat);
    return flat;
  } catch {
    return {};
  }
}

export function ReportA4Preview({
  config,
  stats,
  storyboard,
}: ReportA4PreviewProps) {
  const { t } = useI18n();
  const [pageIdx, setPageIdx] = useState(0);
  const [zoomMode, setZoomMode] = useState<"fit" | "100">("fit");
  const [pdfDict, setPdfDict] = useState<FlatDict>({});
  const [enPdfDict, setEnPdfDict] = useState<FlatDict>({});

  useEffect(() => {
    let alive = true;
    void loadPdfOutputDict("en").then((d) => {
      if (alive) setEnPdfDict(d);
    });
    return () => {
      alive = false;
    };
  }, []);

  useEffect(() => {
    let alive = true;
    const code = config.outputLanguage || "en";
    void loadPdfOutputDict(code).then((d) => {
      if (alive) setPdfDict(d);
    });
    return () => {
      alive = false;
    };
  }, [config.outputLanguage]);

  // Strict PDF Output Language lookup (independent of UI language!)
  const tp = (key: string, fallback: string) =>
    pdfDict[key] ?? enPdfDict[key] ?? fallback;

  const perPage = config.layout === "4_per_page" ? 4 : 2;
  const storyboardPageCount =
    storyboard.length > 0 ? Math.ceil(storyboard.length / perPage) : 0;
  const totalPages = 1 + storyboardPageCount;

  const safePageIdx = Math.min(pageIdx, totalPages - 1);
  useEffect(() => {
    if (pageIdx !== safePageIdx) {
      setPageIdx(safePageIdx);
    }
  }, [pageIdx, safePageIdx]);

  const isDark = config.template === "dark_brief";
  const pageBg = isDark ? "#0F172A" : "#FFFFFF";
  const cardBg = isDark ? "#1E293B" : "#F8FAFC";
  const inkPrimary = isDark ? "#F8FAFC" : "#0F172A";
  const inkMuted = isDark ? "#94A3B8" : "#475569";
  const borderCol = isDark ? "#334155" : "#E2E8F0";
  const headerBg = isDark ? "#1E1B4B" : "#331D8A";

  const activeLangLabel =
    SUPPORTED_LOCALES.find((l) => l.code === config.outputLanguage)?.label ??
    config.outputLanguage;

  const maxPhaseCount = Math.max(
    1,
    ...stats.phaseBreakdown.map((p) => p.count)
  );

  const pageItems =
    safePageIdx > 0
      ? storyboard.slice(
          (safePageIdx - 1) * perPage,
          safePageIdx * perPage
        )
      : [];

  return (
    <section className="flex min-w-0 flex-1 flex-col bg-(--rl-bg-canvas)">
      {/* Top Preview Toolbar */}
      <div className="flex h-11 shrink-0 items-center justify-between gap-2 border-b border-(--rl-border-subtle) bg-(--rl-bg-surface) px-3">
        <div className="flex items-center gap-1.5 overflow-x-auto">
          <button
            type="button"
            onClick={() => setPageIdx(0)}
            className={`rl-btn px-2.5 py-1 text-xs ${
              safePageIdx === 0 ? "rl-btn-primary" : ""
            }`}
          >
            {t("report_v2.page_cover")}
          </button>
          {Array.from({ length: storyboardPageCount }).map((_, idx) => {
            const pNum = idx + 1;
            return (
              <button
                key={pNum}
                type="button"
                onClick={() => setPageIdx(pNum)}
                className={`rl-btn px-2.5 py-1 text-xs ${
                  safePageIdx === pNum ? "rl-btn-primary" : ""
                }`}
              >
                {t("report_v2.page_label")} {pNum + 1}
              </button>
            );
          })}
        </div>

        <div className="flex shrink-0 items-center gap-2">
          <span
            className="rounded-full border border-(--rl-accent) bg-(--rl-accent-soft) px-2.5 py-0.5 text-xs font-semibold text-(--rl-text-primary)"
            title={t("report_v2.output_language")}
          >
            PDF: {activeLangLabel}
          </span>

          <div className="flex items-center rounded-md border border-(--rl-border-subtle) bg-(--rl-bg-elevated) p-0.5">
            <button
              type="button"
              onClick={() => setZoomMode("fit")}
              className={`rounded px-2 py-0.5 text-xs font-medium ${
                zoomMode === "fit"
                  ? "bg-(--rl-accent) text-white"
                  : "text-(--rl-text-secondary)"
              }`}
            >
              {t("report_v2.zoom_fit")}
            </button>
            <button
              type="button"
              onClick={() => setZoomMode("100")}
              className={`rounded px-2 py-0.5 text-xs font-medium ${
                zoomMode === "100"
                  ? "bg-(--rl-accent) text-white"
                  : "text-(--rl-text-secondary)"
              }`}
            >
              100%
            </button>
          </div>
        </div>
      </div>

      {/* Centered Scaled A4 Sheet */}
      <div className="flex min-h-0 flex-1 items-start justify-center overflow-auto p-6">
        <article
          style={{
            aspectRatio: "210 / 297",
            width: zoomMode === "fit" ? "min(100%, 540px)" : "680px",
            backgroundColor: pageBg,
            color: inkPrimary,
            borderColor: borderCol,
          }}
          className="flex shrink-0 flex-col justify-between overflow-hidden rounded-md border shadow-2xl transition-colors"
        >
          {safePageIdx === 0 ? (
            /* PAGE 1: EDITORIAL COVER */
            <div className="flex h-full flex-col justify-between">
              <div>
                {/* Header Band */}
                <header
                  style={{ backgroundColor: headerBg, color: "#FFFFFF" }}
                  className="px-6 py-5"
                >
                  <div className="flex items-center justify-between gap-3">
                    <div className="flex items-center gap-2">
                      <svg
                        className="h-5 w-5 shrink-0"
                        viewBox="0 0 24 24"
                        fill="none"
                      >
                        <path
                          d="M4 17L12 5l8 12-8-3-8 3z"
                          fill="#F8B4CB"
                        />
                      </svg>
                      <span className="text-xs font-bold tracking-widest uppercase opacity-90">
                        REPLAYLARK TACTICAL STUDIO
                      </span>
                    </div>
                    <span className="tabular-nums text-xs opacity-80">
                      {config.matchDate}
                    </span>
                  </div>

                  <h1 className="mt-3 text-lg font-bold leading-tight">
                    {config.matchTitle || "Match Tactical Report"}
                  </h1>
                  {config.subtitle && (
                    <p className="mt-0.5 text-xs opacity-80">
                      {config.subtitle}
                    </p>
                  )}

                  {/* Home vs Away Banner */}
                  <div className="mt-3 flex items-center gap-2 text-xs font-semibold">
                    <span className="rounded bg-white/15 px-2.5 py-1">
                      {config.homeTeam || "Home"}
                    </span>
                    <span className="opacity-70">vs</span>
                    <span className="rounded bg-white/15 px-2.5 py-1">
                      {config.awayTeam || "Away"}
                    </span>
                  </div>
                </header>

                {/* Body Content */}
                <div className="flex flex-col gap-4 p-6">
                  {/* 4 KPI Cards */}
                  <div className="grid grid-cols-4 gap-2.5">
                    {[
                      {
                        label: tp("report.total_clips", "Total Clips"),
                        value: stats.totalClips,
                        accent: "#5B4CE6",
                      },
                      {
                        label: tp("report_v2.kpi_positive", "Positive"),
                        value: stats.positiveCount,
                        accent: "#16A34A",
                      },
                      {
                        label: tp("report_v2.kpi_negative", "Negative"),
                        value: stats.negativeCount,
                        accent: "#DC2626",
                      },
                      {
                        label: tp("report.set_pieces", "Set Pieces"),
                        value: stats.setPiecesCount,
                        accent: "#D97706",
                      },
                    ].map((kpi) => (
                      <div
                        key={kpi.label}
                        style={{
                          backgroundColor: cardBg,
                          borderColor: borderCol,
                        }}
                        className="rounded-md border p-2.5"
                      >
                        <div
                          style={{ color: inkMuted }}
                          className="truncate text-xs font-medium"
                        >
                          {kpi.label}
                        </div>
                        <div
                          style={{ color: kpi.accent }}
                          className="tabular-nums mt-1 text-lg font-bold"
                        >
                          {kpi.value}
                        </div>
                      </div>
                    ))}
                  </div>

                  {/* Phase Breakdown Bar Chart */}
                  {config.includePhaseChart && (
                    <div
                      style={{
                        backgroundColor: cardBg,
                        borderColor: borderCol,
                      }}
                      className="rounded-md border p-3.5"
                    >
                      <div
                        style={{ color: inkMuted }}
                        className="mb-2.5 text-xs font-semibold tracking-wide uppercase"
                      >
                        {tp("report.phase_breakdown", "Phase Breakdown")}
                      </div>
                      {stats.phaseBreakdown.length === 0 ? (
                        <div
                          style={{ color: inkMuted }}
                          className="text-xs italic"
                        >
                          {tp("report_v2.no_phase_data", "No tagged phases yet.")}
                        </div>
                      ) : (
                        <div className="flex flex-col gap-2">
                          {stats.phaseBreakdown.slice(0, 5).map((row) => {
                            const pct = Math.round(
                              (row.count / maxPhaseCount) * 100
                            );
                            return (
                              <div
                                key={row.phase}
                                className="flex items-center gap-2 text-xs"
                              >
                                <span className="w-24 truncate font-medium">
                                  {row.phase}
                                </span>
                                <div
                                  style={{ backgroundColor: borderCol }}
                                  className="h-2 flex-1 overflow-hidden rounded-full"
                                >
                                  <div
                                    style={{
                                      width: `${pct}%`,
                                      backgroundColor: row.color,
                                    }}
                                    className="h-full rounded-full"
                                  />
                                </div>
                                <span
                                  style={{ color: inkMuted }}
                                  className="tabular-nums w-6 text-right font-semibold"
                                >
                                  {row.count}
                                </span>
                              </div>
                            );
                          })}
                        </div>
                      )}
                    </div>
                  )}

                  {/* Executive Summary Notes */}
                  {config.summaryNotes.trim() && (
                    <div
                      style={{
                        backgroundColor: cardBg,
                        borderColor: borderCol,
                      }}
                      className="rounded-md border p-3.5"
                    >
                      <div
                        style={{ color: inkMuted }}
                        className="mb-1 text-xs font-semibold tracking-wide uppercase"
                      >
                        {tp("report_v2.summary_notes", "Executive Summary")}
                      </div>
                      <p className="line-clamp-4 text-xs leading-relaxed">
                        {config.summaryNotes}
                      </p>
                    </div>
                  )}

                  {/* Featured Cover Hero Frame Strip (1-2 frames) */}
                  {config.includeCoverHero && storyboard.length > 0 && (
                    <div>
                      <div
                        style={{ color: inkMuted }}
                        className="mb-1.5 text-xs font-semibold tracking-wide uppercase"
                      >
                        {tp("report_v2.featured_frames", "Key Tactical Frames")}
                      </div>
                      <div className="grid grid-cols-2 gap-2.5">
                        {storyboard.slice(0, 2).map((item) => (
                          <div
                            key={item.id}
                            style={{
                              backgroundColor: cardBg,
                              borderColor: borderCol,
                            }}
                            className="overflow-hidden rounded-md border"
                          >
                            <div
                              style={{ aspectRatio: "16 / 9" }}
                              className="w-full overflow-hidden bg-slate-900"
                            >
                              {item.imageUrl ? (
                                <img
                                  src={item.imageUrl}
                                  alt={item.title}
                                  className="h-full w-full object-cover"
                                />
                              ) : (
                                <div className="flex h-full w-full items-center justify-center text-xs text-slate-400">
                                  {item.timestampLabel}
                                </div>
                              )}
                            </div>
                            <div className="truncate px-2 py-1 text-xs font-medium">
                              {item.title}
                            </div>
                          </div>
                        ))}
                      </div>
                    </div>
                  )}
                </div>
              </div>

              {/* Structured Metadata Footer */}
              <footer
                style={{ borderColor: borderCol, color: inkMuted }}
                className="flex items-center justify-between border-t px-6 py-3 text-xs"
              >
                <span>
                  {tp("report_v2.prepared_by", "Prepared By")}:{" "}
                  <strong style={{ color: inkPrimary }}>
                    {config.author || "Match Analyst"}
                  </strong>
                </span>
                <span className="tabular-nums">
                  {tp("report_v2.page_label", "Page")} 1 / {totalPages}
                </span>
              </footer>
            </div>
          ) : (
            /* PAGE 2..N: STORYBOARD GRID */
            <div className="flex h-full flex-col justify-between p-6">
              <div>
                <div
                  style={{ borderColor: borderCol }}
                  className="mb-4 flex items-center justify-between border-b pb-2"
                >
                  <span className="truncate text-xs font-bold tracking-wide uppercase">
                    {config.matchTitle} -{" "}
                    {tp("report_v2.storyboard_heading", "Tactical Storyboard")}
                  </span>
                  <span
                    style={{ color: inkMuted }}
                    className="tabular-nums text-xs"
                  >
                    {config.matchDate}
                  </span>
                </div>

                <div
                  className={
                    config.layout === "4_per_page"
                      ? "grid grid-cols-2 gap-3"
                      : "flex flex-col gap-4"
                  }
                >
                  {pageItems.map((item) => (
                    <div
                      key={item.id}
                      style={{
                        backgroundColor: cardBg,
                        borderColor: borderCol,
                      }}
                      className="overflow-hidden rounded-md border"
                    >
                      <div
                        style={{ aspectRatio: "16 / 9" }}
                        className="w-full overflow-hidden bg-slate-900"
                      >
                        {item.imageUrl ? (
                          <img
                            src={item.imageUrl}
                            alt={item.title}
                            className="h-full w-full object-cover"
                          />
                        ) : (
                          <div className="flex h-full w-full items-center justify-center text-xs text-slate-400">
                            {item.timestampLabel}
                          </div>
                        )}
                      </div>
                      <div className="p-2.5">
                        <div className="flex items-center justify-between gap-2">
                          <span className="truncate text-xs font-bold">
                            {item.title}
                          </span>
                          <span
                            style={{ color: inkMuted }}
                            className="tabular-nums shrink-0 text-xs"
                          >
                            {item.timestampLabel}
                          </span>
                        </div>
                        <div
                          style={{ color: inkMuted }}
                          className="mt-0.5 text-xs"
                        >
                          {item.phase}
                        </div>
                        {item.caption && (
                          <p className="mt-1 line-clamp-2 text-xs leading-snug">
                            {item.caption}
                          </p>
                        )}
                      </div>
                    </div>
                  ))}
                </div>
              </div>

              <footer
                style={{ borderColor: borderCol, color: inkMuted }}
                className="flex items-center justify-between border-t pt-3 text-xs"
              >
                <span>{config.author || "Match Analyst"}</span>
                <span className="tabular-nums">
                  {tp("report_v2.page_label", "Page")} {safePageIdx + 1} /{" "}
                  {totalPages}
                </span>
              </footer>
            </div>
          )}
        </article>
      </div>
    </section>
  );
}
