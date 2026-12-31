import { useEffect, useState } from "react";
import type {
  ReportConfigData,
  ReportLayoutId,
  ReportTemplateId,
} from "../../bridge/rpc";
import { SUPPORTED_LOCALES, useI18n } from "../../i18n/useI18n";

interface ReportConfigPanelProps {
  config: ReportConfigData;
  exportProgress: number | null;
  lastExportPath: string | null;
  onUpdateConfig: (patch: Partial<ReportConfigData>) => void;
  onExportPdf: () => void;
  onOpenPdf: (path: string, revealFolder: boolean) => void;
}

export function ReportConfigPanel({
  config,
  exportProgress,
  lastExportPath,
  onUpdateConfig,
  onExportPdf,
  onOpenPdf,
}: ReportConfigPanelProps) {
  const { t } = useI18n();

  const [matchTitle, setMatchTitle] = useState(config.matchTitle);
  const [subtitle, setSubtitle] = useState(config.subtitle);
  const [homeTeam, setHomeTeam] = useState(config.homeTeam);
  const [awayTeam, setAwayTeam] = useState(config.awayTeam);
  const [matchDate, setMatchDate] = useState(config.matchDate);
  const [author, setAuthor] = useState(config.author);
  const [summaryNotes, setSummaryNotes] = useState(config.summaryNotes);

  useEffect(() => {
    setMatchTitle(config.matchTitle);
    setSubtitle(config.subtitle);
    setHomeTeam(config.homeTeam);
    setAwayTeam(config.awayTeam);
    setMatchDate(config.matchDate);
    setAuthor(config.author);
    setSummaryNotes(config.summaryNotes);
  }, [config]);

  const templates: Array<{ id: ReportTemplateId; label: string }> = [
    { id: "minimalist_light", label: t("report_v2.tpl_minimalist_light") },
    { id: "dark_brief", label: t("report_v2.tpl_dark_brief") },
  ];

  const layouts: Array<{ id: ReportLayoutId; label: string }> = [
    { id: "2_per_page", label: t("report_v2.layout_2_per_page") },
    { id: "4_per_page", label: t("report_v2.layout_4_per_page") },
  ];

  return (
    <aside className="flex h-full w-80 shrink-0 flex-col justify-between overflow-y-auto border-l border-(--rl-border-subtle) bg-(--rl-bg-surface) p-3">
      <div className="flex flex-col gap-3">
        {/* Match Metadata */}
        <section className="flex flex-col gap-2 rounded-lg border border-(--rl-border-subtle) bg-(--rl-bg-elevated) p-2.5">
          <span className="text-xs font-semibold tracking-wide text-(--rl-text-secondary) uppercase">
            {t("report_v2.match_metadata")}
          </span>

          <div className="flex flex-col gap-1">
            <label className="text-xs text-(--rl-text-secondary)">
              {t("report_v2.match_title")}
            </label>
            <input
              type="text"
              className="w-full rounded-md border border-(--rl-border-subtle) bg-(--rl-bg-surface) px-2 py-1.5 text-xs text-(--rl-text-primary) outline-none focus:border-(--rl-accent)"
              value={matchTitle}
              onChange={(e) => setMatchTitle(e.target.value)}
              onBlur={() => onUpdateConfig({ matchTitle })}
            />
          </div>

          <div className="flex flex-col gap-1">
            <label className="text-xs text-(--rl-text-secondary)">
              {t("report_v2.subtitle")}
            </label>
            <input
              type="text"
              className="w-full rounded-md border border-(--rl-border-subtle) bg-(--rl-bg-surface) px-2 py-1.5 text-xs text-(--rl-text-primary) outline-none focus:border-(--rl-accent)"
              value={subtitle}
              onChange={(e) => setSubtitle(e.target.value)}
              onBlur={() => onUpdateConfig({ subtitle })}
            />
          </div>

          <div className="grid grid-cols-2 gap-2">
            <div className="flex flex-col gap-1">
              <label className="text-xs text-(--rl-text-secondary)">
                {t("report_v2.home_team")}
              </label>
              <input
                type="text"
                className="w-full rounded-md border border-(--rl-border-subtle) bg-(--rl-bg-surface) px-2 py-1.5 text-xs text-(--rl-text-primary) outline-none focus:border-(--rl-accent)"
                value={homeTeam}
                onChange={(e) => setHomeTeam(e.target.value)}
                onBlur={() => onUpdateConfig({ homeTeam })}
              />
            </div>
            <div className="flex flex-col gap-1">
              <label className="text-xs text-(--rl-text-secondary)">
                {t("report_v2.away_team")}
              </label>
              <input
                type="text"
                className="w-full rounded-md border border-(--rl-border-subtle) bg-(--rl-bg-surface) px-2 py-1.5 text-xs text-(--rl-text-primary) outline-none focus:border-(--rl-accent)"
                value={awayTeam}
                onChange={(e) => setAwayTeam(e.target.value)}
                onBlur={() => onUpdateConfig({ awayTeam })}
              />
            </div>
          </div>

          <div className="grid grid-cols-2 gap-2">
            <div className="flex flex-col gap-1">
              <label className="text-xs text-(--rl-text-secondary)">
                {t("report_v2.match_date")}
              </label>
              <input
                type="text"
                className="tabular-nums w-full rounded-md border border-(--rl-border-subtle) bg-(--rl-bg-surface) px-2 py-1.5 text-xs text-(--rl-text-primary) outline-none focus:border-(--rl-accent)"
                value={matchDate}
                onChange={(e) => setMatchDate(e.target.value)}
                onBlur={() => onUpdateConfig({ matchDate })}
                placeholder="YYYY-MM-DD"
              />
            </div>
            <div className="flex flex-col gap-1">
              <label className="text-xs text-(--rl-text-secondary)">
                {t("report_v2.author")}
              </label>
              <input
                type="text"
                className="w-full rounded-md border border-(--rl-border-subtle) bg-(--rl-bg-surface) px-2 py-1.5 text-xs text-(--rl-text-primary) outline-none focus:border-(--rl-accent)"
                value={author}
                onChange={(e) => setAuthor(e.target.value)}
                onBlur={() => onUpdateConfig({ author })}
              />
            </div>
          </div>

          <div className="flex flex-col gap-1">
            <label className="text-xs text-(--rl-text-secondary)">
              {t("report_v2.summary_notes")}
            </label>
            <textarea
              rows={3}
              className="w-full resize-none rounded-md border border-(--rl-border-subtle) bg-(--rl-bg-surface) px-2 py-1.5 text-xs text-(--rl-text-primary) outline-none focus:border-(--rl-accent)"
              value={summaryNotes}
              onChange={(e) => setSummaryNotes(e.target.value)}
              onBlur={() => onUpdateConfig({ summaryNotes })}
              placeholder={t("report_v2.summary_placeholder")}
            />
          </div>
        </section>

        {/* Design & Layout */}
        <section className="flex flex-col gap-2 rounded-lg border border-(--rl-border-subtle) bg-(--rl-bg-elevated) p-2.5">
          <span className="text-xs font-semibold tracking-wide text-(--rl-text-secondary) uppercase">
            {t("report_v2.design_layout")}
          </span>

          <div className="grid grid-cols-2 gap-1.5">
            {templates.map((tpl) => {
              const active = config.template === tpl.id;
              return (
                <button
                  key={tpl.id}
                  type="button"
                  onClick={() => onUpdateConfig({ template: tpl.id })}
                  className={`rounded-md border px-2 py-2 text-xs font-semibold transition-colors ${
                    active
                      ? "border-(--rl-accent) bg-(--rl-accent-soft) text-(--rl-text-primary)"
                      : "border-(--rl-border-subtle) bg-(--rl-bg-surface) text-(--rl-text-secondary) hover:border-(--rl-accent)"
                  }`}
                >
                  {tpl.label}
                </button>
              );
            })}
          </div>

          <div className="grid grid-cols-2 gap-1.5">
            {layouts.map((lay) => {
              const active = config.layout === lay.id;
              return (
                <button
                  key={lay.id}
                  type="button"
                  onClick={() => onUpdateConfig({ layout: lay.id })}
                  className={`rounded-md border px-2 py-1.5 text-xs font-medium transition-colors ${
                    active
                      ? "border-(--rl-accent) bg-(--rl-accent-soft) text-(--rl-text-primary)"
                      : "border-(--rl-border-subtle) bg-(--rl-bg-surface) text-(--rl-text-secondary) hover:border-(--rl-accent)"
                  }`}
                >
                  {lay.label}
                </button>
              );
            })}
          </div>

          <div className="flex flex-col gap-1.5 pt-1">
            <label className="flex cursor-pointer items-center justify-between rounded-md border border-(--rl-border-subtle) bg-(--rl-bg-surface) px-2.5 py-1.5 text-xs">
              <span className="text-(--rl-text-primary)">
                {t("report_v2.toggle_phase_chart")}
              </span>
              <input
                type="checkbox"
                className="accent-(--rl-accent) h-3.5 w-3.5"
                checked={config.includePhaseChart}
                onChange={(e) =>
                  onUpdateConfig({ includePhaseChart: e.target.checked })
                }
              />
            </label>
            <label className="flex cursor-pointer items-center justify-between rounded-md border border-(--rl-border-subtle) bg-(--rl-bg-surface) px-2.5 py-1.5 text-xs">
              <span className="text-(--rl-text-primary)">
                {t("report_v2.toggle_cover_hero")}
              </span>
              <input
                type="checkbox"
                className="accent-(--rl-accent) h-3.5 w-3.5"
                checked={config.includeCoverHero}
                onChange={(e) =>
                  onUpdateConfig({ includeCoverHero: e.target.checked })
                }
              />
            </label>
            <label className="flex cursor-pointer items-center justify-between rounded-md border border-(--rl-border-subtle) bg-(--rl-bg-surface) px-2.5 py-1.5 text-xs">
              <span className="text-(--rl-text-primary)">
                {t("report_v2.toggle_qr_code")}
              </span>
              <input
                type="checkbox"
                className="accent-(--rl-accent) h-3.5 w-3.5"
                checked={config.includeQrCode}
                onChange={(e) =>
                  onUpdateConfig({ includeQrCode: e.target.checked })
                }
              />
            </label>
          </div>
        </section>

        {/* Independent PDF Output Language */}
        <section className="flex flex-col gap-1.5 rounded-lg border border-(--rl-border-subtle) bg-(--rl-bg-elevated) p-2.5">
          <label className="text-xs font-semibold tracking-wide text-(--rl-text-secondary) uppercase">
            {t("report_v2.output_language")}
          </label>
          <select
            className="w-full rounded-md border border-(--rl-border-subtle) bg-(--rl-bg-surface) px-2 py-1.5 text-xs text-(--rl-text-primary) outline-none focus:border-(--rl-accent)"
            value={config.outputLanguage}
            onChange={(e) =>
              onUpdateConfig({ outputLanguage: e.target.value })
            }
          >
            {SUPPORTED_LOCALES.map((loc) => (
              <option key={loc.code} value={loc.code}>
                {loc.label}
              </option>
            ))}
          </select>
        </section>
      </div>

      {/* Primary Export Action */}
      <section className="mt-3 flex flex-col gap-2 border-t border-(--rl-border-subtle) pt-3">
        <button
          type="button"
          className="rl-btn rl-btn-primary w-full justify-center py-2.5 text-xs"
          disabled={exportProgress !== null}
          onClick={onExportPdf}
        >
          {exportProgress !== null
            ? t("report_v2.exporting_pdf")
            : t("report_v2.export_pdf_cta")}
        </button>

        {exportProgress !== null && (
          <div className="flex flex-col gap-1 rounded-md border border-(--rl-border-subtle) bg-(--rl-bg-elevated) p-2">
            <div className="flex items-center justify-between text-xs">
              <span className="text-(--rl-text-secondary)">
                {t("report_v2.exporting_pdf")}
              </span>
              <span className="tabular-nums font-semibold text-(--rl-text-primary)">
                {Math.round(exportProgress * 100)}%
              </span>
            </div>
            <div className="h-1.5 w-full overflow-hidden rounded-full bg-(--rl-bg-surface)">
              <div
                className="h-full rounded-full bg-(--rl-accent) transition-all"
                style={{ width: `${Math.round(exportProgress * 100)}%` }}
              />
            </div>
          </div>
        )}

        {lastExportPath && (
          <div className="grid grid-cols-2 gap-1.5">
            <button
              type="button"
              className="rl-btn justify-center px-2 py-1.5 text-xs"
              onClick={() => onOpenPdf(lastExportPath, false)}
            >
              {t("report_v2.open_pdf")}
            </button>
            <button
              type="button"
              className="rl-btn justify-center px-2 py-1.5 text-xs"
              onClick={() => onOpenPdf(lastExportPath, true)}
            >
              {t("report_v2.open_folder")}
            </button>
          </div>
        )}
      </section>
    </aside>
  );
}
