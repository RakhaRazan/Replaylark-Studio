import type { ToastItem, ToastKind } from "../stores/appStore";

function kindColor(kind: ToastKind): string {
  switch (kind) {
    case "success":
      return "var(--rl-status-ok)";
    case "warning":
      return "var(--rl-status-warn)";
    case "error":
      return "var(--rl-status-err)";
    default:
      return "var(--rl-status-info)";
  }
}

export function ToastStack({
  toasts,
  onDismiss,
}: {
  toasts: ToastItem[];
  onDismiss: (id: number) => void;
}) {
  if (toasts.length === 0) return null;

  return (
    <div className="pointer-events-none fixed bottom-4 right-4 z-[80] flex flex-col gap-2">
      {toasts.slice(-3).map((t) => (
        <button
          key={t.id}
          type="button"
          onClick={() => onDismiss(t.id)}
          className="rl-glass pointer-events-auto flex max-w-sm cursor-pointer items-center gap-2.5 rounded-xl px-3.5 py-2 text-left text-xs font-medium"
        >
          <span
            className="inline-block h-2 w-2 shrink-0 rounded-full"
            style={{ backgroundColor: kindColor(t.kind) }}
          />
          <span>{t.message}</span>
        </button>
      ))}
    </div>
  );
}
