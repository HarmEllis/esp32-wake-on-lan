import { useState, useEffect, useRef } from "preact/hooks";
import { RoutableProps } from "preact-router";
import { PageHeader } from "./PageHeader";
import { nav } from "../utils/nav";
import { getEndpoint, getToken } from "../utils/storage";
import { getHealth, getTargets, wakeTarget, wakeAll } from "../utils/api";
import type { WolTarget, DeviceHealth } from "../types/api";

export function Dashboard(_props: RoutableProps) {
  const [targets, setTargets] = useState<WolTarget[]>([]);
  const [health, setHealth] = useState<DeviceHealth | null>(null);
  const [waking, setWaking] = useState<number | "all" | null>(null);
  const [error, setError] = useState("");
  const [lastWake, setLastWake] = useState("");
  const pollRef = useRef<ReturnType<typeof setInterval>>();

  const endpoint = getEndpoint();
  const token = getToken();

  useEffect(() => {
    if (!endpoint) return;

    const poll = async () => {
      try {
        const h = await getHealth();
        setHealth(h);
        setError("");
      } catch {
        setHealth(null);
        setError("Cannot reach device");
      }
    };

    const loadTargets = async () => {
      try {
        const { targets: t } = await getTargets();
        setTargets(t);
      } catch {
        // Will be handled by health check error
      }
    };

    poll();
    loadTargets();
    pollRef.current = setInterval(poll, 10000);
    return () => clearInterval(pollRef.current);
  }, [endpoint, token]);

  const handleWake = async (id: number) => {
    setWaking(id);
    try {
      const resp = await wakeTarget(id);
      setLastWake(`Sent WoL to ${resp.target}`);
    } catch (e) {
      setError(e instanceof Error ? e.message : "Wake failed");
    } finally {
      setWaking(null);
    }
  };

  const handleWakeAll = async () => {
    setWaking("all");
    try {
      const resp = await wakeAll();
      setLastWake(`Sent WoL to ${resp.count} targets`);
    } catch (e) {
      setError(e instanceof Error ? e.message : "Wake all failed");
    } finally {
      setWaking(null);
    }
  };

  /* No device configured yet — show getting-started screen */
  if (!endpoint) {
    return (
      <div style={{ padding: "2rem", maxWidth: "600px", margin: "0 auto" }}>
        <h2 style={{ margin: "0 0 0.5rem" }}>ESP32 Wake-on-LAN</h2>
        <p style={{ color: "#94a3b8", marginBottom: "2rem" }}>
          Wake machines on your network from any browser.
        </p>

        <div style={{ display: "flex", flexDirection: "column", gap: "0.75rem" }}>
          <button
            onClick={() => nav("/flash")}
            style={{ ...cardBtnStyle, background: "#1e293b" }}
          >
            <span style={{ fontSize: "1.1rem", fontWeight: "bold" }}>1. Flash Firmware</span>
            <span style={{ color: "#94a3b8", fontSize: "0.85rem" }}>
              Flash the WoL firmware to your ESP32 via USB
            </span>
          </button>

          <button
            onClick={() => nav("/provision")}
            style={{ ...cardBtnStyle, background: "#1e293b" }}
          >
            <span style={{ fontSize: "1.1rem", fontWeight: "bold" }}>2. Set up WiFi</span>
            <span style={{ color: "#94a3b8", fontSize: "0.85rem" }}>
              Configure WiFi on the ESP32 via Improv Serial
            </span>
          </button>

          <button
            onClick={() => nav("/setup")}
            style={{ ...cardBtnStyle, background: "#1e293b" }}
          >
            <span style={{ fontSize: "1.1rem", fontWeight: "bold" }}>3. Connect to Device</span>
            <span style={{ color: "#94a3b8", fontSize: "0.85rem" }}>
              Enter the device IP and authenticate
            </span>
          </button>
        </div>
      </div>
    );
  }

  return (
    <div style={{ padding: "2rem", maxWidth: "600px", margin: "0 auto" }}>
      <div style={{ display: "flex", justifyContent: "space-between", alignItems: "center", marginBottom: "1.5rem" }}>
        <h2 style={{ margin: 0 }}>Wake-on-LAN</h2>
        <div style={{ display: "flex", gap: "0.5rem" }}>
          <button onClick={() => nav("/targets")} style={navBtnStyle}>Targets</button>
          <button onClick={() => nav("/settings")} style={navBtnStyle}>Settings</button>
          <button onClick={() => nav("/flash")} style={navBtnStyle}>Flash</button>
        </div>
      </div>

      {/* Connection status */}
      <div style={{ padding: "0.75rem 1rem", background: "#1e293b", borderRadius: "8px", marginBottom: "1rem", display: "flex", justifyContent: "space-between", alignItems: "center" }}>
        <div>
          <span style={{ color: health ? "#22c55e" : "#ef4444", marginRight: "0.5rem" }}>
            {health ? "\u25CF" : "\u25CB"}
          </span>
          <span style={{ color: "#94a3b8", fontSize: "0.85rem" }}>
            {health ? `${health.ip} | RSSI: ${health.rssi} dBm` : error || "Disconnected"}
          </span>
        </div>
        {health && (
          <span style={{ color: "#64748b", fontSize: "0.75rem" }}>
            Heap: {Math.round(health.free_heap / 1024)}KB
          </span>
        )}
      </div>

      {/* Targets */}
      {targets.length === 0 ? (
        <div style={{ textAlign: "center", padding: "3rem 1rem", color: "#64748b" }}>
          <p>No targets configured yet.</p>
          <button onClick={() => nav("/targets")} style={{ ...btnStyle, background: "#3b82f6" }}>
            Add Targets
          </button>
        </div>
      ) : (
        <div>
          {targets.map((t) => (
            <div key={t.id} style={{ display: "flex", justifyContent: "space-between", alignItems: "center", padding: "0.75rem 1rem", background: "#1e293b", borderRadius: "8px", marginBottom: "0.5rem" }}>
              <div>
                <div style={{ fontWeight: "bold" }}>{t.name}</div>
                <div style={{ color: "#64748b", fontSize: "0.8rem", fontFamily: "monospace" }}>{t.mac}</div>
              </div>
              <button
                onClick={() => handleWake(t.id)}
                disabled={waking !== null}
                style={{ ...btnStyle, background: waking === t.id ? "#374151" : "#f97316", minWidth: "70px" }}
              >
                {waking === t.id ? "..." : "Wake"}
              </button>
            </div>
          ))}

          {targets.length > 1 && (
            <button
              onClick={handleWakeAll}
              disabled={waking !== null}
              style={{ ...btnStyle, background: waking === "all" ? "#374151" : "#8b5cf6", width: "100%", marginTop: "0.5rem" }}
            >
              {waking === "all" ? "Sending..." : "Wake All"}
            </button>
          )}
        </div>
      )}

      {lastWake && (
        <p style={{ color: "#22c55e", fontSize: "0.85rem", marginTop: "1rem" }}>{lastWake}</p>
      )}
      {error && (
        <p style={{ color: "#ef4444", fontSize: "0.85rem", marginTop: "0.5rem" }}>{error}</p>
      )}
    </div>
  );
}

const btnStyle: Record<string, string> = {
  padding: "0.5rem 1rem",
  color: "white",
  border: "none",
  borderRadius: "6px",
  cursor: "pointer",
  fontSize: "0.9rem",
};

const navBtnStyle: Record<string, string> = {
  padding: "0.3rem 0.6rem",
  background: "#374151",
  color: "#94a3b8",
  border: "1px solid #4b5563",
  borderRadius: "6px",
  cursor: "pointer",
  fontSize: "0.75rem",
};

const cardBtnStyle: Record<string, string> = {
  display: "flex",
  flexDirection: "column",
  gap: "0.25rem",
  padding: "1rem 1.25rem",
  color: "#e2e8f0",
  border: "1px solid #334155",
  borderRadius: "8px",
  cursor: "pointer",
  textAlign: "left",
  width: "100%",
};
