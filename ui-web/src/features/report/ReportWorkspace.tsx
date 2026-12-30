import { useCallback, useEffect, useState } from "react";
import {
  rpcBridge,
  type ReportConfigData,
  type ReportExportCompleteEvent,
  type ReportExportProgressEvent,
  type ReportStatePayload,
} from "../../bridge/rpc";
import type { ToastKind } from "../../stores/appStore";
import { ReportA4Preview } from "./ReportA4Preview";
import { ReportConfigPanel } from "./ReportConfigPanel";
import { ReportSourcesPanel } from "./ReportSourcesPanel";

interface ReportWorkspaceProps {
  projectId: string;
  onPushToast: (msg: string, kind?: ToastKind) => void;
}

export function ReportWorkspace({
  projectId,
  onPushToast,
}: ReportWorkspaceProps) {
  const [state, setState] = useState<ReportStatePayload | null>(null);
  const [busyAction, setBusyAction] = useState(false);
  const [exportProgress, setExportProgress] = useState<number | null>(null);
  const [lastExportPath, setLastExportPath] = useState<string | null>(null);

  const loadState = useCallback(async () => {
    try {
      const next = await rpcBridge.invoke<ReportStatePayload>("report.getState");
      if (next && next.config) {
        setState(next);
      }
    } catch (err) {
      onPushToast(
        err instanceof Error ? err.message : "Failed to load PDF Report Studio",
        "error"
      );
    }
  }, [onPushToast]);

  useEffect(() => {
    void loadState();
  }, [projectId, loadState]);

  useEffect(() => {
    const unsubProg = rpcBridge.subscribeTelemetry<ReportExportProgressEvent>(
      "report.exportProgress",
      (ev) => {
        setExportProgress(ev.progress);
      }
    );
    const unsubDone = rpcBridge.subscribeTelemetry<ReportExportCompleteEvent>(
      "report.exportComplete",
      (ev) => {
        setExportProgress(null);
        if (ev.ok) {
          setLastExportPath(ev.outputPath);
          const kb = Math.max(1, Math.round((ev.sizeBytes || 0) / 1024));
          onPushToast(
            `PDF Report exported (${ev.pageCount} pages, ${kb} KB)`,
            "success"
          );
        } else {
          onPushToast(ev.error || "PDF export failed", "error");
        }
      }
    );
    return () => {
      unsubProg();
      unsubDone();
    };
  }, [onPushToast]);

  const handleUpdateConfig = async (patch: Partial<ReportConfigData>) => {
    setState((prev) =>
      prev ? { ...prev, config: { ...prev.config, ...patch } } : prev
    );
    try {
      const next = await rpcBridge.invoke<ReportStatePayload>(
        "report.updateConfig",
        { patch }
      );
      if (next && next.config) setState(next);
    } catch (err) {
      onPushToast(
        err instanceof Error ? err.message : "Failed to update report config",
        "error"
      );
    }
  };

  const handleAddClip = async (clipId: string) => {
    setBusyAction(true);
    try {
      const res = await rpcBridge.invoke<{ state?: ReportStatePayload }>(
        "report.addClipToStoryboard",
        { clipId },
        20000
      );
      if (res?.state) setState(res.state);
    } catch (err) {
      onPushToast(
        err instanceof Error ? err.message : "Failed to add clip snapshot",
        "error"
      );
    } finally {
      setBusyAction(false);
    }
  };

  const handleAddAllClips = async () => {
    if (!state) return;
    setBusyAction(true);
    try {
      let latest = state;
      for (const clip of state.availableClips) {
        const res = await rpcBridge.invoke<{ state?: ReportStatePayload }>(
          "report.addClipToStoryboard",
          { clipId: clip.id },
          20000
        );
        if (res?.state) latest = res.state;
      }
      setState(latest);
      onPushToast(
        `Added ${state.availableClips.length} clips to storyboard`,
        "success"
      );
    } catch (err) {
      onPushToast(
        err instanceof Error ? err.message : "Failed to add all clips",
        "error"
      );
    } finally {
      setBusyAction(false);
    }
  };

  const handleCaptureFrame = async () => {
    setBusyAction(true);
    try {
      const res = await rpcBridge.invoke<{ state?: ReportStatePayload }>(
        "report.captureCurrentVideoFrame",
        {},
        20000
      );
      if (res?.state) {
        setState(res.state);
        onPushToast("Captured current video frame to storyboard", "success");
      }
    } catch (err) {
      onPushToast(
        err instanceof Error ? err.message : "Failed to capture frame",
        "error"
      );
    } finally {
      setBusyAction(false);
    }
  };

  const handleRemoveItem = async (itemId: string) => {
    try {
      const next = await rpcBridge.invoke<ReportStatePayload>(
        "report.removeStoryboardItem",
        { itemId }
      );
      if (next && next.config) setState(next);
    } catch (err) {
      onPushToast(
        err instanceof Error ? err.message : "Failed to remove item",
        "error"
      );
    }
  };

  const handleMoveItem = async (index: number, direction: -1 | 1) => {
    if (!state) return;
    const target = index + direction;
    if (target < 0 || target >= state.storyboard.length) return;
    const ordered = state.storyboard.map((it) => it.id);
    const [moved] = ordered.splice(index, 1);
    ordered.splice(target, 0, moved);
    try {
      const next = await rpcBridge.invoke<ReportStatePayload>(
        "report.reorderStoryboard",
        { orderedIds: ordered }
      );
      if (next && next.config) setState(next);
    } catch (err) {
      onPushToast(
        err instanceof Error ? err.message : "Failed to reorder storyboard",
        "error"
      );
    }
  };

  const handleUpdateCaption = async (itemId: string, caption: string) => {
    try {
      const next = await rpcBridge.invoke<ReportStatePayload>(
        "report.updateItemCaption",
        { itemId, caption }
      );
      if (next && next.config) setState(next);
    } catch {
      // Ignore
    }
  };

  const handleClearStoryboard = async () => {
    try {
      const next = await rpcBridge.invoke<ReportStatePayload>(
        "report.clearStoryboard"
      );
      if (next && next.config) setState(next);
    } catch {
      // Ignore
    }
  };

  const handleExportPdf = async () => {
    try {
      await rpcBridge.invoke("report.exportPdfDialog", {}, 120000);
    } catch (err) {
      onPushToast(
        err instanceof Error ? err.message : "Failed to export PDF report",
        "error"
      );
    }
  };

  const handleOpenPdf = async (path: string, revealFolder: boolean) => {
    try {
      await rpcBridge.invoke("report.openPdfFile", { path, revealFolder });
    } catch {
      // Ignore
    }
  };

  if (!state) {
    return (
      <main className="flex flex-1 items-center justify-center bg-(--rl-bg-canvas) text-xs text-(--rl-text-secondary)">
        Loading Editorial PDF Report Studio...
      </main>
    );
  }

  return (
    <div className="flex min-h-0 flex-1 bg-(--rl-bg-canvas)">
      <ReportSourcesPanel
        availableClips={state.availableClips}
        storyboard={state.storyboard}
        busyAction={busyAction}
        onAddClip={(id) => void handleAddClip(id)}
        onAddAllClips={() => void handleAddAllClips()}
        onCaptureFrame={() => void handleCaptureFrame()}
        onRemoveItem={(id) => void handleRemoveItem(id)}
        onMoveItem={(i, d) => void handleMoveItem(i, d)}
        onUpdateCaption={(id, cap) => void handleUpdateCaption(id, cap)}
        onClearStoryboard={() => void handleClearStoryboard()}
      />

      <ReportA4Preview
        config={state.config}
        stats={state.stats}
        storyboard={state.storyboard}
      />

      <ReportConfigPanel
        config={state.config}
        exportProgress={exportProgress}
        lastExportPath={lastExportPath}
        onUpdateConfig={(patch) => void handleUpdateConfig(patch)}
        onExportPdf={() => void handleExportPdf()}
        onOpenPdf={(p, f) => void handleOpenPdf(p, f)}
      />
    </div>
  );
}

export default ReportWorkspace;
