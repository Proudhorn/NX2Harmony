// The settings page's building blocks: an option with its choices, and a preset. Their own file so that
// common/GameProfile.ets can give its game's own options and presets (SETTING_OVERRIDES, GAME_PRESETS) without importing
// SettingsModel.ets, which imports GameProfile. SettingsModel.ets re-exports all of these.

export class Choice {
  value: string;
  label: string;
  constructor(value: string, label: string) { this.value = value; this.label = label; }
}

export const V_ALL = 0;    // every game version
export const V_143 = 1;    // 1.4.3 only (the runtime's camera / renderer patches for that version)
export const V_WIDE = 2;   // a version with the wide camera patch: TOTK 1.4.3 and Pokémon Legends: Z-A 2.0.2

export class SettingOption {
  key: string;
  group: string;
  title: string;
  fallback: string;
  choices: Choice[];
  note: string;
  versions: number;
  constructor(key: string, group: string, title: string, fallback: string, choices: Choice[], note: string = '',
    versions: number = V_ALL) {
    this.key = key; this.group = group; this.title = title; this.fallback = fallback; this.choices = choices;
    this.note = note; this.versions = versions;
  }
  shownFor(gameVersion: string): boolean {
    if (this.versions === V_WIDE) return gameVersion === '1.4.3' || gameVersion === '2.0.2';
    return this.versions === V_ALL || gameVersion === '1.4.3';
  }
}

export class Preset {
  name: string;
  caption: string;
  keys: string[];
  values: string[];
  constructor(name: string, caption: string, keys: string[], values: string[]) {
    this.name = name; this.caption = caption; this.keys = keys; this.values = values;
  }
}
