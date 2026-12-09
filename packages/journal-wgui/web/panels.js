import JournalNotifications from "./JournalNotifications.vue";
import JournalPanel, { panel as journal } from "./JournalPanel.vue";

export const panels = [{ ...journal, view: JournalPanel }];

export const floatingViews = [{ kind: "journal-notifications", view: JournalNotifications }];
