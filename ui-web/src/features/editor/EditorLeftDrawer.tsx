import type { EditorToolId, TimelineSequencePayload } from "../../bridge/rpc";
import { useI18n } from "../../i18n/useI18n";
import type { ToastKind } from "../../stores/appStore";
import { DrawingRail } from "./DrawingRail";
import { FxBrowserPanel } from "./FxBrowserPanel";
import { MediaBinPanel } from "./MediaBinPanel";

export type LeftDrawerTabId = "drawing" | "media" | "fx";

export interface EditorLeftDrawerProps {
  projectId: string;
  activeTab: LeftDrawerTabId;
  activeTool: EditorToolId;
  selectedStripId?: string | null;
  selectedOverlapId?: string | null;
  onSelectTab: (tab: LeftDrawerTabId) => void;
  onSelectTool: (tool: EditorToolId) => void;
  onSequenceChange: (seq: TimelineSequencePayload) => void;
  onPushToast: (message: string, kind?: ToastKind) => void;
  onActivateGizmoForStrip?: (stripId: string) => void;
}

export function EditorLeftDrawer({
  projectId,
  activeTab,
  activeTool,
  selectedStripId = null,
  selectedOverlapId = null,
  onSelectTab,
  onSelectTool,
  onSequenceChange,
  onPushToast,
  onActivateGizmoForStrip,
}: EditorLeftDrawerProps) {
  const { t } = useI18n();
  const drawerOpen = activeTab !== "drawing";

  return (
    <div className="flex min-h-0 shrink-0">
      {/* Compact 52px Left Icon Rail (Mode Switcher + Drawing Tools when in Drawing mode) */}
      <div
        className="rl-surface flex w-13 shrink-0 flex-col items-center border-r py-1.5"
        style={{ borderColor: "var(--rl-border-subtle)" }}
      >
        <div
          className="mb-1.5 flex flex-col items-center gap-1 border-b pb-1.5"
          style={{ borderColor: "var(--rl-border-subtle)" }}
        >
          <button
            type="button"
            onClick={() => onSelectTab("drawing")}
            title={t("mediabin_e2.tab_drawing")}
            className={`flex h-8 w-8 items-center justify-center rounded-lg border transition-colors ${
              activeTab === "drawing"
                ? "border-(--rl-accent-highlight) bg-(--rl-accent) text-white"
                : "border-transparent opacity-75 hover:opacity-100"
            }`}
          >
            <svg className="h-4 w-4" viewBox="0 0 24 24" fill="none" stroke="currentColor" strokeWidth="2">
              <path d="M12 19l7-7 3 3-7 7-3-3z" />
              <path d="M18 13l-1.5-7.5L2 2l3.5 14.5L13 18l5-5z" />
            </svg>
          </button>

          <button
            type="button"
            onClick={() =>
              onSelectTab(activeTab === "media" ? "drawing" : "media")
            }
            title={t("mediabin_e2.tab_media")}
            className={`flex h-8 w-8 items-center justify-center rounded-lg border transition-colors ${
              activeTab === "media"
                ? "border-(--rl-accent-highlight) bg-(--rl-accent) text-white"
                : "border-transparent opacity-75 hover:opacity-100"
            }`}
          >
            <svg className="h-4 w-4" viewBox="0 0 24 24" fill="none" stroke="currentColor" strokeWidth="2">
              <rect x="3" y="4" width="18" height="16" rx="2" />
              <path d="M7 4v16M17 4v16M3 10h4M17 10h4M3 14h4M17 14h4" />
            </svg>
          </button>

          <button
            type="button"
            onClick={() => onSelectTab(activeTab === "fx" ? "drawing" : "fx")}
            title={t("mediabin_e2.tab_fx")}
            className={`flex h-8 w-8 items-center justify-center rounded-lg border transition-colors ${
              activeTab === "fx"
                ? "border-(--rl-accent-highlight) bg-(--rl-accent) text-white"
                : "border-transparent opacity-75 hover:opacity-100"
            }`}
          >
            <svg className="h-4 w-4" viewBox="0 0 24 24" fill="none" stroke="currentColor" strokeWidth="2">
              <path d="M12 3l1.9 5.8L20 10.7l-4.9 3.6 1.9 5.7-5-3.6-5 3.6 1.9-5.7L4 10.7l6.1-1.9z" />
            </svg>
          </button>
        </div>

        {/* Drawing tools stack stays directly accessible in the 52px rail */}
        <div className="min-h-0 flex-1 overflow-y-auto">
          <DrawingRail
            activeTool={activeTool}
            embedded
            onSelectTool={(tool) => {
              onSelectTool(tool);
            }}
          />
        </div>
      </div>

      {/* Collapsible 240px Drawer (defaults closed in Drawing mode for maximum video area on 1280x720) */}
      {drawerOpen && (
        <aside
          className="rl-surface flex w-60 shrink-0 flex-col border-r"
          style={{ borderColor: "var(--rl-border-subtle)" }}
        >
          {activeTab === "media" ? (
            <MediaBinPanel
              projectId={projectId}
              onSequenceChange={onSequenceChange}
              onPushToast={onPushToast}
            />
          ) : (
            <FxBrowserPanel
              selectedStripId={selectedStripId}
              selectedOverlapId={selectedOverlapId}
              onSequenceChange={onSequenceChange}
              onPushToast={onPushToast}
              onActivateGizmoForStrip={onActivateGizmoForStrip}
            />
          )}
        </aside>
      )}
    </div>
  );
}
