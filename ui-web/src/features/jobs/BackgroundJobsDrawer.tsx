import { useEffect, useState } from "react";
import {
  rpcBridge,
  type BackgroundJobSnapshot,
  type JobsTelemetryPayload,
} from "../../bridge/rpc";
import { useI18n } from "../../i18n/useI18n";

export interface JobsHeaderPillProps {
  acquireAirspaceLock?: (id: string) => void;
  releaseAirspaceLock?: (id: string) => void;
}

function formatEta(sec: number): string {
  if (!Number.isFinite(sec) || sec < 0) return "--:--";
  const s = Math.max(0, Math.round(sec));
  const m = Math.floor(s / 60);
  const r = s % 60;
  return `${String(m).padStart(2, "0")}:${String(r).padStart(2, "0")}`;
}

// Isolated top-right Jobs Status Pill + Slide-Over BackgroundJobsDrawer.
// Owns its own telemetry.jobs subscription so EditorWorkspace / ProTimeline / TransportBar
// experience ZERO React re-renders while background jobs progress!
export function JobsHeaderPill({
  acquireAirspaceLock,
  releaseAirspaceLock,
}: JobsHeaderPillProps) {
  const { t } = useI18n();
  const [jobs, setJobs] = useState<BackgroundJobSnapshot[]>([]);
  const [open, setOpen] = useState(false);

  useEffect(() => {
    void rpcBridge
      .invoke<JobsTelemetryPayload>("jobs.list")
      .then((res) => {
        if (res && Array.isArray(res.jobs)) setJobs(res.jobs);
      })
      .catch(() => {});

    const unsub = rpcBridge.subscribeTelemetry<JobsTelemetryPayload>(
      "telemetry.jobs",
      (ev) => {
        if (ev && Array.isArray(ev.jobs)) {
          setJobs(ev.jobs);
        }
      }
    );
    return () => unsub();
  }, []);

  // Airspace lock in child_hwnd_fallback whenever the slide-over drawer is open
  useEffect(() => {
    if (open) {
      acquireAirspaceLock?.("jobsDrawer");
    } else {
      releaseAirspaceLock?.("jobsDrawer");
    }
    return () => releaseAirspaceLock?.("jobsDrawer");
  }, [open, acquireAirspaceLock, releaseAirspaceLock]);

  // Escape key closes drawer
  useEffect(() => {
    if (!open) return;
    const onKey = (e: KeyboardEvent) => {
      if (e.key === "Escape") {
        e.preventDefault();
        setOpen(false);
      }
    };
    window.addEventListener("keydown", onKey);
    return () => window.removeEventListener("keydown", onKey);
  }, [open]);

  const activeJobs = jobs.filter(
    (j) =>
      j.state === "waiting" ||
      j.state === "processing" ||
      j.state === "paused"
  );
  const avgProgress =
    activeJobs.length > 0
      ? activeJobs.reduce((acc, j) => acc + j.progress, 0) / activeJobs.length
      : 0;
  const ringR = 6;
  const ringC = 2 * Math.PI * ringR;
  const ringDashOffset = ringC * (1 - Math.max(0, Math.min(1, avgProgress)));

  const sortedJobs = [...jobs].sort((a, b) => a.priorityRank - b.priorityRank);

  return (
    <>
      <button
        type="button"
        onClick={() => setOpen((v) => !v)}
        title={t("jobs_e5.drawer_title")}
        aria-label={t("jobs_e5.drawer_title")}
        className={`rl-btn relative px-2 py-1 ${
          activeJobs.length > 0 ? "border-(--rl-accent) text-(--rl-accent-text)" : ""
        }`}
      >
        <svg className="h-4 w-4" viewBox="0 0 18 18">
          <circle
            cx="9"
            cy="9"
            r={ringR}
            fill="none"
            stroke="currentColor"
            strokeOpacity="0.25"
            strokeWidth="2"
          />
          {activeJobs.length > 0 && (
            <circle
              cx="9"
              cy="9"
              r={ringR}
              fill="none"
              stroke="var(--rl-accent)"
              strokeWidth="2"
              strokeDasharray={ringC}
              strokeDashoffset={ringDashOffset}
              strokeLinecap="round"
              transform="rotate(-90 9 9)"
            />
          )}
        </svg>
        <span className="hidden text-[11px] font-semibold lg:inline">
          {activeJobs.length > 0
            ? `${activeJobs.length} ${t("jobs_e5.active_suffix")}`
            : t("jobs_e5.idle_label")}
        </span>
      </button>

      {open && (
        <div
          className="fixed inset-0 z-50 flex justify-end bg-black/40"
          onClick={() => setOpen(false)}
        >
          <div
            role="dialog"
            aria-modal="true"
            aria-labelledby="rl-jobs-drawer-title"
            className="rl-glass flex h-full w-90 max-w-[92vw] flex-col border-l border-(--rl-border-subtle) p-4 text-xs shadow-2xl"
            onClick={(e) => e.stopPropagation()}
          >
            <div className="flex items-center justify-between border-b border-(--rl-border-subtle) pb-2.5">
              <div>
                <h2 id="rl-jobs-drawer-title" className="text-sm font-bold">
                  {t("jobs_e5.drawer_title")}
                </h2>
                <p className="text-[10px] text-(--rl-text-secondary)">
                  {t("jobs_e5.drawer_subtitle")}
                </p>
              </div>
              <button
                type="button"
                className="rl-btn rl-btn-ghost px-2 py-1"
                onClick={() => setOpen(false)}
                aria-label={t("common.close")}
              >
                x
              </button>
            </div>

            <div className="mt-3 flex min-h-0 flex-1 flex-col gap-2 overflow-y-auto">
              {sortedJobs.length === 0 ? (
                <div className="rounded-lg border border-dashed border-(--rl-border-subtle) p-6 text-center text-[11px] text-(--rl-text-muted)">
                  {t("jobs_e5.no_jobs")}
                </div>
              ) : (
                sortedJobs.map((job) => {
                  const pct = Math.round(job.progress * 100);
                  const isRunning =
                    job.state === "processing" || job.state === "waiting";
                  const isPaused = job.state === "paused";
                  const isTerminal =
                    job.state === "done" ||
                    job.state === "failed" ||
                    job.state === "cancelled";

                  return (
                    <div
                      key={job.id}
                      className="space-y-1.5 rounded-lg border border-(--rl-border-subtle) bg-(--rl-bg-elevated) p-2.5"
                    >
                      <div className="flex items-center justify-between gap-2">
                        <span className="truncate font-semibold text-(--rl-text-primary)">
                          {job.title}
                        </span>
                        <span className="shrink-0 rounded-full bg-(--rl-bg-surface) px-1.5 py-0.5 font-mono text-[9px] uppercase text-(--rl-text-secondary)">
                          {t(`jobs_e5.state_${job.state}`)}
                        </span>
                      </div>

                      <div className="h-1.5 w-full overflow-hidden rounded-full bg-(--rl-border-strong)">
                        <div
                          className="h-full bg-(--rl-accent) transition-all duration-150"
                          style={{ width: `${pct}%` }}
                        />
                      </div>

                      <div className="flex items-center justify-between font-mono text-[10px] text-(--rl-text-secondary) tabular-nums">
                        <span>
                          {pct}%
                          {job.speedX > 0.05 ? ` - ${job.speedX.toFixed(1)}x` : ""}
                        </span>
                        <span>
                          {isTerminal ? job.priority : `ETA ${formatEta(job.etaSeconds)}`}
                        </span>
                      </div>

                      {job.errorMessage && (
                        <div className="text-[10px] text-red-400">
                          {job.errorMessage}
                        </div>
                      )}

                      <div className="flex items-center justify-end gap-1.5 pt-0.5">
                        {isRunning && (
                          <button
                            type="button"
                            className="rl-btn px-2 py-0.5 text-[10px]"
                            onClick={() =>
                              void rpcBridge.invoke("jobs.pause", { jobId: job.id })
                            }
                          >
                            {t("jobs_e5.pause")}
                          </button>
                        )}
                        {isPaused && (
                          <button
                            type="button"
                            className="rl-btn rl-btn-primary px-2 py-0.5 text-[10px]"
                            onClick={() =>
                              void rpcBridge.invoke("jobs.resume", { jobId: job.id })
                            }
                          >
                            {t("jobs_e5.resume")}
                          </button>
                        )}
                        {!isTerminal && (
                          <button
                            type="button"
                            className="rl-btn px-2 py-0.5 text-[10px] text-red-400"
                            onClick={() =>
                              void rpcBridge.invoke("jobs.cancel", { jobId: job.id })
                            }
                          >
                            {t("common.cancel")}
                          </button>
                        )}
                        {job.state === "done" && job.outputPath && (
                          <button
                            type="button"
                            className="rl-btn rl-btn-primary px-2 py-0.5 text-[10px]"
                            onClick={() =>
                              void rpcBridge.invoke("export.openOutputFolder", {
                                outputPath: job.outputPath,
                              })
                            }
                          >
                            {t("export_v2.open_folder")}
                          </button>
                        )}
                        {isTerminal && (
                          <button
                            type="button"
                            className="rl-btn rl-btn-ghost px-2 py-0.5 text-[10px]"
                            onClick={() =>
                              void rpcBridge.invoke("jobs.dismiss", { jobId: job.id })
                            }
                          >
                            {t("jobs_e5.dismiss")}
                          </button>
                        )}
                      </div>
                    </div>
                  );
                })
              )}
            </div>
          </div>
        </div>
      )}
    </>
  );
}
