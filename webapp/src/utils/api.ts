import type {
  WolTarget,
  DeviceHealth,
  DeviceSettings,
  AuthChallenge,
  AuthToken,
  WolResponse,
  OtaStatus,
} from "../types/api";
import { getEndpoint, getToken, setToken, clearToken, getPsk } from "./storage";

class ApiError extends Error {
  constructor(
    public status: number,
    message: string,
  ) {
    super(message);
  }
}

async function hmacSha256(key: string, data: Uint8Array): Promise<string> {
  const enc = new TextEncoder();
  const keyData = enc.encode(key);
  const cryptoKey = await crypto.subtle.importKey(
    "raw",
    keyData.buffer as ArrayBuffer,
    { name: "HMAC", hash: "SHA-256" },
    false,
    ["sign"],
  );
  const dataBuffer = new ArrayBuffer(data.length);
  new Uint8Array(dataBuffer).set(data);
  const sig = await crypto.subtle.sign("HMAC", cryptoKey, dataBuffer);
  return Array.from(new Uint8Array(sig))
    .map((b) => b.toString(16).padStart(2, "0"))
    .join("");
}

function hexToBytes(hex: string): Uint8Array {
  const bytes = new Uint8Array(hex.length / 2);
  for (let i = 0; i < hex.length; i += 2) {
    bytes[i / 2] = parseInt(hex.substring(i, i + 2), 16);
  }
  return bytes;
}

async function autoLogin(): Promise<string> {
  const base = getEndpoint();
  const psk = getPsk();

  // Get challenge
  const challengeResp = await fetch(`${base}/api/v1/auth/challenge`, {
    method: "POST",
  });
  if (!challengeResp.ok) throw new ApiError(challengeResp.status, "Failed to get challenge");
  const { challenge } = (await challengeResp.json()) as AuthChallenge;

  // Compute HMAC
  const challengeBytes = hexToBytes(challenge);
  const response = await hmacSha256(psk, challengeBytes);

  // Login
  const loginResp = await fetch(`${base}/api/v1/auth/login`, {
    method: "POST",
    headers: { "Content-Type": "application/json" },
    body: JSON.stringify({ challenge, response }),
  });
  if (!loginResp.ok) throw new ApiError(loginResp.status, "Authentication failed");
  const { token } = (await loginResp.json()) as AuthToken;

  setToken(token);
  return token;
}

async function apiFetch<T>(path: string, options: RequestInit = {}): Promise<T> {
  const base = getEndpoint();
  if (!base) throw new Error("No device endpoint configured");

  let token = getToken();

  const doFetch = async (authToken: string) => {
    const headers: Record<string, string> = {
      ...((options.headers as Record<string, string>) || {}),
    };
    if (authToken) {
      headers["Authorization"] = `Bearer ${authToken}`;
    }
    return fetch(`${base}${path}`, { ...options, headers, signal: options.signal ?? AbortSignal.timeout(10000) });
  };

  let resp = await doFetch(token);

  // Auto-login on 401 if we have a stored PSK
  if (resp.status === 401 && getPsk()) {
    try {
      token = await autoLogin();
      resp = await doFetch(token);
    } catch {
      clearToken();
      throw new ApiError(401, "Authentication failed");
    }
  }

  if (!resp.ok) {
    const body = await resp.json().catch(() => ({ error: resp.statusText }));
    throw new ApiError(resp.status, body.error || resp.statusText);
  }

  return resp.json() as Promise<T>;
}

// Health (no auth)
export async function getHealth(): Promise<DeviceHealth> {
  const base = getEndpoint();
  if (!base) throw new Error("No device endpoint configured");
  const resp = await fetch(`${base}/api/v1/health`, {
    signal: AbortSignal.timeout(5000),
  });
  if (!resp.ok) throw new ApiError(resp.status, "Health check failed");
  return resp.json();
}

// Targets
export async function getTargets(): Promise<{ targets: WolTarget[] }> {
  return apiFetch("/api/v1/targets");
}

export async function addTarget(name: string, mac: string): Promise<void> {
  await apiFetch("/api/v1/targets", {
    method: "POST",
    headers: { "Content-Type": "application/json" },
    body: JSON.stringify({ name, mac }),
  });
}

export async function updateTarget(id: number, name: string, mac: string): Promise<void> {
  await apiFetch(`/api/v1/targets/${id}`, {
    method: "PUT",
    headers: { "Content-Type": "application/json" },
    body: JSON.stringify({ name, mac }),
  });
}

export async function deleteTarget(id: number): Promise<void> {
  await apiFetch(`/api/v1/targets/${id}`, { method: "DELETE" });
}

// WoL
export async function wakeTarget(id: number): Promise<WolResponse> {
  return apiFetch(`/api/v1/wol/${id}`, { method: "POST" });
}

export async function wakeAll(): Promise<WolResponse> {
  return apiFetch("/api/v1/wol/all", { method: "POST" });
}

// Settings
export async function getSettings(): Promise<DeviceSettings> {
  return apiFetch("/api/v1/settings");
}

export async function updateWifi(ssid: string, password: string): Promise<void> {
  await apiFetch("/api/v1/settings/wifi", {
    method: "PUT",
    headers: { "Content-Type": "application/json" },
    body: JSON.stringify({ ssid, password }),
  });
}

export async function updatePsk(psk: string): Promise<void> {
  await apiFetch("/api/v1/settings/psk", {
    method: "PUT",
    headers: { "Content-Type": "application/json" },
    body: JSON.stringify({ psk }),
  });
}

// OTA. check and update are accepted with 202 and run on the device; poll
// getOtaStatus() for the outcome rather than waiting on the request.
export async function getOtaStatus(): Promise<OtaStatus> {
  return apiFetch("/api/v1/ota/status");
}

export async function checkForUpdate(): Promise<{ status: string }> {
  return apiFetch("/api/v1/ota/check", { method: "POST" });
}

export async function installUpdate(): Promise<{ status: string }> {
  return apiFetch("/api/v1/ota/update", { method: "POST" });
}

// Auth (explicit login)
export async function login(psk: string): Promise<string> {
  const base = getEndpoint();
  const challengeResp = await fetch(`${base}/api/v1/auth/challenge`, { method: "POST" });
  if (!challengeResp.ok) throw new ApiError(challengeResp.status, "Failed to get challenge");
  const { challenge } = (await challengeResp.json()) as AuthChallenge;

  const challengeBytes = hexToBytes(challenge);
  const response = await hmacSha256(psk, challengeBytes);

  const loginResp = await fetch(`${base}/api/v1/auth/login`, {
    method: "POST",
    headers: { "Content-Type": "application/json" },
    body: JSON.stringify({ challenge, response }),
  });
  if (!loginResp.ok) throw new ApiError(loginResp.status, "Authentication failed");
  const { token } = (await loginResp.json()) as AuthToken;

  setToken(token);
  return token;
}
