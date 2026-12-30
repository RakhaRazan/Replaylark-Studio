import { useCallback, useEffect, useRef, useState } from "react";
import {
  rpcBridge,
  type ClipSentiment,
  type ScanCompleteEvent,
  type ScanProgressEvent,
  type TaggingStatePayload,
  type ViewportCompositionMode,
} from "../../bridge/rpc";
import { TransportBar } from "../../components/TransportBar";
import { useI18n } from "../../i18n/useI18n";
import type { ToastKind } from "../../stores/appStore";
import { CodingBoardPanel } from "./CodingBoardPanel";
import { TaggedClipsPanel } from "./TaggedClipsPanel";

const EMPTY_TAGGING_STATE: TaggingStatePayload = {
  hasActiveProject: false,
  mediaDurationMs: 0,
  board: {
    boardId: "pro_tactical",
    templateId: "pro_tactical",
    name: "Pro Tactical",
    columns: 2,
    preRollMs: 4000,
    postRollMs: 6000,
    liveToggleMode: false,
    phaseSortOrder: ["Attacking", "Transition", "Defending", "Set Pieces"],
    buttons: [],
    pendingClips: [],
  },
  clips: [],
  suggestions: [],
  scan: {
    running: false,
    progress: 0,
    stageKey: "",
    pendingCount: 0,
    highConfidenceCount: 0,
  },
};

export interface TaggingWorkspaceProps {
  projectId: string;
  viewportMode: ViewportCompositionMode;
  hardwareTier: 0 | 1 | 2;
  stageRef: React.RefObject<HTMLDivElement | null>;
  onSwitchToEditor: () => void;
  onPushToast: (message: string, kind?: ToastKind) => void;
}

