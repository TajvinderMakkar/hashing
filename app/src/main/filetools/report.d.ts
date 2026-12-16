export function uniqueID(base: string, registry: string): Promise<string>;
export function remember(report: { id: string; createdAt: string; mac: string; fileCount: number; algorithms: string[]; contentHash: string | null }, target: string, registry: string): Promise<string>;
