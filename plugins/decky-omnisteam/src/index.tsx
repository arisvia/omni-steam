import {
  definePlugin,
  ServerAPI,
  staticClasses,
  PanelSection,
  PanelSectionRow,
  ButtonItem,
  TextField
} from "decky-frontend-lib";
import React, { VFC, useState, useEffect } from "react";
import { FaGamepad, FaSync, FaUnlock, FaCloudUploadAlt, FaSave } from "react-icons/fa";

interface ScriptInfo {
  fileName: string;
  enabled: boolean;
}

interface ScriptsResult {
  success: boolean;
  scripts?: ScriptInfo[];
  status?: number;
  error?: string;
}

interface StatusResult {
  success: boolean;
  status?: number;
  body?: unknown;
  error?: string;
}

interface ActionResult {
  success: boolean;
  status?: number;
  body?: { success?: boolean; message?: string } | string;
  error?: string;
}

interface SettingsResult {
  success: boolean;
  url?: string;
  token?: string;
  error?: string;
}

// Two layers of success: ServerResponse.success means the backend method ran;
// result.success means the manager operation itself succeeded.
const unwrap = <T extends { success: boolean; error?: string }>(
  res: { success: boolean; result: T | string }
): T => {
  if (!res.success) {
    return { success: false, error: String(res.result) } as T;
  }
  return res.result as T;
};

const resultMessage = (r: ActionResult, okFallback: string): string => {
  if (r.body && typeof r.body === "object" && typeof r.body.message === "string") {
    return r.body.message;
  }
  if (r.status === 401) return "Manager: token required";
  if (r.error) return r.error;
  if (r.status) return `Manager: HTTP ${r.status}`;
  return okFallback;
};

const Content: VFC<{ serverApi: ServerAPI }> = ({ serverApi }) => {
  const [scripts, setScripts] = useState<ScriptInfo[]>([]);
  const [statusMsg, setStatusMsg] = useState<string>("Core: Active");
  const [appIdInput, setAppIdInput] = useState<string>("");
  const [managerUrl, setManagerUrl] = useState<string>("http://127.0.0.1:8080");
  const [token, setToken] = useState<string>("");

  const toast = (title: string, body: string, critical = false) => {
    serverApi.toaster.toast({ title, body, critical });
  };

  const refresh = async () => {
    const scriptsRes = unwrap<ScriptsResult>(
      await serverApi.callPluginMethod<{}, ScriptsResult>("get_scripts", {})
    );
    if (scriptsRes.success && scriptsRes.scripts) {
      setScripts(scriptsRes.scripts);
    } else {
      setScripts([]);
    }

    const statusRes = unwrap<StatusResult>(
      await serverApi.callPluginMethod<{}, StatusResult>("get_status", {})
    );
    if (statusRes.success) {
      setStatusMsg("Core: Active");
    } else if (statusRes.status === 401 || scriptsRes.status === 401) {
      setStatusMsg("Manager: token required");
    } else if (statusRes.status || scriptsRes.status) {
      setStatusMsg(`Manager: HTTP ${statusRes.status || scriptsRes.status}`);
    } else {
      setStatusMsg("Manager offline");
    }
  };

  useEffect(() => {
    void (async () => {
      const settings = unwrap<SettingsResult>(
        await serverApi.callPluginMethod<{}, SettingsResult>("get_settings", {})
      );
      if (settings.success) {
        if (settings.url) setManagerUrl(settings.url);
        if (typeof settings.token === "string") setToken(settings.token);
      }
      await refresh();
    })();
  }, []);

  const parsedAppId = (): number => {
    const n = Number(appIdInput.trim());
    return Number.isInteger(n) && n > 0 ? n : 0;
  };

  const runAction = async (method: "unlock_app" | "backup_app", okTitle: string) => {
    const appId = parsedAppId();
    if (!appId) {
      toast("OmniSteam", "Enter a valid numeric AppID first", true);
      return;
    }
    const res = unwrap<ActionResult>(
      await serverApi.callPluginMethod<{ app_id: number }, ActionResult>(method, { app_id: appId })
    );
    // Backend transport success + manager business success both required.
    const businessOk =
      res.success && (typeof res.body !== "object" || res.body?.success !== false);
    if (businessOk) {
      toast(okTitle, resultMessage(res, `App ${appId}: OK`));
    } else {
      toast("OmniSteam", resultMessage(res, `App ${appId}: failed`), true);
    }
    await refresh();
  };

  const saveSettings = async () => {
    const res = unwrap<SettingsResult>(
      await serverApi.callPluginMethod<{ url: string; token: string }, SettingsResult>(
        "set_settings",
        { url: managerUrl, token }
      )
    );
    if (res.success) {
      toast("OmniSteam", "Settings saved");
      await refresh();
    } else {
      toast("OmniSteam", res.error || "Failed to save settings", true);
    }
  };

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
        <ButtonItem layout="below" icon={<FaSync />} label="Refresh Status" onClick={() => void refresh()} />
      </PanelSectionRow>

      <PanelSection title="🔓 Game Actions">
        <PanelSectionRow>
          <TextField
            label="Steam AppID"
            value={appIdInput}
            mustBeNumeric={true}
            onChange={(e) => setAppIdInput(e?.target.value ?? "")}
          />
        </PanelSectionRow>
        <PanelSectionRow>
          <ButtonItem layout="below" icon={<FaUnlock />} label="Unlock" onClick={() => void runAction("unlock_app", "Unlock requested")} />
        </PanelSectionRow>
        <PanelSectionRow>
          <ButtonItem layout="below" icon={<FaCloudUploadAlt />} label="Backup Saves" onClick={() => void runAction("backup_app", "Backup requested")} />
        </PanelSectionRow>
      </PanelSection>

      <PanelSection title="⚙️ Manager Settings">
        <PanelSectionRow>
          <TextField
            label="Manager URL"
            value={managerUrl}
            onChange={(e) => setManagerUrl(e?.target.value ?? "")}
          />
        </PanelSectionRow>
        <PanelSectionRow>
          <TextField
            label="Token"
            value={token}
            bIsPassword={true}
            onChange={(e) => setToken(e?.target.value ?? "")}
          />
        </PanelSectionRow>
        <PanelSectionRow>
          <ButtonItem layout="below" icon={<FaSave />} label="Save" onClick={() => void saveSettings()} />
        </PanelSectionRow>
      </PanelSection>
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