export function TaggingWorkspace({
  projectId,
  viewportMode,
  hardwareTier,
  stageRef,
  onSwitchToEditor,
  onPushToast,
}: TaggingWorkspaceProps) {
  const { t } = useI18n();
  const [state, setState] = useState<TaggingStatePayload>(EMPTY_TAGGING_STATE);
  const centerStageWrapRef = useRef<HTMLDivElement | null>(null);
  const playheadMsRef = useRef<number>(0);

  const refreshState = useCallback(async () => {
    try {
      const next = await rpcBridge.invoke<TaggingStatePayload>("tagging.getState");
      if (next && next.board) {
        setState(next);
      }
    } catch {
      // Ignore
    }
  }, []);

  useEffect(() => {
    void refreshState();
  }, [projectId, refreshState]);

  // Listen to background MatchMomentScanner push events
  useEffect(() => {
    const unsubProg = rpcBridge.subscribeTelemetry<ScanProgressEvent>(
      "tagging.scanProgress",
      (ev) => {
        setState((prev) => ({
          ...prev,
          scan: {
            ...prev.scan,
            running: true,
            progress: ev.progress ?? 0,
            stageKey: ev.stageKey ?? "auto_suggest.scanning",
          },
        }));
      }
    );

    const unsubDone = rpcBridge.subscribeTelemetry<ScanCompleteEvent>(
      "tagging.scanComplete",
      (ev) => {
        setState((prev) => ({
          ...prev,
          suggestions: ev.suggestions ?? prev.suggestions,
          scan: {
            running: false,
            progress: ev.cancelled ? prev.scan.progress : 1,
            stageKey: "auto_suggest.stage_done",
            pendingCount: ev.pendingCount ?? 0,
            highConfidenceCount: ev.highConfidenceCount ?? 0,
          },
        }));
        if (ev.cancelled) {
          onPushToast(t("auto_suggest.cancelled_toast"), "info");
        } else if (ev.ok) {
          onPushToast(
            `${t("auto_suggest.found_prefix")} ${ev.pendingCount ?? 0} ${t(
              "auto_suggest.found_suffix"
            )}`,
            "success"
          );
        } else if (ev.error) {
          onPushToast(ev.error, "error");
        }
      }
    );

    return () => {
      unsubProg();
      unsubDone();
    };
  }, [onPushToast, t]);

  const handleSelectPreset = async (presetName: "Pro_Tactical" | "Simple_Youth") => {
    try {
      const next = await rpcBridge.invoke<TaggingStatePayload>(
        "tagging.selectBoardPreset",
        { presetName }
      );
      if (next?.board) setState(next);
    } catch (err) {
      onPushToast(err instanceof Error ? err.message : "Failed to switch preset", "error");
    }
  };

  const handleUpdateRoll = async (preSec: number, postSec: number) => {
    try {
      const next = await rpcBridge.invoke<TaggingStatePayload>("tagging.updateRoll", {
        preSec,
        postSec,
      });
      if (next?.board) setState(next);
    } catch (err) {
      onPushToast(err instanceof Error ? err.message : "Failed to update roll", "error");
    }
  };

  const handleTriggerButton = async (buttonId: string) => {
    try {
      const res = await rpcBridge.invoke<{
        completed?: boolean;
        openedPending?: boolean;
        state?: TaggingStatePayload;
      }>("tagging.triggerTag", { buttonId });
      if (res.state?.board) {
        setState(res.state);
      }
      if (res.completed) {
        onPushToast(t("tagging.tagged_toast"), "success");
      }
    } catch (err) {
      onPushToast(err instanceof Error ? err.message : "Failed to tag event", "error");
    }
  };

  const handleUpdateClip = async (patch: {
    clipId: string;
    inMs?: number;
    outMs?: number;
    label?: string;
    sentiment?: ClipSentiment;
    notes?: string;
  }) => {
    try {
      const res = await rpcBridge.invoke<{ state?: TaggingStatePayload }>(
        "tagging.updateClip",
        patch
      );
      if (res.state?.board) setState(res.state);
    } catch (err) {
      onPushToast(err instanceof Error ? err.message : "Failed to update clip", "error");
    }
  };

  const handleDeleteClip = async (clipId: string) => {
    try {
      const res = await rpcBridge.invoke<{ state?: TaggingStatePayload }>(
        "tagging.deleteClip",
        { clipId }
      );
      if (res.state?.board) setState(res.state);
    } catch (err) {
      onPushToast(err instanceof Error ? err.message : "Failed to delete clip", "error");
    }
  };

  const handleSendToEditor = async (clipIds: string[]) => {
    try {
      await rpcBridge.invoke("tagging.sendToEditor", { clipIds });
      onPushToast(t("tagging.sent_to_editor_toast"), "success");
      onSwitchToEditor();
    } catch (err) {
      onPushToast(
        err instanceof Error ? err.message : "Failed to send clips to Editor",
        "error"
      );
    }
  };

  const handlePreviewRange = async (inMs: number, outMs: number, loop: boolean) => {
    try {
      await rpcBridge.invoke("playback.setLoop", {
        enabled: loop,
        inMs,
        outMs,
      });
      await rpcBridge.invoke("playback.seek", { timeMs: inMs });
      await rpcBridge.invoke("playback.play");
    } catch {
      // Ignore
    }
  };

  const handleStartAutoSuggest = async () => {
    try {
      await rpcBridge.invoke("tagging.startAutoSuggest");
      setState((prev) => ({
        ...prev,
        scan: { ...prev.scan, running: true, progress: 0 },
      }));
    } catch (err) {
      onPushToast(
        err instanceof Error ? err.message : "Failed to start Auto-Suggest",
        "error"
      );
    }
  };

  const handleCancelAutoSuggest = async () => {
    await rpcBridge.invoke("tagging.cancelAutoSuggest").catch(() => {});
  };

  const handleAcceptSuggestion = async (id: string) => {
    try {
      const res = await rpcBridge.invoke<{ state?: TaggingStatePayload }>(
        "tagging.acceptSuggestion",
        { id }
      );
      if (res.state?.board) setState(res.state);
      onPushToast(t("auto_suggest.accepted_toast"), "success");
    } catch (err) {
      onPushToast(err instanceof Error ? err.message : "Failed to accept suggestion", "error");
    }
  };

  const handleSkipSuggestion = async (id: string) => {
    try {
      const res = await rpcBridge.invoke<{ state?: TaggingStatePayload }>(
        "tagging.skipSuggestion",
        { id }
      );
      if (res.state?.board) setState(res.state);
    } catch {
      // Ignore
    }
  };

  const handleAcceptHighConfidence = async () => {
    try {
      const res = await rpcBridge.invoke<{
        acceptedCount?: number;
        state?: TaggingStatePayload;
      }>("tagging.acceptHighConfidence", { minConfidence: 0.75 });
      if (res.state?.board) setState(res.state);
      onPushToast(
        `${t("auto_suggest.accepted_toast")} (${res.acceptedCount ?? 0})`,
        "success"
      );
    } catch (err) {
      onPushToast(err instanceof Error ? err.message : "Failed to accept suggestions", "error");
    }
  };

  const handleImportXml = async () => {
    try {
      const res = await rpcBridge.invoke<{
        canceled?: boolean;
        importedCount?: number;
        state?: TaggingStatePayload;
      }>("tagging.importXmlCsvDialog");
      if (!res.canceled && res.state?.board) {
        setState(res.state);
        onPushToast(`${t("tagging.import_xml_success")} (${res.importedCount ?? 0})`, "success");
      }
    } catch (err) {
      onPushToast(err instanceof Error ? err.message : t("tagging.import_xml_error"), "error");
    }
  };

  const handleExportXml = async () => {
    try {
      const res = await rpcBridge.invoke<{ canceled?: boolean; count?: number }>(
        "tagging.exportXmlDialog"
      );
      if (!res.canceled) {
        onPushToast(`${t("tagging.export_success")} (${res.count ?? 0})`, "success");
      }
    } catch (err) {
      onPushToast(err instanceof Error ? err.message : "XML export failed", "error");
    }
  };

  const handleExportCsv = async () => {
    try {
      const res = await rpcBridge.invoke<{ canceled?: boolean; count?: number }>(
        "tagging.exportCsvDialog"
      );
      if (!res.canceled) {
        onPushToast(`${t("tagging.export_success")} (${res.count ?? 0})`, "success");
      }
    } catch (err) {
      onPushToast(err instanceof Error ? err.message : "CSV export failed", "error");
    }
  };

  return (
    <div className="flex min-h-0 flex-1 bg-transparent">
      {/* Left 280px Coding Board */}
      <CodingBoardPanel
        board={state.board}
        hasActiveProject={state.hasActiveProject}
        onSelectPreset={(p) => void handleSelectPreset(p)}
        onUpdateRoll={(pre, post) => void handleUpdateRoll(pre, post)}
        onTriggerButton={(id) => void handleTriggerButton(id)}
        onImportXml={() => void handleImportXml()}
        onExportXml={() => void handleExportXml()}
        onExportCsv={() => void handleExportCsv()}
      />

      {/* Center Fluid Video Stage + Dual-Mode Auto-Hide / Docked Transport Bar */}
      <main
        ref={centerStageWrapRef}
        className="relative flex min-w-0 flex-1 flex-col bg-transparent"
      >
        <div
          ref={stageRef}
          className="min-h-0 w-full flex-1 bg-transparent"
          data-tour="viewport-stage"
        />
        <TransportBar
          viewportMode={viewportMode}
          hardwareTier={hardwareTier}
          stageContainerRef={centerStageWrapRef}
          playheadMsRef={playheadMsRef}
        />
      </main>

      {/* Right 320px Tagged Clips + Auto-Suggest Panel */}
      <TaggedClipsPanel
        clips={state.clips}
        suggestions={state.suggestions}
        scan={state.scan}
        mediaDurationMs={state.mediaDurationMs}
        playheadMsRef={playheadMsRef}
        onStartAutoSuggest={() => void handleStartAutoSuggest()}
        onCancelAutoSuggest={() => void handleCancelAutoSuggest()}
        onAcceptSuggestion={(id) => void handleAcceptSuggestion(id)}
        onSkipSuggestion={(id) => void handleSkipSuggestion(id)}
        onAcceptHighConfidence={() => void handleAcceptHighConfidence()}
        onPreviewRange={(inMs, outMs, loop) => void handlePreviewRange(inMs, outMs, loop)}
        onUpdateClip={(patch) => void handleUpdateClip(patch)}
        onDeleteClip={(id) => void handleDeleteClip(id)}
        onSendToEditor={(ids) => void handleSendToEditor(ids)}
      />
    </div>
  );
}
