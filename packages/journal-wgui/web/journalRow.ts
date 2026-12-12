import type { LatticeValue } from "wgui";

// A message of the Journal as both its table row and its `active` action list it: same field names.
export interface JournalRow {
  id: number;
  time: string;
  level: string;
  source: string;
  text: string;
  code: string;
  location: string;
  count: number;
  systemNotified: boolean;
}

type Fields = Record<string, LatticeValue>;

export function journalRow(fields: Fields): JournalRow {
  const text = (name: string): string => String(fields[name] ?? "");
  return {
    id: Number(fields.id ?? 0),
    time: text("time"),
    level: text("level") || "info",
    source: text("source"),
    text: text("text"),
    code: text("code"),
    location: text("location"),
    count: Number(fields.count ?? 1),
    systemNotified: fields.systemNotified === true,
  };
}

/** The items of the `active` action: a list of message objects. */
export function journalRows(value: LatticeValue | undefined): JournalRow[] {
  if (!Array.isArray(value)) return [];
  return value.filter((item): item is Fields => typeof item === "object" && item !== null && !Array.isArray(item))
    .map(journalRow);
}
