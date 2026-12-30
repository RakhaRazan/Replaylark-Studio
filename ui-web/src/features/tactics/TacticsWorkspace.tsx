import { useCallback, useEffect, useState } from "react";
import {
  rpcBridge,
  type Board2dExportCompleteEvent,
  type Board2dExportProgressEvent,
  type Board2dGraphicKind,
  type Board2dOrientation,
  type Board2dPitchType,
  type Board2dPoint,
  type Board2dStatePayload,
} from "../../bridge/rpc";
import { useI18n } from "../../i18n/useI18n";
import type { ToastKind } from "../../stores/appStore";
import { BoardInspector } from "./BoardInspector";
import { BoardSidebar } from "./BoardSidebar";
import { StepStrip } from "./StepStrip";
import { TacticsPitchCanvas } from "./TacticsPitchCanvas";
import type { BoardSelection, BoardToolId } from "./types";

interface TacticsWorkspaceProps {
  projectId: string;
  onPushToast: (msg: string, kind?: ToastKind) => void;
}

export function TacticsWorkspace({
  projectId,
  onPushToast,
}: TacticsWorkspaceProps) {
  const { t } = useI18n();
  const [state, setState] = useState<Board2dStatePayload | null>(null);
  const [activeTool, setActiveTool] = useState<BoardToolId>("select");
  const [addPlayerTeam, setAddPlayerTeam] = useState<"home" | "away">("home");
  const [selection, setSelection] = useState<BoardSelection>({ type: "none" });
  const [exportProgress, setExportProgress] = useState<{
    kind: "mp4" | "png";
    progress: number;
  } | null>(null);

  const loadState = useCallback(async () => {
    try {
      const next = await rpcBridge.invoke<Board2dStatePayload>("board2d.getState");
      if (next && next.activeBoard) {
        setState(next);
      }
    } catch (err) {
      onPushToast(
        err instanceof Error ? err.message : t("board2d_v2.load_failed"),
        "error"
      );
    }
  }, [onPushToast, t]);

  useEffect(() => {
    void loadState();
  }, [projectId, loadState]);

  // Listen for background MP4 / PNG export progress & completion
  useEffect(() => {
    const unsubProg = rpcBridge.subscribeTelemetry<Board2dExportProgressEvent>(
      "board2d.exportProgress",
      (ev) => {
        setExportProgress({ kind: ev.kind, progress: ev.progress });
      }
    );
    const unsubDone = rpcBridge.subscribeTelemetry<Board2dExportCompleteEvent>(
      "board2d.exportComplete",
      (ev) => {
        setExportProgress(null);
        if (ev.ok) {
          onPushToast(
            ev.kind === "mp4"
              ? t("board2d_v2.mp4_exported_toast")
              : t("board2d_v2.png_saved_toast"),
            "success"
          );
        } else {
          onPushToast(ev.error || t("board2d_v2.export_failed"), "error");
        }
      }
    );
    return () => {
      unsubProg();
      unsubDone();
    };
  }, [onPushToast, t]);

  const invokeBoard = useCallback(
    async (
      method: string,
      params: Record<string, unknown> = {},
      onDone?: (res: Board2dStatePayload) => void
    ) => {
      try {
        const res = await rpcBridge.invoke<Board2dStatePayload>(method, params);
        if (res && res.activeBoard) {
          setState(res);
          onDone?.(res);
        }
      } catch (err) {
        onPushToast(
          err instanceof Error ? err.message : `Failed: ${method}`,
          "error"
        );
      }
    },
    [onPushToast]
  );

  // Global keyboard shortcuts: Delete/Backspace removes selected item, Ctrl+Z / Ctrl+Y undo/redo
  useEffect(() => {
    const onKeyDown = (e: KeyboardEvent) => {
      const tag = (e.target as HTMLElement | null)?.tagName;
      if (tag === "INPUT" || tag === "TEXTAREA" || tag === "SELECT") return;

      if ((e.ctrlKey || e.metaKey) && e.key.toLowerCase() === "z") {
        e.preventDefault();
        if (e.shiftKey) void invokeBoard("board2d.redo");
        else void invokeBoard("board2d.undo");
      } else if ((e.ctrlKey || e.metaKey) && e.key.toLowerCase() === "y") {
        e.preventDefault();
        void invokeBoard("board2d.redo");
      } else if (e.key === "Delete" || e.key === "Backspace") {
        if (selection.type === "token") {
          e.preventDefault();
          const id = selection.id;
          setSelection({ type: "none" });
          void invokeBoard("board2d.deleteToken", { tokenId: id });
        } else if (selection.type === "graphic") {
          e.preventDefault();
          const id = selection.id;
          setSelection({ type: "none" });
          void invokeBoard("board2d.deleteGraphic", { graphicId: id });
        }
      }
    };
    window.addEventListener("keydown", onKeyDown);
    return () => window.removeEventListener("keydown", onKeyDown);
  }, [selection, invokeBoard]);

  if (!state || !state.activeBoard) {
    return (
      <main className="flex flex-1 items-center justify-center bg-(--rl-bg-canvas) text-xs text-(--rl-text-secondary)">
        {t("board2d_v2.loading")}
      </main>
    );
  }

  const activeStep = state.activeBoard.steps[state.activeStepIndex];
  const selectedToken =
    selection.type === "token" && activeStep
      ? activeStep.tokens.find((tok) => tok.id === selection.id) ?? null
      : null;
  const selectedGraphic =
    selection.type === "graphic" && activeStep
      ? activeStep.graphics.find((g) => g.id === selection.id) ?? null
      : null;

  const handleInsertIntoTimeline = async () => {
    try {
      const res = await rpcBridge.invoke<{
        ok?: boolean;
        trackIndex?: number;
        boardTitle?: string;
      }>("board2d.insertIntoTimeline", {});
      if (res?.ok) {
        onPushToast(
          `${t("board2d_v2.inserted_timeline_toast")}: ${res.boardTitle || state.activeBoard.title}`,
          "success"
        );
      }
    } catch (err) {
      onPushToast(
        err instanceof Error ? err.message : t("board2d_v2.insert_failed"),
        "error"
      );
    }
  };

  const handleCaptureForReport = async () => {
    try {
      const res = await rpcBridge.invoke<{
        ok?: boolean;
        queueCount?: number;
      }>("board2d.captureForReport", {});
      if (res?.ok) {
        onPushToast(
          `${t("board2d_v2.captured_report_toast")} (${res.queueCount ?? 1})`,
          "success"
        );
      }
    } catch (err) {
      onPushToast(
        err instanceof Error ? err.message : t("board2d_v2.capture_failed"),
        "error"
      );
    }
  };

  const handleExportMp4 = async () => {
    try {
      await rpcBridge.invoke("board2d.exportMp4Dialog", {}, 120000);
    } catch (err) {
      onPushToast(
        err instanceof Error ? err.message : t("board2d_v2.export_failed"),
        "error"
      );
    }
  };

  const handleExportPng = async () => {
    try {
      await rpcBridge.invoke("board2d.exportPngDialog", {}, 120000);
    } catch (err) {
      onPushToast(
        err instanceof Error ? err.message : t("board2d_v2.export_failed"),
        "error"
      );
    }
  };

  return (
    <div className="flex min-h-0 flex-1 flex-col bg-(--rl-bg-canvas)">
      <div className="flex min-h-0 flex-1">
        <BoardSidebar
          boards={state.boards}
          activeBoardIndex={state.activeBoardIndex}
          activeBoard={state.activeBoard}
          activeTool={activeTool}
          addPlayerTeam={addPlayerTeam}
          onSelectBoard={(index) => {
            setSelection({ type: "none" });
            void invokeBoard("board2d.selectDocument", { index });
          }}
          onCreateBoard={() => {
            setSelection({ type: "none" });
            void invokeBoard("board2d.createDocument");
          }}
          onDuplicateBoard={() => {
            setSelection({ type: "none" });
            void invokeBoard("board2d.duplicateDocument");
          }}
          onDeleteBoard={() => {
            setSelection({ type: "none" });
            void invokeBoard("board2d.deleteDocument");
          }}
          onRenameBoard={(title) => {
            void invokeBoard("board2d.renameDocument", { title });
          }}
          onSetPitchConfig={(
            pitchType: Board2dPitchType,
            orientation: Board2dOrientation
          ) => {
            void invokeBoard("board2d.setPitchConfig", {
              pitchType,
              orientation,
            });
          }}
          onApplyFormation={(team, preset) => {
            setSelection({ type: "none" });
            void invokeBoard("board2d.applyFormation", { team, preset });
          }}
          onSelectTool={setActiveTool}
          onChangeAddPlayerTeam={setAddPlayerTeam}
        />

        <TacticsPitchCanvas
          board={state.activeBoard}
          activeStepIndex={state.activeStepIndex}
          activeTool={activeTool}
          addPlayerTeam={addPlayerTeam}
          selection={selection}
          canUndo={state.canUndo}
          canRedo={state.canRedo}
          onSelect={setSelection}
          onAddToken={(team, x, y) => {
            void invokeBoard(
              "board2d.addToken",
              { team, x, y },
              (res) => {
                if (res.createdTokenId) {
                  setSelection({ type: "token", id: res.createdTokenId });
                }
              }
            );
          }}
          onMoveTokenCommit={(tokenId, x, y) => {
            void invokeBoard("board2d.updateToken", {
              tokenId,
              x,
              y,
              commit: true,
            });
          }}
          onMoveBallCommit={(x, y) => {
            void invokeBoard("board2d.setBall", { x, y, commit: true });
          }}
          onAddGraphic={(
            kind: Board2dGraphicKind,
            pts: Board2dPoint[],
            text?: string
          ) => {
            void invokeBoard(
              "board2d.addGraphic",
              {
                kind,
                pts,
                color: kind === "zone" ? "#38BDF8" : "#FFD166",
                text: text ?? "",
              },
              (res) => {
                if (res.createdGraphicId) {
                  setSelection({ type: "graphic", id: res.createdGraphicId });
                }
                setActiveTool("select");
              }
            );
          }}
          onUpdateGraphicCurveCommit={(graphicId, curveCtrl) => {
            void invokeBoard("board2d.updateGraphic", {
              graphicId,
              patch: { curveCtrl },
              commit: true,
            });
          }}
          onUndo={() => void invokeBoard("board2d.undo")}
          onRedo={() => void invokeBoard("board2d.redo")}
          onSelectStep={(stepIndex) => {
            setSelection({ type: "none" });
            void invokeBoard("board2d.selectStep", { stepIndex });
          }}
        />

        <BoardInspector
          activeBoard={state.activeBoard}
          activeStepIndex={state.activeStepIndex}
          selection={selection}
          selectedToken={selectedToken}
          selectedGraphic={selectedGraphic}
          exportProgress={exportProgress}
          onUpdateToken={(tokenId, patch) => {
            void invokeBoard("board2d.updateToken", {
              tokenId,
              ...patch,
              commit: true,
            });
          }}
          onDeleteToken={(tokenId) => {
            setSelection({ type: "none" });
            void invokeBoard("board2d.deleteToken", { tokenId });
          }}
          onUpdateGraphic={(graphicId, patch) => {
            void invokeBoard("board2d.updateGraphic", {
              graphicId,
              patch,
              commit: true,
            });
          }}
          onDeleteGraphic={(graphicId) => {
            setSelection({ type: "none" });
            void invokeBoard("board2d.deleteGraphic", { graphicId });
          }}
          onInsertIntoTimeline={() => void handleInsertIntoTimeline()}
          onCaptureForReport={() => void handleCaptureForReport()}
          onExportMp4={() => void handleExportMp4()}
          onExportPng={() => void handleExportPng()}
        />
      </div>

      <StepStrip
        steps={state.activeBoard.steps}
        activeStepIndex={state.activeStepIndex}
        onSelectStep={(stepIndex) => {
          setSelection({ type: "none" });
          void invokeBoard("board2d.selectStep", { stepIndex });
        }}
        onAddStep={() => {
          setSelection({ type: "none" });
          void invokeBoard("board2d.addStep");
        }}
        onDuplicateStep={() => {
          setSelection({ type: "none" });
          void invokeBoard("board2d.duplicateStep", {
            stepIndex: state.activeStepIndex,
          });
        }}
        onDeleteStep={() => {
          setSelection({ type: "none" });
          void invokeBoard("board2d.deleteStep", {
            stepIndex: state.activeStepIndex,
          });
        }}
        onChangeDuration={(stepIndex, durationMs) => {
          void invokeBoard("board2d.setStepDuration", {
            stepIndex,
            durationMs,
          });
        }}
      />
    </div>
  );
}

export default TacticsWorkspace;
