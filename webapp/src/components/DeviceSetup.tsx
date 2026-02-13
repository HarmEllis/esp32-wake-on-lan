import { useState } from "preact/hooks";
import { RoutableProps } from "preact-router";
import { PageHeader } from "./PageHeader";
import { nav } from "../utils/nav";
import { getEndpoint, setEndpoint, setPsk } from "../utils/storage";
import { getHealth, login } from "../utils/api";

export function DeviceSetup(_props: RoutableProps) {
  const [url, setUrl] = useState(getEndpoint() || "http://");
  const [psk, setPskValue] = useState("");
  const [status, setStatus] = useState("");
  const [error, setError] = useState("");
  const [connected, setConnected] = useState(false);
  const [step, setStep] = useState<"endpoint" | "auth">("endpoint");

  const handleTest = async () => {
    setError("");
    setStatus("Testing connection...");
    try {
      const endpoint = url.replace(/\/+$/, "");
      setEndpoint(endpoint);
      const health = await getHealth();
      setStatus(`Connected! IP: ${health.ip}, RSSI: ${health.rssi} dBm`);
      setConnected(true);

      if (health.psk_configured) {
        setStep("auth");
      } else {
        // No PSK set — go to dashboard, user can set PSK in settings
        nav("/");
      }
    } catch {
      setError("Cannot reach device. Check the IP/hostname and ensure you're on the same network.");
      setConnected(false);
    }
  };

  const handleLogin = async () => {
    setError("");
    setStatus("Authenticating...");
    try {
      setPsk(psk);
      await login(psk);
      setStatus("Authenticated!");
      nav("/");
    } catch {
      setError("Authentication failed. Check your PSK.");
    }
  };

  const handleSetInitialPsk = async () => {
    if (psk.length < 8) {
      setError("PSK must be at least 8 characters");
      return;
    }
    setError("");
    setPsk(psk);
    // Login first (no PSK on device allows any login)
    try {
      await login(psk);
    } catch {
      // Ignore — no PSK set on device means any login works
    }
    // Now set the PSK on the device
    try {
      const { updatePsk } = await import("../utils/api");
      await updatePsk(psk);
      setStatus("PSK set! Redirecting...");
      // Re-login with new PSK
      await login(psk);
      nav("/");
    } catch (e) {
      setError(e instanceof Error ? e.message : "Failed to set PSK");
    }
  };

  return (
    <div style={{ padding: "2rem", maxWidth: "600px", margin: "0 auto" }}>
      <PageHeader title="Device Setup" />

      {step === "endpoint" && (
        <div style={{ padding: "1rem", background: "#1e293b", borderRadius: "8px", marginBottom: "1rem" }}>
          <h3 style={{ marginTop: 0, fontSize: "1rem" }}>Device Address</h3>
          <p style={{ color: "#94a3b8", fontSize: "0.85rem" }}>
            Enter your ESP32's IP address or hostname. Find it via your router, or use mDNS (e.g. http://esp32-wol.local).
          </p>
          <input
            type="text"
            placeholder="http://192.168.1.100"
            value={url}
            onInput={(e) => setUrl((e.target as HTMLInputElement).value)}
            style={{ width: "100%", padding: "0.5rem", background: "#0f172a", color: "#e2e8f0", border: "1px solid #334155", borderRadius: "6px", fontSize: "0.9rem", boxSizing: "border-box", marginBottom: "0.75rem" }}
          />
          <button
            onClick={handleTest}
            style={{ padding: "0.5rem 1rem", background: "#3b82f6", color: "white", border: "none", borderRadius: "6px", cursor: "pointer", width: "100%" }}
          >
            Test Connection
          </button>
        </div>
      )}

      {step === "auth" && (
        <div style={{ padding: "1rem", background: "#1e293b", borderRadius: "8px", marginBottom: "1rem" }}>
          <h3 style={{ marginTop: 0, fontSize: "1rem" }}>Authentication</h3>
          <p style={{ color: "#94a3b8", fontSize: "0.85rem" }}>
            Enter the Pre-Shared Key (PSK) for this device.
          </p>
          <input
            type="password"
            placeholder="Pre-Shared Key"
            value={psk}
            onInput={(e) => setPskValue((e.target as HTMLInputElement).value)}
            style={{ width: "100%", padding: "0.5rem", background: "#0f172a", color: "#e2e8f0", border: "1px solid #334155", borderRadius: "6px", fontSize: "0.9rem", boxSizing: "border-box", marginBottom: "0.75rem" }}
          />
          <button
            onClick={handleLogin}
            style={{ padding: "0.5rem 1rem", background: "#3b82f6", color: "white", border: "none", borderRadius: "6px", cursor: "pointer", width: "100%" }}
          >
            Login
          </button>
        </div>
      )}

      {connected && !status.includes("psk_configured") && step === "endpoint" && (
        <div style={{ padding: "1rem", background: "#1e293b", borderRadius: "8px", marginBottom: "1rem" }}>
          <h3 style={{ marginTop: 0, fontSize: "1rem" }}>Set Initial PSK</h3>
          <p style={{ color: "#94a3b8", fontSize: "0.85rem" }}>
            No PSK is configured on the device yet. Set one now to secure it.
          </p>
          <input
            type="password"
            placeholder="Choose a PSK (min 8 characters)"
            value={psk}
            onInput={(e) => setPskValue((e.target as HTMLInputElement).value)}
            style={{ width: "100%", padding: "0.5rem", background: "#0f172a", color: "#e2e8f0", border: "1px solid #334155", borderRadius: "6px", fontSize: "0.9rem", boxSizing: "border-box", marginBottom: "0.75rem" }}
          />
          <button
            onClick={handleSetInitialPsk}
            style={{ padding: "0.5rem 1rem", background: "#22c55e", color: "white", border: "none", borderRadius: "6px", cursor: "pointer", width: "100%" }}
          >
            Set PSK & Continue
          </button>
        </div>
      )}

      {status && <p style={{ color: "#94a3b8", fontSize: "0.85rem" }}>{status}</p>}
      {error && <p style={{ color: "#ef4444", fontSize: "0.85rem" }}>{error}</p>}

      <div style={{ marginTop: "2rem", textAlign: "center" }}>
        <button onClick={() => nav("/provision")} style={{ background: "none", border: "none", color: "#3b82f6", cursor: "pointer", fontSize: "0.85rem" }}>
          Need to provision WiFi first?
        </button>
      </div>
    </div>
  );
}
