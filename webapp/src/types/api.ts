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
