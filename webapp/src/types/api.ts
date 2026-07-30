export interface WolTarget {
  id: number;
  name: string;
  mac: string;
}

export interface DeviceHealth {
  status: string;
  uptime_s: number;
  rssi: number;
  free_heap: number;
  ip: string;
  psk_configured: boolean;
  // Added alongside the WiFi supervisor rewrite; absent on older firmware.
  version?: string;
  wifi_connected?: boolean;
  ssid?: string;
  bssid?: string;
  channel?: number;
  wifi_uptime_s?: number;
  disconnect_count?: number;
  reconnect_count?: number;
  roam_count?: number;
  last_disconnect_reason?: number;
  reset_reason?: string;
  last_recovery?: {
    outage_s: number;
    attempts: number;
    reason: number;
    channel: number;
    rssi: number;
    bssid: string;
    cause: string;
  } | null;
}

export type OtaState =
  | "idle"
  | "checking"
  | "downloading"
  | "verifying"
  | "ready_to_reboot"
  | "failed"
  | "unknown";

export interface OtaStatus {
  state: OtaState;
  running_version: string;
  latest_version: string;
  checked: boolean;
  update_available: boolean;
  progress_pct: number;
  downloaded: number;
  image_size: number;
  pending_verify: boolean;
  network_validated: boolean;
  message: string;
}

export interface DeviceSettings {
  hostname: string;
  wifi_ssid: string;
  ip: string;
}

export interface AuthChallenge {
  challenge: string;
}

export interface AuthToken {
  token: string;
}

export interface ApiError {
  error: string;
}

export interface WolResponse {
  status: string;
  target?: string;
  count?: number;
}
