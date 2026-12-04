import {
  definePlugin,
  ServerAPI,
  staticClasses,
  PanelSection,
  PanelSectionRow,
  ButtonItem
} from "decky-frontend-lib";
import React, { VFC, useState, useEffect } from "react";
import { FaGamepad, FaSync } from "react-icons/fa";

interface ScriptInfo {
  fileName: string;
  enabled: boolean;
}

const Content: VFC<{ serverApi: ServerAPI }> = ({ serverApi }) => {
  const [scripts, setScripts] = useState<ScriptInfo[]>([]);
  const [statusMsg, setStatusMsg] = useState<string>("Core: Active");

  // Manager base URL and the optional [webui] token are configurable through
  // localStorage so a non-default port or a token-protected dashboard works
  // without rebuilding the plugin (the web dashboard uses the same contract).
  const baseUrl = (localStorage.getItem("omnisteam_manager_url") || "http://127.0.0.1:8080").replace(/\/$/, "");
  const apiHeaders = (): Record<string, string> => {
    const headers: Record<string, string> = { "Content-Type": "application/json" };
    const token = localStorage.getItem("omnisteam_webui_token");
    if (token) headers["X-Omni-Token"] = token;
    return headers;
  };

  const fetchScripts = async () => {
    try {
      const res = await fetch(`${baseUrl}/api/scripts`, { headers: apiHeaders() });
      if (res.ok) {
        const data = await res.json();
        setScripts(data);
        setStatusMsg("Core: Active");
      } else {
        setStatusMsg(res.status === 401 ? "Manager: token required" : `Manager: HTTP ${res.status}`);
      }
    } catch (e) {
      setStatusMsg("Manager offline");
    }
  };

  useEffect(() => {
    fetchScripts();
  }, []);

  return (
    <PanelSection title="🎮 OmniSteam Controller">
      <PanelSectionRow>
        <div style={{ color: "#38bdf8", fontWeight: "bold" }}>{statusMsg}</div>
      </PanelSectionRow>

      <PanelSection title="📜 Installed Game Unlocks">
        {scripts.map((s) => (
          <PanelSectionRow key={s.fileName}>
            <div style={{ display: "flex", justifyContent: "space-between", alignItems: "center", width: "100%" }}>
              <span>{s.fileName}</span>
              <span style={{ color: s.enabled ? "#4ade80" : "#94a3b8" }}>
                {s.enabled ? "Active" : "Disabled"}
              </span>
            </div>
          </PanelSectionRow>
        ))}
      </PanelSection>

      <PanelSectionRow>
        <ButtonItem layout="below" icon={<FaSync />} label="Refresh Status" onClick={() => void fetchScripts()} />
      </PanelSectionRow>
    </PanelSection>
  );
};

export default definePlugin((serverApi: ServerAPI) => {
  return {
    title: <div className={staticClasses.Title}>OmniSteam</div>,
    content: <Content serverApi={serverApi} />,
    icon: <FaGamepad />,
    onDismount() {}
  };
});
