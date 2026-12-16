export function formatFileSize(bytes: number): string;
export function displayMAC(mac: string): string;
export function getMACAddress(): Promise<string>;
export function makeReportID(mac: string, when?: Date): string;
