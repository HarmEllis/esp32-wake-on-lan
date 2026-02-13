import { useState } from "preact/hooks";
import { RoutableProps } from "preact-router";
import { PageHeader } from "./PageHeader";
import { nav } from "../utils/nav";
import { setEndpoint } from "../utils/storage";

export function WifiProvisioning(_props: RoutableProps) {
  const [status, setStatus] = useState("");
  const [error, setError] = useState("");
  const [deviceUrl, setDeviceUrl] = useState("");
  const [provisioning, setProvisioning] = useState(false);
  const [ssid, setSsid] = useState("");
  const [password, setPassword] = useState("");
  const [step, setStep] = useState<"connect" | "provision" | "done">("connect");
  const [port, setPort] = useState<SerialPort | null>(null);
  const [reader, setReader] = useState<ReadableStreamDefaultReader<Uint8Array> | null>(null);
  const [writer, setWriter] = useState<WritableStreamDefaultWriter<Uint8Array> | null>(null);

  const handleConnect = async () => {
    if (!("serial" in navigator)) {
      setError("Web Serial API not supported. Use Chrome, Edge, or Opera.");
      return;
    }

    try {
      setError("");
      setStatus("Select the serial port for your ESP32...");
      const serialPort = await navigator.serial.requestPort();
      await serialPort.open({ baudRate: 115200 });
      setPort(serialPort);

      const r = serialPort.readable?.getReader();
      const w = serialPort.writable?.getWriter();
      if (!r || !w) throw new Error("Cannot access serial streams");
      setReader(r);
      setWriter(w);

      setStatus("Connected! Enter WiFi credentials.");
      setStep("provision");
    } catch (e) {
      setError(e instanceof Error ? e.message : "Connection failed");
    }
  };

  const buildImprovPacket = (type: number, data: Uint8Array): Uint8Array => {
    const header = new TextEncoder().encode("IMPROV");
    const version = 1;
    const pkt = new Uint8Array(header.length + 3 + data.length + 1);
    pkt.set(header, 0);
    pkt[6] = version;
    pkt[7] = type;
    pkt[8] = data.length;
    pkt.set(data, 9);
    // Checksum: sum bytes from version onward
    let checksum = 0;
    for (let i = 6; i < 9 + data.length; i++) checksum += pkt[i];
    pkt[9 + data.length] = checksum & 0xff;
    return pkt;
  };

  const handleProvision = async () => {
    if (!writer || !reader) { setError("Not connected"); return; }
    if (!ssid) { setError("SSID is required"); return; }

    setError("");
    setProvisioning(true);
    setStatus("Sending WiFi credentials...");

    try {
      // Build RPC command: WiFi settings (0x01)
      const ssidBytes = new TextEncoder().encode(ssid);
      const passBytes = new TextEncoder().encode(password);
      // Layout: [cmd, cmd_len, ssid_len, ...ssid, pass_len, ...pass]
      const rpcData = new Uint8Array(4 + ssidBytes.length + passBytes.length);
      rpcData[0] = 0x01; // command: wifi settings
      rpcData[1] = ssidBytes.length + 1 + passBytes.length; // data length
      rpcData[2] = ssidBytes.length;
      rpcData.set(ssidBytes, 3);
      rpcData[3 + ssidBytes.length] = passBytes.length;
      rpcData.set(passBytes, 4 + ssidBytes.length);

      const packet = buildImprovPacket(0x03, rpcData); // TYPE_RPC_COMMAND
      await writer.write(packet);

      // Read response (with timeout)
      setStatus("Waiting for device to connect to WiFi...");

      const timeout = setTimeout(() => {
        setError("Timeout waiting for provisioning response");
        setProvisioning(false);
      }, 30000);

      // Simple read loop looking for response
      const buf: number[] = [];
      let done = false;
      while (!done) {
        const { value, done: streamDone } = await reader.read();
        if (streamDone) break;
        if (value) {
          for (const byte of value) buf.push(byte);
          // Look for IMPROV header in buffer
          const str = String.fromCharCode(...buf);
          const idx = str.lastIndexOf("IMPROV");
          if (idx >= 0 && buf.length >= idx + 10) {
            const type = buf[idx + 7];
            const len = buf[idx + 8];
            if (buf.length >= idx + 9 + len) {
              if (type === 0x01) { // STATE
                const state = buf[idx + 9];
                if (state === 0x04) { // PROVISIONED
                  setStatus("Provisioned!");
                  done = true;
                }
              } else if (type === 0x04) { // RPC_RESULT
                // Extract URL from response
                const data = buf.slice(idx + 9, idx + 9 + len);
                if (data.length > 3) {
                  const urlLen = data[3];
                  if (urlLen > 0 && data.length >= 4 + urlLen) {
                    const url = String.fromCharCode(...data.slice(4, 4 + urlLen));
                    setDeviceUrl(url);
                    setEndpoint(url);
                  }
                }
                done = true;
              } else if (type === 0x02) { // ERROR
                const errCode = buf[idx + 9];
                if (errCode === 0x03) {
                  setError("Device could not connect to WiFi. Check SSID and password.");
                  done = true;
                }
              }
            }
          }
        }
      }

      clearTimeout(timeout);
      if (!error) {
        setStep("done");
        setStatus("WiFi provisioned successfully!");
      }
    } catch (e) {
      setError(e instanceof Error ? e.message : "Provisioning failed");
    } finally {
      setProvisioning(false);
    }
  };

  const handleDone = () => {
    if (deviceUrl) {
      setEndpoint(deviceUrl);
      nav("/setup");
    } else {
      nav("/setup");
    }
  };

  const handleDisconnect = async () => {
    try {
      reader?.releaseLock();
      writer?.releaseLock();
      await port?.close();
    } catch { /* ignore */ }
    setPort(null);
    setReader(null);
    setWriter(null);
    setStep("connect");
    setStatus("");
  };

  return (
    <div style={{ padding: "2rem", maxWidth: "600px", margin: "0 auto" }}>
      <PageHeader title="WiFi Provisioning" backTo="/flash" />

      <p style={{ color: "#94a3b8", marginBottom: "1.5rem", fontSize: "0.85rem" }}>
        Connect to your ESP32 via USB to configure its WiFi connection using the Improv protocol.
      </p>

      {step === "connect" && (
        <div style={{ padding: "1rem", background: "#1e293b", borderRadius: "8px" }}>
          <h3 style={{ marginTop: 0, fontSize: "1rem" }}>1. Connect via USB</h3>
          <p style={{ color: "#94a3b8", fontSize: "0.85rem" }}>
            Make sure your ESP32 is connected and has the WoL firmware flashed.
          </p>
          <button
            onClick={handleConnect}
            style={{ padding: "0.5rem 1rem", background: "#3b82f6", color: "white", border: "none", borderRadius: "6px", cursor: "pointer" }}
          >
            Connect to ESP32
          </button>
        </div>
      )}

      {step === "provision" && (
        <div style={{ padding: "1rem", background: "#1e293b", borderRadius: "8px" }}>
          <h3 style={{ marginTop: 0, fontSize: "1rem" }}>2. WiFi Credentials</h3>
          <div style={{ display: "flex", flexDirection: "column", gap: "0.75rem" }}>
            <input
              type="text"
              placeholder="WiFi SSID"
              value={ssid}
              onInput={(e) => setSsid((e.target as HTMLInputElement).value)}
              style={inputStyle}
            />
            <input
              type="password"
              placeholder="WiFi Password"
              value={password}
              onInput={(e) => setPassword((e.target as HTMLInputElement).value)}
              style={inputStyle}
            />
            <div style={{ display: "flex", gap: "0.5rem" }}>
              <button
                onClick={handleProvision}
                disabled={provisioning}
                style={{ padding: "0.5rem 1rem", background: provisioning ? "#374151" : "#22c55e", color: "white", border: "none", borderRadius: "6px", cursor: provisioning ? "not-allowed" : "pointer", flex: 1 }}
              >
                {provisioning ? "Provisioning..." : "Provision WiFi"}
              </button>
              <button
                onClick={handleDisconnect}
                style={{ padding: "0.5rem 1rem", background: "#374151", color: "#94a3b8", border: "1px solid #4b5563", borderRadius: "6px", cursor: "pointer" }}
              >
                Disconnect
              </button>
            </div>
          </div>
        </div>
      )}

      {step === "done" && (
        <div style={{ padding: "1rem", background: "#1e293b", borderRadius: "8px", textAlign: "center" }}>
          <h3 style={{ marginTop: 0, color: "#22c55e" }}>WiFi Configured!</h3>
          {deviceUrl && (
            <p style={{ color: "#94a3b8", fontSize: "0.85rem" }}>
              Device is available at: <strong style={{ color: "#e2e8f0" }}>{deviceUrl}</strong>
            </p>
          )}
          <button
            onClick={handleDone}
            style={{ padding: "0.5rem 1.5rem", background: "#3b82f6", color: "white", border: "none", borderRadius: "6px", cursor: "pointer", marginTop: "0.5rem" }}
          >
            Continue to Setup
          </button>
        </div>
      )}

      {status && <p style={{ color: "#94a3b8", fontSize: "0.85rem", marginTop: "1rem" }}>{status}</p>}
      {error && <p style={{ color: "#ef4444", fontSize: "0.85rem", marginTop: "0.5rem" }}>{error}</p>}
    </div>
  );
}

const inputStyle: Record<string, string> = {
  padding: "0.5rem",
  background: "#0f172a",
  color: "#e2e8f0",
  border: "1px solid #334155",
  borderRadius: "6px",
  fontSize: "0.9rem",
};
