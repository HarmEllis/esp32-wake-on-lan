import { useState, useEffect } from "preact/hooks";
import { RoutableProps } from "preact-router";
import { PageHeader } from "./PageHeader";
import { getTargets, addTarget, updateTarget, deleteTarget } from "../utils/api";
import type { WolTarget } from "../types/api";

const MAC_REGEX = /^([0-9A-Fa-f]{2}[:-]){5}[0-9A-Fa-f]{2}$/;

function normalizeMac(mac: string): string {
  return mac
    .replace(/[^0-9A-Fa-f]/g, "")
    .match(/.{1,2}/g)
    ?.join(":")
    .toUpperCase() || mac;
}

export function TargetManager(_props: RoutableProps) {
  const [targets, setTargets] = useState<WolTarget[]>([]);
  const [name, setName] = useState("");
  const [mac, setMac] = useState("");
  const [editId, setEditId] = useState<number | null>(null);
  const [error, setError] = useState("");
  const [loading, setLoading] = useState(true);

  const loadTargets = async () => {
    try {
      const { targets: t } = await getTargets();
      setTargets(t);
      setError("");
    } catch (e) {
      setError(e instanceof Error ? e.message : "Failed to load targets");
    } finally {
      setLoading(false);
    }
  };

  useEffect(() => { loadTargets(); }, []);

  const handleSubmit = async () => {
    const normalized = normalizeMac(mac);
    if (!name.trim()) { setError("Name is required"); return; }
    if (!MAC_REGEX.test(normalized)) { setError("Invalid MAC address (use AA:BB:CC:DD:EE:FF)"); return; }

    setError("");
    try {
      if (editId !== null) {
        await updateTarget(editId, name.trim(), normalized);
      } else {
        await addTarget(name.trim(), normalized);
      }
      setName("");
      setMac("");
      setEditId(null);
      await loadTargets();
    } catch (e) {
      setError(e instanceof Error ? e.message : "Failed to save target");
    }
  };

  const handleEdit = (t: WolTarget) => {
    setEditId(t.id);
    setName(t.name);
    setMac(t.mac);
  };

  const handleDelete = async (id: number) => {
    try {
      await deleteTarget(id);
      await loadTargets();
    } catch (e) {
      setError(e instanceof Error ? e.message : "Failed to delete target");
    }
  };

  const handleCancel = () => {
    setEditId(null);
    setName("");
    setMac("");
  };

  return (
    <div style={{ padding: "2rem", maxWidth: "600px", margin: "0 auto" }}>
      <PageHeader title="Manage Targets" />

      {/* Add/Edit form */}
      <div style={{ padding: "1rem", background: "#1e293b", borderRadius: "8px", marginBottom: "1.5rem" }}>
        <h3 style={{ marginTop: 0, fontSize: "1rem" }}>
          {editId !== null ? "Edit Target" : "Add Target"}
        </h3>
        <div style={{ display: "flex", flexDirection: "column", gap: "0.75rem" }}>
          <input
            type="text"
            placeholder="Name (e.g. Desktop PC)"
            value={name}
            onInput={(e) => setName((e.target as HTMLInputElement).value)}
            style={inputStyle}
          />
          <input
            type="text"
            placeholder="MAC Address (AA:BB:CC:DD:EE:FF)"
            value={mac}
            onInput={(e) => setMac((e.target as HTMLInputElement).value)}
            style={inputStyle}
          />
          <div style={{ display: "flex", gap: "0.5rem" }}>
            <button onClick={handleSubmit} style={{ ...btnStyle, background: "#3b82f6", flex: 1 }}>
              {editId !== null ? "Update" : "Add"}
            </button>
            {editId !== null && (
              <button onClick={handleCancel} style={{ ...btnStyle, background: "#374151" }}>
                Cancel
              </button>
            )}
          </div>
        </div>
      </div>

      {/* Target list */}
      {loading ? (
        <p style={{ color: "#94a3b8" }}>Loading...</p>
      ) : targets.length === 0 ? (
        <p style={{ color: "#64748b", textAlign: "center" }}>No targets yet. Add one above.</p>
      ) : (
        targets.map((t) => (
          <div key={t.id} style={{ display: "flex", justifyContent: "space-between", alignItems: "center", padding: "0.75rem 1rem", background: "#1e293b", borderRadius: "8px", marginBottom: "0.5rem" }}>
            <div>
              <div style={{ fontWeight: "bold" }}>{t.name}</div>
              <div style={{ color: "#64748b", fontSize: "0.8rem", fontFamily: "monospace" }}>{t.mac}</div>
            </div>
            <div style={{ display: "flex", gap: "0.5rem" }}>
              <button onClick={() => handleEdit(t)} style={{ ...smallBtnStyle, background: "#374151" }}>Edit</button>
              <button onClick={() => handleDelete(t.id)} style={{ ...smallBtnStyle, background: "#991b1b" }}>Delete</button>
            </div>
          </div>
        ))
      )}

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

const btnStyle: Record<string, string> = {
  padding: "0.5rem 1rem",
  color: "white",
  border: "none",
  borderRadius: "6px",
  cursor: "pointer",
  fontSize: "0.9rem",
};

const smallBtnStyle: Record<string, string> = {
  padding: "0.3rem 0.6rem",
  color: "#94a3b8",
  border: "none",
  borderRadius: "4px",
  cursor: "pointer",
  fontSize: "0.75rem",
};
