import type { ViewportCompositionMode } from "../bridge/rpc";
import { useI18n } from "../i18n/useI18n";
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
  viewportMode,
  onDismiss,
}: {
  toasts: ToastItem[];
  viewportMode?: ViewportCompositionMode;
  onDismiss: (id: number) => void;
}) {
  const { t } = useI18n();
  if (toasts.length === 0) return null;

  const isChildHwnd = viewportMode === "child_hwnd_fallback";

  return (
    <div
      className={`pointer-events-none fixed z-80 flex flex-col gap-2 ${
        isChildHwnd ? "right-2 bottom-2" : "right-4 bottom-4"
      }`}
    >
      {toasts.slice(-3).map((item) => {
        const text = item.i18nKey
          ? item.detail
            ? `${t(item.i18nKey)}: ${item.detail}`
            : t(item.i18nKey)
          : item.message;
        return (
          <button
            key={item.id}
            type="button"
            onClick={() => onDismiss(item.id)}
            className={`rl-glass pointer-events-auto flex cursor-pointer items-center gap-2.5 rounded-xl px-3.5 py-2 text-left text-xs font-medium ${
              isChildHwnd ? "max-w-64" : "max-w-sm"
            }`}
          >
            <span
              className="inline-block h-2 w-2 shrink-0 rounded-full"
              style={{ backgroundColor: kindColor(item.kind) }}
            />
            <span>{text}</span>
          </button>
        );
      })}
    </div>
  );
}
