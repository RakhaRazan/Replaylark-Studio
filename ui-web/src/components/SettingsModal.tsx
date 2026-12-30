import { useEffect, useState } from "react";
import {
  rpcBridge,
  type DiagnosticsPayload,
  type DisplayInfo,
  type QuickSystemTestResult,
  type StudioSettings,
} from "../bridge/rpc";
import { SUPPORTED_LOCALES } from "../i18n/useI18n";
import type { SettingsTabId, ToastKind } from "../stores/appStore";

interface SettingsModalProps {
  open: boolean;
  activeTab: SettingsTabId;
  onChangeTab: (tab: SettingsTabId) => void;
  onClose: () => void;
  settings: StudioSettings;
  hardwareTier: 0 | 1 | 2;
  gpuName: string;
  vramMb: number;
  ramMb: number;
  webview2Version: string;
  onSavePatch: (patch: Partial<StudioSettings>) => Promise<void>;
  onResetTab: (tab: SettingsTabId) => Promise<void>;
  onPushToast: (msg: string, kind?: ToastKind) => void;
}

const TABS: Array<{ id: SettingsTabId; label: string }> = [
  { id: "appearance", label: "Appearance" },
  { id: "language", label: "Language" },
  { id: "hardware", label: "Hardware" },
  { id: "tracking", label: "Tracking" },
  { id: "shortcuts", label: "Shortcuts" },
  { id: "storage", label: "Storage" },
  { id: "diagnostics", label: "Diagnostics" },
];

const ACCENTS: Array<StudioSettings["accent"]> = [
  "indigo",
  "orange",
  "green",
  "red",
  "blue",
];

