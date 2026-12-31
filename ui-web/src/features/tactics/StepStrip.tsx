import type { Board2dStep } from "../../bridge/rpc";
import { useI18n } from "../../i18n/useI18n";

interface StepStripProps {
  steps: Board2dStep[];
  activeStepIndex: number;
  onSelectStep: (index: number) => void;
  onAddStep: () => void;
  onDuplicateStep: () => void;
  onDeleteStep: () => void;
  onChangeDuration: (stepIndex: number, durationMs: number) => void;
}

export function StepStrip({
  steps,
  activeStepIndex,
  onSelectStep,
  onAddStep,
  onDuplicateStep,
  onDeleteStep,
  onChangeDuration,
}: StepStripProps) {
  const { t } = useI18n();
  const canDelete = steps.length > 1;

  return (
    <footer className="flex h-24 shrink-0 items-center gap-2 border-t border-(--rl-border-subtle) bg-(--rl-bg-surface) px-3 py-2">
      <div className="flex flex-1 items-center gap-2 overflow-x-auto pb-0.5">
        {steps.map((step, idx) => {
          const isActive = idx === activeStepIndex;
          const secVal = Number((step.durationMs / 1000).toFixed(1));
          return (
            <div
              key={idx}
              role="button"
              tabIndex={0}
              onClick={() => onSelectStep(idx)}
              onKeyDown={(e) => {
                if (e.key === "Enter" || e.key === " ") {
                  e.preventDefault();
                  onSelectStep(idx);
                }
              }}
              className={`flex h-16 w-32 shrink-0 cursor-pointer flex-col justify-between rounded-lg border px-2.5 py-2 transition-colors ${
                isActive
                  ? "border-(--rl-accent) bg-(--rl-accent-soft) ring-2 ring-(--rl-accent)"
                  : "border-(--rl-border-subtle) bg-(--rl-bg-elevated) hover:border-(--rl-accent)"
              }`}
            >
              <div className="flex items-center justify-between gap-1">
                <span className="text-xs font-semibold text-(--rl-text-primary)">
                  {t("board2d_v2.step_label")} {idx + 1}
                </span>
                <span className="tabular-nums text-xs text-(--rl-text-muted)">
                  {step.tokens.length}p
                </span>
              </div>

              <div
                className="flex items-center gap-1"
                onClick={(e) => e.stopPropagation()}
              >
                <input
                  type="number"
                  min={0.5}
                  max={8}
                  step={0.5}
                  aria-label={`${t("board2d_v2.step_label")} ${idx + 1} ${t("board2d_v2.duration_sec")}`}
                  className="tabular-nums w-13 rounded border border-(--rl-border-subtle) bg-(--rl-bg-surface) px-1.5 py-0.5 text-xs text-(--rl-text-primary) outline-none focus:border-(--rl-accent)"
                  value={secVal}
                  onChange={(e) => {
                    const parsed = parseFloat(e.target.value);
                    if (!Number.isNaN(parsed)) {
                      const clamped = Math.min(8, Math.max(0.5, parsed));
                      onChangeDuration(idx, Math.round(clamped * 1000));
                    }
                  }}
                />
                <span className="text-xs text-(--rl-text-muted)">s</span>
              </div>
            </div>
          );
        })}
      </div>

      <div className="flex shrink-0 items-center gap-1.5 border-l border-(--rl-border-subtle) pl-3">
        <button
          type="button"
          className="rl-btn rl-btn-primary px-2.5 py-1.5 text-xs"
          onClick={onAddStep}
          title={t("tooltips.board2d_add_step_desc")}
        >
          + {t("board2d_v2.add_step")}
        </button>
        <button
          type="button"
          className="rl-btn px-2.5 py-1.5 text-xs"
          onClick={onDuplicateStep}
          title={t("tooltips.board2d_dup_step_desc")}
        >
          {t("board2d_v2.duplicate_step")}
        </button>
        <button
          type="button"
          className="rl-btn px-2.5 py-1.5 text-xs disabled:cursor-not-allowed disabled:opacity-45"
          disabled={!canDelete}
          onClick={onDeleteStep}
          title={
            canDelete
              ? t("tooltips.board2d_del_step_desc")
              : t("board2d_v2.delete_step_disabled_tip")
          }
        >
          {t("board2d_v2.delete_step")}
        </button>
      </div>
    </footer>
  );
}
