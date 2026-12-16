export function formatDate(date: Date): string;
export function describeFiles(files: string[], options?: { full?: boolean }): Promise<Map<string, { size: number; rows: [string, string][]; error?: undefined } | { error: string; rows?: undefined; size?: undefined }>>;
