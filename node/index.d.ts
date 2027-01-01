// Types for pulsebroker-client. Copyright (c) 2026 PulseCore Engineering. MIT licence.

export interface ClientOptions {
  /** First part of every topic. Default: the username without "pb_". */
  name?: string;
  /** Default mqtt.pulsecoreengineering.com */
  host?: string;
  /** Default 17513 */
  port?: number;
  /** Another broker, such as mqtt://localhost:1883. Overrides host and port. */
  url?: string;
  /** Extra trusted certificate(s), PEM, for a private hub with its own CA. */
  ca?: string | Buffer | Array<string | Buffer>;
  /** Seconds between keepalives. Default 30. */
  keepAlive?: number;
  /** Messages per second. Default 5, the Free plan's limit. */
  maxRate?: number;
  /** Readings kept while offline. Default 64. */
  bufferSize?: number;
  /** Online/offline status and the meta message. Default true; false for a tool that isn't a device. */
  announce?: boolean;
  /** For a device whose role in the portal is Only listen: sends nothing, not even status or meta. */
  listenOnly?: boolean;
}

export interface ReadingRef {
  unit(unit: string): ReadingRef;
  range(min: number, max: number): ReadingRef;
  onChange(delta: number): ReadingRef;
}

export interface CommandRef {
  options(...values: string[]): CommandRef;
}

export declare const STATUS: Readonly<{
  IDLE: string; CONNECTING: string; ONLINE: string; WAITING_TO_RETRY: string; LOGIN_REFUSED: string;
}>;
export declare const VERSION: string;

export declare class PulseBrokerClient {
  constructor(username: string, password: string, options?: ClientOptions);
  name(): string;
  name(deviceName: string): boolean;
  reading(name: string, fn: () => number | Promise<number>, everyMs: number): ReadingRef;
  command(name: string, handler: (value: string, topic: string) => void): CommandRef;
  on(topic: string, handler: (value: string, topic: string) => void): boolean;
  onStatus(fn: (status: string) => void): void;
  onLog(fn: (line: string) => void): void;
  begin(): Promise<void>;
  end(): Promise<void>;
  send(nameOrTopic: string, value: number | string, options?: { retain?: boolean }): Promise<boolean>;
  connected(): boolean;
  status(): string;
  buffered(): number;
  dropped(): number;
  configErrors(): number;
  meta(): string;
}

export declare function validLevel(s: string, maxLen: number): boolean;
export declare function validTopic(s: string, options?: { wildcards?: boolean }): boolean;
export declare function extractValue(payload: Buffer | string): string;
export declare function mqttMatch(filter: string, topic: string): boolean;