export default function SettingsModal({
  open,
  activeTab,
  onChangeTab,
  onClose,
  settings,
  hardwareTier,
  gpuName,
  vramMb,
  ramMb,
  webview2Version,
  onSavePatch,
  onResetTab,
  onPushToast,
}: SettingsModalProps) {
  const [hwAdvancedOpen, setHwAdvancedOpen] = useState(false);
  const [displays, setDisplays] = useState<DisplayInfo[]>([]);
  const [diag, setDiag] = useState<DiagnosticsPayload | null>(null);
  const [quickTest, setQuickTest] = useState<QuickSystemTestResult | null>(
    null
  );

  useEffect(() => {
    if (!open) return;
    if (activeTab === "hardware") {
      void rpcBridge
        .invoke<{ displays: DisplayInfo[] }>("settings.listDisplays")
        .then((res) => setDisplays(res.displays ?? []))
        .catch(() => {});
    }
    if (activeTab === "diagnostics") {
      void rpcBridge
        .invoke<DiagnosticsPayload>("system.getDiagnostics")
        .then((res) => setDiag(res))
        .catch(() => {});
    }
  }, [open, activeTab]);

  if (!open) return null;

  const handleClearCache = async () => {
    try {
      const res = await rpcBridge.invoke<{ freedBytes: number }>(
        "settings.clearCache"
      );
      const mb = (res.freedBytes / (1024 * 1024)).toFixed(2);
      onPushToast(`Cleared proxy cache (${mb} MB freed)`, "success");
    } catch {
      onPushToast("Failed to clear cache", "error");
    }
  };

  const handleQuickTest = async () => {
    try {
      const res = await rpcBridge.invoke<QuickSystemTestResult>(
        "system.runQuickSystemTest"
      );
      setQuickTest(res);
      onPushToast(
        res.passed ? "Quick System Test: PASS" : "Quick System Test found issues",
        res.passed ? "success" : "warning"
      );
    } catch {
      onPushToast("Quick System Test failed", "error");
    }
  };

  const handleCopyDiag = async () => {
    const text = JSON.stringify(
      {
        appVersion: "2.0.0",
        hardwareTier,
        gpuName,
        vramMb,
        ramMb,
        webview2Version,
        diagnostics: diag,
      },
      null,
      2
    );
    try {
      await navigator.clipboard.writeText(text);
      onPushToast("System info copied to clipboard", "success");
    } catch {
      onPushToast("Clipboard write unavailable", "warning");
    }
  };

  return (
    <div
      className="fixed inset-0 z-50 flex items-center justify-center p-4"
      style={{ backgroundColor: "var(--rl-bg-scrim)" }}
      onMouseDown={(e) => {
        if (e.target === e.currentTarget) onClose();
      }}
    >
      <div
        className="rl-surface flex h-[min(640px,88vh)] w-[min(860px,94vw)] overflow-hidden rounded-2xl border shadow-2xl"
        role="dialog"
        aria-label="Studio Settings"
      >
        {/* Left Navigation */}
        <aside
          className="flex w-48 shrink-0 flex-col border-r p-3"
          style={{
            backgroundColor: "var(--rl-bg-canvas)",
            borderColor: "var(--rl-border-subtle)",
          }}
        >
          <div className="mb-3 px-2 text-sm font-bold">Studio Settings</div>
          <nav className="flex flex-1 flex-col gap-1 overflow-y-auto">
            {TABS.map((tab) => {
              const active = tab.id === activeTab;
              return (
                <button
                  key={tab.id}
                  type="button"
                  onClick={() => onChangeTab(tab.id)}
                  className="cursor-pointer rounded-lg px-2.5 py-2 text-left text-xs font-semibold transition-colors"
                  style={{
                    backgroundColor: active
                      ? "var(--rl-accent-soft)"
                      : "transparent",
                    color: active
                      ? "var(--rl-text-primary)"
                      : "var(--rl-text-secondary)",
                  }}
                >
                  {tab.label}
                </button>
              );
            })}
          </nav>
          <button
            type="button"
            className="rl-btn mt-2 w-full"
            onClick={onClose}
          >
            Close
          </button>
        </aside>

        {/* Right Scrollable Panel (zero clipping at 80% - 150% scale) */}
        <section className="flex min-w-0 flex-1 flex-col">
          <div
            className="flex items-center justify-between border-b px-5 py-3"
            style={{ borderColor: "var(--rl-border-subtle)" }}
          >
            <h2 className="text-sm font-bold capitalize">{activeTab}</h2>
            {activeTab !== "diagnostics" && (
              <button
                type="button"
                className="rl-btn text-[11px]"
                onClick={() => void onResetTab(activeTab)}
              >
                Reset This Tab
              </button>
            )}
          </div>

          <div className="flex-1 space-y-4 overflow-y-auto p-5 text-xs">
            {activeTab === "appearance" && (
              <>
                <SettingRow label="Theme">
                  <select
                    className="rl-btn"
                    value={settings.theme}
                    onChange={(e) =>
                      void onSavePatch({
                        theme: e.target.value as StudioSettings["theme"],
                      })
                    }
                  >
                    <option value="dark">Sumi Graphite (Dark)</option>
                    <option value="light">Daylight Paper (Light)</option>
                    <option value="system">System (Auto)</option>
                  </select>
                </SettingRow>

                <SettingRow label="Accent Color">
                  <div className="flex flex-wrap gap-1.5">
                    {ACCENTS.map((acc) => (
                      <button
                        key={acc}
                        type="button"
                        onClick={() => void onSavePatch({ accent: acc })}
                        className={`rl-btn capitalize ${
                          settings.accent === acc ? "rl-btn-primary" : ""
                        }`}
                      >
                        {acc}
                      </button>
                    ))}
                  </div>
                </SettingRow>

                <SettingRow label="Density">
                  <select
                    className="rl-btn"
                    value={settings.density}
                    onChange={(e) =>
                      void onSavePatch({
                        density: e.target.value as StudioSettings["density"],
                      })
                    }
                  >
                    <option value="comfortable">Comfortable</option>
                    <option value="compact">Compact</option>
                  </select>
                </SettingRow>

                <SettingRow
                  label={`UI Scale (${Math.round(settings.ui_scale * 100)}%)`}
                >
                  <input
                    type="range"
                    min={0.8}
                    max={1.5}
                    step={0.05}
                    value={settings.ui_scale}
                    onChange={(e) =>
                      void onSavePatch({ ui_scale: Number(e.target.value) })
                    }
                    className="w-44"
                  />
                </SettingRow>
              </>
            )}

            {activeTab === "language" && (
              <>
                <SettingRow label="UI Language (13 Locales)">
                  <select
                    className="rl-btn"
                    value={settings.ui_language}
                    onChange={(e) =>
                      void onSavePatch({ ui_language: e.target.value })
                    }
                  >
                    {SUPPORTED_LOCALES.map((loc) => (
                      <option key={loc.code} value={loc.code}>
                        {loc.label}
                      </option>
                    ))}
                  </select>
                </SettingRow>

                <SettingRow label="Default Report Language">
                  <select
                    className="rl-btn"
                    value={settings.report_language}
                    onChange={(e) =>
                      void onSavePatch({ report_language: e.target.value })
                    }
                  >
                    {SUPPORTED_LOCALES.map((loc) => (
                      <option key={loc.code} value={loc.code}>
                        {loc.label}
                      </option>
                    ))}
                  </select>
                </SettingRow>

                <SettingRow label="Measurement Units">
                  <select
                    className="rl-btn"
                    value={settings.unit_system}
                    onChange={(e) =>
                      void onSavePatch({
                        unit_system: e.target.value as "metric" | "imperial",
                      })
                    }
                  >
                    <option value="metric">Metric (m, km/h)</option>
                    <option value="imperial">Imperial (yd, mph)</option>
                  </select>
                </SettingRow>
              </>
            )}

            {activeTab === "hardware" && (
              <>
                {/* Plain-language Device Summary Card */}
                <div
                  className="rounded-xl border p-4"
                  style={{
                    backgroundColor: "var(--rl-bg-elevated)",
                    borderColor: "var(--rl-border-subtle)",
                  }}
                >
                  <div className="font-semibold">
                    Detected Hardware: Tier {hardwareTier}
                  </div>
                  <p
                    className="mt-1"
                    style={{ color: "var(--rl-text-secondary)" }}
                  >
                    {gpuName} ({vramMb} MB VRAM, {ramMb} MB RAM).{" "}
                    {hardwareTier === 0
                      ? "2015 PC Safe Mode is active (opaque solid UI + Child-HWND GL surface)."
                      : "Hardware acceleration and DirectComposition zero-copy viewport are ready."}
                  </p>
                </div>

                <SettingRow label="Dual-Screen Display">
                  <div className="flex items-center gap-2">
                    <select
                      className="rl-btn"
                      value={settings.dual_screen_monitor_index}
                      onChange={(e) =>
                        void onSavePatch({
                          dual_screen_monitor_index: Number(e.target.value),
                        })
                      }
                    >
                      {displays.length === 0 ? (
                        <option value={0}>Primary Display</option>
                      ) : (
                        displays.map((d) => (
                          <option key={d.index} value={d.index}>
                            {d.name}
                          </option>
                        ))
                      )}
                    </select>
                    <button
                      type="button"
                      className="rl-btn"
                      onClick={() =>
                        void rpcBridge.invoke("settings.testPresenterWindow")
                      }
                    >
                      Test Window
                    </button>
                  </div>
                </SettingRow>

                {/* Collapsible Advanced Hardware Section (collapsed by default) */}
                <div
                  className="rounded-xl border"
                  style={{ borderColor: "var(--rl-border-subtle)" }}
                >
                  <button
                    type="button"
                    onClick={() => setHwAdvancedOpen((o) => !o)}
                    className="flex w-full cursor-pointer items-center justify-between px-4 py-2.5 font-semibold"
                  >
                    <span>Advanced Hardware Overrides</span>
                    <span>{hwAdvancedOpen ? "Hide" : "Show"}</span>
                  </button>
                  {hwAdvancedOpen && (
                    <div
                      className="space-y-3 border-t p-4"
                      style={{ borderColor: "var(--rl-border-subtle)" }}
                    >
                      <SettingRow label="Decode Backend">
                        <select
                          className="rl-btn"
                          value={settings.decode_backend}
                          onChange={(e) =>
                            void onSavePatch({ decode_backend: e.target.value })
                          }
                        >
                          <option value="auto">Auto</option>
                          <option value="d3d11va">D3D11VA</option>
                          <option value="dxva2">DXVA2</option>
                          <option value="sw">Software CPU</option>
                        </select>
                      </SettingRow>
                      <SettingRow label="Encode Backend">
                        <select
                          className="rl-btn"
                          value={settings.encode_backend}
                          onChange={(e) =>
                            void onSavePatch({ encode_backend: e.target.value })
                          }
                        >
                          <option value="auto">Auto</option>
                          <option value="nvenc">NVENC</option>
                          <option value="amf">AMD AMF</option>
                          <option value="qsv">Intel QSV</option>
                          <option value="libx264">Software CPU</option>
                        </select>
                      </SettingRow>
                      <SettingRow
                        label={`Frame Ring Buffer (${settings.ring_buffer_frames} frames)`}
                      >
                        <input
                          type="range"
                          min={16}
                          max={24}
                          value={settings.ring_buffer_frames}
                          onChange={(e) =>
                            void onSavePatch({
                              ring_buffer_frames: Number(e.target.value),
                            })
                          }
                        />
                      </SettingRow>
                    </div>
                  )}
                </div>
              </>
            )}

            {activeTab === "tracking" && (
              <>
                <SettingRow label="Default Tracker">
                  <select
                    className="rl-btn"
                    value={settings.default_tracker_algo}
                    onChange={(e) =>
                      void onSavePatch({ default_tracker_algo: e.target.value })
                    }
                  >
                    <option value="classical_kcf">Classical OpenCV KCF (0 VRAM)</option>
                    <option value="classical_csrt">Classical OpenCV CSRT (0 VRAM)</option>
                    <option value="directml_onnx">Optional ONNX DirectML</option>
                  </select>
                </SettingRow>

                <SettingRow label="Default Pitch Blueprint">
                  <select
                    className="rl-btn"
                    value={settings.default_pitch_blueprint}
                    onChange={(e) =>
                      void onSavePatch({
                        default_pitch_blueprint: e.target.value,
                      })
                    }
                  >
                    <option value="fifa_105x68">FIFA Standard (105m x 68m)</option>
                    <option value="futsal_40x20">Futsal (40m x 20m)</option>
                  </select>
                </SettingRow>

                <SettingRow label="Enable Turf Keying by Default">
                  <input
                    type="checkbox"
                    checked={settings.default_turf_keying}
                    onChange={(e) =>
                      void onSavePatch({
                        default_turf_keying: e.target.checked,
                      })
                    }
                  />
                </SettingRow>
              </>
            )}

            {activeTab === "shortcuts" && (
              <div className="space-y-2">
                {Object.entries(settings.bindings).map(([action, key]) => (
                  <SettingRow key={action} label={action.replaceAll("_", " ")}>
                    <kbd
                      className="rounded px-2.5 py-1 font-mono text-xs"
                      style={{ backgroundColor: "var(--rl-bg-elevated)" }}
                    >
                      {key}
                    </kbd>
                  </SettingRow>
                ))}
              </div>
            )}

            {activeTab === "storage" && (
              <>
                <SettingRow label="Auto-Proxy Policy">
                  <select
                    className="rl-btn"
                    value={settings.auto_proxy_policy}
                    onChange={(e) =>
                      void onSavePatch({ auto_proxy_policy: e.target.value })
                    }
                  >
                    <option value="gt_1080p_or_hevc">
                      Automatic (&gt;1080p or HEVC)
                    </option>
                    <option value="always">Always Generate 720p Proxy</option>
                    <option value="never">Disabled</option>
                  </select>
                </SettingRow>

                <SettingRow label={`Cache Limit (${settings.max_cache_gb} GB)`}>
                  <input
                    type="range"
                    min={2}
                    max={50}
                    step={1}
                    value={settings.max_cache_gb}
                    onChange={(e) =>
                      void onSavePatch({ max_cache_gb: Number(e.target.value) })
                    }
                  />
                </SettingRow>

                <SettingRow label="Proxy & Thumbnail Cache">
                  <button
                    type="button"
                    className="rl-btn"
                    onClick={() => void handleClearCache()}
                  >
                    Clear Cache Now
                  </button>
                </SettingRow>
              </>
            )}

            {activeTab === "diagnostics" && (
              <>
                <div className="grid grid-cols-1 gap-2.5 sm:grid-cols-2">
                  <KpiCard
                    label="Live Viewport"
                    value={
                      diag
                        ? `${diag.fps.toFixed(1)} FPS (${diag.frameTimeMs.toFixed(1)} ms)`
                        : "Loading..."
                    }
                  />
                  <KpiCard
                    label="GPU / VRAM"
                    value={diag ? `${diag.gpuName} (${diag.vramMb} MB)` : gpuName}
                  />
                  <KpiCard
                    label="Process RSS / RAM"
                    value={
                      diag
                        ? `${diag.processRssMb.toFixed(1)} MB / ${diag.totalRamMb} MB`
                        : `${ramMb} MB`
                    }
                  />
                  <KpiCard
                    label="Decode / Encode"
                    value={
                      diag
                        ? `${diag.decodeBackend} / ${diag.encodeBackend}`
                        : "auto"
                    }
                  />
                  <KpiCard
                    label="Storage Mode"
                    value={diag ? diag.storageMode : "Portable"}
                  />
                  <KpiCard
                    label="WebView2 Runtime"
                    value={webview2Version || "Evergreen"}
                  />
                </div>

                <div className="flex flex-wrap gap-2 pt-1">
                  <button
                    type="button"
                    className="rl-btn rl-btn-primary"
                    onClick={() => void handleQuickTest()}
                  >
                    Run Quick System Test
                  </button>
                  <button
                    type="button"
                    className="rl-btn"
                    onClick={() => void handleCopyDiag()}
                  >
                    Copy System Info
                  </button>
                  <button
                    type="button"
                    className="rl-btn"
                    onClick={() => void rpcBridge.invoke("system.openLogsFolder")}
                  >
                    Open Logs Folder
                  </button>
                  <button
                    type="button"
                    className="rl-btn"
                    onClick={() => void rpcBridge.invoke("system.openDataFolder")}
                  >
                    Open Data Folder
                  </button>
                </div>

                {quickTest && (
                  <div
                    className="space-y-1.5 rounded-xl border p-3"
                    style={{
                      backgroundColor: "var(--rl-bg-elevated)",
                      borderColor: "var(--rl-border-subtle)",
                    }}
                  >
                    {quickTest.checks.map((c) => (
                      <div
                        key={c.name}
                        className="flex items-center justify-between gap-2"
                      >
                        <span className="font-semibold">{c.name}</span>
                        <span
                          className="font-mono text-[11px]"
                          style={{
                            color:
                              c.status === "PASS"
                                ? "var(--rl-status-ok)"
                                : "var(--rl-status-warn)",
                          }}
                        >
                          [{c.status}] {c.detail}
                        </span>
                      </div>
                    ))}
                  </div>
                )}
              </>
            )}
          </div>
        </section>
      </div>
    </div>
  );
}

function SettingRow({
  label,
  children,
}: {
  label: string;
  children: React.ReactNode;
}) {
  return (
    <div className="flex flex-wrap items-center justify-between gap-3">
      <span className="font-medium capitalize">{label}</span>
      <div>{children}</div>
    </div>
  );
}

function KpiCard({ label, value }: { label: string; value: string }) {
  return (
    <div
      className="rounded-xl border p-3"
      style={{
        backgroundColor: "var(--rl-bg-elevated)",
        borderColor: "var(--rl-border-subtle)",
      }}
    >
      <div
        className="text-[10px] font-semibold uppercase tracking-wider"
        style={{ color: "var(--rl-text-muted)" }}
      >
        {label}
      </div>
      <div className="rl-kpi-val mt-1 truncate font-mono text-xs font-semibold">
        {value}
      </div>
    </div>
  );
}
